#include "MainPluginProcessorInternal.h"
#include "PerformanceLogTypes.h"
#include "ChannelNaming.h"
#if SATTARI_STEMDECK_NATIVE_MOBILE
#include "MobilePluginEditor.h"
#else
#include "MainPluginEditor.h"
#endif

// Construction, the channel list, parameter layout and the audio callback.
// The rest of the processor is split by concern into MainPluginProcessor_*.cpp.

using namespace stemdeck::processor_detail;


// Constructed before anything can dispatch. applyEvent is a member, so the
// dispatcher can be handed a stable callable for the processor's whole lifetime.
MainPluginProcessor::MainPluginProcessor()
    : AudioProcessor (BusesProperties().withInput ("Mic / Input", juce::AudioChannelSet::stereo(), true)
                                       .withOutput ("Output", juce::AudioChannelSet::stereo(), true)
                                       .withOutput ("Headphones / Cue", juce::AudioChannelSet::stereo(), false)),
      apvts (*this, nullptr, "PARAMETERS", createParameterLayout())
{
    // The dispatcher's applier is a member function, so it stays valid for the
    // processor's whole lifetime and is the same callable live and on replay.
    eventDispatcher = std::make_unique<stemdeck::events::Dispatcher> (
        [this] (const stemdeck::events::Event& e) { applyEvent (e); });
    eventDispatcher->setBlockLatch ([this] (const stemdeck::events::Event& e, stemdeck::events::Dispatcher::LatchContext& c) { return prepareBlockEvent (e, c); },
                                    [this] (const stemdeck::events::Event& e, const stemdeck::events::Dispatcher::LatchContext& c) { applyBlockEvent (e, c); });

    // Listen to the full stable parameter surface. mapApvtsId() decides at change
    // time whether the bank currently belongs to a channel. Registering only the
    // banks active during construction would make future live-added channels
    // invisible to capture.
    for (auto* p : getParameters())
        if (auto* wid = dynamic_cast<juce::AudioProcessorParameterWithID*> (p))
            apvts.addParameterListener (wid->paramID, this);

    formatManager.registerBasicFormats();
#if JUCE_USE_MP3AUDIOFORMAT
    formatManager.registerFormat (new juce::MP3AudioFormat(), true);
#endif
    apvts.state.setProperty ("schema", "SattariStemDeck.v0.3.8", nullptr);

    // Bootstrap the channel list: numDecks TrackDeck channels, so every existing
    // deck-indexed call site keeps working while add/remove is layered on top.
    channels.reserve ((size_t) kMaxChannels);
    for (int i = 0; i < kDefaultChannels; ++i)
        channels.push_back (makeChannel (i, ChannelType::trackDeck));
    publishChannels();

    for (int i = 0; i < numDecks; ++i)
    {
        liveKeyPitchClass[(size_t) i].store (-1, std::memory_order_relaxed);
        liveKeyIsMinor[(size_t) i].store (0, std::memory_order_relaxed);
        liveKeyConfidence[(size_t) i].store (0.0f, std::memory_order_relaxed);
        stemRestoreGain[(size_t) i].fill (100.0f);
        stemSoloLane[(size_t) i] = -1;
        deckHotCueRequested[(size_t) i].store (-1, std::memory_order_relaxed);
    }
    for (auto& deck : deckLoadGeneration)
        for (auto& lane : deck)
            lane.store (0, std::memory_order_relaxed);
    for (auto& pad : padLoadGeneration)
        pad.store (0, std::memory_order_relaxed);
    cacheDeckParamIds();
    // Neural analysis models are intentionally not opened here. Hosts create
    // processors while scanning and restoring projects; eagerly opening the large
    // ONNX sessions charged every instance before any track requested analysis.
    // The first analysis worker opens each model once instead.
    buildMidiTargets();
    // Service audio-thread deferred controller actions independently of the editor.
    // The former editor-owned call made Play/Cue/Pad mappings stop working as soon
    // as a performer closed the plug-in window. 30 Hz keeps control latency below a
    // visual frame while doing no DSP work here.
    startTimerHz (30);
}

// ── Channel accessors ────────────────────────────────────────────────────────
// No dynamic_cast: ChannelBody::trackDeckPlayer() is a virtual returning nullptr for
// non-TrackDeck bodies, so this is safe to call from the audio thread.
DeckPlayer& MainPluginProcessor::deckAt (int deckSlot) noexcept
{
    for (auto& ch : channels)
        if (ch != nullptr && ch->slotIndex == deckSlot)
            if (auto* body = ch->getBody())
                if (auto* dp = body->trackDeckPlayer())
                    return *dp;
    return nullDeck;
}

const DeckPlayer& MainPluginProcessor::deckAt (int deckSlot) const noexcept
{
    return const_cast<MainPluginProcessor*> (this)->deckAt (deckSlot);
}

void MainPluginProcessor::publishChannels()
{
    // A channel added during an offline render waits for its disk reads like the rest.
    for (int i = 0; i < kMaxChannels; ++i) deckAt (i).setOfflineReads (isNonRealtime());
    // Does any channel need the live device input? (drives mic capture in processBlock)
    bool anyInput = false;
    for (auto& id : channelIdBySlot)
        id.store (-1, std::memory_order_relaxed);
    for (auto& c : channels)
        if (c != nullptr)
        {
            if (juce::isPositiveAndBelow (c->slotIndex, kMaxChannels))
                channelIdBySlot[(size_t) c->slotIndex].store (
                    c->id, std::memory_order_release);
            if (c->type() == ChannelType::input)
                anyInput = true;
        }
    hasInputChannels.store (anyInput, std::memory_order_relaxed);

    channelGraph.mutate ([this] (std::vector<std::shared_ptr<Channel>>& v) { v = channels; });
}

// Build a fully-wired channel for slot `index` (frame hook included), so the
// constructor bootstrap and runtime addChannel() stay identical.
std::shared_ptr<Channel> MainPluginProcessor::makeChannel (int index, ChannelType type, ChannelID requestedId)
{
    std::unique_ptr<ChannelBody> body;
    juce::String defaultName;
    switch (type)
    {
        case ChannelType::input:
            body = std::make_unique<InputBody>();          defaultName = "Input";      break;
        case ChannelType::midiInstrument:
            body = std::make_unique<MidiInstrumentBody>(); defaultName = "Instrument"; break;
        case ChannelType::sampler:
            body = std::make_unique<SamplerBody>(); defaultName = "Sampler"; break;
        case ChannelType::pluginHost:
            return {}; // reserved schema values have no renderable body yet
        case ChannelType::trackDeck:
        {
            auto tdb = std::make_unique<TrackDeckBody>();
            // Per-stem plugin chains. Only the four real decks have them; a TrackDeck
            // beyond deck D has no stem chains and simply gets no hook.
            if (index < HostGraph::kNumDecks)
            {
                const int deckIdx = index;
                tdb->onStemFx = [this, deckIdx] (int stemIndex, juce::AudioBuffer<float>& stem)
                {
                    if (currentBlockMidi == nullptr) return;
                    hostGraph.processChain (HostGraph::stemChain (deckIdx, stemIndex), stem, *currentBlockMidi);
                };
            }
            const int deckSlot = index;
            tdb->onPreFaderCapture = [this, deckSlot] (
                juce::AudioBuffer<float>& source, int numSamples)
            {
                // Track cue is true pre-fader audition: turning the channel
                // fader down must not prevent preparation in headphones.
                // Held back to the master's timing (CueDelay.h).
                if(currentCueOutput&&channelCue[(size_t)deckSlot].load()&&!musicalScenes.ownsChannel(deckSlot)
                   &&juce::isPositiveAndBelow(deckSlot,kMaxChannels))
                    cueDelay.add(source,numSamples,cuePreFaderDelay[(size_t)deckSlot],.7f);
                if (captureCurrentBlock && juce::isPositiveAndBelow (deckSlot, kMaxChannels))
                    deckSourceRecorders[(size_t) deckSlot].captureBlock (source, false, numSamples);
                else if (rollingBlockNow)
                    rollingAudio.write (stemdeck::capture::RollingAudio::firstChannel + deckSlot, rollingBlockAt, source, numSamples);
            };
            tdb->onDrive = [this, deckSlot] (stemdeck::stemprint::DriveRecord r, int numSamples,
                                             const DeckPlayer::LoadedAudio* track)
            {
                if (! captureCurrentBlock && ! rollingBlockNow) return;
                r.sample = captureCurrentBlock ? recordingSampleCounter.load (std::memory_order_relaxed) : rollingBlockAt;
                r.send = currentSendGain[(size_t) deckSlot];     // mute, solo and crossfader
                r.level *= r.send;
                (captureCurrentBlock ? driveLog : rollingDrive).note (deckSlot, r, numSamples, track);
            };
            body = std::move (tdb);
            defaultName = deckLabel (index);
            break;
        }
    }

    const ChannelID assignedId = requestedId >= 0 ? requestedId : nextChannelId++;
    nextChannelId = juce::jmax (nextChannelId, assignedId + 1);
    auto ch = std::make_shared<Channel> (assignedId, std::move (body));
    ch->name      = defaultName;
    ch->slotIndex = index;
    ch->cfSide    = type != ChannelType::trackDeck ? CrossfaderSide::center
                  : (index % 2 == 0) ? CrossfaderSide::ac : CrossfaderSide::bd;

    const int i = index;
    const auto* inputBody = type == ChannelType::input ? static_cast<InputBody*> (ch->getBody()) : nullptr;
    ch->onPostBody = [this, i, inputBody, assignedId, type] (juce::AudioBuffer<float>& buf, int numSamples)
    {
        // A phrase can claim a microphone slot without opening the live input.
        // Before its exact launch boundary, monitored-off input stays silent.
        if(inputBody&&!inputBody->contributesToMonitorMix()&&musicalScenes.ownsChannel(i))buf.clear(0,numSamples);
        const bool phrase = musicalScenes.renderChannel(i,assignedId,buf);
        if (phrase && captureCurrentBlock) sceneTouchedTake[(size_t)i].store(true);
        if (phrase && rollingBlockNow) rollingSceneAt[(size_t)i].store(rollingBlockAt);
        if (!phrase && currentBlockMidi != nullptr
            && (inputBody == nullptr || ! inputBody->bypassChannelLatency())
            && i < HostGraph::kNumChannelChains)
            hostGraph.processChain (
                HostGraph::channelChain (i), buf, *currentBlockMidi);

        if (i < kMaxChannels)
        {
            if (currentCueOutput != nullptr && channelCue[(size_t)i].load() && (type!=ChannelType::trackDeck||phrase))
                cueDelay.add (buf, numSamples, cuePostChainDelay[(size_t) i], .7f);
            const float send=channelSend[(size_t)i].load()*currentSendGain[(size_t)i];
            if(send>0 && sendBus.getNumSamples()>=numSamples)
                for(int c=0;c<juce::jmin(sendBus.getNumChannels(),buf.getNumChannels());++c)
                    sendBus.addFrom(c,0,buf,c,0,numSamples,send);
            if (captureCurrentBlock)
            {
                if(type!=ChannelType::input||phrase)
                {
                    for(int c=0;c<juce::jmin(buf.getNumChannels(),printedRouteScratch.getNumChannels());++c)
                        printedRouteScratch.copyFrom(c,0,buf.getReadPointer(c),numSamples,currentSendGain[(size_t)i]);
                    deckPrintedRecorders[(size_t)i].captureBlock(printedRouteScratch,false,numSamples);
                }
                else deckPrintedRecorders[(size_t) i].captureBlock (
                    buf, inputBody != nullptr && ! inputBody->isRecordArmed(), numSamples);
            }
            else if (rollingBlockNow && type != ChannelType::trackDeck)
            {
                // As a take prints it: an input as it plays (silent when not armed),
                // anything else with mute, solo and the crossfader in.
                const int lane = stemdeck::capture::RollingAudio::firstChannel + i;
                if (type != ChannelType::input || phrase)
                {
                    for (int c = 0; c < juce::jmin (buf.getNumChannels(), printedRouteScratch.getNumChannels()); ++c)
                        printedRouteScratch.copyFrom (c, 0, buf.getReadPointer (c), numSamples, currentSendGain[(size_t) i]);
                    rollingAudio.write (lane, rollingBlockAt, printedRouteScratch, numSamples);
                }
                else if (inputBody == nullptr || inputBody->isRecordArmed())
                    rollingAudio.write (lane, rollingBlockAt, buf, numSamples);
            }
            const float meterFall = std::pow (10.0f, -1.2f * (float) numSamples / (float) juce::jmax (1.0, currentSampleRate));
            for (int c = 0; c < 2 && c < buf.getNumChannels(); ++c)
            {
                const float blockPeak = buf.getMagnitude (c, 0, numSamples);
                auto& meter = channelMeter[(size_t) i][(size_t) c];
                meter.store (juce::jmax (std::isfinite (blockPeak) ? blockPeak : 0.0f, meter.load (std::memory_order_relaxed) * meterFall), std::memory_order_relaxed);
                const float previous  = deckPeak[(size_t) i][(size_t) c].load (std::memory_order_relaxed);
                deckPeak[(size_t) i][(size_t) c].store (juce::jmax (blockPeak, previous * 0.86f),
                                                        std::memory_order_relaxed);
            }
        }
    };
    return ch;
}

