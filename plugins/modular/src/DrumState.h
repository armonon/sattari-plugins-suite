#pragma once
#include <sattari_audio_core/modules/RhythmGenieModule.h>

// Message-side, immutable sample payloads; the audio thread only copies a fixed
// grid under a try-lock. PCM is embedded, so presets do not depend on file paths.
struct ModularDrumState
{
    using Engine = sattari::dsp::RhythmGenieModule;
    sattari::dsp::BeatGrid grid;
    std::array<Engine::SampleSlot::Ptr, 8> samples;
    mutable juce::SpinLock mutex;
    bool custom = false, pending = false, bindingsPending = true;
    std::atomic<bool> patternOn { true };
    std::atomic<int> learning { -1 };
    std::array<int, 8> notes { 36, 38, 42, 46, 39, 45, 37, 51 }, keys { 'A', 'S', 'D', 'F', 'G', 'H', 'J', 'K' };
    void bind (int lane, int value, bool keyboard)
    {
        auto& bindings = keyboard ? keys : notes;
        for (auto& b : bindings) if (b == value) b = -1;
        bindings[(size_t) lane] = value; bindingsPending = true; learning.store (-1);
    }
    juce::ReferenceCountedArray<Engine::SampleSlot> retained;

    juce::ValueTree save() const
    {
        const juce::SpinLock::ScopedLockType lock (mutex);
        juce::ValueTree tree ("DRUM"); tree.setProperty ("custom", custom, nullptr);
        juce::MemoryOutputStream bytes;
        for (int l = 0; l < 8; ++l) for (int s = 0; s < 16; ++s)
        { bytes.writeBool (grid.on (l, s)); bytes.writeFloat (grid.velocity (l, s)); bytes.writeFloat (grid.probability (l, s)); }
        juce::MemoryOutputStream bindings;
        for (int l = 0; l < 8; ++l) { bindings.writeInt (notes[(size_t) l]); bindings.writeInt (keys[(size_t) l]); }
        tree.setProperty ("bindings", juce::var (bindings.getMemoryBlock()), nullptr);
        tree.setProperty ("patternOn", patternOn.load(), nullptr);
        tree.setProperty ("grid", juce::var (bytes.getMemoryBlock()), nullptr);
        for (int l = 0; l < 8; ++l) if (const auto sample = samples[(size_t) l])
        {
            juce::ValueTree child ("PAD"); child.setProperty ("lane", l, nullptr); child.setProperty ("name", sample->name, nullptr);
            child.setProperty ("rate", sample->sourceSr, nullptr); child.setProperty ("length", sample->data.getNumSamples(), nullptr);
            child.setProperty ("channels", sample->data.getNumChannels(), nullptr);
            juce::MemoryOutputStream pcm;
            for (int c = 0; c < sample->data.getNumChannels(); ++c) for (int i = 0; i < sample->data.getNumSamples(); ++i) pcm.writeFloat (sample->data.getSample (c, i));
            child.setProperty ("pcm", juce::var (pcm.getMemoryBlock()), nullptr); tree.addChild (child, -1, nullptr);
        }
        return tree;
    }
    static bool valid (const juce::ValueTree& tree)
    {
        if (! tree.hasType ("DRUM") || ! tree["custom"].isBool()) return false;
        const auto data = tree["grid"]; const auto* bytes = data.getBinaryData();
        if (! bytes || bytes->getSize() != 8 * 16 * 9 || tree.getNumChildren() > 8) return false;
        juce::MemoryInputStream in (*bytes, false);
        for (int i = 0; i < 128; ++i)
        { const auto on = in.readByte(); const float v = in.readFloat(), p = in.readFloat(); if (on < 0 || on > 1 || ! std::isfinite (v) || ! std::isfinite (p) || v < 0 || v > 1 || p < 0 || p > 1) return false; }
        const auto bindingData = tree["bindings"]; const auto* bindingBytes = bindingData.getBinaryData();
        if (! tree["patternOn"].isBool() || ! bindingBytes || bindingBytes->getSize() != 64) return false;
        juce::MemoryInputStream bindingIn (*bindingBytes, false); juce::Array<int> seenNotes, seenKeys;
        for (int l = 0; l < 8; ++l) { const int n = bindingIn.readInt(), k = bindingIn.readInt();
            if (n < -1 || n > 127 || k < -1 || k > 0x10ffff || (n >= 0 && seenNotes.contains (n)) || (k >= 0 && seenKeys.contains (k))) return false;
            if (n >= 0) seenNotes.add (n); if (k >= 0) seenKeys.add (k); }
        unsigned seen = 0;
        for (const auto child : tree)
        {
            const int lane = child["lane"], length = child["length"], channels = child["channels"]; const double rate = child["rate"];
            const auto pcm = child["pcm"]; const auto* b = pcm.getBinaryData();
            if (! child.hasType ("PAD") || child.getNumChildren() || ! child["lane"].isInt() || lane < 0 || lane > 7 || (seen & (1u << lane))
                || ! child["length"].isInt() || length < 2 || length > 576000 || ! child["channels"].isInt() || channels < 1 || channels > 2
                || ! child["name"].isString() || ! std::isfinite (rate) || rate < 8000 || rate > 192000 || ! b || b->getSize() != (size_t) length * (size_t) channels * 4) return false;
            seen |= 1u << lane; juce::MemoryInputStream audio (*b, false);
            for (int i = 0; i < length * channels; ++i) { const float x = audio.readFloat(); if (! std::isfinite (x) || std::abs (x) > 4) return false; }
        }
        return true;
    }
    void load (const juce::ValueTree& tree, Engine& engine)
    {
        sattari::dsp::BeatGrid next; bool edited = false;
        std::array<Engine::SampleSlot::Ptr, 8> nextSamples;
        if (tree.isValid())
        {
            edited = tree["custom"]; const auto data = tree["grid"]; juce::MemoryInputStream in (*data.getBinaryData(), false);
            for (int l = 0; l < 8; ++l) for (int s = 0; s < 16; ++s)
            { const bool on = in.readBool(); const float v = in.readFloat(), p = in.readFloat(); next.set (l, s, on, v, p); }
            for (auto child : tree)
            {
                auto sample = Engine::SampleSlot::Ptr (new Engine::SampleSlot()); sample->name = child["name"]; sample->sourceSr = child["rate"];
                sample->data.setSize ((int) child["channels"], (int) child["length"]);
                const auto pcm = child["pcm"]; juce::MemoryInputStream audio (*pcm.getBinaryData(), false);
                for (int c = 0; c < sample->data.getNumChannels(); ++c) for (int i = 0; i < sample->data.getNumSamples(); ++i) sample->data.setSample (c, i, audio.readFloat());
                nextSamples[(size_t) (int) child["lane"]] = sample;
            }
        }
        for (int l = 0; l < 8; ++l) setSample (l, nextSamples[(size_t) l], engine);
        const juce::SpinLock::ScopedLockType lock (mutex); grid = next; custom = edited; pending = bindingsPending = true; learning.store (-1);
        notes = { 36, 38, 42, 46, 39, 45, 37, 51 }; keys = { 'A', 'S', 'D', 'F', 'G', 'H', 'J', 'K' }; patternOn.store (true);
        if (tree.isValid()) { const auto data = tree["bindings"]; juce::MemoryInputStream in (*data.getBinaryData(), false);
            for (int l = 0; l < 8; ++l) { notes[(size_t) l] = in.readInt(); keys[(size_t) l] = in.readInt(); } patternOn.store ((bool) tree["patternOn"]); }
    }
    void setSample (int lane, Engine::SampleSlot::Ptr sample, Engine& engine)
    {
        if (sample) retained.addIfNotAlreadyThere (sample.get());
        samples[(size_t) lane] = sample; engine.setLaneSampleSlot (lane, sample);
        for (int i = retained.size(); --i >= 0;) if (retained[i]->getReferenceCount() == 1) retained.remove (i);
    }
};
