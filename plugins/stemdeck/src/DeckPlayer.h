#pragma once

#include "LargeAudioBuffer.h"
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
        // Names this load across threads without sharing ownership (StemPrint's log).
        std::uint32_t identity = nextIdentity();
        juce::AudioBuffer<float> audio;
        std::shared_ptr<void> audioPages;   // owns `audio`'s samples when large (LargeAudioBuffer.h)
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

    static std::uint32_t nextIdentity() noexcept
    { static std::atomic<std::uint32_t> last { 0 }; return last.fetch_add (1, std::memory_order_relaxed) + 1; }

    static juce::String stemLaneId (int laneIndex);
    static juce::String stemLaneLabel (int laneIndex);

    void prepare (double sampleRate, int maxBlockSize, int outputChannels);
    void reset();
    void setLoadedAudio (std::shared_ptr<const LoadedAudio> newAudio);
    std::shared_ptr<const LoadedAudio> getLoadedAudio() const;
    void setStemAudio (int laneIndex, std::shared_ptr<const LoadedAudio> newAudio);
    // Message thread: frees retired audio and analyses the audio thread no longer
    // holds. Without it the last song a lane played stayed in memory until the next
    // publication when the audio thread still held it at the swap.
    void collectRetired();
    std::shared_ptr<const LoadedAudio> getStemAudio (int laneIndex) const;
    juce::String getPath() const;
    juce::String getStemPath (int laneIndex) const;
    void seekStart();
    // The host is rendering offline: wait for the disk instead of printing silence.
    void setOfflineReads (bool shouldWait) noexcept { offlineReads.store (shouldWait, std::memory_order_relaxed); }
    std::atomic<bool> offlineReads { false };
    // A render of one stem alone (a stem print, a row-pitch re-drive: StemPrint.cpp).
    // When only one lane sounds and it is pitched, Rubber Band plays it at its own pitch
    // (the channel's times the stem's). Live playback is unchanged.
    void setStemAloneRender (bool alone) noexcept { stemAloneRender.store (alone, std::memory_order_relaxed); }
    std::atomic<bool> stemAloneRender { false };
    // A stem pitched live (Track tools, a row pitch) plays through Rubber Band beside
    // the others: each pitched stem gets its own stretcher (up to kPitchedStretchers),
    // fed from the same read position at the same tempo, and the outputs are summed.
    // Off only while a take from before 2026-12-19 is replayed (kFlagCoherentStemPitch):
    // those played pitched stems through the granular key lock, which cannot move a low
    // note a few semitones (a 110 Hz bass came out 41-229 cents off).
    void setCoherentStemPitch (bool on) noexcept { coherentStemPitch.store (on, std::memory_order_relaxed); }
    std::atomic<bool> coherentStemPitch { true };
    static constexpr int kPitchedStretchers = 2;
    // Non-realtime only: compute fast-tier windows a progressive lane is missing
    // near the playhead, from the source file, with the worker's own function, so
    // a replay or bounce plays the windows live playback had (or would have had).
    void fillFastTierOffline (std::array<std::shared_ptr<const LoadedAudio>, numStemLanes>& laneAudio);
    std::unique_ptr<juce::AudioFormatReader> offlineFastReader;
    juce::String offlineFastReaderPath;
    // Offline drivers only (StemPrint), between process() calls: put the player where
    // another one was. Unlike a seek this does not re-anchor the sync lock, so it then
    // converges on the grid exactly as the original did.
    void resumeAt (double referenceSamples, double syncOffset) noexcept;
    void seekToSamples (double referenceSamples);   // thread-safe — queued for next process()
    double getPlayheadReferenceSamples() const noexcept;
    // Audio thread only: the seek the last process() call consumed, or -1.
    double getConsumedSeekSamples() const noexcept { return consumedSeekSamples; }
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

    // Audio thread, before process(): this deck's distance from the project position,
    // in beats. The owner puts it into the sync plan (BeatSyncEngine), so the plan's
    // position is the deck's own and no sample offset is left to add.
    double getSyncOffsetBeats() const noexcept { return syncOffsetBeats.load (std::memory_order_relaxed); }
    void setSyncOffsetBeats (double beats) noexcept
    {
        syncOffsetBeats.store (beats, std::memory_order_relaxed);
        manualSyncOffsetSamples = 0.0;
    }
    // A beat jump: a seek that also keeps the deck's place in the beat while synced (the
    // song's tempo there is not exactly the tempo the jump was worked out at).
    void jumpToSamples (double referenceSamples, double beats)
    {
        const double more = pendingSeekSamples.load (std::memory_order_acquire) >= 0.0
                          ? pendingJumpBeats.load (std::memory_order_relaxed) : 0.0;
        queueSeek (referenceSamples, more + beats);
    }
    double takeJumpBeats() noexcept { return pendingJumpBeats.exchange (0.0, std::memory_order_acq_rel); }
    double getPendingSeekSamples() const noexcept { return pendingSeekSamples.load (std::memory_order_acquire); }
    // Audio thread, before process(): move the waiting seek (`expected`, or -1 for
    // none) to `target`. False when another seek arrived meanwhile; read it and retry.
    bool retargetSeek (double expected, double target) noexcept
    {
        if (! pendingSeekSamples.compare_exchange_strong (expected, target, std::memory_order_acq_rel)) return false;
        stemPreparationSamples.store (target, std::memory_order_relaxed);
        publicPlayheadSamples.store (target, std::memory_order_release);
        return true;
    }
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
    // sourceRate: the track's own rate (0 = none loaded). Passed in: looking the track
    // up takes shared ownership, which the audio thread must not.
    void beginLoopRoll (double loopLengthSeconds, double sourceRate) noexcept;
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

    // ── Waiting analysis (neural pass finished mid-take) ──────────────────────
    // The neural pass can finish while this deck plays or a take is captured.
    // Publishing it then moves the grid under the performer (loops and sync jump),
    // and a take must run on ONE analysis version so its replay can pin it. The
    // processor parks the result here and publishes it at the next safe moment.
    // Workers set it; the message thread takes it. Never touched by the audio thread.
    struct WaitingAnalysis
    {
        std::shared_ptr<const TrackAnalysis> analysis;
        const void* source = nullptr;   // the LoadedAudio it was computed for
        juce::String path;
    };
    void setWaitingAnalysis (WaitingAnalysis waiting);
    WaitingAnalysis takeWaitingAnalysis();
    std::shared_ptr<const TrackAnalysis> getWaitingAnalysis() const;
    void clearWaitingAnalysis() { (void) takeWaitingAnalysis(); }
    // Neural passes queued or running for this deck (0 when none).
    void beginAnalysisRefine() noexcept { analysisRefinesInFlight.fetch_add (1, std::memory_order_acq_rel); }
    void endAnalysisRefine()   noexcept { analysisRefinesInFlight.fetch_sub (1, std::memory_order_acq_rel); }
    bool isAnalysisRefining() const noexcept { return analysisRefinesInFlight.load (std::memory_order_acquire) > 0; }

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
                               std::array<float, numStemLanes>& stemLaneGains,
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
                              std::array<float, numStemLanes>& stemLaneGains);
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
    WaitingAnalysis waitingAnalysis;                        // publicationLock
    std::atomic<int> analysisRefinesInFlight { 0 };
    std::atomic<double> pendingSeekSamples    { -1.0 };
    double              consumedSeekSamples = -1.0;   // audio thread only
    // A manual seek on a phase-locked deck establishes a new phrase offset from
    // the master transport. Without this, the next audio block's strict sync plan
    // overwrites the seek and the waveform visibly snaps back.
    double              manualSyncOffsetSamples = 0.0; // audio thread only
    std::atomic<double> publicSyncOffsetSamples { 0.0 };
    std::atomic<double> syncOffsetBeats { 0.0 };
    std::atomic<double> pendingJumpBeats { 0.0 };   // goes with pendingSeekSamples
    void queueSeek (double referenceSamples, double jumpBeats);
    // Takes the waiting seek. With a seek placed on the grid by the owner
    // (plan.placedSeekSamples) it takes that one only: a newer seek has not been
    // placed yet and waits for the next block.
    double takeSeek (const BeatSyncEngine::PlaybackPlan& plan) noexcept;
    double peekSeek (const BeatSyncEngine::PlaybackPlan& plan) const noexcept;
    // One loop rule for every render path. Before this existed only the plain
    // resample path honoured a loop: key lock (granular / Rubber Band) ignored it,
    // and a synced deck re-derived its position from the grid every block, which
    // jumped straight back out of the loop. Positions BEFORE loopIn play through
    // normally (a loop set ahead of the playhead); anything at/after loopOut folds
    // back by whole loop lengths, so a beat-length loop keeps grid phase.
    struct LoopWindow { bool active = false; double in = 0.0, out = 0.0; };
    LoopWindow readLoopWindow() const noexcept
    {
        LoopWindow w;
        w.in  = loopInRefSamples.load  (std::memory_order_relaxed);
        w.out = loopOutRefSamples.load (std::memory_order_relaxed);
        w.active = loopActiveFlag.load (std::memory_order_relaxed) && w.in >= 0.0 && w.out > w.in + 64.0;
        return w;
    }
    static double foldIntoLoop (double position, const LoopWindow& w) noexcept
    {
        if (! w.active || position < w.out) return position;
        return w.in + std::fmod (position - w.in, w.out - w.in);
    }
    LoopWindow rubberBandLoop;   // audio thread: loop in force while feeding the stretcher

    // Stem gain glide. Linear over a fixed TIME, not per block, so the audible
    // ramp is the same at any host block size (render determinism across buffer
    // sizes is a project constraint). 30 ms: long enough that a kill from unity
    // to silence does not click, short enough that a hand on a knob feels direct.
