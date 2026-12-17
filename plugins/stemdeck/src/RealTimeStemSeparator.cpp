#include "RealTimeStemSeparator.h"
#include <algorithm>
#include <cmath>

namespace
{
constexpr double kButterworthQ = 0.70710678118654752440;  // 1/√2

// Crossover / band edges
constexpr double kBassFc   = 180.0;    // bass low-pass (LR4)
constexpr double kVocalLoFc = 220.0;   // vocal band high-pass
constexpr double kVocalHiFc = 5200.0;  // vocal band low-pass
constexpr double kDrumHpFc = 120.0;    // drum onset detector high-pass

// One-pole smoothing coefficient for a given time constant (seconds).
inline float smoothingCoeff (double seconds, double sampleRate) noexcept
{
    return (float) (1.0 - std::exp (-1.0 / (juce::jmax (1.0e-4, seconds) * sampleRate)));
}
}

// ── Biquad coefficient design (RBJ cookbook) ───────────────────────────────────

void RealTimeStemSeparator::Biquad::setLowpass (double fc, double fs, double q) noexcept
{
    const double w0    = juce::MathConstants<double>::twoPi * fc / fs;
    const double cosw0 = std::cos (w0);
    const double sinw0 = std::sin (w0);
    const double alpha = sinw0 / (2.0 * q);
    const double a0    = 1.0 + alpha;

    b0 = ((1.0 - cosw0) * 0.5) / a0;
    b1 =  (1.0 - cosw0)        / a0;
    b2 = ((1.0 - cosw0) * 0.5) / a0;
    a1 = (-2.0 * cosw0)        / a0;
    a2 = (1.0 - alpha)         / a0;
}

void RealTimeStemSeparator::Biquad::setHighpass (double fc, double fs, double q) noexcept
{
    const double w0    = juce::MathConstants<double>::twoPi * fc / fs;
    const double cosw0 = std::cos (w0);
    const double sinw0 = std::sin (w0);
    const double alpha = sinw0 / (2.0 * q);
    const double a0    = 1.0 + alpha;

    b0 = ((1.0 + cosw0) * 0.5)  / a0;
    b1 = (-(1.0 + cosw0))       / a0;
    b2 = ((1.0 + cosw0) * 0.5)  / a0;
    a1 = (-2.0 * cosw0)         / a0;
    a2 = (1.0 - alpha)          / a0;
}

// ── Lifecycle ──────────────────────────────────────────────────────────────────

void RealTimeStemSeparator::prepare (double sampleRate, int /*maxBlockSize*/)
{
    sr = sampleRate;

    vMidHP .setHighpass (kVocalLoFc, sr, kButterworthQ);
    vMidLP .setLowpass  (kVocalHiFc, sr, kButterworthQ);
    vSideHP.setHighpass (kVocalLoFc, sr, kButterworthQ);
    vSideLP.setLowpass  (kVocalHiFc, sr, kButterworthQ);
    vTopHP .setHighpass (kVocalHiFc, sr, kButterworthQ);

    for (auto& c : ch)
    {
        // Linkwitz-Riley 4th order: two cascaded Butterworth sections each side.
        // LP4 + HP4 is an ALLPASS, not the identity — see process().
        c.lowLP1.setLowpass  (kBassFc, sr, kButterworthQ);
        c.lowLP2.setLowpass  (kBassFc, sr, kButterworthQ);
        c.lowHP1.setHighpass (kBassFc, sr, kButterworthQ);
        c.lowHP2.setHighpass (kBassFc, sr, kButterworthQ);
        c.drumHP.setHighpass (kDrumHpFc, sr, kButterworthQ);
    }

    envCoeff       = smoothingCoeff (0.015, sr);   // 15 ms dominance follower
    fastRelease    = (float) std::exp (-1.0 / (0.030 * sr));   // 30 ms drum release
    slowAttack     = smoothingCoeff (0.060, sr);   // 60 ms floor attack
    slowRelease    = (float) std::exp (-1.0 / (0.300 * sr));   // 300 ms floor release
    vMaskSmooth    = smoothingCoeff (0.012, sr);   // 12 ms vocal mask glide
    drumMaskSmooth = smoothingCoeff (0.004, sr);   // 4 ms drum mask glide

    reset();
}

