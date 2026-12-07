// Contract for the causal harmonic/percussive soft mask (SattariHarmonicMask.h).
//
// Locks the properties the Auto Pitch poly "Tonal Focus" routing depends on:
//   * a steady tonal partial reads as HARMONIC (w -> ~1),
//   * a broadband transient landing on top of tonal history reads as PERCUSSIVE (w -> ~0),
//   * the weight always stays in [0,1], and
//   * the mask is deterministic (same frames in => same weights out).
//
// This proves the ALGORITHM on magnitude spectra whose harmonic/percussive character is
// known by construction. It does not claim a perceptual mix result — that is measured
// separately by the Auto Pitch --polyfile A/B on real material.
#include <sattari_audio_core/SattariHarmonicMask.h>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <new>
#include <string>
#include <vector>

static thread_local bool countProcessAllocations = false;
static thread_local std::size_t processAllocations = 0;
void* operator new (std::size_t bytes)
{
    if (countProcessAllocations) ++processAllocations;
    if (auto* memory = std::malloc (bytes == 0 ? 1 : bytes)) return memory;
    throw std::bad_alloc();
}
void* operator new[] (std::size_t bytes) { return ::operator new (bytes); }
void operator delete (void* memory) noexcept { std::free (memory); }
void operator delete[] (void* memory) noexcept { std::free (memory); }
void operator delete (void* memory, std::size_t) noexcept { std::free (memory); }
void operator delete[] (void* memory, std::size_t) noexcept { std::free (memory); }

namespace
{
int failures = 0;
void check (bool ok, const std::string& what)
{
    if (! ok) { std::printf ("  FAIL: %s\n", what.c_str()); ++failures; }
}
using sattari::dsp::HarmonicMask;

constexpr int kBins = 513;      // e.g. a 1024-pt FFT
constexpr int kTone = 100;      // bin holding the steady partial
constexpr float kFloor = 0.01f; // quiet broadband floor

// A frame that is a single steady tone at kTone over a quiet flat floor.
std::vector<float> toneFrame()
{
    std::vector<float> f ((std::size_t) kBins, kFloor);
    f[(std::size_t) kTone] = 1.0f;
    return f;
}

// A frame that is a broadband burst: every bin loud (a click / hat spectrum).
std::vector<float> broadbandFrame()
{
    return std::vector<float> ((std::size_t) kBins, 1.0f);
}

// Deliberately slow reference: rebuild both windows and select their medians
// independently. This pins the previous mask's exact values while production
// maintains sorted rolling windows to reduce callback spikes.
class ReferenceMask
{
public:
    void prepare (int count, int history, int radius)
    {
        bins = std::max (1, count);
        depth = std::max (1, history | 1);
        reach = std::max (1, radius);
        ring.assign ((std::size_t) bins * (std::size_t) depth, 0.0f);
        time.assign ((std::size_t) depth, 0.0f);
        frequency.assign ((std::size_t) (2 * reach + 1), 0.0f);
        smooth.assign ((std::size_t) bins, 0.5f);
        reset();
    }

    void reset()
    {
        std::fill (ring.begin(), ring.end(), 0.0f);
        std::fill (smooth.begin(), smooth.end(), 0.5f);
        write = filled = 0;
    }

