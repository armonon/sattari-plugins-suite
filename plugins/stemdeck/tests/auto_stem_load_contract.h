#pragma once

// Deterministic orchestration test: the fixture copies audio, NOT neural inference.
// Real-model quality/speed must be measured separately.
struct StemDeckAutoStemTestAccess
{
    static StemProvider& provider (MainPluginProcessor& processor) { return processor.stemProvider; }
};

// Opt-in real-model integration. Not in the deterministic/zero-model CTest gate.
static int runLiveStemModelContract()
{
    if (juce::SystemStats::getEnvironmentVariable ("SATTARI_STEMDECK_LIVE_STEMS", {}) != "1")
    {
        std::cerr << "Set SATTARI_STEMDECK_LIVE_STEMS=1 for the experimental live integration test\n";
        return 2;
    }
    const auto dir = juce::File::createTempFile ("-live-stems");
    dir.deleteFile();
    dir.createDirectory();
    int result = 1;
    {
        MainPluginProcessor processor;
        processor.prepareToPlay (48000, 512);
        auto& provider = StemDeckAutoStemTestAccess::provider (processor);
        provider.setCacheRoot (dir.getChildFile ("cache"));
        provider.setSeparatorCommand ({});
        const auto source = dir.getChildFile ("source.wav");
        writeTestTrack (30.0, 44100).copyFileTo (source);
        const auto begin = juce::Time::getMillisecondCounterHiRes();
        processor.loadDeckFileAsync (0, source);
        bool preview = false, complete = false;
        while (juce::Time::getMillisecondCounterHiRes() - begin < 120000.0)
        {
            juce::MessageManager::getInstance()->runDispatchLoopUntil (5);
            const auto stem = processor.deckAt (0).getStemAudio (DeckPlayer::drumsStem);
            if (stem && stem->progressive && ! preview)
            {
                preview = true;
                std::cout << "FIRST_LIVE_STEMS_MS=" << juce::Time::getMillisecondCounterHiRes() - begin << std::endl;
                auto* gain = processor.parameters().getParameter ("deckAStemDrumsGain");
                gain->setValueNotifyingHost (0.0f);
                processor.deckAt (0).seekToSamples (44100.0);
                processor.parameters().getParameter ("deckAPlay")->setValueNotifyingHost (1.0f);
                juce::AudioBuffer<float> audio (2, 512);
                juce::MidiBuffer midi;
                audio.clear();
                processor.processBlock (audio, midi);
                processor.parameters().getParameter ("deckAPlay")->setValueNotifyingHost (0.0f);
                const auto peak = audio.getMagnitude (0, 512);
                std::cout << "LIVE_OUTPUT_PEAK=" << peak << std::endl;
                if (! std::isfinite (peak) || peak <= 0.00001f) break;
            }
            if (stem && ! stem->progressive)
            {
                complete = true;
                break;
            }
        }
        const bool preserved = processor.parameters().getRawParameterValue ("deckAStemDrumsGain")->load() == 0.0f;
        result = preview && complete && preserved ? 0 : 1;
        std::cout << "preview=" << preview << " complete=" << complete << " drum_mute_preserved=" << preserved
                  << " elapsed_ms=" << juce::Time::getMillisecondCounterHiRes() - begin << std::endl;
        std::cout << (result == 0 ? "LIVE_STEMS_OK" : "LIVE_STEMS_FAILED") << std::endl;
    }
    if (result == 0) dir.deleteRecursively();
    else std::cout << "Fixture retained: " << dir.getFullPathName() << std::endl;
    return result;
}

