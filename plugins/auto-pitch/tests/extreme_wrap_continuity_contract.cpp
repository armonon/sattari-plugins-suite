// Regression for a discontinuity at the Extreme shifter's cycle boundary.
// The same audio and history must not produce a finite output jump when phase
// changes infinitesimally across 1.0. R7 fails 124 of the 192 boundary fixtures.
// The fixture matrix is synthetic and independent of the vocal diagnostic.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <vector>
#include <cstdio>
#include <cstdlib>
#include <new>

namespace
{
bool countAllocations = false;
unsigned allocationCount = 0;
}

void* operator new (std::size_t bytes)
{
    if (countAllocations)
        ++allocationCount;
    if (auto* result = std::malloc (std::max<std::size_t> (bytes, 1)))
        return result;
    throw std::bad_alloc();
}
void* operator new[] (std::size_t bytes) { return ::operator new (bytes); }
void operator delete (void* pointer) noexcept { std::free (pointer); }
void operator delete[] (void* pointer) noexcept { std::free (pointer); }

// Only this standalone test sees the internal state. All standard headers used
// by the production header have already been included, and the macro is removed
// immediately. No copied renderer, production accessor, or runtime hook is used.
#define private public
#include <sattari_audio_core/SattariLivePitchEngine.h>
#undef private

