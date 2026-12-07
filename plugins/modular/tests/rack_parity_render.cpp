// Rack parity render: prints one FNV-1a hash per scenario over the exact float bits Modular
// produces. Run it on two builds and diff the output; any differing line is a parity break.
// Usage: SattariModular<Kind>RackParity [--raw <dir>]
#include "PluginProcessor.h"
#include <cstdint>
#include <cstring>
#include <iostream>
#include <mach/mach.h>

static std::uint64_t footprintBytes()
{
    task_vm_info_data_t info {};
    mach_msg_type_number_t count = TASK_VM_INFO_COUNT;
    if (task_info (mach_task_self(), TASK_VM_INFO, (task_info_t) &info, &count) != KERN_SUCCESS) return 0;
    return info.phys_footprint;
}

namespace
{
using P = SattariModularProcessor;

struct Hash
{
    std::uint64_t h = 1469598103934665603ull;
    void add (const void* data, size_t bytes)
    {
        auto* b = static_cast<const unsigned char*> (data);
        for (size_t i = 0; i < bytes; ++i) { h ^= b[i]; h *= 1099511628211ull; }
    }
};

juce::File rawDir;

// Deterministic vocal-ish input: harmonic stack with vibrato, amplitude phrasing and LCG noise.
void fillInput (juce::AudioBuffer<float>& b, std::int64_t start, double sr, std::uint32_t& seed)
{
    for (int s = 0; s < b.getNumSamples(); ++s)
    {
        const double t = (double) (start + s) / sr;
        const double f = 196.0 * std::pow (2.0, 0.3 * std::sin (2.0 * juce::MathConstants<double>::pi * 5.0 * t) / 12.0);
        double x = 0.0;
        for (int h = 1; h <= 6; ++h) x += std::sin (2.0 * juce::MathConstants<double>::pi * f * h * t) / (h * 1.5);
        const double phrase = 0.5 + 0.5 * std::sin (2.0 * juce::MathConstants<double>::pi * 0.7 * t);
        seed = seed * 1664525u + 1013904223u;
        const double noise = ((double) (seed >> 8) / 16777216.0 - 0.5) * 0.02;
        const float v = (float) (0.25 * phrase * x + noise);
        for (int ch = 0; ch < b.getNumChannels(); ++ch) b.setSample (ch, s, ch == 0 ? v : v * 0.9f);
    }
}

std::uint64_t render (P& p, const juce::String& label, double sr, int block, double seconds, bool notes)
{
    p.prepareToPlay (sr, block);
    const int total = (int) (sr * seconds);
    juce::AudioBuffer<float> io (2, block);
    juce::MidiBuffer midi;
    std::uint32_t seed = 12345u;
    Hash hash;
    juce::MemoryBlock raw;
    // Varying block sizes inside the declared maximum exercise the per-block smoothing path.
    for (int offset = 0, i = 0; offset < total; ++i)
    {
        const int count = juce::jmin (total - offset, block - (i % 3 == 2 ? block / 3 : 0));
        juce::AudioBuffer<float> view (io.getArrayOfWritePointers(), 2, count);
        if (SATTARI_MODULAR_SYNTH) view.clear(); else fillInput (view, offset, sr, seed);
        midi.clear();
        if (notes)
        {
            const int beat = (int) (sr * 0.25);
            for (int s = 0; s < count; ++s)
            {
                const int at = offset + s;
                if (at % beat == 0) midi.addEvent (juce::MidiMessage::noteOn (1, 48 + (at / beat) % 24, 0.8f), s);
                if (at % beat == beat / 2) midi.addEvent (juce::MidiMessage::noteOff (1, 48 + (at / beat) % 24), s);
            }
        }
        p.processBlock (view, midi);
        for (int ch = 0; ch < 2; ++ch)
        {
            hash.add (view.getReadPointer (ch), sizeof (float) * (size_t) count);
            if (rawDir != juce::File()) raw.append (view.getReadPointer (ch), sizeof (float) * (size_t) count);
        }
        offset += count;
    }
    hash.add (&total, sizeof total);
    const int latency = p.getLatencySamples();
    hash.add (&latency, sizeof latency);
    if (rawDir != juce::File())
        rawDir.getChildFile (label.replaceCharacters (" /:", "___") + ".f32").replaceWithData (raw.getData(), raw.getSize());
    std::cout << label << " latency=" << latency << " hash=" << juce::String::toHexString ((juce::int64) hash.h) << std::endl;
    return hash.h;
}

void setNorm (P& p, int node, int control, float v) { p.set (P::controlId (node, control), v, false); }
}

