#include "PluginProcessor.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <stdexcept>
#include <vector>

namespace
{
struct PlayHead : juce::AudioPlayHead
{
    double rate = 48000.0;
    juce::int64 sample = 0;
    juce::Optional<PositionInfo> getPosition() const override
    {
        PositionInfo position;
        position.setIsPlaying (true);
        position.setTimeInSamples (sample);
        position.setTimeInSeconds ((double) sample / rate);
        position.setBpm (120.0);
        position.setPpqPosition ((double) sample / rate * 2.0);
        return position;
    }
};

void set (SattariAutoPitchAudioProcessor& processor, const char* id, float value)
{
    auto* parameter = processor.parameters().getParameter (id);
    if (parameter == nullptr)
        throw std::runtime_error (std::string ("missing parameter: ") + id);
    parameter->setValueNotifyingHost (parameter->convertTo0to1 (value));
}

struct Event { int sample; juce::MidiMessage message; };
struct Render
{
    std::vector<float> left, right;
    SattariAutoPitchAudioProcessor::DebugFrame frame;
    bool finite = true;
    int latency = 0;
};

Render render (int profile, double rate, const std::vector<int>& partitions,
               const std::vector<Event>& events, bool stepped = false,
               int editMask = 4095, int graphTarget = -1, bool bypassed = false)
{
    SattariAutoPitchAudioProcessor processor;
    set (processor, "keyRoot", 0); set (processor, "scaleMode", 2);
    set (processor, "autoKey", 0); set (processor, "midiTarget", 1);
    set (processor, "neuralPitch", 0); set (processor, "amount", 1);
    set (processor, "speed", 1); set (processor, "doNoHarm", 0);
    set (processor, "vibrato", 0); set (processor, "humanize", 0);
    set (processor, "liveMode", 1);
    set (processor, "liveProfile", profile == 2 ? 1.0f : 0.0f);
    set (processor, "extremeLive", profile == 0 ? 1.0f : 0.0f);
    set (processor, "enabledNotes", (float) editMask);
    if (graphTarget >= 0)
    {
        set (processor, "usePitchEdits", 1);
        juce::MemoryBlock state;
        processor.getStateInformation (state);
        const auto xml = juce::AudioProcessor::getXmlFromBinary (state.getData(), (int) state.getSize());
        auto tree = juce::ValueTree::fromXml (*xml);
        auto edits = tree.getChildWithName ("PitchEdits");
        juce::ValueTree note ("Note");
        note.setProperty ("id", 1, nullptr);
        note.setProperty ("start", 0.0, nullptr);
        note.setProperty ("end", 10.0, nullptr);
        note.setProperty ("source", 69, nullptr);
        note.setProperty ("target", graphTarget, nullptr);
        note.setProperty ("confidence", 1.0, nullptr);
        note.setProperty ("enabled", true, nullptr);
        edits.appendChild (note, nullptr);
        juce::AudioProcessor::copyXmlToBinary (*tree.createXml(), state);
        processor.setStateInformation (state.getData(), (int) state.getSize());
    }
    PlayHead head; head.rate = rate;
    processor.setPlayHead (&head);
    processor.prepareToPlay (rate, *std::max_element (partitions.begin(), partitions.end()));
    constexpr int total = 98304;
    Render result;
    result.left.resize (total); result.right.resize (total);
    double phase = 0.0;
    int part = 0;
    for (int pos = 0; pos < total;)
    {
        const int n = std::min (partitions[(size_t) part++ % partitions.size()], total - pos);
        juce::AudioBuffer<float> block (2, n);
        for (int i = 0; i < n; ++i)
        {
            const double semitones[] { 0.0, -4.37, 3.21, -7.28, 1.44, 0.0 };
            const double hz = stepped ? 440.0 * std::pow (2.0,
                semitones[((pos+i) / 8192) % 6] / 12.0) : 440.0;
            const float value = (float) (0.18 * std::sin (phase)
                + (stepped ? 0.04 * std::sin (2.0 * phase) : 0.0));
            phase += juce::MathConstants<double>::twoPi * hz / rate;
            block.setSample (0, i, value); block.setSample (1, i, value);
        }
        juce::MidiBuffer midi;
        for (const auto& event : events)
            if (event.sample >= pos && event.sample < pos + n)
                midi.addEvent (event.message, event.sample - pos);
        head.sample = pos;
        if (bypassed) processor.processBlockBypassed (block, midi);
        else processor.processBlock (block, midi);
        for (int i = 0; i < n; ++i)
        {
            const float left = block.getSample (0, i), right = block.getSample (1, i);
            result.left[(size_t) (pos+i)] = left; result.right[(size_t) (pos+i)] = right;
            result.finite &= std::isfinite (left) && std::isfinite (right);
        }
        pos += n;
    }
    result.frame = processor.getDebugFrame();
    result.latency = processor.getLatencySamples();
    processor.setPlayHead (nullptr);
    processor.releaseResources();
    return result;
}

double steadyFrequency (const Render& render, double rate)
{
    // Pure sine fixture only. Interpolated positive crossings independently
    // measure the delivered audio, rather than trusting the processor's readout.
    double first = 0.0, last = 0.0;
    int crossings = 0;
    for (size_t i = render.left.size() - 8192; i + 1 < render.left.size(); ++i)
        if (render.left[i] <= 0.0f && render.left[i+1] > 0.0f)
        {
            const double time = (double) i - render.left[i] / (render.left[i+1] - render.left[i]);
            if (crossings++ == 0) first = time;
            last = time;
        }
    return crossings > 1 && last > first ? (crossings - 1) * rate / (last - first) : 0.0;
}

int checks = 0, failures = 0;
void check (bool result, const char* name, int profile, double rate)
{
    ++checks; failures += result ? 0 : 1;
    std::printf ("%s profile=%d rate=%.0f %s\n", result ? "PASS" : "FAIL", profile, rate, name);
}
juce::MidiMessage on (int note) { return juce::MidiMessage::noteOn (1, note, (juce::uint8) 100); }
}

