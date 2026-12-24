// Arrangement playback, MIDI/sampler, slip, automix, seek, cues, markers, loops, tap tempo.
#include "LargeAudioBuffer.h"
#include "MainPluginProcessorInternal.h"
#include "PerformanceLogTypes.h"
#include "ChannelNaming.h"

using namespace stemdeck::processor_detail;

// ── Arrangement playback ──────────────────────────────────────────────────────
void MainPluginProcessor::buildAndStartArrangement (
    std::vector<ArrangementClipSpec> clips, double minLengthSeconds,
    double startSeconds, ArrangementMasterAutomationSpec masterAutomation)
{
    const auto buildGeneration =
        arrangementBuildGeneration.fetch_add (1, std::memory_order_relaxed) + 1;

    // Stop playback before reconfiguring the immutable schedule.
    arrangementPlayer.stop();

    // Compute total arrangement length
    double totalLen = minLengthSeconds;
    for (const auto& spec : clips)
        totalLen = juce::jmax (totalLen, spec.timelineStartSeconds + spec.lengthSeconds);

    // Let recorded master space/echo decay naturally instead of cutting the
    // arrangement at the final source sample. Clip-local tails are included by
    // ArrangementPlayer's schedule length; the master bus needs its own window.
    const bool masterCanRing = std::any_of (
        masterAutomation.fxY.begin(), masterAutomation.fxY.end(),
        [] (const auto& point) { return point.second > 0.0005f; });
    if (masterCanRing && totalLen > 0.0)
        totalLen += 6.0;

    const bool hasContent = ! clips.empty() || totalLen > 0.0;
    if (! hasContent)
        return;

    const double engineSr = currentSampleRate > 0.0 ? currentSampleRate : 44100.0;

    // Render the arrangement through the in-plugin ArrangementPlayer, which mixes the
    // clips straight into the master bus. The old path pushed clips into Tracktion
    // Engine and relied on TE's transport for audio, but TE's output does not reliably
    // route back into the plugin buffer — so a captured arrangement's playhead moved
    // while producing SILENCE. Loading the clip audio + building the schedule happens
    // on a worker thread (no file I/O on the audio or message thread); MIDI plays via
    // the internal MidiClipPlayer.
    struct ArrPayload
    {
        std::vector<ArrangementClipSpec> clips;
        ArrangementMasterAutomationSpec master;
        std::vector<MidiClipPlayer::SourceNote> notes;
        std::vector<MidiClipPlayer::SourceExpression> expression;
        std::vector<MidiClipPlayer::LaneInstrument> instruments;
        std::vector<MidiClipPlayer::LaneAutomation> midiAutomation;
        double midiBpm=120;
        double totalLen = 0, startSecs = 0, engineSr = 44100;
    };
    auto payload = std::make_shared<ArrPayload>();
    payload->clips    = std::move (clips);
    payload->master   = std::move (masterAutomation);
    payload->totalLen = totalLen;
    payload->startSecs = startSeconds;
    payload->engineSr = engineSr;
    payload->notes=pendingMidiNotes;payload->expression=pendingMidiExpression;
    payload->instruments=pendingMidiInstruments;payload->midiAutomation=pendingMidiAutomation;
    payload->midiBpm=pendingMidiBpm;

    if (loadPool == nullptr)
        return;

    // Use the processor-owned pool, not a detached Thread::launch. The pool is
    // drained before processor members are destroyed, so schedule decoding cannot
    // outlive formatManager/this. The generation also prevents a slow older build
    // from replacing a newer arrangement after it finishes.
    loadPool->addJob (std::function<juce::ThreadPoolJob::JobStatus()> (
        [this, payload, buildGeneration, alive = aliveFlag]()
        -> juce::ThreadPoolJob::JobStatus
    {
        if (! alive->load (std::memory_order_acquire)
            || arrangementBuildGeneration.load (std::memory_order_relaxed) != buildGeneration)
            return juce::ThreadPoolJob::jobHasFinished;

        auto sched = std::make_shared<ArrangementPlayer::Schedule>();
        auto master = std::make_shared<ArrangementPlayer::MasterAutomation>();
        std::map<juce::String, std::shared_ptr<ChunkedAudioFile>> streamedFiles;
        for (const auto& spec : payload->clips)
        {
            if (! alive->load (std::memory_order_acquire)
                || arrangementBuildGeneration.load (std::memory_order_relaxed) != buildGeneration)
                return juce::ThreadPoolJob::jobHasFinished;
            if (! spec.file.existsAsFile() || spec.lengthSeconds <= 0.0) continue;
            const auto key = spec.file.getFullPathName();
            auto& streamed = streamedFiles[key];
            if (streamed == nullptr)
                streamed = ChunkedAudioFile::create (spec.file);
            if (streamed == nullptr || streamed->lengthInSamples() < 2)
                continue;

            ArrangementPlayer::Clip c;
            c.streamed              = streamed;
            c.sourceSampleRate      = streamed->sampleRate() > 0.0
                                          ? streamed->sampleRate()
                                          : payload->engineSr;
            c.timelineStartSamples  = (juce::int64) std::llround (spec.timelineStartSeconds * payload->engineSr);
            c.sourceStartSamples    = (juce::int64) std::llround (spec.sourceStartSeconds   * c.sourceSampleRate);
            c.timelineLengthSamples = (juce::int64) std::llround (spec.lengthSeconds         * payload->engineSr);
            c.gain                  = spec.gain;
            c.lane                  = spec.lane;
            c.fadeInSamples         = (juce::int64) std::llround (spec.fadeInSeconds  * payload->engineSr);
            c.fadeOutSamples        = (juce::int64) std::llround (spec.fadeOutSeconds * payload->engineSr);
            c.gainAutomation.reserve (spec.gainAutomation.size());
            for (const auto& [seconds, value] : spec.gainAutomation)
                c.gainAutomation.emplace_back (
                    (juce::int64) std::llround (
                        seconds * payload->engineSr),
                    juce::jlimit (0.0f, 16.0f, value)   /* printed stems carry headroom */);
            auto copyAutomation = [arrangementSampleRate = payload->engineSr] (
                const std::vector<std::pair<double, float>>& source,
                std::vector<std::pair<juce::int64, float>>& destination)
            {
                destination.reserve (source.size());
                for (const auto& [seconds, value] : source)
                    destination.emplace_back (
                        (juce::int64) std::llround (seconds * arrangementSampleRate),
                        value);
            };
            copyAutomation (spec.lowAutomation, c.lowAutomation);
            copyAutomation (spec.midAutomation, c.midAutomation);
            copyAutomation (spec.highAutomation, c.highAutomation);
            copyAutomation (spec.filterAutomation, c.filterAutomation);
            copyAutomation (spec.reverbAutomation, c.reverbAutomation);
            copyAutomation (spec.echoAutomation, c.echoAutomation);
            c.dspEnabled = ! c.lowAutomation.empty()
                        || ! c.midAutomation.empty()
                        || ! c.highAutomation.empty()
                        || ! c.filterAutomation.empty()
                        || ! c.reverbAutomation.empty()
                        || ! c.echoAutomation.empty();
            const bool clipCanRing =
                (! c.reverbAutomation.empty()
                 && c.reverbAutomation.back().second > 0.0005f)
                || (! c.echoAutomation.empty()
                    && c.echoAutomation.back().second > 0.0005f);
            if (clipCanRing)
                c.effectTailSamples = (juce::int64) std::llround (
                    6.0 * payload->engineSr);
            sched->push_back (std::move (c));
        }

        const auto copyMasterAutomation = [arrangementSampleRate = payload->engineSr] (
            const std::vector<std::pair<double, float>>& source,
            std::vector<std::pair<juce::int64, float>>& destination)
        {
            destination.reserve (source.size());
            for (const auto& [seconds, value] : source)
                destination.emplace_back (
                    (juce::int64) std::llround (seconds * arrangementSampleRate), value);
        };
        copyMasterAutomation (payload->master.gainDb, master->gainDb);
        copyMasterAutomation (payload->master.fxX, master->fxX);
        copyMasterAutomation (payload->master.fxY, master->fxY);
        copyMasterAutomation (payload->master.smartAmount, master->smartAmount);
        copyMasterAutomation (payload->master.smartMode, master->smartMode);
        copyMasterAutomation (payload->master.smartOn, master->smartOn);
        copyMasterAutomation (payload->master.limiterCeilingDb,
                              master->limiterCeilingDb);

        MidiClipPlayer::PreparedSequence midiSchedule;
        {
            const std::lock_guard<std::mutex> buildLock(midiBuildMutex);
            if(!alive->load()||arrangementBuildGeneration.load()!=buildGeneration)return juce::ThreadPoolJob::jobHasFinished;
            midiSchedule=midiClipPlayer.buildSequence(payload->notes,payload->expression,payload->midiBpm,
                                                       payload->instruments,payload->midiAutomation);
        }
        if(!midiSchedule)return juce::ThreadPoolJob::jobHasFinished;
        juce::MessageManager::callAsync ([this, sched, master, payload, midiSchedule,
                                          buildGeneration, alive]
        {
            if (! alive->load (std::memory_order_acquire)
                || arrangementBuildGeneration.load (std::memory_order_relaxed) != buildGeneration)
                return;
            midiClipPlayer.publishSequence(midiSchedule);
            arrangementPlayer.setSchedule (sched);
            arrangementPlayer.setMasterAutomation (master);
            arrangementPlayer.setLengthSeconds (payload->totalLen);
            arrangementPlayer.setPositionSeconds (payload->startSecs);
            arrangementPlayer.start();
        });
        return juce::ThreadPoolJob::jobHasFinished;
    }));
}

