// Always-on capture: what was played while no take ran, and keeping it as a take.
#include "MainPluginProcessorInternal.h"
#include "PerformanceLogTypes.h"
#include "ChannelNaming.h"

using namespace stemdeck::processor_detail;
using stemdeck::capture::RollingAudio;
using stemdeck::capture::RollingAudioLane;

void MainPluginProcessor::setRollingCaptureEnabled (bool shouldRoll)
{
    rollingCaptureEnabled.store (shouldRoll, std::memory_order_release);
    lastRollingKeyframe = -1;
    rollingMarkPending = false;
    rollingBlocksSinceResume.store (0, std::memory_order_relaxed);
    if (eventDispatcher == nullptr) return;
    restartRollingLog();
    for (int lane = 0; lane < RollingAudio::count; ++lane) setRollingLane (lane, 0);
    if (shouldRoll)
        eventDispatcher->beginRolling ((std::int64_t) (kRollingHorizonSeconds * juce::jmax (1.0, currentSampleRate)));
    else
        eventDispatcher->endRolling();
}

double MainPluginProcessor::getRollingSecondsAvailable() const
{
    if (eventDispatcher == nullptr || ! isRollingCaptureEnabled() || currentSampleRate <= 0.0) return 0.0;
    return (double) eventDispatcher->rollingAvailableSamples() / currentSampleRate;
}

void MainPluginProcessor::serviceRollingCapture()
{
    if (eventDispatcher == nullptr || ! isRollingCaptureEnabled()) return;
    if (isMasterRecording() || isIntentCaptureActive() || rollingClockHeld.load (std::memory_order_acquire))
    {
        lastRollingKeyframe = -1;   // the take cleared the window: start again after it
        rollingMarkPending = false;
        rollingRestart = true;
        return;
    }
    // No block has run on the rolling clock since it resumed: the dispatcher still
    // shows the take clock, and a state copy stamped with it would be on the wrong one.
    if (rollingBlocksSinceResume.load (std::memory_order_relaxed) == 0) return;
    if (rollingRestart || rollingDrive.hasOverflowed())
    {
        // After a take, or when the log filled because nothing drained it: a window must
        // not reach back over the gap.
        rollingRestart = false;
        restartRollingLog();
        eventDispatcher->beginRolling ((std::int64_t) (kRollingHorizonSeconds * juce::jmax (1.0, currentSampleRate)));
        lastRollingKeyframe = -1;
        rollingMarkPending = false;
    }
    rollingDrive.drain();
    serviceRollingLanes();
    const auto now = rollingSampleCounter.load (std::memory_order_relaxed);
    const auto every = (std::int64_t) (kRollingKeyframeSeconds * juce::jmax (1.0, currentSampleRate));
    if (! rollingMarkPending)
    {
        if (lastRollingKeyframe >= 0 && now - lastRollingKeyframe < every) return;
        rollingDrive.requestMark();     // the next block starts a window: every channel says what it is doing
        rollingMarkPending = true;
        return;
    }
    const auto mark = (std::int64_t) rollingDrive.markedAt();
    if (mark < 0) return;               // no block has run since
    rollingMarkPending = false;
    // The state as it stands now, stamped at the mark, a few blocks ago: a move made in
    // between is in both the state and the events after it, which changes nothing.
    eventDispatcher->addRollingKeyframe (mark, rollingStateNow());
    lastRollingKeyframe = mark;
    rollingDrive.dropBefore (now - (std::int64_t) (kRollingHorizonSeconds * currentSampleRate) - 2 * every);
}