    void process (const float* input, float* output, float p, float ema)
    {
        std::copy_n (input, bins, ring.data() + write * bins);
        write = (write + 1) % depth;
        filled = std::min (filled + 1, depth);
        const float a = std::min (std::max (ema, 0.0f), 1.0f);
        for (int bin = 0; bin < bins; ++bin)
        {
            for (int t = 0; t < filled; ++t)
                time[(std::size_t) t] = ring[(std::size_t) (t * bins + bin)];
            std::nth_element (time.begin(), time.begin() + filled / 2, time.begin() + filled);
            const float harmonic = time[(std::size_t) (filled / 2)];
            int count = 0;
            for (int i = -reach; i <= reach; ++i)
                if (bin + i >= 0 && bin + i < bins)
                    frequency[(std::size_t) count++] = input[bin + i];
            std::nth_element (frequency.begin(), frequency.begin() + count / 2,
                              frequency.begin() + count);
            const float percussive = frequency[(std::size_t) (count / 2)];
            const float hp = std::pow (harmonic, p), pp = std::pow (percussive, p);
            const float denominator = hp + pp;
            const float weight = denominator > 1.0e-20f ? hp / denominator : 0.5f;
            smooth[(std::size_t) bin] = a * smooth[(std::size_t) bin] + (1.0f - a) * weight;
            output[bin] = smooth[(std::size_t) bin];
        }
    }

private:
    int bins = 0, depth = 0, reach = 0, write = 0, filled = 0;
    std::vector<float> ring, time, frequency, smooth;
};

void checkRollingMedianEquivalence (bool sanitizerRun)
{
    std::uint32_t random = 0x813e2a19u;
    for (int bins : { 1, 2, 15, 16, 31, 32, 513, 2049 })
    {
        if (sanitizerRun && bins > 32) continue; // full dimensions run in the release oracle
        for (int history : { 1, 3, 15, 31 })
            for (int radius : { 1, 7, 15, 35 })
            {
                HarmonicMask actual;
                ReferenceMask reference;
                actual.prepare (bins, history, radius);
                reference.prepare (bins, history, radius);
                std::vector<float> input ((std::size_t) bins), expected (input.size()), output (input.size());
                for (int frame = 0; frame < 112; ++frame)
                {
                    if (frame == 41) { actual.reset(); reference.reset(); }
                    if (frame == 83)
                    {
                        actual.prepare (bins, history + 2, radius + 1);
                        reference.prepare (bins, history + 2, radius + 1);
                    }
                    for (int bin = 0; bin < bins; ++bin)
                    {
                        random = random * 1664525u + 1013904223u;
                        float value = (float) (random % 65536u) * 0.00003125f;
                        switch (frame % 8)
                        {
                            case 0: value = 0.0f; break;
                            case 1: value = 0.25f; break;
                            case 2: value = (float) (random % 9u) * 0.125f; break;
                            case 3: value = (float) bin / (float) bins; break;
                            case 4: value = (float) (bins - bin) / (float) bins; break;
                            case 5: value = bin == frame % bins ? 100.0f : 1.0e-12f; break;
                            default: break;
                        }
                        input[(std::size_t) bin] = value;
                    }
                    const float powers[] { 0.5f, 1.0f, 2.0f, 3.0f };
                    const float smoothing[] { -0.5f, 0.0f, 0.5f, 1.0f, 1.5f };
                    reference.process (input.data(), expected.data(), powers[frame % 4], smoothing[frame % 5]);
                    countProcessAllocations = true;
                    actual.process (input.data(), output.data(), powers[frame % 4], smoothing[frame % 5]);
                    countProcessAllocations = false;
                    if (std::memcmp (expected.data(), output.data(), output.size() * sizeof (float)) != 0)
                    {
                        check (false, "rolling medians changed mask values at bins=" + std::to_string (bins)
                            + " history=" + std::to_string (history) + " radius=" + std::to_string (radius)
                            + " frame=" + std::to_string (frame));
                        return;
                    }
                }
            }
    }
    std::printf ("  rolling median exact equivalence: PASS (edges, fill, reset, reprepare, controls)\n");
}

void checkNonfiniteRecovery()
{
    HarmonicMask actual;
    ReferenceMask reference;
    actual.prepare (kBins);
    reference.prepare (kBins, 15, 15);
    std::vector<float> input ((std::size_t) kBins), clean (input.size()),
                       expected (input.size()), output (input.size());
    for (int frame = 0; frame < 80; ++frame)
    {
        if (frame == 37) { actual.reset(); reference.reset(); }
        for (int bin = 0; bin < kBins; ++bin)
        {
            float value = (float) ((bin * 31 + frame * 17) % 257) * 0.003f;
            if ((frame >= 9 && frame < 31) || (frame >= 38 && frame < 43))
            {
                if (bin % 7 == 0) value = std::numeric_limits<float>::quiet_NaN();
                if (bin % 11 == 0) value = std::numeric_limits<float>::infinity();
                if (bin % 13 == 0) value = -std::numeric_limits<float>::infinity();
            }
            input[(std::size_t) bin] = value;
            clean[(std::size_t) bin] = std::isfinite (value) ? value : 0.0f;
        }
        // Runtime controls keep both call sites on the same pow/EMA arithmetic;
        // a compiler may otherwise replace constant pow(x,2) with x*x at only
        // one site, adding a one-ULP rounding difference unrelated to medians.
        const float powers[] { 1.0f, 2.0f, 3.0f, 1.5f };
        const float smoothing[] { 0.0f, 0.5f, 1.0f };
        const float p = powers[frame % 4], ema = smoothing[frame % 3];
        reference.process (clean.data(), expected.data(), p, ema);
        countProcessAllocations = true;
        actual.process (input.data(), output.data(), p, ema);
        countProcessAllocations = false;
        if (std::memcmp (expected.data(), output.data(), output.size() * sizeof (float)) != 0)
        {
            for (int bin = 0; bin < kBins; ++bin)
                if (std::memcmp (&expected[(std::size_t) bin], &output[(std::size_t) bin], sizeof (float)) != 0)
                {
                    std::printf ("  nonfinite frame=%d bin=%d expected=%a actual=%a\n",
                                 frame, bin, expected[(std::size_t) bin], output[(std::size_t) bin]);
                    break;
                }
            check (false, "nonfinite mask input did not match zero-normalized reference");
            return;
        }
        for (const auto weight : output)
            if (! std::isfinite (weight) || weight < 0.0f || weight > 1.0f)
            {
                check (false, "mask did not recover finite bounded weights");
                return;
            }
    }
    std::printf ("  nonfinite input, reset and recovery: PASS\n");
}
void checkCorrectableBandEquivalence()
{
    constexpr int fftSize = 4096, fullBins = fftSize / 2 + 1, radius = 15;
    std::uint32_t random = 0x5612a333u;
    for (double rate : { 8000.0, 22050.0, 44100.0, 48000.0, 96000.0, 192000.0 })
    {
        const int lastConsumed = std::min (fullBins - 3, (int) std::floor (7000.0 * fftSize / rate));
        const int prefixBins = std::min (fullBins, lastConsumed + radius + 1);
        HarmonicMask full, prefix;
        full.prepare (fullBins, 15, radius);
        prefix.prepare (prefixBins, 15, radius);
        std::vector<float> magnitude (fullBins), expected (fullBins), actual ((std::size_t) prefixBins);
        for (int frame = 0; frame < 96; ++frame)
        {
            if (frame == 53) { full.reset(); prefix.reset(); }
            for (int bin = 0; bin < fullBins; ++bin)
            {
                random = random * 1664525u + 1013904223u;
                magnitude[(std::size_t) bin] = frame % 7 == 0 ? 0.0f
                    : (float) (random % 1024u) * 0.00390625f;
            }
            // Exercise the consumed upper boundary and the complete median
            // neighbourhood, including energy immediately beyond that halo.
            magnitude[(std::size_t) lastConsumed] = frame % 3 == 0 ? 20.0f : 0.01f;
            magnitude[(std::size_t) (prefixBins - 1)] = frame % 2 == 0 ? 30.0f : 0.02f;
            if (prefixBins < fullBins) magnitude[(std::size_t) prefixBins] = 100.0f;
            const float powers[] { 0.5f, 1.0f, 2.0f, 3.0f };
            const float smoothing[] { 0.0f, 0.5f, 1.0f };
            full.process (magnitude.data(), expected.data(), powers[frame % 4], smoothing[frame % 3]);
            countProcessAllocations = true;
            prefix.process (magnitude.data(), actual.data(), powers[frame % 4], smoothing[frame % 3]);
            countProcessAllocations = false;
            if (std::memcmp (expected.data(), actual.data(), ((std::size_t) lastConsumed + 1) * sizeof (float)) != 0)
            {
                check (false, "correctable-band mask differs from full spectrum at rate="
                    + std::to_string (rate) + " frame=" + std::to_string (frame));
                return;
            }
        }
    }
    std::printf ("  correctable-band + halo exact equivalence: PASS (6 rates, boundaries, history, reset)\n");
}
} // namespace