void MainPluginProcessor::setMidiNotes (const std::vector<MidiClipPlayer::SourceNote>& notes, double bpm)
{
    pendingMidiNotes = notes;
    pendingMidiExpression.clear();
    pendingMidiInstruments.clear();pendingMidiAutomation.clear();
    pendingMidiBpm   = bpm;
    // The matching arrangement build prepares MIDI and samples on its worker,
    // then publishes both schedules together before starting the transport.
}

void MainPluginProcessor::setMidiSequence(const std::vector<MidiClipPlayer::SourceNote>& notes,
    const std::vector<MidiClipPlayer::SourceExpression>& expression,double bpm,
    const std::vector<MidiClipPlayer::LaneInstrument>& instruments,
    const std::vector<MidiClipPlayer::LaneAutomation>& automation)
{
    pendingMidiNotes=notes;pendingMidiExpression=expression;pendingMidiBpm=bpm;
    pendingMidiInstruments=instruments;pendingMidiAutomation=automation;
}

std::vector<MidiCapture::CapturedExpression> MainPluginProcessor::getCapturedMidiExpression(double bpm) const
{ return midiCapture.takeExpression(currentSampleRate,bpm>1?bpm:120); }

bool MainPluginProcessor::setChannelType(int index,ChannelType type)
{
    if(isMasterRecording()||musicalScenes.hasActivity()||!juce::isPositiveAndBelow(index,(int)channels.size())
       ||type==ChannelType::pluginHost)return false;
    auto old=channels[(size_t)index];if(!old)return false;
    if(old->type()==type)return true;
    const int slot=old->slotIndex;
    if(type==ChannelType::trackDeck&&slot>=numDecks)return false;
    auto replacement=makeChannel(slot,type,old->id);if(!replacement)return false;
    replacement->name=old->name;
    replacement->prepare(currentSampleRate,juce::jmax(1,preparedBlockSize),juce::jmax(1,getChannelCountOfBus(false,0)));
    if(slot<numDecks)
    {
        for(auto& generation:deckLoadGeneration[(size_t)slot])generation.fetch_add(1);
        if(auto* p=apvts.getParameter(deckPrefix(slot)+"Play"))p->setValueNotifyingHost(0);
        setStatePathProperty(deckPathProperty(slot),{});
        for(int lane=1;lane<DeckPlayer::numStemLanes;++lane)setStatePathProperty(deckStemPathProperty(slot,lane),{});
    }
    ++samplerLoadGeneration[(size_t)slot];
    channelCue[(size_t)slot].store(false);channelSend[(size_t)slot].store(0);
    channels[(size_t)index]=std::move(replacement);publishChannels();refreshLatencyCompensation();return true;
}

