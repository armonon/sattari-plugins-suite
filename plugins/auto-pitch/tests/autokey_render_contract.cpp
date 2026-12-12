#include "PluginProcessor.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <new>
#include <stdexcept>
#include <vector>

// Count C++ heap allocations only inside the simulated audio callback. Fixture
// setup, output collection, and the optional neural worker are outside the scope.
static thread_local bool countAllocations = false;
static thread_local size_t allocations = 0;
void* operator new (size_t n)
{
    if (countAllocations) ++allocations;
    if (auto* p = std::malloc (n == 0 ? 1 : n)) return p;
    throw std::bad_alloc();
}
void* operator new[] (size_t n) { return ::operator new (n); }
void operator delete (void* p) noexcept { std::free (p); }
void operator delete[] (void* p) noexcept { std::free (p); }
void operator delete (void* p, size_t) noexcept { std::free (p); }
void operator delete[] (void* p, size_t) noexcept { std::free (p); }

namespace
{
using Processor = SattariAutoPitchAudioProcessor;
using Key = Processor::KeyOrigin;
using Clock = std::chrono::steady_clock;
int failures = 0;

double threadCpuMicros()
{
   #if defined(CLOCK_THREAD_CPUTIME_ID)
    timespec value {};
    if (clock_gettime (CLOCK_THREAD_CPUTIME_ID, &value) == 0)
        return (double) value.tv_sec * 1.0e6 + (double) value.tv_nsec * 0.001;
   #endif
    return 0.0; // Unsupported platforms retain the wall-time diagnostic only.
}

void check (bool passed, const char* name)
{
    std::printf ("%s %s\n", passed ? "PASS" : "FAIL", name);
    if (! passed) ++failures;
}

void param (Processor& p, const char* id, float value)
{
    auto* v = p.parameters().getParameter (id);
    if (v == nullptr) throw std::runtime_error (id);
    v->setValueNotifyingHost (v->convertTo0to1 (value));
}

void prepare (Processor& p, double rate, int block, bool offline,
              bool poly, bool sidechain, bool autoKey = true)
{
    if (sidechain)
    {
        auto layout = p.getBusesLayout();
        layout.inputBuses.set (1, juce::AudioChannelSet::stereo());
        if (! p.setBusesLayout (layout)) throw std::runtime_error ("sidechain layout rejected");
    }
    param (p, "followSongKey", 0); param (p, "autoKey", autoKey ? 1.0f : 0.0f);
    param (p, "polyphonic", poly ? 1.0f : 0.0f); param (p, "amount", 1);
    param (p, "enableCorrection", 1); param (p, "neuralPitch", 0);
    param (p, "xposeMode", 0); param (p, "doNoHarm", 0);
    p.setNonRealtime (offline);
    p.setRateAndBufferSizeDetails (rate, block);
    p.prepareToPlay (rate, block);
}

juce::AudioBuffer<float> material (double rate, int seconds, int transpose, bool vocal = false)
{
    const int count = ((int) std::ceil (rate * seconds) + 127) / 128 * 128;
    juce::AudioBuffer<float> input (2, count);
    constexpr int chords[8][3] = { {60,64,67}, {60,64,67}, {60,65,69}, {59,62,67},
                                  {60,64,67}, {60,65,69}, {59,62,67}, {60,64,67} };
    std::array<double, 3> phase {};
    for (int i = 0; i < count; ++i)
    {
        float mix = 0, lead = 0;
        const int chord = ((int) (i / rate)) % 8;
        for (size_t voice = 0; voice < phase.size(); ++voice)
        {
            const double midi = chords[chord][voice] + transpose + (voice == 1 ? -0.25 : 0.25);
            const double hz = 440.0 * std::pow (2.0, (midi - 69.0) / 12.0);
            const float sample = 0.065f * (float) (std::sin (phase[voice]) + 0.25 * std::sin (2 * phase[voice]));
            mix += sample;
            if (voice == 0) lead = sample;
            phase[voice] += juce::MathConstants<double>::twoPi * hz / rate;
        }
        input.setSample (0, i, vocal ? lead : mix);
        input.setSample (1, i, mix); // independent fixture source for the sidechain
    }
    return input;
}

struct Render
{
    std::vector<float> samples;
    std::vector<Key> keys;
    std::vector<double> callbackMicros;
    std::vector<double> callbackCpuMicros;
    size_t heapAllocations = 0;
    bool finite = true;
};

Render render (Processor& p, const juce::AudioBuffer<float>& input, int blockSize,
               bool sidechain, bool sidechainSilent = false, bool profile = false)
{
    Render out;
    const int total = input.getNumSamples();
    out.samples.resize ((size_t) total);
    out.keys.reserve ((size_t) ((total + blockSize - 1) / blockSize));
    out.callbackMicros.reserve (out.keys.capacity());
    out.callbackCpuMicros.reserve (out.keys.capacity());
    juce::AudioBuffer<float> buffer (sidechain ? 4 : 2, blockSize);
    juce::MidiBuffer midi;
    midi.ensureSize (2048);
    for (int pos = 0; pos < total; pos += blockSize)
    {
        const int count = std::min (blockSize, total - pos);
        buffer.setSize (sidechain ? 4 : 2, count, false, false, true);
        for (int ch = 0; ch < 2; ++ch) buffer.copyFrom (ch, 0, input, 0, pos, count);
        if (sidechain)
            for (int ch = 2; ch < 4; ++ch)
                if (sidechainSilent) buffer.clear (ch, 0, count);
                else buffer.copyFrom (ch, 0, input, 1, pos, count);
        midi.clear();
        // Warm-up excludes first-use runtime initialization, but includes every
        // analysis-frame/section boundary after one second of audio.
        countAllocations = profile && pos >= (int) p.getSampleRate();
        allocations = 0;
        const auto cpuStart = profile ? threadCpuMicros() : 0.0;
        const auto start = Clock::now();
        p.processBlock (buffer, midi);
        const auto elapsed = Clock::now() - start;
        const auto cpuElapsed = profile ? threadCpuMicros() - cpuStart : 0.0;
        countAllocations = false;
        out.heapAllocations += allocations;
        if (pos >= (int) p.getSampleRate())
        {
            out.callbackMicros.push_back (std::chrono::duration<double, std::micro> (elapsed).count());
            out.callbackCpuMicros.push_back (cpuElapsed);
        }
        out.keys.push_back (p.currentKeyOrigin());
        for (int i = 0; i < count; ++i)
        {
            const float value = buffer.getSample (0, i);
            out.samples[(size_t) (pos + i)] = value;
            out.finite = out.finite && std::isfinite (value) && value == buffer.getSample (1, i);
        }
    }
    return out;
}

bool sameKeys (const std::vector<Key>& a, const std::vector<Key>& b)
{
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i)
        if (a[i].root != b[i].root || a[i].scale != b[i].scale
            || a[i].confidence != b[i].confidence || a[i].source != b[i].source) return false;
    return true;
}

