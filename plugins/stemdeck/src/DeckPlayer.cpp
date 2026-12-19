#include "DeckPlayer.h"
#include "Interpolation.h"
#include "RealTimeStemSeparator.h"

juce::String DeckPlayer::stemLaneId (int laneIndex)
{
    switch (juce::jlimit (0, numStemLanes - 1, laneIndex))
    {
        case fullMixStem: return "Full";
        case drumsStem:   return "Drums";
        case bassStem:    return "Bass";
        case musicStem:   return "Music";
        case vocalsStem:  return "Vocals";
        default:          break;
    }

    return "Stem";
}

juce::String DeckPlayer::stemLaneLabel (int laneIndex)
{
    switch (juce::jlimit (0, numStemLanes - 1, laneIndex))
    {
        case fullMixStem: return "Full mix";
        case drumsStem:   return "Drums";
        case bassStem:    return "Bass";
        case musicStem:   return "Music";
        case vocalsStem:  return "Vocals";
        default:          break;
    }

    return "Stem";
}

void DeckPlayer::prepare (double sampleRate, int maxBlockSize, int outputChannels)
{
    (void) stemdeck::sincTable(); // initialize the shared lookup before the audio callback
    currentSampleRate = sampleRate;
    preparedMaxBlockSize = juce::jmax (1, maxBlockSize);
    channels = juce::jmax (1, outputChannels);
    eq.prepare (sampleRate, outputChannels);
    filter.prepare (sampleRate);
    for (auto& smoother : stemGainSmoothers)
        smoother.reset (sampleRate, kStemGainGlideSeconds);
    stemGainsPrimed = false;

#if SATTARI_STEMDECK_HAS_RUBBERBAND
    const int maxRubberInputFrames = juce::jmax (preparedMaxBlockSize * 8, preparedMaxBlockSize + 8192);
    rubberBandInput.setSize (channels, maxRubberInputFrames);
    // A tiny device block must not require dozens of discard iterations just to
    // trim startup delay. Scratch is preallocated, never grown in the callback.
    rubberBandOutput.setSize (channels, juce::jmax (preparedMaxBlockSize, 8192));
    rubberBandInputPointers.resize ((size_t) channels);
    rubberBandOutputPointers.resize ((size_t) channels);
    rubberBand = std::make_unique<RubberBand::RubberBandStretcher> (
        currentSampleRate,
        (size_t) channels,
        RubberBand::RubberBandStretcher::OptionProcessRealTime
          | RubberBand::RubberBandStretcher::OptionEngineFiner
          | RubberBand::RubberBandStretcher::OptionPitchHighConsistency
          | RubberBand::RubberBandStretcher::OptionChannelsTogether);
    rubberBand->setMaxProcessSize ((size_t) maxRubberInputFrames);
    for (auto& k : pitched)
    {
        k.input.setSize (channels, maxRubberInputFrames);
        k.output.setSize (channels, rubberBandOutput.getNumSamples());
        k.inputPointers.resize ((size_t) channels);
        k.outputPointers.resize ((size_t) channels);
        k.band = std::make_unique<RubberBand::RubberBandStretcher> (
            currentSampleRate,
            (size_t) channels,
            RubberBand::RubberBandStretcher::OptionProcessRealTime
              | RubberBand::RubberBandStretcher::OptionEngineFiner
              | RubberBand::RubberBandStretcher::OptionPitchHighConsistency
              | RubberBand::RubberBandStretcher::OptionChannelsTogether);
        k.band->setMaxProcessSize ((size_t) maxRubberInputFrames);
    }
    pitchedLane.fill (-1);
    laneStretcher.fill (0);
    resetRubberBand();
#endif
}

void DeckPlayer::reset()
{
    stemBuffering.store (false, std::memory_order_relaxed);
    playheadSamples = 0.0;
    publicPlayheadSamples.store (0.0, std::memory_order_relaxed);
    pendingSeekSamples.store (-1.0, std::memory_order_relaxed);
    manualSyncOffsetSamples = 0.0;
    publicSyncOffsetSamples.store (0.0);
    syncOffsetBeats.store (0.0, std::memory_order_relaxed);
    eq.reset();
    filter.reset();
#if SATTARI_STEMDECK_HAS_RUBBERBAND
    resetRubberBand();
#endif
}

void DeckPlayer::setLoadedAudio (std::shared_ptr<const LoadedAudio> newAudio)
{
    setStemAudio (fullMixStem, std::move (newAudio));
    seekStart();
}

std::shared_ptr<const DeckPlayer::LoadedAudio> DeckPlayer::getLoadedAudio() const
{
    return getStemAudio (fullMixStem);
}

void DeckPlayer::setStemAudio (int laneIndex, std::shared_ptr<const LoadedAudio> newAudio)
{
    if (! juce::isPositiveAndBelow (laneIndex, numStemLanes))
        return;

    const juce::ScopedLock lock (publicationLock);
    retiredAudio.emplace_back();
    retiredAudio.back() = std::atomic_exchange (&loadedAudio[(size_t) laneIndex], std::move (newAudio));
    std::erase_if (retiredAudio, [] (const auto& audio) { return ! audio || audio.use_count() == 1; });
}

void DeckPlayer::collectRetired()
{
    const juce::ScopedLock lock (publicationLock);
    std::erase_if (retiredAudio, [] (const auto& audio) { return ! audio || audio.use_count() == 1; });
    std::erase_if (retiredAnalysis, [] (const auto& old) { return ! old || old.use_count() == 1; });
}

void DeckPlayer::setRefinedAnalysis (std::shared_ptr<const TrackAnalysis> analysis)
{
    const juce::ScopedLock lock (publicationLock);
    retiredAnalysis.emplace_back();
    retiredAnalysis.back() = std::atomic_exchange (&refinedAnalysis, std::move (analysis));
    std::erase_if (retiredAnalysis, [] (const auto& old) { return ! old || old.use_count() == 1; });
}

void DeckPlayer::setWaitingAnalysis (WaitingAnalysis waiting)
{
    const juce::ScopedLock lock (publicationLock);
    waitingAnalysis = std::move (waiting);
}

DeckPlayer::WaitingAnalysis DeckPlayer::takeWaitingAnalysis()
{
    const juce::ScopedLock lock (publicationLock);
    return std::exchange (waitingAnalysis, WaitingAnalysis {});
}

std::shared_ptr<const TrackAnalysis> DeckPlayer::getWaitingAnalysis() const
{
    const juce::ScopedLock lock (publicationLock);
    return waitingAnalysis.analysis;
}

std::shared_ptr<const DeckPlayer::LoadedAudio> DeckPlayer::getStemAudio (int laneIndex) const
{
    return juce::isPositiveAndBelow (laneIndex, numStemLanes)
        ? std::atomic_load (&loadedAudio[(size_t) laneIndex])
        : std::shared_ptr<const LoadedAudio>{};
}

juce::String DeckPlayer::getPath() const
{
    auto audio = getLoadedAudio();
    return audio ? audio->path : juce::String{};
}

juce::String DeckPlayer::getStemPath (int laneIndex) const
{
    auto audio = getStemAudio (laneIndex);
    return audio ? audio->path : juce::String{};
}

void DeckPlayer::seekStart()
{
    stemBuffering.store (false, std::memory_order_relaxed);
    playheadSamples = 0.0;
    publicPlayheadSamples.store (0.0, std::memory_order_relaxed);
    pendingSeekSamples.store (-1.0, std::memory_order_relaxed);
    manualSyncOffsetSamples = 0.0;
    publicSyncOffsetSamples.store (0.0);
    syncOffsetBeats.store (0.0, std::memory_order_relaxed);
#if SATTARI_STEMDECK_HAS_RUBBERBAND
    rubberBandSourceReadSamples = 0.0;
    resetRubberBand();
#endif
}

void DeckPlayer::seekToSamples (double referenceSamples) { queueSeek (referenceSamples, 0.0); }

void DeckPlayer::queueSeek (double referenceSamples, double jumpBeats)
{
    pendingJumpBeats.store (jumpBeats, std::memory_order_release);
    const double target = juce::jmax (0.0, referenceSamples);
    stemPreparationSamples.store (target, std::memory_order_relaxed);
    pendingSeekSamples.store (target, std::memory_order_release);
    // Publish the requested position immediately. In the stopped state process()
    // is intentionally not entered, but the waveform/timer must still retain the
    // user's scrub position instead of repainting from the previous playhead.
    publicPlayheadSamples.store (target, std::memory_order_release);
}