std::vector<stemdeck::events::Event> MainPluginProcessor::rollingStateNow()
{
    using namespace stemdeck::events;
    std::vector<Event> state;
    if (rollingParams.empty())
        for (auto* parameter : getParameters())
            if (auto* withId = dynamic_cast<juce::AudioProcessorParameterWithID*> (parameter))
                if (auto* raw = apvts.getRawParameterValue (withId->paramID))
                    rollingParams.push_back ({ withId->paramID, raw });
    state.reserve (rollingParams.size() + 64);
    auto param = [&state] (Scope scope, ParamId id, double value, std::uint32_t index = 0)
    {
        Event e;
        e.type = EventType::param;
        e.scope = scope;
        e.param.id = id;
        e.param.value = value;
        e.param.index = index;
        state.push_back (e);
    };
    // Mapped afresh each time: a deck parameter's scope is its channel's id, and
    // channels come and go.
    for (const auto& p : rollingParams)
        if (const auto m = mapApvtsId (p.id); m.valid)
            param (m.scope, m.id, (double) p.raw->load (std::memory_order_relaxed), m.index);

    for (const auto& channel : channels)
    {
        if (channel == nullptr) continue;
        param (channelScope (channel->id), ParamId::channelMute, channel->isMuted() ? 1.0 : 0.0);
        param (channelScope (channel->id), ParamId::channelSolo, channel->isSoloed() ? 1.0 : 0.0);
    }
    for (int deck = 0; deck < numDecks; ++deck)
    {
        const auto channel = channelIdForSlot (deck);
        if (channel < 0) continue;
        for (int stem = 0; stem < HostGraph::kNumStemsPerDeck; ++stem)
        {
            param (stemScope (channel, stem), ParamId::stemMute, isStemMuted (deck, stem) ? 1.0 : 0.0);
            if (isStemSoloed (deck, stem)) param (stemScope (channel, stem), ParamId::stemSolo, 1.0);
        }
        const auto audio = deckAt (deck).getLoadedAudio();
        if (audio == nullptr || audio->path.isEmpty()) continue;
        // What it plays, as a take's stream says it (recordDeckAnalysisVersions). The
        // hash reads the file once per song and is kept.
        auto known = rollingHashes.find (audio->path);
        if (known == rollingHashes.end())
            known = rollingHashes.emplace (audio->path, AnalysisCache::hashFile64 (juce::File (audio->path))).first;
        Event load;
        load.type = EventType::trackLoad;
        load.scope = channelScope (channel);
        load.trackLoad.stemLane = StemLane::none;
        load.trackLoad.contentHash = known->second;
        load.trackLoad.analysisVersion = getDeckAnalysis (deck).analysisVersion;
        state.push_back (load);
        param (channelScope (channel), ParamId::stemTier, (double) getDeckStemTier (deck));
        // Where it is in the song, as seekDeckSeconds would say it.
        Event seek;
        seek.type = EventType::transport;
        seek.scope = channelScope (channel);
        seek.transport.action = TransportAction::seek;
        seek.transport.positionBeats = juce::jmax (0.0, getDeckPlayheadSeconds (deck))
            * juce::jmax (1.0f, getFloatParam (deckIds[(size_t) deck].bpm)) / 60.0;
        state.push_back (seek);
    }
    return state;
}

MainPluginProcessor::RollingTake MainPluginProcessor::cutRollingCapture (double seconds)
{
    RollingTake take;
    if (eventDispatcher == nullptr || ! isRollingCaptureEnabled() || currentSampleRate <= 0.0 || seconds <= 0.0) return take;
    auto cut = eventDispatcher->cutRolling ((std::int64_t) (seconds * currentSampleRate));
    if (! cut.valid) return take;
    // The master leaves late by its chain and the limiter: the newest samples of the
    // channels have not come out of it yet, so the window ends that much earlier.
    const auto end = juce::jmin (cut.startSample + cut.lengthSamples,
                                 (std::int64_t) rollingSampleCounter.load (std::memory_order_acquire)) - getMasterOutputDelaySamples();
    if (end <= cut.startSample) return take;
    take.valid = true;
    take.sampleRate = currentSampleRate;
    take.startSample = cut.startSample;
    take.lengthSamples = end - cut.startSample;
    take.stateEvents = cut.state.size();
    take.drive = rollingDrive.window (take.startSample, take.lengthSamples);
    take.events = std::move (cut.state);
    for (auto& e : take.events)
    {
        e.atSample = 0;
        // The state was read a few blocks after the mark: say where the song was AT it.
        if (e.type == stemdeck::events::EventType::transport && e.transport.action == stemdeck::events::TransportAction::seek)
        {
            const int slot = slotForChannelId (e.scope.channel);
            if (! juce::isPositiveAndBelow (slot, stemdeck::stemprint::DriveLog::kDecks)) continue;
            const auto& records = take.drive.decks[(size_t) slot];
            const auto audio = deckAt (slot).getLoadedAudio();
            if (records.empty() || records.front().sample != 0 || audio == nullptr || audio->sourceSampleRate <= 0.0) continue;
            e.transport.positionBeats = juce::jmax (0.0, records.front().position) / audio->sourceSampleRate
                * juce::jmax (1.0f, getFloatParam (deckIds[(size_t) slot].bpm)) / 60.0;
        }
    }
    for (const auto& e : cut.events) if ((std::int64_t) e.atSample < take.lengthSamples) take.events.push_back (e);
    // One stream, numbered in its own order: the state at sample 0, then the moves.
    for (std::size_t i = 0; i < take.events.size(); ++i) take.events[i].seq = (std::uint32_t) i;
    return take;
}