void MainPluginProcessor::setPerformanceTransportPlaying(bool playing)
{
    stemdeck::events::Scope scope;scope.kind=stemdeck::events::ScopeKind::master;
    eventDispatcher->dispatchParam(scope,stemdeck::events::ParamId::performanceTransport,playing?1:0);
    if(playing)stopArrangement();
    for(const auto& channel:channels)
        if(channel&&channel->type()==ChannelType::trackDeck&&channel->slotIndex<numDecks)
            if(auto* p=apvts.getParameter(deckPrefix(channel->slotIndex)+"Play"))
                p->setValueNotifyingHost(playing&&deckAt(channel->slotIndex).getLoadedAudio()?1.f:0.f);
}
bool MainPluginProcessor::isPerformanceTransportPlaying() const
{
    if(performanceTransportRunning.load())return true;
    if(musicalScenes.hasActivity()&&musicalScenes.isRunning())return true;
    for(int i=0;i<numDecks;++i)if(getBoolParam(deckIds[(size_t)i].play))return true;
    return false;
}
bool MainPluginProcessor::hasDedicatedCueOutput() const noexcept
{return getBusCount(false)>1&&getChannelCountOfBus(false,1)>=2;}
void MainPluginProcessor::setChannelCueEnabled(int index,bool enabled)
{
    auto id=channelIdForIndex(index);if(id<0)return;
    stemdeck::events::Scope scope;scope.kind=stemdeck::events::ScopeKind::channel;scope.channel=id;
    eventDispatcher->dispatchParam(scope,stemdeck::events::ParamId::channelCue,enabled?1:0);
}
bool MainPluginProcessor::isChannelCueEnabled(int index) const
{const int slot=getChannelSlot(index);return slot>=0&&channelCue[(size_t)slot].load();}
void MainPluginProcessor::setChannelSendLevel(int index,float level)
{
    auto id=channelIdForIndex(index);if(id<0)return;
    stemdeck::events::Scope scope;scope.kind=stemdeck::events::ScopeKind::channel;scope.channel=id;
    eventDispatcher->dispatchParam(scope,stemdeck::events::ParamId::channelSend,level);
}
float MainPluginProcessor::getChannelSendLevel(int index) const
{const int slot=getChannelSlot(index);return slot>=0?channelSend[(size_t)slot].load():0;}
void MainPluginProcessor::setSendReturnLevel(float level)
{
    stemdeck::events::Scope scope;scope.kind=stemdeck::events::ScopeKind::master;
    eventDispatcher->dispatchParam(scope,stemdeck::events::ParamId::sendReturn,level);
}
bool MainPluginProcessor::queueChannelMidi(int index,const juce::MidiMessage& message)
{
    const auto id=channelIdForIndex(index);const int size=message.getRawDataSize();
    if(id<0||size<1||size>3||message.isSysEx())return false;
    const auto write=queuedMidiWrite.load();if(write-queuedMidiRead.load()>=queuedMidi.size())return false;
    auto& item=queuedMidi[write%queuedMidi.size()];item.channel=id;item.size=size;
    std::copy_n(message.getRawData(),size,item.bytes.begin());queuedMidiWrite.store(write+1);return true;
}
juce::String MainPluginProcessor::getSamplerPath(int index) const
{if(auto* s=dynamic_cast<SamplerBody*>(getChannelBody(index)))return s->getPath();return {};}
juce::String MainPluginProcessor::getSamplerLoadStatus(int index) const
{const auto slot=getChannelSlot(index);return slot>=0?samplerLoadStatus[(size_t)slot]:juce::String{};}
void MainPluginProcessor::setSamplerRootNote(int index,int note)
{
    auto id=channelIdForIndex(index);if(id<0)return;
    stemdeck::events::Scope scope;scope.kind=stemdeck::events::ScopeKind::channel;scope.channel=id;
    eventDispatcher->dispatchParam(scope,stemdeck::events::ParamId::samplerRoot,juce::jlimit(0,127,note));
}
void MainPluginProcessor::setSamplerMidiChannel(int index,int channel)
{setInstMidiChannelDispatched(index,channel);}
void MainPluginProcessor::loadSamplerFileAsync(int index,const juce::File& file)
{
    const auto id=channelIdForIndex(index);const int slot=getChannelSlot(index);
    if(slot<0||!dynamic_cast<SamplerBody*>(getChannelBody(index)))return;
    if(isMasterRecording()){samplerLoadStatus[(size_t)slot]="Stop capture before replacing a sample";return;}
    if(!file.existsAsFile()){samplerLoadStatus[(size_t)slot]="Sample file is missing";return;}
    samplerLoadStatus[(size_t)slot]="Loading sample (maximum 60 seconds / 64 MiB)";
    const auto generation=++samplerLoadGeneration[(size_t)slot];
    loadPool->addJob(std::function<juce::ThreadPoolJob::JobStatus()>([this,id,slot,file,generation,alive=aliveFlag]
    {
        juce::AudioFormatManager formats;formats.registerBasicFormats();
        std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(file));
        std::shared_ptr<DeckPlayer::LoadedAudio> audio;
        if(reader&&reader->sampleRate>0&&reader->lengthInSamples>1&&reader->lengthInSamples/reader->sampleRate<=60
           &&reader->lengthInSamples*2*sizeof(float)<=64*1024*1024)
        {
            audio=std::make_shared<DeckPlayer::LoadedAudio>();stemdeck::largebuf::allocate(audio->audio,audio->audioPages,2,(int)reader->lengthInSamples);
            audio->sourceSampleRate=reader->sampleRate;audio->path=file.getFullPathName();audio->displayName=file.getFileNameWithoutExtension();
            if(!reader->read(&audio->audio,0,audio->audio.getNumSamples(),0,true,true))audio.reset();
        }
        juce::MessageManager::callAsync([this,id,slot,generation,audio,alive]
        {
            if(!alive->load()||samplerLoadGeneration[(size_t)slot]!=generation)return;
            if(!audio){samplerLoadStatus[(size_t)slot]="Could not decode sample: maximum 60 seconds / 64 MiB";return;}
            if(isMasterRecording()){samplerLoadStatus[(size_t)slot]="Capture started; previous sample retained. Load again after capture.";return;}
            const int indexNow=channelIndexForId(id);
            if(auto* sampler=dynamic_cast<SamplerBody*>(getChannelBody(indexNow)))
                samplerLoadStatus[(size_t)slot]=sampler->setLoadedAudio(audio)?"Ready: "+audio->displayName:"Sample could not be prepared";
        });
        return juce::ThreadPoolJob::jobHasFinished;
    }));
}

void MainPluginProcessor::stopArrangement()
{
    arrangementBuildGeneration.fetch_add (1, std::memory_order_relaxed);
    arrangementPlayer.stop();
}