void RealTimeStemSeparator::reset()
{
    vMidHP.reset();  vMidLP.reset();
    vSideHP.reset(); vSideLP.reset();
    vTopHP.reset();
    for (auto& c : ch)
    {
        c.lowLP1.reset(); c.lowLP2.reset();
        c.lowHP1.reset(); c.lowHP2.reset();
        c.drumHP.reset();
        c.fastEnv = 0.0f;
        c.slowEnv = 1.0e-4f;
        c.drumMaskSm = 0.0f;
    }
    vEnvMid = vEnvSide = 0.0f;
    vMaskSm = 0.0f;
}

// ── Separation ──────────────────────────────────────────────────────────────────

void RealTimeStemSeparator::process (const float* inL, const float* inR, int numSamples,
                                     float* drumsL, float* drumsR,
                                     float* bassL,  float* bassR,
                                     float* musicL, float* musicR,
                                     float* vocalsL, float* vocalsR)
{
    jassert (inL != nullptr && inR != nullptr);

    const float drumThreshold = 1.0f + drumsSensitivity.load (std::memory_order_relaxed) * 4.0f;   // 1.2 .. 5.0

    for (int i = 0; i < numSamples; ++i)
    {
        const float lIn = inL[i];
        const float rIn = inR[i];

        const float mid  = 0.5f * (lIn + rIn);
        const float side = 0.5f * (lIn - rIn);

        // ── BASS / UPPER: a true Linkwitz-Riley crossover, per channel ───────────
        // This used to be bass = LP4(mid) and upper = input - bass. That sums back
        // to the input exactly, but LP4 rotates the phase of the very band it
        // passes (~-50 deg at 55 Hz), so "input - bass" left most of the bass IN
        // the upper stems: killing BASS removed about 1.3 dB of a 55 Hz line.
        // LP4/HP4 are magnitude-complementary and phase-matched, so a kill is a
        // real kill (> 40 dB an octave below the crossover). The price is that the
        // four stems now sum to an ALLPASS of the input rather than the input
        // itself; TrackDeckBody crossfades from the dry signal on engage and back
        // to it before bypassing, so that difference is never switched in hard.
        float bassCh[2], upperCh[2];
        {
            const float inCh[2] = { lIn, rIn };
            for (int c = 0; c < 2; ++c)
            {
                auto& s = ch[(size_t) c];
                bassCh[c]  = s.lowLP2.process (s.lowLP1.process (inCh[c]));
                upperCh[c] = s.lowHP2.process (s.lowHP1.process (inCh[c]));
            }
        }
        const float upperMid = 0.5f * (upperCh[0] + upperCh[1]);

        // ── VOCALS: centre-dominant vocal-band content of the mid channel ────────
        // Detection (how centred is the vocal band?) uses the band-passes below.
        // The vocal SIGNAL is carved from the upper mid complementarily —
        // upperMid minus its own top band — so subtracting it from the upper
        // stems below cancels in phase instead of leaving a rotated residue.
        const float vbMid  = vMidLP.process (vMidHP.process (mid));
        const float vbSide = vSideLP.process (vSideHP.process (side));

        vEnvMid  += envCoeff * (std::abs (vbMid)  - vEnvMid);
        vEnvSide += envCoeff * (std::abs (vbSide) - vEnvSide);

        // Power-domain centre dominance: 1 when the band is purely centred.
        const float midPow  = vEnvMid  * vEnvMid;
        const float sidePow = vEnvSide * vEnvSide;
        const float dominance = midPow / (midPow + sidePow + 1.0e-9f);
        const float vMaskRaw  = dominance * vocalsMidWeight.load (std::memory_order_relaxed);
        vMaskSm += vMaskSmooth * (vMaskRaw - vMaskSm);

        const float vocalBand = upperMid - vTopHP.process (upperMid);
        const float vocals = vocalBand * vMaskSm;   // mono vocal estimate

        // ── Per-channel: drums (transient gate) + music (residual) ───────────────
        float* drumsOut[2]   = { drumsL, drumsR };
        float* musicOut[2]   = { musicL, musicR };

        for (int c = 0; c < 2; ++c)
        {
            auto& s = ch[(size_t) c];

            const float src = upperCh[c] - vocals;   // non-vocal upper signal

            // Transient detection on a high-passed copy of src
            const float d   = s.drumHP.process (src);
            const float ad  = std::abs (d);

            s.fastEnv = ad > s.fastEnv ? ad : s.fastEnv * fastRelease;
            s.slowEnv = ad > s.slowEnv
                      ? s.slowEnv + slowAttack * (ad - s.slowEnv)
                      : s.slowEnv * slowRelease;
            s.slowEnv = juce::jmax (s.slowEnv, 1.0e-6f);

            const float ratio    = s.fastEnv / (s.slowEnv + 1.0e-9f);
            const float maskRaw  = juce::jlimit (0.0f, 1.0f,
                                                 (ratio - drumThreshold) / (drumThreshold * 0.5f));
            s.drumMaskSm += drumMaskSmooth * (maskRaw - s.drumMaskSm);

            const float drums = src * s.drumMaskSm;
            const float music = src - drums;      // tonal residual (exact)

            drumsOut[c][i] = drums;
            musicOut[c][i] = music;
        }

        // Bass keeps its stereo image (side content below the crossover used to
        // fall into the upper stems); vocals are a mono estimate.
        bassL[i]   = bassCh[0]; bassR[i]   = bassCh[1];
        vocalsL[i] = vocals;    vocalsR[i] = vocals;
    }
}