double DeckPlayer::peekSeek (const BeatSyncEngine::PlaybackPlan& plan) const noexcept
{
    const double waiting = pendingSeekSamples.load (std::memory_order_acquire);
    return plan.seekPlaced && waiting != plan.placedSeekSamples ? -1.0 : waiting;
}

double DeckPlayer::takeSeek (const BeatSyncEngine::PlaybackPlan& plan) noexcept
{
    if (! plan.seekPlaced) return pendingSeekSamples.exchange (-1.0, std::memory_order_acq_rel);
    double placed = plan.placedSeekSamples;
    return placed >= 0.0 && pendingSeekSamples.compare_exchange_strong (placed, -1.0, std::memory_order_acq_rel)
         ? plan.placedSeekSamples : -1.0;
}

void DeckPlayer::resumeAt (double referenceSamples, double syncOffset) noexcept
{
    playheadSamples = juce::jmax (0.0, referenceSamples);
    stemPreparationSamples.store (playheadSamples, std::memory_order_relaxed);
    publicPlayheadSamples.store (playheadSamples, std::memory_order_relaxed);
    manualSyncOffsetSamples = syncOffset;
   #if SATTARI_STEMDECK_HAS_RUBBERBAND
    rubberBandActive = false;               // re-primes from the playhead on the next block
   #endif
}

void DeckPlayer::setLoopRegion (double inSamples, double outSamples)
{
    loopInRefSamples.store  (juce::jmax (0.0, inSamples),  std::memory_order_relaxed);
    loopOutRefSamples.store (juce::jmax (0.0, outSamples), std::memory_order_relaxed);
}

void DeckPlayer::clearLoopRegion()
{
    loopActiveFlag.store    (false, std::memory_order_relaxed);
    loopInRefSamples.store  (-1.0, std::memory_order_relaxed);
    loopOutRefSamples.store (-1.0, std::memory_order_relaxed);
}

void DeckPlayer::setLoopActive (bool active)
{
    loopActiveFlag.store (active, std::memory_order_relaxed);
}

void DeckPlayer::beginLoopRoll (double loopLengthSeconds, double sourceRate) noexcept
{
    const double pos = publicPlayheadSamples.load (std::memory_order_relaxed);
    // The loop region lives in reference (source) sample coordinates — same space
    // as setDeckLoopSeconds — so the length must convert with the source SR, not
    // the device SR, otherwise the roll is off-length when device SR != source SR.
    const double refSr = sourceRate > 0.0 ? sourceRate : currentSampleRate;
    const double loopLenSamples = loopLengthSeconds * refSr;
    setLoopRegion (pos, pos + loopLenSamples);
    setLoopActive (true);
    setSlipEnabled (true);
}

void DeckPlayer::endLoopRoll() noexcept
{
    setLoopActive (false);
    setSlipEnabled (false);   // triggers snap-back to shadow position in process()
}

double DeckPlayer::getPlayheadReferenceSamples() const noexcept
{
    return publicPlayheadSamples.load (std::memory_order_relaxed);
}

TrackAnalysis DeckPlayer::analyzeFullMixAroundPlayhead (double windowSeconds) const
{
    auto audio = getLoadedAudio();
    if (! audio || audio->numSourceSamples() <= 1 || audio->sourceSampleRate <= 0.0)
        return {};

    std::array<std::shared_ptr<const LoadedAudio>, numStemLanes> laneAudio;
    for (int lane = 0; lane < numStemLanes; ++lane)
        laneAudio[(size_t) lane] = getStemAudio (lane);

    const double referenceSampleRate = referenceSampleRateFor (laneAudio);
    const double fullMixPosition = getPlayheadReferenceSamples() * audio->sourceSampleRate / referenceSampleRate;
    const int sourceSamples = (int) juce::jmin<juce::int64> (std::numeric_limits<int>::max(),
                                                              audio->numSourceSamples());
    const int windowSamples = juce::jlimit (4096, sourceSamples,
                                           (int) std::round (juce::jlimit (2.0, 24.0, windowSeconds) * audio->sourceSampleRate));
    const int halfWindow = windowSamples / 2;
    const int startSample = juce::jlimit (0, juce::jmax (0, sourceSamples - windowSamples),
                                         (int) std::round (fullMixPosition) - halfWindow);

    const int sourceChannels = audio->streamed != nullptr ? audio->streamed->numChannels()
                                                          : audio->audio.getNumChannels();
    juce::AudioBuffer<float> window (juce::jmax (1, sourceChannels), windowSamples);
    for (int ch = 0; ch < window.getNumChannels(); ++ch)
        for (int i = 0; i < windowSamples; ++i)
            window.setSample (ch, i, readInterpolated (*audio, ch, startSample + i));

    return TrackAnalyzer::analyze (window, audio->sourceSampleRate);
}

float DeckPlayer::playbackLaneGain (const LoadedAudio& audio, int lane,
                                    const std::array<float, numStemLanes>& gains)
{
    const float gain = juce::jlimit (0.0f, 3.0f, gains[(size_t) lane]);
    // While preparing: original + (desired gain - unity) * isolated component.
    // At unity this is an exact original-mix bypass, not a second copy of it.
    return audio.progressive && ! audio.progressive->directStemPlayback
        ? (gain - 1.0f) * juce::jlimit (0.0f, 3.0f, gains[fullMixStem]) : gain;
}

bool DeckPlayer::requiresPreparedLane (const LoadedAudio& audio, int lane,
                                       const std::array<float, numStemLanes>& gains)
{
    return (audio.progressive || audio.streamed) && std::abs (playbackLaneGain (audio, lane, gains)) > 0.00001f;
}

bool DeckPlayer::preparedLaneAt (const LoadedAudio& audio, double position,
                                 const StreamReadView& view)
{
    if (audio.progressive)
        return audio.progressive->directStemPlayback
            ? audio.progressive->hasReadCoverage (position, audio.numSourceSamples())
            : audio.progressive->find (position) != nullptr;
    if (! audio.streamed) return true;
    return view.covering (position, audio.numSourceSamples()) != nullptr;
}

bool DeckPlayer::preparedAt (double referencePosition, double referenceSampleRate,
                              const std::array<std::shared_ptr<const LoadedAudio>, numStemLanes>& lanes,
                              const std::array<float, numStemLanes>& gains, const StreamReadViews& views)
{
    const ProgressiveStemBuffer* lastChecked = nullptr;
    double lastRate = 0.0;
    juce::int64 lastLength = 0;
    for (int lane = 0; lane < numStemLanes; ++lane)
    {
        const auto& audio = lanes[(size_t) lane];
        if (! audio || ! requiresPreparedLane (*audio, lane, gains)) continue;
        if (audio->progressive && audio->progressive.get() == lastChecked && audio->sourceSampleRate == lastRate
            && audio->numSourceSamples() == lastLength) continue;
        const auto position = wrapPosition (referencePosition * audio->sourceSampleRate / referenceSampleRate,
                                             (double) audio->numSourceSamples());
        if (! preparedLaneAt (*audio, position, views[(size_t) lane]))
            return false;
        lastChecked = audio->progressive.get();
        lastRate = audio->sourceSampleRate;
        lastLength = audio->numSourceSamples();
    }
    return true;
}

float DeckPlayer::previewDryWeight (const LoadedAudio& mix, double position, double nowMs,
                                    const std::array<std::shared_ptr<const LoadedAudio>, numStemLanes>& lanes,
                                    const std::array<float, numStemLanes>& gains)
{
    // Never resurrect a cut component by falling back to the unseparated mix.
    // At unity the original remains uninterrupted. With cuts, the whole deck
    // fades to silence at unavailable edges until separation coverage returns.
    float weight = 1.0f;
    for (int lane = 1; lane < numStemLanes; ++lane)
    {
        const auto& audio = lanes[(size_t) lane];
        if (! audio || ! audio->progressive || audio->progressive->directStemPlayback
            || gains[(size_t) lane] >= 1.0f) continue;
        const auto p = position * audio->sourceSampleRate / mix.sourceSampleRate;
        const auto blend = audio->progressive->blendAt (p, nowMs);
        if (blend.n == nullptr && blend.f == nullptr) return 0.0f;
        weight = juce::jmin (weight, blend.cover);
    }
    return weight;
}