// Rebuild the channel list from persisted state. State with no <CHANNELS> child
// predates the channel architecture and restores as numDecks TrackDeck channels,
// so old sessions/presets open unchanged.
void MainPluginProcessor::restoreChannelsFromState()
{
    auto chTree = apvts.state.getChildWithName ("CHANNELS");

    std::vector<std::shared_ptr<Channel>> rebuilt;
    nextChannelId = 0;
    if (chTree.isValid() && chTree.getNumChildren() > 0)
    {
        for (int i = 0; i < chTree.getNumChildren() && (int) rebuilt.size() < kMaxChannels; ++i)
        {
            const auto c = chTree.getChild (i);
            const int slot = juce::jlimit (0, kMaxChannels - 1, (int) c.getProperty ("slot", i));
            const ChannelID id = (ChannelID) (juce::int64) c.getProperty ("id", (juce::int64) -1);
            auto ch = makeChannel (slot,
                                   channelTypeFromId (c.getProperty ("type", "trackDeck").toString()),
                                   id);
            if(!ch)continue;
            const auto name = c.getProperty ("name").toString();
            if (name.isNotEmpty()) ch->name = name;
            channelCue[(size_t)slot].store((bool)c.getProperty("cue",false));
            channelSend[(size_t)slot].store(juce::jlimit(0.f,1.f,(float)c.getProperty("send",0.f)));
            if(auto* sampler=dynamic_cast<SamplerBody*>(ch->getBody()))
            {
                sampler->setRootNote((int)c.getProperty("samplerRoot",60));
                sampler->setMidiChannel((int)c.getProperty("instMidiChannel",0));
                sampler->setGain((float)c.getProperty("instGain",1.f));
                sampler->setOneShot((bool)c.getProperty("samplerOneShot",false));
            }
            if(auto* instrument=dynamic_cast<MidiInstrumentBody*>(ch->getBody()))
            {
                instrument->setMidiChannel((int)c.getProperty("instMidiChannel",0));
                instrument->setGain((float)c.getProperty("instGain",1.f));
            }
            if (auto* input = dynamic_cast<InputBody*> (ch->getBody()))
            {
                input->setInputGain ((float) c.getProperty ("inputGain", 1.0f));
                input->setSourceChannel ((int) c.getProperty ("inputSource", -1));
                input->setRecordArmed ((bool) c.getProperty ("inputArmed", true));
                input->setLowLatency ((bool) c.getProperty ("inputLowLatency", false));
                input->setLowDb ((float) c.getProperty ("inputLow", 0.0f));
                input->setMidDb ((float) c.getProperty ("inputMid", 0.0f));
                input->setHighDb ((float) c.getProperty ("inputHigh", 0.0f));
                input->setFilter ((float) c.getProperty ("inputFilter", 0.5f));
                input->setReverbMix ((float) c.getProperty ("inputReverb", 0.0f));
                input->setEchoMix ((float) c.getProperty ("inputEcho", 0.0f));
                input->setCompThreshold ((float)c.getProperty("inputCompThreshold",-18.0f));
                input->setCompRatio ((float)c.getProperty("inputCompRatio",1.0f));
                input->setCompAttack ((float)c.getProperty("inputCompAttack",5.0f));
                input->setCompRelease ((float)c.getProperty("inputCompRelease",100.0f));
                input->setMonitorEnabled (false); // restoring a set must never open speakers
            }
            ch->cfSide = (CrossfaderSide) (int) c.getProperty (
                "cfSide", (int) ch->cfSide.load (std::memory_order_relaxed));
            rebuilt.push_back (std::move (ch));
        }
    }

    if (rebuilt.empty())
        for (int i = 0; i < kDefaultChannels; ++i)
            rebuilt.push_back (makeChannel (i, ChannelType::trackDeck));

    // setStateInformation() may run after prepareToPlay(), but AudioProcessor's
    // getBlockSize() is not guaranteed to mirror a direct prepareToPlay call (and
    // some wrappers report zero while restoring state). Preparing rebuilt channels
    // with that value produced one-sample scratch buffers: their RT guard then
    // rejected every normal device block, leaving the transport UI running while
    // the playhead and audio remained completely silent. Use the values captured
    // by prepareToPlay, with a safe pre-prepare fallback.
    const int restoreBlockSize = preparedBlockSize > 0 ? preparedBlockSize
                                                       : juce::jmax (1, getBlockSize());
    const int restoreOutputChannels = juce::jmax (1, getChannelCountOfBus (false, 0));
    for (auto& ch : rebuilt)
        ch->prepare (currentSampleRate > 0.0 ? currentSampleRate : 44100.0,
                     restoreBlockSize,
                     restoreOutputChannels);

    channels = std::move (rebuilt);
    publishChannels();
}

int MainPluginProcessor::channelIndexForId (ChannelID id) const noexcept
{
    for (int i = 0; i < (int) channels.size(); ++i)
        if (channels[(size_t) i] != nullptr && channels[(size_t) i]->id == id)
            return i;
    return -1;
}

ChannelID MainPluginProcessor::channelIdForIndex (int index) const noexcept
{
    if (juce::isPositiveAndBelow (index, (int) channels.size())
        && channels[(size_t) index] != nullptr)
        return channels[(size_t) index]->id;
    return -1;
}

ChannelID MainPluginProcessor::channelIdForSlot (int slot) const noexcept
{
    return juce::isPositiveAndBelow (slot, kMaxChannels)
               ? channelIdBySlot[(size_t) slot].load (std::memory_order_acquire)
               : -1;
}

int MainPluginProcessor::channelSlotForId (ChannelID id) const noexcept
{
    for (int slot = 0; slot < kMaxChannels; ++slot)
        if (channelIdBySlot[(size_t) slot].load (
                std::memory_order_acquire) == id)
            return slot;
    return -1;
}

// ── Plugin delay compensation (spec §3.3) ───────────────────────────────────
// A channel whose FX chain reports latency arrives late. Delay every OTHER channel
// by the difference so they all land aligned at the master bus, and tell the host
// our total latency so it can compensate the plugin as a whole.
//
// Live-input channels are deliberately EXCLUDED from being held back: adding delay
// to a mic a performer is monitoring makes it unusable (§3.3 — the monitoring path
// and the compensated mix path are in tension, and monitoring wins for a live tool).
void MainPluginProcessor::refreshLatencyCompensation()
{
    // Cache each channel's FX-chain latency (querying the graph takes a lock, so it
    // can only happen here on the message thread). The per-block alignment in
    // processBlock then combines it with the body's LIVE latency — key-lock toggles
    // RubberBand's latency on and off at runtime, so it cannot be cached here.
    int maxChainLatency = 0;
    for (size_t i = 0; i < channels.size(); ++i)
    {
        if (channels[i] == nullptr) continue;
        const int chainIndex = channels[i]->slotIndex;
        int lat = chainIndex < HostGraph::kNumChannelChains
                ? hostGraph.getChainLatencySamples (
                      HostGraph::channelChain (chainIndex)) : 0;

        // Per-stem chains: publish each stem's latency to the deck body so it can align
        // the four stems before summing, and fold the SLOWEST stem into this channel's
        // latency — that is what the deck's output is actually delayed by.
        if (chainIndex < HostGraph::kNumDecks)
            if (auto* tdb = dynamic_cast<TrackDeckBody*> (channels[i]->getBody()))
            {
                bool hasStemPlugins = false;
                for (int st = 0; st < HostGraph::kNumStemsPerDeck; ++st)
                {
                    const auto stemChain = HostGraph::stemChain (chainIndex, st);
                    tdb->setStemChainLatency (st, hostGraph.getChainLatencySamples (
                        stemChain));
                    hasStemPlugins = hasStemPlugins
                        || hostGraph.getChainPluginCount (stemChain) > 0;
                }
                tdb->setStemPluginProcessingRequired (hasStemPlugins);
                lat += tdb->getMaxStemChainLatency();
            }

        channels[i]->setChainLatencySamples (lat);
        maxChainLatency = juce::jmax (maxChainLatency, lat);
    }

    // Report to the host. Body (time-stretch) latency varies with key-lock, so the
    // reported figure is the stable chain+master part.
    const int masterLat = hostGraph.getChainLatencySamples (HostGraph::Chain::master);
    masterChainLatencyCached.store (masterLat, std::memory_order_relaxed);
    // The master limiter looks ahead (MasterLimiter.h); its delay is on every output.
    setLatencySamples (maxChainLatency + masterLat + outputLimiter.getLatencySamples());
}

int MainPluginProcessor::addChannel (ChannelType type)
{
    if(isMasterRecording())return -1; // capture file/identity layout is pinned for the take
    // These enum values are reserved in the session schema but do not yet have
    // concrete ChannelBody implementations. Refuse them instead of silently
    // constructing a TrackDeckBody and persisting the wrong type.
    if (type == ChannelType::pluginHost)
        return -1;

    if ((int) channels.size() >= kMaxChannels)
        return -1;   // parameter pool exhausted

    std::array<bool, kMaxChannels> slotUsed {};
    for (const auto& existing : channels)
        if (existing != nullptr
            && juce::isPositiveAndBelow (
                existing->slotIndex, kMaxChannels))
            slotUsed[(size_t) existing->slotIndex] = true;
    int slot = -1;
    for (int candidate = 0; candidate < kMaxChannels; ++candidate)
        if (! slotUsed[(size_t) candidate])
        {
            slot = candidate;
            break;
        }
    if (slot < 0)
        return -1;
    // TrackDeck has a fixed APVTS bank and full performance surface for A..D.
    // Do not create a fifth silent/invisible deck until the parameter model itself
    // is dynamically extensible.
    if (type == ChannelType::trackDeck && slot >= numDecks)
        return -1;

    stemdeck::events::Event event;
    event.type = stemdeck::events::EventType::channelAdd;
    event.channelAdd.id = nextChannelId;
    switch (type)
    {
        case ChannelType::input:
            event.channelAdd.kind =
                stemdeck::events::ChannelKind::input; break;
        case ChannelType::midiInstrument:
            event.channelAdd.kind =
                stemdeck::events::ChannelKind::midiInstrument; break;
        case ChannelType::sampler:
            event.channelAdd.kind =
                stemdeck::events::ChannelKind::sampler; break;
        case ChannelType::pluginHost:
            event.channelAdd.kind =
                stemdeck::events::ChannelKind::pluginHost; break;
        case ChannelType::trackDeck:
        default:
            event.channelAdd.kind =
                stemdeck::events::ChannelKind::trackDeck; break;
    }
    event.channelAdd.slotIndex = (std::uint8_t) slot;
    eventDispatcher->dispatch (event);
    return channelIndexForId (event.channelAdd.id);
}

juce::String MainPluginProcessor::whyChannelCannotBeAdded (ChannelType type) const
{
    if (isMasterRecording())
        return "A channel can't be added while a take is recording. Stop the take, then add it.";
    if (type == ChannelType::pluginHost)
        return "That kind of channel isn't available yet.";
    if ((int) channels.size() >= kMaxChannels)
        return "All " + juce::String (kMaxChannels) + " channels are in use. Remove one to add another.";
    return {};
}

juce::String MainPluginProcessor::whyChannelCannotBeRemoved (int index) const
{
    if (isMasterRecording())
        return "A channel can't be removed while a take is recording. Stop the take, then remove it.";
    if (! juce::isPositiveAndBelow (index, (int) channels.size()))
        return "That channel no longer exists.";
    if (channels.size() <= 1)
        return "The last channel can't be removed.";
    return {};
}

bool MainPluginProcessor::removeChannel (int index)
{
    if(isMasterRecording())return false;
    if (! juce::isPositiveAndBelow (index, (int) channels.size()) || channels.size() <= 1)
        return false;   // always keep at least one channel

    stemdeck::events::Event event;
    event.type = stemdeck::events::EventType::channelRemove;
    event.channelRemove.id = channels[(size_t) index]->id;
    eventDispatcher->dispatch (event);
    return channelIndexForId (event.channelRemove.id) < 0;
}

ChannelType MainPluginProcessor::getChannelType (int index) const
{
    if (juce::isPositiveAndBelow (index, (int) channels.size()))
        if (auto& ch = channels[(size_t) index])
            return ch->type();
    return ChannelType::trackDeck;
}