bool MainPluginProcessor::writeRollingIntentStream (const juce::File& file, double seconds)
{
    return writeRollingIntentStream (file, cutRollingCapture (seconds));
}

bool MainPluginProcessor::writeRollingIntentStream (const juce::File& file, const RollingTake& take) const
{
    if (! take.valid) return false;
    stemdeck::events::Header header;
    header.sampleRate = take.sampleRate;
    header.createdUtc = juce::Time::currentTimeMillis();
    header.blockSize = (std::uint32_t) juce::jmax (1, preparedBlockSize);
    header.reserved |= stemdeck::events::kFlagSoundingClock;
    header.reserved |= syncRuleFlags();
    return stemdeck::events::Writer::write (file, header, take.events);
}

int MainPluginProcessor::slotForChannelId (ChannelID id) const
{
    for (const auto& channel : channels) if (channel != nullptr && channel->id == id) return channel->slotIndex;
    return -1;
}

void MainPluginProcessor::restartRollingLog()
{
    const juce::ScopedLock callbackBoundary (getCallbackLock());
    rollingDrive.begin (currentSampleRate);
    for (auto& at : rollingSceneAt) at.store (-1);
}

// Message thread. 0 channels drops the lane. The memory is made and freed outside the
// callback lock; only the swap holds it.
void MainPluginProcessor::setRollingLane (int index, int numChannels)
{
    auto next = numChannels > 0 ? RollingAudio::make (numChannels, juce::jmax (8000.0, currentSampleRate))
                                : std::shared_ptr<RollingAudioLane>();
    if (next == nullptr && rollingAudio.lane (index) == nullptr) return;
    {
        const juce::ScopedLock callbackBoundary (getCallbackLock());
        next = rollingAudio.swap (index, std::move (next));
    }
}

void MainPluginProcessor::serviceRollingLanes()
{
    // Which lanes a take of what is loaded now would need. An empty channel costs
    // nothing. One lane a tick: making one touches about 50 MB.
    std::array<int, RollingAudio::count> wanted {};
    const int outputs = juce::jmax (1, getTotalNumOutputChannels());
    wanted[RollingAudio::master] = outputs;
    bool input = getBoolParam ("micMonitor");
    for (const auto& channel : channels)
    {
        if (channel == nullptr || ! juce::isPositiveAndBelow (channel->slotIndex, RollingAudio::kChannels)) continue;
        const auto slot = (size_t) channel->slotIndex;
        if (channelSend[slot].load() > 0.0f) wanted[RollingAudio::sendReturn] = outputs;
        input = input || channel->type() == ChannelType::input;
        if (channel->type() != ChannelType::trackDeck || getDeckPath (channel->slotIndex).isNotEmpty())
            wanted[RollingAudio::firstChannel + slot] = outputs;
    }
    if (input && getTotalNumInputChannels() > 0) wanted[RollingAudio::input] = getTotalNumInputChannels();
    const auto now = rollingSampleCounter.load (std::memory_order_relaxed);
    const auto linger = (std::int64_t) (RollingAudio::kMaxWindowSeconds * currentSampleRate);
    for (int i = 0; i < RollingAudio::count; ++i)
    {
        if (wanted[(size_t) i] > 0)
        {
            rollingLaneWantedAt[(size_t) i] = now;
            if (rollingAudio.lane (i) != nullptr) continue;
            setRollingLane (i, wanted[(size_t) i]);
            return;
        }
        // Not needed any more (the song was unloaded): kept while a window could reach it.
        if (rollingAudio.lane (i) != nullptr && now - rollingLaneWantedAt[(size_t) i] > linger) { setRollingLane (i, 0); return; }
    }
}

