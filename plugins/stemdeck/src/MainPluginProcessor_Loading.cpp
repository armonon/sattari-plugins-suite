// Audio decode, deck/stem/pad loading, library preview, AI stems and analysis refinement.
#include "LargeAudioBuffer.h"
#include "MainPluginProcessorInternal.h"
#include "PerformanceLogTypes.h"
#include "ChannelNaming.h"
#if JUCE_MAC || JUCE_IOS
 #include <malloc/malloc.h>
#endif

using namespace stemdeck::processor_detail;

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
        stemdeck::largebuf::allocate (loaded->audio, loaded->audioPages, sourceChannels, (int) reader->lengthInSamples);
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
    // A row with no length is a neural refinement of a long song saved before
    // 2026-12-11, which copied a placeholder analysis: analyse again instead.
    if (analysisCache.lookup (contentHash, out) && out.durationSeconds > 0.0)
        return;   // cache hit — DSP + neural analysis already done previously

    out = TrackAnalyzer::analyze (audio, sampleRate);

    // ── §A3 LOAD LATENCY ─────────────────────────────────────────────────────
    // The deck is PLAYABLE now, on the DSP analysis. The neural models cost seconds
    // on a full track, so running them here would block the load. Callers that want
    // a playable deck immediately pass runNeuralInline=false and call
    // refineAnalysisAsync() to hot-swap the refined grid/key in later.
    if (! runNeuralInline)
    {
        analysisCache.storeAsNextVersion (contentHash, out);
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
        const float dspBpm = out.detectedBpm;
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
        // Whether or not the model won, two engines have now answered: record
        // whether they agree (TrackAnalysis::TempoCheck explains why this, not
        // the model's confidence, is the reliability signal).
        if (b.valid)
            out.recordTempoCrossCheck (dspBpm, b.detectedBpm, out.detectedBpm);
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

    // A number of its own, never an existing row's: a song analysed by older code
    // already has versions, and takes are pinned to them.
    analysisCache.storeAsNextVersion (contentHash, out);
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

    pinnedStemTier[(size_t) deckIndex].store (0);   // a new song is not pinned to a stem tier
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
                         stemdeck::perflog::trackCleared, deckNameFor (deckIndex), "full_mix", "cleared");
    releaseFreedMemorySoon();
}

void MainPluginProcessor::releaseFreedMemorySoon()
{
    if (memoryReleaseQueued.exchange (true)) return;
    juce::Timer::callAfterDelay (500, [this, alive = aliveFlag]
    {
        if (! alive->load()) return;
        memoryReleaseQueued = false;
        for (int deck = 0; deck < numDecks; ++deck) deckAt (deck).collectRetired();
       #if JUCE_MAC || JUCE_IOS
        malloc_zone_pressure_relief (nullptr, 0);   // message thread; returns free pages
       #endif
    });
}

