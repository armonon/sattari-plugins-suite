#pragma once

// =============================================================================
//  SessionClipLauncher — the real-time half of Songboard's Session clip grid.
// -----------------------------------------------------------------------------
//  Ableton-style Session view: channels are columns, scenes are rows, and every
//  cell is a clip. Launching a cell switches that channel to the clip on the next
//  quantum (bar by default); launching a scene row launches every cell in it.
//
//  Design decision (do not "simplify" into printed audio): a session clip is a
//  SECTION OF A TRACK played by the channel's own DeckPlayer — a start/end in the
//  track's source samples plus a loop flag. The launcher never renders audio. On
//  fire it seeks the channel's deck and sets its loop region, so every launched
//  clip keeps live stem knobs, key lock, key match, warping onto the project
//  grid, inserts and capture. (MusicalSceneEngine renders resident printed audio
//  at a changed rate — no stems, and tempo changes repitch. That is why this is a
//  separate engine rather than an extension of it.)
//
//  Timing contract:
//    * A launch fires in the block containing its target beat. The deck seek is
//      applied at that block's start, so the seek target is pre-rolled by the
//      fire offset: the clip's FIRST SAMPLE lands exactly on the target beat (to
//      the precision of the warp ratio estimate over < 1 block). The outgoing
//      material on that channel ends up to one block early.
//    * A stop takes effect for the block containing its target beat (up to one
//      block early). Non-looping clips stop themselves after lengthBeats.
//    * If the transport is not running nothing fires; hasActivity() asks the
//      processor to run the clock. A launch made while the clock was IDLE (the
//      previous block did not run it) fires immediately, as in a DAW — not only
//      from beat 0. The internal clock freezes where it stopped, a fraction of a
//      block past the bar the last clip stopped on, so quantizing from there
//      used to wait almost a full bar of silence before the relaunch sounded.
//      If the idle clock froze within kIdleSnapBeats past a quantum line, the
//      launch is placed ON that line and enters the clip that far in (the seek
//      is advanced, not pre-rolled), so it is immediate AND on the grid. Frozen
//      further into a bar, it starts at the frozen beat.
//      While anything keeps the clock running, launches quantize as normal.
//
//  Threading: queue*/releaseChannel are control-thread calls that push onto a
//  lock-free SPSC ring. beginBlock/owns/isPlaying/releaseFromAudioThread are
//  audio-thread only. The ui* getters are atomics, safe from any thread.
//  No allocation, locks or I/O anywhere on the audio path.
// =============================================================================

#include <juce_core/juce_core.h>
#include <array>
#include <atomic>
#include <cmath>
#include <utility>

namespace stemdeck
{
class SessionClipLauncher
{
public:
    static constexpr int maxChannels = 16;
    static constexpr int numScenes   = 8;

    struct Launch
    {
        int    slot = -1, scene = -1;
        double startSamples = 0.0, endSamples = 0.0;   // deck reference (source) samples
        double sourceBpm = 120.0;                      // track tempo, for the warp ratio
        double sourceRate = 44100.0;                   // track sample rate
        double lengthBeats = 4.0;                      // project beats (non-loop auto-stop)
        bool   loop = true;
        bool   synced = true;                          // deck is on the project grid
        int    quantumBeats = 4;                       // 0 = immediate
    };

    // What the processor must do to a channel's deck this block.
    struct Fire
    {
        // release: Session handed the channel back (sessionClipRelease). The deck
        // needs no action — its own Play control drives it again — but capture
        // needs the boundary, so it is reported like the other two.
        enum class Kind { launch, stop, release };
        Kind   kind = Kind::launch;
        int    slot = -1, scene = -1, offset = 0;
        double seekSamples = 0.0, loopIn = 0.0, loopOut = 0.0;
        bool   loop = true;
        // Launch only: seconds per loop cycle at the project tempo, when the clip
        // loops on the project grid (its print then repeats exactly every cycle).
        // 0 = one-shot or free-running — no exact cycle to repeat.
        double loopPeriodSeconds = 0.0;
    };

    static constexpr double kIdleSnapBeats = 0.25;

    // ── Control thread ────────────────────────────────────────────────────────
    bool queueLaunch (const Launch& l) noexcept
    {
        if (! validSlot (l.slot) || ! validScene (l.scene) || ! (l.endSamples > l.startSamples))
            return false;
        Command c; c.kind = Command::launch; c.payload = l;
        if (! push (c)) return false;
        ui[(size_t) l.slot].queued.store (l.scene, std::memory_order_relaxed);
        return true;
    }
    bool queueStop (int slot, int quantumBeats) noexcept
    {
        if (! validSlot (slot)) return false;
        Command c; c.kind = Command::stop; c.slot = slot; c.quantum = quantumBeats;
        if (! push (c)) return false;
        ui[(size_t) slot].stopping.store (true, std::memory_order_relaxed);
        return true;
    }
    // Leave Session mode: the channel's own Play button drives its transport again.
    bool releaseChannel (int slot) noexcept
    {
        if (! validSlot (slot)) return false;
        Command c; c.kind = Command::release; c.slot = slot;
        return push (c);
    }

