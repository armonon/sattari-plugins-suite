#pragma once

// =============================================================================
//  Loudness and true peak, per ITU-R BS.1770-4 and EBU R128 (Tech 3341 / 3342).
// -----------------------------------------------------------------------------
//  LoudnessAnalyzer is the one implementation. The offline LoudnessMeter::measure
//  (export, tests) and the live master meter (LiveLoudnessMeter, on its own
//  thread) both run it, so what the page shows and what an export is aimed at
//  cannot disagree.
//
//  - K-weighting: the two BS.1770 biquads, derived from their analog prototypes
//    for any sample rate (the libebur128 derivation). At 48 kHz they reproduce the
//    coefficients printed in the standard; StemDeckLoudnessTest checks that.
//  - Momentary: 400 ms window. Short-term: 3 s window. Both updated every 100 ms.
//  - Integrated: 400 ms blocks, 75% overlap, absolute gate -70 LUFS, relative gate
//    -10 LU. Loudness range (LRA, Tech 3342): 3 s windows every 100 ms, gates
//    -70 LUFS and -20 LU, 10th to 95th percentile.
//  - Gated blocks are kept in a 0.01 LU histogram (energy summed exactly per bin),
//    so memory is fixed however long a set runs and the gate decision is off by at
//    most 0.01 LU for blocks that sit right on it.
//  - True peak: TruePeak.h, 4x oversampled.
//
//  Channels 0 and 1 are weighted 1.0 (L, R). A mono buffer reads 3 LU below the
//  same signal on both channels, as the standard says it should.
// =============================================================================

#include "TruePeak.h"
#include <juce_audio_basics/juce_audio_basics.h>
#include <cmath>
#include <vector>
#include <algorithm>
#include <array>

namespace stemdeck
{

struct KWeighting
{
    // b/a for the pre-filter (high shelf) and the RLB high-pass; a[0] = 1.
    double pb[3] {}, pa[3] { 1.0, 0.0, 0.0 }, rb[3] { 1.0, -2.0, 1.0 }, ra[3] { 1.0, 0.0, 0.0 };

    static KWeighting forRate (double sr)
    {
        KWeighting k;
        const double pi = juce::MathConstants<double>::pi;
        double f0 = 1681.974450955533, G = 3.999843853973347, Q = 0.7071752369554196;
        double K = std::tan (pi * f0 / sr);
        const double Vh = std::pow (10.0, G / 20.0), Vb = std::pow (Vh, 0.4996667741545416);
        double a0 = 1.0 + K / Q + K * K;
        k.pb[0] = (Vh + Vb * K / Q + K * K) / a0;
        k.pb[1] = 2.0 * (K * K - Vh) / a0;
        k.pb[2] = (Vh - Vb * K / Q + K * K) / a0;
        k.pa[1] = 2.0 * (K * K - 1.0) / a0;
        k.pa[2] = (1.0 - K / Q + K * K) / a0;
        f0 = 38.13547087602444; Q = 0.5003270373238773;
        K = std::tan (pi * f0 / sr);
        a0 = 1.0 + K / Q + K * K;
        k.ra[1] = 2.0 * (K * K - 1.0) / a0;
        k.ra[2] = (1.0 - K / Q + K * K) / a0;
        return k;
    }
};

class LoudnessAnalyzer
{
public:
    static constexpr double kSilent = -300.0;
    static constexpr int kMaxChannels = 2;

    // Allocates; call off the audio thread.
    void prepare (double sampleRate)
    {
        sr = sampleRate > 0.0 ? sampleRate : 48000.0;
        k = KWeighting::forRate (sr);
        hop = juce::jmax (1, (int) std::lround (0.1 * sr));
        gating.assign ((size_t) kBins, {});
        shortTermBins.assign ((size_t) kBins, {});
        reset();
    }

    void reset() noexcept
    {
        for (auto& f : filt) f = {};
        for (auto& t : tp) t.reset();
        std::fill (gating.begin(), gating.end(), Bin {});
        std::fill (shortTermBins.begin(), shortTermBins.end(), Bin {});
        hops.fill (0.0); hopCount = 0; hopWrite = 0;
        acc = 0.0; filled = 0;
        momentaryZ = shortTermZ = -1.0;
        maxMomentary = maxShortTerm = kSilent;
        truePeak = samplePeak = 0.0f;
        tpNow = { 0.0f, 0.0f };
        samplesSeen = 0;
    }