namespace
{
// The separation ended without a full stem set. Fast stems cover only the few regions
// made so far and nothing will make more, and a cut stem outside them pauses the deck.
// Without lanes the deck plays the quick split: the whole song, same stem cuts.
// Neural regions stay: they are real stems, and were kept before the fast tier existed.
void dropUnfinishedFastStems (MainPluginProcessor& processor, int deck)
{
    if (processor.getPinnedDeckStemTier (deck) >= 0
        || processor.getDeckStemTier (deck) != MainPluginProcessor::stemTierFast) return;
    const juce::ScopedLock audioLock (processor.getCallbackLock());
    for (int lane = 1; lane < DeckPlayer::numStemLanes; ++lane)
        processor.deckAt (deck).setStemAudio (lane, {});
}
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
    const bool previewEnabled = stemProvider.supportsProgressivePlayback() || stemProvider.fastTierEnabled()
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
                // A replay pinned to the fast tier or to no stems takes no neural windows.
                if (const int pin = getPinnedDeckStemTier (deckIndex); pin == stemTierNone
                    || (pin == stemTierFast && windows[1] && windows[1]->progressive
                        && std::any_of (windows[1]->progressive->windows.begin(), windows[1]->progressive->windows.end(),
                                        [] (const auto& w) { return ! w->fast; })))
                    return;
                // Inside a take the stem tier holds: no neural window joins after it
                // started, even one already on its way when the hold was set
                // (StemProvider republishes everything when the take ends).
                if (isMasterRecording() || isIntentCaptureActive())
                {
                    auto neuralCount = [] (const std::shared_ptr<const DeckPlayer::LoadedAudio>& a)
                    {
                        if (a == nullptr || a->progressive == nullptr) return (std::ptrdiff_t) 0;
                        return std::count_if (a->progressive->windows.begin(), a->progressive->windows.end(),
                                              [] (const auto& w) { return ! w->fast; });
                    };
                    // A deck already on neural windows with no fast ones under them needs the next ones.
                    const auto playing = deckAt (deckIndex).getStemAudio (DeckPlayer::drumsStem);
                    const bool onlyNeural = neuralCount (playing) > 0 && ! playing->progressive->fastTier;
                    if (windows[1] && ! onlyNeural && neuralCount (windows[1]) > neuralCount (playing))
                        return;
                }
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
            // Keep published neural windows on failure. Removing them would
            // silently restore the original mix despite active stem mutes.
            else
                dropUnfinishedFastStems (*this, deckIndex);
        }, [this, deckIndex, sourceGeneration, alive = aliveFlag]() -> int64_t
        {
            if (! alive->load() || deckLoadGeneration[(size_t) deckIndex][0].load() != sourceGeneration) return 0;
            return (int64_t) deckAt (deckIndex).getStemPreparationReferenceSamples();
        }, "deck-" + juce::String (deckIndex),
        // Hot cues and the loop start: separated right after the playhead's surroundings.
        [this, deckIndex, sourceGeneration, alive = aliveFlag]() -> std::vector<int64_t>
        {
            std::vector<int64_t> points;
            if (! alive->load() || deckLoadGeneration[(size_t) deckIndex][0].load() != sourceGeneration) return points;
            const auto audio = deckAt (deckIndex).getLoadedAudio();
            if (audio == nullptr) return points;
            for (const auto& seconds : stemFocusSeconds[(size_t) deckIndex])
                if (const double s = seconds.load (std::memory_order_relaxed); s > 0.0)
                    points.push_back ((int64_t) (s * audio->sourceSampleRate));
            return points;
        });
}

