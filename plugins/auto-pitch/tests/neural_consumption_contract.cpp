#include "PluginProcessor.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <stdexcept>
#include <thread>

namespace
{
using Processor = SattariAutoPitchAudioProcessor;
using Clock = std::chrono::steady_clock;
int checks = 0, failures = 0;
void expect (bool pass, const char* message)
{
    ++checks; failures += !pass;
    std::printf ("%s %s\n", pass ? "PASS" : "FAIL", message);
}
void set (Processor& processor, const char* id, float value)
{
    auto* p = processor.parameters().getParameter (id);
    if (p == nullptr) throw std::runtime_error (std::string ("missing parameter: ") + id);
    p->setValueNotifyingHost (p->convertTo0to1 (value));
}
struct Head : juce::AudioPlayHead
{
    double rate = 48000.0;
    juce::int64 sample = 0;
    juce::Optional<PositionInfo> getPosition() const override
    {
        PositionInfo p; p.setTimeInSamples (sample); p.setTimeInSeconds (sample/rate);
        p.setIsPlaying (true); p.setBpm (120.0); p.setPpqPosition (2.0*sample/rate); return p;
    }
};
struct Stream
{
    Processor& processor;
    Head& head;
    double phase = 0.0;
    juce::AudioBuffer<float> audio { 2, 512 };
    juce::MidiBuffer midi;
    bool finite = true;
    double squaredEnergy = 0.0;
    int partition = 0;
    void run (double seconds, bool realtime)
    {
        const auto start = Clock::now();
        const int total = (int) std::lround (seconds * head.rate);
        constexpr int sizes[] { 64, 127, 512, 31, 257 };
        for (int done = 0; done < total;)
        {
            const int n = std::min (sizes[partition++ % 5], total-done);
            audio.setSize (2, n, false, false, true);
            for (int i = 0; i < n; ++i)
            {
                // Deliberately off-grid, stationary harmonic voice. The neural
                // estimate is real pinned-model inference, not injected results.
                const double value = .16 * (std::sin (phase) + .23*std::sin (2*phase)
                                          + .08*std::sin (3*phase));
                phase += juce::MathConstants<double>::twoPi * 220.7 / head.rate;
                audio.setSample (0, i, (float) value);
                audio.setSample (1, i, (float) value);
            }
            midi.clear(); processor.processBlock (audio, midi);
            for (int ch = 0; ch < 2; ++ch)
                for (int i = 0; i < n; ++i)
                {
                    const auto sample = audio.getSample (ch, i);
                    finite &= std::isfinite (sample);
                    squaredEnergy += (double) sample * sample;
                }
            done += n; head.sample += n;
            if (realtime)
                std::this_thread::sleep_until (start + std::chrono::duration_cast<Clock::duration>
                                             (std::chrono::duration<double> (done/head.rate)));
        }
    }
};
void print (int profile, const char* stage, const Processor::NeuralPitchDiagnostics& d)
{
    std::printf ("METRIC profile=%d stage=%s inferred=%llu consumed=%llu used=%llu stale_rejected=%llu\n",
                 profile, stage, (unsigned long long)d.inferred, (unsigned long long)d.consumed,
                 (unsigned long long)d.usedForFusion, (unsigned long long)d.staleRejected);
}
void consumedAndUsed (const Processor::NeuralPitchDiagnostics& before,
                     const Processor::NeuralPitchDiagnostics& after, const char* message)
{
    expect (after.inferred > before.inferred && after.consumed > before.consumed
         && after.usedForFusion > before.usedForFusion, message);
}
}
int main()
{
    juce::ScopedJuceInitialiser_GUI init;
    try
    {
        for (int profile = 0; profile < 4; ++profile)
        {
            Processor p; Head head; p.setPlayHead (&head);
            p.setNonRealtime (false); p.setRateAndBufferSizeDetails (head.rate, 512);
            set (p, "neuralPitch", 1); set (p, "autoKey", 0); set (p, "followSongKey", 0);
            set (p, "midiTarget", 0); set (p, "keyRoot", 0); set (p, "scaleMode", 2);
            set (p, "liveMode", profile > 0 ? 1.0f : 0.0f);
            set (p, "extremeLive", profile == 1 ? 1.0f : 0.0f);
            set (p, "liveProfile", profile == 3 ? 1.0f : 0.0f);
            set (p, "speed", 1); set (p, "amount", 1); set (p, "doNoHarm", 0);
            set (p, "humanize", 0); set (p, "vibrato", 0); set (p, "formantPreserve", 0);
            p.prepareToPlay (head.rate, 512);
            ((juce::AsyncUpdater&)p).handleUpdateNowIfNeeded();
            expect (p.neuralModelPresent(), "embedded neural model present in actual processor");
            Stream stream { p, head };
            auto previous = p.neuralPitchDiagnostics();
            stream.run (1.3, true);
            auto current = p.neuralPitchDiagnostics(); print (profile, "realtime", current);
            consumedAndUsed (previous, current, "realtime processor consumes actual inference that affects fusion");
            previous = current;
            set (p, "neuralPitch", 0); stream.run (.2, true);
            current = p.neuralPitchDiagnostics(); print (profile, "disabled", current);
            expect (current.consumed == previous.consumed && current.usedForFusion == previous.usedForFusion,
                    "disabled neural mode consumes no stale neural result");
            previous = current;
            set (p, "neuralPitch", 1); stream.run (.7, true);
            current = p.neuralPitchDiagnostics(); print (profile, "reenabled", current);
            consumedAndUsed (previous, current, "reenabled neural mode obtains and uses new inference");
            previous = current;
            p.setNonRealtime (true); stream.run (.4, false);
            current = p.neuralPitchDiagnostics(); print (profile, "offline", current);
            consumedAndUsed (previous, current, "offline processor consumes synchronous real model output");
            previous = current;
            p.setNonRealtime (false); stream.run (.7, true);
            current = p.neuralPitchDiagnostics(); print (profile, "offline-to-realtime", current);
            consumedAndUsed (previous, current, "offline-to-realtime handover resumes worker output consumption");
            previous = current;
            p.reset(); stream.run (.7, true);
            current = p.neuralPitchDiagnostics(); print (profile, "reset", current);
            consumedAndUsed (previous, current, "reset processor recovers new worker inference");
            p.prepareToPlay (head.rate, 512);
            ((juce::AsyncUpdater&)p).handleUpdateNowIfNeeded();
            previous = p.neuralPitchDiagnostics();
            expect (previous.inferred == 0 && previous.consumed == 0 && previous.usedForFusion == 0,
                    "reprepare clears old inference diagnostics while worker is stopped");
            stream.run (.7, true);
            current = p.neuralPitchDiagnostics(); print (profile, "reprepare", current);
            consumedAndUsed (previous, current, "reprepared processor consumes new real inference");
            expect (stream.finite && stream.squaredEnergy > 1.0, "all neural transitions produce finite nonzero audio");
            p.setPlayHead (nullptr); p.releaseResources();
        }
    }
    catch (const std::exception& e)
    {
        std::fprintf (stderr, "FAIL exception: %s\n", e.what()); return 2;
    }
    std::printf ("SUMMARY neural_consumption checks=%d failures=%d\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