// ════════════════════════════════════════════════════════════════════════════
// SpectralStemSeparator (v4) — see the header for what each stem is.
// ════════════════════════════════════════════════════════════════════════════

namespace
{
inline float smoothRamp (float x, float lo, float hi) noexcept
{
    if (hi <= lo) return x >= hi ? 1.0f : 0.0f;
    const float t = juce::jlimit (0.0f, 1.0f, (x - lo) / (hi - lo));
    return t * t * (3.0f - 2.0f * t);
}

}

void SpectralStemSeparator::prepare (double sampleRate, int /*maxBlockSize*/)
{
    sr = sampleRate > 0.0 ? sampleRate : 44100.0;
    int order = juce::jlimit (9, 13, tuning.fftOrder);
    for (double r = sr; r > 50000.0 && order < 14; r *= 0.5) ++order;   // keep ~46 ms frames
    N = 1 << order;
    H = N / 4;
    bins = N / 2 + 1;
    const int past = juce::jlimit (0, 48, tuning.pastFrames);
    const int look = juce::jlimit (0, 8, tuning.lookFrames);
    timeLen = past + 1 + look;
    latency = N + look * H;
    freqHalf = juce::jlimit (1, 64, (int) std::lround (tuning.freqHalfHz * N / sr));

    fft = std::make_unique<juce::dsp::FFT> (order);
    window.assign ((size_t) N, 0.0f);
    for (int i = 0; i < N; ++i)
        window[(size_t) i] = (float) std::sqrt (0.5 - 0.5 * std::cos (juce::MathConstants<double>::twoPi * i / N));
    frame.assign ((size_t) (2 * N), 0.0f);

    // Measure the FFT's round-trip scale instead of assuming an engine's convention.
    {
        std::vector<float> probe ((size_t) (2 * N), 0.0f);
        probe[1] = 1.0f;
        fft->performRealOnlyForwardTransform (probe.data());
        for (int k = bins; k < N; ++k)
        {
            probe[(size_t) (2 * k)]     =  probe[(size_t) (2 * (N - k))];
            probe[(size_t) (2 * k + 1)] = -probe[(size_t) (2 * (N - k) + 1)];
        }
        fft->performRealOnlyInverseTransform (probe.data());
        fftScale = std::abs (probe[1]) > 1.0e-9f ? 1.0f / probe[1] : 1.0f;
    }
    // sqrt-Hann analysis and synthesis at 75% overlap sum to N / (2H) = 2.
    fftScale *= (float) (2.0 * H) / (float) N;

    historyLen = (timeLen + N / H + 1) * H;
    for (int c = 0; c < 2; ++c)
    {
        inRing[c].assign ((size_t) N, 0.0f);
        history[c].assign ((size_t) historyLen, 0.0f);
        delayLine[c].assign ((size_t) latency, 0.0f);
    }
    specRing.assign ((size_t) ((look + 1) * 2 * 2 * bins), 0.0f);
    magRing.assign ((size_t) (timeLen * bins), 0.0f);
    centreRing.assign ((size_t) (timeLen * bins), 0.0f);
    sortedTime.assign ((size_t) (timeLen * bins), 0.0f);
    harm.assign ((size_t) bins, 0.0f);
    perc.assign ((size_t) bins, 0.0f);
    sortScratch.assign ((size_t) juce::jmax (timeLen, 2 * freqHalf + 1), 0.0f);
    maskD.assign ((size_t) bins, 0.0f);
    maskB.assign ((size_t) bins, 0.0f);
    maskV.assign ((size_t) bins, 0.0f);
    acc.assign ((size_t) (3 * 2 * N), 0.0f);
    outSeg.assign ((size_t) (3 * 2 * H), 0.0f);
    dryOut.assign ((size_t) (2 * H), 0.0f);

    bandBass.assign ((size_t) bins, 0.0f);
    bandVoc.assign ((size_t) bins, 0.0f);
    for (int k = 0; k < bins; ++k)
    {
        const float hz = (float) (k * sr / N);
        bandBass[(size_t) k] = 1.0f - smoothRamp (hz, tuning.bassLoHz, tuning.bassHiHz);
        bandVoc [(size_t) k] = smoothRamp (hz, tuning.vocLoHz * 0.7f, tuning.vocLoHz)
                             * (1.0f - smoothRamp (hz, tuning.vocHiHz, tuning.vocHiHz * 1.4f));
    }
    reset();
}