void MainPluginProcessor::serviceDeferredActions()
{
    serviceSceneLaunches();
    serviceSessionLaunches();
    applyWaitingDeckAnalyses();
    // An insert changed its latency: re-compensate, but not inside a take. There the
    // stem keeps the compensation it started with, which is what its print does too
    // (the print drops the take-start latency throughout), so the two stay alike.
    if (! isMasterRecording() && ! isIntentCaptureActive() && hostGraph.followLatencyChanges()) refreshLatencyCompensation();
    if (eventDispatcher != nullptr) eventDispatcher->service();   // drain audio-thread events, resolve UI stamps
    serviceRollingCapture();                                      // a state copy every few seconds, when on
    const auto now = juce::Time::currentTimeMillis();
    std::erase_if (retiredLibraryPreviews,
                   [now] (const RetiredPreview& retired)
                   { return retired.releaseAfterMs <= now; });

    midiMapping.servicePendingCc ([this] (int target, float normalized)
    {
        if (auto* parameter = midiMapping.ccParameter (target))
            parameter->setValueNotifyingHost (juce::jlimit (0.0f, 1.0f, normalized));
    });

    // Message thread only. A MIDI-mapped Play trigger sets one of these on the
    // audio thread (see processBlock); the actual parameter string lookup and
    // setValueNotifyingHost happen here instead, off the audio thread.
    for (int i = 0; i < numDecks; ++i)
        if (deckPlayToggleRequested[(size_t) i].exchange (false, std::memory_order_relaxed))
            if (auto* p = dynamic_cast<juce::AudioParameterBool*> (apvts.getParameter (deckPrefix (i) + "Play")))
                p->setValueNotifyingHost (p->get() ? 0.0f : 1.0f);
    for (int i = 0; i < numDecks; ++i)
        if (deckCueRequested[(size_t) i].exchange (false, std::memory_order_relaxed))
            rewindDeck (i);
    for (int i = 0; i < numDecks; ++i)
        if (deckSyncToggleRequested[(size_t) i].exchange (false, std::memory_order_relaxed))
            if (auto* p = dynamic_cast<juce::AudioParameterBool*> (
                    apvts.getParameter (deckPrefix (i) + "Sync")))
                p->setValueNotifyingHost (p->get() ? 0.0f : 1.0f);
    for (int i = 0; i < numDecks; ++i)
        if (deckLoopToggleRequested[(size_t) i].exchange (false, std::memory_order_relaxed))
            setDeckLoopActive (i, ! isDeckLoopActive (i));
    for (int i = 0; i < numDecks; ++i)
        if (const int cue = deckHotCueRequested[(size_t) i].exchange (
                -1, std::memory_order_relaxed); cue >= 0)
            jumpToHotCue (i, cue);
    for (int i = 0; i < numDecks; ++i)
    {
        const auto mask = deckStemMuteRequested[(size_t) i].exchange (
            0u, std::memory_order_relaxed);
        for (int lane = DeckPlayer::drumsStem; lane <= DeckPlayer::vocalsStem; ++lane)
            if ((mask & (1u << (unsigned int) lane)) != 0u)
                setStemMutedDispatched (i, lane, ! isStemMuted (i, lane));
    }
    for (int i = 0; i < PadBank::numPads; ++i)
        if (padTriggerRequested[(size_t) i].exchange (false, std::memory_order_relaxed))
            triggerPad (i);
    if (performanceSafeToggleRequested.exchange (false, std::memory_order_relaxed))
        setPerformanceSafeMode (! isPerformanceSafeMode());
}

void MainPluginProcessor::timerCallback()
{
    serviceDeferredActions();
    serviceTempoLink();
    followFirstSongTempo();
    // A channel still rendering on a grid that is not its song's gets it now.
    bool wanted = false;
    for (const auto& c : channels)
        if (c != nullptr && juce::isPositiveAndBelow (c->slotIndex, kMaxChannels))
            if (auto* body = dynamic_cast<TrackDeckBody*> (c->getBody()); body != nullptr && body->takeGridWanted())
            {
                gridPublishNeeded[(size_t) c->slotIndex].store (true, std::memory_order_release);
                wanted = true;
            }
    if (wanted) triggerAsyncUpdate();
}

// ── The first song sets the project tempo ────────────────────────────────────
// Moved from the desktop editor (songboard-userflow, 2026-12-19) so the phone gets it.
namespace
{
constexpr float kDefaultProjectBpm = 120.0f;
}

void MainPluginProcessor::noteUserSongLoad (int slot)
{
    auto& s = firstSongTempo;
    if (s.settled || ! juce::isPositiveAndBelow (slot, numDecks)) return;
    bool another = s.slot >= 0 && s.slot != slot;          // a second song
    for (int d = 0; d < numDecks; ++d)
        another = another || (d != slot && getDeckPath (d).isNotEmpty());
    const float now = getFloatParam ("masterBpm");
    const bool untouched = std::abs (now - (s.wrote < 0.0f ? kDefaultProjectBpm : s.wrote)) < 0.0005f;
    // With others on the tempo link the tempo is everyone's: a song landing here must not
    // move it.
    const bool taken = getTempoLinkPeers() > 0 || isMasterRecording() || getLastArrangementFile() != juce::File();
    if (! untouched || taken) { s.settled = true; return; }
    // A second song dropped before the first one's tempo is known: the first still sets
    // it, once, and then it is left alone.
    if (another) { if (s.slot >= 0 && s.wrote < 0.0f) s.lastWrite = true; else s.settled = true; return; }
    s.slot = slot;
}

void MainPluginProcessor::followFirstSongTempo()
{
    auto& s = firstSongTempo;
    if (s.settled || s.slot < 0) return;
    const float now = getFloatParam ("masterBpm");
    bool settle = getTempoLinkPeers() > 0 || isMasterRecording() || getLastArrangementFile() != juce::File()
               || std::abs (now - (s.wrote < 0.0f ? kDefaultProjectBpm : s.wrote)) >= 0.0005f;   // the user set one
    for (int d = 0; d < numDecks && ! settle; ++d)
        settle = getFloatParam (deckPrefix (d) + "Play") > 0.5f
              || (d != s.slot && getDeckPath (d).isNotEmpty() && ! s.lastWrite);
    if (settle) { s.settled = true; return; }
    if (getDeckPath (s.slot).isEmpty()) return;
    if (const auto stamp = getDeckAnalysisStamp (s.slot); stamp != s.stamp)   // a new analysis: read it once
    {
        s.stamp = stamp;
        s.analysed = getDeckAnalysis (s.slot).detectedBpm > 1.0;
    }
    if (! s.analysed) return;
    // The channel's own tempo, as sync reads it (the neural answer once it lands).
    const float song = std::round (getFloatParam (deckPrefix (s.slot) + "Bpm") * 100.0f) / 100.0f;
    const float bpm = juce::jlimit (40.0f, 240.0f, song);
    if (std::abs (bpm - now) < 0.005f) return;
    if (auto* p = apvts.getParameter ("masterBpm"))
    {
        p->setValueNotifyingHost (p->convertTo0to1 (bpm));
        s.wrote = getFloatParam ("masterBpm");
    }
    if (s.lastWrite) s.settled = true;
}

void MainPluginProcessor::setArrangementPositionSeconds (double s)
{
    arrangementPlayer.setPositionSeconds (s);
}

void MainPluginProcessor::setArrangementLoop (double startSec, double endSec, bool enabled)
{
    arrangementPlayer.setLoop (startSec, endSec, enabled);
}

// ── Slip mode + loop roll ────────────────────────────────────────────────────
void MainPluginProcessor::setDeckSlipEnabled (int deckIndex, bool on) noexcept
{
    if (! juce::isPositiveAndBelow (deckIndex, numDecks)) return;
    stemdeck::events::Scope scope;
    scope.kind = stemdeck::events::ScopeKind::channel;
    scope.channel = channelIdForSlot (deckIndex);
    eventDispatcher->dispatchParam (
        scope, stemdeck::events::ParamId::slipMode, on ? 1.0 : 0.0);
}