void compare (const Render& a, const Render& b, const char* name)
{
    double maxDifference = 0;
    if (a.samples.size() == b.samples.size())
        for (size_t i = 0; i < a.samples.size(); ++i)
            maxDifference = std::max (maxDifference, std::abs ((double) a.samples[i] - b.samples[i]));
    std::printf ("  %s max_audio_difference=%.9g\n", name, maxDifference);
    check (a.finite && b.finite && a.samples == b.samples && sameKeys (a.keys, b.keys), name);
}

void parity (double rate, int block, bool poly)
{
    std::printf ("AutoKey render %.0f Hz / %d / %s\n", rate, block, poly ? "Poly main" : "vocal sidechain");
    const auto c = material (rate, 8, 0, ! poly);
    const auto d = material (rate, 8, 2, ! poly);
    Processor playback, offline, fresh;
    prepare (playback, rate, block, false, poly, ! poly);
    prepare (offline, rate, block, true, poly, ! poly);
    const auto live = render (playback, c, block, ! poly);
    const auto bounce = render (offline, c, block, ! poly);
    compare (live, bounce, "same audio and key trace in realtime/offline");
    const auto last = live.keys.back();
    std::printf ("  final C fixture key root=%d scale=%d confidence=%.9g\n",
                 last.root, last.scale, last.confidence);
    if (poly && rate == 44100.0)
    {
        // This detuned eight-second fixture has a low margin at 44.1 kHz:
        // SongKey's last published frame is 0.091 and the HPCP fallback is 0.019.
        // The untouched factory key must therefore remain Chromatic/No Result.
        check (last.confidence < Processor::kMinBusKeyConfidence && last.scale == 2,
               "eight-second 44.1k fixture reports No Result and stays chromatic");
        // Continue the identical waveform through two more tonic bars. This
        // establishes a positive acquisition case without changing any gate.
        auto completeC = material (rate, 10, 0);
        juce::AudioBuffer<float> continuation (completeC.getArrayOfWritePointers(), 2,
            c.getNumSamples(), completeC.getNumSamples() - c.getNumSamples());
        const auto matured = render (offline, continuation, block, false);
        const auto acquired = matured.keys.back();
        std::printf ("  final ten-second C fixture key root=%d scale=%d confidence=%.9g\n",
                     acquired.root, acquired.scale, acquired.confidence);
        check (matured.finite && acquired.root == 0 && acquired.scale == 0
                   && acquired.confidence >= Processor::kMinBusKeyConfidence,
               "same 44.1k fixture acquires C major after ten seconds");
    }
    else
        check (last.root == 0 && last.scale == 0 && last.confidence >= Processor::kMinBusKeyConfidence,
               "full-mix estimator acquires C major");

    playback.setNonRealtime (true);
    playback.reset();
    check (playback.currentKeyOrigin().confidence < Processor::kMinBusKeyConfidence,
           "reset immediately invalidates prior key");
    prepare (fresh, rate, block, true, poly, ! poly);
    const auto resetRender = render (playback, d, block, ! poly);
    const auto freshRender = render (fresh, d, block, ! poly);
    compare (resetRender, freshRender, "warm playback then offline reset equals fresh offline");
    const auto resetKey = resetRender.keys.back();
    std::printf ("  final D fixture key root=%d scale=%d confidence=%.9g\n",
                 resetKey.root, resetKey.scale, resetKey.confidence);
    check (resetKey.root == 2 && resetKey.scale == 0
               && resetKey.confidence >= Processor::kMinBusKeyConfidence,
           "reset full-mix estimator acquires the new D major key");

    if (poly)
    {
        Processor silent;
        prepare (silent, rate, block, true, true, true);
        compare (bounce, render (silent, c, block, true, true),
                 "silent connected sidechain equals disconnected main fallback");
        silent.releaseResources();
        if (rate == 48000.0)
        {
            Processor partitioned;
            prepare (partitioned, rate, 64, true, true, false);
            const auto small = render (partitioned, c, 64, false);
            check (small.finite && small.samples == bounce.samples
                       && sameKeys ({ small.keys.back() }, { bounce.keys.back() }),
                   "Poly AutoKey output is identical across 64/512 callbacks");
            partitioned.releaseResources();
        }
    }
    playback.releaseResources(); offline.releaseResources(); fresh.releaseResources();
}