public:
    static constexpr double kStemGainGlideSeconds = 0.030;
private:
    std::array<juce::LinearSmoothedValue<float>, numStemLanes> stemGainSmoothers;
    bool stemGainsPrimed = false;   // first block after prepare/load snaps, never glides from 0
    void advanceStemGains (std::array<float, numStemLanes>& gains) noexcept
    {
        for (int lane = 0; lane < numStemLanes; ++lane)
            gains[(size_t) lane] = stemGainSmoothers[(size_t) lane].getNextValue();
    }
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
    // The pitched stems' stretchers (setCoherentStemPitch). Made in prepare, never on
    // the audio thread. pitchedLane[k] is the lane stretcher k plays (-1: none).
    struct PitchedStretcher
    {
        std::unique_ptr<RubberBand::RubberBandStretcher> band;
        juce::AudioBuffer<float> input, output;
        std::vector<const float*> inputPointers;
        std::vector<float*> outputPointers;
        double lastPitchRatio = -1.0;
        int discard = 0;
    };
    std::array<PitchedStretcher, kPitchedStretchers> pitched;
    std::array<int, kPitchedStretchers> pitchedLane { { -1, -1 } };
    std::array<double, kPitchedStretchers> pitchedRatio { { 1.0, 1.0 } };
    std::array<int, numStemLanes> laneStretcher {};   // per lane: 0 the main one, k + 1 pitched[k]
#endif
};