// ── Keep: the window becomes a take ──────────────────────────────────────────
namespace
{
// The performance log line a take writes for a move (updatePerformanceCaptureState).
// Play, tracks and the crossfader gain are not here: they come from the drive log, which
// says what really sounded.
struct LogName { const char* type; const char* name; bool toggle; int decimals; };
const LogName* logNameFor (const stemdeck::events::Event& e)
{
    using P = stemdeck::events::ParamId;
    static const std::map<P, LogName> channel {
        { P::channelGain, { "parameter_change", "volume", false, 4 } }, { P::channelFader, { "parameter_change", "fader", false, 4 } },
        { P::pitchSemitones, { "parameter_change", "pitch", false, 4 } }, { P::bpmSource, { "parameter_change", "bpm", false, 4 } },
        { P::beatOffset, { "parameter_change", "beat_offset", false, 4 } }, { P::downbeat, { "parameter_change", "downbeat", false, 4 } },
        { P::eqLow, { "parameter_change", "eq_low", false, 4 } }, { P::eqMid, { "parameter_change", "eq_mid", false, 4 } },
        { P::eqHigh, { "parameter_change", "eq_high", false, 4 } }, { P::filter, { "parameter_change", "filter", false, 4 } },
        { P::reverbMix, { "parameter_change", "reverb_mix", false, 4 } }, { P::echoMix, { "parameter_change", "echo_mix", false, 4 } },
        { P::keyLockOn, { "effect_toggle", "key_lock", true, 0 } }, { P::liveKeyOn, { "effect_toggle", "live_key", true, 0 } },
        { P::deckSync, { "sync_change", "project_sync", true, 0 } }, { P::syncMode, { "sync_change", "sync_mode", false, 0 } },
        { P::tempoInterp, { "sync_change", "tempo_interpretation", false, 0 } } };
    static const std::map<P, LogName> master {
        { P::crossfader, { "parameter_change", "crossfader", false, 4 } }, { P::masterBpm, { "parameter_change", "master_bpm", false, 2 } },
        { P::masterGain, { "parameter_change", "master_gain", false, 4 } }, { P::limiterCeiling, { "parameter_change", "limiter_ceiling", false, 4 } },
        { P::masterFxX, { "parameter_change", "master_fx_x", false, 4 } }, { P::masterFxY, { "parameter_change", "master_fx_y", false, 4 } },
        { P::smartMasterOn, { "effect_toggle", "smart_master_on", true, 0 } }, { P::smartMasterMode, { "parameter_change", "smart_master_mode", false, 0 } },
        { P::smartMasterAmount, { "parameter_change", "smart_master_amount", false, 4 } }, { P::micGainGlobal, { "parameter_change", "mic_gain", false, 2 } },
        { P::hostSync, { "sync_change", "host_sync", true, 0 } }, { P::beatSync, { "sync_change", "beat_sync", true, 0 } },
        { P::transitionFrom, { "parameter_change", "transition_from", false, 0 } }, { P::transitionTo, { "parameter_change", "transition_to", false, 0 } },
        { P::transitionCurve, { "parameter_change", "transition_curve", false, 0 } } };
    if (e.type != stemdeck::events::EventType::param || e.scope.stemLane != stemdeck::events::StemLane::none) return nullptr;
    const auto& table = e.scope.kind == stemdeck::events::ScopeKind::channel ? channel : master;
    const auto it = table.find (e.param.id);
    return it != table.end() ? &it->second : nullptr;
}
juce::String logValue (const LogName& n, double v)
{ return n.toggle ? (v > 0.5 ? "on" : "off") : n.decimals > 0 ? juce::String (v, n.decimals) : juce::String ((int) std::lround (v)); }
} // namespace

struct MainPluginProcessor::RollingKeep
{
    RollingTake take;
    juce::File destination;
    struct Part { std::shared_ptr<RollingAudioLane> lane; std::int64_t from = 0; juce::File file; bool floats = false; };
    std::vector<Part> parts;                    // written by the worker
    juce::File master, mic, sendReturn;
    std::array<juce::File, numDecks> channelFiles;
    std::array<bool, numDecks> scene {};
    juce::String error;                         // empty: written
};