void MainPluginProcessor::setPerformanceSafeMode (bool enabled) noexcept
{
    performanceSafeMode.store (enabled, std::memory_order_release);
    hostGraph.setEmergencyBypass (enabled);

    if (! enabled)
        return;

    // Keep every playing channel audible, but abandon temporary gestures that can
    // otherwise trap a set in a short loop after a controller or UI disconnect.
    for (int deckIndex = 0; deckIndex < numDecks; ++deckIndex)
    {
        deckAt (deckIndex).setLoopActive (false);
        deckAt (deckIndex).setSlipEnabled (false);
    }
    midiClipPlayer.liveAllNotesOff();
}

void MainPluginProcessor::requestLiveLoopCapture (int bars)
{
    liveLooper.requestCapture (bars);
    logPerformanceEvent (recordingSampleCounter.load (std::memory_order_relaxed),
                         "looper", {}, "capture", juce::String (bars) + " bars");
}

void MainPluginProcessor::toggleLiveLoopPlayback()
{
    liveLooper.requestTogglePlayback();
    logPerformanceEvent (recordingSampleCounter.load (std::memory_order_relaxed),
                         "looper", {}, "playback", "toggle");
}

void MainPluginProcessor::toggleLiveLoopOverdub()
{
    liveLooper.requestToggleOverdub();
    logPerformanceEvent (recordingSampleCounter.load (std::memory_order_relaxed),
                         "looper", {}, "overdub", "toggle");
}

void MainPluginProcessor::clearLiveLoop()
{
    liveLooper.requestClear();
    logPerformanceEvent (recordingSampleCounter.load (std::memory_order_relaxed),
                         "looper", {}, "clear", "1");
}

stemdeck::performance::RehearsalReport MainPluginProcessor::buildRehearsalReport (
    bool callbackHealthy) const
{
    stemdeck::performance::RehearsalInput input;
    input.audioCallbackHealthy = callbackHealthy;
    input.pluginFaults = hostGraph.getFaultedChainCount();
    input.droppedBuffers = getDroppedBufferCount();
    input.cpuLoad = getAudioCpuLoad();
    input.masterPeak = juce::jmax (getMasterPeak (0), getMasterPeak (1));
    for (int deck = 0; deck < numDecks; ++deck)
    {
        const auto path = getDeckPath (deck);
        if (path.isEmpty()) continue;
        ++input.loadedDecks;
        if (! juce::File (path).existsAsFile()) input.missingMedia = true;
        const auto analysis = getDeckActiveAnalysis (deck);
        if (analysis.detectedBpm > 0.0f && analysis.beatGridSamples.size() >= 4
            && analysis.hasKey()) ++input.analyzedDecks;
    }
    for (int scene = 0; scene < numPerformanceScenes; ++scene)
        if (hasPerformanceScene (scene)) ++input.storedScenes;
    input.looperArmedWithoutSignal = getLiveLooperState() == stemdeck::LiveLooper::State::armed
                                  && input.masterPeak < 1.0e-4f;
    // Recording destinations are selected transactionally at capture time; no
    // stale path is treated as a requirement while idle.
    input.hasRecordingDestination = true;
    return stemdeck::performance::RehearsalCoach::assess (input);
}

stemdeck::performance::EmergencyContinuity::Decision
MainPluginProcessor::evaluateEmergencyContinuity (bool callbackHealthy)
{
    const auto decision = continuityEngine.update (
        { callbackHealthy, getAudioCpuLoad(), getDroppedBufferCount(),
          hostGraph.getFaultedChainCount() }, isAutomaticContinuityEnabled());
    if (decision.engageSafeMode && ! isPerformanceSafeMode())
        setPerformanceSafeMode (true);
    if (decision.reason.isNotEmpty())
    {
        const juce::ScopedLock lock (continuityStatusLock);
        continuityStatus = decision.reason;
    }
    return decision;
}

juce::String MainPluginProcessor::getContinuityStatus() const
{
    const juce::ScopedLock lock (continuityStatusLock);
    return continuityStatus;
}

bool MainPluginProcessor::isDeckSlipEnabled (int deckIndex) const noexcept
{
    return juce::isPositiveAndBelow (deckIndex, numDecks) && deckAt (deckIndex).isSlipEnabled();
}

void MainPluginProcessor::beginDeckLoopRoll (int deckIndex, double lengthSeconds) noexcept
{
    if (! juce::isPositiveAndBelow (deckIndex, numDecks)) return;
    stemdeck::events::Event event;
    event.type = stemdeck::events::EventType::transport;
    event.scope.kind = stemdeck::events::ScopeKind::channel;
    event.scope.channel = channelIdForSlot (deckIndex);
    event.transport.action = stemdeck::events::TransportAction::loopRollOn;
    event.transport.lengthBeats = lengthSeconds
        * juce::jmax (1.0f, getFloatParam (deckIds[(size_t) deckIndex].bpm)) / 60.0;
    eventDispatcher->dispatch (event);
}

void MainPluginProcessor::endDeckLoopRoll (int deckIndex) noexcept
{
    if (! juce::isPositiveAndBelow (deckIndex, numDecks)) return;
    stemdeck::events::Event event;
    event.type = stemdeck::events::EventType::transport;
    event.scope.kind = stemdeck::events::ScopeKind::channel;
    event.scope.channel = channelIdForSlot (deckIndex);
    event.transport.action = stemdeck::events::TransportAction::loopRollOff;
    eventDispatcher->dispatch (event);
}