namespace
{
using sattari::dsp::ExtremePitchShifter;
constexpr double pi = 3.14159265358979323846;
int checks = 0, failures = 0;
double maximumPhaseDifference = 0.0;
unsigned long activeReads = 0, futureReads = 0, expiredReads = 0;

void check (bool passed, const char* label)
{
    ++checks;
    if (! passed)
        ++failures;
    std::printf ("%s %s\n", passed ? "PASS" : "FAIL", label);
}

float signal (int sample, double sampleRate, double frequency, int kind)
{
    const double seconds = (double) sample / sampleRate;
    const double phase = 2.0 * pi * frequency * seconds;
    std::uint32_t bits = (std::uint32_t) sample * 747796405u + 2891336453u;
    bits = ((bits >> ((bits >> 28u) + 4u)) ^ bits) * 277803737u;
    bits = (bits >> 22u) ^ bits;
    const double noise = (double) bits / 4294967295.0 - 0.5;
    if (kind == 0)
        return (float) (0.2 * std::sin (phase));
    if (kind == 1)
        return (float) (0.13 * (std::sin (phase) + 0.6 * std::sin (2.0 * phase + 0.3)
                                               + 0.3 * std::sin (3.0 * phase - 0.2)));
    if (kind == 2)
        return (float) (0.14 * (std::sin (phase) + 0.7 * noise));
    return (float) (0.12 * ((0.7 + 0.3 * std::sin (2.0 * pi * 17.31 * seconds))
                          * std::sin (phase + 0.4 * std::sin (2.0 * pi * 3.71 * seconds))
                          + 0.55 * std::sin (2.013 * phase) + 0.5 * noise)
                          + (sample % 977 == 0 ? 0.1 : 0.0));
}

// The fallback lets this unchanged test compile against the preserved R7 header
// for a failing positive control. It does not change any assertion or fixture.
template <typename Shifter>
auto outgoingOffset (const Shifter& shifter, int) -> decltype (shifter.previousCycleOffset)
{
    return shifter.previousCycleOffset;
}
template <typename Shifter>
double outgoingOffset (const Shifter&, ...) { return 0.0; }

void auditActiveReads (const ExtremePitchShifter& shifter)
{
    if (! shifter.validPeriod || ! shifter.hasCycle || shifter.writePosition < shifter.sr * 0.12)
        return;

    // Reconstruct the phase used for the sample just rendered. A four-tap
    // interpolator may only access samples strictly before that write position.
    const double phase = shifter.phase - shifter.smoothedRatio / shifter.smoothedPeriod;
    const double x = std::clamp (phase * 5.0, 0.0, 1.0);
    const double blend = x * x * (3.0 - 2.0 * x);
    const double offset = phase * shifter.smoothedPeriod;
    const auto availableUntil = shifter.writePosition - 1;
    const auto oldestAvailable = availableUntil - (std::int64_t) shifter.ring.size();
    const auto audit = [&] (double position)
    {
        ++activeReads;
        const auto tap = (std::int64_t) std::floor (position);
        futureReads += tap + 2 >= availableUntil;
        expiredReads += tap - 1 < oldestAvailable;
    };
    if (blend > 0.0)
        audit ((double) shifter.currentCycleStart + offset);
    if (blend < 1.0)
        audit ((double) shifter.previousCycleStart + outgoingOffset (shifter, 0) + offset);
}

void boundaryCases()
{
    for (double sampleRate : { 44100.0, 48000.0, 96000.0 })
        for (double frequency : { 73.1, 173.3, 437.7, 1080.1 })
            for (double ratio : { 0.5, 0.78, 1.31, 2.0 })
                for (int kind = 0; kind < 4; ++kind)
                {
                    ExtremePitchShifter shifter;
                    shifter.prepare (sampleRate, 128);
                    shifter.setWideCycleAlignment (true);
                    shifter.setControl (ratio, true, sampleRate / frequency, 1.0, true);
                    const int warmup = 4096 + (int) (4.0 * sampleRate / frequency);
                    float output = 0.0f;
                    for (int sample = 0; sample < warmup; ++sample)
                    {
                        const float input = signal (sample, sampleRate, frequency, kind);
                        shifter.render (&input, &output, 1);
                    }

                    // Copies allocate before the callback audit starts. Both
                    // renders have identical audio/history and differ only by
                    // an infinitesimal phase perturbation across the boundary.
                    auto below = shifter;
                    auto above = shifter;
                    below.phase = 1.0 - 1.0e-10;
                    above.phase = 1.0 + 1.0e-10;
                    const float input = signal (warmup, sampleRate, frequency, kind);
                    float left = 0.0f, right = 0.0f;
                    countAllocations = true;
                    below.render (&input, &left, 1);
                    above.render (&input, &right, 1);
                    countAllocations = false;
                    const double difference = std::abs ((double) left - right);
                    maximumPhaseDifference = std::max (maximumPhaseDifference, difference);
                    char label[192];
                    std::snprintf (label, sizeof (label),
                        "phase continuity sr=%.0f hz=%.1f ratio=%.2f signal=%d difference=%.9g",
                        sampleRate, frequency, ratio, kind, difference);
                    check (std::isfinite (left) && std::isfinite (right) && difference <= 1.0e-6, label);
                }
}

void causalAndResetCases()
{
    constexpr std::array<double, 6> frequencies { 73.1, 1080.1, 173.3, 437.7, 91.7, 877.3 };
    constexpr std::array<double, 4> ratios { 0.5, 2.0, 0.78, 1.31 };
    for (double sampleRate : { 44100.0, 48000.0, 96000.0 })
        for (int kind = 0; kind < 4; ++kind)
        {
            ExtremePitchShifter shifter;
            shifter.prepare (sampleRate, 128);
            shifter.setWideCycleAlignment (true);
            const auto oldFuture = futureReads, oldExpired = expiredReads;
            for (int sample = 0; sample < (int) (0.7 * sampleRate); ++sample)
            {
                const int segment = (int) (sample / (0.023 * sampleRate));
                const double frequency = frequencies[(size_t) (segment % 6)];
                const double ratio = ratios[(size_t) (segment % 4)];
                // The production period-smoothing envelope, with at least as
                // frequent updates as the real engine at these sample rates.
                if (sample % 32 == 0)
                    shifter.setControl (ratio, true, sampleRate / frequency, 0.2584, true);
                const float input = signal (sample, sampleRate, frequency, kind);
                float output = 0.0f;
                countAllocations = true;
                shifter.render (&input, &output, 1);
                countAllocations = false;
                auditActiveReads (shifter);
            }
            char label[160];
            std::snprintf (label, sizeof (label),
                "active causal reads sr=%.0f signal=%d future=%lu expired=%lu",
                sampleRate, kind, futureReads - oldFuture, expiredReads - oldExpired);
            check (futureReads == oldFuture && expiredReads == oldExpired, label);

            countAllocations = true;
            shifter.reset();
            countAllocations = false;
            ExtremePitchShifter fresh;
            fresh.prepare (sampleRate, 128);
            fresh.setWideCycleAlignment (true);
            shifter.setControl (1.31, true, sampleRate / 173.3, 1.0, true);
            fresh.setControl (1.31, true, sampleRate / 173.3, 1.0, true);
            bool exact = true;
            for (int sample = 0; sample < 2048; ++sample)
            {
                const float input = signal (sample, sampleRate, 173.3, kind);
                float resetOutput = 0.0f, freshOutput = 0.0f;
                shifter.render (&input, &resetOutput, 1);
                fresh.render (&input, &freshOutput, 1);
                exact &= resetOutput == freshOutput;
            }
            check (exact, "reset equals fresh output");
        }
}
}

int main()
{
    countAllocations = true;
    void* positiveControl = ::operator new (64);
    countAllocations = false;
    ::operator delete (positiveControl);
    check (allocationCount == 1, "allocation counter positive control");
    allocationCount = 0;
    boundaryCases();
    causalAndResetCases();
    check (allocationCount == 0, "audited render/reset allocation-free");
    std::printf ("SUMMARY checks=%d failures=%d max_phase_difference=%.12g "
                 "active_reads=%lu future_reads=%lu expired_reads=%lu allocations=%u\n",
                 checks, failures, maximumPhaseDifference,
                 activeReads, futureReads, expiredReads, allocationCount);
    return failures == 0 ? 0 : 1;
}
