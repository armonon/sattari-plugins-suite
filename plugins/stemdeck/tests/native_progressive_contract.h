#pragma once

// Native committed regions must render like completed stem files. These tests
// exercise the product DeckPlayer, not the inference model or its benchmarks.
static void checkNativeProgressiveStems()
{
    constexpr int modelFrames = 88200, sourceFrames = 96000, block = 256;
    constexpr double modelRate = 44100.0, sourceRate = 48000.0;
    auto original = std::make_shared<DeckPlayer::LoadedAudio>();
    original->sourceSampleRate = sourceRate;
    original->audio.setSize (2, sourceFrames);
    for (int ch = 0; ch < 2; ++ch)
        juce::FloatVectorOperations::fill (original->audio.getWritePointer (ch), 0.6f, sourceFrames);

    std::array<juce::AudioBuffer<float>, 4> complete;
    for (int stem = 0; stem < 4; ++stem)
    {
        auto& audio = complete[(size_t) stem];
        audio.setSize (2, modelFrames);
        for (int ch = 0; ch < 2; ++ch)
            for (int i = 0; i < modelFrames; ++i)
                audio.setSample (ch, i, (0.02f + stem * 0.005f) * (ch == 0 ? 1.0f : -0.7f)
                    * (1.0f + std::sin ((float) i * (0.011f + stem * 0.003f))));
    }
    const auto region = [&] (int start, int count)
    {
        auto window = std::make_shared<ProgressiveStemBuffer::Window>();
        window->start = start;
        // Publication time intentionally remains zero: finalized PCM has no
        // preview edge/publication fade and no reconstruction residual.
        for (int stem = 0; stem < 4; ++stem)
        {
            window->stems[(size_t) stem].setSize (2, count);
            for (int ch = 0; ch < 2; ++ch)
                window->stems[(size_t) stem].copyFrom (ch, 0, complete[(size_t) stem], ch, start, count);
        }
        return window;
    };
    auto prepared = std::make_shared<ProgressiveStemBuffer>();
    prepared->sampleRate = modelRate;
    prepared->directStemPlayback = true;
    prepared->windows = { region (0, 22050), region (22050, 22050) };
    check (prepared->hasReadCoverage (22049.75, modelFrames)
               && ! prepared->hasReadCoverage (44099.75, modelFrames),
           "native sinc footprint crosses adjacent chunks and waits at an unprepared edge");
    float boundaryError = 0.0f;
    for (double p : { 0.0, 22042.25, 22049.75, 22050.125, 22057.5 })
        for (int stem = 0; stem < 4; ++stem)
            for (int ch = 0; ch < 2; ++ch)
                boundaryError = juce::jmax (boundaryError, std::abs (
                    prepared->sampleAt (stem, ch, p, modelFrames)
                    - stemdeck::readSinc (complete[(size_t) stem], ch, p)));
    check (boundaryError < 1.0e-7f, "native PCM uses the completed-file sinc kernel across stereo chunk boundaries");

    const auto publish = [&] (DeckPlayer& player, std::shared_ptr<const ProgressiveStemBuffer> windows)
    {
        for (int lane = 1; lane < 5; ++lane)
        {
            auto audio = std::make_shared<DeckPlayer::LoadedAudio>();
            audio->sourceSampleRate = modelRate;
            audio->logicalLengthSamples = modelFrames;
            audio->progressive = windows;
            audio->progressiveStem = lane - 1;
            audio->originalMix = original;
            if (! windows) audio->audio = complete[(size_t) lane - 1];
            player.setStemAudio (lane, std::move (audio));
        }
    };
    const auto render = [] (DeckPlayer& player, const std::array<float, 5>& gains,
                            bool keyLock = false, bool independentPitch = false,
                            BeatSyncEngine::PlaybackPlan sync = {})
    {
        juce::AudioBuffer<float> output (2, block);
        output.clear();
        TimePitchDecision pitch;
        pitch.pitchPreservingActive = keyLock;
        std::array<float, 5> semitones {};
        if (independentPitch) { semitones[1] = 2.0f; pitch.tempoRatio = 1.1f; }
        player.process (output, 0, block, true, 0, 1, 0, 0, 0, 0, 1, pitch, gains, semitones, sync);
        return output;
    };
    const std::array<float, 5> nativeUnity { 0, 1, 1, 1, 1 };
    for (double sourcePosition : { 10000.0, 23900.0 })
    {
        DeckPlayer progressive, finished;
        progressive.prepare (sourceRate, block, 2);
        finished.prepare (sourceRate, block, 2);
        progressive.setLoadedAudio (original);
        finished.setLoadedAudio (original);
        publish (progressive, prepared);
        publish (finished, {});
        progressive.seekToSamples (sourcePosition);
        finished.seekToSamples (sourcePosition);
        const auto actual = render (progressive, nativeUnity);
        const auto expected = render (finished, nativeUnity);
        float error = 0.0f;
        for (int ch = 0; ch < 2; ++ch)
            for (int i = 0; i < block; ++i)
                error = juce::jmax (error, std::abs (actual.getSample (ch, i) - expected.getSample (ch, i)));
        check (error < 1.0e-6f && actual.getMagnitude (0, block) > 0.01f,
               "native four-stem sum matches completed PCM at 44.1/48 kHz, including a chunk crossing");
    }

    auto allPrepared = std::make_shared<ProgressiveStemBuffer> (*prepared);
    allPrepared->windows.push_back (region (44100, 44100));
    check (allPrepared->hasReadCoverage (modelFrames - 0.25, modelFrames),
           "native final sinc footprint clamps at real EOF without waiting for nonexistent frames");
    for (int path = 0; path < 3; ++path)
    {
        DeckPlayer player;
        player.prepare (sourceRate, block, 2);
        player.setLoadedAudio (original);
        publish (player, prepared);
        constexpr double target = 65000.0;
        player.seekToSamples (target);
        const auto stalled = render (player, nativeUnity, path == 1, path == 2);
        check (player.isStemBuffering() && std::abs (player.getPlayheadReferenceSamples() - target) < 0.001
                   && stalled.getMagnitude (0, block) == 0.0f,
               "unprepared seek freezes all stems and source clock without dry fallback, renderer " + juce::String (path));

        BeatSyncEngine::PlaybackPlan sync;
        sync.syncEnabled = true;
        sync.hasLockedSourcePosition = true;
        sync.lockedSourcePositionSamples = 80000.0;
        publish (player, allPrepared);
        const auto resumed = render (player, nativeUnity, path == 1, path == 2, sync);
        check (! player.isStemBuffering() && player.getPlayheadReferenceSamples() > target
                   && player.getPlayheadReferenceSamples() < target + 1000.0
                   && resumed.getMagnitude (0, block) > 0.00001f,
               "coverage publication resumes held source position despite advancing master clock, renderer " + juce::String (path));
    }

    DeckPlayer originalMode;
    originalMode.prepare (sourceRate, block, 2);
    originalMode.setLoadedAudio (original);
    publish (originalMode, prepared);
    originalMode.seekToSamples (65000.0);
    originalMode.setOriginalMixPlayback (true);
    const auto fullMix = render (originalMode, { 0, 0, 0, 0, 0 });
    check (! originalMode.isStemBuffering() && fullMix.getMagnitude (0, block) > 0.1f
               && originalMode.getPlayheadReferenceSamples() > 65000.0,
           "explicit Original mode remains playable independently of stem readiness and mute choices");
    originalMode.setOriginalMixPlayback (false);
    const auto muted = render (originalMode, { 0, 0, 0, 0, 0 });
    // EQ/filter state may decay on intentional mute, so assert transport rather
    // than requiring the last filter tail to vanish in the same sample.
    check (! originalMode.isStemBuffering() && originalMode.getPlayheadReferenceSamples() > 65256.0,
           "intentionally muting all four native stems keeps the deck transport running");
    (void) muted;

    struct FxRender { double output = 0, clean = 0; int calls = 0; std::uint64_t legacyBlocks = 0; };
    const auto renderFx = [&] (bool progressive, bool hosted, float hostGain, float stemFilter,
                               float stemSend, bool keyLock)
    {
        TrackDeckBody body;
        body.prepare (sourceRate, block, 2);
        body.deckPlayer().setLoadedAudio (original);
        publish (body.deckPlayer(), progressive ? allPrepared : nullptr);
        body.deckPlayer().seekToSamples (5000.0);
        body.params.play = true;
        body.params.filter = 0.0f;
        body.params.keyLock = keyLock;
        body.params.stemGainPercent = { 0, 100, 0, 0, 0 };
        body.params.stemFilt[DeckPlayer::drumsStem] = stemFilter;
        body.params.stemSend[DeckPlayer::drumsStem] = stemSend;
        body.setStemPluginProcessingRequired (hosted);
        FxRender result;
        body.onStemFx = [&] (int stem, juce::AudioBuffer<float>& audio)
        { ++result.calls; if (stem == 0) audio.applyGain (hostGain); };
        body.onPreFaderCapture = [&] (const juce::AudioBuffer<float>& audio, int n)
        { result.clean += audio.getRMSLevel (0, 0, n); };
        BlockContext context;
        context.numSamples = block;
        juce::AudioBuffer<float> output (2, block);
        for (int i = 0; i < 90; ++i)
        {
            output.clear();
            body.processInto (output, context);
            if (i >= 60) result.output += output.getRMSLevel (0, 0, block);
        }
        result.legacyBlocks = body.getRealtimeSeparationBlocksForTest();
        return result;
    };
    for (bool progressive : { false, true })
    {
        const auto bypass = renderFx (progressive, false, 1, 0.5f, 0, false);
        const auto identity = renderFx (progressive, true, 1, 0.5f, 0, false);
        const auto doubled = renderFx (progressive, true, 2, 0.5f, 0, false);
        const auto filtered = renderFx (progressive, false, 1, 0.0f, 0, false);
        const auto send = renderFx (progressive, false, 1, 0.5f, 1, false);
        check (bypass.output > 0.1 && std::abs (identity.output - bypass.output) < 1.0e-5,
               "native/file isolated FX identity path preserves the audible mix");
        check (identity.calls == 360 && identity.legacyBlocks == 0
                   && std::abs (doubled.output - 2.0 * identity.output) < 1.0e-5
                   && std::abs (doubled.clean - identity.clean) < 1.0e-5,
               "hosted drum FX affects actual prepared audio while clean capture stays dry");
        check (filtered.output < bypass.output * 0.3 && std::abs (send.output - bypass.output) > 0.001,
               "prepared-stem filter and space send both change the audible signal");
    }
    const auto lockedIdentity = renderFx (true, true, 1, 0.5f, 0, true);
    const auto lockedDoubled = renderFx (true, true, 2, 0.5f, 0, true);
    check (lockedIdentity.output > 0.1 && std::abs (lockedDoubled.output - 2.0 * lockedIdentity.output) < 1.0e-5,
           "key-locked native stem FX uses coherent isolated granular playback");

    TrackDeckBody originalBody;
    originalBody.prepare (sourceRate, block, 2);
    originalBody.deckPlayer().setLoadedAudio (original);
    originalBody.deckPlayer().setOriginalMixPlayback (true);
    originalBody.params.play = true;
    originalBody.params.stemGainPercent = { 0, 0, 0, 0, 0 };
    juce::AudioBuffer<float> originalOutput (2, block);
    originalOutput.clear();
    BlockContext originalContext; originalContext.numSamples = block;
    originalBody.processInto (originalOutput, originalContext);
    check (originalOutput.getMagnitude (0, block) > 0.1f && originalBody.getRealtimeSeparationBlocksForTest() == 0,
           "explicit Original mode bypasses legacy separation even with saved stem mutes");

    const auto streamFile = juce::File::getSpecialLocation (juce::File::tempDirectory)
        .getChildFile ("stemdeck-native-stream-" + juce::Uuid().toString() + ".wav");
    {
        constexpr int streamRate = 22050, streamFrames = streamRate * 20;
        auto resident = std::make_shared<DeckPlayer::LoadedAudio>();
        resident->sourceSampleRate = streamRate;
        resident->audio.setSize (2, streamFrames);
        for (int i = 0; i < streamFrames; ++i)
            for (int ch = 0; ch < 2; ++ch)
                resident->audio.setSample (ch, i, (ch ? -0.04f : 0.06f) * std::sin (i * 0.03f));
        bool written = false;
        {
            std::unique_ptr<juce::OutputStream> stream = streamFile.createOutputStream();
            juce::WavAudioFormat wav;
            auto writer = wav.createWriterFor (stream, juce::AudioFormatWriterOptions()
                .withSampleRate (streamRate).withNumChannels (2).withBitsPerSample (24));
            written = writer && writer->writeFromAudioSampleBuffer (resident->audio, 0, streamFrames);
        }
        auto streamed = std::make_shared<DeckPlayer::LoadedAudio>();
        streamed->sourceSampleRate = streamRate;
        if (written) streamed->streamed = ChunkedAudioFile::create (streamFile);
        check (streamed->streamed != nullptr, "completed-stem disk seek fixture opens");
        if (streamed->streamed)
        {
            DeckPlayer disk, memory;
            disk.prepare (sourceRate, block, 2); memory.prepare (sourceRate, block, 2);
            disk.setLoadedAudio (original); memory.setLoadedAudio (original);
            for (int lane = 1; lane < 5; ++lane)
            { disk.setStemAudio (lane, streamed); memory.setStemAudio (lane, resident); }
            constexpr double seek = 18.0 * sourceRate;
            disk.seekToSamples (seek); memory.seekToSamples (seek);
            auto actual = render (disk, nativeUnity);
            check (disk.isStemBuffering() && disk.getPlayheadReferenceSamples() == seek
                       && actual.getMagnitude (0, block) == 0.0f,
                   "completed disk-cache miss freezes all four stems at the requested seek");
            for (int attempt = 0; attempt < 200 && disk.isStemBuffering(); ++attempt)
            { juce::Thread::sleep (5); actual = render (disk, nativeUnity); }
            const auto expected = render (memory, nativeUnity);
            float error = 0;
            for (int ch = 0; ch < 2; ++ch)
                for (int i = 0; i < block; ++i)
                    error = juce::jmax (error, std::abs (actual.getSample (ch, i) - expected.getSample (ch, i)));
            check (! disk.isStemBuffering() && disk.getPlayheadReferenceSamples() == seek + block && error < 1.0e-5f,
                   "completed disk stems resume the same sample with resident-file sinc quality");
            for (int path = 0; path < 3; ++path)
            {
                DeckPlayer loop;
                loop.prepare (sourceRate, block, 2);
                loop.setLoadedAudio (original);
                for (int lane = 1; lane < 5; ++lane) loop.setStemAudio (lane, streamed);
                loop.seekToSamples (19.99 * sourceRate);
                float peak = 0;
                for (int attempt = 0; attempt < 48; ++attempt)
                {
                    const auto output = render (loop, nativeUnity, path == 1, path == 2);
                    peak = juce::jmax (peak, output.getMagnitude (0, block));
                    if (loop.isStemBuffering()) juce::Thread::sleep (5);
                }
                check (! loop.isStemBuffering() && loop.getPlayheadReferenceSamples() < sourceRate
                           && peak > 0.01f,
                       "disk-backed EOF wrap resumes across both immutable windows, renderer " + juce::String (path));
            }
        }
    }
    streamFile.deleteFile(); // only this test's uniquely created fixture
}