ChannelBody* MainPluginProcessor::getChannelBody (int index) const
{
    if (juce::isPositiveAndBelow (index, (int) channels.size()))
        if (auto& ch = channels[(size_t) index])
            return ch->getBody();
    return nullptr;
}

float MainPluginProcessor::getChannelActivity (int index) const noexcept
{
    if (! juce::isPositiveAndBelow (index, (int) channels.size())
        || channels[(size_t) index] == nullptr)
        return 0.0f;
    if (channels[(size_t) index]->type() == ChannelType::trackDeck)
    {
        const int slot = channels[(size_t) index]->slotIndex;
        if (juce::isPositiveAndBelow (slot, numDecks))
            return juce::jmax (getDeckPeak (slot, 0), getDeckPeak (slot, 1));
    }
    if (auto* input = dynamic_cast<InputBody*> (channels[(size_t) index]->getBody()))
        return input->getInputPeak();
    if (auto* instrument = dynamic_cast<MidiInstrumentBody*> (
            channels[(size_t) index]->getBody()))
        return instrument->isActive() ? 0.62f : 0.0f;
    return 0.0f;
}


void MainPluginProcessor::cacheDeckParamIds()
{
    for (int i = 0; i < kMaxChannels; ++i)
    {
        const auto d = deckPrefix (i);
        auto& p = deckIds[(size_t) i];
        p.bpm = d + "Bpm";  p.beatOffset = d + "BeatOffset";  p.downbeat = d + "Downbeat";
        p.tempoInterp = d + "TempoInterpretation";  p.syncMode = d + "SyncMode";
        p.deckSync = d + "Sync";
        p.keyTarget = d + "KeyTarget";  p.keyMatch = d + "KeyMatch";  p.pitch = d + "Pitch";
        p.play = d + "Play";  p.liveKey = d + "LiveKey";  p.keyLock = d + "KeyLock";
        p.volume = d + "Volume";  p.fader = d + "Fader";
        p.low = d + "Low";  p.mid = d + "Mid";  p.high = d + "High";  p.filter = d + "Filter";
        p.revMix = d + "RevMix";  p.echoMix = d + "EchoMix";
        p.displayName = deckNameFor (i);
        for (int lane = 0; lane < DeckPlayer::numStemLanes; ++lane)
        {
            const auto s = d + "Stem" + DeckPlayer::stemLaneId (lane);
            p.stemGain [(size_t) lane] = s + "Gain";
            p.stemPitch[(size_t) lane] = s + "Pitch";
            p.stemFilt [(size_t) lane] = s + "Filt";
            p.stemSend [(size_t) lane] = s + "Send";
        }
    }

    // Pad gains: resolve the atomics once so processBlock never builds a String.
    for (int i = 0; i < PadBank::numPads; ++i)
        padGainParams[(size_t) i] = apvts.getRawParameterValue ("pad" + juce::String (i + 1) + "Gain");

    static const char* const stemNames[4] = { "Drums", "Bass", "Music", "Vocals" };
    for (int stem = 0; stem < 4; ++stem)
    {
        const auto prefix = "masterStem" + juce::String (stemNames[stem]);
        masterStemGainParams[(size_t) stem] = apvts.getRawParameterValue (prefix + "Gain");
        masterStemMuteParams[(size_t) stem] = apvts.getRawParameterValue (prefix + "Mute");
        masterStemSoloParams[(size_t) stem] = apvts.getRawParameterValue (prefix + "Solo");
    }
}

void MainPluginProcessor::buildMidiTargets()
{
    std::vector<MidiMappingManager::CcTarget> cc;
    auto addCc = [&] (const juce::String& name, const juce::String& paramId)
    {
        cc.emplace_back (name, apvts.getParameter (paramId));
    };

    addCc ("Crossfader",    "crossfader");
    addCc ("Master BPM",    "masterBpm");
    addCc ("Master Volume", "master");

    // Compatibility bank: do not reorder these original targets. Project-state
    // maps written before named/channel-aware presets store their target indexes.
    for (int i = 0; i < numDecks; ++i)
    {
        const auto label = deckLabel (i);
        addCc (label + " Volume", deckPrefix (i) + "Volume");
        addCc (label + " Filter", deckPrefix (i) + "Filter");
        addCc (label + " Low",    deckPrefix (i) + "Low");
        addCc (label + " High",   deckPrefix (i) + "High");
        for (int lane = DeckPlayer::drumsStem; lane <= DeckPlayer::vocalsStem; ++lane)
            addCc (label + " " + DeckPlayer::stemLaneLabel (lane) + " Stem",
                   deckPrefix (i) + "Stem" + DeckPlayer::stemLaneId (lane) + "Gain");
    }

    // Expanded command layer appends new targets after the compatibility bank.
    addCc ("Master Filter", "masterFxX");
    addCc ("Master FX Y", "masterFxY");
    addCc ("Limiter Ceiling", "limiterCeiling");
    addCc ("Mic Gain", "micGain");
    for (int i = 0; i < numDecks; ++i)
    {
        const auto label = deckLabel (i);
        addCc (label + " Fader",  deckPrefix (i) + "Fader");
        addCc (label + " Mid",    deckPrefix (i) + "Mid");
        addCc (label + " Pitch",  deckPrefix (i) + "Pitch");
        addCc (label + " Reverb", deckPrefix (i) + "RevMix");
        addCc (label + " Echo",   deckPrefix (i) + "EchoMix");
        for (int lane = DeckPlayer::drumsStem; lane <= DeckPlayer::vocalsStem; ++lane)
        {
            addCc (label + " " + DeckPlayer::stemLaneLabel (lane) + " Filter",
                   deckPrefix (i) + "Stem" + DeckPlayer::stemLaneId (lane) + "Filt");
            addCc (label + " " + DeckPlayer::stemLaneLabel (lane) + " Send",
                   deckPrefix (i) + "Stem" + DeckPlayer::stemLaneId (lane) + "Send");
            addCc (label + " " + DeckPlayer::stemLaneLabel (lane) + " Pitch",
                   deckPrefix (i) + "Stem" + DeckPlayer::stemLaneId (lane) + "Pitch");
        }
    }
    for (int pad = 0; pad < PadBank::numPads; ++pad)
        addCc ("Pad " + juce::String (pad + 1) + " Gain",
               "pad" + juce::String (pad + 1) + "Gain");

    static const char* const masterStemNames[4] = { "Drums", "Bass", "Music", "Vocals" };
    for (const auto* stem : masterStemNames)
        addCc ("Master " + juce::String (stem) + " Stem",
               "masterStem" + juce::String (stem) + "Gain");

    std::vector<MidiMappingManager::NoteTarget> notes;
    // Original note-target ordering is likewise a persisted compatibility bank.
    for (int i = 0; i < numDecks; ++i)
    {
        const auto label = deckLabel (i);
        notes.emplace_back (label + " Play", i, MidiMappingManager::ActionPlay, 0,
                            apvts.getRawParameterValue (deckPrefix (i) + "Play"));
        notes.emplace_back (label + " Cue", i, MidiMappingManager::ActionCue);
    }
    for (int pad = 0; pad < PadBank::numPads; ++pad)
        notes.emplace_back ("Pad " + juce::String (pad + 1), pad, MidiMappingManager::ActionPad);

    for (int i = 0; i < numDecks; ++i)
    {
        const auto label = deckLabel (i);
        notes.emplace_back (label + " Sync", i, MidiMappingManager::ActionSync, 0,
                            apvts.getRawParameterValue (deckPrefix (i) + "Sync"));
        notes.emplace_back (label + " Loop", i, MidiMappingManager::ActionLoop);
        for (int cue = 0; cue < numHotCues; ++cue)
            notes.emplace_back (label + " Hot Cue " + juce::String (cue + 1),
                                i, MidiMappingManager::ActionHotCue, cue);
        for (int lane = DeckPlayer::drumsStem; lane <= DeckPlayer::vocalsStem; ++lane)
            notes.emplace_back (label + " " + DeckPlayer::stemLaneLabel (lane) + " Mute",
                                i, MidiMappingManager::ActionStemMute, lane);
    }
    notes.emplace_back ("Performance Safe Mode", 0, MidiMappingManager::ActionSafeMode);

    midiMapping.setTargets (std::move (cc), std::move (notes));
}

MainPluginProcessor::~MainPluginProcessor()
{
    stopTimer();
    // Clear the alive flag BEFORE draining pools: any job that already posted its
    // completion closure will see false and skip touching this (soon-freed) processor.
    aliveFlag->store (false, std::memory_order_release);
    cancelPendingUpdate();
    neuralBeat.cancelPending();
    // Prints poll this every block and read the stem cache, so they go first.
    cancelStemPrints();
    stemPrintPool.reset();
    // The provider can enqueue decoded-stem jobs on loadPool. Stop that producer
    // first so the analysis pool has a closed, finite set of work to drain.
    stemProvider.shutdown();
    // Neural inference cannot be destroyed underneath Ort::Session::Run. The old
    // 1.5 s timeout allowed member teardown to continue while a full-track job was
    // still inside ONNX, producing a repeatable RunSince use-after-free. Jobs now
    // poll aliveFlag between chunks, and teardown waits for the current chunk to
    // return. Destroying the pool here (rather than at automatic member teardown)
    // guarantees its worker threads are gone while both neural engines still exist.
    for (auto* pool : { &refinePool, &loadPool })
        if (*pool != nullptr)
        {
            (*pool)->removeAllJobs (true, -1);
            pool->reset();
        }

}



juce::String MainPluginProcessor::deckPrefix (int deckIndex)
{
    return "deck" + juce::String::charToString ((juce_wchar) ('A' + juce::jlimit (0, kMaxChannels - 1, deckIndex)));
}

juce::String MainPluginProcessor::deckLabel (int deckIndex)
{
    return "Deck " + juce::String::charToString ((juce_wchar) ('A' + juce::jlimit (0, kMaxChannels - 1, deckIndex)));
}

juce::StringArray MainPluginProcessor::keyTargetChoices()
{
    juce::StringArray choices { "Off" };
    for (int pc = 0; pc < 12; ++pc)
        choices.add (TrackAnalyzer::pitchClassName (pc));
    return choices;
}

int MainPluginProcessor::keyTargetChoiceToPitchClass (int choiceIndex)
{
    return choiceIndex > 0 ? juce::jlimit (0, 11, choiceIndex - 1) : -1;
}

