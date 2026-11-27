#include "PluginProcessor.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <stdexcept>
#include <vector>

namespace
{
using Processor = SattariAutoPitchAudioProcessor;
enum class Input { RightOnly, AntiPhase, NearAntiPhase, Paired, Transition };
const char* names[] { "right-only", "anti-phase", "near-anti-phase", "paired" };
void set (Processor& p, const char* id, float value)
{
    auto* parameter = p.parameters().getParameter (id);
    if (parameter == nullptr) throw std::runtime_error (std::string ("missing parameter: ") + id);
    parameter->setValueNotifyingHost (parameter->convertTo0to1 (value));
}
struct Render { std::vector<float> left, right; bool finite = true; };
Render render (int profile, double rate, Input shape, bool midiTarget, bool irregular)
{
    Processor p;
    p.setNonRealtime (false); p.setRateAndBufferSizeDetails (rate, 512);
    set (p, "keyRoot", 0); set (p, "scaleMode", 2); set (p, "autoKey", 0);
    set (p, "followSongKey", 0); set (p, "midiTarget", midiTarget ? 1.0f : 0.0f);
    set (p, "neuralPitch", 0); set (p, "amount", 1); set (p, "speed", 1);
    set (p, "doNoHarm", 0); set (p, "vibrato", 0); set (p, "humanize", 0);
    set (p, "formantPreserve", 0); set (p, "liveMode", profile > 0 ? 1.0f : 0.0f);
    set (p, "extremeLive", profile == 1 ? 1.0f : 0.0f);
    set (p, "liveProfile", profile == 3 ? 1.0f : 0.0f);
    p.prepareToPlay (rate, 512); ((juce::AsyncUpdater&) p).handleUpdateNowIfNeeded();
    const int total = (int) std::lround (3.2 * rate);
    Render output; output.left.resize ((size_t) total); output.right.resize ((size_t) total);
    juce::AudioBuffer<float> audio (2, 512); juce::MidiBuffer midi; midi.ensureSize (64);
    constexpr int partitions[] { 7, 257, 31, 127, 512 };
    double phase = 0.0;
    const double hz = midiTarget ? 440.0 : 440.0 * std::pow (2.0, 40.0 / 1200.0);
    int part = 0;
    for (int pos = 0; pos < total;)
    {
        const int n = std::min (irregular ? partitions[part++ % 5] : 512, total - pos);
        audio.setSize (2, n, false, false, true);
        for (int i = 0; i < n; ++i)
        {
            const float value = (float) (0.18 * std::sin (phase));
            phase += juce::MathConstants<double>::twoPi * hz / rate;
            const double time = (pos+i) / rate;
            const bool silentLeft = shape == Input::RightOnly
                || (shape == Input::Transition && time >= 1.0 && time < 2.0);
            const bool silentRight = shape == Input::Transition && time < 1.0;
            audio.setSample (0, i, silentLeft ? 0.0f : value);
            audio.setSample (1, i, silentRight ? 0.0f : shape == Input::AntiPhase ? -value
                : shape == Input::NearAntiPhase ? -0.9999f * value : value);
        }
        midi.clear();
        if (midiTarget && pos == 0) midi.addEvent (juce::MidiMessage::noteOn (1, 72, (juce::uint8) 100), 0);
        p.processBlock (audio, midi);
        for (int i = 0; i < n; ++i)
        {
            output.left[(size_t) (pos+i)] = audio.getSample (0, i);
            output.right[(size_t) (pos+i)] = audio.getSample (1, i);
            output.finite &= std::isfinite (audio.getSample (0, i)) && std::isfinite (audio.getSample (1, i));
        }
        pos += n;
    }
    p.releaseResources();
    return output;
}
double frequency (const std::vector<float>& data, double rate, double start = -1.0, double end = -1.0)
{
    double first = 0.0, last = 0.0; int crossings = 0;
    const size_t begin = start < 0 ? data.size() - (size_t) rate : (size_t) std::lround (start * rate);
    const size_t limit = end < 0 ? data.size() : (size_t) std::lround (end * rate);
    for (size_t i = begin; i + 1 < limit; ++i)
        if (data[i] <= 0.0f && data[i+1] > 0.0f)
        {
            const double at = (double) i - data[i] / (data[i+1] - data[i]);
            if (crossings++ == 0) first = at;
            last = at;
        }
    return crossings > 1 && last > first ? (crossings-1) * rate / (last-first) : 0.0;
}
}
int main()
{
    juce::ScopedJuceInitialiser_GUI juce;
    int checks = 0, failures = 0;
    try
    {
        for (double rate : {44100.0, 48000.0, 96000.0})
            for (int profile = 0; profile < 4; ++profile)
                for (Input shape : {Input::RightOnly, Input::AntiPhase, Input::NearAntiPhase, Input::Paired})
                    for (bool midi : {false, true})
                    {
                        const auto regular = render (profile, rate, shape, midi, false);
                        const auto split = render (profile, rate, shape, midi, true);
                        const double target = midi ? 440.0 * std::pow (2.0, 3.0/12.0) : 440.0;
                        const double hz = frequency (regular.right, rate);
                        const double cents = hz > 0 ? 1200.0 * std::log2 (hz/target) : 10000.0;
                        double structure = 0.0, partition = 0.0;
                        for (size_t i = 0; i < regular.left.size(); ++i)
                        {
                            const double error = shape == Input::RightOnly ? regular.left[i]
                                : shape == Input::AntiPhase ? regular.left[i] + regular.right[i]
                                : shape == Input::NearAntiPhase ? .9999 * regular.left[i] + regular.right[i]
                                : regular.left[i] - regular.right[i];
                            structure = std::max (structure, std::abs (error));
                            partition = std::max ({partition,
                                std::abs ((double) regular.left[i] - split.left[i]),
                                std::abs ((double) regular.right[i] - split.right[i])});
                        }
                        const bool pitchPass = regular.finite && split.finite && std::abs (cents) <= 20.0;
                        const bool structurePass = structure <= 1.0e-5;
                        const bool partitionPass = partition <= 1.0e-6;
                        checks += 3; failures += !pitchPass; failures += !structurePass; failures += !partitionPass;
                        std::printf ("%s rate=%.0f profile=%d shape=%s target=%s cents=%.5f structure=%.9g partition=%.9g\n",
                            pitchPass && structurePass && partitionPass ? "PASS" : "FAIL", rate, profile,
                            names[(int) shape], midi ? "MIDI" : "auto", cents, structure, partition);
                    }
        // One fixed48kHz transition fixture exercises retained guide selection
        // and recovery. Each pitch assertion starts250ms after a source change,
        // exceeding the detector, renderer and correction settling intervals.
        for (int profile = 0; profile < 4; ++profile)
        {
            const auto regular = render (profile, 48000, Input::Transition, true, false);
            const auto split = render (profile, 48000, Input::Transition, true, true);
            const double target = 440.0 * std::pow (2.0, 3.0/12.0);
            const double hz[] { frequency (regular.left, 48000, .25, .95),
                                frequency (regular.right, 48000, 1.25, 1.95),
                                frequency (regular.right, 48000, 2.25, 3.15) };
            bool recovered = regular.finite && split.finite;
            for (double f : hz) recovered &= f > 0 && std::abs (1200.0 * std::log2 (f/target)) <= 20.0;
            double partition = 0.0, transitionPeak = 0.0, transitionStep = 0.0;
            for (size_t i = 0; i < regular.left.size(); ++i)
            {
                partition = std::max ({partition,
                    std::abs ((double) regular.left[i] - split.left[i]),
                    std::abs ((double) regular.right[i] - split.right[i])});
                if (i >= 36000 && i < 120000)
                {
                    transitionPeak = std::max ({transitionPeak,
                        std::abs ((double) regular.left[i]), std::abs ((double) regular.right[i])});
                    transitionStep = std::max ({transitionStep,
                        std::abs ((double) regular.left[i] - regular.left[i-1]),
                        std::abs ((double) regular.right[i] - regular.right[i-1])});
                }
            }
            checks += 2; failures += !recovered; failures += partition > 1.0e-6;
            std::printf ("%s profile=%d leader-fallback-recovery Hz=%.5f,%.5f,%.5f partition=%.9g finite=%d transition_peak=%.7f max_adjacent_step=%.7f\n",
                         recovered && partition <= 1.0e-6 ? "PASS" : "FAIL", profile, hz[0], hz[1], hz[2], partition,
                         regular.finite && split.finite, transitionPeak, transitionStep);
        }
    }
    catch (const std::exception& e) { std::fprintf (stderr, "FAIL exception: %s\n", e.what()); return 2; }
    std::printf ("Stereo guidance: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