int main (int argc, char** argv)
{
    std::printf ("HarmonicMask contract\n");
    const bool sanitizerRun = argc > 1 && std::strcmp (argv[1], "--sanitizer") == 0;
    checkRollingMedianEquivalence (sanitizerRun);
    checkNonfiniteRecovery();
    checkCorrectableBandEquivalence();
    check (processAllocations == 0, "mask processing must not allocate C++ heap storage");
    std::printf ("  callback C++ allocations: %zu\n", processAllocations);

    // --- 1. Steady tone reads as harmonic; range stays in [0,1] -----------------------
    {
        HarmonicMask m;
        m.prepare (kBins, 15, 15);
        std::vector<float> w ((std::size_t) kBins, 0.0f);
        const auto tone = toneFrame();
        for (int i = 0; i < 30; ++i) m.process (tone.data(), w.data(), 2.0f, 0.5f);

        bool inRange = true;
        for (int k = 0; k < kBins; ++k) inRange &= (w[(std::size_t) k] >= 0.0f && w[(std::size_t) k] <= 1.0f);
        check (inRange, "all weights within [0,1]");
        check (w[(std::size_t) kTone] > 0.85f, "steady partial reads as harmonic (w>0.85)");
        // A neighbour a couple of bins off the partial should be far less tonal than the peak.
        check (w[(std::size_t) (kTone + 40)] < w[(std::size_t) kTone], "off-partial floor less tonal than the partial");
    }

    // --- 2. Broadband transient over tonal history reads as percussive ----------------
    {
        HarmonicMask m;
        m.prepare (kBins, 15, 15);
        std::vector<float> w ((std::size_t) kBins, 0.0f);
        const auto tone = toneFrame();
        // Build a tonal history so the time-median at non-tone bins is the quiet floor.
        for (int i = 0; i < 20; ++i) m.process (tone.data(), w.data(), 2.0f, 0.0f /*no EMA, isolate this frame*/);
        // Now one broadband burst frame.
        const auto burst = broadbandFrame();
        m.process (burst.data(), w.data(), 2.0f, 0.0f);

        // A non-tonal bin in the burst: loud NOW (high P), quiet in the PAST (low H) -> percussive.
        const int nb = 300;
        check (w[(std::size_t) nb] < 0.2f, "broadband transient bin reads as percussive (w<0.2)");
        // The steady partial, even during the burst, should remain more tonal than the noise bin.
        check (w[(std::size_t) kTone] > w[(std::size_t) nb], "partial stays more tonal than transient during a burst");
    }

    // --- 3. Determinism ---------------------------------------------------------------
    {
        HarmonicMask a, b;
        a.prepare (kBins, 15, 15);
        b.prepare (kBins, 15, 15);
        std::vector<float> wa ((std::size_t) kBins), wb ((std::size_t) kBins);
        const auto tone = toneFrame();
        const auto burst = broadbandFrame();
        for (int i = 0; i < 12; ++i) { a.process (tone.data(), wa.data()); b.process (tone.data(), wb.data()); }
        a.process (burst.data(), wa.data());
        b.process (burst.data(), wb.data());
        bool identical = true;
        for (int k = 0; k < kBins; ++k) identical &= (wa[(std::size_t) k] == wb[(std::size_t) k]);
        check (identical, "same frames in => identical weights out");
    }

    std::printf (failures == 0 ? "HarmonicMask contract ok\n" : "HarmonicMask contract FAILED (%d)\n", failures);
    return failures == 0 ? 0 : 1;
}