juce::AudioProcessorValueTreeState::ParameterLayout MainPluginProcessor::createParameterLayout()
{
    std::vector<std::unique_ptr<juce::RangedAudioParameter>> params;

    // One parameter bank per channel slot. Banks 0-3 keep the historical deckA-D
    // ids, so existing host state and saved sessions load unchanged.
    // Only A-H can own a TrackDeckBody (addChannel rejects later slots). Full
    // deck/stem banks for generic slots I-P exposed 288 unreachable host params.
    for (int i = 0; i < numDecks; ++i)
    {
        const auto deck = deckPrefix (i);
        const auto label = deckLabel (i);
        params.push_back (std::make_unique<juce::AudioParameterBool> (juce::ParameterID (deck + "Play", 1), label + " Play", false));
        params.push_back (floatParam (deck + "Bpm", label + " Source BPM", 40.0f, 240.0f, 120.0f, " BPM"));
        params.push_back (choiceParam (deck + "TempoInterpretation", label + " Tempo Interpretation", BeatSyncEngine::tempoInterpretationChoices(), 0));
        params.push_back (choiceParam (deck + "SyncMode", label + " Sync Mode", BeatSyncEngine::syncModeChoices(), 0));
        params.push_back (std::make_unique<juce::AudioParameterBool> (
            juce::ParameterID (deck + "Sync", 1), label + " Project Sync", true));
        params.push_back (percentGainParam (deck + "Volume", label + " Gain",
                                            stemdeck::gainscale::kMinDb, 0.0f));
        params.push_back (floatParam (deck + "Fader", label + " Channel Fader", 0.0f, 1.0f, 1.0f));
        params.push_back (floatParam (deck + "Pitch", label + " Pitch Shift", -12.0f, 12.0f, 0.0f, " st"));
        params.push_back (floatParam (deck + "BeatOffset", label + " Beat Grid Offset", -4.0f, 4.0f, 0.0f, " beats"));
        params.push_back (floatParam (deck + "Downbeat", label + " Downbeat Position", -16.0f, 16.0f, 0.0f, " beats"));
        params.push_back (std::make_unique<juce::AudioParameterBool> (juce::ParameterID (deck + "KeyLock", 1), label + " Key Lock", true));
        params.push_back (std::make_unique<juce::AudioParameterBool> (juce::ParameterID (deck + "LiveKey", 1), label + " Live Key Analysis", false));
        params.push_back (choiceParam (deck + "KeyTarget", label + " Match Target Key", keyTargetChoices(), 0));
        params.push_back (choiceParam (deck + "KeyMatch", label + " Key Match", stemdeck::keymatch::modeChoices(), 0));
        params.push_back (eqDbParam (deck + "Low", label + " Low", -24.0f, 0.0f));
        params.push_back (eqDbParam (deck + "Mid", label + " Mid", -24.0f, 0.0f));
        params.push_back (eqDbParam (deck + "High", label + " High", -24.0f, 0.0f));
        params.push_back (floatParam (deck + "Filter", label + " Filter", -1.0f, 1.0f, 0.0f));

        // Stem gain is a LINEAR PERCENT (0 = silence, 100 = unity, 300 = x3.0/+9.54 dB).
        // See StemGain.h — this replaced a dB range in schema v2 and old state is
        // migrated in setStateInformation (0 dB meant unity; 0% means silence).
        for (int lane = 0; lane < DeckPlayer::numStemLanes; ++lane)
            params.push_back (linearPercentParam (
                deck + "Stem" + DeckPlayer::stemLaneId (lane) + "Gain",
                label + " " + DeckPlayer::stemLaneLabel (lane) + " Stem Gain"));

        // Independent per-stem pitch (semitones) — pitch e.g. the vocal acapella while
        // the instrumental stays in key. Only the 4 separated stems, not the full mix.
        for (int lane = DeckPlayer::drumsStem; lane <= DeckPlayer::vocalsStem; ++lane)
            params.push_back (floatParam (deck + "Stem" + DeckPlayer::stemLaneId (lane) + "Pitch",
                                          label + " " + DeckPlayer::stemLaneLabel (lane) + " Stem Pitch",
                                          -12.0f, 12.0f, 0.0f, " st"));

        // Per-stem FX (real-time separation path): independent filter + space/echo
        // send for each of the four stems. Filt 0.5 = neutral, Send 0 = dry.
        for (int lane = DeckPlayer::drumsStem; lane <= DeckPlayer::vocalsStem; ++lane)
        {
            const auto id = DeckPlayer::stemLaneId (lane);
            const auto lbl = DeckPlayer::stemLaneLabel (lane);
            params.push_back (floatParam (deck + "Stem" + id + "Filt", label + " " + lbl + " Stem Filter", 0.0f, 1.0f, 0.5f));
            params.push_back (floatParam (deck + "Stem" + id + "Send", label + " " + lbl + " Stem Space/Echo", 0.0f, 1.0f, 0.0f));
        }

        params.push_back (floatParam (deck + "RevMix",  label + " Reverb Mix",   0.0f, 1.0f, 0.0f));
        params.push_back (floatParam (deck + "EchoMix", label + " Echo Mix",     0.0f, 1.0f, 0.0f));
    }

    params.push_back (floatParam ("crossfader", "Crossfader", 0.0f, 1.0f, 0.5f));
    // Crossfader response: 0 Smooth (equal-power, long blends) · 1 Linear (constant-sum) ·
    // 2 Sharp (fast crossover) · 3 Cut (scratch/transform — near-instant near either edge).
    params.push_back (choiceParam ("crossfaderCurve", "Crossfader Curve",
                                   { "Smooth", "Linear", "Sharp", "Cut" }, 0));
    // Hamster / reverse: swaps the fader sense so A/C and B/D trade ends.
    params.push_back (std::make_unique<juce::AudioParameterBool> (juce::ParameterID ("crossfaderReverse", 1), "Crossfader Reverse", false));
    // The handoff remains stored in `crossfader` for backward-compatible automation,
    // but its endpoints are no longer hard-coded A/C and B/D buses.
    params.push_back (choiceParam ("transitionFrom", "Transition From",
                                   { "A", "B", "C", "D", "E", "F", "G", "H" }, 0));
    params.push_back (choiceParam ("transitionTo", "Transition To",
                                   { "A", "B", "C", "D", "E", "F", "G", "H" }, 1));
    params.push_back (choiceParam ("transitionCurve", "Transition Curve",
                                   { "Smooth", "Linear", "Sharp", "Reverse" }, 0));
    params.push_back (floatParam ("masterBpm", "Global Master BPM", 40.0f, 240.0f, 120.0f, " BPM"));
    params.push_back (percentGainParam ("master", "Master",
                                        stemdeck::gainscale::kMinDb, 0.0f));
    params.push_back (floatParam ("limiterCeiling", "Limiter Ceiling", -12.0f, -0.1f, -1.0f, "dB"));
    params.push_back (std::make_unique<juce::AudioParameterBool> (juce::ParameterID ("hostSync", 1), "Follow Host Tempo", true));
    params.push_back (std::make_unique<juce::AudioParameterBool> (juce::ParameterID ("beatSync", 1), "Project Grid Lock", true));
    params.push_back (std::make_unique<juce::AudioParameterBool> (juce::ParameterID ("micMonitor", 1), "Mic/Input Monitor", false));
    params.push_back (percentGainParam ("micGain", "Mic/Input Gain",
                                        stemdeck::gainscale::kMinDb, -12.0f));
    // Built-in live-MIDI instrument: play a connected controller straight into the mix.
    params.push_back (std::make_unique<juce::AudioParameterBool> (juce::ParameterID ("liveInstrument", 1), "Live MIDI Instrument", false));
    params.push_back (percentGainParam ("liveInstrumentGain", "Live Instrument Gain",
                                        stemdeck::gainscale::kMinDb, -6.0f));
    // Global Master Effects XY pad: X = bipolar filter, Y = space/echo send.
    params.push_back (floatParam ("masterFxX", "Master FX Filter", 0.0f, 1.0f, 0.5f));
    params.push_back (floatParam ("masterFxY", "Master FX Space/Echo", 0.0f, 1.0f, 0.0f));
    // Smart mastering assistant: auto EQ tilt + bus dynamics + LUFS targeting.
    params.push_back (std::make_unique<juce::AudioParameterBool> (juce::ParameterID ("smartMasterOn", 1), "Auto Master", false));
    params.push_back (choiceParam ("smartMasterMode", "Auto Master Mode",
                                   { "Streaming -14", "Club -9", "Warm -16" }, 0));
    params.push_back (floatParam ("smartMasterAmount", "Auto Master Amount", 0.0f, 1.0f, 0.8f));
    params.push_back (choiceParam ("masterKey", "Master Key Target", keyTargetChoices(), 0));
    params.push_back (std::make_unique<juce::AudioParameterBool> (juce::ParameterID ("masterKeyMinor", 1), "Project Key Is Minor", false));
    params.push_back (std::make_unique<juce::AudioParameterBool> (juce::ParameterID ("stemLink", 1), "Link Stem Gains Across Decks", false));

    // Four real stem buses immediately before the master insert chain. Gain is a
    // linear percent (0/100/300), matching every per-deck stem control.
    for (const auto* stem : { "Drums", "Bass", "Music", "Vocals" })
    {
        const auto prefix = "masterStem" + juce::String (stem);
        params.push_back (linearPercentParam (
            prefix + "Gain", "Master " + juce::String (stem) + " Stem Gain"));
        params.push_back (std::make_unique<juce::AudioParameterBool> (
            juce::ParameterID (prefix + "Mute", 1), "Master " + juce::String (stem) + " Stem Mute", false));
        params.push_back (std::make_unique<juce::AudioParameterBool> (
            juce::ParameterID (prefix + "Solo", 1), "Master " + juce::String (stem) + " Stem Solo", false));
    }

    for (int i = 0; i < PadBank::numPads; ++i)
        params.push_back (percentGainParam ("pad" + juce::String (i + 1) + "Gain",
                                            "Pad " + juce::String (i + 1) + " Gain",
                                            stemdeck::gainscale::kMinDb, 0.0f));

    return { params.begin(), params.end() };
}

void MainPluginProcessor::prepareToPlay (double sampleRate, int samplesPerBlock)
{
    // Hosts stop callbacks before reconfiguration, but recorder disk consumers
    // may still own queued buffers. Finalise the old take using its original
    // clock before rebuilding pools or changing sample-rate metadata.
    if (masterRecorder.isRecording())
        stopMasterRecording (false);   // callbacks have stopped: do not wait for them
    currentSampleRate = sampleRate;
    preparedBlockSize = samplesPerBlock;
    outputLimiter.prepare (sampleRate);
    // Cue hold-back: channel compensation (up to 0.5 s, Channel.h), master-chain
    // plug-ins and the limiter. 1.5 s covers them; longer is clamped.
    cueDelay.prepare (2, (int) std::ceil (sampleRate * 1.5) + outputLimiter.getLatencySamples(),
                      juce::jmax (1, samplesPerBlock));
    // Internal live processing and all recorders target the main bus only. The
    // optional cue bus is monitoring-only and must never inflate deck buffers or
    // become part of the printed master.
    const int outputChannels = juce::jmax (1, getChannelCountOfBus (false, 0));
    // Prepare every channel (frame scratch + body: DeckPlayer, RTSS, stem FX, DeckFX,
    // warp), then republish so the audio thread picks up the prepared snapshot.
    for (auto& ch : channels)
        if (ch != nullptr)
            ch->prepare (sampleRate, samplesPerBlock, outputChannels);
    publishChannels();
    refreshLatencyCompensation();
    padBank.prepare (sampleRate);
    liveLooper.prepare (sampleRate, samplesPerBlock, outputChannels);
    masterRecorder.prepare (sampleRate, outputChannels, samplesPerBlock);
    sendReturnRecorder.prepare(sampleRate,outputChannels,samplesPerBlock);
    sendBus.setSize(outputChannels,samplesPerBlock);sendBus.clear();
    printedRouteScratch.setSize(outputChannels,samplesPerBlock);
    sendReverb.setSampleRate(sampleRate);
    juce::Reverb::Parameters sendParameters;sendParameters.roomSize=.68f;sendParameters.damping=.5f;
    sendParameters.wetLevel=1;sendParameters.dryLevel=0;sendParameters.width=1;
    sendReverb.setParameters(sendParameters);sendReverb.reset();
    for(auto& events:channelMidi)events.ensureSize(16384);
    for(auto& events:targetedMidi)events.ensureSize(16384);
    retrospectiveRecorder.prepare (sampleRate, outputChannels,
                                   samplesPerBlock, 60.0);
    // The window is sized in samples: a new rate starts it again.
    if (rollingCaptureEnabled.load (std::memory_order_acquire)) setRollingCaptureEnabled (true);
    micRecorder.prepare (sampleRate, getTotalNumInputChannels() > 0 ? getTotalNumInputChannels() : outputChannels, samplesPerBlock);
    for (auto& recorder : deckSourceRecorders)
        recorder.prepare (sampleRate, outputChannels, samplesPerBlock);
    for (auto& recorder : deckPrintedRecorders)
        recorder.prepare (sampleRate, outputChannels, samplesPerBlock);
    micScratch.setSize (juce::jmax (outputChannels, getTotalNumInputChannels()), samplesPerBlock);
    warpEngine.prepare (sampleRate, samplesPerBlock, outputChannels);
    hostGraph.prepare (sampleRate, samplesPerBlock, outputChannels);
    masterFx.prepare (sampleRate, samplesPerBlock, outputChannels);
    smartMaster.prepare (sampleRate);
    liveLoudness.prepare (sampleRate, 2);
    buildParamSnapshotIndex();
    arrangementPlayer.prepare (sampleRate, samplesPerBlock);
    midiClipPlayer.prepare (sampleRate, samplesPerBlock);
    metronome.prepare (sampleRate);
    // (Per-deck scratch / RTSS / stem-FX / DeckFX now live inside each Channel's
    //  TrackDeckBody and are prepared by Channel::prepare above.)
}

bool MainPluginProcessor::isBusesLayoutSupported (const BusesLayout& layouts) const
{
    const auto& out = layouts.getMainOutputChannelSet();
    const auto& in = layouts.getMainInputChannelSet();
    if (out != juce::AudioChannelSet::mono() && out != juce::AudioChannelSet::stereo())
        return false;

    if (in.size() > 32)
        return false;

    // Headphone audition is an optional, discrete stereo output. Hosts and the
    // standalone audio settings can leave it disabled on two-output devices.
    if (layouts.outputBuses.size() > 1)
    {
        const auto& cue = layouts.getChannelSet (false, 1);
        if (cue != juce::AudioChannelSet::disabled()
            && cue != juce::AudioChannelSet::stereo())
            return false;
    }
    return true;
}

juce::AudioProcessorEditor* MainPluginProcessor::createEditor()
{
#if SATTARI_STEMDECK_NATIVE_MOBILE
    return new MobilePluginEditor (*this);
#else
    return new MainPluginEditor (*this);
#endif
}

float MainPluginProcessor::getFloatParam (juce::StringRef id) const
{
    if (auto* value = apvts.getRawParameterValue (id))
        return readParam (value);
    return 0.0f;
}