std::shared_ptr<MainPluginProcessor::RollingKeep> MainPluginProcessor::prepareRollingKeep (const juce::File& destination, double seconds, juce::String& error)
{
    if (isMasterRecording()) { error = "A take is recording: it is being kept already."; return {}; }
    if (! isRollingCaptureEnabled()) { error = "Always-on capture is off."; return {}; }
    if (destination.getFullPathName().isEmpty() || destination.existsAsFile()) { error = "That file is already there."; return {}; }
    auto keep = std::make_shared<RollingKeep>();
    keep->take = cutRollingCapture (juce::jlimit (1.0, 120.0, seconds));
    const auto& take = keep->take;
    if (! take.valid || (double) take.lengthSamples < 0.5 * currentSampleRate) { error = "Nothing has played yet."; return {}; }
    if (! take.drive.complete) { error = "Too many moves to follow. Try again in a few seconds."; return {}; }
    keep->destination = keep->master = destination;
    auto part = [&] (int lane, std::int64_t delay, const juce::File& file)
    {
        const auto l = rollingAudio.lane (lane);
        if (l == nullptr) return juce::File();
        keep->parts.push_back ({ l, take.startSample + delay, file, lane >= RollingAudio::firstChannel });   // the formats a take has
        return file;
    };
    if (part (RollingAudio::master, getMasterOutputDelaySamples(), destination) == juce::File()) { error = "Nothing has played yet."; return {}; }
    keep->mic = part (RollingAudio::input, 0, withSuffix (destination, "-mic"));
    keep->sendReturn = part (RollingAudio::sendReturn, 0, withSuffix (destination, "-send-return"));
    for (const auto& channel : channels)
    {
        if (channel == nullptr || ! juce::isPositiveAndBelow (channel->slotIndex, numDecks)) continue;
        const auto slot = (size_t) channel->slotIndex;
        keep->scene[slot] = rollingSceneAt[slot].load() >= take.startSample;
        if (keep->scene[slot] && channel->type() == ChannelType::trackDeck) continue;   // the scene played, not the channel's song
        const auto suffix = "-deck-" + juce::String::charToString ((juce_wchar) ('A' + channel->slotIndex));
        keep->channelFiles[slot] = part (RollingAudio::firstChannel + channel->slotIndex, 0,
            withSuffix (destination, channel->type() == ChannelType::trackDeck ? suffix + "-source" : suffix));
    }
    return keep;
}

// Any thread. Reads the oldest samples first, so the audio thread does not catch up.
void MainPluginProcessor::writeRollingKeepAudio (RollingKeep& keep)
{
    constexpr int kChunk = 65536;
    keep.destination.getParentDirectory().createDirectory();
    std::vector<std::unique_ptr<juce::AudioFormatWriter>> writers;
    juce::WavAudioFormat wav;
    for (const auto& p : keep.parts)
    {
        std::unique_ptr<juce::OutputStream> stream = p.file.createOutputStream();
        std::unique_ptr<juce::AudioFormatWriter> writer;
        if (stream != nullptr)
            writer = wav.createWriterFor (stream, juce::AudioFormatWriterOptions{}.withSampleRate (keep.take.sampleRate)
                .withNumChannels (p.lane->channels()).withBitsPerSample (p.floats ? 32 : 24)
                .withSampleFormat (p.floats ? juce::AudioFormatWriterOptions::SampleFormat::floatingPoint : juce::AudioFormatWriterOptions::SampleFormat::integral));
        if (writer == nullptr) { keep.error = "Could not write " + p.file.getFileName() + "."; break; }
        writers.push_back (std::move (writer));
    }
    juce::AudioBuffer<float> chunk (2, kChunk);
    for (std::int64_t done = 0; done < keep.take.lengthSamples && keep.error.isEmpty(); done += kChunk)
    {
        const int n = (int) juce::jmin<std::int64_t> (kChunk, keep.take.lengthSamples - done);
        for (size_t i = 0; i < keep.parts.size() && keep.error.isEmpty(); ++i)
        {
            juce::AudioBuffer<float> view (chunk.getArrayOfWritePointers(), keep.parts[i].lane->channels(), n);
            if (! keep.parts[i].lane->read (keep.parts[i].from + done, view, n)) keep.error = "The Mac was too busy to keep it. Try again.";
            else if (! writers[i]->writeFromAudioSampleBuffer (view, 0, n)) keep.error = "The disk is full or cannot be written.";
        }
    }
    writers.clear();
    if (keep.error.isNotEmpty()) for (const auto& p : keep.parts) p.file.deleteFile();   // all made here, just now
}

