#include "MainPluginProcessor.h"
#if SATTARI_STEMDECK_NATIVE_MOBILE
#include "MobilePluginEditor.h"
#else
#include "MainPluginEditor.h"
#endif
#include "GainScale.h"

namespace
{
// Two-phase load (§A3). The single-phase path decodes AND analyses before the deck
// ever sees audio, so time-to-playable scaled with track length: measured 424ms at
// 2 minutes and 1365ms at 5, against a 200ms bound. Decode is the only work that has
// to precede sound; analysis is published afterwards through the deck's refined-
// analysis channel, which already existed for neural refinement.
class TwoPhaseAudioLoadJob final : public juce::ThreadPoolJob
{
public:
    using Decoded  = std::shared_ptr<DeckPlayer::LoadedAudio>;
    TwoPhaseAudioLoadJob (juce::File f,
                          std::function<Decoded (const juce::File&)> decodeFn,
                          std::function<void (TrackAnalysis&, const DeckPlayer::LoadedAudio&, const juce::File&)> analyseFn,
                          std::function<void (std::shared_ptr<const DeckPlayer::LoadedAudio>)> onAudioReady,
                          std::function<void (std::shared_ptr<const TrackAnalysis>)> onAnalysisReady)
        : ThreadPoolJob ("StemDeck audio load (2-phase)"), file (std::move (f)),
          decode (std::move (decodeFn)), analyse (std::move (analyseFn)),
          onAudio (std::move (onAudioReady)), onAnalysis (std::move (onAnalysisReady)) {}

    JobStatus runJob() override
    {
        auto loaded = decode (file);
        if (loaded == nullptr)
            return jobHasFinished;

        // PHASE 1 — the deck is playable from here.
        std::shared_ptr<const DeckPlayer::LoadedAudio> published = loaded;
        juce::MessageManager::callAsync ([published, cb = onAudio]() mutable
        { if (cb) cb (std::move (published)); });

        if (shouldExit())
            return jobHasFinished;

        // PHASE 2 — analysis into a SEPARATE object. `loaded` is now visible to the
        // audio thread, so filling its analysis field in place would be a race.
        auto analysis = std::make_shared<TrackAnalysis>();
        analyse (*analysis, *loaded, file);

        if (shouldExit())
            return jobHasFinished;

        juce::MessageManager::callAsync (
            [a = std::shared_ptr<const TrackAnalysis> (std::move (analysis)), cb = onAnalysis]() mutable
        { if (cb) cb (std::move (a)); });
        return jobHasFinished;
    }

private:
    juce::File file;
    std::function<Decoded (const juce::File&)> decode;
    std::function<void (TrackAnalysis&, const DeckPlayer::LoadedAudio&, const juce::File&)> analyse;
    std::function<void (std::shared_ptr<const DeckPlayer::LoadedAudio>)> onAudio;
    std::function<void (std::shared_ptr<const TrackAnalysis>)> onAnalysis;
};

class AudioLoadJob final : public juce::ThreadPoolJob
{
public:
    AudioLoadJob (juce::File f,
                  std::function<std::shared_ptr<const DeckPlayer::LoadedAudio>(const juce::File&)> loader,
                  std::function<void(std::shared_ptr<const DeckPlayer::LoadedAudio>)> done)
        : ThreadPoolJob ("StemDeck audio load"), file (std::move (f)), load (std::move (loader)), onDone (std::move (done)) {}