// ── Seek / beat jump ────────────────────────────────────────────────────────
bool MainPluginProcessor::matchDecksToLeader (int leaderIndex, int quantumBeats, int onlyFollower)
{
    if (! juce::isPositiveAndBelow (leaderIndex, numDecks)) return false;
    const auto leaderAudio = deckAt (leaderIndex).getLoadedAudio();
    if (! leaderAudio) return false;
    // One message-thread transaction: no half-enabled sync block may consume the
    // pending seeks. Source BPMs, analysis and user warp modes are never copied.
    const juce::ScopedLock lock (getCallbackLock());
    const auto leaderGrid = deckGridWithUserMarkers (leaderIndex, getDeckActiveAnalysis (leaderIndex));
    const auto leaderBars = getDeckBarGrid (leaderIndex);
    if (! leaderBars.valid()) return false;
    const double leaderBeat = leaderBars.countAt (deckAt (leaderIndex).getPlayheadReferenceSamples() / leaderAudio->sourceSampleRate);
    const bool alreadyMatched = getBoolParam (deckPrefix (leaderIndex) + "Play")
        && getBoolParam ("beatSync")
        && getBoolParam (deckPrefix (leaderIndex) + "Sync");
    // Lining up songs keeps a shared tempo: it is not only ours.
    const double bpm = alreadyMatched || getTempoLinkPeers() > 0 ? sync.getSnapshot().bpm : leaderGrid.effectiveSourceBpm();
    if (auto* p = apvts.getParameter ("masterBpm")) p->setValueNotifyingHost (p->convertTo0to1 ((float) bpm));
    // Lock the project grid. Which clock drives it (host vs. internal) is the
    // user's "Follow Host Tempo" choice and is deliberately left alone.
    if (auto* p = apvts.getParameter ("beatSync")) p->setValueNotifyingHost (1);
    for (int d = 0; d < numDecks; ++d)
    {
        if (onlyFollower >= 0 && d != leaderIndex && d != onlyFollower) continue;
        const auto audio = deckAt (d).getLoadedAudio();
        if (! audio) continue;
        double target = deckAt (d).getPlayheadReferenceSamples() / audio->sourceSampleRate;
        if (d != leaderIndex)
        {
            // The nearest place on the same beat (4: the same beat of the bar, if both
            // songs have bars of one length).
            const auto bars = getDeckBarGrid (d);
            if (! bars.valid()) continue;
            const double quantum = quantumBeats == 4 && bars.meter == leaderBars.meter ? (double) bars.meter : 1.0;
            const double length = (double) audio->numSourceSamples() / audio->sourceSampleRate;
            const double beat = bars.countAt (target);
            double aligned = beat + std::remainder (leaderBeat - beat, quantum);
            for (int i = 0; i < 64 && bars.secondsAt (aligned) < 0.0; ++i) aligned += quantum;
            if (bars.secondsAt (aligned) >= length && bars.secondsAt (aligned - quantum) >= 0.0) aligned -= quantum;
            target = bars.secondsAt (aligned);
        }
        if (auto* p = apvts.getParameter (deckPrefix (d) + "Sync")) p->setValueNotifyingHost (1);
        // Include the leader at its UNCHANGED position to establish its offset
        // from the project clock; do not jump it to the project clock's origin.
        seekDeckSeconds (d, target);
    }
    return true;
}

void MainPluginProcessor::seekDeckSeconds (int deckIndex, double seconds)
{
    if (! juce::isPositiveAndBelow (deckIndex, numDecks)) return;
    if (deckAt (deckIndex).getLoadedAudio() == nullptr) return;
    stemdeck::events::Event event;
    event.type = stemdeck::events::EventType::transport;
    event.scope.kind = stemdeck::events::ScopeKind::channel;
    event.scope.channel = channelIdForSlot (deckIndex);
    event.transport.action = stemdeck::events::TransportAction::seek;
    event.transport.positionBeats = juce::jmax (0.0, seconds)
        * juce::jmax (1.0f, getFloatParam (deckIds[(size_t) deckIndex].bpm)) / 60.0;
    eventDispatcher->dispatch (event);
}

int MainPluginProcessor::getAutomixRecipeChoice() const
{ return juce::jlimit (0, 3, (int) apvts.state.getProperty ("performanceRecipe", 1)); }

int MainPluginProcessor::getAutomixLengthChoice() const
{ return juce::jlimit (0, 2, (int) apvts.state.getProperty ("performanceLength", 1)); }

int MainPluginProcessor::getMacroProfileChoice() const
{ return juce::jlimit (0, 3, (int) apvts.state.getProperty ("performanceMacro", 0)); }

bool MainPluginProcessor::isStemMorphEnabled() const
{ return (bool) apvts.state.getProperty ("performanceStemMorph", true); }

bool MainPluginProcessor::isAutomaticContinuityEnabled() const
{ return (bool) apvts.state.getProperty ("performanceAutoContinuity", true); }

void MainPluginProcessor::setPerformanceFlowSettings (
    int recipe, int length, bool stemMorph, int macroProfile, bool automaticContinuity)
{
    apvts.state.setProperty ("performanceRecipe", juce::jlimit (0, 3, recipe), nullptr);
    apvts.state.setProperty ("performanceLength", juce::jlimit (0, 2, length), nullptr);
    apvts.state.setProperty ("performanceStemMorph", stemMorph, nullptr);
    apvts.state.setProperty ("performanceMacro", juce::jlimit (0, 3, macroProfile), nullptr);
    apvts.state.setProperty ("performanceAutoContinuity", automaticContinuity, nullptr);
    if (! automaticContinuity) continuityEngine.reset();
}

stemdeck::TransitionPlan MainPluginProcessor::planAutomixTransition (int outDeck, int inDeck) const
{
    stemdeck::AutomixEngine::Options options;
    options.recipe = (stemdeck::TransitionRecipe) getAutomixRecipeChoice();
    static constexpr int lengths[] { 16, 32, 64 };
    options.transitionBeats = lengths[getAutomixLengthChoice()];
    options.stemMorph = isStemMorphEnabled();
    return planAutomixTransition (outDeck, inDeck, options);
}

stemdeck::TransitionPlan MainPluginProcessor::planAutomixTransition (
    int outDeck, int inDeck, const stemdeck::AutomixEngine::Options& requested) const
{
    stemdeck::TransitionPlan plan;
    if (! juce::isPositiveAndBelow (outDeck, numDecks) || ! juce::isPositiveAndBelow (inDeck, numDecks) || outDeck == inDeck)
        return plan;

    const auto aOut = getDeckActiveAnalysis (outDeck);
    const auto aIn  = getDeckActiveAnalysis (inDeck);
    const auto audioOut = deckAt (outDeck).getLoadedAudio();
    const auto audioIn  = deckAt (inDeck).getLoadedAudio();

    std::vector<float> eOut, eIn;
    if (audioOut != nullptr)
        eOut = stemdeck::AutomixEngine::phraseEnergies (audioOut->audio, aOut.sampleRate,
                    stemdeck::AutomixEngine::phraseBoundaries (aOut, 16));
    if (audioIn != nullptr)
        eIn = stemdeck::AutomixEngine::phraseEnergies (audioIn->audio, aIn.sampleRate,
                    stemdeck::AutomixEngine::phraseBoundaries (aIn, 16));

    auto options = requested;
    auto hasCompleteStems = [this] (int deck)
    {
        for (int lane = DeckPlayer::drumsStem; lane <= DeckPlayer::vocalsStem; ++lane)
            if (deckAt (deck).getStemAudio (lane) == nullptr) return false;
        return true;
    };
    // Never wake the expensive real-time separator just to perform an automated
    // blend. Full-mix crossfade is the deterministic fallback until both decks
    // have materialized stems.
    options.stemMorph = options.stemMorph
                     && hasCompleteStems (outDeck) && hasCompleteStems (inDeck);
    plan = stemdeck::AutomixEngine::planTransition (aOut, aIn, eOut, eIn, options);
    if (plan.valid && requested.stemMorph && ! options.stemMorph)
        plan.description << " Full-mix fallback (prepare both stem sets to morph).";
    return plan;
}

