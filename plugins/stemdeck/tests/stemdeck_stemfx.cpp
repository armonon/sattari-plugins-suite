// Stem-scoped FX: the phase-alignment contract.
//
// The four stems are split from ONE source and summed straight back together. If one
// stem's plugin chain reports latency and the others don't, the sum comb-filters — a
// far worse failure than a plain delay, and one that is inaudible on a sine and
// obvious on a mix. This test pins the compensation.
//
// It drives TrackDeckBody's stem compensation directly with a synthetic "plugin" that
// delays by a known amount, and asserts the summed output stays phase-coherent.

#include "TrackDeckBody.h"
#include "MasterFx.h"
#include "MasterMonitor.h"
#include "InputBody.h"
#include <iostream>
#include <cmath>
#include <vector>

namespace
{
int failures = 0;

void check (bool ok, const juce::String& what)
{
    std::cout << (ok ? "  ok   " : "  FAIL ") << what << "\n";
    if (! ok) ++failures;
}

// A stand-in for a hosted plugin that reports `latency` samples of delay.
struct DelayPlugin
{
    int latency = 0;
    std::vector<std::vector<float>> line;
    int w = 0;

    void prepare (int channels, int cap)
    {
        line.assign ((size_t) channels, std::vector<float> ((size_t) juce::jmax (1, cap), 0.0f));
        w = 0;
    }

    void process (juce::AudioBuffer<float>& b)
    {
        if (latency <= 0) return;
        const int cap = (int) line[0].size();
        int wi = w;
        for (int c = 0; c < b.getNumChannels() && c < (int) line.size(); ++c)
        {
            auto* io = b.getWritePointer (c);
            auto& dl = line[(size_t) c];
            wi = w;
            for (int i = 0; i < b.getNumSamples(); ++i)
            {
                const int ri = (wi - latency + cap) % cap;
                const float out = dl[(size_t) ri];
                dl[(size_t) wi] = io[i];
                io[i] = out;
                wi = (wi + 1) % cap;
            }
        }
        w = wi;
    }
};
} // namespace

#include "progressive_stems_contract.h"
#include "native_progressive_contract.h"

