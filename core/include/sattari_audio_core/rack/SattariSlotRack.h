#pragma once

#include <juce_audio_basics/juce_audio_basics.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <memory>
#include <vector>

// =============================================================================
//  SattariSlotRack — the slot rack engine shared by Sattari Modular and Vocal Engine.
// -----------------------------------------------------------------------------
//  Extracted from Modular's processor so both plugins run the same machine. What
//  lives here is product-neutral:
//
//    * SlotRack: per-slot units created up front (one per allowed type), lazy
//      preparation, smoothed controls with a published "effective" value, 10 ms
//      wet/bypass crossfades, and per-slot latency alignment (dry and wet delays
//      sized so every slot hands on its signal at the slot's latency budget).
//    * EditRevision: the seqlock that guards the parameter Frame snapshot. The
//      message thread brackets multi-parameter edits with begin()/end(); the
//      audio thread copies a frame only when it saw the same even revision before
//      and after the copy. A failed read keeps the previous frame (it never
//      silences the output).
//    * LatencyDelay: the integer ring delay used for all alignment.
//
//  What stays in each product: its parameter layout and IDs, its module roster,
//  routing between slots, MIDI handling and state schema.
//
//  Bit-exactness: Modular's renders must not change when it moves onto this file,
//  so the arithmetic below keeps the original expressions and their order.
// =============================================================================

namespace sattari::rack
{

inline float finiteOr (float value, float fallback = 0.0f) noexcept { return std::isfinite (value) ? value : fallback; }

// Integer delay through a ring; a delay of 0 passes audio straight through.
struct LatencyDelay
{
    juce::AudioBuffer<float> ring;
    int position = 0;
    void prepare (int channels, int maximum) { ring.setSize (channels, juce::jmax (1, maximum + 1)); reset(); }
    void reset() { ring.clear(); position = 0; }
    int capacity() const noexcept { return ring.getNumSamples() - 1; }
    void process (juce::AudioBuffer<float>& b, int delay)
    {
        const int capacity = ring.getNumSamples();
        delay = juce::jlimit (0, capacity - 1, delay);
        for (int s = 0; s < b.getNumSamples(); ++s)
        {
            const int read = (position + capacity - delay) % capacity;
            for (int ch = 0; ch < b.getNumChannels(); ++ch)
            {
                const float input = b.getSample (ch, s);
                ring.setSample (ch, position, input);
                b.setSample (ch, s, ring.getSample (ch, read));
            }
            position = (position + 1) % capacity;
        }
    }
};

// Seqlock around a multi-parameter edit. Writers: begin(), set parameters, end().
class EditRevision
{
public:
    void begin() noexcept { revision.fetch_add (1); }
    void end() noexcept   { revision.fetch_add (1); }
    unsigned load() const noexcept { return revision.load (std::memory_order_acquire); }
    bool editing() const noexcept  { return (load() & 1u) != 0; }

    // Runs copy() and reports whether the copy is a consistent snapshot. On false
    // the caller keeps its previous frame.
    template <typename Copy>
    bool read (Copy&& copy) const
    {
        const unsigned before = load();
        if ((before & 1u) != 0) return false;
        copy();
        return load() == before;
    }

    // Scoped writer for the common case.
    struct Scope
    {
        explicit Scope (EditRevision& r) : owner (r) { owner.begin(); }
        ~Scope() { owner.end(); }
        EditRevision& owner;
        JUCE_DECLARE_NON_COPYABLE (Scope)
    };

private:
    std::atomic<unsigned> revision { 0 };
};

// How a slot's latency budget is chosen.
enum class LatencyPolicy
{
    uniform,   // every slot runs at one budget (the largest latency any type can have): swaps never change host latency
    perSlot    // each slot runs at its current type's latency: total latency is the sum of what is loaded
};

// What a slot's unit did in one call.
struct SlotRun
{
    int latency = 0;      // the unit's own latency this block
    bool active = false;  // whether the wet signal should be heard (loaded, ready and not bypassed)
};

template <int Controls>
struct SlotState
{
    using Values = std::array<float, Controls>;
    std::array<std::atomic<float>, Controls> effective {};
    std::array<juce::SmoothedValue<float>, Controls> smooth;
    juce::SmoothedValue<float> wet;
    int lastType = -1;
    int budget = 0;
    LatencyDelay dryDelay, wetDelay;
    // When true, the first block after a reset starts at the slot's wet level instead of
    // fading in from dry over 10 ms (Modular keeps its fade-in; Vocal Engine starts wet).
    bool snapWetOnStart = false;