    // numChannels > 2: the rest are ignored (the master is stereo).
    void process (const float* const* data, int numChannels, int numSamples) noexcept
    {
        const int chans = juce::jlimit (0, kMaxChannels, numChannels);
        for (int i = 0; i < numSamples; ++i)
        {
            double z = 0.0;
            for (int c = 0; c < chans; ++c)
            {
                const float x = std::isfinite (data[c][i]) ? data[c][i] : 0.0f;
                const double y = filt[(size_t) c].run (k, (double) x);
                z += y * y;
                const float p = tp[(size_t) c].push (x);
                truePeak = std::max (truePeak, p);
                tpNow[(size_t) c] = std::max (tpNow[(size_t) c], p);
                samplePeak = std::max (samplePeak, std::abs (x));
            }
            acc += z;
            if (++filled >= hop) endHop();
        }
        samplesSeen += numSamples;
    }

    // Offline: push the true-peak interpolator's last kLatency samples through.
    void finish() noexcept
    {
        for (int i = 0; i < TruePeakOversampler::kLatency + 1; ++i)
            for (int c = 0; c < kMaxChannels; ++c)
                truePeak = std::max (truePeak, tp[(size_t) c].push (0.0f));
    }

    double momentaryLufs() const noexcept { return momentaryZ < 0.0 ? kSilent : lufs (momentaryZ); }
    double shortTermLufs() const noexcept { return shortTermZ < 0.0 ? kSilent : lufs (shortTermZ); }
    double maxMomentaryLufs() const noexcept { return maxMomentary; }
    double maxShortTermLufs() const noexcept { return maxShortTerm; }
    double truePeakDb() const noexcept   { return toDb (truePeak); }
    double samplePeakDb() const noexcept { return toDb (samplePeak); }
    // Per-channel true peak since the last call (for bar meters); resets the hold.
    float takeTruePeakNow (int ch) noexcept { const float v = tpNow[(size_t) ch]; tpNow[(size_t) ch] = 0.0f; return v; }

    double integratedLufs() const noexcept
    {
        double sum = 0.0, n = 0.0;
        for (const auto& b : gating) { sum += b.energy; n += b.count; }
        if (n <= 0.0) return kSilent;
        const double relative = lufs (sum / n) - 10.0;
        sum = 0.0; n = 0.0;
        for (int i = juce::jmax (0, binFor (relative)); i < kBins; ++i)
            if (binCentre (i) >= relative) { sum += gating[(size_t) i].energy; n += gating[(size_t) i].count; }
        return n > 0.0 ? lufs (sum / n) : kSilent;
    }

    double loudnessRange() const noexcept
    {
        double sum = 0.0, n = 0.0;
        for (const auto& b : shortTermBins) { sum += b.energy; n += b.count; }
        if (n <= 0.0) return 0.0;
        const double relative = lufs (sum / n) - 20.0;
        double total = 0.0;
        for (int i = 0; i < kBins; ++i) if (binCentre (i) >= relative) total += shortTermBins[(size_t) i].count;
        if (total <= 0.0) return 0.0;
        auto percentile = [&] (double p)
        {
            const double want = p * total;
            double seen = 0.0;
            for (int i = 0; i < kBins; ++i)
                if (binCentre (i) >= relative && (seen += shortTermBins[(size_t) i].count) >= want) return binCentre (i);
            return binCentre (kBins - 1);
        };
        return juce::jmax (0.0, percentile (0.95) - percentile (0.10));
    }

    double sampleRate() const noexcept { return sr; }
    juce::int64 samplesProcessed() const noexcept { return samplesSeen; }

private:
    struct Filter
    {
        double p1 = 0, p2 = 0, r1 = 0, r2 = 0;   // transposed direct form II states
        double run (const KWeighting& kw, double x) noexcept
        {
            const double y = kw.pb[0] * x + p1;
            p1 = kw.pb[1] * x - kw.pa[1] * y + p2;
            p2 = kw.pb[2] * x - kw.pa[2] * y;
            const double w = kw.rb[0] * y + r1;
            r1 = kw.rb[1] * y - kw.ra[1] * w + r2;
            r2 = kw.rb[2] * y - kw.ra[2] * w;
            return w;
        }
    };
    struct Bin { double energy = 0.0, count = 0.0; };

