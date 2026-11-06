#pragma once

#include <JuceHeader.h>
#include <atomic>
#include "BeatSyncEngine.h"
#include "ChunkedAudioFile.h"
#include "EQProcessor.h"
#include "FilterProcessor.h"
#include "TimePitchEngine.h"
#include "TrackAnalysis.h"
#include "ProgressiveStemBuffer.h"

#ifndef SATTARI_STEMDECK_HAS_RUBBERBAND
#define SATTARI_STEMDECK_HAS_RUBBERBAND 0
#endif

#if SATTARI_STEMDECK_HAS_RUBBERBAND
#include <rubberband/RubberBandStretcher.h>
#endif

class DeckPlayer
{
public:
    static constexpr int numStemLanes = 5;
    using StemCaptureBuffers = std::array<juce::AudioBuffer<float>*, 4>;

    enum StemLane
    {
        fullMixStem = 0,
        drumsStem,
        bassStem,
        musicStem,
        vocalsStem
    };

    struct LoadedAudio
    {
        juce::AudioBuffer<float> audio;
        std::shared_ptr<ChunkedAudioFile> streamed;
        std::shared_ptr<const ProgressiveStemBuffer> progressive;
        std::shared_ptr<const LoadedAudio> originalMix;
        int progressiveStem = 0;
        juce::int64 logicalLengthSamples = 0;
        double sourceSampleRate = 44100.0;
        juce::String path;
        juce::String displayName;
        TrackAnalysis analysis;

        juce::int64 numSourceSamples() const noexcept
        {
            return logicalLengthSamples > 0 ? logicalLengthSamples
                 : streamed != nullptr ? streamed->lengthInSamples()
                 : audio.getNumSamples();
        }
    };

    static juce::String stemLaneId (int laneIndex);
    static juce::String stemLaneLabel (int laneIndex);

    void prepare (double sampleRate, int maxBlockSize, int outputChannels);
    void reset();
    void setLoadedAudio (std::shared_ptr<const LoadedAudio> newAudio);
    std::shared_ptr<const LoadedAudio> getLoadedAudio() const;
    void setStemAudio (int laneIndex, std::shared_ptr<const LoadedAudio> newAudio);
    std::shared_ptr<const LoadedAudio> getStemAudio (int laneIndex) const;
    juce::String getPath() const;
    juce::String getStemPath (int laneIndex) const;
    void seekStart();
    void seekToSamples (double referenceSamples);   // thread-safe — queued for next process()
    double getPlayheadReferenceSamples() const noexcept;
    bool isStemBuffering() const noexcept { return stemBuffering.load (std::memory_order_relaxed); }
    double getStemPreparationReferenceSamples() const noexcept
    { return isStemBuffering() ? stemPreparationSamples.load (std::memory_order_relaxed) : getPlayheadReferenceSamples(); }
    bool isOriginalMixPlayback() const noexcept { return originalMixPlayback.load (std::memory_order_relaxed); }
    void setOriginalMixPlayback (bool enabled) noexcept
    {
        if (originalMixPlayback.exchange (enabled, std::memory_order_relaxed) != enabled)
            seekToSamples (getPlayheadReferenceSamples());
    }
    double getSyncOffsetSamples() const noexcept { return publicSyncOffsetSamples.load(); }
    TrackAnalysis analyzeFullMixAroundPlayhead (double windowSeconds) const;

    // Loop region (reference-sample coordinates, same rate as playhead)
    void setLoopRegion (double inSamples, double outSamples);
    void clearLoopRegion();
    void setLoopActive (bool active);
    bool isLoopActive() const noexcept { return loopActiveFlag.load (std::memory_order_relaxed); }
    double getLoopInSamples()  const noexcept { return loopInRefSamples.load  (std::memory_order_relaxed); }
    double getLoopOutSamples() const noexcept { return loopOutRefSamples.load (std::memory_order_relaxed); }

    // Slip mode: a "shadow" playhead advances at 1× real-time while the main
    // playhead is free to loop/scratch. Disabling slip snaps back to the shadow.
    void setSlipEnabled (bool on) noexcept  { slipActive.store (on, std::memory_order_relaxed); }
    bool isSlipEnabled() const noexcept     { return slipActive.load (std::memory_order_relaxed); }