bool MainPluginProcessor::getBoolParam (juce::StringRef id) const
{
    if (auto* value = apvts.getRawParameterValue (id))
        return readParam (value) > 0.5f;
    return false;
}

// Inside a block: the value at the block's start. Anywhere else: the live value.
float MainPluginProcessor::readParam (const std::atomic<float>* p) const noexcept
{
    if (p == nullptr) return 0.0f;
    if (snapshotReady && stemdeck::events::Dispatcher::inAudioBlock())
    {
        const auto it = std::lower_bound (snapshotSources.begin(), snapshotSources.end(), p,
                                          [] (const std::atomic<float>* a, const std::atomic<float>* b) { return a < b; });
        if (it != snapshotSources.end() && *it == p)
            return snapshotValues[(size_t) snapshotFront][(size_t) (it - snapshotSources.begin())];
    }
    return p->load (std::memory_order_relaxed);
}

// Message thread, before audio runs (prepareToPlay): the list never changes after.
void MainPluginProcessor::buildParamSnapshotIndex()
{
    if (! snapshotSources.empty()) return;
    for (auto* param : getParameters())
        if (auto* ranged = dynamic_cast<juce::RangedAudioParameter*> (param))
            if (auto* raw = apvts.getRawParameterValue (ranged->getParameterID()))
                snapshotSources.push_back (raw);
    std::sort (snapshotSources.begin(), snapshotSources.end());
    snapshotSources.erase (std::unique (snapshotSources.begin(), snapshotSources.end()), snapshotSources.end());
    for (auto& v : snapshotValues) v.assign (snapshotSources.size(), 0.0f);
    snapshotAnnounced = std::make_unique<std::atomic<std::uint32_t>[]> (snapshotSources.size());
    snapshotAnnouncedCopy.assign (snapshotSources.size(), 0);
    snapshotAnnouncedSeen.assign (snapshotSources.size(), 0);
    snapshotHeld.assign (snapshotSources.size(), 0);
    snapshotIsGrid.assign (snapshotSources.size(), 0);
    gridAcceptedCopy.assign (snapshotSources.size(), 0.0f);
    gridAccepted = std::make_unique<std::atomic<float>[]> (snapshotSources.size());
    for (int slot = 0; slot < kMaxChannels; ++slot)
        for (int which = 0; which < kGridParams; ++which)
            if (const auto* raw = apvts.getRawParameterValue (gridParamId (slot, which)))
            {
                const auto at = (size_t) (std::lower_bound (snapshotSources.begin(), snapshotSources.end(), raw,
                    [] (const std::atomic<float>* a, const std::atomic<float>* b) { return a < b; }) - snapshotSources.begin());
                snapshotIsGrid[at] = 1;
                gridAccepted[at].store (raw->load());
            }
}

juce::StringRef MainPluginProcessor::gridParamId (int slot, int which) const
{
    const auto& ids = deckIds[(size_t) slot];
    return which == 0 ? ids.bpm : which == 1 ? ids.beatOffset : which == 2 ? ids.downbeat : which == 3 ? ids.tempoInterp : ids.syncMode;
}

void MainPluginProcessor::acceptGridValue (const juce::String& id, float value) noexcept
{
    const auto* raw = apvts.getRawParameterValue (id);
    const auto it = std::lower_bound (snapshotSources.begin(), snapshotSources.end(), raw,
                                      [] (const std::atomic<float>* a, const std::atomic<float>* b) { return a < b; });
    if (it != snapshotSources.end() && *it == raw)
        gridAccepted[(size_t) (it - snapshotSources.begin())].store (value, std::memory_order_relaxed);
}

float MainPluginProcessor::gridParamValue (juce::StringRef id) const
{
    const auto* raw = apvts.getRawParameterValue (id);
    if (raw == nullptr) return 0.0f;
    if (eventDispatcher != nullptr && eventDispatcher->isCapturing())
    {
        const auto it = std::lower_bound (snapshotSources.begin(), snapshotSources.end(), raw,
                                          [] (const std::atomic<float>* a, const std::atomic<float>* b) { return a < b; });
        if (it != snapshotSources.end() && *it == raw)
            return gridAccepted[(size_t) (it - snapshotSources.begin())].load (std::memory_order_relaxed);
    }
    return raw->load (std::memory_order_relaxed);
}

// The dispatcher has (or is getting) this parameter's event: blocks may play it.
void MainPluginProcessor::announceParam (const juce::String& id) noexcept
{
    const auto* raw = apvts.getRawParameterValue (id);
    const auto it = std::lower_bound (snapshotSources.begin(), snapshotSources.end(), raw,
                                      [] (const std::atomic<float>* a, const std::atomic<float>* b) { return a < b; });
    if (it != snapshotSources.end() && *it == raw)
        snapshotAnnounced[(size_t) (it - snapshotSources.begin())].fetch_add (1, std::memory_order_relaxed);
}

// Audio thread, first thing in a block. RT-safe: fixed-size copies, no locks.
// The copy is kept only if no UI apply overlapped it (the dispatcher's seqlock);
// otherwise the block plays the previous copy and the move waits one block.
void MainPluginProcessor::captureParamSnapshot (int numSamples) noexcept
{
    if (eventDispatcher == nullptr) return;
    if (snapshotSources.empty()) return;
    // A UI apply takes microseconds, so a copy it overlaps is retried a few times
    // before the block falls back to the previous one.
    bool kept = false;
    auto& back = snapshotValues[(size_t) (1 - snapshotFront)];
    const bool ownsLatched = eventDispatcher->beginLatched();
    for (int attempt = 0; attempt < 16 && ownsLatched && ! kept; ++attempt)
    {
        const auto begin = eventDispatcher->readBegin();
        for (size_t i = 0; i < snapshotSources.size(); ++i)
        {
            back[i] = snapshotSources[i]->load (std::memory_order_relaxed);
            snapshotAnnouncedCopy[i] = snapshotAnnounced[i].load (std::memory_order_relaxed);
            if (snapshotIsGrid[i] != 0) gridAcceptedCopy[i] = gridAccepted[i].load (std::memory_order_relaxed);
        }
        if (eventDispatcher->readValid (begin))
        {
            const auto& front = snapshotValues[(size_t) snapshotFront];
            const bool mayHold = snapshotReady && eventDispatcher->isCapturing();
            for (size_t i = 0; i < snapshotSources.size(); ++i)
            {
                if (mayHold && snapshotIsGrid[i] != 0)
                {
                    // Never the raw value: a DAW may already have moved it on again, and
                    // no grid exists for that yet.
                    const float accepted = gridAcceptedCopy[i];
                    if (snapshotAnnouncedCopy[i] != snapshotAnnouncedSeen[i]) { back[i] = accepted; snapshotHeld[i] = 0; }
                    else if (std::abs (back[i] - front[i]) <= 1.0e-6f * juce::jmax (1.0f, std::abs (front[i]))) back[i] = front[i];
                    else if (snapshotHeld[i] < kMaxGridHold) { back[i] = front[i]; ++snapshotHeld[i]; }
                    snapshotAnnouncedSeen[i] = snapshotAnnouncedCopy[i];
                    continue;
                }
                if (mayHold && back[i] != front[i] && snapshotAnnouncedCopy[i] == snapshotAnnouncedSeen[i]
                    && snapshotHeld[i] < kMaxHold)
                {
                    back[i] = front[i];
                    ++snapshotHeld[i];
                    continue;
                }
                snapshotAnnouncedSeen[i] = snapshotAnnouncedCopy[i];
                snapshotHeld[i] = 0;
            }
            snapshotFront = 1 - snapshotFront;
            snapshotHeard = begin;
            snapshotReady = kept = true;
        }
    }
    if (! kept) ++snapshotFallbacks;
    else eventDispatcher->applyLatched (snapshotHeard);   // the non-parameter moves up to the same point
    if (ownsLatched) eventDispatcher->endLatched();
    juce::ignoreUnused (numSamples);
    // The block's start is the dispatcher's sounding clock (the previous block's end, or
    // the take start); beginBlock below in processBlock then moves the clocks on.
    eventDispatcher->markBlock (snapshotHeard, kept);
}