void SpectralStemSeparator::reset() noexcept
{
    for (int c = 0; c < 2; ++c)
    {
        std::fill (inRing[c].begin(), inRing[c].end(), 0.0f);
        std::fill (history[c].begin(), history[c].end(), 0.0f);
        std::fill (delayLine[c].begin(), delayLine[c].end(), 0.0f);
    }
    std::fill (specRing.begin(), specRing.end(), 0.0f);
    std::fill (magRing.begin(), magRing.end(), 0.0f);
    std::fill (centreRing.begin(), centreRing.end(), 0.0f);
    std::fill (sortedTime.begin(), sortedTime.end(), 0.0f);
    std::fill (acc.begin(), acc.end(), 0.0f);
    std::fill (outSeg.begin(), outSeg.end(), 0.0f);
    historyPos = historyFill = delayPos = frameCount = fill = 0;
    needsWarm = true;
}

void SpectralStemSeparator::pushSample (float l, float r) noexcept
{
    history[0][(size_t) historyPos] = l;
    history[1][(size_t) historyPos] = r;
    historyPos = historyPos + 1 == historyLen ? 0 : historyPos + 1;
    historyFill = juce::jmin (historyFill + 1, historyLen);
}

void SpectralStemSeparator::bypass (float* l, float* r, int numSamples) noexcept
{
    for (int i = 0; i < numSamples; ++i)
    {
        const float inL = l[i], inR = r != nullptr ? r[i] : inL;
        pushSample (inL, inR);
        l[i] = delayLine[0][(size_t) delayPos];
        if (r != nullptr) r[i] = delayLine[1][(size_t) delayPos];
        delayLine[0][(size_t) delayPos] = inL;
        delayLine[1][(size_t) delayPos] = inR;
        delayPos = delayPos + 1 == latency ? 0 : delayPos + 1;
    }
    needsWarm = true;   // frames are stale now; process() rebuilds them from history
}

void SpectralStemSeparator::warmFromHistory() noexcept
{
    // Rebuild the frame pipeline from the last historyLen input samples (zeros
    // before playback began), ending on a hop boundary so the next H outputs are
    // finished. The delay line is continuous and is not touched.
    for (int c = 0; c < 2; ++c) std::fill (inRing[c].begin(), inRing[c].end(), 0.0f);
    std::fill (specRing.begin(), specRing.end(), 0.0f);
    std::fill (magRing.begin(), magRing.end(), 0.0f);
    std::fill (centreRing.begin(), centreRing.end(), 0.0f);
    std::fill (sortedTime.begin(), sortedTime.end(), 0.0f);
    std::fill (acc.begin(), acc.end(), 0.0f);
    frameCount = 0;
    int read = historyPos;   // oldest sample (ring is full-length; unwritten slots are zero)
    for (int hop = 0; hop < historyLen / H; ++hop)
    {
        for (int j = 0; j < H; ++j)
        {
            inRing[0][(size_t) (N - H + j)] = history[0][(size_t) read];
            inRing[1][(size_t) (N - H + j)] = history[1][(size_t) read];
            read = read + 1 == historyLen ? 0 : read + 1;
        }
        runFrame();
    }
    fill = 0;
    needsWarm = false;
}