    // Loop roll: arms a beat-quantized loop + enables slip so playback snaps
    // back to the real position when the roll is released.
    void beginLoopRoll (double loopLengthSeconds) noexcept;
    void endLoopRoll()   noexcept;

    // Current time-stretch latency in reference samples (0 when key-lock is off).
    int getTimeStretchLatencySamples() const noexcept { return timeStretchLatency.load (std::memory_order_relaxed); }

    // ── Background-refined analysis (§A3 load latency) ────────────────────────
    // A deck becomes playable on the fast DSP analysis; the neural grid/key arrive
    // later and are published here. Outgoing versions are reclaimed by publishers,
    // never by the audio thread dropping its last borrowed shared owner.
    void setRefinedAnalysis (std::shared_ptr<const TrackAnalysis> a);
    std::shared_ptr<const TrackAnalysis> getRefinedAnalysis() const noexcept
    { return std::atomic_load (&refinedAnalysis); }

    void process (juce::AudioBuffer<float>& destination,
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
                  const std::array<float, numStemLanes>& stemLaneGains,
                  const std::array<float, numStemLanes>& stemPitchSemitones,   // independent per-stem pitch
                  const BeatSyncEngine::PlaybackPlan& beatSyncPlan,
                  // Optional clean render at the same timeline position. This receives
                  // the warped/stem-summed signal after trim but BEFORE deck EQ,
                  // filter, fader, built-in FX, hosted inserts, PDC, and crossfader
                  // routing. The caller owns and clears it; no allocation occurs here.
                  juce::AudioBuffer<float>* preFaderCapture = nullptr,
                  // Optional isolated, ungained native/file stems. With this tap,
                  // destination receives only the raw full-mix lane; the caller
                  // applies stem FX/gains, sums, then calls finishStemMix once.
                  const StemCaptureBuffers* isolatedStemCapture = nullptr);

    void finishStemMix (juce::AudioBuffer<float>& mix, int numSamples, float trimGainDb,
                        float channelFader, float lowDb, float midDb, float highDb,
                        float filterControl, float deckMixGain);

private:
    struct StreamReadView
    {
        ChunkedAudioFile::ReadView current, previous;
        const ChunkedAudioFile::ReadView* covering (double position, juce::int64 totalFrames) const noexcept
        {
            const auto centre = (juce::int64) std::floor (position);
            const auto first = juce::jmax<juce::int64> (0, centre - (stemdeck::SincKernelTable::halfWidth - 1));
            const auto last = juce::jmin<juce::int64> (totalFrames - 1, centre + stemdeck::SincKernelTable::halfWidth);
            for (const auto* view : { &current, &previous })
                if (view->audio && first >= view->start && last < view->start + view->audio->getNumSamples()) return view;
            return nullptr;
        }
    };
    using StreamReadViews = std::array<StreamReadView, numStemLanes>;
    static float readInterpolated (const LoadedAudio& audio, int channel, double position, double nowMs = 0.0,
                                   const StreamReadView* view = nullptr);
    static float previewDryWeight (const LoadedAudio& mix, double position, double nowMs,
                                  const std::array<std::shared_ptr<const LoadedAudio>, numStemLanes>& lanes,
                                  const std::array<float, numStemLanes>& gains);
    static float playbackLaneGain (const LoadedAudio& audio, int lane,
                                   const std::array<float, numStemLanes>& gains);
    static bool requiresPreparedLane (const LoadedAudio& audio, int lane,
                                     const std::array<float, numStemLanes>& gains);
    static bool preparedAt (double referencePosition, double referenceSampleRate,
                            const std::array<std::shared_ptr<const LoadedAudio>, numStemLanes>& lanes,
                            const std::array<float, numStemLanes>& gains, const StreamReadViews& views);
    static bool preparedLaneAt (const LoadedAudio& audio, double position,
                                const StreamReadView& view);
    static double wrapPosition (double position, double length);
    static float hannWindow (double phase, double size);
    static double referenceSampleRateFor (const std::array<std::shared_ptr<const LoadedAudio>, numStemLanes>& laneAudio);
    static double longestReferenceLengthFor (const std::array<std::shared_ptr<const LoadedAudio>, numStemLanes>& laneAudio, double referenceSampleRate);

#if SATTARI_STEMDECK_HAS_RUBBERBAND
    bool renderWithRubberBand (juce::AudioBuffer<float>& destination,
                               int startSample,
                               int numSamples,
                               float linearGain,
                               float preFaderGain,
                               float lowDb,
                               float midDb,
                               float highDb,
                               float filterControl,
                               const TimePitchDecision& timePitch,
                               const std::array<float, numStemLanes>& stemLaneGains,
                               const BeatSyncEngine::PlaybackPlan& beatSyncPlan,
                               const std::array<std::shared_ptr<const LoadedAudio>, numStemLanes>& laneAudio,
                               const StreamReadViews& readViews,
                               double referenceSampleRate,
                               double sourceLength,
                               juce::AudioBuffer<float>* preFaderCapture);
    void resetRubberBand();
    bool fillRubberBandInput (int numFrames,
                              const std::array<std::shared_ptr<const LoadedAudio>, numStemLanes>& laneAudio,
                              const StreamReadViews& readViews,
                              double referenceSampleRate,
                              double sourceLength,
                              const std::array<float, numStemLanes>& stemLaneGains);
#endif

