#pragma once

#include <JuceHeader.h>
#include <array>
#include <atomic>
#include <functional>
#include <memory>
#include <vector>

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

/**
 * Spectral live stem separator (v4, 2026-12-12) — STFT soft masks.
 *
 * Fixed latency, reported by getLatencySamples(); every buffer is sized in
 * prepare(), so process(), bypass() and reset() never allocate, lock or do IO.
 *
 * Per STFT frame (stereo, masks shared by both channels):
 *   drums  = percussive share from HPSS: a median across frequency (P) against
 *            a median across time (H), soft mask P^p / (P^p + (bias*H)^p).
 *   bass   = the non-percussive share below ~bassHi Hz, faded in from bassLo.
 *   vocals = the non-percussive, non-bass share in the vocal band, weighted by
 *            how centred the bin is (L and R alike) — the old mid/side idea, per bin.
 *   music  = input delayed by the latency, minus the other three, in the time
 *            domain. So, by construction:
 *
 *     drums + bass + music + vocals == input delayed by getLatencySamples()
 *
 *   per channel, to float rounding (no allpass, unlike v3).
 *
 * The time median looks pastFrames back and lookFrames ahead; lookahead is part
 * of the latency. bypass() delays the input by the same latency and keeps the
 * history, so a later process() rebuilds its frames from real audio and starts
 * without a gap.
 */
class SpectralStemSeparator
{
public:
    struct Tuning
    {
        int   fftOrder   = 11;     // 2048 at 44.1/48 kHz (doubled per rate octave)
        int   pastFrames = 8;      // time-median frames before the centre frame
        int   lookFrames = 8;      // time-median frames after it: symmetric, picked on MUSDB18-HQ test (2026-12-12). Adds latency to process(); the source-timeline tier reads ahead, so none is heard
        float freqHalfHz = 180.0f; // half width of the frequency median
        float drumPower  = 2.0f;
        float drumBias   = 1.0f;   // > 1 gives less to drums
        float bassLoHz   = 110.0f; // all bass below
        float bassHiHz   = 280.0f; // no bass above
        float vocLoHz    = 180.0f;
        float vocHiHz    = 9000.0f;
        float centreLo   = 0.70f;  // centredness where vocals start
        float centreHi   = 0.97f;  // centredness where vocals are full
        float vocPower   = 1.0f;
        float lowDrumMax = 1.0f;   // cap on the drum share below bassHi (kick)
    };

    // Message thread, before prepare().
    void setTuning (const Tuning& t) noexcept { tuning = t; }
    const Tuning& getTuning() const noexcept { return tuning; }

    void prepare (double sampleRate, int maxBlockSize);
    void reset() noexcept;
    int  getLatencySamples() const noexcept { return latency; }

    // Lane order as RealTimeStemSeparator. Input pointers may not alias outputs.
    void process (const float* inL, const float* inR, int numSamples,
                  float* drumsL, float* drumsR,
                  float* bassL,  float* bassR,
                  float* musicL, float* musicR,
                  float* vocalsL, float* vocalsR) noexcept;

    // In place: delays by the latency and keeps the history for a later process().
    void bypass (float* l, float* r, int numSamples) noexcept;

    void setDrumsSensitivity (float s) noexcept { drumsSensitivity.store (juce::jlimit (0.05f, 0.99f, s), std::memory_order_relaxed); }
    void setVocalsMidWeight  (float w) noexcept { vocalsMidWeight.store  (juce::jlimit (0.0f,  1.0f,  w), std::memory_order_relaxed); }

    // ── Source-timeline regions (worker thread; allocates) ──────────────────
    // The STFT grid sits on absolute source positions (multiples of the hop) and
    // each region is computed with enough pre-roll that no frame starting before
    // the pre-roll reaches it. So a region is a bit-exact slice of one continuous
    // run over the whole source from sample 0, whatever order regions are made
    // in: neighbours meet without a seam, and a replay recomputes the same audio.
    // `read` fills [start, start + n) of the source; it is never asked outside
    // [0, totalFrames). Outputs are drums, bass, music, vocals, stereo, `length`
    // frames, the input time-aligned (latency removed). Sum == source exactly
    // (to float rounding). Returns false if shouldStop() fires.
    using SourceReader = std::function<void (float* left, float* right, juce::int64 start, int n)>;
    static int  regionHop (const Tuning&, double sampleRate);
    // The fast tier's region: about 4 s on the default tuning's hop grid.
    static int  tierRegionFrames (double sampleRate)
    {
        const int hop = regionHop (Tuning{}, sampleRate);
        return hop * juce::jmax (1, (int) (4.0 * sampleRate) / hop);
    }
    static int  regionPreRoll (const Tuning&, double sampleRate);
    static bool renderRegion (const Tuning&, double sampleRate, const SourceReader& read,
                              juce::int64 totalFrames, juce::int64 start, int length,
                              std::array<juce::AudioBuffer<float>, 4>& out,
                              const std::function<bool()>& shouldStop = {});

private:
    void pushSample (float l, float r) noexcept;   // history + delay line
    void runFrame() noexcept;                       // one hop
    void warmFromHistory() noexcept;

    Tuning tuning;
    double sr = 44100.0;
    int N = 2048, H = 512, bins = 1025, latency = 2048, freqHalf = 8;
    int timeLen = 10;                               // pastFrames + 1 + lookFrames
    std::unique_ptr<juce::dsp::FFT> fft;
    std::vector<float> window;                      // sqrt periodic Hann
    std::vector<float> frame;                       // 2N scratch
    std::vector<float> inRing[2];                   // last N input samples (linear, shifted per hop)
    std::vector<float> history[2];                  // ring for warm-up
    int historyLen = 0, historyPos = 0, historyFill = 0;
    std::vector<float> delayLine[2];
    int delayPos = 0;
    // Spectra of the last lookFrames+1 frames: [slot][ch][2*bins]
    std::vector<float> specRing;
    // Magnitudes of the last timeLen frames: [slot][bins]
    std::vector<float> magRing;
    std::vector<float> centreRing;                  // centredness, same layout
    std::vector<float> sortedTime;                  // [bins][timeLen]: each bin's magRing values, sorted
    int frameCount = 0;
    std::vector<float> harm, perc, sortScratch;
    std::vector<float> maskD, maskB, maskV;
    std::vector<float> acc;                         // [3 stems][2 ch][N] overlap-add
    std::vector<float> outSeg;                      // [3][2][H] finished samples
    std::vector<float> dryOut;                      // [2][H] delayed input for this hop
    int fill = 0;
    bool needsWarm = true;
    std::vector<float> bandBass, bandVoc;           // per-bin frequency weights
    float fftScale = 1.0f;                          // measured in prepare()

    std::atomic<float> drumsSensitivity { 0.55f };
    std::atomic<float> vocalsMidWeight  { 0.90f };
};