void SpectralStemSeparator::runFrame() noexcept
{
    const int look = timeLen - 1 - juce::jlimit (0, 48, tuning.pastFrames);
    const int specSlots = look + 1;
    const int specSlot = frameCount % specSlots;
    const int magSlot  = frameCount % timeLen;

    // 1. Analyse both channels.
    for (int c = 0; c < 2; ++c)
    {
        std::fill (frame.begin(), frame.end(), 0.0f);
        for (int i = 0; i < N; ++i) frame[(size_t) i] = inRing[c][(size_t) i] * window[(size_t) i];
        fft->performRealOnlyForwardTransform (frame.data(), true);
        std::copy (frame.begin(), frame.begin() + 2 * bins,
                   specRing.begin() + (size_t) ((specSlot * 2 + c) * 2 * bins));
    }
    {
        const float* L = specRing.data() + (size_t) ((specSlot * 2 + 0) * 2 * bins);
        const float* R = specRing.data() + (size_t) ((specSlot * 2 + 1) * 2 * bins);
        float* mag = magRing.data() + (size_t) (magSlot * bins);
        float* cen = centreRing.data() + (size_t) (magSlot * bins);
        for (int k = 0; k < bins; ++k)
        {
            const float lr = L[2 * k], li = L[2 * k + 1], rr = R[2 * k], ri = R[2 * k + 1];
            const float pl = lr * lr + li * li, pr = rr * rr + ri * ri;
            const float sr2 = (lr + rr) * (lr + rr) + (li + ri) * (li + ri);
            const float m = std::sqrt (pl + pr);
            // Keep this bin's last timeLen magnitudes sorted: drop the one leaving
            // the ring, insert the new one. The median is then the middle entry.
            float* sorted = sortedTime.data() + (size_t) k * (size_t) timeLen;
            float* old = std::lower_bound (sorted, sorted + timeLen, mag[k]);
            std::copy (old + 1, sorted + timeLen, old);
            float* at = std::lower_bound (sorted, sorted + timeLen - 1, m);
            std::copy_backward (at, sorted + timeLen - 1, sorted + timeLen);
            *at = m;
            mag[k] = m;
            cen[k] = sr2 / (2.0f * (pl + pr) + 1.0e-20f);   // 1 = identical L/R, 0.5 = uncorrelated
        }
    }
    ++frameCount;
    std::copy (inRing[0].begin() + H, inRing[0].end(), inRing[0].begin());
    std::copy (inRing[1].begin() + H, inRing[1].end(), inRing[1].begin());

    // 2. Masks for the centre frame (look frames back).
    const int centreFrame = frameCount - 1 - look;
    if (centreFrame >= 0)
    {
        const int cMag  = centreFrame % timeLen;
        const int cSpec = centreFrame % specSlots;
        const float* cm = magRing.data() + (size_t) (cMag * bins);
        const float* cc = centreRing.data() + (size_t) (cMag * bins);
        float* scratch = sortScratch.data();
        for (int k = 0; k < bins; ++k)
            harm[(size_t) k] = sortedTime[(size_t) k * (size_t) timeLen + (size_t) (timeLen / 2)];
        {
            // Median across frequency: a sliding sorted window over the centre frame.
            int n = 0;
            for (int j = 0; j <= juce::jmin (bins - 1, freqHalf); ++j)
            {
                float* at = std::upper_bound (scratch, scratch + n, cm[j]);
                std::copy_backward (at, scratch + n, scratch + n + 1);
                *at = cm[j]; ++n;
            }
            for (int k = 0; k < bins; ++k)
            {
                perc[(size_t) k] = scratch[n / 2];
                if (const int out = k - freqHalf; out >= 0)
                {
                    float* at = std::lower_bound (scratch, scratch + n, cm[out]);
                    std::copy (at + 1, scratch + n, at); --n;
                }
                if (const int in = k + freqHalf + 1; in < bins)
                {
                    float* at = std::upper_bound (scratch, scratch + n, cm[in]);
                    std::copy_backward (at, scratch + n, scratch + n + 1);
                    *at = cm[in]; ++n;
                }
            }
        }
        const float sens = drumsSensitivity.load (std::memory_order_relaxed);
        const float bias = tuning.drumBias * std::exp2 ((0.55f - sens) * 4.0f);
        const float midW = vocalsMidWeight.load (std::memory_order_relaxed);
        const float cLo = juce::jlimit (0.5f, 0.99f, tuning.centreLo + (0.90f - midW) * 0.5f);
        const float cHi = juce::jmax (cLo + 0.01f, tuning.centreHi);
        const float p = tuning.drumPower;
        for (int k = 0; k < bins; ++k)
        {
            const float pv = perc[(size_t) k] + 1.0e-12f, hv = bias * harm[(size_t) k] + 1.0e-12f;
            const float pp = p == 2.0f ? pv * pv : std::pow (pv, p);
            const float hh = p == 2.0f ? hv * hv : std::pow (hv, p);
            float d = pp / (pp + hh);
            const float b0 = bandBass[(size_t) k];
            d = juce::jmin (d, 1.0f - b0 * (1.0f - tuning.lowDrumMax));
            const float rest = 1.0f - d;
            const float b = b0 * rest;
            float v = bandVoc[(size_t) k] * (1.0f - b0) * rest;
            if (v > 0.0f)
            {
                const float w = smoothRamp (cc[k], cLo, cHi);
                v *= tuning.vocPower == 1.0f ? w : std::pow (w, tuning.vocPower);
            }
            maskD[(size_t) k] = d; maskB[(size_t) k] = b; maskV[(size_t) k] = v;
        }

        // 3. Synthesise drums, bass and vocals; music is the remainder in time.
        const std::vector<float>* masks[3] = { &maskD, &maskB, &maskV };
        for (int s = 0; s < 3; ++s)
            for (int c = 0; c < 2; ++c)
            {
                const float* X = specRing.data() + (size_t) ((cSpec * 2 + c) * 2 * bins);
                const float* m = masks[s]->data();
                for (int k = 0; k < bins; ++k)
                {
                    frame[(size_t) (2 * k)]     = X[2 * k] * m[k];
                    frame[(size_t) (2 * k + 1)] = X[2 * k + 1] * m[k];
                }
                for (int k = bins; k < N; ++k)
                {
                    frame[(size_t) (2 * k)]     =  frame[(size_t) (2 * (N - k))];
                    frame[(size_t) (2 * k + 1)] = -frame[(size_t) (2 * (N - k) + 1)];
                }
                fft->performRealOnlyInverseTransform (frame.data());
                float* a = acc.data() + (size_t) ((s * 2 + c) * N);
                for (int i = 0; i < N; ++i) a[i] += frame[(size_t) i] * window[(size_t) i] * fftScale;
            }
    }

    // 4. The first H samples of the accumulator are finished.
    for (int s = 0; s < 3; ++s)
        for (int c = 0; c < 2; ++c)
        {
            float* a = acc.data() + (size_t) ((s * 2 + c) * N);
            std::copy (a, a + H, outSeg.begin() + (size_t) ((s * 2 + c) * H));
            std::copy (a + H, a + N, a);
            std::fill (a + N - H, a + N, 0.0f);
        }
}

