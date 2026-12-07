#include "PluginProcessor.h"
#include <sattari_audio_core/SattariRenderHarness.h>
#include <cstdio>

int main()
{
    juce::ScopedJuceInitialiser_GUI init;
    constexpr double sr = 48000.0;
    juce::AudioBuffer<float> input;
    sattari::harness::generateVocalLike (input, sr, 4.0);
    const juce::File root ("/Users/lillypad/.codex/worktrees/windows-qualification/sattari-plugins-main");
    const auto old = sattari::harness::fingerprintFromText (
        root.getChildFile ("validation/golden/auto_pitch_hardtune_Cmaj.fingerprint").loadFileAsString());
    for (const bool hold : { false, true })
    {
        SattariAutoPitchAudioProcessor p;
        p.setTargetHysteresisEnabled (hold);
        auto& a = p.parameters();
        const auto set = [&a] (const char* id, float v)
        { auto* parameter = a.getParameter (id); parameter->setValueNotifyingHost (parameter->convertTo0to1 (v)); };
        set ("keyRoot", 0); set ("scale", 0); set ("followSongKey", 0);
        set ("style", 2); set ("amount", 1); set ("speed", 0.9f);
        set ("enableCorrection", 1); set ("doNoHarm", 0); set ("formantPreserve", 1);
        set ("classicMode", 0); set ("flexTune", 0); set ("transition", 0.5f);
        set ("throat", 1); set ("liveEngine", 0); set ("neuralPitch", 0); set ("vibrato", 0);
        const auto out = sattari::harness::renderThrough (p, input, sr, 512);
        const auto fp = sattari::harness::fingerprint (out, sr);
        double best = 1.0;
        int bestShift = 0;
        for (int shift = -1024; shift <= 1024; ++shift)
        {
            double worst = 0;
            for (int segment = 1; segment < 63; ++segment)
            {
                const int begin = segment * out.getNumSamples() / 64;
                const int end = (segment + 1) * out.getNumSamples() / 64;
                double energy = 0;
                for (int i = begin; i < end; ++i)
                {
                    double value = 0;
                    for (int channel = 0; channel < out.getNumChannels(); ++channel)
                        value += out.getSample (channel, i + shift);
                    value /= out.getNumChannels();
                    energy += value * value;
                }
                worst = std::max (worst, std::abs (std::sqrt (energy / (end - begin))
                    - old.segmentRms[(size_t) segment]));
            }
            if (worst < best) { best = worst; bestShift = shift; }
        }
        const auto file = root.getChildFile (hold
            ? "build/openclaw-auto-pitch/diagnostics/hold-on.wav"
            : "build/openclaw-auto-pitch/diagnostics/hold-off.wav");
        if (! sattari::harness::writeWav (file, out, sr)) return 2;
        std::printf ("hold=%d reported=%d peak=%.9g rms=%.9g rawResidual=%.9g bestShift=%d interiorResidual=%.9g\n",
            (int) hold, p.getLatencySamples(), fp.peak, fp.rms,
            sattari::harness::maxResidual (old, fp), bestShift, best);
    }
}
