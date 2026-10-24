#include "PluginProcessor.h"
#include <cmath>
#include <cstdio>
#include <vector>

struct SchedulePlayHead : juce::AudioPlayHead
{
    double rate = 48000;
    juce::int64 sample = 0;
    bool playing = true;
    juce::Optional<PositionInfo> getPosition() const override
    {
        PositionInfo p;
        p.setTimeInSamples (sample); p.setTimeInSeconds (sample / rate);
        p.setIsPlaying (playing); p.setBpm (120); p.setPpqPosition (sample / rate * 2);
        return p;
    }
};

static std::vector<float> render (double rate, const std::vector<int>& sizes,
                                  bool bypassed, bool& valid, int stoppedSamples = 0, bool historyPlaying = false)
{
    SattariAutoPitchAudioProcessor p;
    SchedulePlayHead head; head.rate = rate;
    p.setPlayHead (&head);
    auto& params = p.parameters();
    auto set = [&] (const char* id, float value)
    {
        auto* param = params.getParameter (id);
        param->setValueNotifyingHost (param->convertTo0to1 (value));
    };
    set ("midiTarget", 1); set ("autoKey", 0); set ("speed", 0.85f);
    p.prepareToPlay (rate, *std::max_element (sizes.begin(), sizes.end()));
    head.playing = historyPlaying;
    for (int pos = 0; pos < stoppedSamples;)
    {
        const int n = std::min (127, stoppedSamples - pos);
        juce::AudioBuffer<float> warmup (2, n);
        for (int ch = 0; ch < 2; ++ch)
            for (int i = 0; i < n; ++i)
                warmup.setSample (ch, i, float (0.2 * std::sin ((pos+i)*0.031)));
        head.sample = historyPlaying ? pos : 0;
        juce::MidiBuffer midi;
        p.processBlock (warmup, midi);
        pos += n;
    }
    head.playing = true;
    const int total = 98304;
    std::vector<float> out (total);
    int iteration = 0;
    for (int pos = 0; pos < total;)
    {
        const int n = std::min (sizes[iteration++ % sizes.size()], total - pos);
        juce::AudioBuffer<float> block (2, n);
        for (int i = 0; i < n; ++i)
        {
            const double t = (pos+i) / rate;
            const double phase = juce::MathConstants<double>::twoPi * (219.0*t + 0.2*std::sin(31*t));
            const float value = float (0.2*std::sin(phase) + 0.05*std::sin(2*phase));
            block.setSample (0, i, value); block.setSample (1, i, value);
        }
        juce::MidiBuffer midi;
        if (pos <= 1234 && pos+n > 1234) midi.addEvent (juce::MidiMessage::noteOn (1, 57, (juce::uint8)100), 1234-pos);
        if (pos <= 56789 && pos+n > 56789) midi.addEvent (juce::MidiMessage::noteOff (1, 57), 56789-pos);
        head.sample = pos;
        if (bypassed) p.processBlockBypassed (block, midi);
        else p.processBlock (block, midi);
        for (int i = 0; i < n; ++i)
        {
            out[pos+i] = block.getSample (0,i);
            valid &= std::isfinite(out[pos+i]) && out[pos+i] == block.getSample (1,i);
        }
        pos += n;
    }
    valid &= std::abs (p.getKeyMapPlayheadSec() - (total-128)/rate) < 1e-9;
    // Reset must discard a partially collected quantum and queued old audio.
    juce::AudioBuffer<float> partial (2, 17); partial.clear(); juce::MidiBuffer midi;
    p.processBlock (partial, midi); p.reset();
    juce::AudioBuffer<float> silence (2, 128); silence.clear();
    p.processBlock (silence, midi);
    valid &= silence.getMagnitude (0,128) == 0;
    p.setPlayHead (nullptr);
    return out;
}

int main()
{
    juce::ScopedJuceInitialiser_GUI juce;
    bool pass = true;
    for (double rate : { 44100.0, 48000.0 })
        for (bool bypassed : { false, true })
        {
            const auto baseline = render (rate, {512}, bypassed, pass);
            const auto restarted = render (rate, {512}, bypassed, pass, 48017);
            const bool restartEqual = baseline == restarted;
            std::printf ("%s %.0f Hz bypass=%d restart after stopped input\n",
                         restartEqual ? "PASS" : "FAIL", rate, bypassed);
            pass &= restartEqual;
            const auto relocated = render (rate, {512}, bypassed, pass, 48017, true);
            const bool relocateEqual = baseline == relocated;
            std::printf ("%s %.0f Hz bypass=%d relocate without host reset\n",
                         relocateEqual ? "PASS" : "FAIL", rate, bypassed);
            pass &= relocateEqual;
            for (const auto sizes : { std::vector<int>{64}, {127}, {1024}, {7,257,31,1024} })
            {
                const auto candidate = render (rate, sizes, bypassed, pass);
                const bool equal = baseline == candidate;
                std::printf ("%s %.0f Hz bypass=%d first-block=%d exact parity\n",
                             equal ? "PASS" : "FAIL", rate, bypassed, sizes.front());
                pass &= equal;
            }
        }
    return pass ? 0 : 1;
}