int main()
{
    juce::ScopedJuceInitialiser_GUI juce;
    try
    {
        for (const double rate : { 44100.0, 48000.0, 96000.0 })
            for (int profile = 0; profile < 3; ++profile)
            {
                const auto held = render (profile, rate, {512}, {{0, on (72)}});
                check (held.frame.voiced && std::abs (held.frame.targetMidi - 72.0) < 0.01,
                       "held C5 overrides A4 input", profile, rate);
                const double hz = steadyFrequency (held, rate);
                const double cents = hz > 0.0 ? 1200.0 * std::log2 (hz / 523.2511306011972) : 1.0e9;
                std::printf ("MEASURE profile=%d rate=%.0f outputHz=%.6f errorCents=%.4f latency=%d\n",
                             profile, rate, hz, cents, held.latency);
                check (std::abs (cents) < 15.0, "rendered audio reaches C5 within 15c", profile, rate);
                check (held.finite && held.left == held.right, "held-note exact stereo identity", profile, rate);

                const auto stepped = render (profile, rate, {512}, {}, true);
                check (stepped.finite && stepped.left == stepped.right,
                       "stepped harmonic input exact stereo identity", profile, rate);

                const std::vector<Event> score {
                    {1234, on (67)}, {21003, on (72)},
                    {40001, juce::MidiMessage::noteOff (1, 72)},
                    {56037, juce::MidiMessage::allNotesOff (1)},
                    {59011, on (74)}, {68027, juce::MidiMessage::allSoundOff (1)} };
                const auto baseline = render (profile, rate, {512}, score, true);
                for (const auto& partitions : { std::vector<int>{127}, {7,257,31,1024} })
                {
                    const auto variant = render (profile, rate, partitions, score, true);
                    check (baseline.finite && variant.finite && baseline.left == variant.left
                               && baseline.right == variant.right,
                           "sample-offset MIDI exact callback-partition parity", profile, rate);
                }
                const auto released = render (profile, rate, {127},
                    {{0, on (72)}, {49153, juce::MidiMessage::noteOff (1, 72)}});
                check (released.frame.voiced && std::abs (released.frame.targetMidi - 69.0) < 0.01,
                       "note-off releases explicit target", profile, rate);
            }

        for (int profile = 0; profile < 3; ++profile)
        {
            constexpr double rate = 48000.0;
            const auto mask = render (profile, rate, {512}, {{0, on (72)}}, false, 4094);
            check (mask.frame.voiced && std::abs (mask.frame.targetMidi - 71.0) < 0.01,
                   "Edit Notes resolves blocked MIDI like Studio", profile, rate);
            const auto graph = render (profile, rate, {512}, {{0, on (72)}}, false, 4095, 67);
            check (graph.frame.voiced && std::abs (graph.frame.targetMidi - 67.0) < 0.01,
                   "graph target retains authority over MIDI", profile, rate);
            const auto stacked = render (profile, rate, {512},
                {{0, on (67)}, {21003, on (72)}, {49153, juce::MidiMessage::noteOff (1, 72)}});
            check (stacked.frame.voiced && std::abs (stacked.frame.targetMidi - 67.0) < 0.01,
                   "release returns to another held note", profile, rate);

            // Both renders contain identical event boundaries. Only the first
            // render changes pitch authority; the control is an unmapped CC.
            // Two note events within one quantum must not collapse to note-off.
            constexpr int at = 49152 + 65, off = 49152 + 110;
            const auto pulse = render (profile, rate, {512},
                {{at, on (72)}, {off, juce::MidiMessage::noteOff (1, 72)}});
            const auto control = render (profile, rate, {512},
                {{at, juce::MidiMessage::controllerEvent (1, 119, 1)},
                 {off, juce::MidiMessage::controllerEvent (1, 119, 0)}});
            const auto prefixEnd = pulse.left.begin() + at + 128;
            check (std::equal (pulse.left.begin(), prefixEnd, control.left.begin()),
                   "late MIDI does not alter earlier samples", profile, rate);
            check (pulse.left != control.left,
                   "within-quantum MIDI pulse reaches renderer", profile, rate);

            const auto bypassA = render (profile, rate, {512}, {{at, on (72)}}, false, 4095, -1, true);
            const auto bypassB = render (profile, rate, {7,257,31,1024}, {{at, on (72)}}, false, 4095, -1, true);
            check (bypassA.finite && bypassB.finite && bypassA.left == bypassB.left
                       && bypassA.left == bypassA.right,
                   "MIDI-fragmented host bypass keeps exact alignment", profile, rate);
        }
    }
    catch (const std::exception& error)
    {
        ++failures;
        std::fprintf (stderr, "FAIL exception: %s\n", error.what());
    }
    std::printf ("Live target/stereo contract: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
