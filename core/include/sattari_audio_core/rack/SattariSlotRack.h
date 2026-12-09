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
        unsigned ignored = 0;
        return read (std::forward<Copy> (copy), ignored);
    }
    // As above, and on success reports the (even) revision the snapshot belongs to: every
    // edit whose begin() returned a smaller revision is included in it.
    template <typename Copy>
    bool read (Copy&& copy, unsigned& revisionRead) const
    {
        const unsigned before = load();
        if ((before & 1u) != 0) return false;
        copy();
        if (load() != before) return false;
        revisionRead = before;
        return true;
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
    bool swapping = false;
    int warmup = 0;             // samples the slot stays dry while a new module's output fills in
    LatencyDelay dryDelay, wetDelay;
    // When true, the first block after a reset starts at the slot's wet level instead of
    // fading in from dry over 10 ms (Modular keeps its fade-in; Vocal Engine starts wet).
    bool snapWetOnStart = false;
    // When true, a slot that is fully wet (or fully dry) passes the module output (or the
    // aligned dry signal) through untouched instead of computing dry + 1 * (wet - dry),
    // which rounds. Vocal Engine needs this to stay bit-exact with its fixed v0.1 chain;
    // Modular keeps its original arithmetic.
    bool exactWhenSettled = false;
    // Control grid (Vocal Engine). With gridStep > 0 the caller sets gridStart before every
    // process() call: true on the first call of each control chunk of gridStep samples, false
    // on the calls that continue a chunk a host block split. Controls then advance by
    // gridStep once per chunk and hold for the rest of it, and type changes (with their unit
    // resets), the wet target and the settled pass-through are decided only at chunk starts,
    // so the output does not depend on how the host splits its blocks. gridStep == 0 (the
    // default, Modular) keeps the original per-call behaviour.
    int gridStep = 0;
    bool gridStart = true;
    // When non-null, process() writes the wet level it applied to each sample (0 = dry,
    // 1 = wet) here; it must hold the buffer's samples. Lets a caller fade side outputs of a
    // module (Vocal Engine's Layers sends) with the slot's bypass and swap ramps.
    float* wetTrace = nullptr;
    Values held {};             // grid mode: the control values of the current chunk
    int settledMode = 0;        // grid mode: 0 blend, 1 settled dry, 2 settled wet (decided per chunk)

    void prepare (double sampleRate, int channels, int maximumLatency)
    {
        dryDelay.prepare (channels, maximumLatency);
        wetDelay.prepare (channels, maximumLatency);
        wet.reset (sampleRate, 0.01);
        for (auto& s : smooth) s.reset (sampleRate, 0.02);
    }

    void reset()
    {
        lastType = -1; swapping = false; warmup = 0;
        dryDelay.reset(); wetDelay.reset(); wet.setCurrentAndTargetValue (0.0f);
    }
    // Exchanges everything about two slots (smoothers, crossfade, budget, delay history) so
    // a module moved to another slot carries its running state with it. No allocation.
    void swapWith (SlotState& other) noexcept
    {
        for (int c = 0; c < Controls; ++c)
        {
            const float a = effective[(size_t) c].load (std::memory_order_relaxed);
            effective[(size_t) c].store (other.effective[(size_t) c].load (std::memory_order_relaxed), std::memory_order_relaxed);
            other.effective[(size_t) c].store (a, std::memory_order_relaxed);
        }
        std::swap (smooth, other.smooth);
        std::swap (wet, other.wet);
        std::swap (lastType, other.lastType);
        std::swap (budget, other.budget);
        std::swap (swapping, other.swapping);
        std::swap (warmup, other.warmup);
        std::swap (snapWetOnStart, other.snapWetOnStart);
        std::swap (exactWhenSettled, other.exactWhenSettled);
        std::swap (held, other.held);
        std::swap (settledMode, other.settledMode);
        std::swap (dryDelay.ring, other.dryDelay.ring); std::swap (dryDelay.position, other.dryDelay.position);
        std::swap (wetDelay.ring, other.wetDelay.ring); std::swap (wetDelay.position, other.wetDelay.position);
    }
    // True while a replaced module is fading out before the new one takes over.
    bool swapPending() const noexcept { return swapping; }
    // The module the next process() call will run when `type` is selected: the replaced
    // module while it is still fading out, otherwise `type`.
    int runningType (int type) const noexcept
    {
        return lastType > 0 && lastType != type && wet.getCurrentValue() > 0.0f ? lastType : type;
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
    //   run (runType, effective): process `buffer` in place with module `runType` and say
    //   what happened.
    // A module that is replaced while it is audible is not cut off: it keeps running with
    // its last settings while the slot fades to dry over the 10 ms wet ramp, and the new
    // module starts (reset) only once the slot is fully dry, then fades in. Dry and wet are
    // latency-aligned, so the swap passes through the dry signal without a step.
    // `silentDry` makes the dry path silence (instrument layers have no input to pass on).
    template <typename TypeChange, typename Stepped, typename Run>
    void process (int type, bool bypassed, const Values& target, juce::AudioBuffer<float>& buffer,
                  juce::AudioBuffer<float>& dryScratch, bool silentDry,
                  TypeChange&& onTypeChange, Stepped&& stepped, Run&& run)
    {
        const bool first = lastType == -1;
        const int n = buffer.getNumSamples();
        // In grid mode only the first call of a chunk decides; the others continue it.
        const bool decide = gridStep <= 0 || gridStart || first;
        if (decide) swapping = ! first && lastType > 0 && lastType != type && wet.getCurrentValue() > 0.0f;
        // A module swapped in mid-stream outputs silence for its latency and the wet delay
        // still holds the old tail, so the slot stays dry for one latency budget before
        // fading in. Starts after prepare or a reset do not wait.
        bool startedMidStream = false;
        if (decide && lastType != type && ! swapping)
        {
            startedMidStream = ! first;
            onTypeChange (lastType, type);
            lastType = type;
            for (int c = 0; c < Controls; ++c) smooth[(size_t) c].setCurrentAndTargetValue (target[(size_t) c]);
        }
        const int runType = lastType;
        Values values;
        if (decide)
        {
            for (int c = 0; c < Controls; ++c)
            {
                auto& smoother = smooth[(size_t) c];
                if (! swapping)
                {
                    const float goal = target[(size_t) c];
                    if (stepped (c)) smoother.setCurrentAndTargetValue (goal);
                    else smoother.setTargetValue (goal);
                }
                values[(size_t) c] = smoother.skip (gridStep > 0 ? gridStep : n);
                effective[(size_t) c].store (values[(size_t) c], std::memory_order_relaxed);
            }
            if (gridStep > 0) held = values;
        }
        else values = held;
        juce::AudioBuffer<float> dryView (dryScratch.getArrayOfWritePointers(), buffer.getNumChannels(), n);
        for (int ch = 0; ch < buffer.getNumChannels(); ++ch) dryView.copyFrom (ch, 0, buffer, ch, 0, n);
        if (silentDry) dryView.clear();
        dryDelay.process (dryView, budget);
        const SlotRun result = run (runType, static_cast<const Values&> (values));
        wetDelay.process (buffer, budget - result.latency);
        if (startedMidStream) warmup = budget;
        if (decide) wet.setTargetValue (! swapping && warmup <= 0 && type != 0 && ! bypassed && result.active ? 1.0f : 0.0f);
        warmup = juce::jmax (0, warmup - n);
        if (first && snapWetOnStart) wet.setCurrentAndTargetValue (wet.getTargetValue());
        if (exactWhenSettled)
        {
            int mode = 0;
            if (gridStep > 0 && ! decide) mode = settledMode;
            else if (! wet.isSmoothing()) mode = wet.getTargetValue() <= 0.0f ? 1 : wet.getTargetValue() >= 1.0f ? 2 : 0;
            settledMode = mode;
            if (mode == 1)
                for (int ch = 0; ch < buffer.getNumChannels(); ++ch) buffer.copyFrom (ch, 0, dryView, ch, 0, n);
            if (mode != 0)
            {
                if (wetTrace != nullptr) std::fill (wetTrace, wetTrace + n, mode == 2 ? 1.0f : 0.0f);
                return;
            }
        }
        for (int s = 0; s < n; ++s)
        {
            const float mix = wet.getNextValue();
            if (wetTrace != nullptr) wetTrace[s] = mix;
            for (int ch = 0; ch < buffer.getNumChannels(); ++ch)
                buffer.setSample (ch, s, dryView.getSample (ch, s) + mix * (buffer.getSample (ch, s) - dryView.getSample (ch, s)));
        }
    }
};

// One unit per (slot, type) pair, installed up front or on first use, prepared lazily.
// Unit must provide: void prepareUnit (double, int, int); std::atomic<bool> prepared.
//
// Threading: install(), prepare() and swapRows() mutate the table and must be serialised
// by the caller (Vocal Engine holds its unitsLock; Modular installs before playback).
// get() may run concurrently with them from the audio thread: units are published with
// release stores and read with acquire loads, and a unit is never destroyed while the
// table lives, so a pointer read on the audio thread stays valid.
template <typename Unit, int Slots, int Types>
class UnitTable
{
public:
    Unit* get (int slot, int type) const noexcept
    {
        if (slot < 0 || slot >= Slots || type < 0 || type >= Types) return nullptr;
        return live[(size_t) slot][(size_t) type].load (std::memory_order_acquire);
    }

    bool installed (int slot, int type) const noexcept { return get (slot, type) != nullptr; }

    // Takes ownership of a new unit for an empty pair (never replaces one in use).
    Unit* install (int slot, int type, std::unique_ptr<Unit> unit)
    {
        if (slot < 0 || slot >= Slots || type < 0 || type >= Types || unit == nullptr) return nullptr;
        auto& owner = owners[(size_t) slot][(size_t) type];
        if (owner == nullptr)
        {
            owner = std::move (unit);
            live[(size_t) slot][(size_t) type].store (owner.get(), std::memory_order_release);
        }
        return owner.get();
    }

    // Exchanges two slots' units (pointer swaps only, no allocation; audio-thread safe).
    void swapRows (int a, int b) noexcept
    {
        std::swap (owners[(size_t) a], owners[(size_t) b]);
        for (int t = 0; t < Types; ++t)
        {
            auto* x = live[(size_t) a][(size_t) t].load (std::memory_order_relaxed);
            live[(size_t) a][(size_t) t].store (live[(size_t) b][(size_t) t].load (std::memory_order_relaxed), std::memory_order_release);
            live[(size_t) b][(size_t) t].store (x, std::memory_order_release);
        }
    }

    // Prepares one unit if it is not prepared yet (message thread, or prepareToPlay).
    bool prepare (int slot, int type, double sampleRate, int block, int channels)
    {
        auto* unit = get (slot, type);
        if (unit == nullptr || unit->prepared.load (std::memory_order_acquire)) return false;
        unit->prepareUnit (sampleRate, block, channels);
        unit->prepared.store (true, std::memory_order_release);
        return true;
    }

    void markAllUnprepared() noexcept
    {
        for (auto& row : owners) for (auto& unit : row) if (unit) unit->prepared.store (false, std::memory_order_release);
    }

    int preparedCount() const noexcept
    {
        int count = 0;
        for (auto& row : owners) for (auto& unit : row) if (unit && unit->prepared.load (std::memory_order_acquire)) ++count;
        return count;
    }

    int installedCount() const noexcept
    {
        int count = 0;
        for (auto& row : owners) for (auto& unit : row) if (unit) ++count;
        return count;
    }

private:
    std::array<std::array<std::unique_ptr<Unit>, Types>, Slots> owners;
    std::array<std::array<std::atomic<Unit*>, Types>, Slots> live {};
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
        // The held signal continues the last slope and settles within ~0.5 ms, so the
        // waveform does not kink where the hold starts.
        settle = std::exp (-1.0f / juce::jmax (1.0f, (float) (sampleRate * 0.0005)));
        last.assign ((size_t) juce::jmax (1, channels), 0.0f);
        slope = from = fromSlope = last;
        reset();
    }
    void reset() noexcept
    {
        std::fill (last.begin(), last.end(), 0.0f);
        std::fill (slope.begin(), slope.end(), 0.0f);
        level = 1.0f; faded = false; hasOutput = false; blend = 1.0f;
        duckGain = duckTarget = 1.0f;
    }
    bool recovering() const noexcept { return faded || blend < 1.0f || duckGain < 1.0f; }
    bool producing() const noexcept { return hasOutput; }

    // Duck: fade the output to silence over ~4 ms and hold it there until unduck(), then
    // fade back in. For changes that move the signal in time (a slot's latency budget
    // changing): the caller ducks, waits for ducked(), makes the change, waits for the
    // delay lines to refill, and unducks.
    void duck() noexcept   { duckTarget = 0.0f; }
    void unduck() noexcept { duckTarget = 1.0f; }
    bool ducked() const noexcept { return duckTarget == 0.0f && duckGain <= 0.0f; }
    // When true the duck fades follow a raised-cosine curve instead of a straight line, so
    // the output's slope does not kink where a fade starts or ends (Vocal Engine). Default
    // false keeps the linear fade (Modular).
    bool smoothDuck = false;

    void beginTransition() noexcept
    {
        if (! hasOutput || faded) return;
        std::copy (last.begin(), last.end(), from.begin());
        std::copy (slope.begin(), slope.end(), fromSlope.begin());
        blend = 0.0f;
    }

    void dropout (juce::AudioBuffer<float>& b) noexcept
    {
        const int n = b.getNumSamples();
        const float step = 1.0f / (float) fadeSamples;
        for (int ch = 0; ch < b.getNumChannels(); ++ch)
        {
            float held = ch < (int) last.size() ? last[(size_t) ch] : 0.0f;
            float velocity = ch < (int) slope.size() ? slope[(size_t) ch] : 0.0f;
            float g = faded ? 0.0f : level;
            for (int s = 0; s < n; ++s)
            {
                velocity *= settle; held += velocity;
                g = juce::jmax (0.0f, g - step);
                b.setSample (ch, s, held * g);
            }
        }
        level = 0.0f; faded = true; blend = 1.0f;
        std::fill (last.begin(), last.end(), 0.0f);
        std::fill (slope.begin(), slope.end(), 0.0f);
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
                for (int ch = 0; ch < b.getNumChannels() && ch < (int) from.size(); ++ch)
                {
                    fromSlope[(size_t) ch] *= settle; from[(size_t) ch] += fromSlope[(size_t) ch];
                    const float held = from[(size_t) ch];
                    b.setSample (ch, s, held + g * (b.getSample (ch, s) - held));
                }
            }
            blend = g;
        }
        if (duckGain != duckTarget)
        {
            float g = duckGain;
            for (int s = 0; s < n; ++s)
            {
                g = duckTarget > g ? juce::jmin (duckTarget, g + step) : juce::jmax (duckTarget, g - step);
                const float shaped = smoothDuck ? 0.5f - 0.5f * std::cos (juce::MathConstants<float>::pi * g) : g;
                for (int ch = 0; ch < b.getNumChannels(); ++ch) b.setSample (ch, s, b.getSample (ch, s) * shaped);
            }
            duckGain = g;
        }
        else if (duckGain <= 0.0f)
            b.clear();
        if (n > 0)
        {
            for (int ch = 0; ch < b.getNumChannels() && ch < (int) last.size(); ++ch)
            {
                // A non-finite sample is never held: a later dropout or transition would
                // otherwise replay it.
                const float previous = finiteOr (n > 1 ? b.getSample (ch, n - 2) : last[(size_t) ch]);
                last[(size_t) ch] = finiteOr (b.getSample (ch, n - 1));
                slope[(size_t) ch] = finiteOr (last[(size_t) ch] - previous);
            }
            hasOutput = true;
        }
    }

private:
    std::vector<float> last, slope, from, fromSlope;
    int fadeSamples = 192;
    float settle = 0.96f;
    float duckGain = 1.0f, duckTarget = 1.0f;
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