// Message thread. The files, the log and the stem prints a take leaves behind, so
// everything after this point treats it as one.
bool MainPluginProcessor::finishRollingKeep (RollingKeep& keep, juce::String& error)
{
    error = keep.error;
    if (error.isNotEmpty()) return false;
    const auto& take = keep.take;
    const auto length = take.lengthSamples;
    auto sibling = [&] (const juce::String& suffix)
    { return keep.destination.getSiblingFile (keep.destination.getFileNameWithoutExtension() + suffix); };
    const auto intent = sibling ("-intent.sdev");
    if (! writeRollingIntentStream (intent, take))
    {
        for (const auto& p : keep.parts) p.file.deleteFile();   // all made by this keep: no half a take
        intent.deleteFile();
        error = "Could not write the moves. The disk may be full.";
        return false;
    }

    PerformanceRecorder log;
    log.begin (keep.destination, take.sampleRate);
    for (int slot = 0; slot < numDecks; ++slot)
    {
        const auto& records = take.drive.decks[(size_t) slot];
        const auto deck = deckNameFor (slot);
        std::uint32_t track = 0;
        bool playing = false, first = true;
        float send = -1.0f;
        for (const auto& r : records)
        {
            const auto it = take.drive.tracks.find (r.track);
            const auto path = r.track != 0 && it != take.drive.tracks.end() ? it->second : juce::String();
            if (r.track != track && path.isNotEmpty())
                log.logEvent (r.sample, stemdeck::perflog::trackLoaded, deck, "full_mix", juce::File (path).getFileName(), path, first ? "Initial deck source" : "");
            track = r.track;
            const bool plays = r.play && r.track != 0;
            if (first || plays != playing)
                log.logEvent (r.sample, plays ? stemdeck::perflog::playStart : stemdeck::perflog::playStop, deck, "play", plays ? "on" : "off", path);
            playing = plays; first = false;
            if (send < 0.0f || std::abs (r.send - send) > 0.002f || (r.send == 0.0f) != (send == 0.0f))
                log.logEvent (r.sample, "parameter_change", deck, "send", juce::String (send = r.send, 4));
        }
    }
    for (const auto& e : take.events)
    {
        if (e.type == stemdeck::events::EventType::param && e.param.id == stemdeck::events::ParamId::micMonitorGlobal && keep.mic != juce::File())
            log.logEvent (e.atSample, e.param.value > 0.5 ? stemdeck::perflog::micStart : stemdeck::perflog::micStop, {}, "mic_monitor", e.param.value > 0.5 ? "on" : "off");
        const auto* name = logNameFor (e);
        if (name == nullptr) continue;
        juce::String deck;
        if (e.scope.kind == stemdeck::events::ScopeKind::channel)
        {
            const int slot = slotForChannelId (e.scope.channel);
            if (! juce::isPositiveAndBelow (slot, numDecks)) continue;
            deck = deckNameFor (slot);
        }
        log.logEvent (e.atSample, name->type, deck, name->name, logValue (*name, e.param.value));
    }
    std::array<juce::String, numDecks> names, types;
    std::array<juce::int64, numDecks> ids;
    ids.fill (-1);
    for (const auto& channel : channels)
        if (channel != nullptr && juce::isPositiveAndBelow (channel->slotIndex, numDecks))
        {
            names[(size_t) channel->slotIndex] = channel->name;
            types[(size_t) channel->slotIndex] = channelTypeId (channel->type());
            ids[(size_t) channel->slotIndex] = channel->id;
        }
    std::array<juce::File, numDecks> printed = keep.channelFiles;
    for (const auto& channel : channels)   // a track channel's print is not held: its clean source and the drive log are
        if (channel != nullptr && channel->type() == ChannelType::trackDeck && juce::isPositiveAndBelow (channel->slotIndex, numDecks))
            printed[(size_t) channel->slotIndex] = juce::File();
    const auto arrangementFile = log.finishAndWrite (length, keep.master, keep.mic, keep.channelFiles, printed, names, types, ids);
    if (auto json = juce::JSON::parse (arrangementFile); auto* object = json.getDynamicObject())
    {
        object->setProperty ("keptFromRollingCapture", true);
        if (keep.sendReturn != juce::File())
        {
            object->setProperty ("sendReturnFile", keep.sendReturn.getFullPathName());
            object->setProperty ("sendReturnCaptureStage", "post_fx_pre_master");
        }
        arrangementFile.replaceWithText (juce::JSON::toString (json, true));
    }
    // A take started while the files were being written owns the "last take" now.
    if (isMasterRecording())
    { error = "Kept as " + keep.destination.getFileName() + ", but a new take is running, so it is not in Arrange."; return false; }

    keptMaster = keep.master;
    lastDeckSourceTargets.fill ({});
    lastDeckPrintedTargets.fill ({});
    std::copy (keep.channelFiles.begin(), keep.channelFiles.end(), lastDeckSourceTargets.begin());
    std::copy (printed.begin(), printed.end(), lastDeckPrintedTargets.begin());
    lastSendReturnFile = keep.sendReturn;
    lastArrangementFile = arrangementFile;
    lastPerformanceEventLogFile = log.getEventLogFile();
    lastIntentStreamFile = intent;
    currentTakeNumber.store ((int) apvts.state.getProperty ("takeNumber", 0) + 1, std::memory_order_relaxed);
    apvts.state.setProperty ("takeNumber", currentTakeNumber.load (std::memory_order_relaxed), nullptr);
    // Stems are printed as after a take. The hosted chains and the stem tier are the ones
    // on the channel now: the window does not log what they were two minutes ago.
    namespace sp = stemdeck::stemprint;
    auto drive = std::move (keep.take.drive);
    for (int slot = 0; slot < numDecks; ++slot) sceneTouchedTake[(size_t) slot].store (keep.scene[(size_t) slot]);
    for (int deck = 0; deck < numDecks && deck < sp::DriveLog::kDecks; ++deck)
    {
        drive.tierAtStart[(size_t) deck] = getDeckStemTier (deck);
        drive.tierPath[(size_t) deck] = getDeckPath (deck);
        for (int stem = 0; stem < sp::kStems && deck < HostGraph::kNumDecks; ++stem)
            drive.chains[(size_t) deck][(size_t) stem].atStart = hostGraph.capturePrintChain (HostGraph::stemChain (deck, sp::hostStemIndex (stem)));
    }
    startStemPrint (std::move (drive), length);
    return true;
}