    static constexpr double kFloor = -70.0, kTop = 10.0, kWidth = 0.01;
    static constexpr int kBins = (int) ((kTop - kFloor) / kWidth);
    static constexpr int kMomentaryHops = 4, kShortTermHops = 30;

    static double lufs (double z) noexcept { return z > 0.0 ? -0.691 + 10.0 * std::log10 (z) : kSilent; }
    static double toDb (float v) noexcept  { return v > 0.0f ? 20.0 * std::log10 ((double) v) : kSilent; }
    static int binFor (double l) noexcept  { return (int) std::floor ((l - kFloor) / kWidth); }
    static double binCentre (int i) noexcept { return kFloor + ((double) i + 0.5) * kWidth; }

    static void add (std::vector<Bin>& bins, double z) noexcept
    {
        const double l = lufs (z);
        if (l < kFloor) return;                               // absolute gate
        auto& b = bins[(size_t) juce::jlimit (0, kBins - 1, binFor (l))];
        b.energy += z; b.count += 1.0;
    }

    void endHop() noexcept
    {
        hops[(size_t) hopWrite] = acc;
        hopWrite = (hopWrite + 1) % kShortTermHops;
        hopCount = juce::jmin (kShortTermHops, hopCount + 1);
        acc = 0.0; filled = 0;
        auto meanOfLast = [this] (int count)
        {
            double s = 0.0;
            for (int j = 1; j <= count; ++j) s += hops[(size_t) ((hopWrite - j + kShortTermHops) % kShortTermHops)];
            return s / ((double) count * hop);
        };
        if (hopCount >= kMomentaryHops)
        {
            momentaryZ = meanOfLast (kMomentaryHops);
            maxMomentary = juce::jmax (maxMomentary, lufs (momentaryZ));
            add (gating, momentaryZ);                         // one 400 ms gating block per 100 ms
        }
        if (hopCount >= kShortTermHops)
        {
            shortTermZ = meanOfLast (kShortTermHops);
            maxShortTerm = juce::jmax (maxShortTerm, lufs (shortTermZ));
            add (shortTermBins, shortTermZ);
        }
    }

    double sr = 48000.0;
    KWeighting k;
    int hop = 4800, filled = 0, hopCount = 0, hopWrite = 0;
    double acc = 0.0, momentaryZ = -1.0, shortTermZ = -1.0;
    double maxMomentary = kSilent, maxShortTerm = kSilent;
    std::array<Filter, kMaxChannels> filt {};
    std::array<TruePeakOversampler, kMaxChannels> tp {};
    std::array<double, kShortTermHops> hops {};
    std::vector<Bin> gating, shortTermBins;
    float truePeak = 0.0f, samplePeak = 0.0f;
    std::array<float, kMaxChannels> tpNow {};
    juce::int64 samplesSeen = 0;
};

// Whole-buffer measurement (exports, tests).
class LoudnessMeter
{
public:
    struct Result
    {
        double integratedLufs = -300.0;   // -300 = effectively silent
        double truePeakDb = -300.0;
        double samplePeakDb = -300.0;
        double maxMomentaryLufs = -300.0, maxShortTermLufs = -300.0;
        double loudnessRange = 0.0;
    };

    static Result measure (const juce::AudioBuffer<float>& audio, double sr)
    {
        LoudnessAnalyzer a;
        a.prepare (sr);
        if (audio.getNumSamples() > 0 && audio.getNumChannels() > 0)
        {
            const float* ptrs[2] { audio.getReadPointer (0), audio.getReadPointer (juce::jmin (1, audio.getNumChannels() - 1)) };
            a.process (ptrs, juce::jmin (2, audio.getNumChannels()), audio.getNumSamples());
        }
        a.finish();
        return resultOf (a);
    }

    static Result resultOf (const LoudnessAnalyzer& a)
    {
        Result r;
        r.integratedLufs = a.integratedLufs();
        r.truePeakDb = a.truePeakDb();
        r.samplePeakDb = a.samplePeakDb();
        r.maxMomentaryLufs = a.maxMomentaryLufs();
        r.maxShortTermLufs = a.maxShortTermLufs();
        r.loudnessRange = a.loudnessRange();
        return r;
    }
};

} // namespace stemdeck
