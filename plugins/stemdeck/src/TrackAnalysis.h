#pragma once

#include <JuceHeader.h>

struct TrackAnalysis
{
    double sampleRate = 44100.0;
    double durationSeconds = 0.0;
    float rmsDb = -100.0f;
    float detectedBpm = 0.0f;
    double downbeatSample = 0.0;
    int    beatsPerBar = 4;                                   // detected meter (3 or 4)
    std::vector<double> beatGridSamples;
    std::vector<double> transientAnchorSamples;
    // Tempo curve: (samplePosition, localBpm) for tracks that speed up / slow down.
    // Flat for constant-tempo material. detectedBpm is its median.
    std::vector<std::pair<double, float>> tempoCurve;
    int keyPitchClass = -1;
    bool keyIsMinor = false;
    float keyConfidence = 0.0f;

    // Which engine produced each result — user-facing (§A3/§B3: the readout must say
    // whether the neural model or the DSP fallback won, and flag low confidence).
    enum class Source { dsp = 0, neural = 1 };
    Source keySource  = Source::dsp;
    Source beatSource = Source::dsp;
    // True when the winning key result sits below the trust floor: the UI shows it
    // italic/amber rather than presenting a guess as fact.
    bool keyLowConfidence = false;

    // ── Tempo cross-check ────────────────────────────────────────────────────
    // The neural beat model's own confidence does not separate right from wrong
    // tempos (36 real GiantSteps tracks, 2026-12-07: misses scored 0.60-0.72,
    // hits went as low as 0.61), so kNeuralBeatConfidenceFloor cannot flag a bad
    // BPM. Agreement between the two independent engines can: on the same 36
    // tracks the engines agreed (within 4%) on 30 and all 30 were right; they
    // disagreed on 6, and on 3 of those neither engine was right.
    //
    // The 4% is the standard MIREX Accuracy1 tolerance, not a tuned value. A
    // double/half or 3:2 relation counts as DISPUTED: the engines disagree about
    // what the tempo is, which is exactly the case to put in front of the user.
    enum class TempoCheck : uint8_t
    {
        unchecked = 0,   // only one engine ran (no model, or analysis not refined yet)
        agreed    = 1,
        disputed  = 2,
    };
    TempoCheck tempoCheck = TempoCheck::unchecked;
    float alternateBpm = 0.0f;   // the losing engine's tempo, set only when disputed

    static constexpr float kTempoAgreementTolerance = 0.04f;

    static TempoCheck crossCheckTempo (float dspBpm, float neuralBpm) noexcept
    {
        if (dspBpm <= 1.0f || neuralBpm <= 1.0f)
            return TempoCheck::unchecked;
        const float rel = std::abs (dspBpm - neuralBpm) / neuralBpm;
        return rel <= kTempoAgreementTolerance ? TempoCheck::agreed : TempoCheck::disputed;
    }

    // Records the cross-check after the engines' answers are known. `winnerBpm`
    // is whichever tempo now stands in detectedBpm.
    void recordTempoCrossCheck (float dspBpm, float neuralBpm, float winnerBpm) noexcept
    {
        tempoCheck = crossCheckTempo (dspBpm, neuralBpm);
        alternateBpm = tempoCheck == TempoCheck::disputed
                     ? (std::abs (winnerBpm - neuralBpm) < 1.0e-3f ? dspBpm : neuralBpm)
                     : 0.0f;
    }

    bool tempoDisputed() const noexcept { return tempoCheck == TempoCheck::disputed; }

    // ── §6.2 analysis pinning (A1) ───────────────────────────────────────────
    // Which ANALYSIS of this material this is. 1 = the first one ever made of it,
    // a DSP pass; each refinement, and each pass by a newer method, gets a higher version.
    // A replay must use the version that was in force during the live pass, so the
    // cache stores every version rather than overwriting — refinement lands at an
    // unpredictable moment (measured 0.6-5s), and recomputing makes replay diverge
    // intermittently rather than cleanly.
    uint32_t analysisVersion = 1;

    // Which version of OUR CODE measured this. Raise kMethod whenever a change moves
    // beats, downbeats, tempo or key, so the cache stops answering new loads with what
    // the old code found (two songs on different methods would not line up). The old
    // rows stay, and a take pinned to one still gets it by its analysisVersion.
    //   1  up to 2026-12-17: DSP beats one hop and half a window early (1536 samples)
    //   2  DSP beats at the window centre; neural downbeat and meter from the whole song
    //   3  2026-12-18: the DSP tempo curve stays within 15% of the song's tempo
    static constexpr int kMethod = 3;
    int method = kMethod;

    bool hasKey() const noexcept { return keyPitchClass >= 0 && keyPitchClass < 12 && keyConfidence > 0.0f; }
    juce::String keyName() const;
};

// Inputs to the DSP tempo estimator's octave/ternary guard for the most recent
// analyze() on the calling thread. Diagnostics for StemDeckCorpusGate, so guard
// rules can be tuned and held-out-validated offline instead of one full corpus
// run per candidate. Nothing in the app reads it.
struct TempoGuardDiagnostics
{
    double autocorrBpm = 0.0;     // the autocorrelation's pick
    double binaryBpm = 0.0;       // after the x2 / x0.5 guard, before the 3:2 step
    double finalBpm = 0.0;
    double salience = 0.0;        // comb salience at binaryBpm
    double salienceUp = 0.0;      // at binaryBpm * 1.5
    double salienceDown = 0.0;    // at binaryBpm * 2/3
    double salienceDouble = 0.0;  // at binaryBpm * 2
    double salienceHalf = 0.0;    // at binaryBpm * 0.5
};

class TrackAnalyzer
{
public:
    static TrackAnalysis analyze (const juce::AudioBuffer<float>& audio, double sampleRate);
    static TempoGuardDiagnostics lastTempoGuardDiagnostics() noexcept;
    static juce::String pitchClassName (int pitchClass);
    static int nearestSemitoneDelta (int fromPitchClass, int toPitchClass) noexcept;

private:
    static float goertzelPower (const juce::AudioBuffer<float>& audio, int startSample, int numSamples,
                                double sampleRate, double frequency);
};