stemdeck::TransitionPlan MainPluginProcessor::beginAutomix (int outDeck, int inDeck)
{
    stemdeck::AutomixEngine::Options options;
    options.recipe = (stemdeck::TransitionRecipe) getAutomixRecipeChoice();
    static constexpr int lengths[] { 16, 32, 64 };
    options.transitionBeats = lengths[getAutomixLengthChoice()];
    options.stemMorph = isStemMorphEnabled();
    return beginAutomix (outDeck, inDeck, options);
}

stemdeck::TransitionPlan MainPluginProcessor::beginAutomix (
    int outDeck, int inDeck, const stemdeck::AutomixEngine::Options& options)
{
    stemdeck::TransitionPlan plan = planAutomixTransition (outDeck, inDeck, options);
    if (! plan.valid)
        return plan;

    const auto audioIn = deckAt (inDeck).getLoadedAudio();
    if (audioIn != nullptr && audioIn->sourceSampleRate > 0.0)
        deckAt (inDeck).seekToSamples (plan.inPointSampleB);   // in-point is in source samples

    // Explicit transition routing: the gesture follows these channels regardless of
    // where they happen to sit in the deck row.
    if (auto* p = apvts.getParameter ("transitionFrom"))
        p->setValueNotifyingHost (p->convertTo0to1 ((float) outDeck));
    if (auto* p = apvts.getParameter ("transitionTo"))
        p->setValueNotifyingHost (p->convertTo0to1 ((float) inDeck));

    // Beat-sync so the incoming deck locks to the master grid.
    if (auto* p = apvts.getParameter ("beatSync")) p->setValueNotifyingHost (1.0f);
    if (auto* p = apvts.getParameter (deckPrefix (inDeck) + "Sync")) p->setValueNotifyingHost (1.0f);

    // Start the incoming deck; the outgoing one keeps playing until the blend ends.
    if (auto* p = apvts.getParameter (deckPrefix (inDeck) + "Play")) p->setValueNotifyingHost (1.0f);

    const double bpm = juce::jmax (40.0, (double) getFloatParam ("masterBpm"));
    automixOutDeck.store (outDeck, std::memory_order_relaxed);
    automixInDeck.store (inDeck, std::memory_order_relaxed);
    automixRecipe.store ((int) plan.recipe, std::memory_order_relaxed);
    automixStemMorph.store (plan.stemMorphEnabled, std::memory_order_relaxed);
    automixStartSample.store (transportSampleCounter, std::memory_order_relaxed);
    automixDurationSamples.store (juce::jmax<juce::int64> (1,
        (juce::int64) std::llround ((double) plan.lengthBeats * 60.0 / bpm
                                   * currentSampleRate)), std::memory_order_relaxed);
    automixAudioProgress.store (0.0f, std::memory_order_relaxed);
    automixAudioActive.store (true, std::memory_order_release);
    logPerformanceEvent (recordingSampleCounter.load (std::memory_order_relaxed),
                         "transition", deckNameFor (outDeck), "automix",
                         stemdeck::transitionRecipeName (plan.recipe), getDeckPath (inDeck),
                         plan.description);

    return plan;
}

void MainPluginProcessor::beatJumpDeck (int deckIndex, double bars)
{
    if (! juce::isPositiveAndBelow (deckIndex, numDecks)) return;
    if (deckAt (deckIndex).getLoadedAudio() == nullptr) return;
    stemdeck::events::Event event;
    event.type = stemdeck::events::EventType::transport;
    event.scope.kind = stemdeck::events::ScopeKind::channel;
    event.scope.channel = channelIdForSlot (deckIndex);
    event.transport.action = stemdeck::events::TransportAction::beatJump;
    event.transport.lengthBeats = bars * 4.0;
    eventDispatcher->dispatch (event);
}

// ── Hot cues ────────────────────────────────────────────────────────────────
juce::String MainPluginProcessor::hotCueProperty (int deckIndex, int cueIndex)
{
    return deckPrefix (deckIndex) + "HotCue" + juce::String (cueIndex);
}

void MainPluginProcessor::setHotCue (int deckIndex, int cueIndex, double seconds)
{
    if (! juce::isPositiveAndBelow (deckIndex, numDecks)) return;
    if (! juce::isPositiveAndBelow (cueIndex, numHotCues)) return;
    stemdeck::events::Event event;
    event.type = stemdeck::events::EventType::marker;
    event.scope.kind = stemdeck::events::ScopeKind::channel;
    event.scope.channel = channelIdForSlot (deckIndex);
    event.marker.index = (std::uint8_t) cueIndex;
    event.marker.atBeat = seconds
        * juce::jmax (1.0f, getFloatParam (deckIds[(size_t) deckIndex].bpm)) / 60.0;
    eventDispatcher->dispatch (event);
}

void MainPluginProcessor::clearHotCue (int deckIndex, int cueIndex)
{
    if (! juce::isPositiveAndBelow (deckIndex, numDecks)) return;
    if (! juce::isPositiveAndBelow (cueIndex, numHotCues)) return;
    stemdeck::events::Event event;
    event.type = stemdeck::events::EventType::marker;
    event.scope.kind = stemdeck::events::ScopeKind::channel;
    event.scope.channel = channelIdForSlot (deckIndex);
    event.marker.index = (std::uint8_t) cueIndex;
    event.marker.atBeat = -1.0;
    eventDispatcher->dispatch (event);
}

double MainPluginProcessor::getHotCue (int deckIndex, int cueIndex) const
{
    if (! juce::isPositiveAndBelow (deckIndex, numDecks)) return -1.0;
    if (! juce::isPositiveAndBelow (cueIndex, numHotCues)) return -1.0;
    const auto val = apvts.state.getProperty (hotCueProperty (deckIndex, cueIndex), -1.0);
    return (double) val;
}

void MainPluginProcessor::jumpToHotCue (int deckIndex, int cueIndex)
{
    const double seconds = getHotCue (deckIndex, cueIndex);
    if (seconds >= 0.0)
        seekDeckSeconds (deckIndex, seconds);
}

// ── Intro / Outro markers ────────────────────────────────────────────────────
void MainPluginProcessor::setIntroEnd (int d, double s)
{
    if (juce::isPositiveAndBelow (d, numDecks))
        apvts.state.setProperty (deckPrefix (d) + "IntroEnd", s, nullptr);
}
double MainPluginProcessor::getIntroEnd (int d) const
{
    if (! juce::isPositiveAndBelow (d, numDecks)) return -1.0;
    return (double) apvts.state.getProperty (deckPrefix (d) + "IntroEnd", -1.0);
}
void MainPluginProcessor::clearIntroEnd (int d)   { setIntroEnd (d, -1.0); }

void MainPluginProcessor::setOutroStart (int d, double s)
{
    if (juce::isPositiveAndBelow (d, numDecks))
        apvts.state.setProperty (deckPrefix (d) + "OutroStart", s, nullptr);
}
double MainPluginProcessor::getOutroStart (int d) const
{
    if (! juce::isPositiveAndBelow (d, numDecks)) return -1.0;
    return (double) apvts.state.getProperty (deckPrefix (d) + "OutroStart", -1.0);
}
void MainPluginProcessor::clearOutroStart (int d) { setOutroStart (d, -1.0); }