int main (int argc, char** argv)
{
    juce::ScopedJuceInitialiser_GUI gui;
    if (argc == 2 && juce::String (argv[1]) == "--memory")
    {
        // Memory of one instance: constructed, then prepared at 48 kHz / 512, default program.
        const auto start = footprintBytes();
        auto p = std::make_unique<P>();
        const auto constructed = footprintBytes();
        p->setPlayConfigDetails (SATTARI_MODULAR_SYNTH ? 0 : 2, 2, 48000.0, 512);
        p->prepareToPlay (48000.0, 512);
        const auto prepared = footprintBytes();
        std::cout << "MEMORY constructed=" << (constructed - start) / 1048576.0 << "MB prepared=+" << (prepared - constructed) / 1048576.0
                  << "MB total=" << (prepared - start) / 1048576.0 << "MB latency=" << p->getLatencySamples() << std::endl;
        return 0;
    }
    for (int i = 1; i + 1 < argc; ++i)
        if (juce::String (argv[i]) == "--raw") { rawDir = juce::File (juce::String (argv[i + 1])); rawDir.createDirectory(); }

    const bool synth = SATTARI_MODULAR_SYNTH != 0;
    {
        P p;
        // Every factory program at three rates and several block sizes.
        for (int program = 0; program < p.getNumPrograms(); ++program)
            for (auto [sr, block] : { std::pair<double, int> { 44100.0, 64 }, { 48000.0, 256 }, { 96000.0, 1024 }, { 48000.0, 333 } })
            {
                p.setCurrentProgram (program);
                render (p, "program " + juce::String (program) + " " + juce::String ((int) sr) + "/" + juce::String (block),
                        sr, block, 1.5, synth || p.currentWorkspace() == 2);
            }
    }
    {
        // Every module type alone, with controls swept away from their defaults.
        P p;
        for (int type = 1; type < P::typeCount; ++type)
        {
            if (P::isHosted (type)) continue;
            p.clearRack();
            const bool instrument = P::isInstrument (type);
            p.set ("workspace", instrument ? 2.0f : 0.0f);
            if (synth && ! instrument) p.selectModule (8, P::granulator);
            const int node = instrument ? 8 : 0;
            p.selectModule (node, type);
            for (int c = 0; c < P::controls; ++c)
                if (p.info (type, c).valid && ! p.info (type, c).toggle && p.info (type, c).choices.isEmpty())
                    setNorm (p, node, c, 0.15f + 0.1f * (float) c);
            render (p, "type " + P::typeName (type), 48000.0, 256, 1.0, instrument || synth);
        }
    }
    {
        // Macros (including a reversed range), bypass, reorder, scenes and A/B on program 0.
        P p;
        p.setCurrentProgram (0);
        p.setMappingTarget (3, 0, 2 * P::controls + 1);
        p.set (P::macroId (3, "low1"), 0.9f, false); p.set (P::macroId (3, "high1"), 0.1f, false);
        p.set (P::macroId (3), 0.3f, false);
        render (p, "edit macros", 48000.0, 256, 1.0, synth);
        p.set (P::nodeId (1, "bypass"), 1.0f, false);
        render (p, "edit bypass", 48000.0, 256, 1.0, synth);
        p.moveModule (2, 1);
        render (p, "edit move", 48000.0, 256, 1.0, synth);
        p.selectScene (1); p.selectModule (4, P::echo);
        render (p, "edit scene2", 48000.0, 256, 1.0, synth);
        p.selectScene (0);
        render (p, "edit scene1", 48000.0, 256, 1.0, synth);
        p.selectAB (1); p.set ("output", -3.0f, false);
        render (p, "edit ab", 48000.0, 256, 1.0, synth);
        p.undo(); p.undo();
        render (p, "edit undo", 48000.0, 256, 1.0, synth);
        p.redo();
        render (p, "edit redo", 48000.0, 256, 1.0, synth);
        p.set ("serial", 1.0f, false);
        render (p, "edit serial", 48000.0, 256, 1.0, synth);
        juce::MemoryBlock state; p.getStateInformation (state);
        P q; q.setStateInformation (state.getData(), (int) state.getSize());
        render (q, "edit recall", 48000.0, 256, 1.0, synth);
    }
    return 0;
}