void safety (int block)
{
    const auto input = material (48000, 18, 0);
    for (bool enabled : {false, true})
    {
        Processor p; prepare (p, 48000, block, false, true, false, enabled);
        auto result = render (p, input, block, false, false, true);
        check (result.finite && result.heapAllocations == 0,
               "Poly audio callback allocates zero times across 15-second section boundary");
        const double budget = 1.0e6 * block / 48000.0;
        for (size_t i = 0; i < result.callbackMicros.size(); ++i)
            if (result.callbackMicros[i] > budget)
                std::printf ("CPU_OUTLIER block=%d AutoKey=%d sample=%zu wall_us=%.3f thread_us=%.3f\n",
                             block, enabled, (size_t) ((48000 + block - 1) / block * block) + i * (size_t) block,
                             result.callbackMicros[i], result.callbackCpuMicros[i]);
        std::sort (result.callbackMicros.begin(), result.callbackMicros.end());
        const auto percentile = [&] (double fraction)
        { return result.callbackMicros[(size_t) (fraction * (double) (result.callbackMicros.size() - 1))]; };
        const auto over = std::count_if (result.callbackMicros.begin(), result.callbackMicros.end(),
                                        [budget] (double micros) { return micros > budget; });
        std::printf ("CPU_DIAGNOSTIC poly 48000/%d AutoKey=%d allocations=%zu p50_us=%.3f p95_us=%.3f p99_us=%.3f max_us=%.3f budget_us=%.3f over_budget=%td/%zu\n",
                     block, enabled, result.heapAllocations, percentile (0.50), percentile (0.95),
                     percentile (0.99), result.callbackMicros.back(), budget, over, result.callbackMicros.size());
        std::sort (result.callbackCpuMicros.begin(), result.callbackCpuMicros.end());
        const auto cpuOver = std::count_if (result.callbackCpuMicros.begin(), result.callbackCpuMicros.end(),
                                           [budget] (double value) { return value > budget; });
        std::printf ("THREAD_CPU poly 48000/%d AutoKey=%d p99_us=%.3f max_us=%.3f over_budget=%td/%zu\n",
                     block, enabled, result.callbackCpuMicros[(size_t) (0.99 * (double) (result.callbackCpuMicros.size() - 1))],
                     result.callbackCpuMicros.back(), cpuOver, result.callbackCpuMicros.size());
        // Timings are reported, not a portable pass: test-machine contention is
        // not a product CPU qualification. Allocation and render invariants gate.
        p.releaseResources();
    }
}
}

int main (int argc, char** argv)
{
    juce::ScopedJuceInitialiser_GUI gui;
   #if JUCE_WINDOWS
    _putenv_s ("SATTARI_SESSION_ID", "autokey-render-contract");
   #else
    setenv ("SATTARI_SESSION_ID", "autokey-render-contract", 1);
   #endif
    const bool performanceOnly = argc > 1 && juce::String (argv[1]) == "--performance-only";
    const bool parityOnly = argc > 1 && juce::String (argv[1]) == "--parity-only";
    if (parityOnly)
    {
        const double rate = argc > 2 ? std::strtod (argv[2], nullptr) : 44100.0;
        if (rate != 44100.0 && rate != 48000.0) return 2;
        parity (rate, 512, true);
        std::printf ("AutoKey render contract: %d failures\n", failures);
        return failures == 0 ? 0 : 1;
    }
    if (! performanceOnly)
    {
        for (double rate : {44100.0, 48000.0}) parity (rate, 512, true);
        parity (48000, 128, false);
    }
    safety (64); safety (128);
    std::printf ("AutoKey render contract: %d failures\n", failures);
    return failures == 0 ? 0 : 1;
}