float DeckPlayer::readInterpolated (const LoadedAudio& audio, int channel, double position, double nowMs,
                                    const StreamReadView* view)
{
    if (audio.progressive)
    {
        if (audio.progressive->directStemPlayback)
            return audio.progressive->sampleAt (audio.progressiveStem, channel, position, audio.numSourceSamples(), nowMs);
        const auto blend = audio.progressive->blendAt (position, nowMs);
        if (blend.n == nullptr && blend.f == nullptr) return 0.0f; // no correction outside prepared coverage
        // Put the model's reconstruction residual in Music so muting all four
        // components removes the original too, rather than leaving ghost audio.
        // The residual is linear, so a neural window blended over a fast one
        // still leaves the four lanes summing to the original.
        const bool residual = audio.progressiveStem == 2 && audio.originalMix;
        const float original = residual ? readInterpolated (*audio.originalMix, channel,
            position * audio.originalMix->sourceSampleRate / audio.sourceSampleRate, nowMs) : 0.0f;
        auto component = [&] (const ProgressiveStemBuffer::Window& window)
        {
            float v = ProgressiveStemBuffer::sample (window, audio.progressiveStem, channel, position);
            if (residual)
            {
                v += original;
                for (int stem = 0; stem < 4; ++stem)
                    v -= ProgressiveStemBuffer::sample (window, stem, channel, position);
            }
            return v;
        };
        float value = 0.0f;
        if (blend.n != nullptr && blend.a > 0.0f) value += blend.a * component (*blend.n);
        if (blend.f != nullptr && blend.a < 1.0f) value += (1.0f - blend.a) * component (*blend.f);
        return value * blend.cover;
    }
    if (audio.streamed != nullptr)
    {
        if (view != nullptr)
            if (const auto* available = view->covering (position, audio.numSourceSamples()))
                return stemdeck::readSinc (*available->audio, channel, position - available->start);
        return audio.streamed->readInterpolated (channel, position);
    }

    // 16-tap Blackman-windowed sinc (see Interpolation.h): near-transparent
    // sample-rate conversion and granular reads, and still bit-exact when the
    // position lands on an integer sample (sinc(0) is a unit delta), so
    // matched-rate no-stretch playback remains a pass-through.
    return stemdeck::readSinc (audio.audio, channel, position);
}

double DeckPlayer::wrapPosition (double position, double length)
{
    if (length <= 1.0)
        return 0.0;

    auto wrapped = std::fmod (position, length);
    if (wrapped < 0.0)
        wrapped += length;
    return wrapped;
}

float DeckPlayer::hannWindow (double phase, double size)
{
    if (size <= 1.0 || phase < 0.0 || phase >= size)
        return 0.0f;

    return (float) (0.5 - 0.5 * std::cos (juce::MathConstants<double>::twoPi * phase / (size - 1.0)));
}

double DeckPlayer::referenceSampleRateFor (const std::array<std::shared_ptr<const LoadedAudio>, numStemLanes>& laneAudio)
{
    for (const auto& audio : laneAudio)
        if (audio && audio->sourceSampleRate > 0.0 && audio->numSourceSamples() > 1)
            return audio->sourceSampleRate;

    return 44100.0;
}

double DeckPlayer::longestReferenceLengthFor (const std::array<std::shared_ptr<const LoadedAudio>, numStemLanes>& laneAudio,
                                             double referenceSampleRate)
{
    double longest = 0.0;
    for (const auto& audio : laneAudio)
    {
        if (! audio || audio->numSourceSamples() <= 1 || audio->sourceSampleRate <= 0.0)
            continue;

        const double lengthInReferenceSamples = (double) audio->numSourceSamples() * referenceSampleRate / audio->sourceSampleRate;
        longest = juce::jmax (longest, lengthInReferenceSamples);
    }

    return longest;
}

#if SATTARI_STEMDECK_HAS_RUBBERBAND
void DeckPlayer::resetRubberBand()
{
    if (rubberBand)
        rubberBand->reset();

    rubberBandNeedsReset = false;
    rubberBandNeedsPrime = true;
    rubberBandDiscard = 0;
    rubberBandLastTempoRatio = -1.0;
    rubberBandLastPitchRatio = -1.0;
    rubberBandInput.clear();
    rubberBandOutput.clear();
    for (auto& k : pitched)
    {
        if (k.band) k.band->reset();
        k.lastPitchRatio = -1.0;
        k.discard = 0;
        k.input.clear();
        k.output.clear();
    }
}

bool DeckPlayer::fillRubberBandInput (int numFrames,
                                      const std::array<std::shared_ptr<const LoadedAudio>, numStemLanes>& laneAudio,
                                      const StreamReadViews& readViews,
                                      double referenceSampleRate,
                                      double sourceLength,
                                      std::array<float, numStemLanes>& stemLaneGains)
{
    const int frames = juce::jlimit (0, rubberBandInput.getNumSamples(), numFrames);
    const double referenceStep = referenceSampleRate / currentSampleRate;

    // Never feed unavailable PCM into a time stretcher: doing so consumes the
    // source timeline and contaminates future output even after coverage arrives.
    double probe = rubberBandSourceReadSamples;
    for (int i = 0; i < frames; ++i, probe = foldIntoLoop (probe + referenceStep, rubberBandLoop))
    {
        const auto position = wrapPosition (probe, sourceLength);
        if (! preparedAt (position,
                          referenceSampleRate, laneAudio, stemLaneGains, readViews))
        {
            stemPreparationSamples.store (position, std::memory_order_relaxed);
            return false;
        }
    }
    rubberBandInput.clear (0, frames);
    for (int k = 0; k < kPitchedStretchers; ++k)
        if (pitchedLane[(size_t) k] >= 0) pitched[(size_t) k].input.clear (0, frames);

    for (int i = 0; i < frames; ++i)
    {
        advanceStemGains (stemLaneGains);
        const double sourceReferencePosition = wrapPosition (rubberBandSourceReadSamples, sourceLength);

        for (int lane = 0; lane < numStemLanes; ++lane)
        {
            const auto& laneData = laneAudio[(size_t) lane];
            if (! laneData || laneData->numSourceSamples() <= 1)
                continue;

            const float laneGain = playbackLaneGain (*laneData, lane, stemLaneGains);
            if (std::abs (laneGain) <= 0.00001f)
                continue;

            const double lanePosition = wrapPosition (sourceReferencePosition * laneData->sourceSampleRate / referenceSampleRate,
                                                      (double) laneData->numSourceSamples());

            const int laneChannels = laneData->progressive != nullptr ? 2 : laneData->streamed != nullptr ? laneData->streamed->numChannels()
                                                                   : laneData->audio.getNumChannels();
            const float safeGain = laneGain * (lane == fullMixStem
                ? previewDryWeight (*laneData, lanePosition, renderTimestampMs, laneAudio, stemLaneGains) : 1.0f);
            const float left = safeGain * readInterpolated (*laneData, 0, lanePosition, renderTimestampMs, &readViews[(size_t) lane]);
            const float right = safeGain * readInterpolated (*laneData, laneChannels > 1 ? 1 : 0, lanePosition, renderTimestampMs, &readViews[(size_t) lane]);

            const int to = laneStretcher[(size_t) lane];
            auto& input = to > 0 ? pitched[(size_t) to - 1].input : rubberBandInput;
            input.addSample (0, i, left);
            if (channels > 1)
                input.addSample (1, i, right);
            for (int ch = 2; ch < channels; ++ch)
                input.addSample (ch, i, 0.5f * (left + right));
        }

        rubberBandSourceReadSamples = foldIntoLoop (rubberBandSourceReadSamples + referenceStep, rubberBandLoop);
        if (rubberBandSourceReadSamples >= sourceLength)
            rubberBandSourceReadSamples = wrapPosition (rubberBandSourceReadSamples, sourceLength);
    }
    return true;
}