    std::array<std::shared_ptr<const LoadedAudio>, numStemLanes> loadedAudio;
    juce::CriticalSection publicationLock; // publishers only; audio never acquires it
    std::vector<std::shared_ptr<const LoadedAudio>> retiredAudio;
    std::vector<std::shared_ptr<const TrackAnalysis>> retiredAnalysis;
    double currentSampleRate = 44100.0;
    double renderTimestampMs = 0.0; // captured once per block, not per sample
    double playheadSamples = 0.0;
    std::atomic<double> publicPlayheadSamples { 0.0 };
    std::atomic<bool> stemBuffering { false };
    std::atomic<double> stemPreparationSamples { 0.0 };
    std::atomic<bool> originalMixPlayback { false };
    // Latency the ACTIVE time-stretch path introduces, in reference samples.
    // RubberBand (real-time mode) reports a real latency; the plain-resample path is
    // zero. Published from the audio thread so delay compensation can hold key-locked
    // decks in phase with un-key-locked ones (a beat-matching correctness issue).
    std::atomic<int> timeStretchLatency { 0 };
    std::shared_ptr<const TrackAnalysis> refinedAnalysis;   // atomic_load/store only
    std::atomic<double> pendingSeekSamples    { -1.0 };
    // A manual seek on a phase-locked deck establishes a new phrase offset from
    // the master transport. Without this, the next audio block's strict sync plan
    // overwrites the seek and the waveform visibly snaps back.
    double              manualSyncOffsetSamples = 0.0; // audio thread only
    std::atomic<double> publicSyncOffsetSamples { 0.0 };
    std::atomic<double> loopInRefSamples      { -1.0 };
    std::atomic<double> loopOutRefSamples     { -1.0 };
    std::atomic<bool>   loopActiveFlag        { false };
    std::atomic<bool>   slipActive            { false };   // slip mode enabled
    double              slipShadowSamples     = -1.0;      // audio thread only; -1 = inactive
    bool                slipWasActive         = false;     // audio thread only; tracks edge
    int channels = 2;
    int preparedMaxBlockSize = 512;
    EQProcessor eq;
    FilterProcessor filter;

#if SATTARI_STEMDECK_HAS_RUBBERBAND
    std::unique_ptr<RubberBand::RubberBandStretcher> rubberBand;
    juce::AudioBuffer<float> rubberBandInput;
    juce::AudioBuffer<float> rubberBandOutput;
    std::vector<const float*> rubberBandInputPointers;
    std::vector<float*> rubberBandOutputPointers;
    double rubberBandSourceReadSamples = 0.0;
    double rubberBandLastTempoRatio = -1.0;
    double rubberBandLastPitchRatio = -1.0;
    bool rubberBandNeedsReset = true;
    bool rubberBandActive = false;
    bool rubberBandNeedsPrime = true;
    int rubberBandDiscard = 0;
#endif
};
