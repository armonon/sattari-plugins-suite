#include "MainPluginProcessor.h"
#include "KeyboardShortcutManager.h"

#include <cmath>
#include <iostream>
#include <limits>
#include <vector>

namespace
{
int failures = 0;

void check (bool ok, const juce::String& description)
{
    std::cout << (ok ? "  ok   " : "  FAIL ") << description << '\n';
    if (! ok)
        ++failures;
}
}

int main()
{
    juce::ScopedJuceInitialiser_GUI initialiseJuce;
    constexpr double sampleRate = 48000.0;
    constexpr int blockSize = 256;

    std::cout << "Channel identity and live-input routing contract\n";
    {
        auto body = std::make_unique<InputBody>();
        auto* input = body.get();
        Channel channel (99, std::move (body));
        channel.prepare (sampleRate, blockSize, 2);
        check (!input->isMonitorEnabled(), "new inputs never auto-monitor");
        juce::AudioBuffer<float> device (8, blockSize), output (2, blockSize);
        device.clear(); output.clear(); device.setSample (7, 0, 0.25f);
        BlockContext context; context.numSamples = blockSize; context.inputAudio = &device;
        input->setSourceChannel (7); input->setMonitorEnabled (true);
        channel.setCompensationSamples (512);
        input->setLowLatency (true);
        channel.processBlock (output, context);
        check (std::abs (output.getSample (0, 0) - 0.25f) < 0.0001f,
               "input 8 low-latency path bypasses 512-sample channel compensation");
        input->setSourceChannel (8); output.clear(); channel.processBlock (output, context);
        check (output.getMagnitude (0, blockSize) == 0.0f && !input->isConnected(),
               "missing hardware channel is silent, never substituted");
        check (!input->isMonitorEnabled(), "missing hardware channel disables monitoring");
        input->setSourceChannel (7); output.clear(); channel.processBlock (output, context);
        check (input->isConnected() && output.getMagnitude (0, blockSize) == 0.0f,
               "reconnected source meters without automatically opening speakers");
        input->setRecordArmed (false);
        check (!input->isRecordArmed(), "record arm is independent of connectivity");
        input->setMonitorEnabled (true);
        input->setInputGain (std::numeric_limits<float>::quiet_NaN());
        input->setLowDb (std::numeric_limits<float>::infinity());
        input->setFilter (std::numeric_limits<float>::quiet_NaN());
        device.setSample (7, 1, std::numeric_limits<float>::quiet_NaN());
        device.setSample (7, 2, std::numeric_limits<float>::infinity());
        output.clear();
        channel.processBlock (output, context);
        bool finite = std::isfinite (input->getInputPeak());
        for (int sample = 0; sample < blockSize; ++sample)
            finite = finite && std::isfinite (output.getSample (0, sample));
        check (finite && std::abs (output.getSample (0, 0) - 0.25f) < 0.0001f,
               "invalid input settings and device samples cannot poison vocal monitoring");
        device.setSample (7, 1, 0.0f); device.setSample (7, 2, 0.0f);
        output.clear(); channel.processBlock (output, context);
        check (std::abs (output.getSample (0, 0) - 0.25f) < 0.0001f,
               "healthy input remains audible on the block after invalid device samples");
    }

    // Exercise the actual processor bus mapping, not just InputBody's copy.
    {
        MainPluginProcessor multi;
        multi.setPlayConfigDetails (8, 2, sampleRate, blockSize);
        multi.prepareToPlay (sampleRate, blockSize);
        const int channel = multi.addChannel (ChannelType::input);
        multi.setInputSourceDispatched (channel, 7);
        multi.setInputMonitorDispatched (channel, true);
        juce::AudioBuffer<float> device (8, blockSize); device.clear();
        for (int n = 0; n < blockSize; ++n)
            device.setSample (7, n, 0.05f * std::sin ((float) n * 0.13f));
        juce::MidiBuffer midi;
        multi.processBlock (device, midi);
        check (multi.getTotalNumInputChannels() == 8 && device.getMagnitude (0, 0, blockSize) > 0.02f,
               "eight-channel processor input reaches the stereo master from selected channel 8");
    }
    {
        MainPluginProcessor monoProcessor;
        monoProcessor.setPlayConfigDetails (1, 2, sampleRate, blockSize);
        monoProcessor.prepareToPlay (sampleRate, blockSize);
        auto* monitor = monoProcessor.parameters().getParameter ("micMonitor");
        monitor->setValueNotifyingHost (1.0f);
        juce::AudioBuffer<float> monoDevice (2, blockSize);
        juce::MidiBuffer monoMidi;
        auto fillInput = [&]
        {
            for (int i = 0; i < blockSize; ++i)
            {
                monoDevice.setSample (0, i, 0.05f);
                monoDevice.setSample (1, i, -0.7f); // output-only storage is NOT input
            }
        };
        fillInput();
        monoProcessor.processBlock (monoDevice, monoMidi);
        bool equalSides = true;
        for (int i = 0; i < blockSize; ++i)
            equalSides = equalSides && std::abs (monoDevice.getSample (0, i)
                                                - monoDevice.getSample (1, i)) < 1.0e-6f;
        check (equalSides && monoDevice.getMagnitude (0, 0, blockSize) > 0.01f,
               "mono hardware input duplicates only the real input to stereo output");

        monitor->setValueNotifyingHost (0.0f);
        const auto takeDir = juce::File::getSpecialLocation (juce::File::tempDirectory)
            .getNonexistentChildFile ("stemdeck-monitor-off", {}, false);
        check (takeDir.createDirectory(), "monitor-off recording directory created");
        check (monoProcessor.beginMasterRecording (takeDir.getChildFile ("take.wav")),
               "legacy monitor-off recording starts");
        const auto micFile = monoProcessor.getMicRecordingTarget();
        fillInput();
        monoMidi.clear();
        monoProcessor.processBlock (monoDevice, monoMidi);
        // The master limiter looks ahead: the first `latency` output samples are the
        // previous (monitored) block still leaving. This block's input starts after them.
        const int monoLatency = monoProcessor.getLatencySamples();
        check (monoLatency < blockSize, "the block is longer than the master latency");
        check (monoDevice.getMagnitude (0, monoLatency, blockSize - monoLatency) < 1.0e-6f
                   && monoDevice.getMagnitude (1, monoLatency, blockSize - monoLatency) < 1.0e-6f,
               "starting recording does not enable legacy microphone monitoring");
        monoProcessor.stopMasterRecording();
        juce::AudioFormatManager formats;
        formats.registerBasicFormats();
        const auto reader = std::unique_ptr<juce::AudioFormatReader> (formats.createReaderFor (micFile));
        juce::AudioBuffer<float> raw (1, blockSize);
        raw.clear();
        const bool read = reader != nullptr && reader->read (&raw, 0, blockSize, 0, true, false);
        check (read && raw.getMagnitude (0, blockSize) > 0.049f,
               "monitor-off still preserves the raw microphone safety take");
        takeDir.deleteRecursively();
    }

    const auto shortcutFile = juce::File::getSpecialLocation (juce::File::tempDirectory)
        .getNonexistentChildFile ("stemdeck-shortcut-contract", ".json", false);
    {
        stemdeck::KeyboardShortcutManager shortcuts (
            stemdeck::KeyboardShortcutManager::stemDeckDefaults(), shortcutFile);
        using Scope = stemdeck::KeyboardShortcutManager::Scope;
        const juce::KeyPress bKey ('B');
        check (shortcuts.commandFor (bKey, Scope::perform) == 13,
               "global shortcut dispatches on the Perform surface");
        check (shortcuts.commandFor (bKey, Scope::replay) == 53,
               "Replay shortcut overrides the same global key contextually");

        const juce::KeyPress custom ('X', juce::ModifierKeys(), 'x');
        check (shortcuts.assign (34, custom, false),
               "a live command accepts a custom shortcut");
        check (shortcuts.conflictFor (35, custom) == 34
                   && ! shortcuts.assign (35, custom, false),
               "same-scope conflicts are detected before replacement");
        check (shortcuts.assign (35, custom, true)
                   && ! shortcuts.keyFor (34).isValid(),
               "confirmed replacement unassigns the previous action");
    }
    {
        stemdeck::KeyboardShortcutManager restored (
            stemdeck::KeyboardShortcutManager::stemDeckDefaults(), shortcutFile);
        check (restored.keyFor (35).getKeyCode() == 'X'
                   && ! restored.keyFor (34).isValid(),
               "custom and removed shortcuts persist across launches");
        restored.resetAll();
        check (restored.keyFor (34).getKeyCode() == juce::KeyPress::spaceKey,
               "all defaults can be restored without touching a project");
    }
    shortcutFile.deleteFile();

    MainPluginProcessor processor;
    // A host normally negotiates this before prepareToPlay. The synthetic contract
    // must do the same or the processor quite correctly sees no device input.
    processor.setPlayConfigDetails (2, 2, sampleRate, blockSize);
    processor.prepareToPlay (sampleRate, blockSize);

    // Future channel banks are intentionally host-visible before a channel owns
    // them.  They must remain independent: every unused slot has the sentinel
    // channel id -1, which previously caused a write to Deck F to echo into the
    // first unused bank (Deck E) through the event dispatcher.
    auto* unusedE = processor.parameters().getParameter ("deckEVolume");
    auto* unusedF = processor.parameters().getParameter ("deckFVolume");
    check (unusedE != nullptr && unusedF != nullptr,
           "future channel parameter banks are host-visible");
    if (unusedE != nullptr && unusedF != nullptr)
    {
        unusedE->setValueNotifyingHost (unusedE->convertTo0to1 (-12.0f));
        unusedF->setValueNotifyingHost (unusedF->convertTo0to1 (6.0f));
        check (std::abs (processor.parameters().getRawParameterValue ("deckEVolume")->load()
                         - (-12.0f)) < 0.01f
                   && std::abs (processor.parameters().getRawParameterValue ("deckFVolume")->load()
                                - 6.0f) < 0.01f,
               "automation in unused channel banks cannot cross-route");
    }

    const int inputIndex = processor.addChannel (ChannelType::input);
    check (inputIndex >= 0, "a typed live-input channel can be added");
    check (processor.getChannelId (inputIndex) == 4,
           "the first dynamic channel receives the next permanent ID");
    check (processor.getChannelSlot (inputIndex) == 4,
           "the first dynamic channel owns the first free parameter/FX slot");

    processor.setInputMonitorDispatched (inputIndex, true);
    juce::AudioBuffer<float> audio (2, blockSize);
    for (int sample = 0; sample < blockSize; ++sample)
    {
        const auto value = (float) (0.05 * std::sin (
            juce::MathConstants<double>::twoPi * 997.0
            * (double) sample / sampleRate));
        audio.setSample (0, sample, value);
        audio.setSample (1, sample, value);
    }
    juce::MidiBuffer midi;
    processor.processBlock (audio, midi);
    const float monitoredPeak = juce::jmax (
        audio.getMagnitude (0, 0, blockSize),
        audio.getMagnitude (1, 0, blockSize));
    std::cout << "  ..   monitored peak " << monitoredPeak << '\n';
    check (monitoredPeak > 0.035f && monitoredPeak < 0.075f,
           "typed input reaches the monitor exactly once (no legacy-mic doubling)");

    processor.setInputMonitorDispatched (inputIndex, false);
    for (int sample = 0; sample < blockSize; ++sample)
    {
        const auto value = (float) (0.05 * std::sin (
            juce::MathConstants<double>::twoPi * 997.0
            * (double) (sample + blockSize) / sampleRate));
        audio.setSample (0, sample, value);
        audio.setSample (1, sample, value);
    }
    midi.clear();
    processor.processBlock (audio, midi);
    // Skip the previous, monitored block still leaving the limiter's lookahead.
    const int latency = processor.getLatencySamples();
    check (latency < blockSize, "the block is longer than the master latency");
    check (audio.getMagnitude (0, latency, blockSize - latency) < 1.0e-6f
               && audio.getMagnitude (1, latency, blockSize - latency) < 1.0e-6f,
           "monitor-off silences only the live mix path");
    const float monitorOffActivity =
        processor.getChannelActivity (inputIndex);
    std::cout << "  ..   monitor-off activity "
              << monitorOffActivity << '\n';
    check (monitorOffActivity > 0.035f,
           "monitor-off input still runs through capture and metering");

    // Perform-dock state is host-visible and round-trippable: arbitrary endpoints
    // plus four real pre-master stem buses (0/100/300 gain, mute, solo).
    auto* transitionFrom = processor.parameters().getParameter ("transitionFrom");
    auto* transitionTo = processor.parameters().getParameter ("transitionTo");
    auto* vocalGain = processor.parameters().getParameter ("masterStemVocalsGain");
    auto* vocalSolo = processor.parameters().getParameter ("masterStemVocalsSolo");
    check (transitionFrom != nullptr && transitionTo != nullptr
               && vocalGain != nullptr && vocalSolo != nullptr,
           "transition and master-stem controls are host-visible parameters");
    auto* deckGain = processor.parameters().getParameter ("deckAVolume");
    auto* deckLow = processor.parameters().getParameter ("deckALow");
    check (deckGain != nullptr && deckLow != nullptr,
           "track gain and EQ remain host-visible parameters");
    if (deckGain != nullptr && deckLow != nullptr && vocalGain != nullptr)
    {
        check (std::abs (deckGain->convertTo0to1 (0.0f) - 0.5f) < 0.002f
                   && std::abs (deckLow->convertTo0to1 (0.0f) - 0.5f) < 0.002f,
               "100% unity is physically centred for track gain and EQ");
        check (std::abs (vocalGain->getNormalisableRange().end - 300.0f) < 0.01f
                   && std::abs (vocalGain->convertTo0to1 (100.0f) - 0.5f) < 0.002f,
               "stem gain spans 0..300% with 100% physically centred");
    }
    if (transitionFrom != nullptr && transitionTo != nullptr
        && vocalGain != nullptr && vocalSolo != nullptr)
    {
        transitionFrom->setValueNotifyingHost (transitionFrom->convertTo0to1 (2.0f));
        transitionTo->setValueNotifyingHost (transitionTo->convertTo0to1 (0.0f));
        vocalGain->setValueNotifyingHost (vocalGain->convertTo0to1 (137.0f));
        vocalSolo->setValueNotifyingHost (1.0f);
    }

    check (processor.removeChannel (1), "a channel can be removed from the middle");
    const int instrumentIndex = processor.addChannel (ChannelType::midiInstrument);
    check (instrumentIndex >= 0, "an instrument channel can be added after removal");
    check (processor.getChannelId (instrumentIndex) == 5,
           "removed channel IDs are never reused");
    check (processor.getChannelSlot (instrumentIndex) == 1,
           "a free processing slot is reused without colliding with another channel");

    std::vector<ChannelID> ids;
    std::vector<int> slots;
    for (int i = 0; i < processor.getNumChannels(); ++i)
    {
        ids.push_back (processor.getChannelId (i));
        slots.push_back (processor.getChannelSlot (i));
    }

    // A source editor is part of the saved performance workspace. Its identity
    // and last-open mini-workflow must survive list reordering and project reload.
    int persistedInputIndex = -1;
    for (int i = 0; i < processor.getNumChannels(); ++i)
        if (processor.getChannelId (i) == 4)
            persistedInputIndex = i;
    check (persistedInputIndex >= 0, "the live input keeps its permanent identity after reordering");
    if (persistedInputIndex >= 0)
    {
        processor.setChannelName (persistedInputIndex, "Lead Vocal");
        processor.setChannelEditorPage (persistedInputIndex, 2);
        processor.setInputGainDispatched (persistedInputIndex, 0.5f);
        processor.setInputSourceDispatched (persistedInputIndex, 1);
        processor.setInputArmedDispatched (persistedInputIndex, false);
        processor.setInputLowLatencyDispatched (persistedInputIndex, true);
        processor.setInputMonitorDispatched (persistedInputIndex, true);
    }

    // Persist a deliberately unsafe live state. Loading a project/preset must keep
    // its routing and media while requiring a fresh gesture before sound starts.
    if (auto* play = processor.parameters().getParameter ("deckAPlay"))
        play->setValueNotifyingHost (1.0f);
    if (auto* monitor = processor.parameters().getParameter ("micMonitor"))
        monitor->setValueNotifyingHost (1.0f);

    juce::MemoryBlock state;
    processor.getStateInformation (state);
    MainPluginProcessor restored;
    restored.setStateInformation (state.getData(), (int) state.getSize());
    check (restored.parameters().getRawParameterValue ("deckAPlay")->load() < 0.5f,
           "state restore never auto-starts a saved deck transport");
    check (restored.parameters().getRawParameterValue ("micMonitor")->load() < 0.5f,
           "state restore never auto-enables microphone monitoring");
    check (std::abs (restored.parameters().getRawParameterValue ("transitionFrom")->load() - 2.0f) < 0.01f
               && std::abs (restored.parameters().getRawParameterValue ("transitionTo")->load()) < 0.01f,
           "state restore preserves arbitrary transition endpoints");
    check (std::abs (restored.parameters().getRawParameterValue ("masterStemVocalsGain")->load() - 137.0f) < 0.01f
               && restored.parameters().getRawParameterValue ("masterStemVocalsSolo")->load() > 0.5f,
           "state restore preserves master-stem gain and solo intent");
    check (restored.getNumChannels() == processor.getNumChannels(),
           "state restore preserves the dynamic channel count");
    for (int i = 0; i < restored.getNumChannels(); ++i)
        if (auto* input = dynamic_cast<InputBody*> (restored.getChannelBody (i)))
            check (std::abs (input->getInputGain() - 0.5f) < 0.001f
                   && input->getSourceChannel() == 1 && !input->isRecordArmed()
                   && input->bypassChannelLatency() && !input->isMonitorEnabled(),
                   "input settings survive reopen with monitoring forcibly off");
    for (int i = 0; i < restored.getNumChannels(); ++i)
    {
        check (restored.getChannelId (i) == ids[(size_t) i],
               "state restore preserves permanent channel ID " + juce::String (ids[(size_t) i]));
        check (restored.getChannelSlot (i) == slots[(size_t) i],
               "state restore preserves processing slot " + juce::String (slots[(size_t) i]));
    }
    int restoredInputIndex = -1;
    for (int i = 0; i < restored.getNumChannels(); ++i)
        if (restored.getChannelId (i) == 4)
            restoredInputIndex = i;
    check (restoredInputIndex >= 0
               && restored.getChannelName (restoredInputIndex) == "Lead Vocal"
               && restored.getChannelEditorPage (restoredInputIndex) == 2,
           "state restore preserves source identity and its last-open editor tab");

    const int next = restored.addChannel (ChannelType::input);
    check (next >= 0 && restored.getChannelId (next) == 6,
           "ID allocation continues monotonically after state restore");
    const int samplerIndex=restored.addChannel(ChannelType::sampler);
    auto* sampler=samplerIndex>=0?dynamic_cast<SamplerBody*>(restored.getChannelBody(samplerIndex)):nullptr;
    check(sampler!=nullptr&&restored.getChannelType(samplerIndex)==ChannelType::sampler,
          "sampler channel has its own implemented render body");
    if(sampler)
    {
        sampler->prepare(sampleRate,blockSize,2);
        auto sample=std::make_shared<DeckPlayer::LoadedAudio>();sample->sourceSampleRate=sampleRate;sample->audio.setSize(2,2048);
        for(int c=0;c<2;++c)for(int s=0;s<2048;++s)sample->audio.setSample(c,s,.2f);
        check(sampler->setLoadedAudio(sample),"sampler accepts immutable bounded resident source audio");
        juce::AudioBuffer<float> rendered(2,blockSize);rendered.clear();juce::MidiBuffer notes;
        notes.addEvent(juce::MidiMessage::noteOn(1,60,(juce::uint8)100),0);
        BlockContext context;context.numSamples=blockSize;context.midi=&notes;sampler->processInto(rendered,context);
        check(rendered.getMagnitude(0,blockSize)>.001f,"sampler note events produce actual source audio");
    }
    check(restored.addChannel(ChannelType::pluginHost)<0,
          "unsupported plugin-host channel still fails explicitly");

    // Editable lane volume is evaluated by the audio schedule itself, not a UI
    // timer. A 0→1 ramp must be audible within one render block.
    auto rampSource =
        std::make_shared<juce::AudioBuffer<float>> (2, 128);
    for (int ch = 0; ch < 2; ++ch)
        for (int sample = 0; sample < 128; ++sample)
            rampSource->setSample (ch, sample, 1.0f);
    ArrangementPlayer::Clip rampClip;
    rampClip.audio = rampSource;
    rampClip.sourceSampleRate = 128.0;
    rampClip.timelineLengthSamples = 127;
    rampClip.gainAutomation = { { 0, 0.0f }, { 126, 1.0f } };
    auto schedule = std::make_shared<ArrangementPlayer::Schedule>();
    schedule->push_back (std::move (rampClip));
    ArrangementPlayer arrangement;
    arrangement.prepare (128.0, 128);
    arrangement.setSchedule (schedule);
    auto masterAutomation =
        std::make_shared<ArrangementPlayer::MasterAutomation>();
    masterAutomation->gainDb = { { 0, -12.0f }, { 126, 0.0f } };
    masterAutomation->smartOn = { { 0, 0.0f }, { 64, 1.0f } };
    arrangement.setMasterAutomation (masterAutomation);
    arrangement.start();
    juce::AudioBuffer<float> rampOut (2, 127);
    rampOut.clear();
    arrangement.process (rampOut);
    check (rampOut.getSample (0, 10) < 0.15f
               && rampOut.getSample (0, 110) > 0.80f,
           "arrangement volume automation changes audio sample-accurately");
    const auto masterAtStart = arrangement.getCurrentMasterState();
    check (masterAtStart.has (ArrangementPlayer::MasterState::gainPresent)
               && std::abs (masterAtStart.gainDb + 12.0f) < 0.001f,
           "arrangement publishes captured master gain automation");
    check (masterAtStart.has (ArrangementPlayer::MasterState::smartOnPresent)
               && masterAtStart.smartOn < 0.5f,
           "arrangement uses stepped state for captured master toggles");

    arrangement.setPositionSeconds (0.5);   // sample 64 at 128 Hz
    arrangement.start();
    juce::AudioBuffer<float> laterOut (2, 1);
    laterOut.clear();
    arrangement.process (laterOut);
    const auto masterLater = arrangement.getCurrentMasterState();
    check (masterLater.gainDb > -6.1f && masterLater.gainDb < -5.8f,
           "captured master gain interpolates at arrangement sample time");
    check (masterLater.smartOn > 0.5f,
           "captured master toggle changes exactly at its event sample");

    // Lane mixer gain is a separate atomic layer over immutable clip/automation
    // data, so mute/solo/fader moves take effect during playback without rebuilding
    // a long disk-backed schedule.
    ArrangementPlayer::Clip liveGainClip;
    liveGainClip.audio = rampSource;
    liveGainClip.sourceSampleRate = 128.0;
    liveGainClip.timelineLengthSamples = 127;
    liveGainClip.lane = 3;
    auto liveGainSchedule = std::make_shared<ArrangementPlayer::Schedule>();
    liveGainSchedule->push_back (std::move (liveGainClip));
    ArrangementPlayer liveGainArrangement;
    liveGainArrangement.prepare (128.0, 16);
    liveGainArrangement.setSchedule (liveGainSchedule);
    liveGainArrangement.setLaneGain (3, 0.25f);
    liveGainArrangement.start();
    juce::AudioBuffer<float> liveGainOut (2, 16);
    liveGainOut.clear();
    liveGainArrangement.process (liveGainOut);
    check (std::abs (liveGainOut.getSample (0, 8) - 0.25f) < 0.001f,
           "arrangement lane fader changes audio without rebuilding the schedule");
    liveGainArrangement.setLaneGain (3, 0.0f);
    liveGainOut.clear();
    liveGainArrangement.process (liveGainOut);
    check (liveGainOut.getMagnitude (0, 16) < 1.0e-6f,
           "arrangement lane mute takes effect on the next block");

    // A loop boundary may land anywhere inside the host buffer. Playback must
    // fill the remainder from loopStart immediately; wrapping only after the
    // block leaks audio beyond loopEnd and makes short arranger loops stumble.
    auto loopSource =
        std::make_shared<juce::AudioBuffer<float>> (2, 16);
    for (int ch = 0; ch < 2; ++ch)
        for (int sample = 0; sample < 16; ++sample)
            loopSource->setSample (ch, sample, (float) sample / 10.0f);
    ArrangementPlayer::Clip loopClip;
    loopClip.audio = loopSource;
    loopClip.sourceSampleRate = 100.0;
    loopClip.timelineLengthSamples = 15;
    auto loopSchedule =
        std::make_shared<ArrangementPlayer::Schedule>();
    loopSchedule->push_back (std::move (loopClip));
    ArrangementPlayer loopingArrangement;
    loopingArrangement.prepare (100.0, 7);
    loopingArrangement.setSchedule (loopSchedule);
    loopingArrangement.setPositionSeconds (0.03); // sample 3
    loopingArrangement.setLoop (0.02, 0.05, true); // samples [2, 5)
    loopingArrangement.start();
    juce::AudioBuffer<float> loopOut (2, 7);
    loopOut.clear();
    loopingArrangement.process (loopOut);
    const std::array<float, 7> expectedLoop {
        0.3f, 0.4f, 0.2f, 0.3f, 0.4f, 0.2f, 0.3f
    };
    bool loopExact = true;
    for (int sample = 0; sample < loopOut.getNumSamples(); ++sample)
        loopExact = loopExact
                 && std::abs (loopOut.getSample (0, sample)
                              - expectedLoop[(size_t) sample]) < 1.0e-5f;
    check (loopExact,
           "arrangement loops wrap sample-accurately inside a host block");
    check (loopingArrangement.getPositionSamples() == 4,
           "arrangement loop playhead preserves the post-wrap remainder");

    // Printed/live echo must not be cut off at a region's source out-point.
    // At 100 Hz DeckFX's echo tap is 30 samples, safely beyond this one-sample
    // source region and therefore only audible if the explicit tail is rendered.
    auto tailSource =
        std::make_shared<juce::AudioBuffer<float>> (2, 4);
    tailSource->clear();
    tailSource->setSample (0, 0, 1.0f);
    tailSource->setSample (1, 0, 1.0f);
    ArrangementPlayer::Clip tailClip;
    tailClip.audio = tailSource;
    tailClip.sourceSampleRate = 100.0;
    tailClip.timelineLengthSamples = 1;
    tailClip.effectTailSamples = 40;
    tailClip.echoAutomation = { { 0, 1.0f } };
    tailClip.dspEnabled = true;
    auto tailSchedule =
        std::make_shared<ArrangementPlayer::Schedule>();
    tailSchedule->push_back (std::move (tailClip));
    ArrangementPlayer tailArrangement;
    tailArrangement.prepare (100.0, 41);
    tailArrangement.setSchedule (tailSchedule);
    tailArrangement.start();
    juce::AudioBuffer<float> tailOut (2, 41);
    tailOut.clear();
    tailArrangement.process (tailOut);
    check (std::abs (tailArrangement.getLengthSeconds() - 0.41) < 1.0e-6,
           "arrangement duration includes captured clip-effect tails");
    check (tailOut.getMagnitude (0, 2, 39) > 0.2f,
           "captured echo decays after the source region instead of being cut off");

    auto filterSource =
        std::make_shared<juce::AudioBuffer<float>> (2, 512);
    for (int ch = 0; ch < 2; ++ch)
        for (int sample = 0; sample < 512; ++sample)
            filterSource->setSample (
                ch, sample, (sample & 1) == 0 ? 1.0f : -1.0f);
    ArrangementPlayer::Clip filterClip;
    filterClip.audio = filterSource;
    filterClip.sourceSampleRate = 48000.0;
    filterClip.timelineLengthSamples = 511;
    filterClip.filterAutomation = { { 0, 1.0f } };
    filterClip.dspEnabled = true;
    auto filterSchedule =
        std::make_shared<ArrangementPlayer::Schedule>();
    filterSchedule->push_back (std::move (filterClip));
    ArrangementPlayer filteredArrangement;
    filteredArrangement.prepare (48000.0, 512);
    filteredArrangement.setSchedule (filterSchedule);
    filteredArrangement.start();
    juce::AudioBuffer<float> filteredOut (2, 511);
    filteredOut.clear();
    filteredArrangement.process (filteredOut);
    check (filteredOut.getRMSLevel (0, 128, 300) < 0.15f,
           "captured filter automation uses the realtime deck DSP in arrangement playback");

    MainPluginProcessor packageSource;
    const juce::String oldPath ("/old-machine/Music/source.wav");
    const juce::String movedPath (
        "/moved-session/Media/source.wav");
    packageSource.parameters().state.setProperty (
        "deckAFile", oldPath, nullptr);
    juce::MemoryBlock packageState;
    packageSource.getStateInformation (packageState);
    juce::StringPairArray packageMap;
    packageMap.set (oldPath, movedPath);
    check (packageSource.remapStateMediaPaths (
               packageState, packageMap),
           "portable package rewrites opaque processor media state");
    MainPluginProcessor packageRestored;
    packageRestored.setStateInformation (
        packageState.getData(), (int) packageState.getSize());
    check (packageRestored.parameters().state
               .getProperty ("deckAFile").toString() == movedPath,
           "moved package resolves its mapped media path");

    processor.releaseResources();
    restored.releaseResources();
    std::cout << (failures == 0 ? "CHANNEL_IDENTITY_OK\n" : "CHANNEL_IDENTITY_FAILED\n");
    return failures == 0 ? 0 : 1;
}