bool DeckPlayer::renderWithRubberBand (juce::AudioBuffer<float>& destination,
                                       int startSample,
                                       int numSamples,
                                       float linearGain,
                                       float preFaderGain,
                                       float lowDb,
                                       float midDb,
                                       float highDb,
                                       float filterControl,
                                       const TimePitchDecision& timePitch,
                                       std::array<float, numStemLanes>& stemLaneGains,
                                       const BeatSyncEngine::PlaybackPlan& beatSyncPlan,
                                       const std::array<std::shared_ptr<const LoadedAudio>, numStemLanes>& laneAudio,
                                       const StreamReadViews& readViews,
                                       double referenceSampleRate,
                                       double sourceLength,
                                       juce::AudioBuffer<float>* preFaderCapture)
{
    if (! rubberBand || ! timePitch.pitchPreservingActive || numSamples <= 0)
        return false;

    // Publish this path's latency so the host can keep key-locked decks phase-aligned
    // with un-key-locked ones (see MainPluginProcessor::refreshLatencyCompensation).
    // File-backed decks can read ahead. Pad + trim internally, so the audible
    // timeline has no startup delay for the mixer to compensate a second time.
    timeStretchLatency.store (0, std::memory_order_relaxed);

    const double tempoRatio = juce::jlimit (0.25, 4.0, (double) timePitch.tempoRatio);
    double correctedTempo = tempoRatio;
    const double pitchRatio = juce::jlimit (0.25, 4.0, (double) timePitch.pitchRatio);

    if (! rubberBandActive)
    {
        rubberBandActive = true;
        rubberBandSourceReadSamples = publicPlayheadSamples.load (std::memory_order_relaxed);
        playheadSamples = rubberBandSourceReadSamples;
        resetRubberBand();
    }

    // Consume any pending user seek here too — the RubberBand path returns before
    // the granular seek-consume block, so otherwise a hot-cue/beat jump would be
    // dropped and fire stale later. seekTarget is in reference samples.
    {
        const double seekTarget = takeSeek (beatSyncPlan);
        consumedSeekSamples = seekTarget;
        if (seekTarget >= 0.0)
        {
            rubberBandSourceReadSamples = wrapPosition (seekTarget, sourceLength);
            playheadSamples = rubberBandSourceReadSamples;
            manualSyncOffsetSamples = beatSyncPlan.syncEnabled
                                   && beatSyncPlan.hasLockedSourcePosition
                ? seekTarget - beatSyncPlan.lockedSourcePositionSamples
                : 0.0;
            resetRubberBand();
            if (slipShadowSamples >= 0.0)
                slipShadowSamples = seekTarget;
        }
    }

    rubberBandLoop = readLoopWindow();
    publicSyncOffsetSamples.store (manualSyncOffsetSamples, std::memory_order_relaxed);
    if (beatSyncPlan.syncEnabled && beatSyncPlan.hasLockedSourcePosition)
    {
        const double locked = foldIntoLoop (wrapPosition (beatSyncPlan.lockedSourcePositionSamples
                                                           + manualSyncOffsetSamples,
                                                           sourceLength), rubberBandLoop);
        const double audible = foldIntoLoop (wrapPosition (playheadSamples, sourceLength), rubberBandLoop);
        const bool bothInLoop = rubberBandLoop.active && locked >= rubberBandLoop.in && audible >= rubberBandLoop.in;
        const double modulus = bothInLoop ? rubberBandLoop.out - rubberBandLoop.in : sourceLength;
        const double delta = std::remainder (locked - audible, modulus);
        // Slew small phase errors; only an explicit transport discontinuity may
        // reset the stretcher. Never repeatedly reset an unprimed read-ahead cursor.
        if (std::abs (delta) > referenceSampleRate * 0.5)
        {
            rubberBandSourceReadSamples = locked;
            playheadSamples = locked;
            resetRubberBand();
        }
        else
            correctedTempo *= 1.0 + juce::jlimit (-0.02, 0.02,
                delta / (referenceSampleRate * 0.5));
    }

    if (rubberBandNeedsReset)
        resetRubberBand();

    const double timeRatio = juce::jlimit (0.25, 4.0, 1.0 / correctedTempo);
    const bool retime = std::abs (timeRatio - rubberBandLastTempoRatio) > 0.0001;

    if (retime)
    {
        rubberBand->setTimeRatio (timeRatio);
        rubberBandLastTempoRatio = timeRatio;
    }

    if (std::abs (pitchRatio - rubberBandLastPitchRatio) > 0.0001)
    {
        rubberBand->setPitchScale (pitchRatio);
        rubberBandLastPitchRatio = pitchRatio;
    }

    // The pitched stems' stretchers: the same tempo, each its own stem's pitch.
    for (int k = 0; k < kPitchedStretchers; ++k)
    {
        auto& p = pitched[(size_t) k];
        if (pitchedLane[(size_t) k] < 0 || ! p.band) continue;
        if (retime) p.band->setTimeRatio (timeRatio);
        if (std::abs (pitchedRatio[(size_t) k] - p.lastPitchRatio) > 0.0001)
        {
            p.band->setPitchScale (pitchedRatio[(size_t) k]);
            p.lastPitchRatio = pitchedRatio[(size_t) k];
        }
        for (int ch = 0; ch < channels; ++ch)
        {
            p.outputPointers[(size_t) ch] = p.output.getWritePointer (ch);
            p.inputPointers[(size_t) ch] = p.input.getReadPointer (ch);
        }
    }

    for (int ch = 0; ch < channels; ++ch)
    {
        rubberBandOutputPointers[(size_t) ch] = rubberBandOutput.getWritePointer (ch);
        rubberBandInputPointers[(size_t) ch] = rubberBandInput.getReadPointer (ch);
    }

    if (rubberBandNeedsPrime)
    {
        // Each stretcher takes its own start pad and drops its own start delay, so
        // every one's output begins at the same input sample.
        rubberBandNeedsPrime = false;
        rubberBandInput.clear();
        int padding = (int) rubberBand->getPreferredStartPad();
        rubberBandDiscard = (int) rubberBand->getStartDelay();
        while (padding > 0)
        {
            const int n = juce::jmin (padding, rubberBandInput.getNumSamples());
            rubberBand->process (rubberBandInputPointers.data(), (size_t) n, false);
            padding -= n;
        }
        for (int k = 0; k < kPitchedStretchers; ++k)
        {
            auto& p = pitched[(size_t) k];
            if (pitchedLane[(size_t) k] < 0 || ! p.band) continue;
            p.input.clear();
            int pad = (int) p.band->getPreferredStartPad();
            p.discard = (int) p.band->getStartDelay();
            while (pad > 0)
            {
                const int n = juce::jmin (pad, p.input.getNumSamples());
                p.band->process (p.inputPointers.data(), (size_t) n, false);
                pad -= n;
            }
        }
    }

    // The fewest frames every stretcher in use can give, and whether any still has its
    // start delay to drop.
    const auto ready = [&]
    {
        int least = rubberBand->available();
        for (int k = 0; k < kPitchedStretchers; ++k)
            if (pitchedLane[(size_t) k] >= 0 && pitched[(size_t) k].band)
                least = juce::jmin (least, pitched[(size_t) k].band->available());
        return least;
    };
    const auto dropping = [&]
    {
        bool any = rubberBandDiscard > 0;
        for (int k = 0; k < kPitchedStretchers; ++k)
            any = any || (pitchedLane[(size_t) k] >= 0 && pitched[(size_t) k].discard > 0);
        return any;
    };
    int available = ready();
    int safety = 0;
    bool unavailableInput = false;
    while ((available < numSamples || dropping()) && safety++ < 32)
    {
        bool dropped = false;
        if (rubberBandDiscard > 0)
            if (const int a = rubberBand->available(); a > 0)
            {
                const int n = juce::jmin (a, rubberBandDiscard, rubberBandOutput.getNumSamples());
                rubberBandDiscard -= (int) rubberBand->retrieve (rubberBandOutputPointers.data(), (size_t) n);
                dropped = true;
            }
        for (int k = 0; k < kPitchedStretchers; ++k)
        {
            auto& p = pitched[(size_t) k];
            if (pitchedLane[(size_t) k] < 0 || ! p.band || p.discard <= 0) continue;
            if (const int a = p.band->available(); a > 0)
            {
                const int n = juce::jmin (a, p.discard, p.output.getNumSamples());
                p.discard -= (int) p.band->retrieve (p.outputPointers.data(), (size_t) n);
                dropped = true;
            }
        }
        if (dropped) { available = ready(); continue; }
        int requested = (int) rubberBand->getSamplesRequired();
        for (int k = 0; k < kPitchedStretchers; ++k)
            if (pitchedLane[(size_t) k] >= 0 && pitched[(size_t) k].band)
                requested = juce::jmax (requested, (int) pitched[(size_t) k].band->getSamplesRequired());
        const int untilWrap = juce::jmax (1, (int) std::ceil (
            (sourceLength - rubberBandSourceReadSamples) * currentSampleRate / referenceSampleRate));
        const int framesToFeed = juce::jmin (untilWrap,
            juce::jlimit (1, rubberBandInput.getNumSamples(), requested > 0 ? requested : preparedMaxBlockSize));
        if (! fillRubberBandInput (framesToFeed, laneAudio, readViews, referenceSampleRate, sourceLength, stemLaneGains))
        {
            unavailableInput = true;
            break;
        }

        for (int ch = 0; ch < channels; ++ch)
            rubberBandInputPointers[(size_t) ch] = rubberBandInput.getReadPointer (ch);

        rubberBand->process (rubberBandInputPointers.data(), (size_t) framesToFeed, false);
        for (int k = 0; k < kPitchedStretchers; ++k)
            if (pitchedLane[(size_t) k] >= 0 && pitched[(size_t) k].band)
                pitched[(size_t) k].band->process (pitched[(size_t) k].inputPointers.data(), (size_t) framesToFeed, false);
        available = ready();
        if (available < 0)
            break;
    }

    rubberBandOutput.clear();
    const int framesRetrieved = available > 0 && ! dropping()
        ? (int) rubberBand->retrieve (rubberBandOutputPointers.data(), (size_t) juce::jmin (available, numSamples))
        : 0;
    for (int k = 0; k < kPitchedStretchers; ++k)
    {
        auto& p = pitched[(size_t) k];
        if (pitchedLane[(size_t) k] < 0 || ! p.band || framesRetrieved <= 0) continue;
        // Summed through plain pointers: retrieve writes through them, so a JUCE
        // clear() before it would leave the buffer flagged silent and addFrom would skip it.
        const int got = juce::jmin (framesRetrieved, (int) p.band->retrieve (p.outputPointers.data(), (size_t) framesRetrieved));
        for (int ch = 0; ch < channels; ++ch)
        {
            auto* to = rubberBandOutputPointers[(size_t) ch];
            const auto* from = p.outputPointers[(size_t) ch];
            for (int i = 0; i < got; ++i) to[i] += from[i];
        }
    }
    stemBuffering.store (unavailableInput && framesRetrieved < numSamples, std::memory_order_relaxed);

    for (int i = 0; i < numSamples; ++i)
    {
        float left = i < framesRetrieved ? rubberBandOutput.getSample (0, i) : 0.0f;
        float right = i < framesRetrieved ? rubberBandOutput.getSample (channels > 1 ? 1 : 0, i) : left;

        const int outIndex = startSample + i;
        if (preFaderCapture != nullptr && outIndex < preFaderCapture->getNumSamples())
        {
            if (preFaderCapture->getNumChannels() == 1)
                preFaderCapture->addSample (
                    0, outIndex, 0.5f * (left + right) * preFaderGain);
            else if (preFaderCapture->getNumChannels() > 1)
            {
                preFaderCapture->addSample (0, outIndex, left * preFaderGain);
                preFaderCapture->addSample (1, outIndex, right * preFaderGain);
                for (int ch = 2; ch < preFaderCapture->getNumChannels(); ++ch)
                    preFaderCapture->addSample (
                        ch, outIndex, 0.5f * (left + right) * preFaderGain);
            }
        }

        eq.processSample (left, right, lowDb, midDb, highDb);
        filter.processSample (left, right, filterControl);

        left *= linearGain;
        right *= linearGain;

        if (destination.getNumChannels() == 1)
        {
            destination.addSample (0, outIndex, 0.5f * (left + right));
        }
        else
        {
            destination.addSample (0, outIndex, left);
            destination.addSample (1, outIndex, right);
            for (int ch = 2; ch < destination.getNumChannels(); ++ch)
                destination.addSample (ch, outIndex, 0.5f * (left + right));
        }
    }

    // Track what listeners actually heard, not the read-ahead cursor. Besides making
    // the waveform honest, this prevents sync from mistaking normal stretcher
    // look-ahead for phase drift and continuously resetting the processor.
    playheadSamples = wrapPosition (foldIntoLoop (
        playheadSamples + (double) framesRetrieved
                        * referenceSampleRate / currentSampleRate * correctedTempo,
        rubberBandLoop), sourceLength);
    publicPlayheadSamples.store (playheadSamples, std::memory_order_relaxed);
    return true;
}
#endif