    void prepare (double sampleRate, int channels, int maximumLatency)
    {
        dryDelay.prepare (channels, maximumLatency);
        wetDelay.prepare (channels, maximumLatency);
        wet.reset (sampleRate, 0.01);
        for (auto& s : smooth) s.reset (sampleRate, 0.02);
    }

    void reset()
    {
        lastType = -1; dryDelay.reset(); wetDelay.reset(); wet.setCurrentAndTargetValue (0.0f);
    }

    // A budget change realigns the slot, so its delay lines start clean.
    void setBudget (int newBudget)
    {
        if (newBudget != budget) { dryDelay.reset(); wetDelay.reset(); }
        budget = newBudget;
    }

    // One slot, one block. `dryScratch` must hold at least buffer's channels and samples.
    //   onTypeChange (previousType, newType): reset whatever ran before and what runs now.
    //   stepped (control): true for toggles and choices, which must jump rather than glide.
    //   run (effective): process `buffer` in place and say what happened.
    // `silentDry` makes the dry path silence (instrument layers have no input to pass on).
    template <typename TypeChange, typename Stepped, typename Run>
    void process (int type, bool bypassed, const Values& target, juce::AudioBuffer<float>& buffer,
                  juce::AudioBuffer<float>& dryScratch, bool silentDry,
                  TypeChange&& onTypeChange, Stepped&& stepped, Run&& run)
    {
        const bool first = lastType == -1;
        if (lastType != type)
        {
            onTypeChange (lastType, type);
            lastType = type;
            for (int c = 0; c < Controls; ++c) smooth[(size_t) c].setCurrentAndTargetValue (target[(size_t) c]);
        }
        Values values;
        for (int c = 0; c < Controls; ++c)
        {
            auto& smoother = smooth[(size_t) c];
            const float goal = target[(size_t) c];
            if (stepped (c)) smoother.setCurrentAndTargetValue (goal);
            else smoother.setTargetValue (goal);
            values[(size_t) c] = smoother.skip (buffer.getNumSamples());
            effective[(size_t) c].store (values[(size_t) c], std::memory_order_relaxed);
        }
        juce::AudioBuffer<float> dryView (dryScratch.getArrayOfWritePointers(), buffer.getNumChannels(), buffer.getNumSamples());
        for (int ch = 0; ch < buffer.getNumChannels(); ++ch) dryView.copyFrom (ch, 0, buffer, ch, 0, buffer.getNumSamples());
        if (silentDry) dryView.clear();
        dryDelay.process (dryView, budget);
        const SlotRun result = run (static_cast<const Values&> (values));
        wetDelay.process (buffer, budget - result.latency);
        wet.setTargetValue (type != 0 && ! bypassed && result.active ? 1.0f : 0.0f);
        if (first && snapWetOnStart) wet.setCurrentAndTargetValue (wet.getTargetValue());
        for (int s = 0; s < buffer.getNumSamples(); ++s)
        {
            const float mix = wet.getNextValue();
            for (int ch = 0; ch < buffer.getNumChannels(); ++ch)
                buffer.setSample (ch, s, dryView.getSample (ch, s) + mix * (buffer.getSample (ch, s) - dryView.getSample (ch, s)));
        }
    }
};

// Units created up front for every allowed (slot, type) pair, prepared lazily.
// Unit must provide: void prepareUnit (double, int, int); int unitLatency() const; bool prepared.
template <typename Unit, int Slots, int Types>
class UnitTable
{
public:
    std::array<std::array<std::unique_ptr<Unit>, Types>, Slots> units;

