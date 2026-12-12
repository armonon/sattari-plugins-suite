#pragma once

#include <JuceHeader.h>
#include <array>
#include <atomic>

/**
 * Real-time stem separator (v3 — phase-matched crossover).
 *
 * Splits stereo audio into four stems in a single zero-latency pass using
 * biquad crossovers, center-channel (mid/side) extraction, and transient
 * onset gating.  No FFT, no lookahead, RT-safe (no allocations in process()).
 * This is the separator the stem knobs drive the instant a track loads, before
 * any neural stems exist.
 *
 * v2 claimed "exact reconstruction": every stem was a residual of the last, so
 * the four summed to the input bit-for-bit.  True, and it hid a real defect —
 * the bass LP4 rotates phase across its own passband, so "input - bass" left
 * most of the bass inside the upper stems.  Killing BASS on a 55 Hz line took
 * off about 1.3 dB (StemDeckStemKnobs measured it).  A kill that does not kill
 * is the worse failure for a DJ control, so v3 trades the property:
 *
 *     bass + vocals + drums + music  ==  ALLPASS_LR4(input)   (per channel)
 *
 * Unity gains therefore sound identical in magnitude but not sample-identical
 * to the dry signal.  TrackDeckBody never switches that difference in hard: it
 * bypasses the separator at unity and crossfades dry <-> split on engage and on
 * return.
 *
 * Carving order:
 *   bass   = LR4 low-pass (~180 Hz), per channel (keeps low-end stereo).
 *   upper  = LR4 high-pass (~180 Hz), per channel — phase-matched to bass.
 *   vocals = center-dominant vocal band of mid(upper): upperMid minus its own
 *            top band (> 5.2 kHz), gated by a mid/side dominance mask computed
 *            on 220 Hz-5.2 kHz band-passes.  Carved complementarily, so it
 *            cancels in phase when subtracted below.
 *   drums  = transient-gated (upper - vocals).  A fast/slow envelope ratio on a
 *            120 Hz high-passed signal opens a soft gate on percussive onsets.
 *   music  = (upper - vocals) - drums              (tonal residual, exact)
 *
 * Quality caveat: still well below Demucs/SCNet — snares bleed between the
 * drums and vocals lanes, and dense mixes smear.  Not graded on real music.
 * It exists so the knobs respond the moment a track loads; the neural stems
 * replace it when they arrive.
 */
class RealTimeStemSeparator
{
public:
    void prepare (double sampleRate, int maxBlockSize);
    void reset();

    /**
     * Separate @p numSamples of stereo input into four stereo output buffers.
     * Every output buffer must have at least @p numSamples frames.
     *
     * Lane indices match DeckPlayer::StemLane (fullMix=0 is never written;
     * the caller keeps the pre-separation signal for that lane):
     *   1 = drums, 2 = bass, 3 = music, 4 = vocals
     */
    void process (const float* inL, const float* inR, int numSamples,
                  float* drumsL, float* drumsR,
                  float* bassL,  float* bassR,
                  float* musicL, float* musicR,
                  float* vocalsL, float* vocalsR);

    // Tunable thresholds (normalised 0..1)
    // Tuning scalars: set from the UI thread, read on the audio thread → atomic (relaxed).
    void setDrumsSensitivity (float s) noexcept { drumsSensitivity.store (juce::jlimit (0.05f, 0.99f, s), std::memory_order_relaxed); }
    void setVocalsMidWeight  (float w) noexcept { vocalsMidWeight.store  (juce::jlimit (0.0f,  1.0f,  w), std::memory_order_relaxed); }

private:
    // ── Transposed-Direct-Form-II biquad ──────────────────────────────────────
    struct Biquad
    {
        double b0 = 1.0, b1 = 0.0, b2 = 0.0, a1 = 0.0, a2 = 0.0;
        double z1 = 0.0, z2 = 0.0;

        void reset() noexcept { z1 = z2 = 0.0; }

        void setLowpass  (double fc, double fs, double q) noexcept;
        void setHighpass (double fc, double fs, double q) noexcept;

        inline float process (float x) noexcept
        {
            const double y = b0 * x + z1;
            z1 = b1 * x - a1 * y + z2;
            z2 = b2 * x - a2 * y;
            return (float) y;
        }
    };

    // Mono-path filters (mid / side derived once per sample)
    Biquad vMidHP,  vMidLP;      // vocal band-pass on mid  (dominance DETECTION only)
    Biquad vSideHP, vSideLP;     // vocal band-pass on side (dominance DETECTION only)
    Biquad vTopHP;               // carves the vocal band's top edge, complementarily

    // Per-channel filters / envelopes
    struct Chan
    {
        Biquad lowLP1, lowLP2;   // LR4 low-pass  -> bass
        Biquad lowHP1, lowHP2;   // LR4 high-pass -> everything above bass
        Biquad drumHP;           // isolate snare/hat transients
        float  fastEnv = 0.0f;
        float  slowEnv = 1.0e-4f;
        float  drumMaskSm = 0.0f;
    };
    std::array<Chan, 2> ch {};

    // Mono envelopes for the vocal dominance gate
    float vEnvMid  = 0.0f;
    float vEnvSide = 0.0f;
    float vMaskSm  = 0.0f;

    // Smoothing / detection coefficients (set in prepare)
    float envCoeff      = 0.0f;   // mid/side dominance envelope smoothing
    float fastRelease   = 0.0f;
    float slowAttack    = 0.0f;
    float slowRelease   = 0.0f;
    float vMaskSmooth   = 0.0f;
    float drumMaskSmooth = 0.0f;

    std::atomic<float> drumsSensitivity { 0.55f };
    std::atomic<float> vocalsMidWeight  { 0.90f };

    double sr = 44100.0;
};
