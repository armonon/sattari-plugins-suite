// Focused regressions for publishing supported pitch estimates while an octave
// candidate is being confirmed. Fixtures and gates precede policy C; no corpus,
// fitted lag, copied detector implementation, or changed production threshold.
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <new>
#include <vector>
#define private public
#include "sattari_audio_core/SattariLivePitchEngine.h"
#undef private

namespace {
std::atomic<unsigned> newCalls { 0 };
bool audit = false;
int checks = 0, failures = 0;
constexpr double pi = 3.14159265358979323846;
void check (bool ok, const char* name) {
    ++checks; failures += !ok;
    std::printf ("%s %s\n", ok ? "PASS" : "FAIL", name);
}
}

void* operator new (std::size_t n) {
    if (audit) ++newCalls;
    if (void* p = std::malloc (n == 0 ? 1 : n)) return p;
    throw std::bad_alloc();
}
void* operator new[] (std::size_t n) { return ::operator new (n); }
void operator delete (void* p) noexcept { std::free (p); }
void operator delete[] (void* p) noexcept { std::free (p); }
void operator delete (void* p, std::size_t) noexcept { std::free (p); }
void operator delete[] (void* p, std::size_t) noexcept { std::free (p); }

namespace {
struct Profile { double floor; int hop; bool accelerated; const char* name; };
struct Fixture {
    double rate, before, after, noise;
    unsigned seed;
    Profile profile;
    bool gliss;
    const char* name;
};

double nextNoise (unsigned& rng) {
    rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5;
    return (double(rng) / 4294967295. - .5) * 2.;
}
double rich (double phase) {
    return .65 * std::sin (phase) + .25 * std::sin (2 * phase) + .1 * std::sin (3 * phase);
}
double cents (const sattari::dsp::LivePitchTracker::Result& result, double expected) {
    return result.voiced && result.frequencyHz > 0
        ? std::abs (1200 * std::log2 (result.frequencyHz / expected)) : 1e6;
}

void trackerFixture (const Fixture& f) {
    sattari::dsp::LivePitchTracker tracker;
    tracker.prepare (f.rate, f.profile.floor, 1100., f.profile.hop);
    tracker.setOnsetAcceleration (f.profile.accelerated);
    const int window = tracker.analysisWindowSamples(), hop = tracker.analysisHopSamples();
    const int change = (int) std::round (.4 * f.rate);
    const int deadline = change + 2 * window + 3 * hop;
    const int end = deadline + (int) std::round (.35 * f.rate);
    unsigned rng = f.seed;
    double phase = 0, worst = 0, worstCausal = 0;
    int scored = 0, correct = 0;
    bool finiteRange = true;
    const auto beforeAlloc = newCalls.load();
    audit = true;
    for (int n = 0; n < end; ++n) {
        double hz = n < change ? f.before : f.after;
        if (f.gliss && n >= change)
            hz = f.before * std::pow (f.after / f.before, std::min (1., (n - change) / (.4 * f.rate)));
        phase += 2 * pi * hz / f.rate;
        const double noise = nextNoise (rng);
        const float x = (float) (.2 * ((n < change ? std::sin (phase) : rich (phase)) + f.noise * noise));
        const auto result = tracker.process (&x, 1);
        finiteRange = finiteRange && std::isfinite (result.frequencyHz) && std::isfinite (result.confidence)
            && result.confidence >= 0 && result.confidence <= 1
            && (! result.voiced || (result.frequencyHz >= f.profile.floor && result.frequencyHz <= 1100.));
        if (n >= deadline && n % hop == 0) {
            double expected = hz;
            if (f.gliss) {
                const double analysisTime = n - .5 * window - hop;
                expected = f.before * std::pow (f.after / f.before,
                    std::clamp ((analysisTime - change) / (.4 * f.rate), 0., 1.));
            }
            const double error = cents (result, expected);
            worst = std::max (worst, error);
            worstCausal = std::max (worstCausal, cents (result, hz));
            ++scored; correct += error <= 50.;
        }
    }
    audit = false;
    // Same fixed analysis-time and independent causal bound as the frozen
    // original gliss fixtures. No best-fit delay or excluded difficult frames.
    const double causalLimit = 3000. * (.75 * window + 3 * hop) / f.rate + 5.;
    std::printf ("CASE name=%s rate=%.0f profile=%s seed=%u correct=%d/%d worst_cents=%.9f worst_causal_cents=%.9f causal_limit=%.9f deadline_samples=%d\n",
        f.name, f.rate, f.profile.name, f.seed, correct, scored, worst, worstCausal, causalLimit, deadline - change);
    check (finiteRange, "tracker frequency/confidence finite and in configured range");
    check (scored > 0 && double(correct) / scored >= (f.noise > 0 ? .95 : 1.),
        "unchanged fifty-cent accuracy after fixed causal deadline");
    if (f.gliss) check (worstCausal <= causalLimit, "unchanged maximum gliss causal error");
    check (newCalls.load() == beforeAlloc, "tracker callback makes zero audited C++ new calls");
}

void actualEngineNoise (unsigned seed) {
    constexpr double rate = 96000., hz = 311.127;
    sattari::dsp::ExtremeLivePitchEngine engine;
    engine.prepare (rate, 128, 70, 1100);
    engine.reset();
    const int hop = engine.fastTracker.analysisHopSamples(), window = engine.fastTracker.analysisWindowSamples();
    const int change = (int) std::round (.4 * rate);
    const int deadline = change + 2 * window + 3 * hop;
    const int end = deadline + (int) std::round (.35 * rate);
    unsigned rng = seed;
    double phase = 0, worst = 0;
    int scored = 0, correct = 0;
    bool finiteRange = true;
    const auto beforeAlloc = newCalls.load();
    audit = true;
    for (int n = 0; n < end; ++n) {
        phase += 2 * pi * hz / rate;
        const double noise = nextNoise (rng);
        const double tone = n < change ? std::sin (phase) : rich (phase);
        const float x = (float) (.2 * (tone + .60 * noise));
        float y = 0;
        engine.process (&x, &y, 1, 1.0);
        const auto result = engine.getPitchResult();
        finiteRange = finiteRange && std::isfinite (y) && std::isfinite (result.frequencyHz)
            && std::isfinite (result.confidence) && result.confidence >= 0 && result.confidence <= 1
            && (! result.voiced || (result.frequencyHz >= 70 && result.frequencyHz <= 1100));
        if (n >= deadline && n % hop == 0) {
            const double error = cents (result, hz);
            worst = std::max (worst, error);
            ++scored; correct += error <= 50.;
        }
    }
    audit = false;
    std::printf ("CASE name=actual-extreme-noise rate=96000 seed=%u correct=%d/%d worst_cents=%.9f\n", seed, correct, scored, worst);
    check (finiteRange, "actual engine output/published pitch finite and bounded");
    check (scored > 0 && double(correct) / scored >= .95, "actual engine original fifty-cent ninety-five-percent gate");
    check (newCalls.load() == beforeAlloc, "actual engine callback makes zero audited C++ new calls");
}

void resetPending () {
    sattari::dsp::LivePitchTracker reused, fresh;
    reused.prepare (48000., 100., 1100., 128);
    fresh.prepare (48000., 100., 1100., 128);
    reused.setOnsetAcceleration (true);
    fresh.setOnsetAcceleration (true);
    double phase = 0;
    bool pendingReached = false;
    const auto beforeAlloc = newCalls.load();
    audit = true;
    for (int n = 0; n < 48000; ++n) {
        const double hz = n < 24000 ? 220. : 440.;
        phase += 2 * pi * hz / 48000.;
        const float x = (float) (.2 * std::sin (phase));
        reused.process (&x, 1);
        if (reused.pendingRawSamples > 0) { pendingReached = true; break; }
    }
    reused.reset();
    const bool cleared = reused.pendingRawSamples == 0 && reused.pendingRawHz == 0
        && ! reused.getResult().voiced;
    bool same = true;
    phase = 0;
    for (int n = 0; n < 16000; ++n) {
        phase += 2 * pi * 392. / 48000.;
        const float x = (float) (.2 * rich (phase));
        const auto a = reused.process (&x, 1), b = fresh.process (&x, 1);
        same = same && a.frequencyHz == b.frequencyHz && a.confidence == b.confidence
            && a.voiced == b.voiced && a.periodSamples == b.periodSamples && a.rms == b.rms;
    }
    audit = false;
    check (pendingReached, "reset fixture reaches a real pending octave candidate");
    check (cleared, "reset clears pending candidate and voice");
    check (same, "reset from pending state matches fresh tracker exactly");
    check (newCalls.load() == beforeAlloc, "pending reset and processing make zero audited C++ new calls");
}
}