// ── Crossfader side assignment ────────────────────────────────────────────────
// Crossfader side is read PER CHANNEL PER BLOCK on the audio thread. It used to be
// stored only as an APVTS ValueTree property, so the read did two forbidden things:
// it built the property-id String (an allocation — measured at ~16 allocs/block, the
// dominant RT-safety violation), and it touched a ValueTree that the message thread
// can mutate concurrently. The tree stays the persisted home; this atomic mirror is
// what the audio thread reads.
void MainPluginProcessor::setDeckCfSide (int d, int side)
{
    if (! juce::isPositiveAndBelow (d, numDecks)) return;
    stemdeck::events::Scope sc;
    sc.kind    = stemdeck::events::ScopeKind::channel;
    sc.channel = channelIdForSlot (d);
    eventDispatcher->dispatchParam (sc, stemdeck::events::ParamId::cfSide,
                                    (double) juce::jlimit (0, 2, side));
}

void MainPluginProcessor::applyDeckCfSide (int d, int side)
{
    if (! juce::isPositiveAndBelow (d, numDecks))
        return;
    const int clamped = juce::jlimit (0, 2, side);
    cfSideCache[(size_t) d].store (clamped, std::memory_order_relaxed);
    apvts.state.setProperty (deckPrefix (d) + "CfSide", clamped, nullptr);
}

int MainPluginProcessor::getDeckCfSide (int d) const
{
    if (! juce::isPositiveAndBelow (d, numDecks))
        return d % 2 == 0 ? 0 : 2;
    return cfSideCache[(size_t) d].load (std::memory_order_relaxed);
}

// Message thread: re-seed the atomics from the tree after a state load.
void MainPluginProcessor::refreshCfSideCache()
{
    // Direct, NOT dispatched: loading a session is not a gesture the user performed,
    // and recording it into a capture would inject phantom events.
    for (int d = 0; d < numDecks; ++d)
        cfSideCache[(size_t) d].store (
            juce::jlimit (0, 2, (int) apvts.state.getProperty (deckPrefix (d) + "CfSide",
                                                              d % 2 == 0 ? 0 : 2)),
            std::memory_order_relaxed);
}

// ── Loop region ──────────────────────────────────────────────────────────────
void MainPluginProcessor::setDeckLoopSeconds (int deckIndex, double inSeconds, double outSeconds)
{
    if (! juce::isPositiveAndBelow (deckIndex, numDecks)) return;
    const auto audio = deckAt (deckIndex).getLoadedAudio();
    if (audio == nullptr || audio->sourceSampleRate <= 0.0) return;
    stemdeck::events::Event event;
    event.type = stemdeck::events::EventType::transport;
    event.scope.kind = stemdeck::events::ScopeKind::channel;
    event.scope.channel = channelIdForSlot (deckIndex);
    event.transport.action = stemdeck::events::TransportAction::loopSet;
    const double beatsPerSecond = juce::jmax (
        1.0f, getFloatParam (deckIds[(size_t) deckIndex].bpm)) / 60.0;
    event.transport.positionBeats = juce::jmax (0.0, inSeconds) * beatsPerSecond;
    event.transport.lengthBeats = juce::jmax (0.0, outSeconds - inSeconds)
        * beatsPerSecond;
    eventDispatcher->dispatch (event);
}

void MainPluginProcessor::setDeckLoopActive (int deckIndex, bool active)
{
    if (! juce::isPositiveAndBelow (deckIndex, numDecks)) return;
    stemdeck::events::Event event;
    event.type = stemdeck::events::EventType::transport;
    event.scope.kind = stemdeck::events::ScopeKind::channel;
    event.scope.channel = channelIdForSlot (deckIndex);
    event.transport.action = active ? stemdeck::events::TransportAction::loopOn
                                    : stemdeck::events::TransportAction::loopOff;
    eventDispatcher->dispatch (event);
}

void MainPluginProcessor::clearDeckLoop (int deckIndex)
{
    if (! juce::isPositiveAndBelow (deckIndex, numDecks)) return;
    stemdeck::events::Event event;
    event.type = stemdeck::events::EventType::transport;
    event.scope.kind = stemdeck::events::ScopeKind::channel;
    event.scope.channel = channelIdForSlot (deckIndex);
    event.transport.action = stemdeck::events::TransportAction::loopClear;
    eventDispatcher->dispatch (event);
}

bool MainPluginProcessor::isDeckLoopActive (int deckIndex) const
{
    if (! juce::isPositiveAndBelow (deckIndex, numDecks)) return false;
    return deckAt (deckIndex).isLoopActive();
}

double MainPluginProcessor::getDeckLoopInSeconds (int deckIndex) const
{
    if (! juce::isPositiveAndBelow (deckIndex, numDecks)) return -1.0;
    const auto audio = deckAt (deckIndex).getLoadedAudio();
    if (audio == nullptr || audio->sourceSampleRate <= 0.0) return -1.0;
    const double s = deckAt (deckIndex).getLoopInSamples();
    return s < 0.0 ? -1.0 : s / audio->sourceSampleRate;
}

double MainPluginProcessor::getDeckLoopOutSeconds (int deckIndex) const
{
    if (! juce::isPositiveAndBelow (deckIndex, numDecks)) return -1.0;
    const auto audio = deckAt (deckIndex).getLoadedAudio();
    if (audio == nullptr || audio->sourceSampleRate <= 0.0) return -1.0;
    const double s = deckAt (deckIndex).getLoopOutSamples();
    return s < 0.0 ? -1.0 : s / audio->sourceSampleRate;
}

// ── Tap tempo ────────────────────────────────────────────────────────────────
void MainPluginProcessor::tapTempo()
{
    const juce::int64 now = juce::Time::currentTimeMillis();
    // Drop taps older than 3 seconds.
    tapTimes.erase (std::remove_if (tapTimes.begin(), tapTimes.end(),
                                    [now] (juce::int64 t) { return (now - t) > 3000; }),
                    tapTimes.end());
    tapTimes.push_back (now);

    if (tapTimes.size() < 2) return;

    double avgInterval = 0.0;
    for (size_t i = 1; i < tapTimes.size(); ++i)
        avgInterval += (double) (tapTimes[i] - tapTimes[i - 1]);
    avgInterval /= (double) (tapTimes.size() - 1);

    const float bpm = (float) juce::jlimit (40.0, 240.0, 60000.0 / avgInterval);
    if (auto* p = dynamic_cast<juce::AudioParameterFloat*> (apvts.getParameter ("masterBpm")))
        p->setValueNotifyingHost (p->getNormalisableRange().convertTo0to1 (bpm));
}
