#include "PluginProcessor.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <stdexcept>
#include <vector>

// Test access is limited to the production target resolver and its explicit
// MIDI input state. No public runtime API or processor layout is added.
struct AutoPitchNearestEnabledNoteTestAccess
{
    static int target (SattariAutoPitchAudioProcessor& processor, double source,
                       int root, int scale, int mask, bool midiOn, int held)
    {
        processor.parameters().getRawParameterValue ("midiTarget")->store (midiOn ? 1.0f : 0.0f);
        processor.midiTargetNote.store (held, std::memory_order_relaxed);
        SattariAutoPitchAudioProcessor::KeyOrigin key;
        key.root = root; key.scale = scale;
        return processor.correctionTargetForMidi (source, key, mask);
    }
};

namespace
{
constexpr std::array<unsigned short, 13> scaleMasks {
    0x0ab5, 0x05ad, 0x0fff, 0x06ad, 0x05ab, 0x0ad5, 0x06b5,
    0x056b, 0x09ad, 0x0aad, 0x0295, 0x04a9, 0x04e9
};
int oracle (double source, int root, int scale, int mask, bool midiOn, int held)
{
    const auto inScale = [&] (int note) {
        const int degree = ((note - root) % 12 + 12) % 12;
        return (scaleMasks[(size_t) scale] & (1u << degree)) != 0;
    };
    int unmasked = (int) std::round (source);
    if (scale != 2)
    {
        double best = 1.0e9;
        for (int note = -256; note <= 256; ++note)
            if (inScale (note) && std::abs (source - note) < best)
            {
                best = std::abs (source - note);
                unmasked = note;
            }
    }
    const bool forced = midiOn && held >= 0;
    if (forced) unmasked = held;
    const auto enabled = [&] (int note) { return (mask & (1u << ((note % 12 + 12) % 12))) != 0; };
    if (mask == 0 || enabled (unmasked)) return unmasked;
    int result = unmasked; double best = 1.0e9;
    const double anchor = forced ? (double) held : source;
    for (int note = -256; note <= 256; ++note)
        if ((! forced || (note >= 0 && note <= 127)) && inScale (note) && enabled (note)
            && std::abs (anchor - note) < best)
        {
            best = std::abs (anchor - note);
            result = note;
        }
    return result;
}

void set (SattariAutoPitchAudioProcessor& processor, const char* id, float value)
{
    auto* parameter = processor.parameters().getParameter (id);
    if (parameter == nullptr) throw std::runtime_error (std::string ("missing parameter: ") + id);
    parameter->setValueNotifyingHost (parameter->convertTo0to1 (value));
}

struct Playhead : juce::AudioPlayHead
{
    juce::int64 sample = 0;
    juce::Optional<PositionInfo> getPosition() const override
    {
        PositionInfo p; p.setIsPlaying (true); p.setTimeInSamples (sample);
        p.setTimeInSeconds ((double) sample / 48000.0); p.setBpm (120.0);
        p.setPpqPosition ((double) sample / 24000.0); return p;
    }
};

bool render (int profile, int mask, int held, int expected)
{
    SattariAutoPitchAudioProcessor processor;
    auto layout = processor.getBusesLayout();
    layout.inputBuses.set (0, juce::AudioChannelSet::stereo());
    layout.outputBuses.set (0, juce::AudioChannelSet::stereo());
    for (int bus = 1; bus < layout.inputBuses.size(); ++bus)
        layout.inputBuses.set (bus, juce::AudioChannelSet::disabled());
    if (! processor.setBusesLayout (layout)) throw std::runtime_error ("stereo layout refused");
    set (processor, "autoKey", 0); set (processor, "followSongKey", 0);
    set (processor, "neuralPitch", 0); set (processor, "keyRoot", 0);
    set (processor, "scaleMode", 2); set (processor, "enabledNotes", (float) mask);
    set (processor, "midiTarget", held >= 0 ? 1.0f : 0.0f);
    set (processor, "usePitchEdits", 0); set (processor, "enableCorrection", 1);
    set (processor, "amount", 1); set (processor, "speed", 1);
    set (processor, "humanize", 0); set (processor, "vibrato", 0); set (processor, "doNoHarm", 0);
    set (processor, "liveMode", profile > 0 ? 1.0f : 0.0f);
    set (processor, "extremeLive", profile == 1 ? 1.0f : 0.0f);
    set (processor, "liveProfile", profile == 3 ? 1.0f : 0.0f);
    processor.setNonRealtime (true);
    Playhead playhead; processor.setPlayHead (&playhead); processor.prepareToPlay (48000.0, 128);
    juce::AudioBuffer<float> block (2, 128); juce::MidiBuffer midi;
    const double hz = 440.0 * std::exp2 ((61.2 - 69.0) / 12.0);
    bool finite = true; int scored = 0, correct = 0; double lastTarget = 0;
    for (int pos = 0; pos < 96000; pos += 128)
    {
        midi.clear();
        if (pos == 0 && held >= 0) midi.addEvent (juce::MidiMessage::noteOn (1, held, (juce::uint8) 100), 0);
        for (int i = 0; i < 128; ++i)
            for (int c = 0; c < 2; ++c)
                block.setSample (c, i, (float) (0.15 * std::sin (6.283185307179586 * hz * (pos + i) / 48000.0)));
        playhead.sample = pos; processor.processBlock (block, midi);
        const auto frame = processor.getDebugFrame(); lastTarget = frame.targetMidi;
        for (int c = 0; c < 2; ++c) for (int i = 0; i < 128; ++i)
            finite = finite && std::isfinite (block.getSample (c, i));
        if (pos >= 72000)
        {
            ++scored;
            correct += frame.voiced && std::abs (frame.detectedMidi - 61.2) < 0.30
                    && frame.targetMidi == (double) expected;
        }
    }
    processor.releaseResources(); processor.setPlayHead (nullptr);
    const bool passed = finite && scored > 0 && correct == scored;
    std::printf ("%s RENDER profile=%d mask=%d held=%d expected=%d last_target=%.3f correct=%d scored=%d finite=%d\n",
                 passed ? "PASS" : "FAIL", profile, mask, held, expected, lastTarget, correct, scored, (int) finite);
    return passed;
}
}

