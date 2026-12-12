// Actual-processor gates: source-time deadlines, unrounded public pitch snapshots,
// independently specified signals, and callback allocation instrumentation.
#include "PluginProcessor.h"
#if SATTARI_STUDIO_ALLOCATION_AUDIT
#include "AllocationAuditControls.h"
#endif
#include <algorithm>
#include <cmath>
#include <cstdio>

namespace {
using Processor = SattariAutoPitchAudioProcessor;
struct Case {
    const char* name;
    double before, after;
    int shape = 0;
    double noise = 0.0;
    bool silence = false, reset = false, glitch = false;
    int source = 4;
};
void set (Processor& p, const char* id, float value)
{
    auto* parameter = p.parameters().getParameter (id);
    parameter->setValueNotifyingHost (parameter->convertTo0to1 (value));
}
double wave (double phase, int shape)
{
    if (shape == 1) return .65*std::sin (phase) + .25*std::sin (2*phase) + .1*std::sin (3*phase);
    if (shape == 2) return .7*std::sin (2*phase) + .3*std::sin (3*phase);
    if (shape == 3) return .1*std::sin (phase) + .9*std::sin (2*phase);
    return std::sin (phase);
}
struct Head : juce::AudioPlayHead {
    double rate;
    juce::int64 sample = 0;
    explicit Head (double sr) : rate (sr) {}
    juce::Optional<PositionInfo> getPosition() const override
    {
        PositionInfo p; p.setIsPlaying (true); p.setTimeInSamples (sample);
        p.setTimeInSeconds ((double) sample/rate); p.setBpm (120.0); return p;
    }
};
bool run (double rate, const Case& test, bool varyingBlocks = false)
{
    Processor p; Head head (rate); p.setPlayHead (&head);
    p.setNonRealtime (false); p.setRateAndBufferSizeDetails (rate, 512);
    set (p, "neuralPitch", 0); set (p, "autoKey", 0); set (p, "followSongKey", 0);
    set (p, "liveMode", 0); set (p, "polyphonic", 0); set (p, "xposeMode", 0);
    set (p, "enableCorrection", 1); set (p, "doNoHarm", 0); set (p, "humanize", 0);
    set (p, "scaleMode", 2); set (p, "vocalRange", (float) test.source);
    p.prepareToPlay (rate, 512);
    ((juce::AsyncUpdater&) p).handleUpdateNowIfNeeded();
    juce::AudioBuffer<float> audio (std::max (p.getTotalNumInputChannels(), p.getTotalNumOutputChannels()), 512);
    juce::MidiBuffer midi; midi.ensureSize (4096);
    const int change = (int) std::lround (.3*rate), gap = test.silence ? (int) std::lround (.1*rate) : 0;
    // Mixed old/new frame + one full candidate-confirmation frame + three hops.
    // No output alignment or best-fit lag is estimated from the results.
    const int deadline = change + gap + 2*2048 + 3*256;
    const int end = deadline + (int) std::lround (.22*rate);
    double phase = 0.0, worst = 0.0;
    unsigned rng = 0x9219f23u;
    int count = 0, correct = 0, voiced = 0, glitchOctaves = 0, partition = 0;
    unsigned long long allocations = 0;
    bool finite = true; bool printedAllocation = false;
    for (int done = 0; done < end;)
    {
        if (test.reset && done == change)
        {
#if SATTARI_STUDIO_ALLOCATION_AUDIT
            sattari_allocation_audit_begin();
#endif
            p.reset();
#if SATTARI_STUDIO_ALLOCATION_AUDIT
            AllocationSnapshot resetCounts; sattari_allocation_audit_end (&resetCounts);
            allocations += resetCounts.allocations;
            if (resetCounts.allocations && ! printedAllocation) {
                printedAllocation = true;
                std::printf ("ALLOCATION_DIAGNOSTIC rate=%.0f case=%s variable=%d sample=%d phase=reset\n", rate, test.name, varyingBlocks, done);
                sattari_allocation_audit_print ("RESET", &resetCounts); sattari_allocation_audit_print_traces();
            }
#endif
        }
        constexpr int sizes[] { 64, 127, 512, 31, 257 };
        int n = std::min (varyingBlocks ? sizes[partition++ % 5] : 64, end - done);
        if (test.reset && done < change) n = std::min (n, change - done);
        audio.setSize (audio.getNumChannels(), n, false, false, true); audio.clear();
        double currentHz = test.before;
        for (int i = 0; i < n; ++i)
        {
            const int sourceSample = done + i;
            currentHz = sourceSample < change ? test.before : test.after;
            if (test.glitch && sourceSample >= change + 2*256) currentHz = test.before;
            phase += juce::MathConstants<double>::twoPi*currentHz/rate;
            rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5;
            float x = (float) (.2*(wave (phase, sourceSample < change ? 0 : test.shape)
                + test.noise*((double) rng/4294967295.0*2.0 - 1.0)));
            if (sourceSample >= change && sourceSample < change + gap) x = 0.0f;
            for (int ch = 0; ch < 2; ++ch) audio.setSample (ch, i, x);
        }
        midi.clear();
#if SATTARI_STUDIO_ALLOCATION_AUDIT
        sattari_allocation_audit_begin();
#endif
        p.processBlock (audio, midi);
#if SATTARI_STUDIO_ALLOCATION_AUDIT
        AllocationSnapshot counts; sattari_allocation_audit_end (&counts);
        allocations += counts.allocations;
        if (counts.allocations && ! printedAllocation) {
            printedAllocation = true;
            std::printf ("ALLOCATION_DIAGNOSTIC rate=%.0f case=%s variable=%d sample=%d callback=%d phase=process\n", rate, test.name, varyingBlocks, done, n);
            sattari_allocation_audit_print ("CALLBACK", &counts); sattari_allocation_audit_print_traces();
        }
#endif
        const auto frame = p.getDebugFrame();
        const double hz = 440.0*std::pow (2.0, (frame.detectedMidi - 69.0)/12.0);
        finite &= std::isfinite (hz) && std::isfinite (frame.confidence);
        for (int ch = 0; ch < 2; ++ch)
            for (int i = 0; i < n; ++i) finite &= std::isfinite (audio.getSample (ch, i));
        done += n; head.sample += n;
        if (test.glitch && done >= change && frame.voiced
            && std::abs (1200.0*std::log2 (hz/test.before)) > 600.0) ++glitchOctaves;
        if (done >= deadline)
        {
            ++count; voiced += frame.voiced;
            const double error = frame.voiced ? std::abs (1200.0*std::log2 (hz/currentHz)) : 1.0e6;
            worst = std::max (worst, error); correct += error <= 50.0;
        }
    }
    const bool pass = finite && allocations == 0 && glitchOctaves == 0
        && correct >= count*(test.noise > 0.0 ? .95 : 1.0);
    std::printf ("%s rate=%.0f case=%s variable_blocks=%d correct=%d/%d voiced=%d worst_cents=%.6f glitch_octaves=%d allocations=%llu deadline_ms=%.3f\n",
        pass ? "PASS" : "FAIL", rate, test.name, varyingBlocks, correct, count, voiced, worst,
        glitchOctaves, allocations, 1000.0*(deadline - change - gap)/rate);
    return pass;
}
}
int main()
{
    juce::ScopedJuceInitialiser_GUI init;
#if SATTARI_STUDIO_ALLOCATION_AUDIT
    sattari_allocation_audit_prepare();
    if (!allocation_audit::positiveControls()) return 2;
    AllocationSnapshot empty;
    sattari_allocation_audit_begin(); sattari_allocation_audit_end (&empty);
    if (empty.allocations != 0) return 2;
    std::puts ("ALLOCATION SCOPE: callback/reset thread, C/zone/typed APIs and C++ new; workers and private VM allocation excluded");
#else
    std::puts ("ALLOCATION AUDIT UNAVAILABLE: detection gates only; zero-allocation claim requires audit-enabled build");
#endif
    const Case cases[] {
        { "octave-up", 220, 440 }, { "octave-down", 440, 220 },
        { "major-seventh", 220, 392 }, { "fifth", 220, 330 },
        { "up-rich", 220, 440, 1 }, { "down-rich", 440, 220, 1 },
        { "up-missing-fundamental", 220, 440, 2 }, { "down-missing-fundamental", 440, 220, 2 },
        { "up-dominant-second", 220, 440, 3 }, { "down-dominant-second", 440, 220, 3 },
        { "stationary-dominant-second", 220, 220, 3 }, { "stationary-missing-fundamental", 220, 220, 2 },
        { "stationary-noise012", 220, 220, 1, .12 }, { "stationary-noise035", 220, 220, 1, .35 },
        { "stationary-noise060", 220, 220, 1, .60 },
        { "up-noise035", 220, 440, 1, .35 }, { "down-noise035", 440, 220, 1, .35 },
        { "silence", 220, 440, 0, 0, true }, { "reset", 220, 440, 0, 0, false, true },
        { "brief-glitch", 220, 440, 0, 0, false, false, true },
        { "lower-edge", 100, 200, 1 }, { "upper-edge", 420, 840, 1 },
        { "wide-low", 70, 140, 1, 0, false, false, false, 0 },
        { "soprano-high", 590, 1180, 1, 0, false, false, false, 6 }
    };
    int passed = 0, total = 0;
    for (double rate : { 44100.0, 48000.0, 96000.0 })
    {
        for (const auto& c : cases) { ++total; passed += run (rate, c); }
        for (int i : { 0, 8, 14, 19 }) { ++total; passed += run (rate, cases[i], true); }
    }
    std::printf ("Studio reacquisition: %d/%d passed\n", passed, total);
    return passed == total ? 0 : 1;
}