void MainPluginProcessor::processBlock (juce::AudioBuffer<float>& deviceBuffer, juce::MidiBuffer& midi)
{
    processedAudioBlockCount.fetch_add (1, std::memory_order_relaxed);
    const auto cpuStartTicks = juce::Time::getHighResolutionTicks();
    lastCallbackTicks.store (cpuStartTicks, std::memory_order_relaxed);
    lastCallbackThread.store (juce::Thread::getCurrentThreadId(), std::memory_order_relaxed);
    juce::ScopedNoDenormals noDenormals;
    // From here on this thread reads parameters from the block-start copy.
    const stemdeck::events::Dispatcher::AudioBlockScope inBlock (eventDispatcher.get());
    captureParamSnapshot (deviceBuffer.getNumSamples());

    // Work only on the main bus. `deviceBuffer` also contains the optional cue
    // channels when enabled, and treating all of it as one master would leak the
    // headphone audition into processing, meters, and recordings.
    auto buffer = getBusBuffer (deviceBuffer, false, 0);
    const bool hasCueOutput = getBusCount (false) > 1
                           && getChannelCountOfBus (false, 1) > 0;
    auto cueBuffer = hasCueOutput ? getBusBuffer (deviceBuffer, false, 1)
                                  : juce::AudioBuffer<float> {};
    juce::AudioBuffer<float>* cueOutput = hasCueOutput ? &cueBuffer : nullptr;
    currentCueOutput=cueOutput;

    // ── Hardware MIDI controller mapping ──────────────────────────────────────
    // CC messages are applied to mapped parameters inside processBlock();
    // note triggers are returned for us to dispatch as deck actions.
    {
        const int nTriggers = midiMapping.processBlock (midi);
        for (int t = 0; t < nTriggers; ++t)
        {
            const auto tr = midiMapping.triggered (t);

            if (tr.action == MidiMappingManager::ActionPad)   // tr.deck holds the pad index
            {
                if (juce::isPositiveAndBelow (tr.deck, PadBank::numPads))
                    padTriggerRequested[(size_t) tr.deck].store (
                        true, std::memory_order_relaxed);
                continue;
            }

            if (tr.action == MidiMappingManager::ActionSafeMode)
            {
                performanceSafeToggleRequested.store (true, std::memory_order_relaxed);
                continue;
            }

            if (! juce::isPositiveAndBelow (tr.deck, numDecks)) continue;

            if (tr.action == MidiMappingManager::ActionPlay)
            {
                // Deferred to the message thread (see deckPlayToggleRequested):
                // deckPrefix(tr.deck) + "Play" heap-allocates a juce::String, and
                // setValueNotifyingHost synchronously runs every listener under a
                // blocking CriticalSection — both illegal on the audio thread, and
                // this fires at exactly a track-start transition.
                deckPlayToggleRequested[(size_t) tr.deck].store (true, std::memory_order_relaxed);
            }
            else if (tr.action == MidiMappingManager::ActionCue)
            {
                deckCueRequested[(size_t) tr.deck].store (
                    true, std::memory_order_relaxed);
            }
            else if (tr.action == MidiMappingManager::ActionSync)
                deckSyncToggleRequested[(size_t) tr.deck].store (true, std::memory_order_relaxed);
            else if (tr.action == MidiMappingManager::ActionLoop)
                deckLoopToggleRequested[(size_t) tr.deck].store (true, std::memory_order_relaxed);
            else if (tr.action == MidiMappingManager::ActionHotCue)
                deckHotCueRequested[(size_t) tr.deck].store (
                    juce::jlimit (0, numHotCues - 1, tr.detail), std::memory_order_relaxed);
            else if (tr.action == MidiMappingManager::ActionStemMute)
                deckStemMuteRequested[(size_t) tr.deck].fetch_or (
                    1u << (unsigned int) juce::jlimit (0, DeckPlayer::numStemLanes - 1, tr.detail),
                    std::memory_order_relaxed);
        }
    }

    // Mic capture reuses the pre-allocated micScratch (no RT alloc). micCaptured
    // marks whether it holds this block's input (replaces the old getNumSamples check).
    juce::AudioBuffer<float>& micInput = micScratch;
    bool micCaptured = false;
    const bool isCapturingPerformance = recordingSessionActive.load (std::memory_order_acquire);
    captureCurrentBlock = isCapturingPerformance;
    // Capture the device input when monitoring, recording, OR when an Input channel
    // exists — an input channel needs live audio regardless of the legacy mic toggle.
    if ((getBoolParam ("micMonitor") || isCapturingPerformance
         || hasInputChannels.load (std::memory_order_relaxed)) && getTotalNumInputChannels() > 0)
    {
        // Input and output buses share storage, but do not necessarily have the
        // same channel layout. Never read an output-only channel as microphone
        // input (mono interfaces previously copied stale right-channel data).
        const auto inputBus = getBusBuffer (deviceBuffer, true, 0);
        micInput.setSize (inputBus.getNumChannels(),
                          buffer.getNumSamples(), false, false, true);
        for (int ch = 0; ch < micInput.getNumChannels(); ++ch)
            micInput.copyFrom (ch, 0, inputBus,
                               juce::jmin (ch, inputBus.getNumChannels() - 1),
                               0, buffer.getNumSamples());
        micCaptured = true;
    }

    // Clear outputs only after taking our copy of the aliased device inputs.
    if (cueOutput != nullptr)
        cueOutput->clear();
    buffer.clear();
    sendBus.clear();

    const float masterBpm = juce::jlimit (40.0f, 240.0f, getFloatParam ("masterBpm"));
    bool anyDeckPlaying = false;
    for (int i = 0; i < numDecks; ++i)
        anyDeckPlaying = anyDeckPlaying || getBoolParam (deckIds[(size_t) i].play);   // cached id — no RT alloc
    const bool clockAudible = performanceTransportRunning.load() || anyDeckPlaying
        || (musicalScenes.hasActivity() && musicalScenes.isRunning()) || sessionClips.hasActivity();
    const auto linkBlock = followTempoLink (masterBpm, clockAudible, buffer.getNumSamples());
    const auto syncSnapshot = sync.update (getBoolParam ("hostSync") ? getPlayHead() : nullptr,
        masterBpm, clockAudible, buffer.getNumSamples(), currentSampleRate);
    const int64_t blockRecordingStart = recordingSampleCounter.load (std::memory_order_relaxed);
    // Publish the master clock to the intent dispatcher so events::Event::atSample is a
    // real timeline position rather than 0. Dispatcher::setClockSamples had NO production
    // caller until this line: every captured event was stamped atSample=0, so the
    // -intent.sdev stream recorded order but not time — the arrangement view had nothing
    // to place events against and tempo re-export had nothing to re-time. StemDeckReplayHash
    // passed regardless because the test drove setClockSamples itself, which is exactly the
    // "gate certifies a path the product never takes" failure in CLAUDE.md §7.
    //
    // blockRecordingStart (not transportSampleCounter) is the correct clock: it is the same
    // origin midiCapture and the performance-capture lanes already stamp against, and it is
    // reset to 0 at record start. Message-thread dispatches read the most recent block start,
    // which is the block they landed in. Store is relaxed and atomic — RT-safe.
    // UI dispatches made while this block runs are stamped at its end, where they
    // first sound; dispatches from this thread keep blockRecordingStart.
    // Between takes, with rolling capture on, the dispatcher runs on the rolling clock
    // instead of the stopped take clock. Never while a take is being set up, recorded
    // or finished: there the take clock stands exactly as it always did.
    const bool rollingBlock = ! isCapturingPerformance
                           && rollingCaptureEnabled.load (std::memory_order_acquire)
                           && ! rollingClockHeld.load (std::memory_order_acquire);
    rollingBlockNow = rollingBlock;
    if (rollingBlock)
    {
        rollingBlockAt = rollingSampleCounter.load (std::memory_order_relaxed);
        rollingDrive.beginBlock (rollingBlockAt);
    }
    if (eventDispatcher != nullptr)
        eventDispatcher->beginBlock (rollingBlock ? rollingSampleCounter.load (std::memory_order_relaxed)
                                                  : blockRecordingStart, buffer.getNumSamples());
    writeTempoLink (linkBlock, syncSnapshot, isCapturingPerformance, rollingBlock);
    if (isCapturingPerformance)
        updatePerformanceCaptureState (blockRecordingStart, syncSnapshot);
    if (isCapturingPerformance && (syncSnapshot.hostPlaying || performanceTransportRunning.load() || anyDeckPlaying
                                    || (musicalScenes.hasActivity() && musicalScenes.isRunning()) || sessionClips.hasActivity()))
        noteMasterClock (blockRecordingStart, syncSnapshot);
    const bool safePerformance = performanceSafeMode.load (std::memory_order_acquire);
    musicalScenes.beginBlock(buffer.getNumSamples(),currentSampleRate,syncSnapshot.bpm,syncSnapshot.ppqPosition,
                             transportSampleCounter,blockRecordingStart,isCapturingPerformance);
    {
        // Session clip launches due this block. The deck consumes the seek and
        // loop region inside this same block's process(), so the pre-rolled seek
        // lands the clip's first sample on the target beat. Stack array: no alloc.
        std::array<stemdeck::SessionClipLauncher::Fire, stemdeck::SessionClipLauncher::maxChannels * 2> fires;
        const int fired = sessionClips.beginBlock (buffer.getNumSamples(), currentSampleRate,
                                                   syncSnapshot.bpm, syncSnapshot.ppqPosition,
                                                   syncSnapshot.hostPlaying, fires.data(), (int) fires.size());
        for (int i = 0; i < fired; ++i)
        {
            const auto& f = fires[(size_t) i];
            if (isCapturingPerformance)
            {
                const auto w = sessionCaptureWrite.load (std::memory_order_relaxed);
                if (w - sessionCaptureRead.load (std::memory_order_acquire) < sessionCaptureLog.size())
                {
                    sessionCaptureLog[w % sessionCaptureLog.size()] =
                        { blockRecordingStart + f.offset, f.slot, f.scene, (int) f.kind, f.loopPeriodSeconds };
                    sessionCaptureWrite.store (w + 1, std::memory_order_release);
                }
                else
                    sessionCaptureDropped.fetch_add (1, std::memory_order_relaxed);
            }
            if (f.kind != stemdeck::SessionClipLauncher::Fire::Kind::launch) continue;
            auto& deck = deckAt (f.slot);
            deck.setLoopRegion (f.loopIn, f.loopOut);
            deck.setLoopActive (f.loop);
            deck.seekToSamples (f.seekSamples);
        }
    }
    for(auto& events:targetedMidi)events.clear();
    auto midiRead=queuedMidiRead.load();const auto midiWrite=queuedMidiWrite.load();
    while(midiRead!=midiWrite)
    {
        const auto& item=queuedMidi[midiRead%queuedMidi.size()];
        for(int slot=0;slot<kMaxChannels;++slot)
            if(channelIdBySlot[(size_t)slot].load()==item.channel)
            {targetedMidi[(size_t)slot].addEvent(item.bytes.data(),item.size,0);break;}
        ++midiRead;
    }
    queuedMidiRead.store(midiRead);

    float crossfader = getFloatParam ("crossfader");
    float automixProgress = 0.0f;
    const bool automixRunning = automixAudioActive.load (std::memory_order_acquire);
    if (automixRunning)
    {
        const auto start = automixStartSample.load (std::memory_order_relaxed);
        const auto duration = juce::jmax<juce::int64> (
            1, automixDurationSamples.load (std::memory_order_relaxed));
        automixProgress = juce::jlimit (0.0f, 1.0f,
            (float) ((double) (transportSampleCounter - start) / (double) duration));
        // Sample-clocked automation stays deterministic with or without the editor,
        // and a smoothstep avoids a level kink at either phrase boundary.
        crossfader = automixProgress * automixProgress * (3.0f - 2.0f * automixProgress);
        automixAudioProgress.store (automixProgress, std::memory_order_relaxed);
    }
    const bool automixMorphing = automixRunning
                              && automixStemMorph.load (std::memory_order_relaxed);
    const auto morphFrame = stemdeck::performance::StemMorphEngine::frame (
        (stemdeck::TransitionRecipe) juce::jlimit (
            0, 3, automixRecipe.load (std::memory_order_relaxed)), automixProgress);
    const int   transitionCurve = (int) std::round (getFloatParam ("transitionCurve"));
    const int   xfCurve    = transitionCurve == 1 ? 1 : transitionCurve == 2 ? 2 : 0;
    const bool  xfReverse  = transitionCurve == 3 || getBoolParam ("crossfaderReverse");
    const auto  xfGains    = crossfaderBusGains (crossfader, xfCurve, xfReverse);
    const float leftBusGain  = xfGains.first;    // A/C bus
    const float rightBusGain = xfGains.second;   // B/D bus

    // ── Channels: render the published snapshot ──────────────────────────────
    // Per channel the frame does: fill params → body->processInto → onPostBody
    // (per-channel FX chain / capture / meter) → crossfader-bus sum. The snapshot is
    // an immutable atomic load, so add/remove on the message thread can never tear
    // this walk (see GraphSnapshot.h + the StemDeckChannelDropout gate).
    currentBlockMidi = &midi;

    BlockContext blockCtx;
    blockCtx.numSamples       = buffer.getNumSamples();
    blockCtx.leftBusGain      = leftBusGain;
    blockCtx.rightBusGain     = rightBusGain;
    blockCtx.blockStartSample = blockRecordingStart;
    blockCtx.transport        = syncSnapshot;
    blockCtx.midi             = &midi;
    // Live device input for Input channels (null when the device has no inputs).
    blockCtx.inputAudio       = micCaptured ? &micInput : nullptr;

    blockCtx.syncRules = syncRules();
    blockCtx.landOnGrid = blockCtx.syncRules != BeatSyncEngine::Rules::original;
    blockCtx.coherentStemPitch = coherentStemPitchNow.load (std::memory_order_acquire);

    auto channelSnapshot = channelGraph.readForAudio();

    // A track started this block lands with the synced tracks already playing: on the
    // project grid, unless every one of them is off it (a freely playing sync leader).
    for (auto& ch : channelSnapshot->channels)
        if (double phase = 0.0; ch != nullptr && ch->getBody() != nullptr && ch->getBody()->getSyncLandingPhase (phase))
        {
            if (std::abs (phase) < 0.01) { blockCtx.syncLandingPhase = 0.0; break; }
            if (blockCtx.syncLandingPhase == 0.0) blockCtx.syncLandingPhase = phase;
        }

    const int transitionFrom = juce::jlimit (0, kMaxChannels - 1,
        (int) std::round (getFloatParam ("transitionFrom")));
    int transitionTo = juce::jlimit (0, kMaxChannels - 1,
        (int) std::round (getFloatParam ("transitionTo")));
    if (transitionTo == transitionFrom)
        transitionTo = (transitionFrom + 1) % kMaxChannels;
    bool anyMasterStemSolo = false;
    std::array<float, 4> masterStemScale {};
    for (int stem = 0; stem < 4; ++stem)
        anyMasterStemSolo = anyMasterStemSolo
                         || (masterStemSoloParams[(size_t) stem] != nullptr
                             && readParam (masterStemSoloParams[(size_t) stem]) > 0.5f);
    for (int stem = 0; stem < 4; ++stem)
    {
        const bool muted = masterStemMuteParams[(size_t) stem] != nullptr
                        && readParam (masterStemMuteParams[(size_t) stem]) > 0.5f;
        const bool soloed = masterStemSoloParams[(size_t) stem] != nullptr
                         && readParam (masterStemSoloParams[(size_t) stem]) > 0.5f;
        const float percent = masterStemGainParams[(size_t) stem] != nullptr
                            ? readParam (masterStemGainParams[(size_t) stem])
                            : stemdeck::stemgain::kUnity;
        masterStemScale[(size_t) stem] = (muted || (anyMasterStemSolo && ! soloed))
                                       ? 0.0f : juce::jlimit (0.0f, 3.0f, percent / 100.0f);
    }

    // ── Live delay alignment (RT-safe: atomic reads only) ────────────────────
    // Each channel's latency = cached FX-chain latency + its body's CURRENT latency
    // (RubberBand key-lock switches on/off at runtime). Hold every channel back to
    // the slowest so key-locked and un-key-locked decks stay beat-aligned. Live
    // inputs are never held back — delaying a monitored mic makes it unusable.
    {
        int maxLat = 0;
        for (auto& ch : channelSnapshot->channels)
            if (ch != nullptr) maxLat = juce::jmax (maxLat, ch->getTotalLatencySamples());

        for (auto& ch : channelSnapshot->channels)
            if (ch != nullptr)
                ch->setCompensationSamples (ch->type() == ChannelType::input || musicalScenes.ownsChannel(ch->slotIndex)
                                            ? 0 : maxLat - ch->getTotalLatencySamples());

        // Headphone cue taps, held back by whatever still lies between the tap and
        // the master output, so cueing and the master stay in time. A channel's
        // post-chain tap still has its compensation ahead of it; a track's pre-fader
        // tap also has its stem and channel plug-ins ahead of it. Then the master
        // chain and the limiter, for both.
        const int masterDelay = getMasterOutputDelaySamples();
        for (auto& ch : channelSnapshot->channels)
            if (ch != nullptr && juce::isPositiveAndBelow (ch->slotIndex, kMaxChannels))
            {
                const auto* body = ch->getBody();
                const bool bypass = body != nullptr && body->bypassChannelLatency();
                const int comp = bypass ? 0 : ch->getCompensationSamples();
                cuePostChainDelay[(size_t) ch->slotIndex] = comp + masterDelay;
                cuePreFaderDelay[(size_t) ch->slotIndex]  = comp + (bypass ? 0 : ch->getChainLatencySamples()) + masterDelay;
            }
    }

    // Solo is mix-wide: resolve it once here, then every channel just reads the flag.
    for (auto& ch : channelSnapshot->channels)
        if (ch != nullptr && ch->isSoloed()) { blockCtx.anySoloed = true; break; }

    bool capturedTypedMidi=false;
    for (int i = 0; i < (int) channelSnapshot->channels.size(); ++i)
    {
        auto& ch = channelSnapshot->channels[(size_t) i];
        if (ch == nullptr)
            continue;

        // Arbitrary transition endpoints. Channels outside the selected pair remain
        // at unity, so changing the route never silently attenuates the rest of a set.
        const int slot = ch->slotIndex;
        const bool isMorphEndpoint = automixMorphing
                                  && (slot == automixOutDeck.load (std::memory_order_relaxed)
                                      || slot == automixInDeck.load (std::memory_order_relaxed));
        ch->cfSide = isMorphEndpoint          ? CrossfaderSide::center
                   : slot == transitionFrom ? CrossfaderSide::ac
                   : slot == transitionTo   ? CrossfaderSide::bd
                                            : CrossfaderSide::center;

        auto* body = ch->getBody();
        if (body == nullptr)
            continue;

        auto& perChannelMidi=channelMidi[(size_t)slot];perChannelMidi.clear();
        int midiBytes=0;
        for(const auto metadata:midi)
        {
            if(metadata.numBytes>3||midiBytes+metadata.numBytes+8>12000)continue;
            perChannelMidi.addEvent(metadata.data,metadata.numBytes,metadata.samplePosition);midiBytes+=metadata.numBytes+8;
        }
        perChannelMidi.addEvents(targetedMidi[(size_t)slot],0,buffer.getNumSamples(),0);
        blockCtx.midi=&perChannelMidi;
        currentBlockMidi=&perChannelMidi;
        if(isCapturingPerformance&&(body->type()==ChannelType::sampler||body->type()==ChannelType::midiInstrument))
        {
            const int filter=body->type()==ChannelType::sampler?static_cast<SamplerBody*>(body)->getMidiChannel()
                                                                         :static_cast<MidiInstrumentBody*>(body)->getMidiChannel();
            auto& captured=targetedMidi[(size_t)slot];captured.clear();
            for(const auto metadata:perChannelMidi)
                if(metadata.numBytes>0&&(filter==0||(metadata.data[0]&15)+1==filter))
                    captured.addEvent(metadata.data,metadata.numBytes,metadata.samplePosition);
            midiCapture.captureBlock(captured,blockRecordingStart,slot);capturedTypedMidi=true;
        }
        currentSendGain[(size_t)slot]=(ch->isMuted()||(blockCtx.anySoloed&&!ch->isSoloed())
            ||(!body->contributesToMonitorMix()&&!musicalScenes.ownsChannel(slot)))?0.f
            :ch->cfSide.load()==CrossfaderSide::ac?leftBusGain:ch->cfSide.load()==CrossfaderSide::bd?rightBusGain:1.f;
        if(isCapturingPerformance&&std::abs(currentSendGain[(size_t)slot]-1.f)>.00001f)
            midiRoutingPrinted[(size_t)slot].store(true);
        // Channel takes are recorded before the fader, so Arrange rebuilds the level.
        // The fader is logged with the other parameters; mute, solo and the crossfader
        // reach the mix only here, so log the gain they came to, on this block.
        if (slot < numDecks && body->trackDeckParams() != nullptr && performanceRecorder.isActive())
        {
            auto& logged = lastDeckPerformanceState[(size_t) slot].send;
            // A closed crossfader end is a hair off zero (cos of a quarter turn), and can be
            // below it: read as "nothing logged yet", it was logged again on every block.
            const float raw = currentSendGain[(size_t) slot];
            const float send = raw < 1.0e-5f ? 0.0f : raw;
            if (logged < 0.0f || std::abs (send - logged) > 0.002f || ((send == 0.0f) != (logged == 0.0f)))
            {
                logged = send;
                logPerformanceEvent (blockRecordingStart, "parameter_change", deckIds[(size_t) slot].displayName,
                                     "send", juce::String (send, 4));
            }
        }

        if (auto* p = body->trackDeckParams())
        {
            if (! juce::isPositiveAndBelow (slot, kMaxChannels))
                continue;   // beyond the parameter pool

            const auto& ids = deckIds[(size_t) slot];   // pre-concatenated ids — no RT alloc
            const bool playParam = getBoolParam (ids.play);
            if (playParam != lastDeckPlayParam[(size_t) slot])
            {
                // Edge on the channel's own Play control: leave Session mode. Done
                // here (audio thread, at the param edge) so live and replay release
                // on the same block.
                lastDeckPlayParam[(size_t) slot] = playParam;
                if (sessionClips.owns (slot))
                    sessionClips.releaseFromAudioThread (slot);
            }
            const bool sessionPlay = sessionClips.owns (slot) ? sessionClips.isPlaying (slot) : playParam;
            p->play        = sessionPlay && !musicalScenes.ownsChannel(slot);
            p->volume      = getFloatParam (ids.volume);
            p->fader       = getFloatParam (ids.fader);
            p->low         = getFloatParam (ids.low);
            p->mid         = getFloatParam (ids.mid);
            p->high        = getFloatParam (ids.high);
            p->filter      = getFloatParam (ids.filter);
            p->pitch       = getFloatParam (ids.pitch);
            p->bpm         = getFloatParam (ids.bpm);
            p->beatOffset  = getFloatParam (ids.beatOffset);
            p->downbeat    = getFloatParam (ids.downbeat);
            p->tempoInterp = (int) std::round (getFloatParam (ids.tempoInterp));
            p->syncMode    = (int) std::round (getFloatParam (ids.syncMode));
            p->warpRevision = warpMarkerRevision[(size_t) slot].load (
                std::memory_order_relaxed);
            p->deckSync    = getBoolParam (ids.deckSync);
            p->keyTarget   = (int) std::round (getFloatParam (ids.keyTarget));
            p->keyMatch    = (int) std::round (getFloatParam (ids.keyMatch));
            p->keyLock     = getBoolParam (ids.keyLock);
            p->liveKey     = getBoolParam (ids.liveKey);
            p->revMix      = safePerformance ? 0.0f : getFloatParam (ids.revMix);
            p->echoMix     = safePerformance ? 0.0f : getFloatParam (ids.echoMix);

            for (int lane = 0; lane < DeckPlayer::numStemLanes; ++lane)
            {
                p->stemGainPercent[(size_t) lane] = getFloatParam (ids.stemGain[(size_t) lane]);
                if (automixMorphing)
                {
                    const int out = automixOutDeck.load (std::memory_order_relaxed);
                    const int in  = automixInDeck.load (std::memory_order_relaxed);
                    const float scale = lane == DeckPlayer::fullMixStem
                        ? (slot == out ? morphFrame.outgoingFullMix
                                      : slot == in ? morphFrame.incomingFullMix : 1.0f)
                        : (slot == out ? morphFrame.outgoing[(size_t) (lane - DeckPlayer::drumsStem)]
                                      : slot == in ? morphFrame.incoming[(size_t) (lane - DeckPlayer::drumsStem)] : 1.0f);
                    p->stemGainPercent[(size_t) lane] *= scale;
                }
                if (lane >= DeckPlayer::drumsStem && lane <= DeckPlayer::vocalsStem)
                    p->stemGainPercent[(size_t) lane] *= masterStemScale[(size_t) (lane - DeckPlayer::drumsStem)];
                // Pitch / filter / send params exist only for drums..vocals.
                const bool coreLane = lane >= DeckPlayer::drumsStem && lane <= DeckPlayer::vocalsStem;
                p->stemPitch[(size_t) lane] = coreLane ? getFloatParam (ids.stemPitch[(size_t) lane]) : 0.0f;
                p->stemFilt [(size_t) lane] = coreLane && ! safePerformance
                                             ? getFloatParam (ids.stemFilt [(size_t) lane]) : 0.5f;
                p->stemSend [(size_t) lane] = coreLane && ! safePerformance
                                             ? getFloatParam (ids.stemSend [(size_t) lane]) : 0.0f;
            }

            p->hostSync  = getBoolParam ("hostSync");
            p->beatSync  = getBoolParam ("beatSync");
            p->masterKey = (int) std::round (getFloatParam ("masterKey"));
            p->masterKeyMinor = getBoolParam ("masterKeyMinor");
            p->liveKeyPitchClass = liveKeyPitchClass[(size_t) slot].load (std::memory_order_relaxed);
            p->liveKeyMinor = liveKeyIsMinor[(size_t) slot].load (std::memory_order_relaxed) != 0;
            p->liveKeyConfidence = liveKeyConfidence[(size_t) slot].load (std::memory_order_relaxed);
        }

        if (body->type()==ChannelType::input)
            static_cast<InputBody*>(body)->setPerformanceFxBypassed(safePerformance);
        ch->processBlock (buffer, blockCtx, musicalScenes.ownsChannel(slot));
    }
    currentBlockMidi=&midi;
    musicalScenes.endBlock();
    // One shared wet-only reverb return. It follows channel mute/solo/crossfader,
    // remains outside headphone cue, and is captured separately for later editing.
    const int sendSamples=buffer.getNumSamples();
    if(sendBus.getNumChannels()>1)sendReverb.processStereo(sendBus.getWritePointer(0),sendBus.getWritePointer(1),sendSamples);
    else if(sendBus.getNumChannels()==1)sendReverb.processMono(sendBus.getWritePointer(0),sendSamples);
    sendBus.applyGain(safePerformance?0.f:sendReturnLevel.load());
    if(isCapturingPerformance)sendReturnRecorder.captureBlock(sendBus,false,sendSamples);
    else if(rollingBlock)rollingAudio.write(stemdeck::capture::RollingAudio::sendReturn,rollingBlockAt,sendBus,sendSamples);
    for(int c=0;c<juce::jmin(buffer.getNumChannels(),sendBus.getNumChannels());++c)
        buffer.addFrom(c,0,sendBus,c,0,sendSamples);

    // Decayed contribution telemetry. Where only a full mix exists this is an
    // energy estimate; once separated files/RTSS are active the same controls still
    // drive the exact four pre-master lanes. It intentionally adds no separator work
    // at the unity defaults.
    for (int stem = 0; stem < 4; ++stem)
    {
        float contribution = 0.0f;
        for (int deck = 0; deck < numDecks; ++deck)
        {
            const float deckEnergy = juce::jmax (getDeckPeak (deck, 0), getDeckPeak (deck, 1));
            const auto& ids = deckIds[(size_t) deck];
            const int lane = DeckPlayer::drumsStem + stem;
            const float deckStem = getFloatParam (ids.stemGain[(size_t) lane]) / 100.0f;
            contribution = juce::jmax (contribution, deckEnergy * deckStem * masterStemScale[(size_t) stem]);
        }
        const float previous = masterStemPeak[(size_t) stem].load (std::memory_order_relaxed);
        masterStemPeak[(size_t) stem].store (juce::jmax (contribution, previous * 0.84f),
                                             std::memory_order_relaxed);
    }

    // Preserve a raw, sample-aligned safety recording before any legacy mic-chain
    // processing. Input channels separately capture their processed signal through
    // their normal per-channel recorder.
    if (micCaptured && isCapturingPerformance)
        micRecorder.captureBlock (micInput);
    else if (micCaptured && rollingBlock)
        rollingAudio.write (stemdeck::capture::RollingAudio::input, rollingBlockAt, micInput, buffer.getNumSamples());

    if (micCaptured)
    {
        const bool routedByInputChannel =
            hasInputChannels.load (std::memory_order_relaxed);
        const float micGain = routedByInputChannel
                                  ? 1.0f
                                  : juce::Decibels::decibelsToGain (
                                        getFloatParam ("micGain"));

        // The global mic chain is retained only for legacy projects with no typed
        // Input channel. Once an Input channel exists it is the sole audible path.
        if (! routedByInputChannel)
            hostGraph.processChain (HostGraph::Chain::mic, micInput, midi);

        // Talkover ducking: measure mic peak, smooth it, duck the deck output
        if (talkoverEnabled.load (std::memory_order_relaxed))
        {
            float micPeak = 0.0f;
            for (int ch = 0; ch < micInput.getNumChannels(); ++ch)
                for (int s = 0; s < micInput.getNumSamples(); ++s)
                    micPeak = juce::jmax (micPeak, std::abs (micInput.getSample (ch, s)));

            micPeak *= micGain;
            const float thresh    = juce::Decibels::decibelsToGain (talkoverThresholdDb.load (std::memory_order_relaxed));
            const float duckGain  = juce::Decibels::decibelsToGain (talkoverDuckDb.load (std::memory_order_relaxed));
            const float target    = micPeak > thresh ? duckGain : 1.0f;
            // Attack 5 ms, release 150 ms at 44.1k (block-rate smoothing)
            const float n = (float) buffer.getNumSamples();
            const float alpha = target < talkoverDuckGain ? (1.0f - std::exp (-n / (0.005f * (float) currentSampleRate)))
                                                           : (1.0f - std::exp (-n / (0.150f * (float) currentSampleRate)));
            talkoverDuckGain += alpha * (target - talkoverDuckGain);
            buffer.applyGain (talkoverDuckGain);
        }

        if (! routedByInputChannel && getBoolParam ("micMonitor"))
            for (int ch = 0; ch < buffer.getNumChannels(); ++ch)
                buffer.addFrom (ch, 0, micInput,
                                juce::jmin (ch, micInput.getNumChannels() - 1),
                                0, buffer.getNumSamples(), micGain);
    }
    else if (isCapturingPerformance && getTotalNumInputChannels() == 0)
    {
        micInput.setSize (buffer.getNumChannels(), buffer.getNumSamples(), false, false, true);
        micInput.clear();
        micCaptured = true;   // capture silence so the mic recorder stays in sync
        micRecorder.captureBlock (micInput);
    }

    std::array<float, PadBank::numPads> padGains {};
    for (int i = 0; i < PadBank::numPads; ++i)
        if (auto* p = padGainParams[(size_t) i])          // cached — no RT allocation
            padGains[(size_t) i] = readParam (p);
    padBank.process (buffer, 0, buffer.getNumSamples(), padGains);

    // Arrangement + piano-roll MIDI share one transport (the arrangement playhead),
    // mixing into the master bus (subject to master gain + limiter).
    const bool arrPlaying = arrangementPlayer.isPlaying();
    if (arrPlaying)
    {
        const juce::int64 arrPos = arrangementPlayer.getPositionSamples();
        arrangementPlayer.process (buffer);                          // audio clips + advance playhead
        midiClipPlayer.process (buffer, arrPos, buffer.getNumSamples());
        metronome.process (buffer, arrPos, buffer.getNumSamples());  // beat click
        if (arrangementPlayer.getPositionSamples() < arrPos)
            midiClipPlayer.allNotesOff();
    }
    else
    {
        // The click also has to work while DJing. It used to run only inside the
        // arrangement branch above, so the Click button was silent during a normal
        // deck set — drive it off the free-running transport counter instead.
        if (anyDeckPlaying)
            metronome.processBeats (buffer, syncSnapshot.ppqPosition, syncSnapshot.bpm, buffer.getNumSamples());

        arrangementPlayer.process (buffer);                          // no-op while stopped
        if (arrWasPlaying)
            midiClipPlayer.allNotesOff();
    }
    arrWasPlaying = arrPlaying;

    // Built-in live-MIDI instrument: render a connected controller straight into the
    // mix (before master FX/limiter, so it's mastered with everything else). Works
    // with no plugin loaded. A hosted instrument in a chain also plays live MIDI.
    if (getBoolParam ("liveInstrument"))
        midiClipPlayer.processLive (buffer, midi, buffer.getNumSamples(),
                                    juce::Decibels::decibelsToGain (getFloatParam ("liveInstrumentGain")));
    else
        midiClipPlayer.liveAllNotesOff();

    // The live looper captures the complete performance bus (decks, inputs, pads,
    // arrangement and instruments), then returns through the current master chain.
    // It is deliberately before master capture so the resulting set is exact.
    liveLooper.process (buffer, transportSampleCounter, masterBpm);

    // Arrangement playback must reproduce the captured master processing, not
    // silently substitute whatever happens to be on the live controls now. Each
    // automation family falls back independently, so an older capture that lacks
    // (for example) Smart Master data still follows the current project setting.
    const auto capturedMaster = arrangementPlayer.getCurrentMasterState();
    const auto automated = [arrPlaying, &capturedMaster] (
        ArrangementPlayer::MasterState::Presence presence,
        float captured, float live)
    {
        return arrPlaying && capturedMaster.has (presence) ? captured : live;
    };
    const float masterFxX = automated (
        ArrangementPlayer::MasterState::fxXPresent, capturedMaster.fxX,
        getFloatParam ("masterFxX"));
    const float masterFxY = automated (
        ArrangementPlayer::MasterState::fxYPresent, capturedMaster.fxY,
        getFloatParam ("masterFxY"));
    const float masterGainDb = automated (
        ArrangementPlayer::MasterState::gainPresent, capturedMaster.gainDb,
        getFloatParam ("master"));
    const float smartAmount = automated (
        ArrangementPlayer::MasterState::smartAmountPresent,
        capturedMaster.smartAmount, getFloatParam ("smartMasterAmount"));
    const float smartMode = automated (
        ArrangementPlayer::MasterState::smartModePresent,
        capturedMaster.smartMode, getFloatParam ("smartMasterMode"));
    const float smartOn = automated (
        ArrangementPlayer::MasterState::smartOnPresent,
        capturedMaster.smartOn, getBoolParam ("smartMasterOn") ? 1.0f : 0.0f);
    const float limiterCeilingDb = automated (
        ArrangementPlayer::MasterState::limiterPresent,
        capturedMaster.limiterCeilingDb, getFloatParam ("limiterCeiling"));

    hostGraph.processChain (HostGraph::Chain::master, buffer, midi);
    masterFx.process (buffer,
                      safePerformance ? 0.5f : masterFxX,
                      safePerformance ? 0.0f : masterFxY);
    buffer.applyGain (juce::Decibels::decibelsToGain (masterGainDb));
    // AI mastering assistant sits after user trim, before the safety limiter.
    smartMaster.process (buffer, (int) std::round (smartMode),
                         ! safePerformance && smartOn > 0.5f ? smartAmount : 0.0f);
    applyLimiter (buffer, limiterCeilingDb);
    masterMonitor.analyze (buffer);

    // Master peak meters (block peak with fall-back decay).
    for (int ch = 0; ch < juce::jmin (2, buffer.getNumChannels()); ++ch)
    {
        const float blockPeak = buffer.getMagnitude (ch, 0, buffer.getNumSamples());
        const float previous  = masterPeak[(size_t) ch].load (std::memory_order_relaxed);
        masterPeak[(size_t) ch].store (juce::jmax (blockPeak, previous * 0.86f), std::memory_order_relaxed);
    }

    // Feed the running loudness meter (post-limiter output). RT-safe push; all the
    // BS.1770 analysis happens on the meter's own worker thread.
    liveLoudness.push (buffer);

    if (isCapturingPerformance)
    {
        // The master leaves late by its chain's plug-in latency plus the limiter's
        // lookahead. Drop that many samples at the start of a take (they belong
        // before it) so the master file lines up with the channel files; the
        // matching tail is recorded after the stop (stopMasterRecording).
        if (! masterCaptureOpen) { masterCaptureOpen = true; masterCaptureSkip = masterCaptureDelay = getMasterOutputDelaySamples(); }
        const int skip = juce::jmin (masterCaptureSkip, buffer.getNumSamples());
        masterCaptureSkip -= skip;
        if (skip == 0)
            masterRecorder.captureBlock (buffer);
        else if (skip < buffer.getNumSamples())
        {
            const juce::AudioBuffer<float> rest (buffer.getArrayOfWritePointers(), buffer.getNumChannels(),
                                                 skip, buffer.getNumSamples() - skip);
            masterRecorder.captureBlock (rest);
        }
    }
    else
    {
        masterCaptureOpen = false;
        // A take just stopped: its last samples are coming out of the master chain
        // and limiter now. Record exactly them (stopMasterRecording is waiting).
        const int tail = masterTailRemaining.load (std::memory_order_acquire);
        if (tail > 0)
        {
            const int n = buffer.getNumSamples();
            const int off = juce::jmin (masterCaptureSkip, n);
            masterCaptureSkip -= off;
            const int count = juce::jmin (tail, n - off);
            if (count > 0)
            {
                const juce::AudioBuffer<float> part (buffer.getArrayOfWritePointers(), buffer.getNumChannels(), off, count);
                masterRecorder.captureBlock (part);
            }
            masterTailRemaining.store (tail - count, std::memory_order_release);
        }
    }
    retrospectiveRecorder.captureBlock (buffer);
    // Live MIDI played during the take (RT-safe ring; converted to beats on read).
    if (isCapturingPerformance && !capturedTypedMidi)
        midiCapture.captureBlock (midi, blockRecordingStart);
    if (isCapturingPerformance)
        recordingSampleCounter.fetch_add (buffer.getNumSamples(), std::memory_order_relaxed);
    else if (rollingBlock)
    {
        rollingAudio.write (stemdeck::capture::RollingAudio::master, rollingBlockAt, buffer, buffer.getNumSamples());
        rollingAudio.endBlock (rollingBlockAt, buffer.getNumSamples());
        rollingSampleCounter.fetch_add (buffer.getNumSamples(), std::memory_order_release);
        rollingBlocksSinceResume.fetch_add (1, std::memory_order_relaxed);
    }
    transportSampleCounter += buffer.getNumSamples();

    // Browser audition is monitoring-only: add it after every capture tap so
    // previewing a candidate never contaminates the performance or master file.
    if (cueOutput != nullptr)
        cueDelay.readAdd (*cueOutput, cueOutput->getNumSamples());
    renderLibraryPreview (cueOutput != nullptr ? *cueOutput : buffer);
    if(cueOutput!=nullptr)
        for(int c=0;c<cueOutput->getNumChannels();++c)
            for(int s=0;s<cueOutput->getNumSamples();++s)
                cueOutput->setSample(c,s,juce::jlimit(-.98f,.98f,cueOutput->getSample(c,s)));
    currentCueOutput=nullptr;

    // Control-room utilities are deliberately post-capture. Mono compatibility,
    // Dim and Mute change the speakers/headphones, never the recorded or exported
    // master that the performer may need to recover later.
    masterMonitor.processOutput (buffer);

    // Motorized-fader feedback: emit CC out for mapped faders whose value changed
    // (so hardware/LED controllers track the UI). Change-detection avoids loops.
    midiMapping.writeFeedback (midi, 0);

    const double elapsedSeconds = juce::Time::highResolutionTicksToSeconds (
        juce::Time::getHighResolutionTicks() - cpuStartTicks);
    const double budgetSeconds = currentSampleRate > 0.0
                               ? (double) buffer.getNumSamples() / currentSampleRate : 0.0;
    const float instantLoad = budgetSeconds > 0.0
                            ? (float) juce::jlimit (0.0, 4.0, elapsedSeconds / budgetSeconds) : 0.0f;
    const float previousLoad = audioCpuLoad.load (std::memory_order_relaxed);
    audioCpuLoad.store (previousLoad * 0.92f + instantLoad * 0.08f, std::memory_order_relaxed);
    if (budgetSeconds > 0.0 && elapsedSeconds > budgetSeconds)
        audioDeadlineMisses.fetch_add (1, std::memory_order_relaxed);
}