static int runAutoStemLoadContract()
{
    const auto dir = juce::File::createTempFile ("-auto-stems");
    dir.deleteFile();
    dir.createDirectory();
    int failures = 0;
    auto check = [&] (bool ok, const char* name)
    {
        std::cout << (ok ? "PASS " : "FAIL ") << name << std::endl;
        if (! ok) ++failures;
    };
    auto pump = [] (const std::function<bool()>& done, double milliseconds = 10000.0)
    {
        const auto deadline = juce::Time::getMillisecondCounterHiRes() + milliseconds;
        while (! done() && juce::Time::getMillisecondCounterHiRes() < deadline)
            juce::MessageManager::getInstance()->runDispatchLoopUntil (5);
        return done();
    };
    const auto source = dir.getChildFile ("song.wav");
    writeTestTrack (1.0, 44100).copyFileTo (source);
    const auto script = dir.getChildFile ("separator.sh");
    script.replaceWithText (
        "#!/bin/sh\nset -eu\nin=\nout=\n"
        "while [ $# -gt 0 ]; do\ncase \"$1\" in\n"
        "--input) in=\"$2\"; shift 2;;\n--output-dir) out=\"$2\"; shift 2;;\n*) shift;;\nesac\ndone\n"
        "printf 'run\\n' >> " + dir.getChildFile ("runs.txt").getFullPathName().quoted() + "\n"
        "case \"$in\" in *slow*) sleep 2;; *failing*) sleep 2; exit 1;; *) sleep 0.2;; esac\nmkdir -p \"$out\"\n"
        "for stem in drums bass music vocals; do cp \"$in\" \"$out/$stem.wav\"; done\n", false, false, "\n");
    {
        MainPluginProcessor processor;
        processor.prepareToPlay (48000, 512);
        auto& provider = StemDeckAutoStemTestAccess::provider (processor);
        provider.setCacheRoot (dir.getChildFile ("cache"));
        provider.setSeparatorCommand (testplatform::useExeSeparator() ? testplatform::exeSeparatorCommand (dir.getChildFile ("runs.txt"))
                                                                      : "/bin/sh " + script.getFullPathName().quoted());
        auto ready = [&] (int deck)
        {
            for (int lane = 1; lane < DeckPlayer::numStemLanes; ++lane)
                if (const auto audio = processor.deckAt (deck).getStemAudio (lane); ! audio || audio->progressive) return false;
            return true;   // the separator's complete set, not fast stems standing in for it
        };
        auto anyStem = [&] (int deck)
        {
            for (int lane = 1; lane < DeckPlayer::numStemLanes; ++lane)
                if (processor.deckAt (deck).getStemAudio (lane)) return true;
            return false;
        };
        auto fastStems = [&] (int deck) { return processor.getDeckStemTier (deck) == MainPluginProcessor::stemTierFast; };
        // Does the deck have stems to play at this second of the song?
        auto stemsAt = [&] (int deck, double seconds)
        {
            const auto audio = processor.deckAt (deck).getStemAudio (DeckPlayer::drumsStem);
            return audio && audio->progressive && audio->progressive->find (seconds * audio->sourceSampleRate) != nullptr;
        };
        auto fullGain = [&] (int deck)
        {
            return processor.parameters().getRawParameterValue (
                juce::String (deck == 0 ? "deckA" : "deckB") + "StemFullGain")->load();
        };
        check (processor.getDeckStemReadiness (0).state == MainPluginProcessor::StemReadinessState::empty
                  && processor.getDeckStemSeparationProgress (0) == 0.0f,
               "empty channel does not advertise completed stems");
        processor.loadDeckFileAsync (0, source);
        processor.loadDeckFileAsync (1, source);
        check (pump ([&] { return processor.deckAt (0).getLoadedAudio() != nullptr; }), "original becomes playable");
        check (std::abs (fullGain (0) - 100.0f) < 0.01f && ! ready (0), "original remains selected during preparation");
        check (pump ([&] { return ready (0) && ready (1); }), "both decks automatically receive all four stems");
        const auto published = processor.getDeckStemReadiness (0);
        check (published.state == MainPluginProcessor::StemReadinessState::ready
                  && published.controlsReady && published.sourcePlayable && published.progress == 1.0f,
               "readiness follows the actual published stem set");
        std::cout << "  status: " << processor.getDeckStemProviderStatus (0) << " / full gain " << fullGain (0)
                  << " / separator runs: " << dir.getChildFile ("runs.txt").loadFileAsString() << std::endl;
        check (fullGain (0) == 0.0f && fullGain (1) == 0.0f, "complete stems activate automatically");
        processor.parameters().getParameter ("deckAPlay")->setValueNotifyingHost (1.0f);
        juce::AudioBuffer<float> output (2, 512);
        juce::MidiBuffer midi;
        float peak = 0.0f;
        bool finite = true;
        for (int block = 0; block < 40; ++block)
        {
            output.clear();
            processor.processBlock (output, midi);
            for (int channel = 0; channel < output.getNumChannels(); ++channel)
                for (int sample = 0; sample < output.getNumSamples(); ++sample)
                    finite = finite && std::isfinite (output.getSample (channel, sample));
            peak = juce::jmax (peak, output.getMagnitude (0, output.getNumSamples()));
        }
        check (finite && peak > 0.001f, "automatic stems reach the master as finite audible audio");
        processor.parameters().getParameter ("deckAPlay")->setValueNotifyingHost (0.0f);
        check (dir.getChildFile ("runs.txt").loadFileAsString() == "run\n", "same-source decks share one separation job");
        processor.loadDeckFileAsync (0, source);
        check (pump ([&] { return ready (0); }), "reimport reuses cached stems");
        check (dir.getChildFile ("runs.txt").loadFileAsString() == "run\n", "cache hit does not rerun separator");

        // A cache that merely contains four filenames must not mute the song.
        processor.clearDeck (0);
        provider.getCacheDirectoryForSource (source).getChildFile ("vocals.wav").replaceWithText ("broken");
        processor.loadDeckFileAsync (0, source);
        check (pump ([&] { return processor.getDeckStemProviderStatus (0).contains ("invalid"); }), "corrupt stem cache is reported");
        check (std::abs (fullGain (0) - 100.0f) < 0.01f && ! anyStem (0), "failed decode preserves original without a partial stem mix");

        const auto replacement = dir.getChildFile ("replacement.wav");
        source.copyFileTo (replacement);
        processor.loadDeckFileAsync (0, replacement);
        check (pump ([&] { return provider.getStatusForSource (replacement).jobRunning; }), "new song separates without an AI Split click");
        processor.clearDeck (0);
        pump ([&] { return ! provider.getStatusForSource (replacement).jobRunning; });
        juce::MessageManager::getInstance()->runDispatchLoopUntil (50);
        check (! processor.deckAt (0).getLoadedAudio() && ! anyStem (0), "late completion cannot resurrect a cleared deck");

        const auto cancelled = dir.getChildFile ("cancelled-slow.wav");
        source.copyFileTo (cancelled);
        processor.loadDeckFileAsync (0, cancelled);
        check (pump ([&] { return provider.getStatusForSource (cancelled).jobRunning; }), "cancellation fixture starts");
        check (pump ([&] { return fastStems (0); }), "fast stems stand in while the separator runs");
        processor.cancelDeckAiStems (0);
        juce::MessageManager::getInstance()->runDispatchLoopUntil (350);
        check (std::abs (fullGain (0) - 100.0f) < 0.01f && ! anyStem (0), "cancel retains the playable full mix");

        // Separations run one after another; fast stems must not wait in that line.
        const auto firstSlow = dir.getChildFile ("first-slow.wav"), secondSlow = dir.getChildFile ("second-slow.wav");
        writeTestTrack (6.0, 44100).copyFileTo (firstSlow);
        writeTestTrack (7.0, 44100).copyFileTo (secondSlow);
        processor.loadDeckFileAsync (0, firstSlow);
        processor.loadDeckFileAsync (1, secondSlow);
        check (pump ([&] { return fastStems (0) && fastStems (1); }), "two channels get fast stems while the first still separates");
        processor.clearDeck (1);

        const auto failing = dir.getChildFile ("failing.wav");
        source.copyFileTo (failing);
        processor.loadDeckFileAsync (0, failing);
        check (pump ([&] { return fastStems (0); }), "fast stems stand in before a separation that fails");
        check (pump ([&] { return ! anyStem (0); }) && std::abs (fullGain (0) - 100.0f) < 0.01f,
               "a failed separation gives the deck back to the full mix");

        // Separation ends inside a take: the finished set waits for the stop, so the
        // fast stems must keep following the playhead until then.
        const auto takeSong = dir.getChildFile ("take-slow.wav");
        writeTestTrack (90.0, 44100).copyFileTo (takeSong);
        processor.loadDeckFileAsync (0, takeSong);
        check (pump ([&] { return processor.getDeckPath (0) == takeSong.getFullPathName() && fastStems (0); }), "take song plays fast stems");
        check (processor.beginMasterRecording (dir.getChildFile ("take.wav")), "take started");
        const auto cache = provider.getCacheDirectoryForSource (takeSong);
        check (pump ([&] { return cache.getChildFile ("vocals.wav").existsAsFile(); }), "separation finishes inside the take");
        juce::MessageManager::getInstance()->runDispatchLoopUntil (500);
        check (! stemsAt (0, 70.0), "70 s has no fast stems yet");
        processor.deckAt (0).seekToSamples (70.0 * 44100.0);
        check (pump ([&] { processor.serviceDeferredActions(); return stemsAt (0, 70.0); }, 5000.0),
               "fast stems still follow the playhead after it finished");
        check (! ready (0), "the finished set waits for the end of the take");
        processor.stopMasterRecording();
        check (pump ([&] { processor.serviceDeferredActions(); return ready (0); }), "the finished set lands at the end of the take");

        const auto longSource = dir.getChildFile ("long-song.wav");
        writeTestTrack (65.0, 44100).copyFileTo (longSource);
        processor.loadDeckFileAsync (0, longSource);
        check (pump ([&] { return processor.getDeckPath (0) == longSource.getFullPathName(); }),
               "long song becomes playable before stem preparation");
        processor.deckAt (0).seekToSamples (30.0 * 44100.0);
        processor.parameters().getParameter ("deckAPlay")->setValueNotifyingHost (1.0f);
        output.clear();
        processor.processBlock (output, midi);
        processor.parameters().getParameter ("deckAPlay")->setValueNotifyingHost (0.0f);
        check (pump ([&] { return ready (0); }), "long-song stems activate after distant seek");
        bool primed = true;
        for (int lane = 1; lane < DeckPlayer::numStemLanes; ++lane)
        {
            const auto audio = processor.deckAt (0).getStemAudio (lane);
            if (! audio || ! audio->streamed) { primed = false; continue; }
            const auto position = processor.deckAt (0).getPlayheadReferenceSamples();
            const auto view = audio->streamed->acquireReadView (position);
            primed = primed && view.audio && view.start <= position
                && view.start + view.audio->getNumSamples() > position + 512;
        }
        check (primed, "streamed stems are buffered at the current playback position");

        // No separator at all: fast stems are the stems, over the whole song.
        provider.setSeparatorCommand ({});
        if (! NeuralStemEngine::defaultModelFile().existsAsFile() && ! provider.supportsProgressivePlayback())
        {
            const auto noEngine = dir.getChildFile ("no-engine.wav");
            writeTestTrack (90.0, 44100).copyFileTo (noEngine);
            processor.loadDeckFileAsync (0, noEngine);
            check (pump ([&] { return processor.getDeckPath (0) == noEngine.getFullPathName() && fastStems (0)
                                      && ! provider.getStatusForSource (noEngine).jobRunning
                                      && ! provider.getStatusForSource (noEngine).jobQueued; }), "with no separator the fast stems arrive and no job is left running");
            check (! processor.getDeckStemReadiness (0).canPrepare, "AI stems are reported as not available");
            juce::MessageManager::getInstance()->runDispatchLoopUntil (500);
            check (! stemsAt (0, 70.0), "70 s has no fast stems yet (no separator)");
            processor.deckAt (0).seekToSamples (70.0 * 44100.0);
            check (pump ([&] { return stemsAt (0, 70.0); }, 5000.0), "with no separator the fast stems follow the playhead");
            processor.clearDeck (0);
            juce::MessageManager::getInstance()->runDispatchLoopUntil (200);
            check (! anyStem (0), "clearing the deck clears them");
        }
    }
    // Only this test's uniquely created directory is removed.
    if (! failures) dir.deleteRecursively();
    else std::cout << "Failed fixture retained: " << dir.getFullPathName() << std::endl;
    std::cout << (failures ? "AUTO_STEMS_FAILED" : "AUTO_STEMS_OK") << std::endl;
    return failures ? 1 : 0;
}