    // Any queued, pending or playing clip — the processor keeps the clock running.
    bool hasActivity() const noexcept
    {
        if (read.load (std::memory_order_acquire) != write.load (std::memory_order_acquire)) return true;
        for (const auto& u : ui)
            if (u.playing.load (std::memory_order_relaxed) >= 0 || u.queued.load (std::memory_order_relaxed) >= 0)
                return true;
        return false;
    }

    int  uiPlayingScene (int slot) const noexcept { return validSlot (slot) ? ui[(size_t) slot].playing.load (std::memory_order_relaxed) : -1; }
    int  uiQueuedScene  (int slot) const noexcept { return validSlot (slot) ? ui[(size_t) slot].queued.load  (std::memory_order_relaxed) : -1; }
    bool uiStopping     (int slot) const noexcept { return validSlot (slot) && ui[(size_t) slot].stopping.load (std::memory_order_relaxed); }
    bool uiOwned        (int slot) const noexcept { return validSlot (slot) && ui[(size_t) slot].owned.load (std::memory_order_relaxed); }
    // Bar progress of the playing clip, 0..1 (for the cell's progress ring).
    float uiProgress    (int slot) const noexcept { return validSlot (slot) ? ui[(size_t) slot].progress.load (std::memory_order_relaxed) : 0.0f; }

    // Control thread, with the audio callback suspended (state restore / reset).
    void reset() noexcept
    {
        read.store (write.load());
        clockWasRunning = false;
        for (int s = 0; s < maxChannels; ++s)
        {
            rt[(size_t) s] = {};
            publish (s);
        }
    }

    // ── Audio thread ──────────────────────────────────────────────────────────
    // Returns the number of Fire actions written to `out`. Call once per block,
    // after the transport snapshot and before channels render.
    int beginBlock (int numSamples, double outputRate, double bpm, double ppq,
                    bool transportRunning, Fire* out, int maxOut) noexcept
    {
        int written = 0;
        Command c;
        for (int guard = 0; guard < (int) ring.size() && pop (c); ++guard)
            consume (c, ppq);
        clockWasRunning = transportRunning;   // after consume: launches above saw the previous block

        // Releases are reported even with the transport stopped: they change who
        // drives the deck, which capture must see whether or not a clock runs.
        for (int s = 0; s < maxChannels && written < maxOut; ++s)
            if (std::exchange (rt[(size_t) s].releasedThisBlock, false))
            {
                Fire f; f.kind = Fire::Kind::release; f.slot = s; f.offset = 0;
                out[written++] = f;
            }

        if (! transportRunning || outputRate <= 0.0 || bpm <= 0.0 || numSamples <= 0)
        {
            for (int s = 0; s < maxChannels; ++s) publish (s);
            return written;   // releases only
        }

        const double beatsPerSample = bpm / (60.0 * outputRate);
        const double blockEndBeat   = ppq + (double) numSamples * beatsPerSample;

        for (int s = 0; s < maxChannels; ++s)
        {
            auto& st = rt[(size_t) s];

            if (st.hasPendingLaunch && st.pendingTarget < blockEndBeat - 1.0e-12 && written < maxOut)
            {
                // lead < 0 only for an idle-clock launch snapped back onto the line
                // the clock froze just past: enter the clip that far in.
                const double lead = (st.pendingTarget - ppq) / beatsPerSample;
                const int offset = juce::jlimit (0, numSamples - 1, (int) std::llround (juce::jmax (0.0, lead)));
                const auto& l = st.pending;
                // Source samples consumed per output sample during the pre-roll.
                const double warp = l.synced && l.sourceBpm > 1.0 ? bpm / l.sourceBpm : 1.0;
                const double perOut = (l.sourceRate / outputRate) * warp;
                const double preRoll = lead >= 0.0 ? (double) offset : lead;
                Fire f;
                f.kind        = Fire::Kind::launch;
                f.slot        = s;
                f.scene       = l.scene;
                f.offset      = offset;
                f.seekSamples = juce::jmax (0.0, l.startSamples - preRoll * perOut);
                f.loopIn      = l.startSamples;
                f.loopOut     = l.endSamples;
                f.loop        = l.loop;
                f.loopPeriodSeconds = l.loop && l.synced && l.lengthBeats > 0.0 ? l.lengthBeats * 60.0 / bpm : 0.0;
                out[written++] = f;

                st.owned = true; st.playing = true;
                st.active = l; st.fireBeat = st.pendingTarget;
                st.hasPendingLaunch = false;
                st.hasPendingStop = false;   // a launch supersedes a queued stop
            }

            if (st.playing && ! st.active.loop
                && blockEndBeat >= st.fireBeat + st.active.lengthBeats - 1.0e-9)
            {
                st.hasPendingStop = true;
                st.pendingStopTarget = st.fireBeat + st.active.lengthBeats;
            }

            if (st.hasPendingStop && st.pendingStopTarget < blockEndBeat - 1.0e-12 && written < maxOut)
            {
                Fire f; f.kind = Fire::Kind::stop; f.slot = s; f.scene = st.active.scene;
                f.offset = juce::jlimit (0, numSamples - 1,
                    (int) std::llround (juce::jmax (0.0, (st.pendingStopTarget - ppq) / beatsPerSample)));
                out[written++] = f;
                st.playing = false; st.hasPendingStop = false;
            }

            if (st.playing)
            {
                const double len = st.active.lengthBeats > 0.0 ? st.active.lengthBeats : 4.0;
                const double into = std::fmod (juce::jmax (0.0, ppq - st.fireBeat), len);
                st.progress = (float) (into / len);
            }
            publish (s);
        }
        return written;
    }