int main()
{
    std::cout << "StemFx contract\n";
    checkProgressiveStems();
    checkNativeProgressiveStems();

    constexpr double sr = 48000.0;
    constexpr int block = 512, channels = 2;

    // Pin the existing transfer function while optimizing stationary controls.
    // This independent scalar reference intentionally performs the old gain
    // conversions every sample and includes automation/clamp changes.
    {
        EQProcessor eq;
        eq.prepare (sr, 2);
        std::array<float, 2> state {};
        std::array<float, 2> coeff {};
        const float hz[] { 220.0f, 6000.0f };
        for (size_t i = 0; i < coeff.size(); ++i)
            coeff[i] = juce::jlimit (0.001f, 0.999f, 1.0f - std::exp (
                -2.0f * juce::MathConstants<float>::pi * hz[i] / (float) sr));
        float worst = 0.0f;
        for (int i = 0; i < 48000; ++i)
        {
            const float source = 0.3f * std::sin ((float) i * 0.19f);
            for (size_t band = 0; band < state.size(); ++band)
                state[band] += coeff[band] * (source - state[band]);
            const float loDb = i < 12000 ? 0.0f : i < 24000 ? 6.0f : -30.0f;
            const float miDb = i < 24000 ? -3.0f : 20.0f;
            const float hiDb = i < 36000 ? 9.0f : 0.0f;
            const auto gain = [] (float db)
            { return juce::Decibels::decibelsToGain (juce::jlimit (-24.0f, 12.0f, db)); };
            const float low = state[0], mid = state[1] - state[0], high = source - state[1];
            const float reference = low * gain (loDb)
                + mid * gain (miDb)
                + high * gain (hiDb);
            float left = source, right = source;
            eq.processSample (left, right, loDb, miDb, hiDb);
            worst = juce::jmax (worst, std::abs (left - reference), std::abs (right - reference));
        }
        check (worst < 1.0e-6f, "cached EQ matches its reference across automation and gain clamps");

        // An EQ nobody has touched must not be in the sound at all.
        eq.reset();
        bool untouched = true;
        for (int i = 0; i < 48000; ++i)
        {
            const float source = 0.3f * std::sin ((float) i * 0.19f) + 0.2f * std::sin ((float) i * 1.7f);
            float left = source, right = -source;
            eq.processSample (left, right, 0.0f, 0.0f, 0.0f);
            untouched = untouched && left == source && right == -source;
        }
        check (untouched, "with every knob at zero the EQ passes audio bit for bit");
    }

    {
        InputBody input;
        input.prepare (sr, block, 2);
        input.setLowDb (9.0f);
        juce::AudioBuffer<float> source (1, block), output (2, block / 2);
        juce::FloatVectorOperations::fill (source.getWritePointer (0), 0.05f, block);
        output.clear();
        BlockContext ctx;
        ctx.inputAudio = &source;
        ctx.numSamples = block; // destination is deliberately shorter
        input.processInto (output, ctx);
        check (std::abs (input.getInputPeak() - output.getMagnitude (0, output.getNumSamples())) < 1.0e-6f
                   && input.getInputPeak() > 0.06f,
               "input meter measures processed EQ gain and rendering respects destination capacity");
    }

    // ── 1. Compensation aligns stems with unequal chain latency ──────────────
    {
        TrackDeckBody body;
        body.prepare (sr, block, channels);

        // Only the vocals stem (index 3) hosts a plugin, with 128 samples of latency.
        constexpr int kLatency = 128;
        body.setStemChainLatency (3, kLatency);
        check (body.getMaxStemChainLatency() == kLatency, "max stem latency reports the slowest stem");

        DelayPlugin vox; vox.latency = kLatency; vox.prepare (channels, 4096);

        // Feed each stem an identical impulse train; after compensation every stem must
        // present the SAME sample at the same index, so the sum is coherent.
        std::array<juce::AudioBuffer<float>, 4> stems;
        for (auto& s : stems) { s.setSize (channels, block); }

        int impulseAt = -1;
        std::array<int, 4> peakIndex { -1, -1, -1, -1 };

        for (int blk = 0; blk < 8; ++blk)
        {
            for (int s = 0; s < 4; ++s)
            {
                stems[(size_t) s].clear();
                // One impulse in block 1, sample 40, on every stem.
                if (blk == 1)
                    for (int c = 0; c < channels; ++c)
                        stems[(size_t) s].setSample (c, 40, 1.0f);
            }
            if (blk == 1) impulseAt = 1 * block + 40;

            // The vocals stem goes through its "plugin".
            vox.process (stems[3]);

            juce::AudioBuffer<float>* ptrs[4] = { &stems[0], &stems[1], &stems[2], &stems[3] };
            body.testApplyStemCompensation (ptrs, channels, block);

            for (int s = 0; s < 4; ++s)
                for (int i = 0; i < block; ++i)
                    if (peakIndex[(size_t) s] < 0 && stems[(size_t) s].getSample (0, i) > 0.5f)
                        peakIndex[(size_t) s] = blk * block + i;
        }

        check (impulseAt > 0, "impulse was injected");
        const bool allFound = peakIndex[0] >= 0 && peakIndex[1] >= 0 && peakIndex[2] >= 0 && peakIndex[3] >= 0;
        check (allFound, "every stem produced its impulse");
        if (allFound)
        {
            const bool aligned = peakIndex[0] == peakIndex[1]
                              && peakIndex[1] == peakIndex[2]
                              && peakIndex[2] == peakIndex[3];
            check (aligned, "all four stems land on the SAME sample after compensation"
                            " (got " + juce::String (peakIndex[0]) + "/" + juce::String (peakIndex[1])
                          + "/" + juce::String (peakIndex[2]) + "/" + juce::String (peakIndex[3]) + ")");
            check (peakIndex[0] == impulseAt + kLatency,
                   "the whole deck is delayed by exactly the slowest stem");
        }
    }

    // ── 2. No latency anywhere == no delay and no work ───────────────────────
    {
        TrackDeckBody body;
        body.prepare (sr, block, channels);
        check (body.getMaxStemChainLatency() == 0, "no stem chains -> zero latency");

        std::array<juce::AudioBuffer<float>, 4> stems;
        for (auto& s : stems) { s.setSize (channels, block); s.clear(); s.setSample (0, 7, 1.0f); }
        juce::AudioBuffer<float>* ptrs[4] = { &stems[0], &stems[1], &stems[2], &stems[3] };
        body.testApplyStemCompensation (ptrs, channels, block);
        bool untouched = true;
        for (auto& s : stems) untouched = untouched && s.getSample (0, 7) > 0.99f;
        check (untouched, "zero-latency path passes stems through untouched");
    }

    // ── 3. Master space tail is bounded and cannot return from stale state ──
    {
        MasterFx masterFx;
        masterFx.prepare (sr, block, channels);
        juce::AudioBuffer<float> audio (channels, block);

        audio.clear();
        audio.setSample (0, 0, 1.0f);
        audio.setSample (1, 0, 1.0f);
        masterFx.process (audio, 0.5f, 1.0f);
        check (masterFx.hasActiveTail(), "master space send arms a bounded tail on signal");

        const int tailBlocks = (int) std::ceil ((sr * 8.0) / (double) block);
        for (int i = 0; i < tailBlocks; ++i)
        {
            audio.clear();
            masterFx.process (audio, 0.5f, 1.0f);
        }
        check (! masterFx.hasActiveTail(),
               "master space processing sleeps after eight seconds of digital silence");

        audio.clear();
        audio.setSample (0, 0, 1.0f);
        audio.setSample (1, 0, 1.0f);
        masterFx.process (audio, 0.5f, 1.0f);
        check (masterFx.hasActiveTail(), "new master signal wakes the space processor");

        audio.clear();
        masterFx.process (audio, 0.5f, 0.0f);
        check (! masterFx.hasActiveTail(),
               "hard-bypassing the send clears its tail instead of preserving stale audio");
    }

    // ── 4. Control-room utilities are predictable and independently testable ──
    {
        stemdeck::MasterMonitor monitor;
        juce::AudioBuffer<float> audio (channels, 64);

        for (int c = 0; c < channels; ++c)
            for (int i = 0; i < audio.getNumSamples(); ++i)
                audio.setSample (c, i, c == 0 ? 0.5f : -0.5f);
        for (int pass = 0; pass < 12; ++pass)
            monitor.analyze (audio);
        check (monitor.getCorrelation() < -0.85f,
               "stereo-image meter exposes strongly anti-phase material");
        check (std::abs (monitor.getRms() - 0.5f) < 1.0e-6f,
               "master RMS measures stereo energy before monitor audition");

        monitor.setMono (true);
        monitor.processOutput (audio);
        check (audio.getMagnitude (0, audio.getNumSamples()) < 1.0e-6f,
               "mono audition reveals anti-phase cancellation");
        check (std::abs (monitor.getRms() - 0.5f) < 1.0e-6f,
               "monitor mono does not rewrite program RMS");
        monitor.analyze (audio);
        check (monitor.getRms() == 0.0f, "master RMS returns to silence");

        audio.clear();
        for (int c = 0; c < channels; ++c)
            for (int i = 0; i < audio.getNumSamples(); ++i)
                audio.setSample (c, i, 1.0f);
        monitor.setMono (false);
        monitor.setDim (true);
        monitor.processOutput (audio);
        const float dimGain = juce::Decibels::decibelsToGain (-12.0f);
        check (std::abs (audio.getSample (0, 0) - dimGain) < 1.0e-5f,
               "monitor Dim applies exactly -12 dB");

        monitor.setDim (false);
        monitor.setMute (true);
        monitor.processOutput (audio);
        check (audio.getMagnitude (0, audio.getNumSamples()) < 1.0e-6f,
               "monitor Mute silences the hardware-output buffer");

        monitor.resetMeter();
        check (std::abs (monitor.getCorrelation()) < 1.0e-6f,
               "master meter reset clears accumulated correlation");
        juce::AudioBuffer<float> monoAudio (1, 64);
        juce::FloatVectorOperations::fill (monoAudio.getWritePointer (0), 0.25f, 64);
        monitor.analyze (monoAudio);
        check (std::abs (monitor.getRms() - 0.25f) < 1.0e-6f,
               "mono output configurations retain accurate master RMS");
    }

    std::cout << (failures == 0 ? "STEMFX_OK\n" : "STEMFX_FAILED\n");
    return failures == 0 ? 0 : 1;
}