int main()
{
    juce::ScopedJuceInitialiser_GUI juceInitialiser;
    try
    {
        SattariAutoPitchAudioProcessor processor;
        std::vector<int> masks { 0, 4095, 0x555, 0xaaa };
        for (int pc = 0; pc < 12; ++pc)
        {
            masks.push_back (1 << pc);
            masks.push_back ((1 << pc) | (1 << ((pc + 1) % 12)));
            masks.push_back ((1 << pc) | (1 << ((pc + 6) % 12)));
        }
        std::sort (masks.begin(), masks.end()); masks.erase (std::unique (masks.begin(), masks.end()), masks.end());
        int checks = 0, failures = 0, parityFailures = 0;
        const auto check = [&] (double source, int root, int scale, int mask, bool midiOn, int held) {
            const int actual = AutoPitchNearestEnabledNoteTestAccess::target (processor, source, root, scale, mask, midiOn, held);
            const int expected = oracle (source, root, scale, mask, midiOn, held); ++checks;
            if (actual != expected)
            {
                ++failures;
                if (failures <= 8) std::printf ("FAIL ORACLE source=%.4f root=%d scale=%d mask=%d held=%d active=%d actual=%d expected=%d\n",
                    source, root, scale, mask, held, (int) midiOn, actual, expected);
            }
            if (midiOn && held >= 0)
                parityFailures += actual != AutoPitchNearestEnabledNoteTestAccess::target (processor, (double) held, root, scale, mask, true, held);
        };
        for (int root = 0; root < 12; ++root) for (int scale = 0; scale < 13; ++scale) for (int mask : masks)
        {
            for (double anchor : { -60.0, -12.0, 0.0, 48.0, 60.0, 108.0 })
                for (double fraction : { -0.75, -0.5, -0.25, 0.0, 0.2, 0.25, 0.5, 0.75 })
                {
                    check (anchor + fraction, root, scale, mask, false, -1);
                    check (anchor + fraction, root, scale, mask, false, 61);
                }
            for (int held = 0; held <= 127; ++held)
                for (double source : { -60.2, 108.2 }) check (source, root, scale, mask, true, held);
        }
        int renders = 0, renderFailures = 0;
        for (int profile = 0; profile < 4; ++profile)
            for (const auto test : { std::array<int, 3>{5, -1, 62}, {5, 73, 72}, {2048, 0, 11}, {256, 127, 116}, {4095, 0, 0} })
            { ++renders; renderFailures += ! render (profile, test[0], test[1], test[2]); }
        std::printf ("SUMMARY helper_checks=%d oracle_failures=%d studio_live_anchor_failures=%d actual_renders=%d render_failures=%d\n",
                     checks, failures, parityFailures, renders, renderFailures);
        return failures == 0 && parityFailures == 0 && renderFailures == 0 ? 0 : 1;
    }
    catch (const std::exception& e) { std::fprintf (stderr, "FAIL exception: %s\n", e.what()); return 1; }
}