juce::File MainPluginProcessor::keepRollingTake (const juce::File& destination, double seconds, juce::String& error)
{
    const auto keep = prepareRollingKeep (destination, seconds, error);
    if (keep == nullptr) return {};
    writeRollingKeepAudio (*keep);
    return finishRollingKeep (*keep, error) ? keep->master : juce::File();
}

void MainPluginProcessor::keepRollingTakeAsync (const juce::File& destination, double seconds,
                                                std::function<void (juce::File, juce::String)> done)
{
    juce::String error;
    const auto keep = rollingKeepRunning ? nullptr : prepareRollingKeep (destination, seconds, error);
    if (keep == nullptr) { done ({}, rollingKeepRunning ? "Still keeping the last one." : error); return; }
    rollingKeepRunning = true;
    // Its own thread: waiting behind a song that is loading could let the ring come round.
    const bool started = juce::Thread::launch ([this, keep, done, alive = aliveFlag]
    {
        writeRollingKeepAudio (*keep);
        juce::MessageManager::callAsync ([this, keep, done, alive]
        {
            if (! alive->load()) return;
            rollingKeepRunning = false;
            juce::String why;
            const bool ok = finishRollingKeep (*keep, why);
            done (ok ? keep->master : juce::File(), why);
        });
    });
    if (! started) { rollingKeepRunning = false; done ({}, "Could not start writing it. Try again."); }
}