    Unit* get (int slot, int type) const noexcept
    {
        if (slot < 0 || slot >= Slots || type < 0 || type >= Types) return nullptr;
        return units[(size_t) slot][(size_t) type].get();
    }

    // Prepares one unit if it is not prepared yet (message thread, or prepareToPlay).
    bool prepare (int slot, int type, double sampleRate, int block, int channels)
    {
        auto* unit = get (slot, type);
        if (unit == nullptr || unit->prepared) return false;
        unit->prepareUnit (sampleRate, block, channels);
        unit->prepared = true;
        return true;
    }

    void markAllUnprepared() noexcept
    {
        for (auto& row : units) for (auto& unit : row) if (unit) unit->prepared = false;
    }

    int preparedCount() const noexcept
    {
        int count = 0;
        for (auto& row : units) for (auto& unit : row) if (unit && unit->prepared) ++count;
        return count;
    }
};

// Bounded MIDI admission for one sub-block. Short messages inside [offset, offset+count)
// are copied until `limit` is reached; after that only note-offs (and note-on with
// velocity 0) are admitted, up to `releaseReserve` more, so an overflow can drop notes
// but can never strand a held voice. Nothing is synthesised: no all-notes-off storm.
// Returns how many events were dropped.
inline int admitMidi (const juce::MidiBuffer& source, juce::MidiBuffer& destination, int offset, int count,
                      int limit, int releaseReserve)
{
    int admitted = 0, releases = 0, dropped = 0;
    for (const auto meta : source)
    {
        if (meta.samplePosition < offset || meta.samplePosition >= offset + count || meta.numBytes > 3) continue;
        if (admitted < limit) { destination.addEvent (meta.data, meta.numBytes, meta.samplePosition - offset); ++admitted; continue; }
        const auto status = meta.numBytes > 0 ? (meta.data[0] & 0xf0) : 0;
        const bool release = status == 0x80 || (status == 0x90 && meta.numBytes == 3 && meta.data[2] == 0);
        if (release && releases < releaseReserve) { destination.addEvent (meta.data, meta.numBytes, meta.samplePosition - offset); ++releases; }
        else ++dropped;
    }
    return dropped;
}

// Output guard: keeps the rack's output continuous across the two events that used
// to step it.
//   * dropout(b): a callback that cannot be processed (an edit holds the engine) ramps
//     from the last output sample to zero over ~4 ms instead of cutting to silence; the
//     next processed block fades back in.
//   * beginTransition(): an edit that replaces what the rack is doing mid-stream (a
//     module swap, a preset, scene, A/B or undo recall that resets the engine) blends
//     the output from the last sample it produced into the new output over ~4 ms.
// output(b) is called on every processed block. Before any audio has been produced
// (after prepare or reset) a transition does nothing, so offline renders are unchanged.
class OutputGuard
{
public:
    void prepare (double sampleRate, int channels)
    {
        fadeSamples = juce::jmax (1, (int) std::lround (sampleRate * 0.004));
        last.assign ((size_t) juce::jmax (1, channels), 0.0f);
        from = last;
        reset();
    }
    void reset() noexcept
    {
        std::fill (last.begin(), last.end(), 0.0f);
        level = 1.0f; faded = false; hasOutput = false; blend = 1.0f;
    }
    bool recovering() const noexcept { return faded || blend < 1.0f; }

    void beginTransition() noexcept
    {
        if (! hasOutput || faded) return;
        std::copy (last.begin(), last.end(), from.begin());
        blend = 0.0f;
    }

    void dropout (juce::AudioBuffer<float>& b) noexcept
    {
        const int n = b.getNumSamples();
        const float step = 1.0f / (float) fadeSamples;
        for (int ch = 0; ch < b.getNumChannels(); ++ch)
        {
            const float start = ch < (int) last.size() ? last[(size_t) ch] : 0.0f;
            float g = faded ? 0.0f : level;
            for (int s = 0; s < n; ++s)
            {
                g = juce::jmax (0.0f, g - step);
                b.setSample (ch, s, start * g);
            }
        }
        level = 0.0f; faded = true; blend = 1.0f;
        std::fill (last.begin(), last.end(), 0.0f);
    }