void SpectralStemSeparator::process (const float* inL, const float* inR, int numSamples,
                                     float* drumsL, float* drumsR,
                                     float* bassL,  float* bassR,
                                     float* musicL, float* musicR,
                                     float* vocalsL, float* vocalsR) noexcept
{
    if (needsWarm) warmFromHistory();
    float* outs[3][2] = { { drumsL, drumsR }, { bassL, bassR }, { vocalsL, vocalsR } };
    for (int i = 0; i < numSamples; ++i)
    {
        const float l = inL[i], r = inR != nullptr ? inR[i] : l;
        float dl = delayLine[0][(size_t) delayPos], dr = delayLine[1][(size_t) delayPos];
        delayLine[0][(size_t) delayPos] = l;
        delayLine[1][(size_t) delayPos] = r;
        delayPos = delayPos + 1 == latency ? 0 : delayPos + 1;

        float sum[2] = { 0.0f, 0.0f };
        for (int s = 0; s < 3; ++s)
            for (int c = 0; c < 2; ++c)
            {
                const float y = outSeg[(size_t) ((s * 2 + c) * H + fill)];
                outs[s][c][i] = y;
                sum[c] += y;
            }
        musicL[i] = dl - sum[0];
        musicR[i] = dr - sum[1];

        pushSample (l, r);
        inRing[0][(size_t) (N - H + fill)] = l;
        inRing[1][(size_t) (N - H + fill)] = r;
        if (++fill == H)
        {
            runFrame();
            fill = 0;
        }
    }
}