void DeckPlayer::process (juce::AudioBuffer<float>& destination,
                          int startSample,
                          int numSamples,
                          bool shouldPlay,
                          float trimGainDb,
                          float channelFader,
                          float lowDb,
                          float midDb,
                          float highDb,
                          float filterControl,
                          float deckMixGain,
                          const TimePitchDecision& timePitch,
                          const std::array<float, numStemLanes>& requestedStemGains,
                          const std::array<float, numStemLanes>& stemPitchSemitones,
                          const BeatSyncEngine::PlaybackPlan& beatSyncPlan,
                          juce::AudioBuffer<float>* preFaderCapture,
                          const StemCaptureBuffers* isolatedStemCapture)
{
    const bool wasBuffering = stemBuffering.exchange (false, std::memory_order_relaxed);
    consumedSeekSamples = -1.0;
    const bool originalOnly = originalMixPlayback.load (std::memory_order_relaxed);
    // Stem gains glide (kStemGainGlideSeconds, linear) rather than stepping once
    // per block: a knob turn that steps 512 samples at a time is audible zipper
    // noise, and a kill from unity to silence is a click. stemLaneGains holds the
    // CURRENT gains and is advanced once per output sample (or stretcher feed
    // frame) by advanceStemGains().
    for (int lane = 0; lane < numStemLanes; ++lane)
    {
        const float target = juce::jlimit (0.0f, 3.0f, (originalOnly && lane == fullMixStem)
                                                           ? 1.0f : requestedStemGains[(size_t) lane]);
        auto& smoother = stemGainSmoothers[(size_t) lane];
        if (! stemGainsPrimed || ! shouldPlay) smoother.setCurrentAndTargetValue (target);
        else                                   smoother.setTargetValue (target);
    }
    stemGainsPrimed = true;
    std::array<float, numStemLanes> stemLaneGains {};
    for (int lane = 0; lane < numStemLanes; ++lane)
        stemLaneGains[(size_t) lane] = stemGainSmoothers[(size_t) lane].getCurrentValue();
    std::array<std::shared_ptr<const LoadedAudio>, numStemLanes> laneAudio;
    bool hasAnyAudio = false;
    for (int lane = 0; lane < numStemLanes; ++lane)
    {
        laneAudio[(size_t) lane] = originalOnly && lane != fullMixStem ? nullptr : getStemAudio (lane);
        hasAnyAudio = hasAnyAudio || (laneAudio[(size_t) lane] && laneAudio[(size_t) lane]->numSourceSamples() > 1);
    }

    if (! shouldPlay || ! hasAnyAudio)
        return;

    if (offlineReads.load (std::memory_order_relaxed))
        fillFastTierOffline (laneAudio);   // non-realtime only: allocates and reads the file

    renderTimestampMs = juce::Time::getMillisecondCounterHiRes();

    const float preFaderGain =
        juce::Decibels::decibelsToGain (
            juce::jlimit (-60.0f, 9.542425f, trimGainDb))
        * deckMixGain;
    const float linearGain = preFaderGain
                           * juce::jlimit (0.0f, 1.0f, channelFader);
    // Never return merely because the audible gain is zero. A DJ commonly pulls a
    // deck fader down while cueing it; transport and the clean capture must continue
    // advancing so raising the fader later resumes at the correct musical position.

    const double referenceSampleRate = referenceSampleRateFor (laneAudio);
    const double sourceLength = longestReferenceLengthFor (laneAudio, referenceSampleRate);
    if (sourceLength <= 1.0)
        return;

    const double outputToReference = referenceSampleRate / currentSampleRate;
    const double resampleRatio = outputToReference * juce::jlimit (0.125f, 8.0f, timePitch.sourceRateMultiplier);
    const double tempoRatio = juce::jlimit (0.25, 4.0, (double) timePitch.tempoRatio);
    const double pitchRatio = juce::jlimit (0.25, 4.0, (double) timePitch.pitchRatio);

    // Independent per-stem pitch: each lane resamples at its own ratio. Any non-zero
    // offset forces the pitch-preserving granular path (RubberBand can't split stems).
    std::array<double, numStemLanes> lanePitchRatio;
    bool anyStemPitch = false;
    for (int lane = 0; lane < numStemLanes; ++lane)
    {
        const float semis = originalOnly ? 0.0f
            : juce::jlimit (-12.0f, 12.0f, stemPitchSemitones[(size_t) lane]);
        if (std::abs (semis) > 0.01f) anyStemPitch = true;
        lanePitchRatio[(size_t) lane] = pitchRatio * std::pow (2.0, (double) semis / 12.0);
    }
    const bool useGranularKeyLock = timePitch.pitchPreservingActive || anyStemPitch;
    // One stem rendered alone and pitched: the granular path cannot move a low note by a
    // few semitones. Its grains restart from the source every hop (about 43 Hz at 44.1
    // kHz), so its output sits on lines f x tempo + k x 43 Hz, and for a 100 Hz bass the
    // line nearest -2 st is the unpitched one (the bass kept the pitch its speed gave
    // it, on FMAK songs, 2026-12-18). Rubber Band stretches the lanes' sum, which is
    // that one stem here, so it takes the stem's own pitch. Live, a pitched stem still
    // plays beside the others through the granular path.
    TimePitchDecision stretch = timePitch;
    bool stemAlone = false;
    if (anyStemPitch && stemAloneRender.load (std::memory_order_relaxed))
    {
        int heard = -1, count = 0;
        for (int lane = 0; lane < numStemLanes; ++lane)
            if (const auto& audio = laneAudio[(size_t) lane]; audio && audio->numSourceSamples() > 1
                    && requestedStemGains[(size_t) lane] > 0.00001f)
            { heard = lane; ++count; }
        if (count == 1)
        {
            stemAlone = true;
            stretch.pitchRatio = (float) lanePitchRatio[(size_t) heard];
            stretch.pitchSemitones = (float) (12.0 * std::log2 (lanePitchRatio[(size_t) heard]));
            stretch.pitchPreservingActive = true;
        }
    }
    // Live: each pitched stem through its own stretcher beside the others
    // (setCoherentStemPitch). More pitched stems than stretchers, stem effects (the
    // isolated capture) or an old take's replay keep the granular path.
    bool splitPitch = false;
#if SATTARI_STEMDECK_HAS_RUBBERBAND
    if (anyStemPitch && ! stemAlone && isolatedStemCapture == nullptr && coherentStemPitch.load (std::memory_order_relaxed))
    {
        std::array<int, kPitchedStretchers> lanes;
        lanes.fill (-1);
        int count = 0;
        for (int lane = 0; lane < numStemLanes && count <= kPitchedStretchers; ++lane)
            if (std::abs (lanePitchRatio[(size_t) lane] - pitchRatio) > 1.0e-9 && laneAudio[(size_t) lane]
                    && laneAudio[(size_t) lane]->numSourceSamples() > 1)
            {
                if (count < kPitchedStretchers) lanes[(size_t) count] = lane;
                ++count;
            }
        splitPitch = count <= kPitchedStretchers;
        if (splitPitch)
        {
            stretch.pitchRatio = (float) pitchRatio;
            stretch.pitchPreservingActive = true;
            for (int k = 0; k < kPitchedStretchers; ++k)
                pitchedRatio[(size_t) k] = lanes[(size_t) k] >= 0 ? lanePitchRatio[(size_t) lanes[(size_t) k]] : 1.0;
            // A stem joining or leaving the pitched ones restarts every stretcher from
            // what is heard, as a seek does, so their outputs stay sample-aligned.
            if (lanes != pitchedLane && rubberBandActive)
            {
                rubberBandSourceReadSamples = publicPlayheadSamples.load (std::memory_order_relaxed);
                resetRubberBand();
            }
            pitchedLane = lanes;
            laneStretcher.fill (0);
            for (int k = 0; k < kPitchedStretchers; ++k)
                if (lanes[(size_t) k] >= 0) laneStretcher[(size_t) lanes[(size_t) k]] = k + 1;
        }
    }
    if (! splitPitch && pitchedLane[0] >= 0)
    {
        // Back to one stretcher: the main one never heard the pitched stems, so start it
        // again from what is heard.
        pitchedLane.fill (-1);
        laneStretcher.fill (0);
        if (rubberBandActive)
        {
            rubberBandSourceReadSamples = publicPlayheadSamples.load (std::memory_order_relaxed);
            resetRubberBand();
        }
    }
#endif
    const bool rubberBandEligible = useGranularKeyLock && (! anyStemPitch || stemAlone || splitPitch) && isolatedStemCapture == nullptr;
    juce::ignoreUnused (rubberBandEligible);
    const double granularLoopLength = juce::jmax (1.0, sourceLength / tempoRatio);
    const double grainSize = juce::jlimit (512.0, 4096.0, 2048.0 * referenceSampleRate / 44100.0);
    const double grainHop = grainSize * 0.5;

    // While this deck waits, the other decks/master may advance. Resume the held
    // source position instead of letting synchronization skip unheard material.
    if (wasBuffering && beatSyncPlan.syncEnabled && beatSyncPlan.hasLockedSourcePosition)
        manualSyncOffsetSamples = publicPlayheadSamples.load (std::memory_order_relaxed)
                                - beatSyncPlan.lockedSourcePositionSamples;

    StreamReadViews readViews;
    const double requestedSeek = peekSeek (beatSyncPlan);
    double readPosition = requestedSeek >= 0.0 ? requestedSeek
        : beatSyncPlan.syncEnabled && beatSyncPlan.hasLockedSourcePosition
            ? beatSyncPlan.lockedSourcePositionSamples + manualSyncOffsetSamples
            : publicPlayheadSamples.load (std::memory_order_relaxed);
    if (requestedSeek < 0.0 && wasBuffering)
        readPosition = stemPreparationSamples.load (std::memory_order_relaxed);
#if SATTARI_STEMDECK_HAS_RUBBERBAND
    if (requestedSeek < 0.0 && rubberBandActive && rubberBandEligible)
        readPosition = rubberBandSourceReadSamples;
#endif
    for (int lane = 0; lane < numStemLanes; ++lane)
        if (const auto& audio = laneAudio[(size_t) lane]; audio && audio->streamed)
        {
            const double position = wrapPosition (readPosition * audio->sourceSampleRate / referenceSampleRate,
                                                  (double) audio->numSourceSamples());
            if (offlineReads.load (std::memory_order_relaxed)) audio->streamed->waitUntilReady (position);
            readViews[(size_t) lane].current = audio->streamed->acquireReadView (position);
            readViews[(size_t) lane].previous = audio->streamed->acquirePreviousReadView();
        }

#if SATTARI_STEMDECK_HAS_RUBBERBAND
    // The existing RubberBand instance stretches a stereo sum. Isolated stem FX
    // use the same coherent granular route as independent per-stem pitch; the
    // ordinary sum retains RubberBand until a multichannel stretcher is added.
    if (rubberBandEligible && renderWithRubberBand (destination,
                                                    startSample,
                                                    numSamples,
                                                    linearGain,
                                                    preFaderGain,
                                                    lowDb,
                                                    midDb,
                                                    highDb,
                                                    filterControl,
                                                    stretch,
                                                    stemLaneGains,
                                                    beatSyncPlan,
                                                    laneAudio,
                                                    readViews,
                                                    referenceSampleRate,
                                                    sourceLength,
                                                    preFaderCapture))
        return;
#endif

    // Not on the RubberBand path this block -> no time-stretch latency to compensate.
#if SATTARI_STEMDECK_HAS_RUBBERBAND
    if (rubberBandActive)
    {
        playheadSamples = publicPlayheadSamples.load (std::memory_order_relaxed);
        if (useGranularKeyLock) playheadSamples /= tempoRatio;
        rubberBandActive = false;
    }
#endif
    timeStretchLatency.store (0, std::memory_order_relaxed);

    // Consume any pending user seek (hot cue jump, beat jump, cue set).
    // seekTarget is in reference (source) samples. Under granular key-lock the
    // playhead runs in loop-output coordinates (source ≈ playhead × tempoRatio,
    // see the grain read below), so convert the same way line ~503 does.
    {
        const double seekTarget = takeSeek (beatSyncPlan);
        consumedSeekSamples = seekTarget;
        if (seekTarget >= 0.0)
        {
            playheadSamples = useGranularKeyLock ? seekTarget / tempoRatio : seekTarget;
            manualSyncOffsetSamples = beatSyncPlan.syncEnabled
                                   && beatSyncPlan.hasLockedSourcePosition
                ? seekTarget - beatSyncPlan.lockedSourcePositionSamples
                : 0.0;
            // A seek while slip is active resets the shadow to the new position
            if (slipShadowSamples >= 0.0)
                slipShadowSamples = seekTarget;
        }
    }

    publicSyncOffsetSamples.store (manualSyncOffsetSamples, std::memory_order_relaxed);
    if (beatSyncPlan.syncEnabled && beatSyncPlan.hasLockedSourcePosition)
    {
        const double sourceReferencePosition = foldIntoLoop (wrapPosition (
            beatSyncPlan.lockedSourcePositionSamples + manualSyncOffsetSamples,
            sourceLength), readLoopWindow());
        playheadSamples = useGranularKeyLock ? sourceReferencePosition / tempoRatio : sourceReferencePosition;
    }

    const double loopIn  = loopInRefSamples.load  (std::memory_order_relaxed);
    const double loopOut = loopOutRefSamples.load  (std::memory_order_relaxed);
    const bool   hasLoop = loopActiveFlag.load (std::memory_order_relaxed)
                        && loopIn >= 0.0 && loopOut > loopIn + 64.0;

    // Slip mode: shadow playhead advances at 1× real-time regardless of loop state.
    // On slip-off, queue a seek to the shadow position so playback snaps back.
    const bool slipNow = slipActive.load (std::memory_order_relaxed);
    if (slipNow && ! slipWasActive)
    {
        // Slip just enabled — initialize shadow at current position (reference SR)
        slipShadowSamples = playheadSamples;
        slipWasActive = true;
    }
    else if (! slipNow && slipWasActive)
    {
        // Slip just disabled — snap main playhead to where we would have been
        if (slipShadowSamples >= 0.0)
            pendingSeekSamples.store (slipShadowSamples, std::memory_order_relaxed);
        slipShadowSamples = -1.0;
        slipWasActive = false;
    }

    for (int i = 0; i < numSamples; ++i)
    {
        advanceStemGains (stemLaneGains);
        if (hasLoop && ! useGranularKeyLock)
        {
            if (playheadSamples >= loopOut)
                playheadSamples = loopIn + std::fmod (playheadSamples - loopIn, loopOut - loopIn);
        }
        else if (hasLoop && useGranularKeyLock && playheadSamples * tempoRatio >= loopOut)
        {
            // Granular key lock runs the playhead in output coordinates
            // (source = playhead x tempoRatio); fold in source space.
            playheadSamples = (loopIn + std::fmod (playheadSamples * tempoRatio - loopIn, loopOut - loopIn)) / tempoRatio;
        }
        else
        {
            const double loopLength = useGranularKeyLock ? granularLoopLength : sourceLength;
            if (playheadSamples >= loopLength)
                playheadSamples = wrapPosition (playheadSamples, loopLength);
        }

        float left = 0.0f;
        float right = 0.0f;
        std::array<float, 4> isolatedLeft {}, isolatedRight {};
        float originalLeft = 0.0f, originalRight = 0.0f;

        bool prepared = true;
        double missingPosition = useGranularKeyLock ? playheadSamples * tempoRatio : playheadSamples;
        if (useGranularKeyLock)
        {
            const double grainBase = std::floor (playheadSamples / grainHop);
            for (int overlap = 0; overlap < 2 && prepared; ++overlap)
            {
                const double grainIndex = grainBase - overlap;
                const double phase = playheadSamples - grainIndex * grainHop;
                if (grainIndex < 0.0 || hannWindow (phase, grainSize) <= 0.0f) continue;
                for (int lane = 0; lane < numStemLanes; ++lane)
                {
                    const auto& audio = laneAudio[(size_t) lane];
                    if (! audio || ! requiresPreparedLane (*audio, lane, stemLaneGains)) continue;
                    const double sourcePosition = wrapPosition (grainIndex * grainHop * tempoRatio
                        + phase * lanePitchRatio[(size_t) lane], sourceLength);
                    const double lanePosition = wrapPosition (sourcePosition * audio->sourceSampleRate / referenceSampleRate,
                                                               (double) audio->numSourceSamples());
                    prepared = preparedLaneAt (*audio, lanePosition, readViews[(size_t) lane]);
                    if (! prepared) { missingPosition = sourcePosition; break; }
                }
            }
        }
        else
            prepared = preparedAt (playheadSamples, referenceSampleRate, laneAudio, stemLaneGains, readViews);
        if (! prepared)
        {
            stemPreparationSamples.store (missingPosition, std::memory_order_relaxed);
            stemBuffering.store (true, std::memory_order_relaxed);
            break; // hold all four lanes and the deck clock at the same sample
        }

        if (slipNow && slipShadowSamples >= 0.0)
            slipShadowSamples = wrapPosition (slipShadowSamples + outputToReference, sourceLength);

        if (useGranularKeyLock)
        {
            const double grainBase = std::floor (playheadSamples / grainHop);
            float weightSum = 0.0f;

            for (int overlap = 0; overlap < 2; ++overlap)
            {
                const double grainIndex = grainBase - (double) overlap;
                if (grainIndex < 0.0)
                    continue;

                const double grainOutputStart = grainIndex * grainHop;
                const double phase = playheadSamples - grainOutputStart;
                const float grainWeight = hannWindow (phase, grainSize);
                if (grainWeight <= 0.0f)
                    continue;

                weightSum += grainWeight;

                for (int lane = 0; lane < numStemLanes; ++lane)
                {
                    const auto& laneData = laneAudio[(size_t) lane];
                    if (! laneData || laneData->numSourceSamples() <= 1)
                        continue;

                    const float laneGain = playbackLaneGain (*laneData, lane, stemLaneGains);
                    if (std::abs (laneGain) <= 0.00001f)
                        continue;

                    // Each lane reads at its own pitch ratio (independent stem pitch).
                    const double sourceReferencePosition = wrapPosition (grainIndex * grainHop * tempoRatio
                                                                         + phase * lanePitchRatio[(size_t) lane], sourceLength);
                    const double laneLength = (double) laneData->numSourceSamples();
                    const double lanePosition = wrapPosition (sourceReferencePosition * laneData->sourceSampleRate / referenceSampleRate, laneLength);
                    const int laneChannels = laneData->progressive != nullptr ? 2 : laneData->streamed != nullptr ? laneData->streamed->numChannels()
                                                                           : laneData->audio.getNumChannels();
                    const float safeGain = laneGain * (lane == fullMixStem
                        ? previewDryWeight (*laneData, lanePosition, renderTimestampMs, laneAudio, stemLaneGains) : 1.0f);
                    const float laneLeft = grainWeight * readInterpolated (*laneData, 0, lanePosition, renderTimestampMs, &readViews[(size_t) lane]);
                    const float laneRight = grainWeight * readInterpolated (*laneData, laneChannels > 1 ? 1 : 0, lanePosition, renderTimestampMs, &readViews[(size_t) lane]);
                    left += safeGain * laneLeft;
                    right += safeGain * laneRight;
                    if (isolatedStemCapture != nullptr)
                    {
                        if (lane == fullMixStem) { originalLeft += safeGain * laneLeft; originalRight += safeGain * laneRight; }
                        else { isolatedLeft[(size_t) lane - 1] += laneLeft; isolatedRight[(size_t) lane - 1] += laneRight; }
                    }
                }
            }

            if (weightSum > 0.00001f)
            {
                left /= weightSum;
                right /= weightSum;
                if (isolatedStemCapture != nullptr)
                {
                    originalLeft /= weightSum; originalRight /= weightSum;
                    for (int stem = 0; stem < 4; ++stem)
                    { isolatedLeft[(size_t) stem] /= weightSum; isolatedRight[(size_t) stem] /= weightSum; }
                }
            }
        }
        else
        {
            for (int lane = 0; lane < numStemLanes; ++lane)
            {
                const auto& laneData = laneAudio[(size_t) lane];
                if (! laneData || laneData->numSourceSamples() <= 1)
                    continue;

                const float laneGain = playbackLaneGain (*laneData, lane, stemLaneGains);
                if (std::abs (laneGain) <= 0.00001f)
                    continue;

                const double lanePosition = wrapPosition (playheadSamples * laneData->sourceSampleRate / referenceSampleRate,
                                                          (double) laneData->numSourceSamples());
                const int laneChannels = laneData->progressive != nullptr ? 2 : laneData->streamed != nullptr ? laneData->streamed->numChannels()
                                                                       : laneData->audio.getNumChannels();
                const float safeGain = laneGain * (lane == fullMixStem
                    ? previewDryWeight (*laneData, lanePosition, renderTimestampMs, laneAudio, stemLaneGains) : 1.0f);
                const float laneLeft = readInterpolated (*laneData, 0, lanePosition, renderTimestampMs, &readViews[(size_t) lane]);
                const float laneRight = readInterpolated (*laneData, laneChannels > 1 ? 1 : 0, lanePosition, renderTimestampMs, &readViews[(size_t) lane]);
                left += safeGain * laneLeft;
                right += safeGain * laneRight;
                if (isolatedStemCapture != nullptr)
                {
                    if (lane == fullMixStem) { originalLeft = safeGain * laneLeft; originalRight = safeGain * laneRight; }
                    else { isolatedLeft[(size_t) lane - 1] = laneLeft; isolatedRight[(size_t) lane - 1] = laneRight; }
                }
            }
        }

        const int outIndex = startSample + i;
        if (preFaderCapture != nullptr && outIndex < preFaderCapture->getNumSamples())
        {
            if (preFaderCapture->getNumChannels() == 1)
                preFaderCapture->addSample (
                    0, outIndex, 0.5f * (left + right) * preFaderGain);
            else if (preFaderCapture->getNumChannels() > 1)
            {
                preFaderCapture->addSample (0, outIndex, left * preFaderGain);
                preFaderCapture->addSample (1, outIndex, right * preFaderGain);
                for (int ch = 2; ch < preFaderCapture->getNumChannels(); ++ch)
                    preFaderCapture->addSample (
                        ch, outIndex, 0.5f * (left + right) * preFaderGain);
            }
        }

        if (isolatedStemCapture != nullptr)
        {
            for (int stem = 0; stem < 4; ++stem)
                if (auto* target = (*isolatedStemCapture)[(size_t) stem]; target && outIndex < target->getNumSamples())
                    for (int ch = 0; ch < target->getNumChannels(); ++ch)
                        target->addSample (ch, outIndex, target->getNumChannels() == 1 || ch > 1
                            ? 0.5f * (isolatedLeft[(size_t) stem] + isolatedRight[(size_t) stem])
                            : ch == 0 ? isolatedLeft[(size_t) stem] : isolatedRight[(size_t) stem]);
            left = originalLeft; right = originalRight;
        }
        else
        {
            eq.processSample (left, right, lowDb, midDb, highDb);
            filter.processSample (left, right, filterControl);
            left *= linearGain;
            right *= linearGain;
        }

        if (destination.getNumChannels() == 1)
        {
            destination.addSample (0, outIndex, 0.5f * (left + right));
        }
        else
        {
            destination.addSample (0, outIndex, left);
            destination.addSample (1, outIndex, right);
            for (int ch = 2; ch < destination.getNumChannels(); ++ch)
                destination.addSample (ch, outIndex, 0.5f * (left + right));
        }

        playheadSamples += useGranularKeyLock ? outputToReference : resampleRatio;
    }

    publicPlayheadSamples.store (useGranularKeyLock ? playheadSamples * tempoRatio : playheadSamples,
                                std::memory_order_relaxed);
}