// The export loudness target is project state, not a host parameter: nobody
// performs with it, and it must not crowd the host's parameter list. It lives on
// the APVTS state tree, so it is saved and loaded with the project.
int MainPluginProcessor::getExportLoudnessChoice() const
{
    return juce::jlimit (0, 3, (int) apvts.state.getProperty ("exportLoudness", 0));
}

void MainPluginProcessor::setExportLoudnessChoice (int choice)
{
    apvts.state.setProperty ("exportLoudness", juce::jlimit (0, 3, choice), nullptr);
}

double MainPluginProcessor::getExportLoudnessTarget() const
{
    static constexpr double targets[] { 0.0, -16.0, -14.0, -9.0 };
    return targets[getExportLoudnessChoice()];
}

void MainPluginProcessor::applyLimiter (juce::AudioBuffer<float>& buffer, float ceilingDb)
{
    lastLimiterCeilingDb = ceilingDb;
    const float minEnv = outputLimiter.process (buffer, ceilingDb);

    // Peak gain reduction in dB (0 = none), smoothed toward 0 so the meter falls back.
    const float grDb = minEnv < 1.0f ? -20.0f * std::log10 (juce::jmax (1.0e-4f, minEnv)) : 0.0f;
    const float prev = limiterGrDb.load (std::memory_order_relaxed);
    limiterGrDb.store (juce::jmax (grDb, prev * 0.80f), std::memory_order_relaxed);
}