    bool owns (int slot) const noexcept      { return validSlot (slot) && rt[(size_t) slot].owned; }
    bool isPlaying (int slot) const noexcept { return validSlot (slot) && rt[(size_t) slot].playing; }

    // The channel's own Play control moved while Session owned it: hand the
    // transport back. Called from the audio thread at the param edge, so live and
    // replay release on the same block.
    void releaseFromAudioThread (int slot) noexcept
    {
        if (! validSlot (slot)) return;
        rt[(size_t) slot] = {};
        publish (slot);
    }

    static double quantizedTarget (double beat, int quantumBeats) noexcept
    {
        if (quantumBeats <= 0) return beat;
        const double q = (double) quantumBeats;
        return std::ceil ((beat - 1.0e-9) / q) * q;
    }

private:
    struct Command
    {
        enum Kind { launch, stop, release } kind = release;
        Launch payload;
        int slot = -1, quantum = 4;
    };
    struct RtState
    {
        bool   owned = false, playing = false;
        bool   releasedThisBlock = false;
        bool   hasPendingLaunch = false, hasPendingStop = false;
        Launch pending, active;
        double pendingTarget = 0.0, pendingStopTarget = 0.0, fireBeat = 0.0;
        float  progress = 0.0f;
    };
    struct UiState
    {
        std::atomic<int>   playing { -1 }, queued { -1 };
        std::atomic<bool>  stopping { false }, owned { false };
        std::atomic<float> progress { 0.0f };
    };

    static bool validSlot  (int s) noexcept { return s >= 0 && s < maxChannels; }
    static bool validScene (int s) noexcept { return s >= 0 && s < numScenes; }

    void consume (const Command& c, double ppq) noexcept
    {
        if (c.kind == Command::launch)
        {
            auto& st = rt[(size_t) c.payload.slot];
            st.pending = c.payload;
            if (clockWasRunning)
                st.pendingTarget = quantizedTarget (ppq, c.payload.quantumBeats);
            else
            {
                const double q = (double) c.payload.quantumBeats;
                const double line = q > 0.0 ? std::floor ((ppq + 1.0e-9) / q) * q : ppq;
                st.pendingTarget = ppq - line <= kIdleSnapBeats ? line : ppq;
            }
            st.hasPendingLaunch = true;
        }
        else if (c.kind == Command::stop)
        {
            auto& st = rt[(size_t) c.slot];
            st.hasPendingLaunch = false;
            if (st.playing)
            {
                st.hasPendingStop = true;
                st.pendingStopTarget = quantizedTarget (ppq, c.quantum);
            }
        }
        else if (validSlot (c.slot))
        {
            const bool wasOwned = rt[(size_t) c.slot].owned;
            rt[(size_t) c.slot] = {};
            rt[(size_t) c.slot].releasedThisBlock = wasOwned;
        }
    }

    void publish (int s) noexcept
    {
        const auto& st = rt[(size_t) s];
        auto& u = ui[(size_t) s];
        u.playing.store (st.playing ? st.active.scene : -1, std::memory_order_relaxed);
        u.queued.store  (st.hasPendingLaunch ? st.pending.scene : -1, std::memory_order_relaxed);
        u.stopping.store (st.hasPendingStop, std::memory_order_relaxed);
        u.owned.store (st.owned, std::memory_order_relaxed);
        u.progress.store (st.playing ? st.progress : 0.0f, std::memory_order_relaxed);
    }

    bool push (const Command& c) noexcept
    {
        const auto w = write.load (std::memory_order_relaxed);
        if (w - read.load (std::memory_order_acquire) >= ring.size()) return false;
        ring[w % ring.size()] = c;
        write.store (w + 1, std::memory_order_release);
        return true;
    }
    bool pop (Command& c) noexcept
    {
        const auto r = read.load (std::memory_order_relaxed);
        if (r == write.load (std::memory_order_acquire)) return false;
        c = ring[r % ring.size()];
        read.store (r + 1, std::memory_order_release);
        return true;
    }

    std::array<Command, 128> ring {};
    std::atomic<size_t> read { 0 }, write { 0 };
    std::array<RtState, maxChannels> rt {};
    bool clockWasRunning = false;   // audio thread: did the PREVIOUS block run the clock
    std::array<UiState, maxChannels> ui {};
};
} // namespace stemdeck
