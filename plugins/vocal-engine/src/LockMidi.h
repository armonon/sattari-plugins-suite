// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

// Lock MIDI: which notes are held, for Lock's Note and Chord modes.
//
// Events are timestamped in samples from playback start and take effect at the first control
// grid boundary at or after their time, so the result never depends on how the host splits
// blocks. Fixed storage, no allocation: safe on the audio thread.

#include <array>
#include <cstdint>

namespace ve
{
class LockMidi
{
public:
    static constexpr int queueCapacity = 512;

    void reset() noexcept
    {
        count = 0;
        held.fill (0);
        stamp = 0;
    }

    // A note event at absolute sample `at`. A full queue drops note-ons only: a note-off is
    // applied at once rather than lost, so no note can stick.
    void add (std::int64_t at, int note, bool on) noexcept
    {
        if (note < 0 || note > 127) return;
        if (count == queueCapacity)
        {
            if (! on) held[(size_t) note] = 0;
            return;
        }
        queue[(size_t) count++] = { at, (std::int16_t) note, on };
    }

    // All notes off (CC 120 / 123) at absolute sample `at`.
    void addAllOff (std::int64_t at) noexcept
    {
        if (count == queueCapacity) { held.fill (0); return; }
        queue[(size_t) count++] = { at, -1, false };
    }

    // Applies every event at or before `now`, in time order (ties keep arrival order).
    void consume (std::int64_t now) noexcept
    {
        int kept = 0;
        for (int i = 0; i < count; ++i)
        {
            const auto e = queue[(size_t) i];
            if (e.at > now) { queue[(size_t) kept++] = e; continue; }
            // Events arrive in time order within a block and blocks arrive in order, so the
            // ones due now are already sorted.
            if (e.note < 0) held.fill (0);
            else held[(size_t) e.note] = e.on ? ++stamp : 0;
        }
        count = kept;
    }

    bool anyHeld() const noexcept
    {
        for (auto h : held) if (h != 0) return true;
        return false;
    }

    // The most recently pressed note that is still held, or -1.
    int newestNote() const noexcept
    {
        int best = -1;
        std::uint32_t bestStamp = 0;
        for (int n = 0; n < 128; ++n)
            if (held[(size_t) n] > bestStamp) { bestStamp = held[(size_t) n]; best = n; }
        return best;
    }

    // Pitch classes C..B of every held note.
    std::array<bool, 12> heldClasses() const noexcept
    {
        std::array<bool, 12> pcs {};
        for (int n = 0; n < 128; ++n)
            if (held[(size_t) n] != 0) pcs[(size_t) (n % 12)] = true;
        return pcs;
    }

    int pending() const noexcept { return count; }

private:
    struct Event { std::int64_t at; std::int16_t note; bool on; };
    std::array<Event, queueCapacity> queue {};
    int count = 0;
    std::array<std::uint32_t, 128> held {};
    std::uint32_t stamp = 0;
};
} // namespace ve