int SpectralStemSeparator::regionHop (const Tuning& t, double sampleRate)
{
    SpectralStemSeparator probe;
    probe.setTuning (t);
    int order = juce::jlimit (9, 13, t.fftOrder);
    for (double r = sampleRate > 0.0 ? sampleRate : 44100.0; r > 50000.0 && order < 14; r *= 0.5) ++order;
    return (1 << order) / 4;
}

int SpectralStemSeparator::regionPreRoll (const Tuning& t, double sampleRate)
{
    const int hop = regionHop (t, sampleRate), n = hop * 4;
    const int frames = juce::jlimit (0, 48, t.pastFrames) + 1 + juce::jlimit (0, 8, t.lookFrames);
    // A frame's magnitudes reach outputs up to (past + look) hops away through the
    // time median, and a frame spans n samples: two frames plus the median span,
    // plus slack, is always before anything that can touch the region.
    return 2 * n + (frames + 2) * hop;
}

bool SpectralStemSeparator::renderRegion (const Tuning& t, double sampleRate, const SourceReader& read,
                                          juce::int64 totalFrames, juce::int64 start, int length,
                                          std::array<juce::AudioBuffer<float>, 4>& out,
                                          const std::function<bool()>& shouldStop)
{
    SpectralStemSeparator sep;
    sep.setTuning (t);
    constexpr int block = 4096;
    sep.prepare (sampleRate, block);
    const int hop = sep.H, lat = sep.latency;
    juce::int64 from = start - regionPreRoll (t, sampleRate);
    from = from <= 0 ? 0 : from - (from % hop);   // on the absolute hop grid
    const juce::int64 until = start + length + lat;

    for (auto& b : out) { b.setSize (2, juce::jmax (1, length)); b.clear(); }
    juce::AudioBuffer<float> in (2, block), stems (8, block);
    for (juce::int64 at = from; at < until; at += block)
    {
        if (shouldStop && shouldStop()) return false;
        const int n = (int) juce::jmin<juce::int64> (block, until - at);
        in.clear();
        const auto readFrom = juce::jlimit<juce::int64> (0, totalFrames, at);
        const auto readTo = juce::jlimit<juce::int64> (0, totalFrames, at + n);
        if (readTo > readFrom)
            read (in.getWritePointer (0, (int) (readFrom - at)), in.getWritePointer (1, (int) (readFrom - at)),
                  readFrom, (int) (readTo - readFrom));
        sep.process (in.getReadPointer (0), in.getReadPointer (1), n,
                     stems.getWritePointer (0), stems.getWritePointer (1),
                     stems.getWritePointer (2), stems.getWritePointer (3),
                     stems.getWritePointer (4), stems.getWritePointer (5),
                     stems.getWritePointer (6), stems.getWritePointer (7));
        // Output sample i of this block is the source at (at + i - lat).
        const juce::int64 first = juce::jmax<juce::int64> (at, start + lat);
        const juce::int64 last  = juce::jmin<juce::int64> (at + n, start + length + lat);
        for (juce::int64 o = first; o < last; ++o)
        {
            const int i = (int) (o - at), dst = (int) (o - lat - start);
            for (int s = 0; s < 4; ++s)
                for (int c = 0; c < 2; ++c)
                    out[(size_t) s].setSample (c, dst, stems.getSample (s * 2 + c, i));
        }
    }
    return true;
}