void DeckPlayer::finishStemMix (juce::AudioBuffer<float>& mix, int numSamples, float trimGainDb,
                                float channelFader, float lowDb, float midDb, float highDb,
                                float filterControl, float deckMixGain)
{
    const float gain = juce::Decibels::decibelsToGain (juce::jlimit (-60.0f, 9.542425f, trimGainDb))
                     * juce::jlimit (0.0f, 1.0f, channelFader) * deckMixGain;
    if (mix.getNumChannels() == 0) return;
    for (int i = 0; i < juce::jmin (numSamples, mix.getNumSamples()); ++i)
    {
        float left = mix.getSample (0, i);
        float right = mix.getSample (mix.getNumChannels() > 1 ? 1 : 0, i);
        eq.processSample (left, right, lowDb, midDb, highDb);
        filter.processSample (left, right, filterControl);
        for (int ch = 0; ch < mix.getNumChannels(); ++ch)
            mix.setSample (ch, i, gain * (mix.getNumChannels() == 1 || ch > 1
                ? 0.5f * (left + right) : ch == 0 ? left : right));
    }
}

void DeckPlayer::fillFastTierOffline (std::array<std::shared_ptr<const LoadedAudio>, numStemLanes>& laneAudio)
{
    std::shared_ptr<const ProgressiveStemBuffer> buffer;
    std::shared_ptr<const LoadedAudio> original;
    for (int lane = drumsStem; lane <= vocalsStem; ++lane)
        if (const auto& audio = laneAudio[(size_t) lane]; audio && audio->progressive && audio->progressive->fastTier)
        { buffer = audio->progressive; original = audio->originalMix; break; }
    if (buffer == nullptr || original == nullptr || original->path.isEmpty()) return;

    if (offlineFastReader == nullptr || offlineFastReaderPath != original->path)
    {
        juce::AudioFormatManager formats;
        formats.registerBasicFormats();
        offlineFastReader.reset (formats.createReaderFor (juce::File (original->path)));
        offlineFastReaderPath = original->path;
    }
    auto* reader = offlineFastReader.get();
    if (reader == nullptr || std::abs (reader->sampleRate - buffer->sampleRate) > 0.01) return;

    const auto total = reader->lengthInSamples;
    const int region = SpectralStemSeparator::tierRegionFrames (reader->sampleRate);
    const auto position = (juce::int64) std::floor (publicPlayheadSamples.load (std::memory_order_relaxed)
                                                    * buffer->sampleRate / juce::jmax (1.0, laneAudio[(size_t) fullMixStem]
                                                        ? laneAudio[(size_t) fullMixStem]->sourceSampleRate : buffer->sampleRate));
    const auto centre = juce::jlimit<juce::int64> (0, juce::jmax<juce::int64> (0, (total - 1) / region), position / region);
    std::vector<std::shared_ptr<const ProgressiveStemBuffer::Window>> added;
    for (auto k : { centre, centre + 1, centre - 1 })
    {
        if (k < 0 || k * region >= total) continue;
        bool have = false;
        for (const auto& w : buffer->windows) have = have || (w->fast && w->start == k * region);
        if (have) continue;
        auto window = std::make_shared<ProgressiveStemBuffer::Window>();
        window->start = k * region;
        window->fast = true;
        window->publishedMs = 0.0;   // fully faded in: a render has no publication moment
        const int length = (int) juce::jmin<juce::int64> (region, total - window->start);
        SpectralStemSeparator::renderRegion ({}, reader->sampleRate, [reader] (float* l, float* r, juce::int64 start, int n)
        {
            float* channels[2] { l, r };
            juce::AudioBuffer<float> view (channels, 2, n);
            reader->read (&view, 0, n, start, true, true);
        }, total, window->start, length, window->stems);
        added.push_back (std::move (window));
    }
    if (added.empty()) return;
    auto next = std::make_shared<ProgressiveStemBuffer> (*buffer);
    next->windows.insert (next->windows.end(), added.begin(), added.end());
    next->finalise();
    for (int lane = drumsStem; lane <= vocalsStem; ++lane)
        if (const auto& audio = laneAudio[(size_t) lane]; audio && audio->progressive == buffer)
        {
            auto copy = std::make_shared<LoadedAudio> (*audio);
            copy->progressive = next;
            laneAudio[(size_t) lane] = copy;
            setStemAudio (lane, std::move (copy));
        }
}
