#pragma once

// Exercise the real MainPluginProcessor mutator, binary intent format and replay
// applier. Synthetic PCM makes missing Original/Stems events audibly different.
static void checkOriginalModeReplay (const juce::File& directory)
{
    using namespace stemdeck::events;
    constexpr int block = 128;
    // Processor mute controls use 0..3; DeckPlayer PCM lanes include Full at 0.
    constexpr int vocalControl = DeckPlayer::vocalsStem - DeckPlayer::drumsStem;
    constexpr double rate = 48000.0;
    const auto install = [=] (MainPluginProcessor& processor)
    {
        processor.prepareToPlay (rate, block);
        for (int lane = 0; lane < DeckPlayer::numStemLanes; ++lane)
        {
            auto audio = std::make_shared<DeckPlayer::LoadedAudio>();
            audio->sourceSampleRate = rate;
            audio->audio.setSize (2, 8192);
            const float value = lane == 0 ? 0.6f : lane == DeckPlayer::vocalsStem ? 0.3f : 0.1f;
            for (int channel = 0; channel < 2; ++channel)
                juce::FloatVectorOperations::fill (audio->audio.getWritePointer (channel), value, 8192);
            processor.deckAt (0).setStemAudio (lane, std::move (audio));
        }
        processor.setStemMutedDispatched (0, vocalControl, true);
    };
    const auto render = [=] (MainPluginProcessor& processor)
    {
        juce::AudioBuffer<float> output (2, block);
        output.clear();
        std::array<float, DeckPlayer::numStemLanes> gains { 0, 1, 1, 1,
            processor.isStemMuted (0, vocalControl) ? 0.0f : 1.0f };
        processor.deckAt (0).process (output, 0, block, true, 0, 1, 0, 0, 0, 0, 1,
                                     TimePitchDecision {}, gains, {}, {});
        return output;
    };

    std::array<juce::AudioBuffer<float>, 4> liveAudio;
    std::vector<Event> modeEvents;
    ChannelId channel = 0;
    {
        MainPluginProcessor live;
        install (live);
        channel = live.getChannelIdForSlot (0);
        live.setDeckOriginalMixPlayback (0, true);
        const bool began = live.beginMasterRecording (directory.getChildFile ("original-mode-take.wav"));
        check (began, "Original mode capture starts through the production record path");
        if (! began) return;
        liveAudio[0] = render (live);
        for (int step = 1; step < 4; ++step)
        {
            live.dispatcher().setClockSamples (step * block);
            live.setDeckOriginalMixPlayback (0, step == 2);
            liveAudio[(size_t) step] = render (live);
        }
        const auto recorded = live.getIntentCaptureSnapshot();
        for (const auto& event : recorded)
            if (event.type == EventType::param && event.param.id == ParamId::originalMixPlayback
                && event.scope.channel == channel) modeEvents.push_back (event);
        live.stopMasterRecording();
        check (live.isStemMuted (0, vocalControl),
               "Original audition preserves the performer's stored vocal mute");
    }
    bool exactTimeline = modeEvents.size() == 4;
    for (size_t i = 0; i < modeEvents.size() && i < 4; ++i)
        exactTimeline = exactTimeline && modeEvents[i].atSample == (juce::int64) i * block
            && modeEvents[i].scope.kind == ScopeKind::channel
            && modeEvents[i].param.value == (i % 2 == 0 ? 1.0 : 0.0);
    check (exactTimeline, "capture includes initial Original mode at sample zero and all later mode switches");
    check (liveAudio[0].getMagnitude (0, block) > liveAudio[1].getMagnitude (0, block) * 1.5f
               && liveAudio[2].getMagnitude (0, block) > liveAudio[3].getMagnitude (0, block) * 1.5f,
           "Original restores the full source while Stems keeps the recorded vocal cut");

    Header header;
    header.sampleRate = rate; header.blockSize = block;
    const auto file = directory.getChildFile ("original-mode-roundtrip.sdev");
    const bool written = Writer::write (file, header, modeEvents);
    Header restoredHeader;
    std::vector<Event> restored;
    const bool read = written && Reader::read (file, restoredHeader, restored) == LoadResult::ok;
    check (read && restored.size() == modeEvents.size(), "append-only Original mode parameter survives binary intent serialization");
    if (! read || ! exactTimeline) return;
    {
        MainPluginProcessor replay;
        install (replay);
        check (! replay.deckAt (0).isOriginalMixPlayback(), "legacy sessions without a mode event retain Stems as the default");
        check (replay.getChannelIdForSlot (0) == channel, "replay addresses the same persistent channel identity");
        replay.dispatcher().beginCapture();
        bool equal = true;
        for (int step = 0; step < 4; ++step)
        {
            replay.dispatcher().replay ({ restored[(size_t) step] });
            const auto actual = render (replay);
            for (int ch = 0; ch < actual.getNumChannels(); ++ch)
                for (int sample = 0; sample < block; ++sample)
                    equal = equal && actual.getSample (ch, sample) == liveAudio[(size_t) step].getSample (ch, sample);
        }
        replay.dispatcher().endCapture();
        check (equal, "serialized Original/Stems replay renders bit-identical audio with a muted vocal lane");
        check (replay.dispatcher().takeRecorded().empty(), "replaying mode changes does not record duplicate events");
    }
}