    void output (juce::AudioBuffer<float>& b) noexcept
    {
        const int n = b.getNumSamples();
        const float step = 1.0f / (float) fadeSamples;
        if (faded)
        {
            float g = level;
            for (int s = 0; s < n; ++s)
            {
                g = juce::jmin (1.0f, g + step);
                for (int ch = 0; ch < b.getNumChannels(); ++ch) b.setSample (ch, s, b.getSample (ch, s) * g);
            }
            level = g;
            faded = level < 1.0f;
        }
        else if (blend < 1.0f)
        {
            float g = blend;
            for (int s = 0; s < n; ++s)
            {
                g = juce::jmin (1.0f, g + step);
                for (int ch = 0; ch < b.getNumChannels(); ++ch)
                {
                    const float held = ch < (int) from.size() ? from[(size_t) ch] : 0.0f;
                    b.setSample (ch, s, held + g * (b.getSample (ch, s) - held));
                }
            }
            blend = g;
        }
        if (n > 0)
        {
            for (int ch = 0; ch < b.getNumChannels() && ch < (int) last.size(); ++ch) last[(size_t) ch] = b.getSample (ch, n - 1);
            hasOutput = true;
        }
    }

private:
    std::vector<float> last, from;
    int fadeSamples = 192;
    float level = 1.0f, blend = 1.0f;
    bool faded = false, hasOutput = false;
};

// Real-time CPU per callback: elapsed processing time over the block's real duration.
// The audio thread records into a fixed histogram (no allocation, no locks); any
// thread can read percentiles. Bins are 0.25 % wide up to 400 % of real time.
class CallbackCpuMeter
{
public:
    static constexpr int bins = 1600;
    static constexpr double binWidth = 0.0025;

    void record (double fractionOfRealTime) noexcept
    {
        if (! std::isfinite (fractionOfRealTime) || fractionOfRealTime < 0.0) return;
        const int bin = juce::jlimit (0, bins - 1, (int) (fractionOfRealTime / binWidth));
        histogram[(size_t) bin].fetch_add (1, std::memory_order_relaxed);
        count.fetch_add (1, std::memory_order_relaxed);
        auto previous = maximum.load (std::memory_order_relaxed);
        while (fractionOfRealTime > previous && ! maximum.compare_exchange_weak (previous, fractionOfRealTime, std::memory_order_relaxed)) {}
        latest.store ((float) fractionOfRealTime, std::memory_order_relaxed);
    }
    void clear() noexcept
    {
        for (auto& h : histogram) h.store (0, std::memory_order_relaxed);
        count.store (0); maximum.store (0.0); latest.store (0.0f);
    }
    std::uint64_t callbacks() const noexcept { return count.load (std::memory_order_relaxed); }
    double max() const noexcept { return maximum.load (std::memory_order_relaxed); }
    float last() const noexcept { return latest.load (std::memory_order_relaxed); }
    // Upper edge of the bin holding the q-th quantile (0..1).
    double percentile (double q) const noexcept
    {
        const auto total = callbacks();
        if (total == 0) return 0.0;
        const auto wanted = (std::uint64_t) std::ceil (juce::jlimit (0.0, 1.0, q) * (double) total);
        std::uint64_t seen = 0;
        for (int b = 0; b < bins; ++b)
        {
            seen += histogram[(size_t) b].load (std::memory_order_relaxed);
            if (seen >= juce::jmax<std::uint64_t> (1, wanted)) return (b + 1) * binWidth;
        }
        return bins * binWidth;
    }

private:
    std::array<std::atomic<std::uint32_t>, bins> histogram {};
    std::atomic<std::uint64_t> count { 0 };
    std::atomic<double> maximum { 0.0 };
    std::atomic<float> latest { 0.0f };
};

} // namespace sattari::rack
