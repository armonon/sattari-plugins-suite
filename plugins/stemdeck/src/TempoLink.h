#pragma once

// Tempo link: Songboard and any other app with Ableton Link on the same network (Live,
// another Songboard, a drum machine) share one tempo and one beat.
//
// Who owns what:
//   * TEMPO goes through the project tempo parameter (masterBpm), on the message thread
//     (MainPluginProcessor::serviceTempoLink). It is an ordinary captured move.
//   * PHASE is followed on the audio thread. follow() compares the project clock with the
//     shared beat and answers with at most one Move, which the processor applies to
//     TransportSync and writes to the event stream (clockPosition, clockShift). A replay
//     applies those events and never needs Link.
//   * With nobody else there, the project clock is the one that counts: Link is told where
//     it is, so an app that joins later lands on it.
//
// No JUCE here: asio must see the system's network headers first on Windows.
// Built without Link (STEMDECK_HAS_LINK=0: no third_party/link, or a phone build) every
// call is a no-op and available() is false.
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>

namespace stemdeck
{

// The decision, apart from the network so it can be checked with made-up clocks.
class LinkFollower
{
public:
    struct Move
    {
        enum class Kind { none, position, shift, tellLink };
        Kind   kind  = Kind::none;
        double beats = 0.0;      // position: where the clock goes. shift: how far to glide. tellLink: unused
        bool   fast  = false;    // shift: a big one, glide at 4% instead of 0.5%
    };

    void reset() noexcept { count = 0; first = sum = seconds = 0.0; }

    // One block. `beat` is the project clock at the block's start and `shared` the shared
    // beat at the moment that start is heard. `audible`: something is playing on the clock.
    Move step (double beat, double shared, double bpm, double blockSeconds, bool audible, bool gliding, bool alone) noexcept
    {
        // Music is never made to jump. While it plays only the beat is matched (at most half
        // a beat away); in silence the clock goes straight to the same beat of the bar.
        const double quantum = audible && ! alone ? 1.0 : kBar;
        if (gliding || quantum != lastQuantum) { lastQuantum = quantum; reset(); }
        if (gliding || ! std::isfinite (shared) || ! (bpm > 0.0)) return {};
        // Averaged over a quarter second: one late callback must not move the clock. Each
        // reading is taken near the first, so an error of half a beat does not flip sign.
        const double error = std::remainder (shared - beat, quantum);
        if (count == 0) first = error;
        sum += first + std::remainder (error - first, quantum);
        ++count;
        seconds += blockSeconds;
        if (seconds < kWindowSeconds) return {};
        const double mean = std::remainder (sum / count, quantum);
        reset();
        if (std::abs (mean) * 60.0 / bpm < kDeadbandSeconds) return {};
        Move m;
        m.kind  = alone ? Move::Kind::tellLink : audible ? Move::Kind::shift : Move::Kind::position;
        m.beats = m.kind == Move::Kind::position ? beat + mean : mean;
        m.fast  = std::abs (mean) > kBigShiftBeats;
        return m;
    }

    static constexpr double kBar = 4.0, kWindowSeconds = 0.25, kDeadbandSeconds = 0.0015, kBigShiftBeats = 0.05;

private:
    double first = 0.0, sum = 0.0, seconds = 0.0, lastQuantum = kBar;
    int count = 0;
};

// When a block really started, from when its callback ran. A callback can be late (by a
// millisecond, or by hundreds when the Mac stalls, with the next ones hurrying to catch
// up), never early: so the earliest of the last two seconds, counted in samples, is the
// true one. Link's own HostTimeFilter fits a line through all of them, and one 375 ms
// stall put it 320 ms off and still 30 ms off four seconds later.
// If the sound card really lost time, the new place is taken once the window has passed.
class BlockClock
{
public:
    void reset() noexcept { samples = 0.0; count = 0; }
    // Microseconds, on the clock `ranAt` is on. One call per block.
    double start (double ranAt, int frames, double sampleRate) noexcept
    {
        const double at = samples / sampleRate * 1.0e6, offset = ranAt - at;
        const auto slot = (long long) (at / kSlotMicros);
        if (count == 0 || slot != newest)
        {
            newest = slot;
            earliest[(std::size_t) (count++ % kSlots)] = offset;
        }
        else if (auto& e = earliest[(std::size_t) ((count - 1) % kSlots)]; offset < e) e = offset;
        double least = offset;
        for (int i = 0; i < kSlots && i < count; ++i) least = earliest[(std::size_t) i] < least ? earliest[(std::size_t) i] : least;
        samples += frames;
        return at + least;
    }

private:
    static constexpr int kSlots = 8;
    static constexpr double kSlotMicros = 250000.0;
    std::array<double, kSlots> earliest {};
    double samples = 0.0;
    long long newest = 0;
    int count = 0;
};

class TempoLink
{
public:
    TempoLink();
    ~TempoLink();
    TempoLink (const TempoLink&) = delete;
    TempoLink& operator= (const TempoLink&) = delete;

    static bool available() noexcept;

    // Message thread. Turning it on starts looking for other apps on the local network;
    // nothing touches the network before that.
    void setEnabled (bool shouldBeOn, double bpm);
    double tempo() const;
    void setTempo (double bpm);

    // Any thread.
    bool isEnabled() const noexcept { return on.load (std::memory_order_acquire); }
    int peers() const noexcept;

    // Audio thread, once per block while enabled. `delaySamples`: from this block's start
    // to the moment it is heard (the app's own delay plus the sound card's).
    LinkFollower::Move follow (double beat, double bpm, int frames, double sampleRate,
                               double delaySamples, bool audible, bool gliding) noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl;               // message thread
    std::atomic<Impl*> live { nullptr };      // the audio thread's view; set once, freed with this
    std::atomic<bool> on { false };
    std::atomic<std::uint32_t> epoch { 0 };   // a new one each time it is turned on
};

} // namespace stemdeck