int main () {
    // Positive control proves the replacement new counter is connected.
    audit = true;
    auto* volatile positive = ::operator new (19);
    audit = false;
    ::operator delete (positive);
    check (newCalls.load() == 1, "allocation-audit positive control");
    newCalls = 0;
    const Profile fast {100., 128, true, "Extreme-fast"};
    const Profile ultra {128., 256, false, "Ultra"};
    for (unsigned seed : {1940699185u, 430445108u}) {
        trackerFixture ({96000., 311.127, 311.127, .60, seed, fast, false, "unsupported-fold-noise"});
        actualEngineNoise (seed);
    }
    trackerFixture ({44100., 180., 360., .60, 2718281828u, fast, true, "A-B-gliss-regression"});
    trackerFixture ({48000., 180., 360., .60, 2718281828u, ultra, true, "A-B-gliss-regression"});
    // A publication guard must not restore the old permanent octave latch.
    for (double rate : {44100., 48000., 96000.})
        for (const auto profile : {fast, ultra}) {
            trackerFixture ({rate, 220., 440., 0., 0x9219f23u, profile, false, "true-octave-up"});
            trackerFixture ({rate, 440., 220., 0., 0x9219f23u, profile, false, "true-octave-down"});
        }
    resetPending();
    std::printf ("SUMMARY checks=%d failures=%d audited_cpp_new_calls=%u\n", checks, failures, newCalls.load());
    return failures ? 1 : 0;
}