    JobStatus runJob() override
    {
        auto loaded = load (file);
        juce::MessageManager::callAsync ([loaded, cb = onDone]() mutable
        {
            if (cb)
                cb (std::move (loaded));
        });
        return jobHasFinished;
    }

private:
    juce::File file;
    std::function<std::shared_ptr<const DeckPlayer::LoadedAudio>(const juce::File&)> load;
    std::function<void(std::shared_ptr<const DeckPlayer::LoadedAudio>)> onDone;
};

// This build decodes bare char* literals as Latin-1; wrap non-ASCII text so it
// is interpreted as UTF-8 (otherwise "•" / "→" render as mojibake).
inline juce::String u8 (const char* s) { return juce::String (juce::CharPointer_UTF8 (s)); }

std::unique_ptr<juce::AudioParameterFloat> floatParam (const juce::String& id, const juce::String& name,
                                                       float min, float max, float def, const juce::String& suffix = {})
{
    juce::NormalisableRange<float> range (min, max, 0.001f);   // keep fine internal precision
    const auto unit = suffix.trim();                            // host-facing label only
    // Display 1 decimal place so readouts stay short ("120.0") instead of the
    // 0.001-interval default "120.000". The Slider appends its own unit suffix, so the
    // value text must NOT include the unit here, or it would double ("0.0 dB dB").
    return std::make_unique<juce::AudioParameterFloat> (juce::ParameterID (id, 1), name, range, def,
        juce::AudioParameterFloatAttributes()
            .withLabel (unit)
            .withStringFromValueFunction ([] (float v, int) { return juce::String (v, 1); }));
}

// Store dB for backward compatibility, but present the control as a universal
// 0..300% gain with 100% physically centred. Old project values therefore retain
// their exact loudness while the musician sees one consistent gain language.
std::unique_ptr<juce::AudioParameterFloat> percentGainParam (
    const juce::String& id, const juce::String& name, float minimumDb,
    float defaultDb)
{
    // Keep this continuous. kMaxDb is the exact 20*log10(3) endpoint and is not
    // an integer multiple of 0.001 dB from every minimum; snapping therefore
    // made AU hosts read the maximum back as ~0.99997 instead of exactly 1.0.
    juce::NormalisableRange<float> range (minimumDb, stemdeck::gainscale::kMaxDb);
    range.setSkewForCentre (0.0f);
    return std::make_unique<juce::AudioParameterFloat> (
        juce::ParameterID (id, 1), name, range,
        juce::jlimit (minimumDb, stemdeck::gainscale::kMaxDb, defaultDb),
        juce::AudioParameterFloatAttributes()
            .withLabel ("%")
            .withStringFromValueFunction ([] (float db, int)
            {
                return stemdeck::gainscale::percentTextFromDb (db);
            })
            .withValueFromStringFunction ([] (const juce::String& text)
            {
                return stemdeck::gainscale::percentToDb (text.getFloatValue());
            }));
}

std::unique_ptr<juce::AudioParameterFloat> linearPercentParam (
    const juce::String& id, const juce::String& name)
{
    juce::NormalisableRange<float> range (stemdeck::stemgain::kMin,
                                           stemdeck::stemgain::kMax, 0.001f);
    range.setSkewForCentre (stemdeck::stemgain::kUnity);
    return std::make_unique<juce::AudioParameterFloat> (
        juce::ParameterID (id, 1), name, range, stemdeck::stemgain::kUnity,
        juce::AudioParameterFloatAttributes()
            .withLabel ("%")
            .withStringFromValueFunction ([] (float percent, int)
            {
                return juce::String (juce::roundToInt (percent));
            })
            .withValueFromStringFunction ([] (const juce::String& text)
            {
                return juce::jlimit (stemdeck::stemgain::kMin,
                                     stemdeck::stemgain::kMax,
                                     text.getFloatValue());
            }));
}

std::unique_ptr<juce::AudioParameterChoice> choiceParam (const juce::String& id, const juce::String& name,
                                                         const juce::StringArray& choices, int def)
{
    return std::make_unique<juce::AudioParameterChoice> (juce::ParameterID (id, 1), name, choices, def);
}

juce::File withSuffix (const juce::File& file, const juce::String& suffix)
{
    return file.getParentDirectory().getChildFile (file.getFileNameWithoutExtension() + suffix).withFileExtension ("wav");
}

juce::String deckNameFor (int deckIndex)
{
    return "Deck " + juce::String::charToString ((juce_wchar) ('A' + juce::jlimit (0, kMaxChannels - 1, deckIndex)));
}

// Crossfader response law. Returns { A/C-bus gain, B/D-bus gain } for a fader
// position in [0,1], shaped by `curve` (0 Smooth, 1 Linear, 2 Sharp, 3 Cut).
// `reverse` (hamster) flips the fader sense so the two busses trade ends.
inline std::pair<float, float> crossfaderBusGains (float x, int curve, bool reverse) noexcept
{
    x = juce::jlimit (0.0f, 1.0f, x);
    if (reverse)
        x = 1.0f - x;

    const float halfPi = juce::MathConstants<float>::halfPi;
    switch (juce::jlimit (0, 3, curve))
    {
        case 1:   // Linear — constant-sum; gentle -6 dB dip through the centre.
            return { 1.0f - x, x };

        case 2:   // Sharp — equal-power on a centre-steepened position warp.
        {
            const float d  = x - 0.5f;                                   // -0.5..0.5
            const float w  = std::copysign (std::pow (std::abs (d) * 2.0f, 0.45f), d);
            const float xs = juce::jlimit (0.0f, 1.0f, 0.5f + 0.5f * w); // steeper near centre
            return { std::cos (xs * halfPi), std::sin (xs * halfPi) };
        }

        case 3:   // Cut / transform — each side full except in a narrow edge band.
        {
            const float band = 0.10f;
            return { juce::jlimit (0.0f, 1.0f, (1.0f - x) / band),
                     juce::jlimit (0.0f, 1.0f, x / band) };
        }

        default:  // Smooth — classic equal-power blend.
            return { std::cos (x * halfPi), std::sin (x * halfPi) };
    }
}

float readPreviewSample (const DeckPlayer::LoadedAudio& audio,
                         const ChunkedAudioFile::ReadView& streamView,
                         int channel, double position) noexcept
{
    if (audio.streamed != nullptr)
        return ChunkedAudioFile::readInterpolated (streamView, channel, position);

    const auto& source = audio.audio;
    if (source.getNumChannels() <= 0 || source.getNumSamples() <= 0)
        return 0.0f;

    const int ch = juce::jlimit (0, source.getNumChannels() - 1, channel);
    const int i0 = juce::jlimit (0, source.getNumSamples() - 1,
                                 (int) std::floor (position));
    const int i1 = juce::jmin (source.getNumSamples() - 1, i0 + 1);
    const float fraction = (float) juce::jlimit (0.0, 1.0, position - std::floor (position));
    return source.getSample (ch, i0)
         + fraction * (source.getSample (ch, i1) - source.getSample (ch, i0));
}
}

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
                if(currentCueOutput&&channelCue[(size_t)deckSlot].load()&&!musicalScenes.ownsChannel(deckSlot))
                    for(int c=0;c<juce::jmin(source.getNumChannels(),currentCueOutput->getNumChannels());++c)
                        currentCueOutput->addFrom(c,0,source,c,0,numSamples,.7f);
                if (captureCurrentBlock && juce::isPositiveAndBelow (deckSlot, kMaxChannels))
                    deckSourceRecorders[(size_t) deckSlot].captureBlock (source, false, numSamples);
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
        if (!phrase && currentBlockMidi != nullptr
            && (inputBody == nullptr || ! inputBody->bypassChannelLatency())
            && i < HostGraph::kNumChannelChains)
            hostGraph.processChain (
                HostGraph::channelChain (i), buf, *currentBlockMidi);

        if (i < kMaxChannels)
        {
            if (currentCueOutput != nullptr && channelCue[(size_t)i].load() && (type!=ChannelType::trackDeck||phrase))
                for(int c=0;c<juce::jmin(currentCueOutput->getNumChannels(),buf.getNumChannels());++c)
                    currentCueOutput->addFrom(c,0,buf,c,0,numSamples,.7f);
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
            for (int c = 0; c < 2 && c < buf.getNumChannels(); ++c)
            {
                const float blockPeak = buf.getMagnitude (c, 0, numSamples);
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
    setLatencySamples (maxChainLatency + masterLat);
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

// ── A1 phase 3: converted controls ───────────────────────────────────────────
// These no longer mutate state directly. They emit an event; applyEvent() performs
// the change. Replay calls applyEvent() with the same event and therefore takes the
// identical path — that equivalence is the whole basis of the gate.
void MainPluginProcessor::toggleChannelMute (int index)
{
    if (! juce::isPositiveAndBelow (index, (int) channels.size())) return;
    auto& ch = channels[(size_t) index];
    if (ch == nullptr) return;

    stemdeck::events::Scope sc;
    sc.kind    = stemdeck::events::ScopeKind::channel;
    sc.channel = ch->id;
    eventDispatcher->dispatchParam (sc, stemdeck::events::ParamId::channelMute,
                                    ch->isMuted() ? 0.0 : 1.0);
}

void MainPluginProcessor::toggleChannelSolo (int index)
{
    if (! juce::isPositiveAndBelow (index, (int) channels.size())) return;
    auto& ch = channels[(size_t) index];
    if (ch == nullptr) return;

    stemdeck::events::Scope sc;
    sc.kind    = stemdeck::events::ScopeKind::channel;
    sc.channel = ch->id;
    eventDispatcher->dispatchParam (sc, stemdeck::events::ParamId::channelSolo,
                                    ch->isSoloed() ? 0.0 : 1.0);
}

// The ONE place converted state changes. Live dispatch and replay both land here.
void MainPluginProcessor::applyEvent (const stemdeck::events::Event& e)
{
    using namespace stemdeck::events;
    if (e.type == EventType::channelAdd)
    {
        if (channelIndexForId ((ChannelID) e.channelAdd.id) >= 0
            || (int) channels.size() >= kMaxChannels)
            return;
        ChannelType type = ChannelType::trackDeck;
        switch (e.channelAdd.kind)
        {
            case ChannelKind::input:          type = ChannelType::input; break;
            case ChannelKind::midiInstrument:type = ChannelType::midiInstrument; break;
            case ChannelKind::sampler:        type = ChannelType::sampler; break;
            case ChannelKind::pluginHost:     type = ChannelType::pluginHost; break;
            case ChannelKind::trackDeck:
            case ChannelKind::count:
            default:                          break;
        }
        const int slot = juce::jlimit (
            0, kMaxChannels - 1, (int) e.channelAdd.slotIndex);
        for (const auto& existing : channels)
            if (existing != nullptr && existing->slotIndex == slot)
                return;   // malformed replay: two channels cannot own one bank
        auto channel = makeChannel (
            slot, type, (ChannelID) e.channelAdd.id);
        if (!channel) return;
        channel->prepare (
            currentSampleRate > 0.0 ? currentSampleRate : 44100.0,
            juce::jmax (1, preparedBlockSize),
            juce::jmax (1, getChannelCountOfBus(false,0)));
        channels.push_back (std::move (channel));
        publishChannels();
        refreshLatencyCompensation();
        return;
    }
    if (e.type == EventType::channelRemove)
    {
        const int index = channelIndexForId (
            (ChannelID) e.channelRemove.id);
        if (! juce::isPositiveAndBelow (
                index, (int) channels.size())
            || channels.size() <= 1)
            return;
        const int retiredSlot = channels[(size_t) index]->slotIndex;
        if (juce::isPositiveAndBelow (retiredSlot, kMaxChannels))
            for (auto& generation : deckLoadGeneration[(size_t) retiredSlot])
                generation.fetch_add (1, std::memory_order_relaxed);
        channels.erase (channels.begin() + index);
        publishChannels();
        refreshLatencyCompensation();
        return;
    }
    if (e.type == EventType::channelReorder)
    {
        const int from = channelIndexForId (
            (ChannelID) e.channelReorder.id);
        const int to = juce::jlimit (
            0, (int) channels.size() - 1,
            (int) e.channelReorder.toPos);
        if (! juce::isPositiveAndBelow (
                from, (int) channels.size()) || from == to)
            return;
        auto channel = channels[(size_t) from];
        channels.erase (channels.begin() + from);
        channels.insert (channels.begin() + to, std::move (channel));
        publishChannels();
        return;
    }
    if (e.type == EventType::transport)
    {
        const int transportSlot = channelSlotForId ((ChannelID) e.scope.channel);
        if (! juce::isPositiveAndBelow (transportSlot, numDecks))
            return;

        const auto loaded = deckAt (transportSlot).getLoadedAudio();
        const double sourceRate = loaded != nullptr ? loaded->sourceSampleRate : 0.0;
        const double bpm = juce::jmax (1.0, (double) getFloatParam (
            deckIds[(size_t) transportSlot].bpm));
        const auto secondsForBeat = [bpm] (double beat) { return beat * 60.0 / bpm; };
        const auto seekSecondsDirect = [this, transportSlot, sourceRate] (double seconds)
        {
            if (sourceRate > 0.0)
                deckAt (transportSlot).seekToSamples (
                    juce::jmax (0.0, seconds) * sourceRate);
        };

        switch (e.transport.action)
        {
            case TransportAction::play:
            case TransportAction::stop:
                if (auto* p = apvts.getParameter (deckIds[(size_t) transportSlot].play))
                {
                    applyingEvent.store (true, std::memory_order_release);
                    p->setValueNotifyingHost (
                        e.transport.action == TransportAction::play ? 1.0f : 0.0f);
                    applyingEvent.store (false, std::memory_order_release);
                }
                break;
            case TransportAction::cue:         seekSecondsDirect (0.0); break;
            case TransportAction::cueRelease:  break;
            case TransportAction::seek:
                seekSecondsDirect (secondsForBeat (e.transport.positionBeats));
                break;
            case TransportAction::beatJump:
                seekSecondsDirect (getDeckPlayheadSeconds (transportSlot)
                    + secondsForBeat (e.transport.lengthBeats));
                break;
            case TransportAction::loopSet:
                if (sourceRate > 0.0)
                {
                    const double start = secondsForBeat (e.transport.positionBeats)
                                       * sourceRate;
                    const double end = secondsForBeat (
                        e.transport.positionBeats + e.transport.lengthBeats)
                                     * sourceRate;
                    deckAt (transportSlot).setLoopRegion (start, end);
                }
                break;
            case TransportAction::loopOn:      deckAt (transportSlot).setLoopActive (true); break;
            case TransportAction::loopOff:     deckAt (transportSlot).setLoopActive (false); break;
            case TransportAction::loopClear:   deckAt (transportSlot).clearLoopRegion(); break;
            case TransportAction::loopRollOn:
                deckAt (transportSlot).beginLoopRoll (
                    secondsForBeat (e.transport.lengthBeats));
                break;
            case TransportAction::loopRollOff: deckAt (transportSlot).endLoopRoll(); break;
            case TransportAction::count:       break;
        }
        return;
    }
    if (e.type == EventType::marker)
    {
        const int markerSlot = channelSlotForId ((ChannelID) e.scope.channel);
        if (! juce::isPositiveAndBelow (markerSlot, numDecks))
            return;
        const int marker = (int) e.marker.index;
        if (juce::isPositiveAndBelow (marker, numHotCues))
        {
            const double bpm = juce::jmax (1.0, (double) getFloatParam (
                deckIds[(size_t) markerSlot].bpm));
            apvts.state.setProperty (hotCueProperty (markerSlot, marker),
                e.marker.atBeat < 0.0 ? -1.0 : e.marker.atBeat * 60.0 / bpm,
                nullptr);
        }
        return;
    }
    if (e.type != EventType::param) return;

    const bool positionalInsertScope = e.scope.kind == ScopeKind::insert;
    std::shared_ptr<Channel> targetChannel;
    if (e.scope.kind != ScopeKind::master && ! positionalInsertScope)
    {
        const auto snapshot = channelGraph.current();
        for (const auto& channel : snapshot->channels)
            if (channel != nullptr
                && channel->id == (ChannelID) e.scope.channel)
            {
                targetChannel = channel;
                break;
            }
    }
    const int slot = positionalInsertScope
                         ? (int) e.scope.channel
                         : targetChannel != nullptr
                               ? targetChannel->slotIndex : -1;
    // Input strips share the same captured EQ/FX parameter language as decks,
    // but their DSP belongs to the body, not an unused deck parameter bank.
    if (e.scope.kind == ScopeKind::channel && targetChannel != nullptr)
        if(auto* instrument=dynamic_cast<MidiInstrumentBody*>(targetChannel->getBody()))
        {
            switch(e.param.id)
            {
                case ParamId::eqLow:instrument->setLowDb((float)e.param.value);return;
                case ParamId::eqMid:instrument->setMidDb((float)e.param.value);return;
                case ParamId::eqHigh:instrument->setHighDb((float)e.param.value);return;
                case ParamId::filter:instrument->setFilter((1.f-(float)e.param.value)*.5f);return;
                default:break;
            }
        }
    if (e.scope.kind == ScopeKind::channel && targetChannel != nullptr)
        if (auto* input = dynamic_cast<InputBody*> (targetChannel->getBody()))
        {
            const float value = (float) e.param.value;
            switch (e.param.id)
            {
                case ParamId::eqLow: input->setLowDb (value); return;
                case ParamId::eqMid: input->setMidDb (value); return;
                case ParamId::eqHigh: input->setHighDb (value); return;
                case ParamId::filter: input->setFilter ((1.0f - value) * 0.5f); return;
                case ParamId::reverbMix: input->setReverbMix (value); return;
                case ParamId::echoMix: input->setEchoMix (value); return;
                default: break;
            }
        }
    switch (e.param.id)
    {
        case ParamId::originalMixPlayback:
            if (targetChannel != nullptr && targetChannel->type() == ChannelType::trackDeck
                && juce::isPositiveAndBelow (slot, numDecks))
                deckAt (slot).setOriginalMixPlayback (e.param.value > 0.5);
            break;
        case ParamId::musicalSceneQueue:
            if(e.param.stableId!=0)
            {
                const auto* prepared=musicalScenes.prepared((int)e.param.index);
                if(!prepared||(std::uint64_t)prepared->id.hashCode64()!=e.param.stableId)break;
            }
            musicalScenes.setRunning(true);
            musicalScenes.queue((int)e.param.index,(int)e.param.value); break;
        case ParamId::musicalSceneCancel:
            if(e.param.index>=numMusicalScenes) musicalScenes.stop();
            else musicalScenes.cancel((int)e.param.index); break;
        case ParamId::channelCue:
            if(juce::isPositiveAndBelow(slot,kMaxChannels))channelCue[(size_t)slot].store(e.param.value>.5);break;
        case ParamId::channelSend:
            if(juce::isPositiveAndBelow(slot,kMaxChannels))channelSend[(size_t)slot].store(std::isfinite(e.param.value)?juce::jlimit(0.f,1.f,(float)e.param.value):0.f);break;
        case ParamId::sendReturn:
            sendReturnLevel.store(std::isfinite(e.param.value)?juce::jlimit(0.f,1.f,(float)e.param.value):0.f);break;
        case ParamId::samplerRoot:
            if(auto* sampler=targetChannel?dynamic_cast<SamplerBody*>(targetChannel->getBody()):nullptr)
            {
                if(isMasterRecording()&&sampler->getRootNote()!=juce::jlimit(0,127,(int)e.param.value))midiRoutingPrinted[(size_t)slot].store(true);
                sampler->setRootNote((int)e.param.value);
            }
            break;
        case ParamId::performanceTransport:
            performanceTransportRunning.store(e.param.value>.5);musicalScenes.setRunning(e.param.value>.5);break;
        case ParamId::channelMute:
            if (targetChannel != nullptr)
                targetChannel->setMuted (e.param.value > 0.5);
            break;

        case ParamId::channelSolo:
            if (targetChannel != nullptr)
                targetChannel->setSoloed (e.param.value > 0.5);
            break;

        case ParamId::stemMute:
        case ParamId::stemSolo:
        {
            const int stem = (int) e.scope.stemLane - (int) StemLane::drums;
            if (targetChannel == nullptr
                || ! juce::isPositiveAndBelow (slot, numDecks)
                || ! juce::isPositiveAndBelow (stem, HostGraph::kNumStemsPerDeck))
                break;

            auto parameterFor = [this, slot] (int s) -> juce::RangedAudioParameter*
            {
                const int lane = DeckPlayer::drumsStem + s;
                return apvts.getParameter (deckPrefix (slot) + "Stem"
                                           + DeckPlayer::stemLaneId (lane) + "Gain");
            };
            auto writeGain = [this, &parameterFor] (int s, float percent)
            {
                if (auto* p = parameterFor (s))
                {
                    applyingEvent.store (true, std::memory_order_release);
                    p->setValueNotifyingHost (p->convertTo0to1 (percent));
                    applyingEvent.store (false, std::memory_order_release);
                }
            };

            constexpr float muteEpsilon = 0.5f;
            const bool enabled = e.param.value > 0.5;
            if (e.param.id == ParamId::stemMute)
            {
                if (auto* p = parameterFor (stem))
                {
                    const float current = p->convertFrom0to1 (p->getValue());
                    if (enabled && current > muteEpsilon)
                        stemRestoreGain[(size_t) slot][(size_t) stem] = current;
                }
                stemMuted[(size_t) slot][(size_t) stem] = enabled;
                writeGain (stem, enabled ? stemdeck::stemgain::kMin
                                         : stemRestoreGain[(size_t) slot][(size_t) stem]);
            }
            else
            {
                stemSoloLane[(size_t) slot] = enabled ? stem : -1;
                for (int s = 0; s < HostGraph::kNumStemsPerDeck; ++s)
                {
                    if (auto* p = parameterFor (s))
                    {
                        const float current = p->convertFrom0to1 (p->getValue());
                        if (current > muteEpsilon)
                            stemRestoreGain[(size_t) slot][(size_t) s] = current;
                    }

                    const bool shouldMute = enabled ? s != stem
                                                    : stemMuted[(size_t) slot][(size_t) s];
                    writeGain (s, shouldMute ? stemdeck::stemgain::kMin
                                             : stemRestoreGain[(size_t) slot][(size_t) s]);
                }
            }
            break;
        }

        case ParamId::cfSide:
            if (slot >= 0) applyDeckCfSide (slot, (int) e.param.value);
            break;

        case ParamId::slipMode:
            if (slot >= 0)
                deckAt (slot).setSlipEnabled (e.param.value > 0.5);
            break;

        case ParamId::padTrigger:
            if (juce::isPositiveAndBelow ((int) e.param.index, PadBank::numPads))
                padBank.triggerPad ((int) e.param.index);
            break;
        case ParamId::padStop:
            if (juce::isPositiveAndBelow ((int)e.param.index,PadBank::numPads))
                padBank.stopPad((int)e.param.index);
            break;

        // ── Input / instrument channels ──────────────────────────────────────
        // No APVTS parameter behind these: they live on the channel BODY, so they
        // are applied directly here rather than through the bridge.
        case ParamId::inputGain:
        case ParamId::inputMonitor:
        case ParamId::inputSource:
        case ParamId::inputArmed:
        case ParamId::inputLowLatency:
            if (auto* in = targetChannel != nullptr
                               ? dynamic_cast<InputBody*> (
                                     targetChannel->getBody())
                               : nullptr)
            {
                if (e.param.id == ParamId::inputGain)         in->setInputGain ((float) e.param.value);
                else if (e.param.id == ParamId::inputMonitor) in->setMonitorEnabled (e.param.value > 0.5);
                else if (e.param.id == ParamId::inputArmed) in->setRecordArmed (e.param.value > 0.5);
                else if (e.param.id == ParamId::inputLowLatency) in->setLowLatency (e.param.value > 0.5);
                else                                          in->setSourceChannel ((int) e.param.value);
            }
            break;

        case ParamId::inputCompThreshold:
        case ParamId::inputCompRatio:
        case ParamId::inputCompAttack:
        case ParamId::inputCompRelease:
            if (auto* input = targetChannel != nullptr ? dynamic_cast<InputBody*>(targetChannel->getBody()) : nullptr)
            {
                const float value=(float)e.param.value;
                if(e.param.id==ParamId::inputCompThreshold) input->setCompThreshold(value);
                else if(e.param.id==ParamId::inputCompRatio) input->setCompRatio(value);
                else if(e.param.id==ParamId::inputCompAttack) input->setCompAttack(value);
                else input->setCompRelease(value);
            }
            break;

        case ParamId::instGain:
        case ParamId::instMidiChannel:
            if(isMasterRecording()&&e.param.id==ParamId::instMidiChannel&&juce::isPositiveAndBelow(slot,kMaxChannels))midiRoutingPrinted[(size_t)slot].store(true);
            if (auto* mi = targetChannel != nullptr
                               ? dynamic_cast<MidiInstrumentBody*> (
                                     targetChannel->getBody())
                               : nullptr)
            {
                if (e.param.id == ParamId::instGain) mi->setGain ((float) e.param.value);
                else                                 mi->setMidiChannel ((int) e.param.value);
            }
            else if(auto* sampler=targetChannel?dynamic_cast<SamplerBody*>(targetChannel->getBody()):nullptr)
            {
                if(e.param.id==ParamId::instGain)sampler->setGain((float)e.param.value);
                else sampler->setMidiChannel((int)e.param.value);
            }
            break;

        // ── FX insert bypass ─────────────────────────────────────────────────
        // Scope carries the chain in `channel` and the insert POSITION in `index`,
        // because HostGraph addresses inserts positionally.
        case ParamId::insertBypass:
            if (slot >= 0) setChainPluginBypassed (slot, (int) e.param.index, e.param.value > 0.5);
            break;

        case ParamId::insertParam:
        {
            const int insertIndex = (int) ((e.param.index >> 16) & 0xffffu);
            const int parameterIndex = (int) (e.param.index & 0xffffu);
            hostGraph.setPluginParameterByStableId (
                (HostGraph::Chain) slot, insertIndex, e.param.stableId,
                parameterIndex, (float) e.param.value);
            hostedParameterValues[
                std::make_tuple (slot, insertIndex, e.param.stableId)]
                    = (float) e.param.value;
            break;
        }

        case ParamId::chainMix:
            if (slot >= 0) hostGraph.setChainMix ((HostGraph::Chain) slot, (float) e.param.value);
            break;

        case ParamId::chainBypass:
            if (slot >= 0) hostGraph.setChainBypassed ((HostGraph::Chain) slot, e.param.value > 0.5);
            break;

        case ParamId::gainStem:
        case ParamId::channelGain:
        case ParamId::eqLow:
        case ParamId::eqMid:
        case ParamId::eqHigh:
        case ParamId::filter:
        case ParamId::pitchSemitones:
        case ParamId::keyTarget:
        case ParamId::keyLockOn:
        case ParamId::bpmSource:
        case ParamId::tempoInterp:
        case ParamId::syncMode:
        case ParamId::crossfader:
        case ParamId::crossfaderCurve:
        case ParamId::masterGain:
        case ParamId::limiterCeiling:
        case ParamId::masterKey:
        case ParamId::channelFader:
        case ParamId::fullMixGain:
        case ParamId::pitchStem:
        case ParamId::filterStem:
        case ParamId::sendStem:
        case ParamId::reverbMix:
        case ParamId::echoMix:
        case ParamId::deckPlay:
        case ParamId::deckSync:
        case ParamId::liveKeyOn:
        case ParamId::beatOffset:
        case ParamId::downbeat:
        case ParamId::crossfaderReverse:
        case ParamId::masterBpm:
        case ParamId::hostSync:
        case ParamId::beatSync:
        case ParamId::micMonitorGlobal:
        case ParamId::micGainGlobal:
        case ParamId::liveInstrumentOn:
        case ParamId::liveInstrumentGain:
        case ParamId::masterFxX:
        case ParamId::masterFxY:
        case ParamId::smartMasterOn:
        case ParamId::smartMasterMode:
        case ParamId::smartMasterAmount:
        case ParamId::stemLink:
        case ParamId::padGain:
        case ParamId::transitionFrom:
        case ParamId::transitionTo:
        case ParamId::transitionCurve:
        case ParamId::masterStemGain:
        case ParamId::masterStemMute:
        case ParamId::masterStemSolo:
        {
            // APVTS-backed params: write the parameter with the guard set so the
            // resulting notification is not dispatched straight back.
            const auto apvtsId = apvtsIdFor (e);
            if (apvtsId.isNotEmpty())
                if (auto* p = apvts.getParameter (apvtsId))
                {
                    applyingEvent.store (true, std::memory_order_release);
                    p->setValueNotifyingHost (p->convertTo0to1 ((float) e.param.value));
                    applyingEvent.store (false, std::memory_order_release);
                }
            break;
        }

        case ParamId::count:
            break;
    }
}

bool MainPluginProcessor::isChannelMuted (int index) const
{
    if (juce::isPositiveAndBelow (index, (int) channels.size()))
        if (auto& ch = channels[(size_t) index]) return ch->isMuted();
    return false;
}

bool MainPluginProcessor::isChannelSoloed (int index) const
{
    if (juce::isPositiveAndBelow (index, (int) channels.size()))
        if (auto& ch = channels[(size_t) index]) return ch->isSoloed();
    return false;
}

int MainPluginProcessor::getNumTrackDecks() const
{
    int n = 0;
    for (auto& ch : channels)
        if (ch != nullptr && ch->type() == ChannelType::trackDeck) ++n;
    return n;
}

std::vector<MidiCapture::CapturedNote> MainPluginProcessor::getCapturedMidiNotes (double bpm) const
{
    const double useBpm = bpm > 1.0 ? bpm : 120.0;
    return midiCapture.takeNotes (currentSampleRate, useBpm,
                                  recordingSampleCounter.load (std::memory_order_relaxed));
}

juce::String MainPluginProcessor::getChannelName (int index) const
{
    if (juce::isPositiveAndBelow (index, (int) channels.size()))
        if (auto& ch = channels[(size_t) index])
            return ch->name;
    return {};
}

void MainPluginProcessor::setChannelName (int index, const juce::String& name)
{
    if (! juce::isPositiveAndBelow (index, (int) channels.size())) return;
    if (auto& channel = channels[(size_t) index])
        channel->name = name.trim().substring (0, 64);
}

int MainPluginProcessor::getChannelEditorPage (int index) const
{
    const auto id = channelIdForIndex (index);
    if (id < 0) return 0;
    return (int) apvts.state.getProperty ("channelEditorPage_" + juce::String (id), 0);
}

void MainPluginProcessor::setChannelEditorPage (int index, int page)
{
    const auto id = channelIdForIndex (index);
    if (id < 0) return;
    apvts.state.setProperty ("channelEditorPage_" + juce::String (id),
                             juce::jlimit (0, 4, page), nullptr);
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
        p.keyTarget = d + "KeyTarget";  p.pitch = d + "Pitch";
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
    // The provider can enqueue decoded-stem jobs on loadPool. Stop that producer
    // first so the analysis pool has a closed, finite set of work to drain.
    stemProvider.shutdown();
    // Neural inference cannot be destroyed underneath Ort::Session::Run. The old
    // 1.5 s timeout allowed member teardown to continue while a full-track job was
    // still inside ONNX, producing a repeatable RunSince use-after-free. Jobs now
    // poll aliveFlag between chunks, and teardown waits for the current chunk to
    // return. Destroying the pool here (rather than at automatic member teardown)
    // guarantees its worker threads are gone while both neural engines still exist.
    if (loadPool != nullptr)
    {
        loadPool->removeAllJobs (true, -1);
        loadPool.reset();
    }

}


// ── APVTS <-> event mapping (A1 phase 3) ─────────────────────────────────────
// One table, used in BOTH directions, so a parameter and its event can never drift
// apart: mapApvtsId turns a parameter change into an event, apvtsIdFor turns an
// event back into the parameter to write. A mapping present in one direction only
// would make a control capture but not replay, or replay but not capture.
namespace
{
struct DeckSuffixMap { const char* suffix; stemdeck::events::ParamId id; };
const DeckSuffixMap kDeckSuffixes[] = {
    { "Play",                stemdeck::events::ParamId::deckPlay },
    { "Volume",              stemdeck::events::ParamId::channelGain },
    { "Fader",               stemdeck::events::ParamId::channelFader },
    { "Low",                 stemdeck::events::ParamId::eqLow },
    { "Mid",                 stemdeck::events::ParamId::eqMid },
    { "High",                stemdeck::events::ParamId::eqHigh },
    { "Filter",              stemdeck::events::ParamId::filter },
    { "Pitch",               stemdeck::events::ParamId::pitchSemitones },
    { "KeyLock",             stemdeck::events::ParamId::keyLockOn },
    { "KeyTarget",           stemdeck::events::ParamId::keyTarget },
    { "Bpm",                 stemdeck::events::ParamId::bpmSource },
    { "BeatOffset",          stemdeck::events::ParamId::beatOffset },
    { "Downbeat",            stemdeck::events::ParamId::downbeat },
    { "TempoInterpretation", stemdeck::events::ParamId::tempoInterp },
    { "SyncMode",            stemdeck::events::ParamId::syncMode },
    { "Sync",                stemdeck::events::ParamId::deckSync },
    { "LiveKey",             stemdeck::events::ParamId::liveKeyOn },
    { "RevMix",              stemdeck::events::ParamId::reverbMix },
    { "EchoMix",             stemdeck::events::ParamId::echoMix },
};

struct GlobalMap { const char* id; stemdeck::events::ParamId pid; };
const GlobalMap kGlobals[] = {
    { "master",         stemdeck::events::ParamId::masterGain },
    { "limiterCeiling", stemdeck::events::ParamId::limiterCeiling },
    { "masterKey",      stemdeck::events::ParamId::masterKey },
    { "crossfader",      stemdeck::events::ParamId::crossfader },
    { "crossfaderCurve", stemdeck::events::ParamId::crossfaderCurve },
    { "crossfaderReverse", stemdeck::events::ParamId::crossfaderReverse },
    { "masterBpm",       stemdeck::events::ParamId::masterBpm },
    { "hostSync",        stemdeck::events::ParamId::hostSync },
    { "beatSync",        stemdeck::events::ParamId::beatSync },
    { "micMonitor",      stemdeck::events::ParamId::micMonitorGlobal },
    { "micGain",         stemdeck::events::ParamId::micGainGlobal },
    { "liveInstrument",  stemdeck::events::ParamId::liveInstrumentOn },
    { "liveInstrumentGain", stemdeck::events::ParamId::liveInstrumentGain },
    { "masterFxX",       stemdeck::events::ParamId::masterFxX },
    { "masterFxY",       stemdeck::events::ParamId::masterFxY },
    { "smartMasterOn",   stemdeck::events::ParamId::smartMasterOn },
    { "smartMasterMode", stemdeck::events::ParamId::smartMasterMode },
    { "smartMasterAmount", stemdeck::events::ParamId::smartMasterAmount },
    { "stemLink",        stemdeck::events::ParamId::stemLink },
    { "transitionFrom",  stemdeck::events::ParamId::transitionFrom },
    { "transitionTo",    stemdeck::events::ParamId::transitionTo },
    { "transitionCurve", stemdeck::events::ParamId::transitionCurve },
};
} // namespace

MainPluginProcessor::ParamMapping MainPluginProcessor::mapApvtsId (const juce::String& id) const
{
    using namespace stemdeck::events;
    ParamMapping m;

    static const char* const masterStemIds[4] = { "Drums", "Bass", "Music", "Vocals" };
    for (int stem = 0; stem < 4; ++stem)
    {
        const auto prefix = "masterStem" + juce::String (masterStemIds[stem]);
        if (id == prefix + "Gain" || id == prefix + "Mute" || id == prefix + "Solo")
        {
            m.valid = true;
            m.scope.kind = ScopeKind::master;
            m.scope.stemLane = (StemLane) (stem + 1);
            m.index = (std::uint32_t) stem;
            m.id = id.endsWith ("Gain") ? ParamId::masterStemGain
                 : id.endsWith ("Mute") ? ParamId::masterStemMute
                                         : ParamId::masterStemSolo;
            return m;
        }
    }

    for (const auto& g : kGlobals)
        if (id == g.id)
        {
            m.valid = true; m.id = g.pid; m.scope.kind = ScopeKind::master;
            return m;
        }

    if (id.startsWith ("pad") && id.endsWith ("Gain"))
    {
        const int pad = id.substring (3, id.length() - 4).getIntValue() - 1;
        if (juce::isPositiveAndBelow (pad, PadBank::numPads))
        {
            m.valid = true;
            m.id = ParamId::padGain;
            m.scope.kind = ScopeKind::master;
            m.index = (std::uint32_t) pad;
        }
        return m;
    }

    if (! id.startsWith ("deck") || id.length() < 5)
        return m;

    const int deck = id[4] - 'A';
    if (! juce::isPositiveAndBelow (deck, numDecks))
        return m;

    // Parameter banks exist ahead of their channels so a live session can grow
    // without changing the host-visible parameter list.  An unused bank has the
    // sentinel channel id -1.  Never dispatch that id: channelSlotForId (-1)
    // resolves to the first unused bank, so automation aimed at any later unused
    // bank would be echoed into that first bank.  Besides corrupting host state,
    // this made AU validation report apparently random Deck E parameter changes.
    const auto channelId = channelIdBySlot[(size_t) deck].load (
        std::memory_order_acquire);
    if (channelId < 0)
        return m;

    const auto rest = id.substring (5);

    // Per-stem gain/pitch/filter/send -> stable stem scope. Full Mix has no
    // StemLane enum value, so its trim is a channel-scoped parameter family.
    if (rest == "StemFullGain")
    {
        m.valid = true;
        m.id = ParamId::fullMixGain;
        m.scope.kind = ScopeKind::channel;
        m.scope.channel = channelId;
        return m;
    }

    if (rest.startsWith ("Stem"))
    {
        for (int lane = 1; lane < DeckPlayer::numStemLanes; ++lane)
        {
            const auto lanePrefix = "Stem" + DeckPlayer::stemLaneId (lane);
            if (! rest.startsWith (lanePrefix))
                continue;
            const auto property = rest.substring (lanePrefix.length());
            ParamId pid {};
            if      (property == "Gain")  pid = ParamId::gainStem;
            else if (property == "Pitch") pid = ParamId::pitchStem;
            else if (property == "Filt")  pid = ParamId::filterStem;
            else if (property == "Send")  pid = ParamId::sendStem;
            else continue;
            {
                m.valid = true;
                m.id = pid;
                m.scope.kind     = ScopeKind::stem;
                m.scope.channel = channelId;
                m.scope.stemLane = (StemLane) lane;
                return m;
            }
        }
        return m;   // full-mix trim is not a stem lane
    }

    for (const auto& d : kDeckSuffixes)
        if (rest == d.suffix)
        {
            m.valid = true; m.id = d.id;
            m.scope.kind = ScopeKind::channel;
            m.scope.channel = channelId;
            return m;
        }
    return m;
}

juce::String MainPluginProcessor::apvtsIdFor (const stemdeck::events::Event& e) const
{
    using namespace stemdeck::events;
    if (e.type != EventType::param) return {};

    for (const auto& g : kGlobals)
        if (e.param.id == g.pid) return g.id;

    if (e.param.id == ParamId::masterStemGain
        || e.param.id == ParamId::masterStemMute
        || e.param.id == ParamId::masterStemSolo)
    {
        static const char* const names[4] = { "Drums", "Bass", "Music", "Vocals" };
        const int stem = (int) e.param.index;
        if (! juce::isPositiveAndBelow (stem, 4)) return {};
        return "masterStem" + juce::String (names[stem])
             + (e.param.id == ParamId::masterStemGain ? "Gain"
              : e.param.id == ParamId::masterStemMute ? "Mute" : "Solo");
    }

    if (e.param.id == ParamId::padGain)
        return juce::isPositiveAndBelow ((int) e.param.index, PadBank::numPads)
                   ? "pad" + juce::String ((int) e.param.index + 1) + "Gain"
                   : juce::String {};

    const int deck = channelSlotForId ((ChannelID) e.scope.channel);
    if (! juce::isPositiveAndBelow (deck, numDecks)) return {};
    const auto pfx = deckPrefix (deck);

    if (e.param.id == ParamId::fullMixGain)
        return pfx + "StemFullGain";

    if (e.param.id == ParamId::gainStem
        || e.param.id == ParamId::pitchStem
        || e.param.id == ParamId::filterStem
        || e.param.id == ParamId::sendStem)
    {
        const int lane = (int) e.scope.stemLane;
        if (lane >= 1 && lane < DeckPlayer::numStemLanes)
        {
            const auto suffix = e.param.id == ParamId::gainStem   ? "Gain"
                              : e.param.id == ParamId::pitchStem  ? "Pitch"
                              : e.param.id == ParamId::filterStem ? "Filt"
                                                                  : "Send";
            return pfx + "Stem" + DeckPlayer::stemLaneId (lane) + suffix;
        }
        return {};
    }

    for (const auto& d : kDeckSuffixes)
        if (e.param.id == d.id) return pfx + d.suffix;
    return {};
}

void MainPluginProcessor::parameterChanged (const juce::String& parameterID, float newValue)
{
    // Re-entrancy guard: applyEvent writes the parameter, which notifies us straight
    // back. Without this, replaying one event would dispatch a new one forever.
    if (applyingEvent.load (std::memory_order_acquire))
        return;

    const auto m = mapApvtsId (parameterID);
    if (! m.valid || eventDispatcher == nullptr)
        return;

    // Beat-grid controls invalidate a vector-owning render plan. Never rebuild it
    // from this callback: DAWs are allowed to invoke parameter listeners on their
    // real-time thread. Publish a replacement asynchronously and let the current
    // coherent grid remain active for the handful of samples in between.
    if (parameterID.startsWith ("deck") && parameterID.length() >= 6)
    {
        const int deck = parameterID[4] - 'A';
        const auto suffix = parameterID.substring (5);
        if (juce::isPositiveAndBelow (deck, kMaxChannels)
            && (suffix == "Bpm" || suffix == "BeatOffset"
                || suffix == "Downbeat" || suffix == "TempoInterpretation"
                || suffix == "SyncMode"))
        {
            gridPublishNeeded[(size_t) deck].store (true, std::memory_order_release);
            triggerAsyncUpdate();
        }
    }

    eventDispatcher->dispatchParam (m.scope, m.id, (double) newValue,
                                    stemdeck::events::GestureFlag::none, m.index);
}

void MainPluginProcessor::handleAsyncUpdate()
{
    for (int deck = 0; deck < kMaxChannels; ++deck)
    {
        if (! gridPublishNeeded[(size_t) deck].exchange (
                false, std::memory_order_acq_rel))
            continue;

        const auto snapshot = channelGraph.current();
        std::shared_ptr<Channel> channel;
        for (const auto& candidate : snapshot->channels)
            if (candidate != nullptr && candidate->slotIndex == deck)
            {
                channel = candidate;
                break;
            }
        auto* body = channel != nullptr
                         ? dynamic_cast<TrackDeckBody*> (channel->getBody())
                         : nullptr;
        if (body == nullptr)
            continue;

        const auto deckAudio = deckAt (deck).getStemAudio (
            DeckPlayer::fullMixStem);
        const auto refined = deckAt (deck).getRefinedAnalysis();
        const auto analysis = refined != nullptr ? *refined
                            : deckAudio != nullptr ? deckAudio->analysis
                                                   : TrackAnalysis {};
        const auto& ids = deckIds[(size_t) deck];
        body->publishGridForAnalysis (
            analysis, deckAudio.get(), refined.get(),
            getFloatParam (ids.bpm), getFloatParam (ids.beatOffset),
            getFloatParam (ids.downbeat),
            (int) std::round (getFloatParam (ids.tempoInterp)),
            (int) std::round (getFloatParam (ids.syncMode)),
            warpMarkersForGrid (deck),
            warpMarkerRevision[(size_t) deck].load (std::memory_order_relaxed));
    }
}


// ── Dispatch helpers for body-backed controls (A1 phase 3) ───────────────────
// The editor calls these instead of reaching into a body's setter. Every one of them
// goes through the dispatcher, so the gesture is captured and replays identically.
namespace
{
stemdeck::events::Scope channelScope (ChannelID id)
{
    stemdeck::events::Scope sc;
    sc.kind    = stemdeck::events::ScopeKind::channel;
    sc.channel = id;
    return sc;
}
} // namespace

void MainPluginProcessor::setInputGainDispatched (int c, float linear)
{ eventDispatcher->dispatchParam (channelScope (channelIdForIndex (c)), stemdeck::events::ParamId::inputGain, (double) linear); }

void MainPluginProcessor::setInputMonitorDispatched (int c, bool on)
{ eventDispatcher->dispatchParam (channelScope (channelIdForIndex (c)), stemdeck::events::ParamId::inputMonitor, on ? 1.0 : 0.0); }
void MainPluginProcessor::setInputArmedDispatched (int c, bool on)
{ eventDispatcher->dispatchParam (channelScope (channelIdForIndex (c)), stemdeck::events::ParamId::inputArmed, on ? 1.0 : 0.0); }
void MainPluginProcessor::setInputLowLatencyDispatched (int c, bool on)
{ eventDispatcher->dispatchParam (channelScope (channelIdForIndex (c)), stemdeck::events::ParamId::inputLowLatency, on ? 1.0 : 0.0); }

void MainPluginProcessor::setInputSourceDispatched (int c, int deviceChannel)
{ eventDispatcher->dispatchParam (channelScope (channelIdForIndex (c)), stemdeck::events::ParamId::inputSource, (double) deviceChannel); }

void MainPluginProcessor::setInputEqDispatched (int c, int band, float db)
{
    constexpr std::array ids { stemdeck::events::ParamId::eqLow,
                              stemdeck::events::ParamId::eqMid,
                              stemdeck::events::ParamId::eqHigh };
    if (juce::isPositiveAndBelow (band, 3))
        eventDispatcher->dispatchParam (channelScope (channelIdForIndex (c)), ids[(size_t) band], db);
}
void MainPluginProcessor::setInputFilterDispatched (int c, float normalized)
{ eventDispatcher->dispatchParam (channelScope (channelIdForIndex (c)), stemdeck::events::ParamId::filter, (0.5 - normalized) * 2.0); }
void MainPluginProcessor::setInputReverbDispatched (int c, float wet)
{ eventDispatcher->dispatchParam (channelScope (channelIdForIndex (c)), stemdeck::events::ParamId::reverbMix, wet); }
void MainPluginProcessor::setInputEchoDispatched (int c, float wet)
{ eventDispatcher->dispatchParam (channelScope (channelIdForIndex (c)), stemdeck::events::ParamId::echoMix, wet); }
void MainPluginProcessor::setInputCompressorDispatched (int c,int control,float value)
{
    constexpr std::array ids {stemdeck::events::ParamId::inputCompThreshold,stemdeck::events::ParamId::inputCompRatio,
                              stemdeck::events::ParamId::inputCompAttack,stemdeck::events::ParamId::inputCompRelease};
    if(juce::isPositiveAndBelow(control,4))
        eventDispatcher->dispatchParam(channelScope(channelIdForIndex(c)),ids[(size_t)control],value);
}

void MainPluginProcessor::setInstGainDispatched (int c, float linear)
{ eventDispatcher->dispatchParam (channelScope (channelIdForIndex (c)), stemdeck::events::ParamId::instGain, (double) linear); }

void MainPluginProcessor::setInstMidiChannelDispatched (int c, int midiChannel)
{ eventDispatcher->dispatchParam (channelScope (channelIdForIndex (c)), stemdeck::events::ParamId::instMidiChannel, (double) midiChannel); }

namespace
{
stemdeck::events::Scope stemScope (ChannelID id, int stemIndex)
{
    stemdeck::events::Scope sc;
    sc.kind     = stemdeck::events::ScopeKind::stem;
    sc.channel  = id;
    sc.stemLane = (stemdeck::events::StemLane) (DeckPlayer::drumsStem + stemIndex);
    return sc;
}
} // namespace

void MainPluginProcessor::setStemMutedDispatched (int deckIndex, int stemIndex, bool muted)
{
    eventDispatcher->dispatchParam (stemScope (channelIdForSlot (deckIndex), stemIndex),
                                    stemdeck::events::ParamId::stemMute,
                                    muted ? 1.0 : 0.0);
}

void MainPluginProcessor::setStemSoloedDispatched (int deckIndex, int stemIndex, bool soloed)
{
    eventDispatcher->dispatchParam (stemScope (channelIdForSlot (deckIndex), stemIndex),
                                    stemdeck::events::ParamId::stemSolo,
                                    soloed ? 1.0 : 0.0);
}

bool MainPluginProcessor::isStemMuted (int deckIndex, int stemIndex) const
{
    const int slot = juce::isPositiveAndBelow (
                         deckIndex, (int) channels.size())
                         && channels[(size_t) deckIndex] != nullptr
                         ? channels[(size_t) deckIndex]->slotIndex : -1;
    return juce::isPositiveAndBelow (slot, numDecks)
        && juce::isPositiveAndBelow (stemIndex, HostGraph::kNumStemsPerDeck)
        && stemMuted[(size_t) slot][(size_t) stemIndex];
}

bool MainPluginProcessor::isStemSoloed (int deckIndex, int stemIndex) const
{
    const int slot = juce::isPositiveAndBelow (
                         deckIndex, (int) channels.size())
                         && channels[(size_t) deckIndex] != nullptr
                         ? channels[(size_t) deckIndex]->slotIndex : -1;
    return juce::isPositiveAndBelow (slot, numDecks)
        && juce::isPositiveAndBelow (stemIndex, HostGraph::kNumStemsPerDeck)
        && stemSoloLane[(size_t) slot] == stemIndex;
}

void MainPluginProcessor::setInsertBypassDispatched (int chainIndex, int insertPos, bool bypassed)
{
    stemdeck::events::Scope sc;
    sc.kind    = stemdeck::events::ScopeKind::insert;
    sc.channel = chainIndex;
    eventDispatcher->dispatchParam (sc, stemdeck::events::ParamId::insertBypass,
                                    bypassed ? 1.0 : 0.0, stemdeck::events::GestureFlag::none,
                                    (std::uint32_t) insertPos);
}

void MainPluginProcessor::setChainMixDispatched (int chainIndex, float mix)
{
    stemdeck::events::Scope sc;
    sc.kind = stemdeck::events::ScopeKind::insert;
    sc.channel = chainIndex;
    eventDispatcher->dispatchParam (sc, stemdeck::events::ParamId::chainMix,
                                    juce::jlimit (0.0, 1.0, (double) mix));
}

void MainPluginProcessor::setChainBypassDispatched (int chainIndex, bool bypassed)
{
    stemdeck::events::Scope sc;
    sc.kind = stemdeck::events::ScopeKind::insert;
    sc.channel = chainIndex;
    eventDispatcher->dispatchParam (sc, stemdeck::events::ParamId::chainBypass,
                                    bypassed ? 1.0 : 0.0);
}

void MainPluginProcessor::setInsertParameterDispatched (
    int chainIndex, int insertPos, int fallbackParameterIndex,
    std::uint64_t stableParameterId, float normalizedValue)
{
    stemdeck::events::Scope scope;
    scope.kind = stemdeck::events::ScopeKind::insert;
    scope.channel = chainIndex;
    const auto packed = ((std::uint32_t) juce::jlimit (0, 0xffff, insertPos) << 16)
                      | (std::uint32_t) juce::jlimit (
                            0, 0xffff, fallbackParameterIndex);
    eventDispatcher->dispatchParam (
        scope, stemdeck::events::ParamId::insertParam,
        (double) juce::jlimit (0.0f, 1.0f, normalizedValue),
        stemdeck::events::GestureFlag::none, packed, stableParameterId);
}

void MainPluginProcessor::pollHostedPluginParameterChanges()
{
    for (const auto& snapshot : hostGraph.getParameterSnapshots())
    {
        const auto key = std::make_tuple (
            snapshot.chainIndex, snapshot.insertIndex,
            snapshot.stableParameterId);
        auto [it, inserted] = hostedParameterValues.emplace (
            key, snapshot.normalizedValue);
        if (inserted
            || std::abs (it->second - snapshot.normalizedValue) < 1.0e-6f)
            continue;
        it->second = snapshot.normalizedValue;
        setInsertParameterDispatched (
            snapshot.chainIndex, snapshot.insertIndex,
            snapshot.fallbackParameterIndex, snapshot.stableParameterId,
            snapshot.normalizedValue);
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
        params.push_back (std::make_unique<juce::AudioParameterBool> (juce::ParameterID (deck + "KeyLock", 1), label + " Pitch Preserve Request", false));
        params.push_back (std::make_unique<juce::AudioParameterBool> (juce::ParameterID (deck + "LiveKey", 1), label + " Live Key Analysis", false));
        params.push_back (choiceParam (deck + "KeyTarget", label + " Match Target Key", keyTargetChoices(), 0));
        params.push_back (percentGainParam (deck + "Low", label + " Low", -24.0f, 0.0f));
        params.push_back (percentGainParam (deck + "Mid", label + " Mid", -24.0f, 0.0f));
        params.push_back (percentGainParam (deck + "High", label + " High", -24.0f, 0.0f));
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
    params.push_back (std::make_unique<juce::AudioParameterBool> (juce::ParameterID ("hostSync", 1), "Host Tempo Sync", true));
    params.push_back (std::make_unique<juce::AudioParameterBool> (juce::ParameterID ("beatSync", 1), "Host Beat/Grid Sync", false));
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
    params.push_back (std::make_unique<juce::AudioParameterBool> (juce::ParameterID ("smartMasterOn", 1), "AI Master", false));
    params.push_back (choiceParam ("smartMasterMode", "AI Master Mode",
                                   { "Streaming -14", "Club -9", "Warm -16" }, 0));
    params.push_back (floatParam ("smartMasterAmount", "AI Master Amount", 0.0f, 1.0f, 0.8f));
    params.push_back (choiceParam ("masterKey", "Master Key Target", keyTargetChoices(), 0));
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
        stopMasterRecording();
    currentSampleRate = sampleRate;
    preparedBlockSize = samplesPerBlock;
    limiterEnvelope = 1.0f;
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
        return value->load();
    return 0.0f;
}

bool MainPluginProcessor::getBoolParam (juce::StringRef id) const
{
    if (auto* value = apvts.getRawParameterValue (id))
        return value->load() > 0.5f;
    return false;
}

void MainPluginProcessor::processBlock (juce::AudioBuffer<float>& deviceBuffer, juce::MidiBuffer& midi)
{
    processedAudioBlockCount.fetch_add (1, std::memory_order_relaxed);
    const auto cpuStartTicks = juce::Time::getHighResolutionTicks();
    juce::ScopedNoDenormals noDenormals;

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
    const auto syncSnapshot = sync.update (getBoolParam ("hostSync") ? getPlayHead() : nullptr,
        masterBpm, performanceTransportRunning.load() || anyDeckPlaying || (musicalScenes.hasActivity()&&musicalScenes.isRunning()), buffer.getNumSamples(), currentSampleRate);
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
    if (eventDispatcher != nullptr)
        eventDispatcher->setClockSamples (blockRecordingStart);
    if (isCapturingPerformance)
        updatePerformanceCaptureState (blockRecordingStart, syncSnapshot);
    const bool safePerformance = performanceSafeMode.load (std::memory_order_acquire);
    musicalScenes.beginBlock(buffer.getNumSamples(),currentSampleRate,syncSnapshot.bpm,syncSnapshot.ppqPosition,
                             transportSampleCounter,blockRecordingStart,isCapturingPerformance);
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

    auto channelSnapshot = channelGraph.readForAudio();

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
                             && masterStemSoloParams[(size_t) stem]->load (std::memory_order_relaxed) > 0.5f);
    for (int stem = 0; stem < 4; ++stem)
    {
        const bool muted = masterStemMuteParams[(size_t) stem] != nullptr
                        && masterStemMuteParams[(size_t) stem]->load (std::memory_order_relaxed) > 0.5f;
        const bool soloed = masterStemSoloParams[(size_t) stem] != nullptr
                         && masterStemSoloParams[(size_t) stem]->load (std::memory_order_relaxed) > 0.5f;
        const float percent = masterStemGainParams[(size_t) stem] != nullptr
                            ? masterStemGainParams[(size_t) stem]->load (std::memory_order_relaxed)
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

        if (auto* p = body->trackDeckParams())
        {
            if (! juce::isPositiveAndBelow (slot, kMaxChannels))
                continue;   // beyond the parameter pool

            const auto& ids = deckIds[(size_t) slot];   // pre-concatenated ids — no RT alloc
            p->play        = getBoolParam  (ids.play) && !musicalScenes.ownsChannel(slot);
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
            p->liveKeyPitchClass = liveKeyPitchClass[(size_t) slot].load (std::memory_order_relaxed);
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
            padGains[(size_t) i] = p->load (std::memory_order_relaxed);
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
        masterRecorder.captureBlock (buffer);
    retrospectiveRecorder.captureBlock (buffer);
    // Live MIDI played during the take (RT-safe ring; converted to beats on read).
    if (isCapturingPerformance && !capturedTypedMidi)
        midiCapture.captureBlock (midi, blockRecordingStart);
    if (isCapturingPerformance)
        recordingSampleCounter.fetch_add (buffer.getNumSamples(), std::memory_order_relaxed);
    transportSampleCounter += buffer.getNumSamples();

    // Browser audition is monitoring-only: add it after every capture tap so
    // previewing a candidate never contaminates the performance or master file.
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

void MainPluginProcessor::applyLimiter (juce::AudioBuffer<float>& buffer, float ceilingDb)
{
    // This is the final safety boundary before meters, recorders and the host.
    // Automation validators deliberately stress parameters across format changes;
    // an invalid upstream sample must be contained here rather than infecting the
    // recursive limiter envelope and every subsequent block.
    ceilingDb = std::isfinite (ceilingDb) ? juce::jlimit (-24.0f, 0.0f, ceilingDb) : -0.1f;
    const float ceiling = juce::Decibels::decibelsToGain (ceilingDb);
    if (! std::isfinite (limiterEnvelope) || limiterEnvelope < 0.0f || limiterEnvelope > 1.0f)
        limiterEnvelope = 1.0f;

    float minEnv = 1.0f;   // deepest gain applied this block → peak gain reduction
    for (int i = 0; i < buffer.getNumSamples(); ++i)
    {
        float peak = 0.0f;
        for (int ch = 0; ch < buffer.getNumChannels(); ++ch)
        {
            float sample = buffer.getSample (ch, i);
            if (! std::isfinite (sample))
            {
                sample = 0.0f;
                buffer.setSample (ch, i, sample);
            }
            peak = juce::jmax (peak, std::abs (sample));
        }

        const float targetGain = peak > ceiling ? ceiling / (peak + 1.0e-9f) : 1.0f;
        limiterEnvelope = targetGain < limiterEnvelope ? targetGain : limiterEnvelope + 0.002f * (1.0f - limiterEnvelope);
        minEnv = juce::jmin (minEnv, limiterEnvelope);

        for (int ch = 0; ch < buffer.getNumChannels(); ++ch)
        {
            const float limited = buffer.getSample (ch, i) * limiterEnvelope;
            buffer.setSample (ch, i, std::isfinite (limited)
                                           ? juce::jlimit (-ceiling, ceiling, limited)
                                           : 0.0f);
        }
    }

    // Peak gain reduction in dB (0 = none), smoothed toward 0 so the meter falls back.
    const float grDb = minEnv < 1.0f ? -20.0f * std::log10 (juce::jmax (1.0e-4f, minEnv)) : 0.0f;
    const float prev = limiterGrDb.load (std::memory_order_relaxed);
    limiterGrDb.store (juce::jmax (grDb, prev * 0.80f), std::memory_order_relaxed);
}

juce::String MainPluginProcessor::deckPathProperty (int deckIndex)
{
    return deckPrefix (deckIndex) + "File";
}

juce::String MainPluginProcessor::deckStemPathProperty (int deckIndex, int stemLaneIndex)
{
    if (stemLaneIndex == DeckPlayer::fullMixStem)
        return deckPathProperty (deckIndex);

    return deckPrefix (deckIndex) + "Stem" + DeckPlayer::stemLaneId (stemLaneIndex) + "File";
}

juce::String MainPluginProcessor::padPathProperty (int padIndex)
{
    return "pad" + juce::String (padIndex + 1) + "File";
}

void MainPluginProcessor::setStatePathProperty (const juce::Identifier& property, const juce::String& path)
{
    apvts.state.setProperty (property, path, nullptr);
}

void MainPluginProcessor::applyPremiumStemMix (int deckIndex)
{
    if (! juce::isPositiveAndBelow (deckIndex, numDecks))
        return;

    const auto deck = deckPrefix (deckIndex);
    for (int lane = 0; lane < DeckPlayer::numStemLanes; ++lane)
    {
        const auto paramId = deck + "Stem" + DeckPlayer::stemLaneId (lane) + "Gain";
        if (auto* gain = dynamic_cast<juce::AudioParameterFloat*> (apvts.getParameter (paramId)))
        {
            // Stem gain is LINEAR PERCENT since schema v2 (StemGain.h): solo the four
            // separated stems at unity (100) and silence the full mix (0). Using the
            // old dB target of 0.0 here would set the separated stems to 0% = SILENCE,
            // muting the deck after neural separation.
            const float target = lane == DeckPlayer::fullMixStem ? stemdeck::stemgain::kMin
                                                                 : stemdeck::stemgain::kUnity;
            gain->setValueNotifyingHost (gain->convertTo0to1 (target));
        }
    }
}

// Decode only — no hashing, no analysis. This is the work that has to finish before
// a deck can make sound, and it is the ONLY work that should stand between dropping a
// track and hearing it (§A3).
std::shared_ptr<DeckPlayer::LoadedAudio> MainPluginProcessor::decodeAudioFile (const juce::File& file)
{
    std::unique_ptr<juce::AudioFormatReader> reader (formatManager.createReaderFor (file));
    if (! reader || reader->lengthInSamples <= 0)
        return {};

    auto loaded = std::make_shared<DeckPlayer::LoadedAudio>();
    loaded->logicalLengthSamples = reader->lengthInSamples;
    // Keeping entire DJ-length songs resident made load time and RAM scale with the
    // set. Stream anything over a minute from a bounded read-ahead window instead.
    constexpr double longFileSeconds = 60.0;
    const bool useStreaming = reader->lengthInSamples > (juce::int64) (reader->sampleRate * longFileSeconds)
                           || reader->lengthInSamples > std::numeric_limits<int>::max();
    const int sourceChannels = (int) juce::jmin<int64> (reader->numChannels, 2);
    if (useStreaming)
    {
        loaded->streamed = ChunkedAudioFile::create (file);
        if (loaded->streamed == nullptr)
            return {};
        // A one-sample sentinel keeps the LoadedAudio validity contract while all
        // playback reads come from the bounded streaming cache.
        loaded->audio.setSize (sourceChannels, 1);
        loaded->audio.clear();
    }
    else
    {
        loaded->audio.setSize (sourceChannels, (int) reader->lengthInSamples);
        if (! reader->read (&loaded->audio, 0, (int) reader->lengthInSamples, 0, true, true))
            return {};
    }
    loaded->sourceSampleRate = reader->sampleRate > 0.0 ? reader->sampleRate : 44100.0;
    loaded->path = file.getFullPathName();
    loaded->displayName = file.getFileName();
    return loaded;
}

void MainPluginProcessor::toggleLibraryPreview (const juce::File& file)
{
    if (! file.existsAsFile())
        return;

    const auto current = std::atomic_load (&libraryPreviewAudio);
    if (! libraryPreviewLoading.load (std::memory_order_acquire)
        && current != nullptr && current->path == file.getFullPathName())
    {
        const bool wasPlaying = libraryPreviewPlaying.load (std::memory_order_relaxed);
        if (! wasPlaying && libraryPreviewPosition.load (std::memory_order_relaxed)
                              >= (double) current->numSourceSamples() - 1.0)
            libraryPreviewSeek.store (0, std::memory_order_release);
        libraryPreviewPlaying.store (
            ! wasPlaying,
            std::memory_order_release);
        return;
    }

    const auto generation = libraryPreviewGeneration.fetch_add (1, std::memory_order_relaxed) + 1;
    std::atomic_store (&libraryPreviewRequestedPath,
                       std::make_shared<const juce::String> (file.getFullPathName()));
    libraryPreviewLoading.store (true, std::memory_order_release);
    libraryPreviewPlaying.store (false, std::memory_order_release);
    libraryPreviewFailed.store (false, std::memory_order_release);
    libraryPreviewPosition.store (0, std::memory_order_relaxed);
    libraryPreviewSeek.store (-1, std::memory_order_relaxed);

    if (loadPool == nullptr)
    {
        libraryPreviewLoading.store (false, std::memory_order_release);
        libraryPreviewFailed.store (true, std::memory_order_release);
        return;
    }

    loadPool->addJob (std::function<juce::ThreadPoolJob::JobStatus()> (
        [this, file, generation, alive = aliveFlag]() -> juce::ThreadPoolJob::JobStatus
        {
            auto loadedPreview = decodeAudioFile (file);
            juce::MessageManager::callAsync (
                [this, generation, previewData = std::move (loadedPreview), alive]() mutable
                {
                    if (! alive->load (std::memory_order_acquire)
                        || libraryPreviewGeneration.load (std::memory_order_relaxed) != generation)
                        return;

                    libraryPreviewLoading.store (false, std::memory_order_release);
                    if (previewData == nullptr)
                    {
                        libraryPreviewFailed.store (true, std::memory_order_release);
                        return;
                    }

                    if (auto old = std::atomic_load (&libraryPreviewAudio))
                        retiredLibraryPreviews.push_back (
                            { std::move (old), juce::Time::currentTimeMillis() + 2000 });

                    std::shared_ptr<const DeckPlayer::LoadedAudio> published = std::move (previewData);
                    std::atomic_store (&libraryPreviewAudio, std::move (published));
                    libraryPreviewPosition.store (0, std::memory_order_relaxed);
                    libraryPreviewSeek.store (-1, std::memory_order_relaxed);
                    libraryPreviewFailed.store (false, std::memory_order_release);
                    libraryPreviewPlaying.store (true, std::memory_order_release);
                });
            return juce::ThreadPoolJob::jobHasFinished;
        }));
}

void MainPluginProcessor::stopLibraryPreview() noexcept
{
    // Invalidate an in-flight decode as well as stopping an already loaded preview.
    libraryPreviewGeneration.fetch_add (1, std::memory_order_relaxed);
    libraryPreviewLoading.store (false, std::memory_order_release);
    libraryPreviewPlaying.store (false, std::memory_order_release);
    libraryPreviewFailed.store (false, std::memory_order_release);
    libraryPreviewSeek.store (0, std::memory_order_release);
    libraryPreviewPosition.store (0, std::memory_order_relaxed);
}

void MainPluginProcessor::seekLibraryPreviewSeconds (double seconds) noexcept
{
    const auto audio = std::atomic_load (&libraryPreviewAudio);
    if (audio == nullptr || audio->sourceSampleRate <= 0.0)
        return;

    const auto length = juce::jmax<juce::int64> (1, audio->numSourceSamples());
    const auto wanted = (juce::int64) std::llround (
        juce::jlimit (0.0, (double) length / audio->sourceSampleRate, seconds)
        * audio->sourceSampleRate);
    libraryPreviewSeek.store (juce::jlimit<juce::int64> (0, length - 1, wanted),
                              std::memory_order_release);
}

MainPluginProcessor::LibraryPreviewState MainPluginProcessor::getLibraryPreviewState() const
{
    LibraryPreviewState state;
    state.loading = libraryPreviewLoading.load (std::memory_order_acquire);
    state.playing = libraryPreviewPlaying.load (std::memory_order_acquire);
    state.failed = libraryPreviewFailed.load (std::memory_order_acquire);
    state.routedToDedicatedCue = getBusCount (false) > 1
                              && getChannelCountOfBus (false, 1) > 0;

    const auto audio = std::atomic_load (&libraryPreviewAudio);
    const auto requested = std::atomic_load (&libraryPreviewRequestedPath);
    if ((state.loading || state.failed) && requested != nullptr)
        state.file = juce::File (*requested);
    else if (audio != nullptr)
    {
        state.file = juce::File (audio->path);
        if (audio->sourceSampleRate > 0.0)
        {
            state.positionSeconds = (double) libraryPreviewPosition.load (std::memory_order_relaxed)
                                  / audio->sourceSampleRate;
            state.durationSeconds = (double) audio->numSourceSamples()
                                  / audio->sourceSampleRate;
        }
    }
    else if (requested != nullptr)
        state.file = juce::File (*requested);
    return state;
}

void MainPluginProcessor::renderLibraryPreview (juce::AudioBuffer<float>& buffer) noexcept
{
    if (! libraryPreviewPlaying.load (std::memory_order_acquire))
        return;

    const auto audio = std::atomic_load (&libraryPreviewAudio);
    if (audio == nullptr || audio->sourceSampleRate <= 0.0 || currentSampleRate <= 0.0)
        return;

    const auto length = audio->numSourceSamples();
    if (length <= 0)
        return;

    auto position = (double) libraryPreviewPosition.load (std::memory_order_relaxed);
    if (const auto seek = libraryPreviewSeek.exchange (-1, std::memory_order_acq_rel); seek >= 0)
        position = (double) juce::jlimit<juce::int64> (0, length - 1, seek);

    const auto streamView = audio->streamed != nullptr
        ? audio->streamed->acquireReadView (position)
        : ChunkedAudioFile::ReadView {};
    const double step = audio->sourceSampleRate / currentSampleRate;
    constexpr float auditionGain = 0.28f; // useful but safely below a live master
    bool reachedEnd = false;

    for (int sample = 0; sample < buffer.getNumSamples(); ++sample)
    {
        if (position >= (double) length - 1.0)
        {
            reachedEnd = true;
            break;
        }

        for (int channel = 0; channel < buffer.getNumChannels(); ++channel)
        {
            const float preview = readPreviewSample (*audio, streamView, channel, position)
                                * auditionGain;
            const float mixed = buffer.getSample (channel, sample) + preview;
            buffer.setSample (channel, sample, juce::jlimit (-0.98f, 0.98f, mixed));
        }
        position += step;
    }

    libraryPreviewPosition.store (
        reachedEnd ? (double) length : position,
        std::memory_order_relaxed);
    if (reachedEnd)
        libraryPreviewPlaying.store (false, std::memory_order_release);
}

std::shared_ptr<const DeckPlayer::LoadedAudio> MainPluginProcessor::loadAudioFile (const juce::File& file,
                                                                                     bool runNeuralInline)
{
    auto loaded = decodeAudioFile (file);
    if (loaded == nullptr)
        return {};
    analyseInto (loaded->analysis, loaded->audio, loaded->sourceSampleRate, file, runNeuralInline);
    return loaded;
}

// Fills a standalone TrackAnalysis. Deliberately NOT a method on LoadedAudio: once
// audio is published to a deck the audio thread reads it, so analysing "into" the
// published object would be a data race. The result is handed over separately via
// DeckPlayer::setRefinedAnalysis, which is an atomic shared_ptr swap.
void MainPluginProcessor::analyseInto (TrackAnalysis& out, const juce::AudioBuffer<float>& audio,
                                       double sampleRate, const juce::File& file, bool runNeuralInline)
{
    // ── Persistent analysis cache (build-order #1) ─────────────────────────────
    // Loading runs three full-track analyses (~10 s for 5 min). Most loads in a
    // studio workflow are RE-loads, so a content-hash hit skips all of it. On a
    // miss we run everything, then store the result for next time.
    const juce::String contentHash = AnalysisCache::hashFile (file);
    if (analysisCache.lookup (contentHash, out))
        return;   // cache hit — DSP + neural analysis already done previously

    out = TrackAnalyzer::analyze (audio, sampleRate);

    // ── §A3 LOAD LATENCY ─────────────────────────────────────────────────────
    // The deck is PLAYABLE now, on the DSP analysis. The neural models cost seconds
    // on a full track, so running them here would block the load. Callers that want
    // a playable deck immediately pass runNeuralInline=false and call
    // refineAnalysisAsync() to hot-swap the refined grid/key in later.
    if (! runNeuralInline)
    {
        out.analysisVersion = 1;
        analysisCache.store (contentHash, out);
        return;
    }

    ensureNeuralAnalysisModelsLoaded();

    // Trained beat/downbeat model (beat_this) on top of the DSP grid. When the
    // model is installed its grid wins; without it the Ellis DP tracker stands.
    // Background thread — same additive, fallback-safe pattern as the key model.
    if (neuralBeat.isAvailable())
    {
        const auto b = neuralBeat.detect (audio, sampleRate,
                                          [alive = aliveFlag]
                                          { return ! alive->load (std::memory_order_acquire); });
        if (b.valid && b.confidence >= kNeuralBeatConfidenceFloor
            && b.beatGridSamples.size() >= 4)
        {
            out.beatSource = TrackAnalysis::Source::neural;
            out.beatGridSamples = b.beatGridSamples;
            out.downbeatSample  = b.downbeatSample;
            out.beatsPerBar     = b.beatsPerBar;
            if (b.detectedBpm > 1.0f)
                out.detectedBpm = b.detectedBpm;
        }
    }

    // Trained key model on top of the DSP result: when it's installed and clears
    // the confidence floor it wins, otherwise TrackAnalyzer's key stands. The
    // "58% exact vs 45%" figure sometimes cited for this model is a shared-core
    // offline eval (core/tools/key_dataset_eval.cpp on GiantSteps+GTZAN) — see
    // NeuralKeyEngine.h — not a measurement of this app. Background thread.
    if (neuralKey.isAvailable())
    {
        const auto k = neuralKey.detect (audio, sampleRate,
                                         [alive = aliveFlag]
                                         { return ! alive->load (std::memory_order_acquire); });

        // CONFIDENCE GATE (§A3). "valid" only means the model ran — it says nothing
        // about whether the answer is any good. Below the floor we KEEP the DSP
        // result rather than let a low-confidence guess overwrite a measured one.
        // The floor is deliberately conservative: the shared-core eval found the
        // model beats profile correlation (see NeuralKeyEngine.h for the caveat on
        // that number), so the model only earns the override when it is actually
        // sure — not merely "sure enough to have beaten profile correlation on a
        // different dataset through a different code path."
        if (k.valid && k.confidence >= kNeuralKeyConfidenceFloor)
        {
            out.keyPitchClass = k.root;
            out.keyIsMinor    = k.minor;
            out.keyConfidence = k.confidence;
            out.keySource     = TrackAnalysis::Source::neural;
        }
        else if (k.valid)
        {
            // Model ran but wasn't confident: DSP stands, and the UI says so.
            out.keySource        = TrackAnalysis::Source::dsp;
            out.keyLowConfidence = true;
        }
    }

    // Whatever won, flag a weak result so the readout can show it honestly rather
    // than presenting a guess as a fact (§B3 confidence flag).
    if (out.keyConfidence < kNeuralKeyConfidenceFloor)
        out.keyLowConfidence = true;

    // The first-pass DSP analysis the deck becomes playable on is ALWAYS version 1.
    // Refinements are 2+, so a trackLoad event recording version 1 pins this exact
    // result no matter what lands later.
    out.analysisVersion = 1;
    analysisCache.store (contentHash, out);
}

void MainPluginProcessor::loadAudioAsync (const juce::File& file, std::function<void(std::shared_ptr<const DeckPlayer::LoadedAudio>)> onLoaded)
{
    if (! file.existsAsFile())
        return;

    // Guard the completion callback so a job finishing during teardown can't run the
    // (this-capturing) closure against a freed processor. See aliveFlag in the header.
    auto guarded = [alive = aliveFlag, cb = std::move (onLoaded)] (std::shared_ptr<const DeckPlayer::LoadedAudio> audio) mutable
    {
        if (alive->load (std::memory_order_acquire) && cb)
            cb (std::move (audio));
    };

    loadPool->addJob (new AudioLoadJob (file,
        [this] (const juce::File& f) { return loadAudioFile (f, /*runNeuralInline*/ false); },
        std::move (guarded)), true);
}

void MainPluginProcessor::loadDeckFileAsync (int deckIndex, const juce::File& file,
                                             bool allowNeuralRefinement)
{
    if (! juce::isPositiveAndBelow (deckIndex, numDecks) || ! file.existsAsFile())
        return;
    setDeckOriginalMixPlayback (deckIndex, false);

    // A new full-mix source starts a new stem set. Cancel in-flight stem-lane
    // loads and detach already-loaded stems now; otherwise an old vocal/drum lane
    // can remain audible on, or finish loading into, the replacement track.
    for (int lane = 1; lane < DeckPlayer::numStemLanes; ++lane)
    {
        deckLoadGeneration[(size_t) deckIndex][(size_t) lane]
            .fetch_add (1, std::memory_order_relaxed);
        deckAt (deckIndex).setStemAudio (lane, {});
        setStatePathProperty (deckStemPathProperty (deckIndex, lane), {});
    }

    // A replacement song begins as a full-mix source. A previously separated song
    // leaves StemFullGain at 0% by design; carrying that value into the replacement
    // made the new deck's transport advance while producing absolute silence until
    // the user found the hidden full-mix lane. Make every newly loaded song audible
    // immediately. If cached stems are subsequently restored/generated,
    // applyPremiumStemMix() will lower this lane again once all four are ready.
    if (auto* fullGain = dynamic_cast<juce::AudioParameterFloat*> (
            apvts.getParameter (deckPrefix (deckIndex) + "StemFullGain")))
        fullGain->setValueNotifyingHost (
            fullGain->convertTo0to1 (stemdeck::stemgain::kUnity));

    loadDeckStemFileAsync (deckIndex, DeckPlayer::fullMixStem, file,
                           allowNeuralRefinement);
}

void MainPluginProcessor::clearDeck (int deckIndex)
{
    if (! juce::isPositiveAndBelow (deckIndex, numDecks))
        return;
    stemProvider.cancelConsumer ("deck-" + juce::String (deckIndex));
    setDeckOriginalMixPlayback (deckIndex, false);
    for (auto& lane : deckLoadGeneration[(size_t) deckIndex])
        lane.fetch_add (1, std::memory_order_relaxed);
    for (int lane = 0; lane < DeckPlayer::numStemLanes; ++lane)
        deckAt (deckIndex).setStemAudio (lane, {});
    deckAt (deckIndex).reset();
    setStatePathProperty (deckPathProperty (deckIndex), {});
    for (int lane = 0; lane < DeckPlayer::numStemLanes; ++lane)
        setStatePathProperty (deckStemPathProperty (deckIndex, lane), {});
    logPerformanceEvent (recordingSampleCounter.load (std::memory_order_relaxed),
                         "track_cleared", deckNameFor (deckIndex), "full_mix", "cleared");
}

void MainPluginProcessor::requestDeckAiStemsAsync (int deckIndex)
{
    if (! juce::isPositiveAndBelow (deckIndex, numDecks))
        return;

    const auto path = getDeckPath (deckIndex);
    if (path.isEmpty())
        return;

    const juce::File source (path);
    const auto sourceGeneration =
        deckLoadGeneration[(size_t) deckIndex][(size_t) DeckPlayer::fullMixStem]
            .load (std::memory_order_relaxed);
    std::array<std::uint64_t, DeckPlayer::numStemLanes> laneGenerations {};
    for (int lane = 1; lane < DeckPlayer::numStemLanes; ++lane)
        laneGenerations[(size_t) lane] = deckLoadGeneration[(size_t) deckIndex][(size_t) lane].fetch_add (1) + 1;
    // A shared immutable region contains all four lanes. Publish the set between
    // callbacks so a deck never combines stems from different generations.
    auto pending = std::make_shared<std::array<std::shared_ptr<const DeckPlayer::LoadedAudio>, DeckPlayer::numStemLanes>>();
    const bool previewEnabled = stemProvider.supportsProgressivePlayback()
        || juce::SystemStats::getEnvironmentVariable (
        "SATTARI_STEMDECK_LIVE_STEMS", {}) == "1";
    stemProvider.requestStemsStreamingAsync (source,
        (juce::int64) deckAt (deckIndex).getPlayheadReferenceSamples(),
        previewEnabled ? StemProvider::ProgressiveStemCallback ([this, deckIndex, sourceGeneration, laneGenerations, pending, alive = aliveFlag]
        (int lane, std::shared_ptr<const DeckPlayer::LoadedAudio> audio)
        {
            if (! alive->load() || lane < 1 || lane >= DeckPlayer::numStemLanes) return;
            (*pending)[(size_t) lane] = std::move (audio);
            if (lane != DeckPlayer::vocalsStem) return;
            const auto windows = *pending;
            juce::MessageManager::callAsync ([this, deckIndex, sourceGeneration, laneGenerations, windows, alive]
            {
                if (! alive->load() || deckLoadGeneration[(size_t) deckIndex][0].load() != sourceGeneration) return;
                const auto original = deckAt (deckIndex).getLoadedAudio();
                if (! original) return;
                for (int stem = 1; stem < DeckPlayer::numStemLanes; ++stem)
                    if (! windows[(size_t) stem] || ! windows[(size_t) stem]->progressive
                        || windows[(size_t) stem]->progressive != windows[1]->progressive
                        || deckLoadGeneration[(size_t) deckIndex][(size_t) stem].load() != laneGenerations[(size_t) stem])
                        return;
                std::array<std::shared_ptr<const DeckPlayer::LoadedAudio>, DeckPlayer::numStemLanes> prepared;
                for (int stem = 1; stem < DeckPlayer::numStemLanes; ++stem)
                {
                    auto item = std::make_shared<DeckPlayer::LoadedAudio> (*windows[(size_t) stem]);
                    item->originalMix = original;
                    prepared[(size_t) stem] = std::move (item);
                }
                const juce::ScopedLock audioLock (getCallbackLock());
                const auto previous = deckAt (deckIndex).getStemAudio (DeckPlayer::drumsStem);
                const bool firstNativeRegion = windows[1]->progressive->directStemPlayback
                    && (! previous || ! previous->progressive || ! previous->progressive->directStemPlayback);
                for (int stem = 1; stem < DeckPlayer::numStemLanes; ++stem)
                    deckAt (deckIndex).setStemAudio (stem, prepared[(size_t) stem]);
                if (firstNativeRegion)
                    if (auto* gain = dynamic_cast<juce::AudioParameterFloat*> (
                            apvts.getParameter (deckPrefix (deckIndex) + "StemFullGain")))
                        gain->setValueNotifyingHost (gain->convertTo0to1 (0.0f));
            });
        }) : StemProvider::ProgressiveStemCallback {},
        [this, deckIndex, sourceGeneration, laneGenerations, alive = aliveFlag]
        (StemProvider::Result result)
        {
            if (! alive->load (std::memory_order_acquire)) return;   // late completion after teardown
            if (deckLoadGeneration[(size_t) deckIndex][(size_t) DeckPlayer::fullMixStem]
                    .load (std::memory_order_relaxed) != sourceGeneration)
                return;                                             // stale separation result
            for (int lane = 1; lane < DeckPlayer::numStemLanes; ++lane)
                if (deckLoadGeneration[(size_t) deckIndex][(size_t) lane].load() != laneGenerations[(size_t) lane])
                    return; // cancelled, or the performer imported their own stems
            logPerformanceEvent (recordingSampleCounter.load (std::memory_order_relaxed),
                                 "ai_stem_split", deckNameFor (deckIndex), "automatic_stem_cache",
                                 result.allCoreStemsReady ? "ready" : "failed_or_pending",
                                 result.cacheDirectory.getFullPathName(), result.message);

            if (result.allCoreStemsReady)
                loadPreparedStemSetAsync (deckIndex, sourceGeneration, std::move (result));
            // Keep published preview windows on failure. Removing them would
            // silently restore the original mix despite active stem mutes.
        }, [this, deckIndex, sourceGeneration, alive = aliveFlag]() -> int64_t
        {
            if (! alive->load() || deckLoadGeneration[(size_t) deckIndex][0].load() != sourceGeneration) return 0;
            return (int64_t) deckAt (deckIndex).getStemPreparationReferenceSamples();
        }, "deck-" + juce::String (deckIndex));
}

void MainPluginProcessor::loadPreparedStemSetAsync (int deckIndex, std::uint64_t sourceGeneration,
                                                    StemProvider::Result result, float fullMixGainOnPublish,
                                                    unsigned int laneMask)
{
    if (! result.allCoreStemsReady) return;
    // A manual stem import or replacement invalidates the pending automatic set.
    std::array<std::uint64_t, DeckPlayer::numStemLanes> generations {};
    for (int lane = 1; lane < DeckPlayer::numStemLanes; ++lane)
        generations[(size_t) lane] = deckLoadGeneration[(size_t) deckIndex][(size_t) lane].load();
    auto decoded = std::make_shared<std::array<std::shared_ptr<const DeckPlayer::LoadedAudio>, DeckPlayer::numStemLanes>>();
    loadPool->addJob (std::function<juce::ThreadPoolJob::JobStatus()> (
        [this, deckIndex, sourceGeneration, generations, fullMixGainOnPublish, laneMask, decoded,
         sourceDeadline = juce::Time::getMillisecondCounterHiRes() + 15000.0,
         preparedResult = std::move (result), alive = aliveFlag]
        {
            if (! alive->load() || deckLoadGeneration[(size_t) deckIndex][0].load() != sourceGeneration)
                return juce::ThreadPoolJob::jobHasFinished;
            for (int lane = 1; lane < DeckPlayer::numStemLanes; ++lane)
                if (deckLoadGeneration[(size_t) deckIndex][(size_t) lane].load() != generations[(size_t) lane])
                    return juce::ThreadPoolJob::jobHasFinished;
            // Cache verification can beat the source decoder during set restore.
            // Yield this job until its own source generation has been published;
            // never validate duration against the previous song in the slot.
            if (publishedSourceGeneration[(size_t) deckIndex].load (std::memory_order_acquire) != sourceGeneration)
            {
                if (juce::Time::getMillisecondCounterHiRes() >= sourceDeadline)
                    return juce::ThreadPoolJob::jobHasFinished;
                juce::Thread::sleep (5);
                return juce::ThreadPoolJob::jobNeedsRunningAgain;
            }
            auto& stems = *decoded;
            const auto source = deckAt (deckIndex).getLoadedAudio();
            if (! source) return juce::ThreadPoolJob::jobHasFinished;
            const double duration = source->numSourceSamples() / source->sourceSampleRate;
            for (int lane = 1; lane < DeckPlayer::numStemLanes; ++lane)
            {
                if ((laneMask & (1u << lane)) == 0) continue;
                if (stems[(size_t) lane]) continue;
                if (! alive->load() || deckLoadGeneration[(size_t) deckIndex][0].load() != sourceGeneration)
                    return juce::ThreadPoolJob::jobHasFinished;
                auto audio = decodeAudioFile (preparedResult.stems[(size_t) lane].file);
                // Reject corrupt and truncated caches, including old ten-minute
                // truncated neural results. Never mute the original on decode failure.
                if (! audio || audio->sourceSampleRate <= 0.0
                    || std::abs (audio->numSourceSamples() / audio->sourceSampleRate - duration) > 0.05)
                {
                    stemProvider.reportLoadFailure (preparedResult.sourceFile);
                    return juce::ThreadPoolJob::jobHasFinished;
                }
                stems[(size_t) lane] = std::move (audio);
            }
            // Long files initially prime their disk cache at zero. Request the
            // playing region on the worker before making those lanes audible.
            const auto deadline = juce::Time::getMillisecondCounterHiRes() + 2000.0;
            for (;;)
            {
                if (! alive->load() || deckLoadGeneration[(size_t) deckIndex][0].load() != sourceGeneration)
                    return juce::ThreadPoolJob::jobHasFinished;
                bool buffered = true;
                const double seconds = deckAt (deckIndex).getPlayheadReferenceSamples() / source->sourceSampleRate;
                for (int lane = 1; lane < DeckPlayer::numStemLanes; ++lane)
                {
                    const auto& audio = stems[(size_t) lane];
                    if (! audio || ! audio->streamed) continue;
                    const double position = seconds * audio->sourceSampleRate;
                    const auto view = audio->streamed->acquireReadView (position);
                    const double end = juce::jmin ((double) audio->numSourceSamples(),
                                                   position + audio->sourceSampleRate * 0.5);
                    buffered = buffered && view.audio != nullptr && position >= view.start
                        && end <= view.start + (view.audio ? view.audio->getNumSamples() : 0);
                }
                if (buffered) break;
                if (juce::Time::getMillisecondCounterHiRes() >= deadline)
                    return juce::ThreadPoolJob::jobNeedsRunningAgain; // retain decoded files; retry the current seek
                juce::Thread::sleep (5); // load worker only, never the audio/message thread
            }
            juce::MessageManager::callAsync ([this, deckIndex, sourceGeneration, generations, stems, fullMixGainOnPublish, alive]
            {
                if (! alive->load() || deckLoadGeneration[(size_t) deckIndex][0].load() != sourceGeneration)
                    return;
                for (int lane = 1; lane < DeckPlayer::numStemLanes; ++lane)
                    if (deckLoadGeneration[(size_t) deckIndex][(size_t) lane].load() != generations[(size_t) lane])
                        return;
                // No decoding or model work under the callback lock: publish the
                // complete set and gains together between host audio callbacks.
                {
                    const juce::ScopedLock audioLock (getCallbackLock());
                    for (int lane = 1; lane < DeckPlayer::numStemLanes; ++lane)
                        if (stems[(size_t) lane]) deckAt (deckIndex).setStemAudio (lane, stems[(size_t) lane]);
                    // Preserve the performer's drum/vocal/etc. choices made while
                    // preparing. Only retire the original, not their stem settings.
                    if (fullMixGainOnPublish >= 0.0f)
                      if (auto* gain = dynamic_cast<juce::AudioParameterFloat*> (
                            apvts.getParameter (deckPrefix (deckIndex) + "StemFullGain")))
                        gain->setValueNotifyingHost (gain->convertTo0to1 (fullMixGainOnPublish));
                }
                for (int lane = 1; lane < DeckPlayer::numStemLanes; ++lane)
                {
                    if (! stems[(size_t) lane]) continue;
                    setStatePathProperty (deckStemPathProperty (deckIndex, lane), stems[(size_t) lane]->path);
                    logPerformanceEvent (recordingSampleCounter.load(), "track_loaded", deckNameFor (deckIndex),
                        DeckPlayer::stemLaneId (lane), stems[(size_t) lane]->displayName,
                        stems[(size_t) lane]->path, "Automatically prepared AI stem");
                }
            });
            return juce::ThreadPoolJob::jobHasFinished;
        }));
}

void MainPluginProcessor::cancelDeckAiStems (int deckIndex)
{
    if (! juce::isPositiveAndBelow (deckIndex, numDecks)) return;
    // Cancel this deck's ownership only: another deck may share the same source
    // job. Invalidate already-posted publications and staged decodes as well.
    for (int lane = 1; lane < DeckPlayer::numStemLanes; ++lane)
        deckLoadGeneration[(size_t) deckIndex][(size_t) lane].fetch_add (1);
    stemProvider.cancelConsumer ("deck-" + juce::String (deckIndex));
    // Cancelling preparation must not cancel the performer's stem cuts.
    // Retain the bounded immutable windows until the track is replaced; uncovered
    // positions remain fail-closed when a component is attenuated.
    logPerformanceEvent (recordingSampleCounter.load (std::memory_order_relaxed),
                         "ai_stem_split_cancelled", deckNameFor (deckIndex),
                         "premium_streaming_cache", "cancelled");
}

// §A3: the neural refinement pass. Runs on the load pool AFTER the deck is already
// playable, then publishes the refined analysis atomically. Confidence gating is the
// same as the inline path — a low-confidence model result must not overwrite the
// measured DSP answer just because it exists.
void MainPluginProcessor::refineAnalysisAsync (int deckIndex, const juce::File& file)
{
    const bool modelInstalled =
        (NeuralBeatEngine::isCompiledIn()
         && NeuralBeatEngine::defaultModelFile().existsAsFile())
        || NeuralKeyEngine::defaultModelFile().existsAsFile();
    if (! file.existsAsFile() || ! modelInstalled)
        return;

    loadPool->addJob (std::function<juce::ThreadPoolJob::JobStatus()> (
        [this, deckIndex, file, alive = aliveFlag]() -> juce::ThreadPoolJob::JobStatus
    {
        if (! alive->load (std::memory_order_acquire))
            return juce::ThreadPoolJob::jobHasFinished;

        // The beat model's activation workspace is intentionally substantial.
        // Running one copy per restored deck in parallel caused launch-time CPU
        // saturation and multi-gigabyte resident spikes. Refinement is optional
        // and the deck is already playable, so queue it behind one shared gate.
        const std::unique_lock<std::mutex> neuralGate (neuralRefineMutex);
        if (! alive->load (std::memory_order_acquire))
            return juce::ThreadPoolJob::jobHasFinished;
        ensureNeuralAnalysisModelsLoaded();

        auto audio = deckAt (deckIndex).getLoadedAudio();
        if (audio == nullptr || audio->path != file.getFullPathName())
            return juce::ThreadPoolJob::jobHasFinished;   // deck moved on; drop the result

        auto refined = std::make_shared<TrackAnalysis> (audio->analysis);

        // Long tracks keep only a one-sample sentinel in LoadedAudio because the
        // player reads them from ChunkedAudioFile. Neural models still need the
        // signal, so decode a temporary worker-owned buffer here. Both models sum
        // to mono internally; reading stereo doubled peak RAM for no information
        // gain. Cap unusually long recordings to twelve minutes: ordinary tracks
        // remain fully covered, while hour-long live recordings cannot allocate
        // gigabytes merely because they were restored into a deck.
        juce::AudioBuffer<float> streamedNeuralAudio;
        const juce::AudioBuffer<float>* neuralAudio = &audio->audio;
        if (audio->streamed != nullptr)
        {
            juce::AudioFormatManager formats;
            formats.registerBasicFormats();
           #if JUCE_USE_MP3AUDIOFORMAT
            formats.registerFormat (new juce::MP3AudioFormat(), true);
           #endif
            auto reader = std::unique_ptr<juce::AudioFormatReader> (formats.createReaderFor (file));
            if (reader == nullptr || reader->lengthInSamples <= 0
                || reader->sampleRate <= 0.0)
                return juce::ThreadPoolJob::jobHasFinished;

            constexpr double maxNeuralWindowSeconds = 12.0 * 60.0;
            const auto maxWindowSamples = (juce::int64) std::llround (
                reader->sampleRate * maxNeuralWindowSeconds);
            const auto samplesToRead = juce::jmin (
                reader->lengthInSamples,
                juce::jmin<juce::int64> (maxWindowSamples,
                                         std::numeric_limits<int>::max()));
            streamedNeuralAudio.setSize (1, (int) samplesToRead);
            if (! reader->read (&streamedNeuralAudio, 0, streamedNeuralAudio.getNumSamples(),
                                0, true, false))
                return juce::ThreadPoolJob::jobHasFinished;
            neuralAudio = &streamedNeuralAudio;
        }

        if (neuralBeat.isAvailable())
        {
            const auto b = neuralBeat.detect (*neuralAudio, audio->sourceSampleRate,
                                              [alive]
                                              { return ! alive->load (std::memory_order_acquire); });
            if (b.valid && b.confidence >= kNeuralBeatConfidenceFloor
                && b.beatGridSamples.size() >= 4)
            {
                refined->beatGridSamples = b.beatGridSamples;
                refined->downbeatSample  = b.downbeatSample;
                refined->beatsPerBar     = b.beatsPerBar;
                if (b.detectedBpm > 1.0f) refined->detectedBpm = b.detectedBpm;
                refined->beatSource = TrackAnalysis::Source::neural;
            }
        }

        if (neuralKey.isAvailable())
        {
            const auto k = neuralKey.detect (*neuralAudio, audio->sourceSampleRate,
                                             [alive]
                                             { return ! alive->load (std::memory_order_acquire); });
            if (k.valid && k.confidence >= kNeuralKeyConfidenceFloor)
            {
                refined->keyPitchClass    = k.root;
                refined->keyIsMinor       = k.minor;
                refined->keyConfidence    = k.confidence;
                refined->keySource        = TrackAnalysis::Source::neural;
                refined->keyLowConfidence = false;
            }
            else if (k.valid)
            {
                refined->keySource        = TrackAnalysis::Source::dsp;
                refined->keyLowConfidence = true;
            }
        }

        if (! alive->load (std::memory_order_acquire))
            return juce::ThreadPoolJob::jobHasFinished;

        // The user may have replaced/cleared this deck while neural inference was
        // running. Never publish an old grid/key onto the new source.
        auto currentAudio = deckAt (deckIndex).getLoadedAudio();
        if (currentAudio == nullptr || currentAudio->path != file.getFullPathName())
            return juce::ThreadPoolJob::jobHasFinished;

        // §6.2: publish this as a NEW analysis version rather than overwriting the
        // first-pass result. A session captured before refinement landed replays
        // against the grid and key it actually performed to; overwriting would hand
        // that replay a different grid and make it diverge.
        {
            const auto hash = AnalysisCache::hashFile (file);
            refined->analysisVersion = juce::jmax (2u, analysisCache.latestVersion (hash) + 1u);
            analysisCache.store (hash, *refined);
        }

        // Build the beat grid for this analysis HERE, on a worker thread, and publish
        // it. Otherwise the audio thread discovers the analysis changed and rebuilds
        // the grid mid-render — makeGrid sorts and copies vectors, so that allocates.
        // StemDeckRtSafety catches exactly this.
        if (auto* tdb = dynamic_cast<TrackDeckBody*> (
                juce::isPositiveAndBelow (deckIndex, (int) channels.size()) && channels[(size_t) deckIndex]
                    ? channels[(size_t) deckIndex]->getBody() : nullptr))
        {
            const auto deckAudio = deckAt (deckIndex).getStemAudio (DeckPlayer::fullMixStem);
            const auto pfx = deckPrefix (deckIndex);
            tdb->publishGridForAnalysis (*refined, deckAudio.get(), refined.get(),
                                         getFloatParam (pfx + "Bpm"),
                                         getFloatParam (pfx + "BeatOffset"),
                                         getFloatParam (pfx + "Downbeat"),
                                         (int) std::round (getFloatParam (pfx + "TempoInterpretation")),
                                         (int) std::round (getFloatParam (pfx + "SyncMode")),
                                         warpMarkersForGrid (deckIndex),
                                         warpMarkerRevision[(size_t) deckIndex].load (
                                             std::memory_order_relaxed));
        }

        // Hot-swap: atomic publish, picked up on the next block. No audio interruption.
        deckAt (deckIndex).setRefinedAnalysis (refined);
        return juce::ThreadPoolJob::jobHasFinished;
    }));
}

void MainPluginProcessor::ensureNeuralAnalysisModelsLoaded()
{
    std::call_once (neuralAnalysisLoadOnce, [this]
    {
        neuralKey.loadDefaultModel();
        neuralBeat.loadDefaultModel();
    });
}

void MainPluginProcessor::loadDeckStemFileAsync (int deckIndex, int stemLaneIndex,
                                                 const juce::File& file,
                                                 bool allowNeuralRefinement)
{
    if (! juce::isPositiveAndBelow (deckIndex, numDecks)
        || ! juce::isPositiveAndBelow (stemLaneIndex, DeckPlayer::numStemLanes)
        || ! file.existsAsFile())
        return;

    stemProvider.cancelConsumer ("deck-" + juce::String (deckIndex));

    const auto generation = deckLoadGeneration[(size_t) deckIndex][(size_t) stemLaneIndex]
                                .fetch_add (1, std::memory_order_relaxed) + 1;

    // §A3: two-phase. Phase 1 publishes decoded audio (deck playable); phase 2
    // publishes analysis without blocking it.
    auto onAudioReady = [this, deckIndex, stemLaneIndex, generation,
                         path = file.getFullPathName(), allowNeuralRefinement]
                        (std::shared_ptr<const DeckPlayer::LoadedAudio> audio)
    {
        if (! audio
            || deckLoadGeneration[(size_t) deckIndex][(size_t) stemLaneIndex]
                   .load (std::memory_order_relaxed) != generation)
            return;
        deckAt (deckIndex).setStemAudio (stemLaneIndex, audio);
        if (stemLaneIndex == DeckPlayer::fullMixStem)
        {
            deckAt (deckIndex).seekStart();
            publishedSourceGeneration[(size_t) deckIndex].store (generation, std::memory_order_release);
        }
        setStatePathProperty (deckStemPathProperty (deckIndex, stemLaneIndex), path);
        logPerformanceEvent (recordingSampleCounter.load (std::memory_order_relaxed), "track_loaded",
                             deckNameFor (deckIndex), DeckPlayer::stemLaneId (stemLaneIndex), audio->displayName,
                             path, "Audio loaded into " + DeckPlayer::stemLaneLabel (stemLaneIndex));
        // New song imports separate automatically, after audio becomes playable.
        // Explicit stem imports and set restoration do not create duplicate jobs.
        if (stemLaneIndex == DeckPlayer::fullMixStem && allowNeuralRefinement)
            requestDeckAiStemsAsync (deckIndex);
    };

    // Separated stem lanes are playback sources, not analysis authorities. Running
    // a full BPM/key pass for every cached stem multiplied startup decoding, RAM and
    // CPU by four per deck, then discarded every result below. Publish these lanes
    // after decode and stop; only the full mix owns track analysis.
    if (stemLaneIndex != DeckPlayer::fullMixStem)
    {
        loadPool->addJob (new AudioLoadJob (
            file,
            [this] (const juce::File& f) -> std::shared_ptr<const DeckPlayer::LoadedAudio>
            { return decodeAudioFile (f); },
            [alive = aliveFlag, cb = std::move (onAudioReady)]
            (std::shared_ptr<const DeckPlayer::LoadedAudio> audio) mutable
            {
                if (alive->load (std::memory_order_acquire))
                    cb (std::move (audio));
            }), true);
        return;
    }

    auto onAnalysisReady = [this, deckIndex, stemLaneIndex, generation,
                            path = file.getFullPathName(), alive = aliveFlag,
                            allowNeuralRefinement]
                           (std::shared_ptr<const TrackAnalysis> analysis)
    {
        if (! alive->load (std::memory_order_acquire) || analysis == nullptr)
            return;
        if (deckLoadGeneration[(size_t) deckIndex][(size_t) stemLaneIndex]
                .load (std::memory_order_relaxed) != generation)
            return;
        if (stemLaneIndex != DeckPlayer::fullMixStem)
            return;

        deckAt (deckIndex).setRefinedAnalysis (analysis);
        if (analysis->detectedBpm > 1.0f)
            if (auto* bpm = dynamic_cast<juce::AudioParameterFloat*> (apvts.getParameter (deckPrefix (deckIndex) + "Bpm")))
                bpm->setValueNotifyingHost (bpm->convertTo0to1 (juce::jlimit (40.0f, 240.0f, analysis->detectedBpm)));

        // User-initiated imports refine automatically. State restoration deliberately
        // trusts the persisted/cache analysis instead: reopening a set must become
        // performance-ready without silently launching heavyweight model work.
        if (allowNeuralRefinement)
            refineAnalysisAsync (deckIndex, juce::File (path));

        // New imports already queued separation at audio publication. Restored
        // sessions reuse complete caches without resetting their saved stem mix.
        if (allowNeuralRefinement) return;
        // Native restoration is validated and published as a set by
        // restoreFileAssignmentsFromState, off the message thread.
        if (stemProvider.supportsProgressivePlayback()) return;
        const auto result = stemProvider.inspectCache (juce::File (path));
        logPerformanceEvent (recordingSampleCounter.load (std::memory_order_relaxed),
                             "stem_cache", deckNameFor (deckIndex), "offline_cache",
                             result.allCoreStemsReady ? "ready" : "not_cached",
                             result.cacheDirectory.getFullPathName(), result.message);
        for (int lane = 1; lane < DeckPlayer::numStemLanes; ++lane)
            if (result.stems[(size_t) lane].ready)
                loadDeckStemFileAsync (deckIndex, lane, result.stems[(size_t) lane].file);
    };

    // Guard both callbacks: a job finishing during teardown must not run a
    // this-capturing closure against a freed processor (same contract as loadAudioAsync).
    loadPool->addJob (new TwoPhaseAudioLoadJob (file,
        [this] (const juce::File& f) { return decodeAudioFile (f); },
        [this] (TrackAnalysis& out, const DeckPlayer::LoadedAudio& loaded, const juce::File& f)
        {
            if (loaded.streamed == nullptr)
            {
                analyseInto (out, loaded.audio, loaded.sourceSampleRate, f,
                             /*runNeuralInline*/ false);
                return;
            }

            // The playable object intentionally holds no full-file PCM. Do the
            // accurate analysis decode only after publication, then release it.
            const auto hash = AnalysisCache::hashFile (f);
            if (analysisCache.lookup (hash, out))
                return;
            std::unique_ptr<juce::AudioFormatReader> reader (formatManager.createReaderFor (f));
            if (reader == nullptr || reader->lengthInSamples <= 0
                || reader->lengthInSamples > std::numeric_limits<int>::max())
                return;
            juce::AudioBuffer<float> analysisAudio (
                (int) juce::jmin<int64> (reader->numChannels, 2),
                (int) reader->lengthInSamples);
            if (! reader->read (&analysisAudio, 0, analysisAudio.getNumSamples(), 0, true, true))
                return;
            out = TrackAnalyzer::analyze (analysisAudio, reader->sampleRate);
            out.analysisVersion = 1;
            analysisCache.store (hash, out);
        },
        [alive = aliveFlag, cb = std::move (onAudioReady)] (std::shared_ptr<const DeckPlayer::LoadedAudio> a) mutable
        { if (alive->load (std::memory_order_acquire)) cb (std::move (a)); },
        std::move (onAnalysisReady)), true);
}

void MainPluginProcessor::loadPadFileAsync (int padIndex, const juce::File& file)
{
    if (! juce::isPositiveAndBelow (padIndex, PadBank::numPads) || ! file.existsAsFile())
        return;
    const auto generation = padLoadGeneration[(size_t) padIndex]
                                .fetch_add (1, std::memory_order_relaxed) + 1;
    loadAudioAsync (file, [this, padIndex, generation, path = file.getFullPathName()]
                    (std::shared_ptr<const DeckPlayer::LoadedAudio> audio)
    {
        if (! audio
            || padLoadGeneration[(size_t) padIndex].load (std::memory_order_relaxed) != generation)
            return;
        padBank.setPadAudio (padIndex, audio);
        setStatePathProperty (padPathProperty (padIndex), path);
    });
}

void MainPluginProcessor::triggerPad (int padIndex)
{
    stemdeck::events::Scope scope;
    scope.kind = stemdeck::events::ScopeKind::master;
    eventDispatcher->dispatchParam (
        scope, stemdeck::events::ParamId::padTrigger, 1.0,
        stemdeck::events::GestureFlag::none, (std::uint32_t) padIndex);
    logPerformanceEvent (recordingSampleCounter.load (std::memory_order_relaxed), "pad_trigger", {}, "pad", juce::String (padIndex + 1), getPadPath (padIndex));
}

void MainPluginProcessor::stopPad (int padIndex)
{
    if(!juce::isPositiveAndBelow(padIndex,PadBank::numPads))return;
    stemdeck::events::Scope scope;scope.kind=stemdeck::events::ScopeKind::master;
    eventDispatcher->dispatchParam(scope,stemdeck::events::ParamId::padStop,1.0,
        stemdeck::events::GestureFlag::none,(std::uint32_t)padIndex);
}

void MainPluginProcessor::rewindDeck (int deckIndex)
{
    if (juce::isPositiveAndBelow (deckIndex, numDecks))
    {
        stemdeck::events::Event event;
        event.type = stemdeck::events::EventType::transport;
        event.scope.kind = stemdeck::events::ScopeKind::channel;
        event.scope.channel = channelIdForSlot (deckIndex);
        event.transport.action = stemdeck::events::TransportAction::cue;
        eventDispatcher->dispatch (event);
        logPerformanceEvent (recordingSampleCounter.load (std::memory_order_relaxed), "cue_jump",
                             deckNameFor (deckIndex), "cue", "start", getDeckPath (deckIndex));
    }
}

// ── RTSS ─────────────────────────────────────────────────────────────────────
bool MainPluginProcessor::isDeckRtssActive (int deckIndex) const
{
    if (! juce::isPositiveAndBelow (deckIndex, numDecks)) return false;
    for (int lane = DeckPlayer::drumsStem; lane <= DeckPlayer::vocalsStem; ++lane)
        if (deckAt (deckIndex).getStemAudio (lane) != nullptr)
            return false;
    return deckAt (deckIndex).getLoadedAudio() != nullptr;
}

bool MainPluginProcessor::deckHasNeuralStems (int deckIndex) const
{
    if (! juce::isPositiveAndBelow (deckIndex, numDecks)) return false;
    for (int lane = DeckPlayer::drumsStem; lane <= DeckPlayer::vocalsStem; ++lane)
        if (deckAt (deckIndex).getStemAudio (lane) != nullptr)
            return true;
    return false;
}

void MainPluginProcessor::setDeckRtssSensitivity (int deckIndex, float sensitivity)
{
    // Route to the channel's own separator — that's the one on the render path.
    if (juce::isPositiveAndBelow (deckIndex, (int) channels.size()))
        if (auto& ch = channels[(size_t) deckIndex])
            if (auto* body = ch->getBody())
                if (auto* p = body->trackDeckParams())   // TrackDeck bodies only
                {
                    juce::ignoreUnused (p);
                    static_cast<TrackDeckBody*> (body)->setDrumsSensitivity (sensitivity);
                }
}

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
                    juce::jlimit (0.0f, 3.0f, value));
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
            audio=std::make_shared<DeckPlayer::LoadedAudio>();audio->audio.setSize(2,(int)reader->lengthInSamples);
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
bool MainPluginProcessor::matchDecksToLeader (int leaderIndex, int quantumBeats)
{
    if (! juce::isPositiveAndBelow (leaderIndex, numDecks)) return false;
    const auto leaderAudio = deckAt (leaderIndex).getLoadedAudio();
    if (! leaderAudio) return false;
    // One message-thread transaction: no half-enabled sync block may consume the
    // pending seeks. Source BPMs, analysis and user warp modes are never copied.
    const juce::ScopedLock lock (getCallbackLock());
    const auto leaderGrid = deckGridWithUserMarkers (leaderIndex, getDeckActiveAnalysis (leaderIndex));
    const double leaderPos = deckAt (leaderIndex).getPlayheadReferenceSamples();
    const double leaderBeatLength = leaderAudio->sourceSampleRate * 60 / leaderGrid.effectiveSourceBpm();
    const double leaderBeat = BeatSyncEngine::projectBeatForSourceSample (leaderGrid, leaderPos,
        leaderBeatLength, (double) leaderAudio->numSourceSamples());
    auto gridOrigin = [] (const auto& grid, const auto& analysis, double beatLength, double length)
    {
        if (std::abs (grid.manualGridCorrectionBeats) > 1e-6 || std::abs (grid.downbeatPositionBeats) > 1e-6)
            return (double) grid.manualGridCorrectionBeats - grid.downbeatPositionBeats;
        return BeatSyncEngine::projectBeatForSourceSample (grid, analysis.downbeatSample, beatLength, length);
    };
    const double leaderOrigin = gridOrigin (leaderGrid, getDeckActiveAnalysis (leaderIndex),
        leaderBeatLength, (double) leaderAudio->numSourceSamples());
    const double quantum = quantumBeats == 4 ? 4.0 : 1.0;
    const double phase = (leaderBeat - leaderOrigin) - quantum * std::floor ((leaderBeat - leaderOrigin) / quantum);
    const bool alreadyMatched = getBoolParam (deckPrefix (leaderIndex) + "Play")
        && getBoolParam ("hostSync") && getBoolParam ("beatSync")
        && getBoolParam (deckPrefix (leaderIndex) + "Sync");
    const double bpm = alreadyMatched ? sync.getSnapshot().bpm : leaderGrid.effectiveSourceBpm();
    if (auto* p = apvts.getParameter ("masterBpm")) p->setValueNotifyingHost (p->convertTo0to1 ((float) bpm));
    for (const char* id : { "hostSync", "beatSync" })
        if (auto* p = apvts.getParameter (id)) p->setValueNotifyingHost (1);
    for (int d = 0; d < numDecks; ++d)
    {
        const auto audio = deckAt (d).getLoadedAudio();
        if (! audio) continue;
        const auto analysis = getDeckActiveAnalysis (d);
        const auto grid = deckGridWithUserMarkers (d, analysis);
        const double beatLength = audio->sourceSampleRate * 60 / grid.effectiveSourceBpm();
        const double length = (double) audio->numSourceSamples();
        const double current = deckAt (d).getPlayheadReferenceSamples();
        double target = current;
        if (d != leaderIndex)
        {
            const double beat = BeatSyncEngine::projectBeatForSourceSample (grid, current, beatLength, length);
            const double origin = gridOrigin (grid, analysis, beatLength, length);
            double aligned = origin + phase + quantum * std::round ((beat - origin - phase) / quantum);
            if (aligned < 0) aligned += quantum * std::ceil (-aligned / quantum);
            auto t = TransportSync::Snapshot { bpm, true,
                aligned - grid.manualGridCorrectionBeats + grid.downbeatPositionBeats };
            const auto plan = BeatSyncEngine::makePlaybackPlan (t, grid, audio->sourceSampleRate, length, true, false);
            target = plan.hasLockedSourcePosition ? plan.lockedSourcePositionSamples : aligned * beatLength;
        }
        if (auto* p = apvts.getParameter (deckPrefix (d) + "Sync")) p->setValueNotifyingHost (1);
        // Include the leader at its UNCHANGED position to establish its offset
        // from the project clock; do not jump it to the project clock's origin.
        seekDeckSeconds (d, target / audio->sourceSampleRate);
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

bool MainPluginProcessor::beginMasterRecording (const juce::File& destinationFile)
{
    if (destinationFile.getFullPathName().isEmpty() || isMasterRecording())
        return false;

    const auto micFile = withSuffix (destinationFile, "-mic");
    if (! masterRecorder.beginRecording (destinationFile))
        return false;

    if (! micRecorder.beginRecording (micFile))
    {
        masterRecorder.stopRecording();
        return false;
    }

    for (auto& recorder : deckSourceRecorders) recorder.reset();
    for (auto& recorder : deckPrintedRecorders) recorder.reset();
    lastDeckSourceTargets.fill ({});
    lastDeckPrintedTargets.fill ({});
    sendReturnRecorder.reset();
    if(!sendReturnRecorder.beginRecording(withSuffix(destinationFile,"-send-return")))
    {masterRecorder.stopRecording();micRecorder.stopRecording();return false;}
    lastSendReturnFile=juce::File{};
    capturedSceneLaunches.clear();
    for(auto& touched:sceneTouchedTake)touched.store(false);
    for(auto& routed:midiRoutingPrinted)routed.store(false);
    for(auto& state:capturedMidiInitial)state={};
    for(const auto& channel:channels)if(channel)
    {
        auto& state=capturedMidiInitial[(size_t)channel->slotIndex];
        if(auto* sampler=dynamic_cast<SamplerBody*>(channel->getBody()))state.gain=sampler->getGain();
        if(auto* instrument=dynamic_cast<MidiInstrumentBody*>(channel->getBody()))
        {state.gain=instrument->getGain();state.low=instrument->getLowDb();state.mid=instrument->getMidDb();state.high=instrument->getHighDb();state.filter=instrument->getFilter();}
    }

    for (int i = 0; i < numDecks; ++i)
    {
        std::shared_ptr<Channel> channel;
        for (const auto& candidate : channels)
            if (candidate != nullptr && candidate->slotIndex == i)
            {
                channel = candidate;
                break;
            }
        if (channel == nullptr)
            continue;   // do not write hours of silence for unused pool slots

        const auto suffix = "-deck-" + juce::String::charToString (
            (juce_wchar) ('A' + i));
        const auto sourceFile = withSuffix (destinationFile, suffix + "-source");
        const auto printedFile = withSuffix (destinationFile, suffix);
        const bool needsCleanSource =
            channel->type() == ChannelType::trackDeck;
        const bool sourceStarted = ! needsCleanSource
            || deckSourceRecorders[(size_t) i].beginRecording (sourceFile);
        const bool printStarted =
            deckPrintedRecorders[(size_t) i].beginRecording (printedFile);
        if (! sourceStarted || ! printStarted)
        {
            masterRecorder.stopRecording();
            micRecorder.stopRecording();
            sendReturnRecorder.stopRecording();
            for (int j = 0; j <= i; ++j)
            {
                deckSourceRecorders[(size_t) j].stopRecording();
                deckPrintedRecorders[(size_t) j].stopRecording();
            }
            return false;
        }
        if (needsCleanSource)
            lastDeckSourceTargets[(size_t) i] = sourceFile;
        lastDeckPrintedTargets[(size_t) i] = printedFile;
    }

    // The gate is still closed: prepare event storage without stopping playback.
    // An idle callback does not touch the per-take MIDI/performance state.
    {
        const juce::ScopedLock callbackBoundary (getCallbackLock());
        recordingSampleCounter.store (0, std::memory_order_relaxed);
        eventDispatcher->setClockSamples (0);
    }
    currentTakeNumber.store ((int) apvts.state.getProperty ("takeNumber", 0) + 1,
                             std::memory_order_relaxed);
    apvts.state.setProperty ("takeNumber", currentTakeNumber.load (std::memory_order_relaxed), nullptr);
    eventDispatcher->beginCapture();
    performanceRecorder.begin (destinationFile, currentSampleRate);
    midiCapture.beginTake();   // record what gets played, for later piano-roll editing
    initialisePerformanceCaptureState();
    lastPerformanceEventLogFile = performanceRecorder.getEventLogFile();
    lastArrangementFile = performanceRecorder.getArrangementFile();
    lastIntentStreamFile = destinationFile.getSiblingFile (
        destinationFile.getFileNameWithoutExtension() + "-intent.sdev");
    {
        // Every file and event buffer is ready before capture begins. All audio
        // taps use one snapshot of this gate for the entire next callback.
        const juce::ScopedLock callbackBoundary (getCallbackLock());
        capturedInitialScenePositions.fill(-1);
        for(int slot=0;slot<numMusicalScenes;++slot)
            if(musicalScenes.getState(slot)==SceneLaunchState::playing)
                capturedInitialScenePositions[(size_t)slot]=musicalScenes.positionSeconds(slot);
        recordingSessionActive.store (true, std::memory_order_release);
    }
    return true;
}

juce::File MainPluginProcessor::stopMasterRecording()
{
    // Close all capture taps together, then let an in-flight callback finish
    // before draining writers. Never hold the callback lock during disk flushes.
    recordingSessionActive.store (false, std::memory_order_release);
    int64_t endSample = 0;
    {
        const juce::ScopedLock callbackBoundary (getCallbackLock());
        captureCurrentBlock = false;
        endSample = recordingSampleCounter.load (std::memory_order_relaxed);
        midiCapture.endTake();
    }
    eventDispatcher->endCapture();
    const auto masterFile = masterRecorder.stopRecording();
    const auto micFile = micRecorder.stopRecording();
    lastSendReturnFile=sendReturnRecorder.stopRecording();
    serviceSceneLaunches();
    std::array<juce::File, numDecks> sourceDeckFiles;
    std::array<juce::File, numDecks> printedDeckFiles;
    for (int i = 0; i < numDecks; ++i)
    {
        sourceDeckFiles[(size_t) i] =
            deckSourceRecorders[(size_t) i].stopRecording();
        printedDeckFiles[(size_t) i] =
            deckPrintedRecorders[(size_t) i].stopRecording();
        // Typed input/instrument channels do not have the deck's pre-fader source
        // tap. Their per-channel print is still the editable aligned lane.
        if (sourceDeckFiles[(size_t) i].getFullPathName().isEmpty())
            sourceDeckFiles[(size_t) i] = printedDeckFiles[(size_t) i];
        if(sceneTouchedTake[(size_t)i].load())sourceDeckFiles[(size_t)i]=printedDeckFiles[(size_t)i];
    }
    for (int i = 0; i < numDecks; ++i)
    {
        lastDeckSourceTargets[(size_t) i] = sourceDeckFiles[(size_t) i];
        lastDeckPrintedTargets[(size_t) i] = printedDeckFiles[(size_t) i];
    }
    std::array<juce::String, numDecks> channelNames;
    std::array<juce::String, numDecks> channelTypes;
    std::array<juce::int64, numDecks> channelIds;
    channelIds.fill (-1);
    for (const auto& channel : channels)
        if (channel != nullptr
            && juce::isPositiveAndBelow (channel->slotIndex, numDecks))
        {
            const auto slot = (size_t) channel->slotIndex;
            channelNames[slot] = channel->name;
            channelTypes[slot] = channelTypeId (channel->type());
            channelIds[slot] = channel->id;
        }
    {
        stemdeck::events::Header header;
        header.sampleRate = currentSampleRate;
        header.createdUtc = juce::Time::currentTimeMillis();
        header.blockSize = (std::uint32_t) juce::jmax (1, preparedBlockSize);
        stemdeck::events::Writer::write (lastIntentStreamFile, header, eventDispatcher->takeRecorded());
    }
    lastArrangementFile = performanceRecorder.finishAndWrite (
        endSample, masterFile, micFile, sourceDeckFiles,
        printedDeckFiles, channelNames, channelTypes, channelIds);
    lastPerformanceEventLogFile = performanceRecorder.getEventLogFile();
    // Persist launch result separately from button intent: these are the actual
    // sample-clock boundaries, and immutable media IDs/edits used by this take.
    auto arrangement=juce::JSON::parse(lastArrangementFile);
    if(auto* object=arrangement.getDynamicObject())
    {
        juce::Array<juce::var> launches;
        for(const auto& launch:capturedSceneLaunches)
        {
            auto item=std::make_unique<juce::DynamicObject>();item->setProperty("slot",launch.slot);
            item->setProperty("sample",launch.atSample);item->setProperty("beat",launch.beat);
            item->setProperty("sceneId",getMusicalSceneDefinition(launch.slot).getProperty("id"));
            launches.add(juce::var(item.release()));
        }
        object->setProperty("sceneLaunches",launches);
        juce::Array<juce::var> initialScenes;
        for(int slot=0;slot<numMusicalScenes;++slot)if(capturedInitialScenePositions[(size_t)slot]>=0)
        {
            auto item=std::make_unique<juce::DynamicObject>();item->setProperty("slot",slot);
            item->setProperty("positionSeconds",capturedInitialScenePositions[(size_t)slot]);
            item->setProperty("sceneId",getMusicalSceneDefinition(slot).getProperty("id"));initialScenes.add(juce::var(item.release()));
        }
        object->setProperty("sceneInitialState",initialScenes);
        object->setProperty("sceneDefinitionsXml",apvts.state.getChildWithName("MUSICAL_SCENES").toXmlString());
        object->setProperty("sendReturnFile",lastSendReturnFile.getFullPathName());
        object->setProperty("sendReturnCaptureStage","post_fx_pre_master");
        if(auto* lanes=object->getProperty("lanes").getArray())
            for(auto& lane:*lanes)
                if(auto* data=lane.getDynamicObject())
                {
                    if(data->getProperty("channelType").toString()=="sampler")data->setProperty("captureStage","post_fx");
                    const int slot=(int)data->getProperty("slotIndex");
                    if(data->hasProperty("slotIndex")&&juce::isPositiveAndBelow(slot,numDecks)&&sceneTouchedTake[(size_t)slot].load())
                    {
                        data->setProperty("captureStage","post_fx");data->setProperty("scenePrinted",true);
                        // The old deck's play/stop regions do not describe scene
                        // audio. Use the aligned print as one editable take lane.
                        auto clip=std::make_unique<juce::DynamicObject>();
                        clip->setProperty("startSeconds",0.0);clip->setProperty("endSeconds",(double)endSample/currentSampleRate);
                        clip->setProperty("source",printedDeckFiles[(size_t)slot].getFullPathName());
                        juce::Array<juce::var> clips;clips.add(juce::var(clip.release()));data->setProperty("clips",clips);
                    }
                }
        lastArrangementFile.replaceWithText(juce::JSON::toString(arrangement,true));
    }
    bool includeUnscoped=true;
    for(const auto& channel:channels)
        if(channel&&!sceneTouchedTake[(size_t)channel->slotIndex].load()
           &&(channel->type()==ChannelType::midiInstrument||channel->type()==ChannelType::sampler))
        {
            auto* sampler=dynamic_cast<SamplerBody*>(channel->getBody());
            midiCapture.appendToArrangement(lastArrangementFile,currentSampleRate,getFloatParam("masterBpm"),endSample,
                channel->slotIndex,sampler?juce::File(sampler->getPath()):juce::File{},sampler?sampler->getRootNote():60,
                sampler?sampler->isOneShot():false,includeUnscoped);
            includeUnscoped=false;
        }
    auto captured=juce::JSON::parse(lastArrangementFile);
    if(auto* captures=captured.getProperty("midiCapture",{}).getArray())
    {
        const auto events=eventDispatcher->takeRecorded();
        for(auto& entry:*captures)if(auto* data=entry.getDynamicObject())
        {
            const int slot=(int)data->getProperty("slotIndex");if(!juce::isPositiveAndBelow(slot,kMaxChannels))continue;
            const auto& initial=capturedMidiInitial[(size_t)slot];
            data->setProperty("usePrintedAudio",midiRoutingPrinted[(size_t)slot].load());
            data->setProperty("gain",initial.gain);data->setProperty("lowDb",initial.low);data->setProperty("midDb",initial.mid);
            data->setProperty("highDb",initial.high);data->setProperty("filterControl",initial.filter);
            using P=stemdeck::events::ParamId;
            const std::array<P,5> ids{P::instGain,P::eqLow,P::eqMid,P::eqHigh,P::filter};
            const std::array<const char*,5> keys{"gainAutomation","lowAutomation","midAutomation","highAutomation","filterAutomation"};
            const std::array<float,5> first{initial.gain,initial.low,initial.mid,initial.high,(1.f-2.f*initial.filter)};
            for(size_t kind=0;kind<ids.size();++kind)
            {
                juce::Array<juce::var> points;
                auto append=[&](double t,float value){auto point=std::make_unique<juce::DynamicObject>();point->setProperty("timeSeconds",t);point->setProperty("value",value);points.add(juce::var(point.release()));};
                append(0,first[kind]);
                for(const auto& e:events)if(e.type==stemdeck::events::EventType::param&&e.scope.channel==channelIdForSlot(slot)&&e.param.id==ids[kind])
                    append((double)e.atSample/currentSampleRate,(float)e.param.value);
                data->setProperty(keys[kind],points);
            }
        }
        lastArrangementFile.replaceWithText(juce::JSON::toString(captured,true));
    }
    if(midiCapture.getNumEvents()>0)
        midiCapture.exportMidi(masterFile.getSiblingFile(masterFile.getFileNameWithoutExtension()+"-performance.mid"),
                               currentSampleRate,getFloatParam("masterBpm"),endSample);
    return masterFile;
}

int MainPluginProcessor::getDroppedBufferCount() const noexcept
{
    return getAudioDeadlineMissCount() + getRecorderDroppedBlockCount();
}

int MainPluginProcessor::getRecorderDroppedBlockCount() const noexcept
{
    int total = masterRecorder.getDroppedBlockCount()
              + micRecorder.getDroppedBlockCount()+sendReturnRecorder.getDroppedBlockCount();
    for (const auto& recorder : deckSourceRecorders)
        total += recorder.getDroppedBlockCount();
    for (const auto& recorder : deckPrintedRecorders)
        total += recorder.getDroppedBlockCount();
    return total;
}

juce::File MainPluginProcessor::getLastDeckRecordingFile (int deckIndex) const
{
    if (! juce::isPositiveAndBelow (deckIndex, numDecks))
        return {};
    return lastDeckSourceTargets[(size_t) deckIndex];
}

juce::File MainPluginProcessor::getLastDeckPrintedRecordingFile (
    int deckIndex) const
{
    if (! juce::isPositiveAndBelow (deckIndex, numDecks))
        return {};
    return lastDeckPrintedTargets[(size_t) deckIndex];
}

juce::String MainPluginProcessor::getDeckPath (int deckIndex) const
{
    return juce::isPositiveAndBelow (deckIndex, numDecks) ? deckAt (deckIndex).getPath() : juce::String{};
}

juce::String MainPluginProcessor::getDeckStemPath (int deckIndex, int stemLaneIndex) const
{
    return juce::isPositiveAndBelow (deckIndex, numDecks) && juce::isPositiveAndBelow (stemLaneIndex, DeckPlayer::numStemLanes)
        ? deckAt (deckIndex).getStemPath (stemLaneIndex)
        : juce::String{};
}

double MainPluginProcessor::getDeckPlayheadSeconds (int deckIndex) const
{
    if (! juce::isPositiveAndBelow (deckIndex, numDecks))
        return 0.0;
    const auto audio = deckAt (deckIndex).getLoadedAudio();
    if (audio == nullptr || audio->sourceSampleRate <= 0.0)
        return 0.0;
    return deckAt (deckIndex).getPlayheadReferenceSamples() / audio->sourceSampleRate;
}

double MainPluginProcessor::getDeckTotalSeconds (int deckIndex) const
{
    if (! juce::isPositiveAndBelow (deckIndex, numDecks))
        return 0.0;
    const auto audio = deckAt (deckIndex).getLoadedAudio();
    if (audio == nullptr || audio->sourceSampleRate <= 0.0)
        return 0.0;
    return (double) audio->numSourceSamples() / audio->sourceSampleRate;
}

juce::StringArray MainPluginProcessor::getStemLaneLabels() const
{
    juce::StringArray labels;
    for (int lane = 0; lane < DeckPlayer::numStemLanes; ++lane)
        labels.add (DeckPlayer::stemLaneLabel (lane));
    return labels;
}

juce::StringArray MainPluginProcessor::getKeyTargetChoices() const
{
    return keyTargetChoices();
}

juce::StringArray MainPluginProcessor::getTempoInterpretationChoices() const
{
    return BeatSyncEngine::tempoInterpretationChoices();
}

juce::StringArray MainPluginProcessor::getSyncModeChoices() const
{
    return BeatSyncEngine::syncModeChoices();
}

TrackAnalysis MainPluginProcessor::getDeckAnalysis (int deckIndex) const
{
    if (! juce::isPositiveAndBelow (deckIndex, numDecks))
        return {};

    if (auto audio = deckAt (deckIndex).getLoadedAudio())
        return audio->analysis;

    return {};
}

TrackAnalysis MainPluginProcessor::getDeckLiveAnalysisFromAtomics (int deckIndex) const
{
    TrackAnalysis analysis;
    if (! juce::isPositiveAndBelow (deckIndex, numDecks))
        return analysis;

    analysis.keyPitchClass = liveKeyPitchClass[(size_t) deckIndex].load (std::memory_order_relaxed);
    analysis.keyIsMinor = liveKeyIsMinor[(size_t) deckIndex].load (std::memory_order_relaxed) != 0;
    analysis.keyConfidence = liveKeyConfidence[(size_t) deckIndex].load (std::memory_order_relaxed);
    return analysis;
}

TrackAnalysis MainPluginProcessor::getDeckLiveAnalysis (int deckIndex) const
{
    return getDeckLiveAnalysisFromAtomics (deckIndex);
}

TrackAnalysis MainPluginProcessor::getDeckActiveAnalysis (int deckIndex) const
{
    if (! juce::isPositiveAndBelow (deckIndex, numDecks))
        return {};

    const auto deck = deckPrefix (deckIndex);
    auto live = getDeckLiveAnalysisFromAtomics (deckIndex);
    if (getBoolParam (deck + "LiveKey") && live.hasKey())
        return live;

    return getDeckAnalysis (deckIndex);
}

void MainPluginProcessor::refreshLiveKeyAnalysis()
{
    const auto now = juce::Time::getMillisecondCounterHiRes();

    for (int i = 0; i < numDecks; ++i)
    {
        const auto deck = deckPrefix (i);
        if (! getBoolParam (deck + "LiveKey"))
            continue;

        if (now - (double) lastLiveKeyAnalysisMs[(size_t) i] < 950.0)
            continue;

        // Skip if a previous analysis for this deck is still running.
        bool expected = false;
        if (! liveKeyAnalysisInFlight[(size_t) i].compare_exchange_strong (expected, true))
            continue;

        lastLiveKeyAnalysisMs[(size_t) i] = (int64_t) now;

        // Run the heavy chroma FFT off the UI thread. loadPool is drained in the dtor,
        // so deckAt (i) stays valid for the job's lifetime; aliveFlag is belt-and-braces.
        loadPool->addJob (std::function<juce::ThreadPoolJob::JobStatus()> (
            [this, i, alive = aliveFlag]() -> juce::ThreadPoolJob::JobStatus
        {
            if (alive->load (std::memory_order_acquire))
            {
                const auto analysis = deckAt (i).analyzeFullMixAroundPlayhead (8.0);
                liveKeyPitchClass[(size_t) i].store (analysis.keyPitchClass, std::memory_order_relaxed);
                liveKeyIsMinor[(size_t) i].store (analysis.keyIsMinor ? 1 : 0, std::memory_order_relaxed);
                liveKeyConfidence[(size_t) i].store (analysis.keyConfidence, std::memory_order_relaxed);
            }
            liveKeyAnalysisInFlight[(size_t) i].store (false, std::memory_order_release);
            return juce::ThreadPoolJob::jobHasFinished;
        }));
    }
}

juce::String MainPluginProcessor::getDeckKeyInfo (int deckIndex) const
{
    if (! juce::isPositiveAndBelow (deckIndex, numDecks))
        return {};

    const auto deck = deckPrefix (deckIndex);
    const bool liveKeyEnabled = getBoolParam (deck + "LiveKey");
    const auto liveAnalysis = getDeckLiveAnalysisFromAtomics (deckIndex);
    const auto analysis = getDeckActiveAnalysis (deckIndex);
    const int masterKeyChoice = (int) std::round (getFloatParam ("masterKey"));
    const int deckKeyChoice = (int) std::round (getFloatParam (deck + "KeyTarget"));
    const int targetKey = keyTargetChoiceToPitchClass (masterKeyChoice > 0 ? masterKeyChoice : deckKeyChoice);
    const float manualShift = getFloatParam (deck + "Pitch");

    juce::String text = analysis.hasKey()
        ? juce::String (liveKeyEnabled && liveAnalysis.hasKey() ? "Live key: " : "Key: ") + analysis.keyName() + " (" + juce::String ((int) std::round (analysis.keyConfidence * 100.0f)) + "%)"
        : "Key: unknown";

    if (analysis.hasKey() && targetKey >= 0)
    {
        const int matchShift = TrackAnalyzer::nearestSemitoneDelta (analysis.keyPitchClass, targetKey);
        text += u8 (" \xe2\x86\x92 ") + TrackAnalyzer::pitchClassName (targetKey) + " (" + (matchShift >= 0 ? "+" : "") + juce::String (matchShift) + " st)";
    }

    if (std::abs (manualShift) > 0.01f)
        text += " + manual " + juce::String (manualShift, 1) + " st";

    if (getBoolParam (deck + "KeyLock"))
        text += u8 (" \xe2\x80\xa2 preserve requested");

    if (liveKeyEnabled && ! liveAnalysis.hasKey())
        text += u8 (" \xe2\x80\xa2 live listening\xe2\x80\xa6");

    return text;
}

juce::String MainPluginProcessor::getDeckTimePitchStatus (int deckIndex) const
{
    if (! juce::isPositiveAndBelow (deckIndex, numDecks))
        return {};

    const auto deck = deckPrefix (deckIndex);
    const auto analysis = getDeckActiveAnalysis (deckIndex);
    const int masterKeyChoice = (int) std::round (getFloatParam ("masterKey"));
    const int deckKeyChoice = (int) std::round (getFloatParam (deck + "KeyTarget"));
    const int targetKey = keyTargetChoiceToPitchClass (masterKeyChoice > 0 ? masterKeyChoice : deckKeyChoice);
    const float matchShift = analysis.hasKey() && targetKey >= 0
                           ? (float) TrackAnalyzer::nearestSemitoneDelta (analysis.keyPitchClass, targetKey)
                           : 0.0f;

    const auto audio = deckAt (deckIndex).getLoadedAudio();
    const auto grid = deckGridWithUserMarkers (deckIndex,
                                                getDeckAnalysis (deckIndex));
    const auto plan = warpEngine.makePlan (sync.getSnapshot(), grid,
                                           audio ? audio->sourceSampleRate : currentSampleRate,
                                           audio ? (double) audio->numSourceSamples() : 0.0,
                                           getFloatParam (deck + "Pitch") + matchShift,
                                           getBoolParam (deck + "KeyLock"),
                                           getBoolParam ("hostSync") && getBoolParam ("beatSync")
                                               && getBoolParam (deck + "Sync"));
    return plan.statusLabel;
}

juce::String MainPluginProcessor::getDeckBeatSyncStatus (int deckIndex) const
{
    if (! juce::isPositiveAndBelow (deckIndex, numDecks))
        return {};

    const auto audio = deckAt (deckIndex).getLoadedAudio();
    const auto analysis = audio ? audio->analysis : TrackAnalysis{};
    const auto deck = deckPrefix (deckIndex);
    const auto grid = deckGridWithUserMarkers (deckIndex, analysis);
    const auto transport = sync.getSnapshot();
    const auto plan = BeatSyncEngine::makePlaybackPlan (transport, grid,
                                                        audio ? audio->sourceSampleRate : currentSampleRate,
                                                        audio ? (double) audio->numSourceSamples() : 0.0,
                                                        getBoolParam ("hostSync") && getBoolParam ("beatSync")
                                                            && getBoolParam (deck + "Sync"));

    juce::String text = plan.statusLabel;
    if (analysis.detectedBpm > 1.0f)
        text += u8 (" \xe2\x80\xa2 detected ") + juce::String (analysis.detectedBpm, 1);
    if (! analysis.beatGridSamples.empty())
        text += u8 (" \xe2\x80\xa2 ") + juce::String ((int) analysis.beatGridSamples.size()) + " beats";
    if (! analysis.transientAnchorSamples.empty())
        text += u8 (" \xe2\x80\xa2 ") + juce::String ((int) analysis.transientAnchorSamples.size()) + " anchors";
    return text;
}

MainPluginProcessor::DeckSyncPhase MainPluginProcessor::getDeckSyncPhase (int deckIndex) const
{
    DeckSyncPhase r;
    if (! juce::isPositiveAndBelow (deckIndex, numDecks))
        return r;

    const auto audio = deckAt (deckIndex).getLoadedAudio();
    if (audio == nullptr || audio->sourceSampleRate <= 0.0 || audio->numSourceSamples() <= 1)
        return r;

    // Rebuild the SAME grid + plan the audio path uses so the readout matches reality.
    const auto deck = deckPrefix (deckIndex);
    const auto grid = deckGridWithUserMarkers (deckIndex, audio->analysis);
    const auto transport = sync.getSnapshot();
    const auto plan = BeatSyncEngine::makePlaybackPlan (transport, grid,
                                                        audio->sourceSampleRate,
                                                        (double) audio->numSourceSamples(),
                                                        getBoolParam ("hostSync") && getBoolParam ("beatSync")
                                                            && getBoolParam (deck + "Sync"));

    r.active = plan.syncEnabled;
    if (! plan.syncEnabled)
        return r;   // armed but host not playing → not phase-locked, no measured offset

    const double sourceBeatLen = audio->sourceSampleRate * 60.0 / juce::jmax (1.0f, plan.sourceBpm);
    if (sourceBeatLen <= 1.0)
        return r;

    // Compare the deck's playhead with the same warped source position used by the
    // audio path.  Anchor/groove corrections must affect the telemetry as well as
    // playback or the UI can report a false phase error after a manual grid edit.
    const double sourceLen = (double) audio->numSourceSamples();
    const double correctedBeat = transport.ppqPosition
                               + (double) grid.manualGridCorrectionBeats
                               - grid.downbeatPositionBeats;
    const double strictSamples = std::fmod (correctedBeat * sourceBeatLen, sourceLen);
    const double idealSamples  = plan.hasLockedSourcePosition
                               ? plan.lockedSourcePositionSamples
                               : strictSamples;
    const double actualSamples = deckAt (deckIndex).getPlayheadReferenceSamples();

    double errBeats = (actualSamples - idealSamples - deckAt (deckIndex).getSyncOffsetSamples()) / sourceBeatLen;
    errBeats -= std::round (errBeats);                        // wrap to [-0.5, +0.5] beat
    r.offset = juce::jlimit (-1.0f, 1.0f, (float) (errBeats * 2.0));   // ±1.0 == ±half beat

    // Measure phase including a deliberate seek/phrase offset. Free-drift is
    // tempo-only and is never presented as phase-locked.
    const bool lockingMode = grid.syncMode != BeatSyncEngine::SyncMode::freeDrift;
    r.locked = lockingMode && std::abs (r.offset) < 0.12f;
    return r;
}

BeatSyncEngine::TrackBeatGrid MainPluginProcessor::deckGridWithUserMarkers (
    int deckIndex, const TrackAnalysis& analysis) const
{
    if (! juce::isPositiveAndBelow (deckIndex, numDecks))
        return {};
    const auto deck = deckPrefix (deckIndex);
    auto grid = BeatSyncEngine::makeGrid (
        analysis, getFloatParam (deck + "Bpm"),
        getFloatParam (deck + "BeatOffset"),
        getFloatParam (deck + "Downbeat"),
        BeatSyncEngine::tempoInterpretationFromChoice ((int) std::round (
            getFloatParam (deck + "TempoInterpretation"))),
        BeatSyncEngine::syncModeFromChoice ((int) std::round (
            getFloatParam (deck + "SyncMode"))));
    BeatSyncEngine::applyUserWarpMarkers (grid, warpMarkersForGrid (deckIndex));
    return grid;
}

std::vector<MainPluginProcessor::DeckBeatGridLine>
MainPluginProcessor::getDeckBeatGridLines (int deckIndex) const
{
    if (! juce::isPositiveAndBelow (deckIndex, numDecks))
        return {};

    const auto audio = deckAt (deckIndex).getLoadedAudio();
    if (audio == nullptr || audio->sourceSampleRate <= 0.0)
        return {};

    const auto grid = deckGridWithUserMarkers (deckIndex, audio->analysis);
    std::vector<DeckBeatGridLine> lines;
    lines.reserve (grid.warpMarkers.size());
    for (const auto& marker : grid.warpMarkers)
        if (! marker.transientAnchor)
            lines.push_back ({ marker.sourceSample / audio->sourceSampleRate,
                               marker.projectBeat, false });
    std::sort (lines.begin(), lines.end(), [] (const auto& a, const auto& b)
               { return a.sourceSeconds < b.sourceSeconds; });

    if (! lines.empty())
    {
        const auto deck = deckPrefix (deckIndex);
        const double bpm = juce::jmax (1.0f, grid.effectiveSourceBpm());
        const double target = juce::jlimit (
            0.0, getDeckTotalSeconds (deckIndex),
            -(double) getFloatParam (deck + "Downbeat") * 60.0 / bpm);
        int downbeatIndex = 0;
        double nearest = std::numeric_limits<double>::infinity();
        for (int i = 0; i < (int) lines.size(); ++i)
            if (const double distance = std::abs (lines[(size_t) i].sourceSeconds - target);
                distance < nearest)
            { nearest = distance; downbeatIndex = i; }
        const int meter = juce::jlimit (1, 12, audio->analysis.beatsPerBar);
        for (int i = 0; i < (int) lines.size(); ++i)
            lines[(size_t) i].downbeat = ((i - downbeatIndex) % meter) == 0;
    }
    return lines;
}

std::vector<double> MainPluginProcessor::getDeckBeatGridSeconds (int deckIndex) const
{
    std::vector<double> seconds;
    for (const auto& line : getDeckBeatGridLines (deckIndex))
        seconds.push_back (line.sourceSeconds);
    return seconds;
}

std::vector<MainPluginProcessor::UserWarpMarker>
MainPluginProcessor::getDeckUserWarpMarkers (int deckIndex) const
{
    std::vector<UserWarpMarker> result;
    if (! juce::isPositiveAndBelow (deckIndex, numDecks)) return result;
    const auto root = apvts.state.getChildWithName ("USER_WARP_MARKERS");
    for (int i = 0; i < root.getNumChildren(); ++i)
    {
        const auto marker = root.getChild (i);
        if (! marker.hasType ("WARP")
            || (int) marker.getProperty ("deck", -1) != deckIndex)
            continue;
        result.push_back ({ (int) marker.getProperty ("id", 0),
                            (double) marker.getProperty ("projectBeat", 0.0),
                            (double) marker.getProperty ("sourceSeconds", 0.0) });
    }
    std::sort (result.begin(), result.end(), [] (const auto& a, const auto& b)
    { return a.projectBeat < b.projectBeat; });
    return result;
}

std::vector<BeatSyncEngine::WarpMarker>
MainPluginProcessor::warpMarkersForGrid (int deckIndex) const
{
    std::vector<BeatSyncEngine::WarpMarker> result;
    const auto audio = juce::isPositiveAndBelow (deckIndex, numDecks)
                         ? deckAt (deckIndex).getLoadedAudio() : nullptr;
    const double sampleRate = audio != nullptr && audio->sourceSampleRate > 0.0
                                ? audio->sourceSampleRate : currentSampleRate;
    const double bpm = juce::isPositiveAndBelow (deckIndex, numDecks)
                         ? juce::jmax (1.0f, getFloatParam (deckPrefix (deckIndex) + "Bpm"))
                         : 120.0;
    for (const auto& marker : getDeckUserWarpMarkers (deckIndex))
        result.push_back ({ marker.projectBeat,
                            marker.sourceSeconds * bpm / 60.0,
                            marker.sourceSeconds * sampleRate, false });
    return result;
}

int MainPluginProcessor::addDeckUserWarpMarker (int deckIndex,
                                                 double sourceSeconds)
{
    if (! juce::isPositiveAndBelow (deckIndex, numDecks)) return -1;
    const auto audio = deckAt (deckIndex).getLoadedAudio();
    if (audio == nullptr || audio->sourceSampleRate <= 0.0) return -1;
    sourceSeconds = juce::jlimit (0.0, getDeckTotalSeconds (deckIndex), sourceSeconds);
    const auto prefix = deckPrefix (deckIndex);
    const auto grid = BeatSyncEngine::makeGrid (
        audio->analysis, getFloatParam (prefix + "Bpm"),
        getFloatParam (prefix + "BeatOffset"), getFloatParam (prefix + "Downbeat"),
        BeatSyncEngine::tempoInterpretationFromChoice ((int) std::round (
            getFloatParam (prefix + "TempoInterpretation"))),
        BeatSyncEngine::syncModeFromChoice ((int) std::round (
            getFloatParam (prefix + "SyncMode"))));
    const double sourceSample = sourceSeconds * audio->sourceSampleRate;
    double projectBeat = sourceSeconds * juce::jmax (1.0f,
        getFloatParam (prefix + "Bpm")) / 60.0;
    double nearest = std::numeric_limits<double>::max();
    for (const auto& marker : grid.warpMarkers)
        if (const double distance = std::abs (marker.sourceSample - sourceSample);
            distance < nearest)
        { nearest = distance; projectBeat = marker.projectBeat; }

    auto root = apvts.state.getChildWithName ("USER_WARP_MARKERS");
    if (! root.isValid())
    {
        root = juce::ValueTree ("USER_WARP_MARKERS");
        apvts.state.appendChild (root, &beatGridUndo);
    }
    int id = 1;
    for (int i = 0; i < root.getNumChildren(); ++i)
        id = juce::jmax (id, (int) root.getChild (i).getProperty ("id", 0) + 1);
    juce::ValueTree marker ("WARP");
    marker.setProperty ("id", id, nullptr);
    marker.setProperty ("deck", deckIndex, nullptr);
    marker.setProperty ("projectBeat", projectBeat, nullptr);
    marker.setProperty ("sourceSeconds", sourceSeconds, nullptr);
    root.appendChild (marker, &beatGridUndo);

    // Editable markers define an anchor map; switch from strict mode so the map is
    // audibly active rather than merely decorative.
    if (auto* syncMode = apvts.getParameter (prefix + "SyncMode"))
        syncMode->setValueNotifyingHost (syncMode->convertTo0to1 (2.0f));
    warpMarkerRevision[(size_t) deckIndex].fetch_add (1, std::memory_order_relaxed);
    gridPublishNeeded[(size_t) deckIndex].store (true, std::memory_order_release);
    triggerAsyncUpdate();
    return id;
}

bool MainPluginProcessor::moveDeckUserWarpMarker (int deckIndex, int markerId,
                                                   double sourceSeconds)
{
    if (! juce::isPositiveAndBelow (deckIndex, numDecks)) return false;
    auto root = apvts.state.getChildWithName ("USER_WARP_MARKERS");
    for (int i = 0; i < root.getNumChildren(); ++i)
    {
        auto marker = root.getChild (i);
        if ((int) marker.getProperty ("deck", -1) != deckIndex
            || (int) marker.getProperty ("id", -1) != markerId) continue;
        const auto audio = deckAt (deckIndex).getLoadedAudio();
        const auto grid = audio != nullptr
                        ? deckGridWithUserMarkers (deckIndex, audio->analysis)
                        : BeatSyncEngine::TrackBeatGrid {};
        const double projectBeat = marker.getProperty ("projectBeat", 0.0);
        double minimum = 0.0;
        double maximum = getDeckTotalSeconds (deckIndex);
        constexpr double separationSeconds = 0.001;
        for (const auto& candidate : grid.warpMarkers)
        {
            if (candidate.transientAnchor || audio == nullptr
                || audio->sourceSampleRate <= 0.0)
                continue;
            const double seconds = candidate.sourceSample / audio->sourceSampleRate;
            if (candidate.projectBeat < projectBeat - 0.01)
                minimum = juce::jmax (minimum, seconds + separationSeconds);
            else if (candidate.projectBeat > projectBeat + 0.01)
            {
                maximum = juce::jmin (maximum, seconds - separationSeconds);
                break;
            }
        }
        marker.setProperty ("sourceSeconds", juce::jlimit (
            juce::jmin (minimum, maximum), juce::jmax (minimum, maximum),
            sourceSeconds), &beatGridUndo);
        warpMarkerRevision[(size_t) deckIndex].fetch_add (1, std::memory_order_relaxed);
        gridPublishNeeded[(size_t) deckIndex].store (true, std::memory_order_release);
        triggerAsyncUpdate();
        return true;
    }
    return false;
}

bool MainPluginProcessor::removeDeckUserWarpMarker (int deckIndex, int markerId)
{
    auto root = apvts.state.getChildWithName ("USER_WARP_MARKERS");
    for (int i = root.getNumChildren(); --i >= 0;)
    {
        const auto marker = root.getChild (i);
        if ((int) marker.getProperty ("deck", -1) != deckIndex
            || (int) marker.getProperty ("id", -1) != markerId) continue;
        root.removeChild (i, &beatGridUndo);
        warpMarkerRevision[(size_t) deckIndex].fetch_add (1, std::memory_order_relaxed);
        gridPublishNeeded[(size_t) deckIndex].store (true, std::memory_order_release);
        triggerAsyncUpdate();
        return true;
    }
    return false;
}

void MainPluginProcessor::clearDeckUserWarpMarkers (int deckIndex)
{
    auto root = apvts.state.getChildWithName ("USER_WARP_MARKERS");
    bool changed = false;
    for (int i = root.getNumChildren(); --i >= 0;)
        if ((int) root.getChild (i).getProperty ("deck", -1) == deckIndex)
        { root.removeChild (i, &beatGridUndo); changed = true; }
    if (changed)
    {
        warpMarkerRevision[(size_t) deckIndex].fetch_add (1, std::memory_order_relaxed);
        gridPublishNeeded[(size_t) deckIndex].store (true, std::memory_order_release);
        triggerAsyncUpdate();
    }
}

void MainPluginProcessor::beginDeckBeatGridEdit (
    int deckIndex, const juce::String& description)
{
    if (! juce::isPositiveAndBelow (deckIndex, numDecks)) return;
    beatGridUndo.beginNewTransaction (
        "Deck " + deckLabel (deckIndex) + " " + description);
}

void MainPluginProcessor::publishAllBeatGridEdits()
{
    for (int deck = 0; deck < kMaxChannels; ++deck)
    {
        warpMarkerRevision[(size_t) deck].fetch_add (1, std::memory_order_relaxed);
        gridPublishNeeded[(size_t) deck].store (true, std::memory_order_release);
    }
    triggerAsyncUpdate();
}

bool MainPluginProcessor::undoDeckBeatGridEdit()
{
    if (! beatGridUndo.undo()) return false;
    publishAllBeatGridEdits();
    return true;
}

bool MainPluginProcessor::redoDeckBeatGridEdit()
{
    if (! beatGridUndo.redo()) return false;
    publishAllBeatGridEdits();
    return true;
}

juce::String MainPluginProcessor::getWarpEngineStatus() const
{
    return warpEngine.getStatusSummary();
}

juce::StringArray MainPluginProcessor::getSupportedPluginHostFormats() const
{
    return hostGraph.getSupportedPluginFormats();
}

juce::String MainPluginProcessor::getPluginHostStatus() const
{
    return hostGraph.getStatusSummary();
}

juce::String MainPluginProcessor::getStemProviderStatus() const
{
    return stemProvider.getName() + u8 (" \xe2\x80\xa2 cache: ") + stemProvider.getCacheRoot().getFullPathName();
}

// Is a neural stem model actually available (compiled in + a model file present)?
// This is what decides whether an AI split runs on the neural net vs the DSP/CLI path.
bool MainPluginProcessor::isNeuralStemAvailable() const
{
    if (stemProvider.supportsProgressivePlayback()) return true;
    std::call_once (neuralStemAvailabilityOnce, [this]
    {
        neuralStemModelAvailable = NeuralStemEngine::isCompiledIn()
                                && NeuralStemEngine::defaultModelFile().existsAsFile();
    });
    return neuralStemModelAvailable;
}

juce::String MainPluginProcessor::getDeckStemProviderStatus (int deckIndex) const
{
    if (! juce::isPositiveAndBelow (deckIndex, numDecks))
        return {};

    const auto path = getDeckPath (deckIndex);
    if (path.isEmpty())
        return "Drop audio to enable stems";
    const auto status = stemProvider.getStatusForSource (juce::File (path));
    juce::String text = status.headline;
    if (status.sourceFile.existsAsFile())
        text += u8 (" \xe2\x80\xa2 ") + juce::String (status.readyCoreStems) + "/" + juce::String (status.totalCoreStems) + " stems";
    if (status.jobQueued && ! status.jobRunning)
        text += u8 (" \xe2\x80\xa2 queued");
    if (status.jobRunning)
        text += u8 (" \xe2\x80\xa2 processing");
    if (status.detail.isNotEmpty())
        text += u8 (" \xe2\x80\xa2 ") + status.detail;
    text += " / " + getDeckStemReadiness (deckIndex).detail;
    // Surface which engine an AI split will use — neural net (model present) vs the
    // always-available DSP/CLI fallback.
    text += stemProvider.supportsProgressivePlayback() ? " / Native progressive"
            : isNeuralStemAvailable() ? u8 (" \xe2\x80\xa2 Neural")
                                   : status.backendConfigured ? " / external separator" : " / original mix";
    return text;
}

MainPluginProcessor::StemReadiness MainPluginProcessor::getDeckStemReadiness (int deckIndex) const
{
    StemReadiness readiness;
    if (! juce::isPositiveAndBelow (deckIndex, numDecks))
        return readiness;

    const auto original = deckAt (deckIndex).getLoadedAudio();
    readiness.sourcePlayable = original != nullptr && original->numSourceSamples() > 0;
    readiness.originalMixPlayback = deckAt (deckIndex).isOriginalMixPlayback();
    const auto path = getDeckPath (deckIndex);
    if (path.isEmpty())
    {
        readiness.detail = "Choose a song to prepare stems";
        return readiness;
    }

    const auto status = stemProvider.getStatusForSource (juce::File (path));
    readiness.canPrepare = status.backendConfigured;
    readiness.detail = status.detail.isNotEmpty() ? status.detail : status.headline;
    readiness.progress = std::isfinite (status.progress)
        ? juce::jlimit (0.0f, 0.99f, status.progress) : 0.0f;

    int full = 0, previews = 0, availableHere = 0;
    const auto position = deckAt (deckIndex).getPlayheadReferenceSamples();
    const auto referenceRate = original && original->sourceSampleRate > 0.0 ? original->sourceSampleRate : 44100.0;
    double commonAhead = std::numeric_limits<double>::max();
    for (int lane = DeckPlayer::drumsStem; lane <= DeckPlayer::vocalsStem; ++lane)
        if (const auto audio = deckAt (deckIndex).getStemAudio (lane))
        {
            if (audio->progressive != nullptr)
            {
                if (! audio->progressive->windows.empty()) ++previews;
                const auto lanePosition = position * audio->sourceSampleRate / referenceRate;
                const auto* window = audio->progressive->find (lanePosition);
                if (window && (! audio->progressive->directStemPlayback
                    || audio->progressive->hasReadCoverage (lanePosition, audio->numSourceSamples())))
                {
                    ++availableHere;
                    auto end = window->start + window->stems[0].getNumSamples();
                    while (const auto* next = audio->progressive->find ((double) end))
                        end = next->start + next->stems[0].getNumSamples();
                    commonAhead = juce::jmin (commonAhead, (end - lanePosition) / audio->sourceSampleRate);
                }
            }
            else if (audio->numSourceSamples() > 0)
            {
                ++full;
                const auto lanePosition = position * audio->sourceSampleRate / referenceRate;
                if (audio->streamed)
                {
                    // The renderer may be loading an EOF wrap/read-ahead region
                    // beyond its held audible cursor. Do not override that I/O
                    // priority from this message-thread readiness snapshot.
                    if (deckAt (deckIndex).isStemBuffering()) continue;
                    const auto view = audio->streamed->acquireReadView (lanePosition);
                    const auto first = juce::jmax<juce::int64> (0, (juce::int64) std::floor (lanePosition) - 7);
                    const auto last = juce::jmin<juce::int64> (audio->numSourceSamples() - 1,
                                                             (juce::int64) std::floor (lanePosition) + 8);
                    if (view.audio && first >= view.start && last < view.start + view.audio->getNumSamples())
                    {
                        ++availableHere;
                        commonAhead = juce::jmin (commonAhead,
                            (view.start + view.audio->getNumSamples() - lanePosition) / audio->sourceSampleRate);
                    }
                }
                else
                {
                    ++availableHere;
                    commonAhead = juce::jmin (commonAhead, (audio->numSourceSamples() - lanePosition) / audio->sourceSampleRate);
                }
            }
        }

    readiness.controlsReady = availableHere == 4;
    readiness.hasStemAudio = full > 0 || previews > 0;
    readiness.readyAheadSeconds = readiness.controlsReady ? juce::jmax (0.0, commonAhead) : 0.0;
    if (full == 4)
    {
        readiness.state = readiness.controlsReady ? StemReadinessState::ready : StemReadinessState::buffering;
        readiness.progress = 1.0f;
        readiness.detail = readiness.controlsReady ? "All four stems ready" : "Loading four stems at this position";
    }
    else if (full > 0 || previews > 0)
    {
        readiness.state = StemReadinessState::partial;
        readiness.detail = readiness.controlsReady
            ? "Four stems playable; preparing ahead"
            : (status.jobQueued || status.jobRunning)
                ? "Preparing four stems at this position"
                : "Stems unavailable here. Choose Original or retry preparation";
    }
    else if (status.jobQueued || status.jobRunning)
        readiness.state = StemReadinessState::preparing;
    else
        readiness.state = readiness.canPrepare ? StemReadinessState::original
                                               : StemReadinessState::unavailable;
    if (deckAt (deckIndex).isStemBuffering())
    {
        readiness.state = StemReadinessState::buffering;
        readiness.detail = readiness.originalMixPlayback || ! readiness.hasStemAudio ? "Buffering original audio"
            : full == 4 ? "Loading four stems at this position"
            : (status.jobQueued || status.jobRunning)
            ? "Buffering four stems; playback will resume here"
            : "Stem playback paused here. Choose Original or retry preparation";
    }
    if (readiness.originalMixPlayback && ! deckAt (deckIndex).isStemBuffering())
        readiness.detail = readiness.controlsReady ? "Original mix playing; four stems available"
            : (status.jobQueued || status.jobRunning) ? "Original mix mode; stems preparing separately"
                                                      : "Original mix mode; stems are not ready here";
    return readiness;
}

void MainPluginProcessor::setDeckOriginalMixPlayback (int deckIndex, bool enabled)
{
    if (! juce::isPositiveAndBelow (deckIndex, numDecks)) return;
    const auto channel = channelIdForSlot (deckIndex);
    if (channel < 0) return;
    {
        const juce::ScopedLock audioLock (getCallbackLock());
        eventDispatcher->dispatchParam (channelScope (channel),
            stemdeck::events::ParamId::originalMixPlayback, enabled ? 1.0 : 0.0);
    }
    logPerformanceEvent (recordingSampleCounter.load (std::memory_order_relaxed),
                         "parameter_change", deckNameFor (deckIndex), "original_mix_playback",
                         enabled ? "1" : "0");
}

float MainPluginProcessor::getDeckStemSeparationProgress (int deckIndex) const
{
    // Only a published complete stem set reports completion. An idle/failed job
    // must never look ready just because it is no longer in the work queue.
    return getDeckStemReadiness (deckIndex).progress;
}

juce::Array<juce::PluginDescription> MainPluginProcessor::getKnownHostPlugins() const
{
    return hostGraph.getKnownPlugins();
}

juce::File MainPluginProcessor::getPluginHostCacheFile() const
{
    return hostGraph.getCacheFile();
}

bool MainPluginProcessor::loadPluginHostCache()
{
    return hostGraph.loadCache();
}

bool MainPluginProcessor::savePluginHostCache() const
{
    return hostGraph.saveCache();
}

HostGraph::ScanResult MainPluginProcessor::scanPluginHostDefaultLocations (int maxPluginsPerFormat, bool recursive)
{
    return hostGraph.scanDefaultLocations (maxPluginsPerFormat, recursive);
}

juce::StringArray MainPluginProcessor::getPluginHostChainNames() const
{
    juce::StringArray names;
    for (int i = 0; i < (int) HostGraph::Chain::count; ++i)
        names.add (HostGraph::chainName ((HostGraph::Chain) i));
    return names;
}

void MainPluginProcessor::loadHostPluginToChainAsync (int chainIndex, int pluginIndex, HostGraph::LoadCallback callback)
{
    if (! juce::isPositiveAndBelow (chainIndex, (int) HostGraph::Chain::count))
    {
        if (callback)
            callback (false, "Invalid plugin chain");
        return;
    }

    const auto plugins = hostGraph.getKnownPlugins();
    if (! juce::isPositiveAndBelow (pluginIndex, plugins.size()))
    {
        if (callback)
            callback (false, "Invalid plugin selection");
        return;
    }

    // Wrap the caller's callback so compensation is recomputed once the plugin is in
    // (its latency is only known after instantiation).
    auto wrapped = [this, cb = std::move (callback), alive = aliveFlag] (bool ok, juce::String msg)
    {
        if (alive->load (std::memory_order_acquire))
            refreshLatencyCompensation();
        if (cb) cb (ok, msg);
    };
    hostGraph.loadPluginToChainAsync ((HostGraph::Chain) chainIndex, plugins.getReference (pluginIndex), std::move (wrapped));
}

void MainPluginProcessor::clearHostPluginChain (int chainIndex)
{
    if (juce::isPositiveAndBelow (chainIndex, (int) HostGraph::Chain::count))
        hostGraph.clearChain ((HostGraph::Chain) chainIndex);
    refreshLatencyCompensation();
}

juce::String MainPluginProcessor::getPadPath (int padIndex) const
{
    return padBank.getPadPath (padIndex);
}

juce::StringArray MainPluginProcessor::getSupportedAudioExtensions() const
{
    return juce::StringArray::fromTokens (formatManager.getWildcardForAllFormats(), ";", "");
}

void MainPluginProcessor::restoreFileAssignmentsFromState()
{
    for (int i = 0; i < numDecks; ++i)
    {
        const auto path = apvts.state.getProperty (deckPathProperty (i)).toString();
        const bool savedOriginalMode = (bool) apvts.state.getProperty (deckPrefix (i) + "OriginalMixPlayback", false);
        const bool native = stemProvider.supportsProgressivePlayback();
        std::array<juce::String, DeckPlayer::numStemLanes> stemPaths;
        for (int lane = 1; lane < DeckPlayer::numStemLanes; ++lane)
            stemPaths[(size_t) lane] =
                apvts.state.getProperty (deckStemPathProperty (i, lane)).toString();

        bool hasRestorableCoreStems = true;
        for (int lane = 1; lane < DeckPlayer::numStemLanes; ++lane)
            hasRestorableCoreStems = hasRestorableCoreStems
                                  && juce::File (stemPaths[(size_t) lane]).existsAsFile();

        float savedFullMixGain = stemdeck::stemgain::kUnity;
        if (auto* fullGain = dynamic_cast<juce::AudioParameterFloat*> (
                apvts.getParameter (deckPrefix (i) + "StemFullGain")))
            savedFullMixGain = fullGain->get();

        // Snapshot lane paths before starting the full-mix request: a deliberate
        // source replacement clears old stem assignments immediately.
        if (path.isNotEmpty())
            loadDeckFileAsync (i, juce::File (path), false);

        unsigned int nativeRestoreMask = 0;
        for (int lane = 1; lane < DeckPlayer::numStemLanes; ++lane)
        {
            const auto& stemPath = stemPaths[(size_t) lane];
            const juce::File stemFile (stemPath);
            const bool managedNative = stemPath.isNotEmpty()
                && stemFile.isAChildOf (stemProvider.getCacheRoot())
                && stemFile.getParentDirectory().getFileName().startsWith ("native-");
            if (native && (stemPath.isEmpty() || managedNative))
            {
                nativeRestoreMask |= 1u << lane;
                continue;
            }
            if (stemPath.isNotEmpty())
                loadDeckStemFileAsync (i, lane, stemFile);
        }
        // Native files must pass content validation before retiring the original.
        // Other saved stem assignments retain their existing blend immediately.
        if (hasRestorableCoreStems && nativeRestoreMask == 0)
            if (auto* fullGain = dynamic_cast<juce::AudioParameterFloat*> (
                    apvts.getParameter (deckPrefix (i) + "StemFullGain")))
                fullGain->setValueNotifyingHost (fullGain->convertTo0to1 (savedFullMixGain));
        deckAt (i).setOriginalMixPlayback (savedOriginalMode);
        if (nativeRestoreMask != 0 && juce::File (path).existsAsFile())
        {
            const auto generation = deckLoadGeneration[(size_t) i][0].load();
            std::array<std::uint64_t, DeckPlayer::numStemLanes> laneGenerations {};
            for (int lane = 1; lane < DeckPlayer::numStemLanes; ++lane)
                laneGenerations[(size_t) lane] = deckLoadGeneration[(size_t) i][(size_t) lane].load();
            stemProvider.requestCachedStemsAsync (juce::File (path),
                [this, i, generation, laneGenerations, nativeRestoreMask, hasRestorableCoreStems,
                 savedFullMixGain, alive = aliveFlag]
                (StemProvider::Result result)
                {
                    if (! alive->load() || deckLoadGeneration[(size_t) i][0].load() != generation) return;
                    for (int lane = 1; lane < DeckPlayer::numStemLanes; ++lane)
                        if (deckLoadGeneration[(size_t) i][(size_t) lane].load() != laneGenerations[(size_t) lane]) return;
                    if (result.allCoreStemsReady)
                        loadPreparedStemSetAsync (i, generation, std::move (result),
                            hasRestorableCoreStems ? savedFullMixGain : nativeRestoreMask == 0x1e ? 0.0f : -1.0f,
                            nativeRestoreMask);
                }, "deck-" + juce::String (i));
        }
    }

    for (int i = 0; i < PadBank::numPads; ++i)
    {
        const auto path = apvts.state.getProperty (padPathProperty (i)).toString();
        if (path.isNotEmpty())
            loadPadFileAsync (i, juce::File (path));
    }
    const auto savedChannels=apvts.state.getChildWithName("CHANNELS");
    for(int i=0;i<savedChannels.getNumChildren();++i)
    {
        const auto channel=savedChannels.getChild(i);
        const auto path=channel.getProperty("samplerFile").toString();
        if(path.isNotEmpty())loadSamplerFileAsync(channelIndexForId((juce::int64)channel.getProperty("id",-1)),juce::File(path));
    }
    for(int slot=0;slot<numMusicalScenes;++slot)prepareMusicalSceneAsync(slot);
}

void MainPluginProcessor::getStateInformation (juce::MemoryBlock& destData)
{
    auto state = apvts.copyState();
    for (int deck = 0; deck < numDecks; ++deck)
        state.setProperty (deckPrefix (deck) + "OriginalMixPlayback", deckAt (deck).isOriginalMixPlayback(), nullptr);
    state.setProperty ("midiMap", midiMapping.serialize(), nullptr);
    state.setProperty ("stateVersion", kStateVersion, nullptr);
    state.setProperty("sendReturnLevel",sendReturnLevel.load(),nullptr);

    // ── Channel list ────────────────────────────────────────────────────────
    // Persist which channels exist (type + slot + name + routing). Versioned
    // separately: state written before the channel architecture simply has no
    // <CHANNELS> child and is restored as numDecks TrackDecks (see setState).
    state.removeChild (state.getChildWithName ("CHANNELS"), nullptr);
    state.removeChild (state.getChildWithName ("HOST_GRAPH"), nullptr);
    juce::ValueTree chTree ("CHANNELS");
    chTree.setProperty ("channelsVersion", 1, nullptr);
    for (auto& ch : channels)
    {
        if (ch == nullptr) continue;
        juce::ValueTree c ("CHANNEL");
        c.setProperty ("id",     (juce::int64) ch->id,     nullptr);
        c.setProperty ("type",   channelTypeId (ch->type()), nullptr);
        c.setProperty ("slot",   ch->slotIndex,            nullptr);
        c.setProperty ("name",   ch->name,                 nullptr);
        c.setProperty ("cfSide", (int) ch->cfSide.load (std::memory_order_relaxed), nullptr);
        c.setProperty("cue",channelCue[(size_t)ch->slotIndex].load(),nullptr);
        c.setProperty("send",channelSend[(size_t)ch->slotIndex].load(),nullptr);
        if(auto* sampler=dynamic_cast<SamplerBody*>(ch->getBody()))
        {
            c.setProperty("samplerFile",sampler->getPath(),nullptr);c.setProperty("samplerRoot",sampler->getRootNote(),nullptr);
            c.setProperty("samplerOneShot",sampler->isOneShot(),nullptr);c.setProperty("instMidiChannel",sampler->getMidiChannel(),nullptr);
            c.setProperty("instGain",sampler->getGain(),nullptr);
        }
        if(auto* instrument=dynamic_cast<MidiInstrumentBody*>(ch->getBody()))
        {c.setProperty("instMidiChannel",instrument->getMidiChannel(),nullptr);c.setProperty("instGain",instrument->getGain(),nullptr);}
        if (const auto* input = dynamic_cast<InputBody*> (ch->getBody()))
        {
            c.setProperty ("inputGain", input->getInputGain(), nullptr);
            c.setProperty ("inputSource", input->getSourceChannel(), nullptr);
            c.setProperty ("inputArmed", input->isRecordArmed(), nullptr);
            c.setProperty ("inputLowLatency", input->bypassChannelLatency(), nullptr);
            c.setProperty ("inputLow", input->getLowDb(), nullptr);
            c.setProperty ("inputMid", input->getMidDb(), nullptr);
            c.setProperty ("inputHigh", input->getHighDb(), nullptr);
            c.setProperty ("inputFilter", input->getFilter(), nullptr);
            c.setProperty ("inputReverb", input->getReverbMix(), nullptr);
            c.setProperty ("inputEcho", input->getEchoMix(), nullptr);
            c.setProperty ("inputCompThreshold",input->getCompThreshold(),nullptr);
            c.setProperty ("inputCompRatio",input->getCompRatio(),nullptr);
            c.setProperty ("inputCompAttack",input->getCompAttack(),nullptr);
            c.setProperty ("inputCompRelease",input->getCompRelease(),nullptr);
        }
        chTree.appendChild (c, nullptr);
    }
    state.appendChild (chTree, nullptr);
    state.appendChild (hostGraph.createState(), nullptr);
    std::unique_ptr<juce::XmlElement> xml (state.createXml());
    copyXmlToBinary (*xml, destData);
}

bool MainPluginProcessor::capturePerformanceScene (int sceneIndex)
{
    if (! juce::isPositiveAndBelow (sceneIndex, numPerformanceScenes))
        return false;

    auto scenes = apvts.state.getChildWithName ("PERFORMANCE_SCENES");
    if (! scenes.isValid())
    {
        scenes = juce::ValueTree ("PERFORMANCE_SCENES");
        apvts.state.appendChild (scenes, nullptr);
    }

    for (int i = scenes.getNumChildren(); --i >= 0;)
        if ((int) scenes.getChild (i).getProperty ("slot", -1) == sceneIndex)
            scenes.removeChild (i, nullptr);

    juce::ValueTree scene ("SCENE");
    scene.setProperty ("slot", sceneIndex, nullptr);
    scene.setProperty ("name", "Snapshot " + juce::String (sceneIndex + 1), nullptr);
    scene.setProperty ("capturedAt", juce::Time::getCurrentTime().toISO8601 (true), nullptr);
    for (auto* parameter : getParameters())
    {
        auto* identified = dynamic_cast<juce::AudioProcessorParameterWithID*> (parameter);
        if (identified == nullptr) continue;
        juce::ValueTree value ("PARAM");
        value.setProperty ("id", identified->paramID, nullptr);
        value.setProperty ("value", parameter->getValue(), nullptr);
        scene.appendChild (value, nullptr);
    }
    for (int deck = 0; deck < numDecks; ++deck)
    {
        juce::ValueTree savedDeck ("DECK");
        savedDeck.setProperty ("slot", deck, nullptr);
        savedDeck.setProperty ("position", getDeckPlayheadSeconds (deck), nullptr);
        savedDeck.setProperty ("loopActive", isDeckLoopActive (deck), nullptr);
        savedDeck.setProperty ("loopIn", getDeckLoopInSeconds (deck), nullptr);
        savedDeck.setProperty ("loopOut", getDeckLoopOutSeconds (deck), nullptr);
        savedDeck.setProperty ("slip", isDeckSlipEnabled (deck), nullptr);
        for (int cue = 0; cue < numHotCues; ++cue)
            savedDeck.setProperty ("cue" + juce::String (cue), getHotCue (deck, cue), nullptr);
        scene.appendChild (savedDeck, nullptr);
    }
    for (const auto& channel : channels)
    {
        if (channel == nullptr) continue;
        juce::ValueTree savedChannel ("CHANNEL");
        savedChannel.setProperty ("slot", channel->slotIndex, nullptr);
        savedChannel.setProperty ("muted", channel->isMuted(), nullptr);
        savedChannel.setProperty ("soloed", channel->isSoloed(), nullptr);
        scene.appendChild (savedChannel, nullptr);
    }
    scenes.appendChild (scene, nullptr);
    logPerformanceEvent (recordingSampleCounter.load (std::memory_order_relaxed),
                         "scene", {}, "capture", juce::String (sceneIndex + 1));
    return true;
}

bool MainPluginProcessor::recallPerformanceScene (int sceneIndex)
{
    if (! juce::isPositiveAndBelow (sceneIndex, numPerformanceScenes))
        return false;
    const auto scenes = apvts.state.getChildWithName ("PERFORMANCE_SCENES");
    for (int i = 0; i < scenes.getNumChildren(); ++i)
    {
        const auto scene = scenes.getChild (i);
        if ((int) scene.getProperty ("slot", -1) != sceneIndex) continue;
        for (int p = 0; p < scene.getNumChildren(); ++p)
        {
            const auto value = scene.getChild (p);
            if (value.hasType ("PARAM"))
            {
                if (auto* parameter = apvts.getParameter (value.getProperty ("id").toString()))
                {
                    parameter->beginChangeGesture();
                    parameter->setValueNotifyingHost (juce::jlimit (
                        0.0f, 1.0f, (float) value.getProperty ("value", parameter->getValue())));
                    parameter->endChangeGesture();
                }
            }
            else if (value.hasType ("DECK"))
            {
                const int deck = (int) value.getProperty ("slot", -1);
                if (! juce::isPositiveAndBelow (deck, numDecks)) continue;
                seekDeckSeconds (deck, (double) value.getProperty ("position", 0.0));
                setDeckSlipEnabled (deck, (bool) value.getProperty ("slip", false));
                const double in = (double) value.getProperty ("loopIn", 0.0);
                const double out = (double) value.getProperty ("loopOut", 0.0);
                if (out > in) setDeckLoopSeconds (deck, in, out);
                setDeckLoopActive (deck, (bool) value.getProperty ("loopActive", false));
                for (int cue = 0; cue < numHotCues; ++cue)
                {
                    const double seconds = (double) value.getProperty (
                        "cue" + juce::String (cue), -1.0);
                    if (seconds >= 0.0) setHotCue (deck, cue, seconds);
                    else clearHotCue (deck, cue);
                }
            }
            else if (value.hasType ("CHANNEL"))
            {
                const int slot = (int) value.getProperty ("slot", -1);
                for (auto& channel : channels)
                    if (channel != nullptr && channel->slotIndex == slot)
                    {
                        channel->setMuted ((bool) value.getProperty ("muted", false));
                        channel->setSoloed ((bool) value.getProperty ("soloed", false));
                        break;
                    }
            }
        }
        logPerformanceEvent (recordingSampleCounter.load (std::memory_order_relaxed),
                             "scene", {}, "recall", juce::String (sceneIndex + 1));
        return true;
    }
    return false;
}

bool MainPluginProcessor::hasPerformanceScene (int sceneIndex) const
{
    if (! juce::isPositiveAndBelow (sceneIndex, numPerformanceScenes))
        return false;
    const auto scenes = apvts.state.getChildWithName ("PERFORMANCE_SCENES");
    for (int i = 0; i < scenes.getNumChildren(); ++i)
        if ((int) scenes.getChild (i).getProperty ("slot", -1) == sceneIndex)
            return true;
    return false;
}

bool MainPluginProcessor::remapStateMediaPaths (
    juce::MemoryBlock& stateData,
    const juce::StringPairArray& replacements) const
{
    std::unique_ptr<juce::XmlElement> xml (
        getXmlFromBinary (stateData.getData(), (int) stateData.getSize()));
    if (xml == nullptr)
        return false;

    auto tree = juce::ValueTree::fromXml (*xml);

    auto ensureParameterNode = [&tree] (const juce::String& id, float value)
    {
        if (tree.getChildWithProperty ("id", id).isValid()) return;
        juce::ValueTree node ("PARAM");
        node.setProperty ("id", id, nullptr);
        node.setProperty ("value", value, nullptr);
        tree.appendChild (node, nullptr);
    };
    ensureParameterNode ("transitionFrom", 0.0f);
    ensureParameterNode ("transitionTo", 1.0f);
    ensureParameterNode ("transitionCurve", 0.0f);
    for (const auto* stem : { "Drums", "Bass", "Music", "Vocals" })
    {
        const auto prefix = "masterStem" + juce::String (stem);
        ensureParameterNode (prefix + "Gain", 100.0f);
        ensureParameterNode (prefix + "Mute", 0.0f);
        ensureParameterNode (prefix + "Solo", 0.0f);
    }
    auto rewrite = [&replacements] (auto&& self, juce::ValueTree node) -> void
    {
        for (int property = 0; property < node.getNumProperties(); ++property)
        {
            const auto name = node.getPropertyName (property);
            const auto current = node.getProperty (name).toString();
            if (replacements.containsKey (current))
                node.setProperty (
                    name, replacements.getValue (current, current), nullptr);
        }
        for (int child = 0; child < node.getNumChildren(); ++child)
            self (self, node.getChild (child));
    };
    rewrite (rewrite, tree);
    auto remappedXml = tree.createXml();
    if (remappedXml == nullptr)
        return false;
    copyXmlToBinary (*remappedXml, stateData);
    return true;
}

void MainPluginProcessor::setStateInformation (const void* data, int sizeInBytes)
{
    std::unique_ptr<juce::XmlElement> xml (getXmlFromBinary (data, sizeInBytes));
    if (xml == nullptr || ! xml->hasTagName (apvts.state.getType()))
        return;

    auto tree = juce::ValueTree::fromXml (*xml);

    // Projects written before a parameter was introduced can contain either no
    // PARAM node for it or an empty `<PARAM id="..."/>` placeholder. APVTS treats
    // the latter as numeric zero during replaceState(), which is unsafe for values
    // whose declared default is non-zero. In particular, the later-added master
    // stem gains restored as 0%: a full-mix deck then entered real-time separation
    // and re-summed four muted stems, producing a moving playhead and digital
    // silence. Backfill every absent/valueless parameter from the current layout's
    // declared default before applying version-specific migrations.
    const auto defaults = apvts.copyState();
    for (int i = 0; i < defaults.getNumChildren(); ++i)
    {
        const auto defaultNode = defaults.getChild (i);
        if (! defaultNode.hasType ("PARAM") || ! defaultNode.hasProperty ("id"))
            continue;

        const auto id = defaultNode.getProperty ("id");
        auto restoredNode = tree.getChildWithProperty ("id", id);
        if (! restoredNode.isValid())
            tree.appendChild (defaultNode.createCopy(), nullptr);
        else if (! restoredNode.hasProperty ("value"))
            restoredNode.setProperty ("value",
                                      defaultNode.getProperty ("value"), nullptr);
    }

    // ── Schema migration (ONE-WAY DOOR, see StemGain.h) ─────────────────────────
    // v1 stored stem gain in dB over [-60,+12] where 0.0 meant UNITY. v2 stores a
    // linear percent where 0.0 means SILENCE. Reinterpreting v1 values as v2 would
    // silently mute every stem, so migrate before the state is applied. State with
    // no "stateVersion" property predates versioning and is therefore v1.
    const int fileVersion = (int) tree.getProperty ("stateVersion", 1);
    if (fileVersion < 2)
    {
        migrateStemGainsDbToPercent (tree);
    }
    if (fileVersion < 3)
    {
        // Fixed-bus crossfader -> arbitrary Transition. Preserve every curve we can
        // represent; legacy Cut becomes Sharp, while Hamster becomes Reverse.
        const auto legacyCurve = tree.getChildWithProperty ("id", "crossfaderCurve");
        auto legacyReverse = tree.getChildWithProperty ("id", "crossfaderReverse");
        const int oldCurve = legacyCurve.isValid()
                           ? (int) (float) legacyCurve.getProperty ("value", 0.0f) : 0;
        const bool wasReverse = legacyReverse.isValid()
                             && (float) legacyReverse.getProperty ("value", 0.0f) > 0.5f;
        auto transitionCurveNode = tree.getChildWithProperty ("id", "transitionCurve");
        if (transitionCurveNode.isValid())
            transitionCurveNode.setProperty ("value", wasReverse ? 3.0f
                                                   : (float) juce::jlimit (0, 2, oldCurve), nullptr);
        if (legacyReverse.isValid())
            legacyReverse.setProperty ("value", 0.0f, nullptr);
    }
    tree.setProperty ("stateVersion", kStateVersion, nullptr);

    // A saved set is configuration, not a command to start making sound. Restoring
    // a true Play value previously launched every active deck as soon as the audio
    // device opened, which could both surprise the performer and immediately spin
    // up several Rubber Band stretchers. Microphone monitoring is equally unsafe
    // to resume implicitly. Keep files, cues, sync, routing and processing intact,
    // but require an explicit transport/monitor gesture after every state load.
    auto forceMomentaryParameterOff = [&tree] (const juce::String& id)
    {
        auto node = tree.getChildWithProperty ("id", id);
        if (node.isValid())
            node.setProperty ("value", 0.0f, nullptr);
    };
    for (int deck = 0; deck < numDecks; ++deck)
        forceMomentaryParameterOff (deckPrefix (deck) + "Play");
    forceMomentaryParameterOff ("micMonitor");

    apvts.replaceState (tree);
    {const juce::ScopedLock callbackBoundary(getCallbackLock());musicalScenes.reset();}
    performanceTransportRunning.store(false);
    for(auto& generation:musicalSceneGeneration)++generation;
    for(auto& generation:samplerLoadGeneration)++generation;
    sendReturnLevel.store(juce::jlimit(0.f,1.f,(float)tree.getProperty("sendReturnLevel",.35f)));
    beatGridUndo.clearUndoHistory();
    restoreChannelsFromState();
    hostGraph.restoreState (tree.getChildWithName ("HOST_GRAPH"));
    restoreFileAssignmentsFromState();
    midiMapping.deserialize (apvts.state.getProperty ("midiMap").toString());

    // Re-seed the audio-thread cfSide mirror from the freshly loaded tree.
    refreshCfSideCache();
    for (int deck = 0; deck < kMaxChannels; ++deck)
    {
        warpMarkerRevision[(size_t) deck].fetch_add (1, std::memory_order_relaxed);
        gridPublishNeeded[(size_t) deck].store (true, std::memory_order_release);
    }
    triggerAsyncUpdate();
}

// Rewrite every "<deck>Stem<lane>Gain" PARAM node from legacy dB to v2 percent.
void MainPluginProcessor::migrateStemGainsDbToPercent (juce::ValueTree& tree)
{
    for (int i = 0; i < numDecks; ++i)
        for (int lane = 0; lane < DeckPlayer::numStemLanes; ++lane)
        {
            const auto id = deckPrefix (i) + "Stem" + DeckPlayer::stemLaneId (lane) + "Gain";
            // APVTS stores each parameter as a child <PARAM id="..." value="..."/>.
            auto node = tree.getChildWithProperty ("id", id);
            if (! node.isValid() || ! node.hasProperty ("value")) continue;
            const float db = (float) node.getProperty ("value");
            node.setProperty ("value", stemdeck::stemgain::legacyDbToPercent (db), nullptr);
        }
}

void MainPluginProcessor::logPerformanceEvent (int64_t sample, const juce::String& type, const juce::String& deck,
                                               const juce::String& parameter, const juce::String& value,
                                               const juce::String& path, const juce::String& details)
{
    performanceRecorder.logEvent (sample, type, deck, parameter, value, path, details);
}

void MainPluginProcessor::initialisePerformanceCaptureState()
{
    const int64_t sample = 0;
    lastCrossfader = getFloatParam ("crossfader");
    lastMasterBpm = getFloatParam ("masterBpm");
    lastMicGain = getFloatParam ("micGain");
    lastMasterGain = getFloatParam ("master");
    lastLimiterCeiling = getFloatParam ("limiterCeiling");
    lastMasterFxX = getFloatParam ("masterFxX");
    lastMasterFxY = getFloatParam ("masterFxY");
    lastSmartMasterAmount = getFloatParam ("smartMasterAmount");
    lastSmartMasterMode =
        (int) std::round (getFloatParam ("smartMasterMode"));
    lastSmartMasterOn = getBoolParam ("smartMasterOn");
    lastMicMonitor = getBoolParam ("micMonitor");
    lastHostSync = getBoolParam ("hostSync");
    lastBeatSync = getBoolParam ("beatSync");
    lastTransitionFrom = (int) std::round (getFloatParam ("transitionFrom"));
    lastTransitionTo = (int) std::round (getFloatParam ("transitionTo"));
    lastTransitionCurve = (int) std::round (getFloatParam ("transitionCurve"));

    logPerformanceEvent (sample, "parameter_change", {}, "crossfader", juce::String (lastCrossfader, 4));
    logPerformanceEvent (sample, "parameter_change", {}, "master_bpm", juce::String (lastMasterBpm, 2));
    logPerformanceEvent (sample, "parameter_change", {}, "master_gain", juce::String (lastMasterGain, 2));
    logPerformanceEvent (sample, "parameter_change", {}, "limiter_ceiling", juce::String (lastLimiterCeiling, 2));
    logPerformanceEvent (sample, "parameter_change", {}, "master_fx_x", juce::String (lastMasterFxX, 4));
    logPerformanceEvent (sample, "parameter_change", {}, "master_fx_y", juce::String (lastMasterFxY, 4));
    logPerformanceEvent (sample, "parameter_change", {}, "smart_master_amount", juce::String (lastSmartMasterAmount, 4));
    logPerformanceEvent (sample, "parameter_change", {}, "smart_master_mode", juce::String (lastSmartMasterMode));
    logPerformanceEvent (sample, "effect_toggle", {}, "smart_master_on", lastSmartMasterOn ? "on" : "off");
    logPerformanceEvent (sample, lastMicMonitor ? "mic_start" : "mic_stop", {}, "mic_monitor", lastMicMonitor ? "on" : "off");
    logPerformanceEvent (sample, "sync_change", {}, "host_sync", lastHostSync ? "on" : "off");
    logPerformanceEvent (sample, "sync_change", {}, "beat_sync", lastBeatSync ? "on" : "off");
    logPerformanceEvent (sample, "parameter_change", {}, "transition_from", juce::String (lastTransitionFrom));
    logPerformanceEvent (sample, "parameter_change", {}, "transition_to", juce::String (lastTransitionTo));
    logPerformanceEvent (sample, "parameter_change", {}, "transition_curve", juce::String (lastTransitionCurve));
    static const char* const stemLogNames[4] = { "drums", "bass", "music", "vocals" };
    for (int stem = 0; stem < 4; ++stem)
    {
        const auto* name = stemLogNames[stem];
        lastMasterStemGain[(size_t) stem] = masterStemGainParams[(size_t) stem]->load (std::memory_order_relaxed);
        lastMasterStemMute[(size_t) stem] = masterStemMuteParams[(size_t) stem]->load (std::memory_order_relaxed) > 0.5f;
        lastMasterStemSolo[(size_t) stem] = masterStemSoloParams[(size_t) stem]->load (std::memory_order_relaxed) > 0.5f;
        logPerformanceEvent (sample, "parameter_change", {}, "master_stem_" + juce::String (name) + "_gain",
                             juce::String (lastMasterStemGain[(size_t) stem], 2));
        logPerformanceEvent (sample, "effect_toggle", {}, "master_stem_" + juce::String (name) + "_mute",
                             lastMasterStemMute[(size_t) stem] ? "on" : "off");
        logPerformanceEvent (sample, "effect_toggle", {}, "master_stem_" + juce::String (name) + "_solo",
                             lastMasterStemSolo[(size_t) stem] ? "on" : "off");
    }

    for (int i = 0; i < numDecks; ++i)
    {
        const auto deck = deckPrefix (i);
        auto& state = lastDeckPerformanceState[(size_t) i];
        state.play = getBoolParam (deck + "Play");
        state.keyLock = getBoolParam (deck + "KeyLock");
        state.liveKey = getBoolParam (deck + "LiveKey");
        state.deckSync = getBoolParam (deck + "Sync");
        state.bpm = getFloatParam (deck + "Bpm");
        state.volume = getFloatParam (deck + "Volume");
        state.fader = getFloatParam (deck + "Fader");
        state.pitch = getFloatParam (deck + "Pitch");
        state.beatOffset = getFloatParam (deck + "BeatOffset");
        state.downbeat = getFloatParam (deck + "Downbeat");
        state.low = getFloatParam (deck + "Low");
        state.mid = getFloatParam (deck + "Mid");
        state.high = getFloatParam (deck + "High");
        state.filter = getFloatParam (deck + "Filter");
        state.revMix = getFloatParam (deck + "RevMix");
        state.echoMix = getFloatParam (deck + "EchoMix");
        state.tempoInterpretation = (int) std::round (getFloatParam (deck + "TempoInterpretation"));
        state.syncMode = (int) std::round (getFloatParam (deck + "SyncMode"));

        const auto deckName = deckNameFor (i);
        if (channelIdForSlot (i) >= 0)
            setDeckOriginalMixPlayback (i, deckAt (i).isOriginalMixPlayback());
        const auto path = getDeckPath (i);
        if (path.isNotEmpty())
            logPerformanceEvent (sample, "track_loaded", deckName, "full_mix", juce::File (path).getFileName(), path, "Initial deck source");
        logPerformanceEvent (sample, state.play ? "play_start" : "play_stop", deckName, "play", state.play ? "on" : "off", path);
        logPerformanceEvent (sample, "parameter_change", deckName, "bpm", juce::String (state.bpm, 2));
        logPerformanceEvent (sample, "parameter_change", deckName, "volume", juce::String (state.volume, 2));
        logPerformanceEvent (sample, "parameter_change", deckName, "fader", juce::String (state.fader, 4));
        logPerformanceEvent (sample, "parameter_change", deckName, "pitch", juce::String (state.pitch, 2));
        logPerformanceEvent (sample, "parameter_change", deckName, "eq_low", juce::String (state.low, 2));
        logPerformanceEvent (sample, "parameter_change", deckName, "eq_mid", juce::String (state.mid, 2));
        logPerformanceEvent (sample, "parameter_change", deckName, "eq_high", juce::String (state.high, 2));
        logPerformanceEvent (sample, "parameter_change", deckName, "filter", juce::String (state.filter, 4));
        logPerformanceEvent (sample, "parameter_change", deckName, "reverb_mix", juce::String (state.revMix, 4));
        logPerformanceEvent (sample, "parameter_change", deckName, "echo_mix", juce::String (state.echoMix, 4));
        logPerformanceEvent (sample, "sync_change", deckName, "sync_mode", juce::String (state.syncMode));
        logPerformanceEvent (sample, "sync_change", deckName, "project_sync", state.deckSync ? "on" : "off");
    }
}

void MainPluginProcessor::updatePerformanceCaptureState (int64_t blockStartSample, const TransportSync::Snapshot& snapshot)
{
    if (! performanceRecorder.isActive())
        return;

    auto changedFloat = [] (float a, float b, float threshold) { return std::abs (a - b) > threshold; };

    const float crossfaderValue = getFloatParam ("crossfader");
    if (changedFloat (crossfaderValue, lastCrossfader, 0.002f))
    {
        lastCrossfader = crossfaderValue;
        logPerformanceEvent (blockStartSample, "parameter_change", {}, "crossfader", juce::String (crossfaderValue, 4));
    }

    auto logTransitionChoice = [&] (juce::StringRef name, int current, int& previous)
    {
        if (current == previous) return;
        previous = current;
        logPerformanceEvent (blockStartSample, "parameter_change", {}, name,
                             juce::String (current));
    };
    logTransitionChoice ("transition_from", (int) std::round (getFloatParam ("transitionFrom")), lastTransitionFrom);
    logTransitionChoice ("transition_to", (int) std::round (getFloatParam ("transitionTo")), lastTransitionTo);
    logTransitionChoice ("transition_curve", (int) std::round (getFloatParam ("transitionCurve")), lastTransitionCurve);
    static const char* const stemLogNames[4] = { "drums", "bass", "music", "vocals" };
    for (int stem = 0; stem < 4; ++stem)
    {
        const auto* name = stemLogNames[stem];
        const float gain = masterStemGainParams[(size_t) stem]->load (std::memory_order_relaxed);
        if (changedFloat (gain, lastMasterStemGain[(size_t) stem], 0.05f))
        {
            lastMasterStemGain[(size_t) stem] = gain;
            logPerformanceEvent (blockStartSample, "parameter_change", {},
                                 "master_stem_" + juce::String (name) + "_gain", juce::String (gain, 2));
        }
        const bool mute = masterStemMuteParams[(size_t) stem]->load (std::memory_order_relaxed) > 0.5f;
        const bool solo = masterStemSoloParams[(size_t) stem]->load (std::memory_order_relaxed) > 0.5f;
        if (mute != lastMasterStemMute[(size_t) stem])
        {
            lastMasterStemMute[(size_t) stem] = mute;
            logPerformanceEvent (blockStartSample, "effect_toggle", {},
                                 "master_stem_" + juce::String (name) + "_mute", mute ? "on" : "off");
        }
        if (solo != lastMasterStemSolo[(size_t) stem])
        {
            lastMasterStemSolo[(size_t) stem] = solo;
            logPerformanceEvent (blockStartSample, "effect_toggle", {},
                                 "master_stem_" + juce::String (name) + "_solo", solo ? "on" : "off");
        }
    }

    const float masterBpmValue = (float) snapshot.bpm;
    if (changedFloat (masterBpmValue, lastMasterBpm, 0.01f))
    {
        lastMasterBpm = masterBpmValue;
        logPerformanceEvent (blockStartSample, "parameter_change", {}, "master_bpm", juce::String (masterBpmValue, 2));
    }

    const float micGain = getFloatParam ("micGain");
    if (changedFloat (micGain, lastMicGain, 0.05f))
    {
        lastMicGain = micGain;
        logPerformanceEvent (blockStartSample, "parameter_change", {}, "mic_gain", juce::String (micGain, 2));
    }

    auto logMasterFloat = [&] (juce::StringRef parameter, float value,
                               float& previous, float threshold)
    {
        if (changedFloat (value, previous, threshold))
        {
            previous = value;
            logPerformanceEvent (blockStartSample, "parameter_change", {},
                                 parameter, juce::String (value, 4));
        }
    };
    logMasterFloat ("master_gain", getFloatParam ("master"),
                    lastMasterGain, 0.05f);
    logMasterFloat ("limiter_ceiling", getFloatParam ("limiterCeiling"),
                    lastLimiterCeiling, 0.05f);
    logMasterFloat ("master_fx_x", getFloatParam ("masterFxX"),
                    lastMasterFxX, 0.002f);
    logMasterFloat ("master_fx_y", getFloatParam ("masterFxY"),
                    lastMasterFxY, 0.002f);
    logMasterFloat ("smart_master_amount",
                    getFloatParam ("smartMasterAmount"),
                    lastSmartMasterAmount, 0.002f);

    const int smartMasterMode =
        (int) std::round (getFloatParam ("smartMasterMode"));
    if (smartMasterMode != lastSmartMasterMode)
    {
        lastSmartMasterMode = smartMasterMode;
        logPerformanceEvent (blockStartSample, "parameter_change", {},
                             "smart_master_mode",
                             juce::String (smartMasterMode));
    }
    const bool smartMasterOn = getBoolParam ("smartMasterOn");
    if (smartMasterOn != lastSmartMasterOn)
    {
        lastSmartMasterOn = smartMasterOn;
        logPerformanceEvent (blockStartSample, "effect_toggle", {},
                             "smart_master_on",
                             smartMasterOn ? "on" : "off");
    }

    const bool micMonitor = getBoolParam ("micMonitor");
    if (micMonitor != lastMicMonitor)
    {
        lastMicMonitor = micMonitor;
        logPerformanceEvent (blockStartSample, micMonitor ? "mic_start" : "mic_stop", {}, "mic_monitor", micMonitor ? "on" : "off");
    }

    const bool hostSync = getBoolParam ("hostSync");
    if (hostSync != lastHostSync)
    {
        lastHostSync = hostSync;
        logPerformanceEvent (blockStartSample, "sync_change", {}, "host_sync", hostSync ? "on" : "off");
    }

    const bool beatSync = getBoolParam ("beatSync");
    if (beatSync != lastBeatSync)
    {
        lastBeatSync = beatSync;
        logPerformanceEvent (blockStartSample, "sync_change", {}, "beat_sync", beatSync ? "on" : "off");
    }

    for (int i = 0; i < numDecks; ++i)
    {
        const auto& ids = deckIds[(size_t) i];   // pre-concatenated ids — no RT alloc
        auto& state = lastDeckPerformanceState[(size_t) i];
        const auto& deckName = ids.displayName;   // cached constant, no per-block alloc

        auto logFloat = [&] (juce::StringRef parameter, float value, float& previous, float threshold)
        {
            if (changedFloat (value, previous, threshold))
            {
                previous = value;
                logPerformanceEvent (blockStartSample, "parameter_change", deckName, parameter, juce::String (value, 4));
            }
        };

        const bool play = getBoolParam (ids.play);
        if (play != state.play)
        {
            state.play = play;
            // getDeckPath allocates — fetch it only when a play event actually fires,
            // not every block.
            logPerformanceEvent (blockStartSample, play ? "play_start" : "play_stop", deckName, "play", play ? "on" : "off", getDeckPath (i));
        }

        logFloat ("bpm", getFloatParam (ids.bpm), state.bpm, 0.01f);
        logFloat ("volume", getFloatParam (ids.volume), state.volume, 0.05f);
        logFloat ("fader", getFloatParam (ids.fader), state.fader, 0.002f);
        logFloat ("pitch", getFloatParam (ids.pitch), state.pitch, 0.01f);
        logFloat ("beat_offset", getFloatParam (ids.beatOffset), state.beatOffset, 0.01f);
        logFloat ("downbeat", getFloatParam (ids.downbeat), state.downbeat, 0.01f);
        logFloat ("eq_low", getFloatParam (ids.low), state.low, 0.05f);
        logFloat ("eq_mid", getFloatParam (ids.mid), state.mid, 0.05f);
        logFloat ("eq_high", getFloatParam (ids.high), state.high, 0.05f);
        logFloat ("filter", getFloatParam (ids.filter), state.filter, 0.002f);
        logFloat ("reverb_mix", getFloatParam (ids.revMix),
                  state.revMix, 0.002f);
        logFloat ("echo_mix", getFloatParam (ids.echoMix),
                  state.echoMix, 0.002f);

        const bool keyLock = getBoolParam (ids.keyLock);
        if (keyLock != state.keyLock)
        {
            state.keyLock = keyLock;
            logPerformanceEvent (blockStartSample, "effect_toggle", deckName, "key_lock", keyLock ? "on" : "off");
        }

        const bool liveKey = getBoolParam (ids.liveKey);
        if (liveKey != state.liveKey)
        {
            state.liveKey = liveKey;
            logPerformanceEvent (blockStartSample, "effect_toggle", deckName, "live_key", liveKey ? "on" : "off");
        }

        const bool deckSync = getBoolParam (ids.deckSync);
        if (deckSync != state.deckSync)
        {
            state.deckSync = deckSync;
            logPerformanceEvent (blockStartSample, "sync_change", deckName,
                                 "project_sync", deckSync ? "on" : "off");
        }

        const int tempoInterpretation = (int) std::round (getFloatParam (ids.tempoInterp));
        if (tempoInterpretation != state.tempoInterpretation)
        {
            state.tempoInterpretation = tempoInterpretation;
            logPerformanceEvent (blockStartSample, "sync_change", deckName, "tempo_interpretation", juce::String (tempoInterpretation));
        }

        const int syncMode = (int) std::round (getFloatParam (ids.syncMode));
        if (syncMode != state.syncMode)
        {
            state.syncMode = syncMode;
            logPerformanceEvent (blockStartSample, "sync_change", deckName, "sync_mode", juce::String (syncMode));
        }
    }
}

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return new MainPluginProcessor();
}

juce::ValueTree MainPluginProcessor::getMusicalSceneDefinition(int slot) const
{
    const auto scenes=apvts.state.getChildWithName("MUSICAL_SCENES");
    for(int i=0;i<scenes.getNumChildren();++i)
        if((int)scenes.getChild(i).getProperty("slot",-1)==slot)return scenes.getChild(i).createCopy();
    return {};
}

bool MainPluginProcessor::storeMusicalScene(int slot,const juce::String& name,
                                           const std::vector<SceneClip>& clips,double bpm)
{
    if(isMasterRecording()||!juce::isPositiveAndBelow(slot,numMusicalScenes)||!musicalScenes.canReplace(slot)
       ||clips.empty()||clips.size()>numDecks||!std::isfinite(bpm)||bpm<40||bpm>240)return false;
    std::uint32_t mask=0;
    for(const auto& clip:clips)
    {
        if(!juce::isPositiveAndBelow(clip.channelSlot,numDecks)||channelIdForSlot(clip.channelSlot)<0
           ||(mask&(1u<<(unsigned)clip.channelSlot))||!clip.file.existsAsFile()
           ||!std::isfinite(clip.sourceStartSeconds)||clip.sourceStartSeconds<0
           ||!std::isfinite(clip.lengthSeconds)||clip.lengthSeconds<0||clip.lengthSeconds>60
           ||!std::isfinite(clip.gain))return false;
        mask|=1u<<(unsigned)clip.channelSlot;
    }
    auto scenes=apvts.state.getChildWithName("MUSICAL_SCENES");
    if(!scenes.isValid()){scenes=juce::ValueTree("MUSICAL_SCENES");scenes.setProperty("version",1,nullptr);apvts.state.appendChild(scenes,nullptr);}
    for(int i=scenes.getNumChildren();--i>=0;)if((int)scenes.getChild(i).getProperty("slot",-1)==slot)scenes.removeChild(i,nullptr);
    juce::ValueTree scene("SCENE");scene.setProperty("slot",slot,nullptr);
    scene.setProperty("id",juce::Uuid().toString(),nullptr);scene.setProperty("name",name.trim().substring(0,64),nullptr);
    scene.setProperty("bpm",bpm,nullptr);scene.setProperty("renderMode","printed_rate_playback",nullptr);
    for(const auto& clip:clips)
    {
        juce::ValueTree item("CLIP");item.setProperty("channelSlot",clip.channelSlot,nullptr);
        item.setProperty("channelId",channelIdForSlot(clip.channelSlot),nullptr);
        item.setProperty("clipId",clip.clipId.isNotEmpty()?clip.clipId:juce::Uuid().toString(),nullptr);
        item.setProperty("mediaId",clip.mediaId,nullptr);item.setProperty("file",clip.file.getFullPathName(),nullptr);
        item.setProperty("sourceStartSeconds",clip.sourceStartSeconds,nullptr);item.setProperty("lengthSeconds",clip.lengthSeconds,nullptr);
        item.setProperty("loop",clip.loop,nullptr);item.setProperty("gain",juce::jlimit(0.f,2.f,clip.gain),nullptr);
        scene.appendChild(item,nullptr);
    }
    scenes.appendChild(scene,nullptr);prepareMusicalSceneAsync(slot);return true;
}

void MainPluginProcessor::prepareMusicalSceneAsync(int slot)
{
    if(!juce::isPositiveAndBelow(slot,numMusicalScenes)||!musicalScenes.canReplace(slot))return;
    auto definition=getMusicalSceneDefinition(slot);if(!definition.isValid())return;
    const auto generation=++musicalSceneGeneration[(size_t)slot];
    musicalScenes.setState(slot,SceneLaunchState::preparing);musicalSceneDetails[(size_t)slot]="Decoding phrase audio";
    const size_t available=128u*1024u*1024u-std::min<size_t>(128u*1024u*1024u,musicalScenes.residentBytesExcluding(slot));
    loadPool->addJob(std::function<juce::ThreadPoolJob::JobStatus()>([this,slot,generation,definition,available,alive=aliveFlag]() mutable
    {
        auto prepared=std::make_shared<stemdeck::MusicalSceneEngine::Prepared>();
        prepared->slot=slot;prepared->id=definition.getProperty("id").toString();prepared->name=definition.getProperty("name").toString();
        prepared->bpm=(double)definition.getProperty("bpm",120.0);
        juce::String failure;
        if(!std::isfinite(prepared->bpm)||prepared->bpm<40||prepared->bpm>240
           ||definition.getNumChildren()>numDecks)failure="Invalid scene tempo or channel count";
        juce::AudioFormatManager formats;formats.registerBasicFormats();
        for(int i=0;i<definition.getNumChildren()&&failure.isEmpty();++i)
        {
            if(!alive->load())return juce::ThreadPoolJob::jobHasFinished;
            auto item=definition.getChild(i);juce::File file(item.getProperty("file").toString());
            std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(file));
            if(!reader||reader->sampleRate<=0){failure="A scene source is missing or unreadable";break;}
            const double startSeconds=(double)item.getProperty("sourceStartSeconds",0.0);
            if(!std::isfinite(startSeconds)||startSeconds<0||startSeconds>(double)reader->lengthInSamples/reader->sampleRate)
            {failure="Invalid scene source range";break;}
            const auto start=(juce::int64)std::llround(startSeconds*reader->sampleRate);
            double seconds=(double)item.getProperty("lengthSeconds",0.0);
            if(seconds<=0)seconds=(double)(reader->lengthInSamples-start)/reader->sampleRate;
            if(!std::isfinite(seconds)||seconds<=0||seconds>60){failure="Scene phrases must be between zero and 60 seconds";break;}
            const auto length=(juce::int64)std::llround(seconds*reader->sampleRate);
            if(!std::isfinite(seconds)||seconds>60||start<0||length<2||start+length>reader->lengthInSamples
               ||prepared->bytes+(size_t)length*2*sizeof(float)>available)
            {failure="Scenes allow 60 seconds per phrase and 128 MiB total resident audio";break;}
            stemdeck::MusicalSceneEngine::Clip clip;
            clip.channelSlot=(int)item.getProperty("channelSlot",-1);clip.channelId=(juce::int64)item.getProperty("channelId",-1);
            if(!juce::isPositiveAndBelow(clip.channelSlot,numDecks)){failure="Invalid scene channel";break;}
            clip.clipId=item.getProperty("clipId").toString();clip.mediaId=AnalysisCache::hashFile(file);
            const auto expected=item.getProperty("mediaId").toString();
            if(expected.isNotEmpty()&&expected!=clip.mediaId){failure="Scene source changed; choose the new media explicitly";break;}
            item.setProperty("mediaId",clip.mediaId,nullptr);
            clip.path=file.getFullPathName();clip.sampleRate=reader->sampleRate;clip.loop=(bool)item.getProperty("loop",true);
            clip.gain=juce::jlimit(0.f,2.f,(float)item.getProperty("gain",1.f));clip.audio.setSize(2,(int)length);
            if(!std::isfinite(clip.gain)){failure="Invalid scene clip gain";break;}
            if(!reader->read(&clip.audio,0,(int)length,start,true,true)){failure="Scene audio decode failed";break;}
            prepared->mask|=1u<<(unsigned)clip.channelSlot;prepared->bytes+=(size_t)length*2*sizeof(float);
            prepared->clips.push_back(std::move(clip));
        }
        if(prepared->clips.empty()&&failure.isEmpty())failure="Scene has no clips";
        juce::MessageManager::callAsync([this,slot,generation,prepared,definition,failure,alive]
        {
            if(!alive->load()||musicalSceneGeneration[(size_t)slot]!=generation)return;
            if(failure.isNotEmpty()){musicalScenes.setState(slot,SceneLaunchState::failed);musicalSceneDetails[(size_t)slot]=failure;return;}
            if(prepared->bytes+musicalScenes.residentBytesExcluding(slot)>128u*1024u*1024u
               ||!musicalScenes.publish(slot,prepared))
            {musicalScenes.setState(slot,SceneLaunchState::failed);musicalSceneDetails[(size_t)slot]="Scene memory busy; prepare again";return;}
            const auto scenes=apvts.state.getChildWithName("MUSICAL_SCENES");
            for(int i=0;i<scenes.getNumChildren();++i)if((int)scenes.getChild(i).getProperty("slot",-1)==slot)
            {
                auto scene=scenes.getChild(i);
                for(int c=0;c<scene.getNumChildren()&&c<definition.getNumChildren();++c)
                    scene.getChild(c).setProperty("mediaId",definition.getChild(c).getProperty("mediaId"),nullptr);
            }
            musicalSceneDetails[(size_t)slot]="Prepared - tempo changes repitch this printed phrase";
        });
        return juce::ThreadPoolJob::jobHasFinished;
    }));
}

bool MainPluginProcessor::queueMusicalScene(int slot,int quantum)
{
    const auto s=musicalScenes.getState(slot);
    if(s!=SceneLaunchState::prepared&&s!=SceneLaunchState::cancelled)return false;
    const auto* prepared=musicalScenes.prepared(slot);if(!prepared)return false;
    for(const auto& clip:prepared->clips)
        if(channelIdForSlot(clip.channelSlot)!=clip.channelId)return false;
    stopArrangement();
    stemdeck::events::Scope scope;scope.kind=stemdeck::events::ScopeKind::master;
    eventDispatcher->dispatchParam(scope,stemdeck::events::ParamId::musicalSceneQueue,juce::jlimit(1,32,quantum),
                                  stemdeck::events::GestureFlag::none,(std::uint32_t)slot,(std::uint64_t)prepared->id.hashCode64());
    logPerformanceEvent(recordingSampleCounter.load(),"scene_queue",{},"slot",juce::String(slot),{},prepared->id);
    return musicalScenes.getState(slot)==SceneLaunchState::queued;
}
void MainPluginProcessor::cancelMusicalScene(int slot)
{
    if(!juce::isPositiveAndBelow(slot,numMusicalScenes))return;
    if(musicalScenes.getState(slot)==SceneLaunchState::preparing)
    {
        ++musicalSceneGeneration[(size_t)slot];musicalScenes.publish(slot,{});
        musicalScenes.setState(slot,SceneLaunchState::cancelled);musicalSceneDetails[(size_t)slot]="Preparation cancelled";
    }
    stemdeck::events::Scope scope;scope.kind=stemdeck::events::ScopeKind::master;
    eventDispatcher->dispatchParam(scope,stemdeck::events::ParamId::musicalSceneCancel,1,stemdeck::events::GestureFlag::none,(std::uint32_t)slot);
}
void MainPluginProcessor::stopMusicalScenes()
{
    stemdeck::events::Scope scope;scope.kind=stemdeck::events::ScopeKind::master;
    eventDispatcher->dispatchParam(scope,stemdeck::events::ParamId::musicalSceneCancel,1,stemdeck::events::GestureFlag::none,numMusicalScenes);
}
MainPluginProcessor::MusicalSceneState MainPluginProcessor::getMusicalSceneState(int slot) const
{
    MusicalSceneState result;if(!juce::isPositiveAndBelow(slot,numMusicalScenes))return result;
    const auto scene=getMusicalSceneDefinition(slot);result.state=musicalScenes.getState(slot);
    result.name=scene.getProperty("name").toString();result.clipCount=scene.getNumChildren();
    result.detail=musicalSceneDetails[(size_t)slot];result.launchSample=musicalScenes.launchSample(slot);return result;
}
void MainPluginProcessor::serviceSceneLaunches()
{
    musicalScenes.collectRetired();
    stemdeck::MusicalSceneEngine::Launch launch;
    while(musicalScenes.popLaunch(launch))
    {
        capturedSceneLaunches.push_back(launch);
        logPerformanceEvent(launch.atSample,"scene_launch",{},"slot",juce::String(launch.slot),{},
                            "beat="+juce::String(launch.beat,9));
    }
}