void MainPluginProcessor::refreshStemFocusPoints()
{
    for (int deck = 0; deck < numDecks; ++deck)
    {
        auto& slots = stemFocusSeconds[(size_t) deck];
        for (int cue = 0; cue < numHotCues; ++cue)
            slots[(size_t) cue].store (getHotCue (deck, cue), std::memory_order_relaxed);
        slots[(size_t) numHotCues].store (getDeckLoopInSeconds (deck), std::memory_order_relaxed);
    }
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
    // Fast stems stopped growing when this set was ready. If a take starts before it is
    // decoded, the set still lands: waiting for the stop would leave the deck uncovered.
    const bool landInTake = getDeckStemTier (deckIndex) == stemTierFast && ! isMasterRecording() && ! isIntentCaptureActive();
    auto decoded = std::make_shared<std::array<std::shared_ptr<const DeckPlayer::LoadedAudio>, DeckPlayer::numStemLanes>>();
    // Message thread; only while this song and these lanes are still the current ones.
    auto giveUp = [this, deckIndex, sourceGeneration, generations, alive = aliveFlag]
    {
        juce::MessageManager::callAsync ([this, deckIndex, sourceGeneration, generations, alive]
        {
            if (! alive->load() || deckLoadGeneration[(size_t) deckIndex][0].load() != sourceGeneration) return;
            if (deckLoadGeneration[(size_t) deckIndex][1].load() == generations[1]) dropUnfinishedFastStems (*this, deckIndex);
        });
    };
    loadPool->addJob (std::function<juce::ThreadPoolJob::JobStatus()> (
        [this, deckIndex, sourceGeneration, generations, fullMixGainOnPublish, laneMask, decoded, landInTake, giveUp,
         sourceDeadline = juce::Time::getMillisecondCounterHiRes() + 15000.0,
         preparedResult = std::move (result), alive = aliveFlag]
        {
            if (! alive->load() || deckLoadGeneration[(size_t) deckIndex][0].load() != sourceGeneration)
                return juce::ThreadPoolJob::jobHasFinished;
            for (int lane = 1; lane < DeckPlayer::numStemLanes; ++lane)
                if (deckLoadGeneration[(size_t) deckIndex][(size_t) lane].load() != generations[(size_t) lane])
                    return juce::ThreadPoolJob::jobHasFinished;
            // A replay pinned to the fast tier or to no stems keeps it, whatever is cached now.
            if (const int pin = getPinnedDeckStemTier (deckIndex); pin == stemTierFast || pin == stemTierNone)
                return juce::ThreadPoolJob::jobHasFinished;
            // The full set lands after a take, not inside it: the take records one tier.
            if (! landInTake && (isMasterRecording() || isIntentCaptureActive()))
            {
                juce::Thread::sleep (50);
                return juce::ThreadPoolJob::jobNeedsRunningAgain;
            }
            // Cache verification can beat the source decoder during set restore.
            // Yield this job until its own source generation has been published;
            // never validate duration against the previous song in the slot.
            if (publishedSourceGeneration[(size_t) deckIndex].load (std::memory_order_acquire) != sourceGeneration)
            {
                if (juce::Time::getMillisecondCounterHiRes() >= sourceDeadline)
                {
                    giveUp();
                    return juce::ThreadPoolJob::jobHasFinished;
                }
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
                    giveUp();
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
                    logPerformanceEvent (recordingSampleCounter.load(), stemdeck::perflog::trackLoaded, deckNameFor (deckIndex),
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
    // A take records one stem tier, so a cancel inside it takes effect at its stop
    // (unless the song or its stems change first).
    if ((isMasterRecording() || isIntentCaptureActive()) && getDeckStemTier (deckIndex) == stemTierFast)
    {
        const auto song = deckLoadGeneration[(size_t) deckIndex][0].load(), stems = deckLoadGeneration[(size_t) deckIndex][1].load();
        juce::Timer::callAfterDelay (250, [this, deckIndex, song, stems, alive = aliveFlag]
        {
            if (alive->load() && deckLoadGeneration[(size_t) deckIndex][0].load() == song
                && deckLoadGeneration[(size_t) deckIndex][1].load() == stems)
                cancelDeckAiStems (deckIndex);
        });
        return;
    }
    // Cancel this deck's ownership only: another deck may share the same source
    // job. Invalidate already-posted publications and staged decodes as well.
    for (int lane = 1; lane < DeckPlayer::numStemLanes; ++lane)
        deckLoadGeneration[(size_t) deckIndex][(size_t) lane].fetch_add (1);
    stemProvider.cancelConsumer ("deck-" + juce::String (deckIndex));
    // Cancelling preparation must not cancel the performer's stem cuts.
    // Retain the bounded immutable neural windows until the track is replaced; uncovered
    // positions remain fail-closed when a component is attenuated. Fast windows go: the
    // quick split takes over with the same cuts, over the whole song.
    dropUnfinishedFastStems (*this, deckIndex);
    logPerformanceEvent (recordingSampleCounter.load (std::memory_order_relaxed),
                         "ai_stem_split_cancelled", deckNameFor (deckIndex),
                         "premium_streaming_cache", "cancelled");
}

// §A3: the neural refinement pass. Runs on its own worker AFTER the deck is already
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

    // Counted from queueing to publication or drop, so a caller (and a test) can
    // tell "still coming" from "never coming". The guard ends the count on every
    // return path; deckAt stays valid because the pool is joined in the destructor.
    deckAt (deckIndex).beginAnalysisRefine();
    refinePool->addJob (std::function<juce::ThreadPoolJob::JobStatus()> (
        [this, deckIndex, file, alive = aliveFlag]() -> juce::ThreadPoolJob::JobStatus
    {
        struct InFlight
        {
            DeckPlayer& deck;
            ~InFlight() { deck.endAnalysisRefine(); }
        } inFlight { deckAt (deckIndex) };

        if (! alive->load (std::memory_order_acquire))
            return juce::ThreadPoolJob::jobHasFinished;

        // One song at a time: refinePool has one worker (see its declaration).
        // Stop as soon as the channel holds another song, or none: the answer would be
        // dropped at the end anyway, and the next song waits for it.
        const auto stop = [this, deckIndex, alive, path = file.getFullPathName()]
        {
            if (! alive->load (std::memory_order_acquire)) return true;
            const auto now = deckAt (deckIndex).getLoadedAudio();
            return now == nullptr || now->path != path;
        };
        if (stop()) return juce::ThreadPoolJob::jobHasFinished;
        ensureNeuralAnalysisModelsLoaded();

        auto audio = deckAt (deckIndex).getLoadedAudio();
        if (audio == nullptr || audio->path != file.getFullPathName())
            return juce::ThreadPoolJob::jobHasFinished;   // deck moved on; drop the result

        // Start from the analysis the deck is playing, not the load-time one. For a
        // long (streamed) song the load-time analysis is a placeholder with no
        // length, transients, energy or structure; copying it made the neural pass
        // publish, and cache as the newest version, an analysis missing all of
        // those. The only caller runs right after the full DSP pass is published.
        auto base = deckAt (deckIndex).getRefinedAnalysis();
        if (base == nullptr || base->durationSeconds <= 0.0)
            base = std::make_shared<TrackAnalysis> (audio->analysis);
        auto refined = std::make_shared<TrackAnalysis> (*base);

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
                                              stop);
            const float dspBpm = refined->detectedBpm;
            if (b.valid && b.confidence >= kNeuralBeatConfidenceFloor
                && b.beatGridSamples.size() >= 4)
            {
                refined->beatGridSamples = b.beatGridSamples;
                refined->downbeatSample  = b.downbeatSample;
                refined->beatsPerBar     = b.beatsPerBar;
                if (b.detectedBpm > 1.0f) refined->detectedBpm = b.detectedBpm;
                refined->beatSource = TrackAnalysis::Source::neural;
            }
            if (b.valid)
                refined->recordTempoCrossCheck (dspBpm, b.detectedBpm, refined->detectedBpm);
        }

        if (neuralKey.isAvailable())
        {
            const auto k = neuralKey.detect (*neuralAudio, audio->sourceSampleRate,
                                             stop);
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
        // An identical answer reuses the version that already holds it: the pass
        // reruns on every load, and storing each rerun added a row per load.
        analysisCache.storeAsNextVersion (AnalysisCache::hashFile (file), *refined, 2u);

        // Never publish from here. Publishing swaps the grid the audio thread reads,
        // and doing it while the deck plays or a take is captured moves loops and
        // sync mid-take; a take must also run on ONE analysis version so its replay
        // can pin it (§2, docs/event-stream-schema.md §6.2). Park the result. The
        // message thread decides when it is safe (applyWaitingDeckAnalyses, from the
        // 30 Hz deferred-action timer), so the decision cannot race a take starting.
        // Nothing new: the channel already plays this exact version (a reload of a
        // song whose neural answer is cached). Parking it would offer a "new grid"
        // that changes nothing.
        if (const auto playing = deckAt (deckIndex).getRefinedAnalysis();
            playing != nullptr && playing->analysisVersion == refined->analysisVersion
            && AnalysisCache::sameStoredContent (*playing, *refined))
            return juce::ThreadPoolJob::jobHasFinished;
        deckAt (deckIndex).setWaitingAnalysis ({ refined, currentAudio.get(),
                                                 file.getFullPathName() });
        return juce::ThreadPoolJob::jobHasFinished;
    }));
}

bool MainPluginProcessor::isDeckAnalysisSwapHeld (int deckIndex) const
{
    if (! juce::isPositiveAndBelow (deckIndex, numDecks)) return false;
    // Any capture holds every deck: even an idle deck's grid is part of the take,
    // and the take has to replay on the version it started with.
    if (isMasterRecording() || isIntentCaptureActive()) return true;
    if (getBoolParam (deckIds[(size_t) deckIndex].play)) return true;
    const auto session = getSessionChannelState (deckIndex);
    return session.playingScene >= 0 || session.queuedScene >= 0;
}

bool MainPluginProcessor::isDeckAnalysisRefining (int deckIndex) const
{
    return juce::isPositiveAndBelow (deckIndex, numDecks)
        && deckAt (deckIndex).isAnalysisRefining();
}

bool MainPluginProcessor::hasWaitingDeckAnalysis (int deckIndex) const
{
    return juce::isPositiveAndBelow (deckIndex, numDecks)
        && deckAt (deckIndex).getWaitingAnalysis() != nullptr;
}

TrackAnalysis MainPluginProcessor::getWaitingDeckAnalysis (int deckIndex) const
{
    if (! juce::isPositiveAndBelow (deckIndex, numDecks)) return {};
    const auto waiting = deckAt (deckIndex).getWaitingAnalysis();
    return waiting != nullptr ? *waiting : TrackAnalysis {};
}

void MainPluginProcessor::publishDeckAnalysis (int deckIndex,
                                               std::shared_ptr<const TrackAnalysis> analysis)
{
    if (! juce::isPositiveAndBelow (deckIndex, numDecks) || analysis == nullptr) return;

    // Build the beat grid for this analysis HERE, off the audio thread, and publish
    // it first. Otherwise the audio thread discovers the analysis changed and
    // rebuilds the grid mid-render; makeGrid sorts and copies vectors, so that
    // allocates. StemDeckRtSafety catches exactly this.
    if (auto* tdb = dynamic_cast<TrackDeckBody*> (
            juce::isPositiveAndBelow (deckIndex, (int) channels.size()) && channels[(size_t) deckIndex]
                ? channels[(size_t) deckIndex]->getBody() : nullptr))
    {
        const auto deckAudio = deckAt (deckIndex).getStemAudio (DeckPlayer::fullMixStem);
        const auto& ids = deckIds[(size_t) deckIndex];
        tdb->publishGridForAnalysis (*analysis, deckAudio.get(), analysis.get(),
                                     getFloatParam (ids.bpm),
                                     getFloatParam (ids.beatOffset),
                                     getFloatParam (ids.downbeat),
                                     (int) std::round (getFloatParam (ids.tempoInterp)),
                                     (int) std::round (getFloatParam (ids.syncMode)),
                                     warpMarkersForGrid (deckIndex),
                                     warpMarkerRevision[(size_t) deckIndex].load (
                                         std::memory_order_relaxed),
            syncRules());
    }

    // Atomic publish, picked up on the next block. No audio interruption.
    deckAt (deckIndex).setRefinedAnalysis (analysis);
}

void MainPluginProcessor::applyWaitingDeckAnalyses()
{
    stemProvider.setNeuralHold (isMasterRecording() || isIntentCaptureActive());
    refreshStemFocusPoints();
    jassert (juce::MessageManager::getInstanceWithoutCreating() == nullptr
             || juce::MessageManager::getInstance()->isThisTheMessageThread());
    for (int deck = 0; deck < numDecks; ++deck)
        if (hasWaitingDeckAnalysis (deck) && ! isDeckAnalysisSwapHeld (deck))
            applyWaitingDeckAnalysis (deck);
}

bool MainPluginProcessor::applyWaitingDeckAnalysis (int deckIndex)
{
    if (! juce::isPositiveAndBelow (deckIndex, numDecks)) return false;
    // A swap inside a take cannot be replayed: the take records no point where the
    // analysis changed. The performer keeps the grid they started on.
    if (isMasterRecording() || isIntentCaptureActive()) return false;

    auto waiting = deckAt (deckIndex).takeWaitingAnalysis();
    if (waiting.analysis == nullptr) return false;

    // The deck may have been cleared or given another song while this waited.
    const auto audio = deckAt (deckIndex).getLoadedAudio();
    if (audio == nullptr || audio.get() != waiting.source || audio->path != waiting.path)
        return false;

    // The tempo knob moves with the analysis unless it was set by hand. It used to
    // keep the quick first tempo after the neural one landed, so on a song's first
    // load Strict took it for a tempo typed in and did not follow the song's beats.
    // Before publishing, like pinDeckAnalysisVersion, so the new grid uses it.
    if (const float before = getDeckAnalysis (deckIndex).detectedBpm;
        before > 1.0f && waiting.analysis->detectedBpm > 1.0f
        && std::abs (getFloatParam (deckIds[(size_t) deckIndex].bpm) - juce::jlimit (40.0f, 240.0f, before)) < 0.011f)
        if (auto* bpm = dynamic_cast<juce::AudioParameterFloat*> (
                apvts.getParameter (deckIds[(size_t) deckIndex].bpm)))
            bpm->setValueNotifyingHost (bpm->convertTo0to1 (juce::jlimit (40.0f, 240.0f, waiting.analysis->detectedBpm)));
    publishDeckAnalysis (deckIndex, waiting.analysis);
    logPerformanceEvent (recordingSampleCounter.load (std::memory_order_relaxed),
                         "analysis_version", deckNameFor (deckIndex), "full_mix",
                         juce::String ((int) waiting.analysis->analysisVersion), waiting.path,
                         "Neural analysis applied");
    return true;
}

void MainPluginProcessor::recordDeckAnalysisVersions (int onlyDeck, std::uint64_t knownHash)
{
    // Into the take's intent stream: which analysis of which material each channel
    // starts on (schema §6.2). A replay pins exactly this version, whatever the cache
    // has learned since. Dispatched, so it is stamped on the take clock and applied
    // live too, where it is a no-op (the channel already plays that version).
    if (! isIntentCaptureActive()) return;
    for (int deck = 0; deck < numDecks; ++deck)
    {
        if (onlyDeck >= 0 && deck != onlyDeck) continue;
        const auto audio = deckAt (deck).getLoadedAudio();
        const auto channel = channelIdForSlot (deck);
        if (audio == nullptr || audio->path.isEmpty() || channel < 0) continue;
        stemdeck::events::Event e;
        e.type = stemdeck::events::EventType::trackLoad;
        e.scope = channelScope (channel);
        e.trackLoad.stemLane = stemdeck::events::StemLane::none;
        e.trackLoad.contentHash = knownHash != 0 && onlyDeck == deck ? knownHash : AnalysisCache::hashFile64 (juce::File (audio->path));
        e.trackLoad.analysisVersion = getDeckAnalysis (deck).analysisVersion;
        eventDispatcher->dispatch (e);
        // Then the stem set it plays, so a replay does not load stems cached since.
        // After the trackLoad: a load releases the tier pin. Live this is a no-op.
        eventDispatcher->dispatchParam (channelScope (channel), stemdeck::events::ParamId::stemTier,
                                        (double) getDeckStemTier (deck));
    }
}

void MainPluginProcessor::applyStemTierEvent (const stemdeck::events::Event& e)
{
    if (e.scope.kind != stemdeck::events::ScopeKind::channel) return;
    const int deck = channelSlotForId (e.scope.channel);
    const int tier = juce::roundToInt (e.param.value);
    if (! juce::isPositiveAndBelow (deck, numDecks) || ! juce::isPositiveAndBelow (tier, 4)) return;
    if (getDeckStemTier (deck) == tier) return;              // live, or already right
    // Full and neural-partial have no pin: the cached full set is what plays. A partial
    // take therefore replays on the full set, not exactly (the windows are not stored).
    if (tier == stemTierFull || tier == stemTierNeuralPartial) return;
    // The pin allocates and locks: message thread or an offline render only.
    if (! (juce::MessageManager::existsAndIsCurrentThread() || isNonRealtime()))
    { ++stemTierReplayMisses; return; }
    pinDeckStemTier (deck, tier);
    if (getPinnedDeckStemTier (deck) != tier) ++stemTierReplayMisses;
}

void MainPluginProcessor::applyTrackLoadEvent (const stemdeck::events::Event& e)
{
    if (e.scope.kind != stemdeck::events::ScopeKind::channel) return;
    const int deck = channelSlotForId (e.scope.channel);
    if (! juce::isPositiveAndBelow (deck, numDecks) || e.trackLoad.analysisVersion == 0) return;
    const auto audio = deckAt (deck).getLoadedAudio();
    // Only pin the material the event names; a different song on this channel is
    // not the take's, and is left alone.
    if (audio == nullptr || audio->path.isEmpty()
        || AnalysisCache::hashFile64 (juce::File (audio->path)) != e.trackLoad.contentHash)
        return;
    if (getDeckAnalysis (deck).analysisVersion == e.trackLoad.analysisVersion) return;
    pinDeckAnalysisVersion (deck, e.trackLoad.analysisVersion);
}

bool MainPluginProcessor::pinDeckAnalysisVersion (int deckIndex, uint32_t analysisVersion)
{
    if (! juce::isPositiveAndBelow (deckIndex, numDecks) || analysisVersion == 0) return false;
    const auto audio = deckAt (deckIndex).getLoadedAudio();
    if (audio == nullptr || audio->path.isEmpty()) return false;

    auto pinned = std::make_shared<TrackAnalysis>();
    if (! analysisCache.lookup (AnalysisCache::hashFile (juce::File (audio->path)),
                                *pinned, analysisVersion)
        || pinned->analysisVersion != analysisVersion)
        return false;

    // The replay is on this version now; a newer result must not land on top of it.
    deckAt (deckIndex).clearWaitingAnalysis();
    // Loading sets the deck tempo from the analysis it loaded (onAnalysisReady).
    // Set it BEFORE publishing so the grid built below already uses it; a later
    // async rebuild would leave the first replayed blocks on a stale grid.
    // The load before this pin used the cache's NEWEST version, so put the tempo
    // back to what loading this version set. Without it the replay ran at the
    // newer tempo on the older grid and differed from the take from the first block.
    // A tempo the performer set by hand is restored by the session state after this.
    if (pinned->detectedBpm > 1.0f)
        if (auto* bpm = dynamic_cast<juce::AudioParameterFloat*> (
                apvts.getParameter (deckIds[(size_t) deckIndex].bpm)))
            bpm->setValueNotifyingHost (bpm->convertTo0to1 (juce::jlimit (40.0f, 240.0f, pinned->detectedBpm)));
    publishDeckAnalysis (deckIndex, std::move (pinned));
    return true;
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
        // A song loaded during a take is heard from the first block after this
        // publication. Publish between callbacks (the host holds the callback lock while
        // it renders) and put its trackLoad in the stream in the same gap, so the event
        // is stamped at the block that first plays it. Its analysis version is not known
        // yet (0); a second trackLoad names it when the analysis lands. The hash is read
        // before the lock: it reads the file.
        const bool capturing = stemLaneIndex == DeckPlayer::fullMixStem && isIntentCaptureActive();
        const auto hash = capturing ? AnalysisCache::hashFile64 (juce::File (audio->path)) : std::uint64_t {};
        {
            const juce::ScopedLock audioLock (getCallbackLock());
            deckAt (deckIndex).setStemAudio (stemLaneIndex, audio);
            if (stemLaneIndex == DeckPlayer::fullMixStem)
            {
                deckAt (deckIndex).seekStart();
                publishedSourceGeneration[(size_t) deckIndex].store (generation, std::memory_order_release);
                if (getPinnedDeckStemTier (deckIndex) == stemTierFast) installFastStemLanes (deckIndex);
            }
            if (capturing && channelIdForSlot (deckIndex) >= 0)
            {
                stemdeck::events::Event e;
                e.type = stemdeck::events::EventType::trackLoad;
                e.scope = stemdeck::processor_detail::channelScope (channelIdForSlot (deckIndex));
                e.trackLoad.stemLane = stemdeck::events::StemLane::none;
                e.trackLoad.contentHash = hash;
                e.trackLoad.analysisVersion = 0;   // the audio, before its analysis
                eventDispatcher->dispatch (e);
            }
        }
        setStatePathProperty (deckStemPathProperty (deckIndex, stemLaneIndex), path);
        releaseFreedMemorySoon();   // the song this replaced
        logPerformanceEvent (recordingSampleCounter.load (std::memory_order_relaxed), stemdeck::perflog::trackLoaded,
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

        // The grid it plays on changes here: publish between callbacks with its
        // trackLoad, so the event is stamped at the block that first uses it.
        const auto loadedHash = isIntentCaptureActive() ? AnalysisCache::hashFile64 (juce::File (path)) : std::uint64_t {};
        {
            const juce::ScopedLock audioLock (getCallbackLock());
            deckAt (deckIndex).setRefinedAnalysis (analysis);
            recordDeckAnalysisVersions (deckIndex, loadedHash);   // a song loaded mid-take, into the stream
        }
        // A song loaded during a take runs on this version until the take ends.
        logPerformanceEvent (recordingSampleCounter.load (std::memory_order_relaxed),
                             "analysis_version", deckNameFor (deckIndex), "full_mix",
                             juce::String ((int) analysis->analysisVersion), path,
                             "Analysis at load");
        // A reopened project keeps the tempo it was saved with, a nudge included; until
        // 2026-12-17 the analysis landing after the reopen put the analysed tempo back.
        // Only a knob still at its default (a project saved before the song had a tempo)
        // takes the analysed one.
        if (analysis->detectedBpm > 1.0f)
            if (auto* bpm = dynamic_cast<juce::AudioParameterFloat*> (apvts.getParameter (deckPrefix (deckIndex) + "Bpm")))
                if (allowNeuralRefinement || std::abs (bpm->get() - bpm->convertFrom0to1 (static_cast<juce::AudioProcessorParameter*> (bpm)->getDefaultValue())) < 1.0e-4f)
                    bpm->setValueNotifyingHost (bpm->convertTo0to1 (juce::jlimit (40.0f, 240.0f, analysis->detectedBpm)));
        // The channel plays on a grid built for this song. Only a tempo change used to
        // ask for one, so a reopened project (its saved tempo stands) kept the empty
        // 120 BPM grid: a 125 BPM song ran at 128/120 and nothing lined up (2026-12-22).
        gridPublishNeeded[(size_t) deckIndex].store (true, std::memory_order_release);
        triggerAsyncUpdate();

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
            if (analysisCache.lookup (hash, out) && out.durationSeconds > 0.0)
                return;   // (no length: a damaged pre-2026-12-11 row, see analyseInto)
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
            analysisCache.storeAsNextVersion (hash, out);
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
        logPerformanceEvent (recordingSampleCounter.load (std::memory_order_relaxed), stemdeck::perflog::cueJump,
                             deckNameFor (deckIndex), "cue", "start", getDeckPath (deckIndex));
    }
}

// ── Stem tier (what a take replays) ─────────────────────────────────────────
int MainPluginProcessor::getDeckStemTier (int deckIndex) const
{
    if (! juce::isPositiveAndBelow (deckIndex, numDecks)) return stemTierNone;
    const auto lane = deckAt (deckIndex).getStemAudio (DeckPlayer::drumsStem);
    if (lane == nullptr) return stemTierNone;
    if (lane->progressive == nullptr) return stemTierFull;
    for (const auto& window : lane->progressive->windows)
        if (! window->fast) return stemTierNeuralPartial;
    return stemTierFast;
}

void MainPluginProcessor::pinDeckStemTier (int deckIndex, int tier)
{
    if (! juce::isPositiveAndBelow (deckIndex, numDecks)) return;
    pinnedStemTier[(size_t) deckIndex].store (tier < 0 ? 0 : tier + 1);
    if (tier == stemTierFast) installFastStemLanes (deckIndex);
    else if (tier == stemTierNone)
    {
        for (int lane = 1; lane < DeckPlayer::numStemLanes; ++lane)
        {
            deckLoadGeneration[(size_t) deckIndex][(size_t) lane].fetch_add (1, std::memory_order_relaxed);
            deckAt (deckIndex).setStemAudio (lane, {});
        }
    }
}

// Fast-tier lanes with no windows yet: at unity they play the original exactly;
// with a stem moved, a non-realtime render computes each window it reaches
// (DeckPlayer::fillFastTierOffline), bit-exact to the ones live playback made.
void MainPluginProcessor::installFastStemLanes (int deckIndex)
{
    const auto original = deckAt (deckIndex).getLoadedAudio();
    if (original == nullptr) return;   // installed when the song publishes
    if (const auto current = deckAt (deckIndex).getStemAudio (DeckPlayer::drumsStem);
        current && current->progressive && current->progressive->fastTier && current->originalMix == original)
        return;
    auto buffer = std::make_shared<ProgressiveStemBuffer>();
    buffer->sampleRate = original->sourceSampleRate;
    buffer->fastTier = true;
    buffer->finalise();
    for (int lane = 1; lane < DeckPlayer::numStemLanes; ++lane)
    {
        auto audio = std::make_shared<DeckPlayer::LoadedAudio>();
        audio->audio.setSize (2, 1); audio->audio.clear();
        audio->logicalLengthSamples = original->numSourceSamples();
        audio->sourceSampleRate = original->sourceSampleRate;
        audio->progressive = buffer;
        audio->progressiveStem = lane - 1;
        audio->originalMix = original;
        audio->displayName = DeckPlayer::stemLaneLabel (lane);
        const juce::ScopedLock audioLock (getCallbackLock());
        deckAt (deckIndex).setStemAudio (lane, std::move (audio));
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
