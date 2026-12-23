// Always-on capture, slice 2: the dispatcher keeps moves made while no take runs.
//
//   * with rolling off, nothing changes and nothing is stored
//   * a rolling move is stamped like a take's move (the block that first heard it)
//   * a rolling move is applied at once, never latched: live feel is untouched
//   * a take in the middle is unaffected, and reading it afterwards stays stable while
//     rolling stores again
//   * a cut has the shape of a take: a state, then moves from sample 0, in order
//   * memory is bounded even when nobody services the dispatcher
//
// Generated events on a hand-driven clock. This checks the dispatcher alone: the
// processor does not feed keyframes or keep the clock running between takes yet.
#include "EventDispatcher.h"
#include <functional>
#include <iostream>
#include <thread>
#include <vector>

using namespace stemdeck::events;

namespace
{
int failures = 0;
void check (bool ok, const char* what)
{
    std::cout << (ok ? "  ok   " : "  FAIL ") << what << std::endl;
    if (! ok) ++failures;
}

constexpr int kBlock = 512;

// One audio block as the processor runs it: note which UI writes this block plays,
// mark it at the sounding clock (its start), then move the clocks on.
struct Audio
{
    Dispatcher& d;
    std::int64_t next = 0;
    explicit Audio (Dispatcher& dispatcher) : d (dispatcher) { d.setClockSamples (0); }
    // `inside` runs on the "audio thread" within the last block, after its clock is set,
    // which is where the processor dispatches host automation and its own moves.
    void block (int count = 1, const std::function<void()>& inside = {})
    {
        for (int i = 0; i < count; ++i)
        {
            Dispatcher::AudioBlockScope scope (&d);
            const auto heard = d.readBegin();
            d.markBlock (heard, true);
            d.beginBlock (next, kBlock);
            next += kBlock;
            if (inside && i == count - 1) inside();
        }
    }
};

Event param (int channel, double value)
{
    Event e;
    e.type = EventType::param;
    e.scope.channel = channel;
    e.param.id = (ParamId) 0;
    e.param.value = value;
    return e;
}
} // namespace

int main()
{
    std::cout << "Rolling capture in the dispatcher" << std::endl;

    {   // off: nothing stored
        int applied = 0;
        Dispatcher d ([&applied] (const Event&) { ++applied; });
        Audio audio (d);
        d.dispatch (param (0, 1.0));
        audio.block (4);
        d.service();
        check (applied == 1, "rolling off: the move is still applied");
        check (! d.cutRolling (48000).valid && d.rollingStoredEvents() == 0, "rolling off: nothing is stored");
    }

    {   // no keyframe: nothing to keep
        Dispatcher d ([] (const Event&) {});
        Audio audio (d);
        d.beginRolling (120 * 48000);
        d.dispatch (param (0, 1.0));
        audio.block (4);
        d.service();
        check (! d.cutRolling (48000).valid, "rolling without a keyframe gives no cut");
    }

    {   // stamps: a UI move sounds at the first block that heard it
        Dispatcher d ([] (const Event&) {});
        Audio audio (d);
        d.beginRolling (120 * 48000);
        audio.block (10);                                            // clock at 5120
        d.addRollingKeyframe (d.getSoundingSamples(), { param (7, 0.25), param (8, 0.5) });
        const auto keyAt = d.getSoundingSamples();
        audio.block (3);                                             // blocks starting 5120, 5632, 6144
        d.dispatch (param (0, 1.0));                                 // heard by the block starting 6656
        audio.block (2);
        d.dispatch (param (1, 2.0));                                 // heard by the block starting 7680
        audio.block (2);
        d.service();
        const auto cut = d.cutRolling (120 * 48000);
        check (cut.valid && cut.startSample == keyAt, "cut starts on the keyframe");
        check (cut.state.size() == 2 && cut.state[0].scope.channel == 7 && cut.state[1].param.value == 0.5,
               "cut carries the keyframe's state");
        check (cut.events.size() == 2, "both moves are in the cut");
        check (cut.events.size() == 2 && cut.events[0].atSample == 3 * kBlock && cut.events[1].atSample == 5 * kBlock,
               "each move is stamped at the block that first heard it, from the cut's start");
        check (cut.lengthSamples == d.getSoundingSamples() - keyAt, "cut runs up to now");
    }

    {   // audio-thread moves keep their block
        Dispatcher d ([] (const Event&) {});
        Audio audio (d);
        d.beginRolling (120 * 48000);
        d.addRollingKeyframe (0, {});
        audio.block (4, [&d] { d.dispatch (param (3, 9.0)); });      // inside the block that starts at 1536
        audio.block (1);
        d.service();
        const auto cut = d.cutRolling (120 * 48000);
        check (cut.events.size() == 1 && cut.events[0].atSample == 3 * kBlock, "a move from inside a block keeps that block's start");
    }

    {   // never latched while rolling; latched in a take
        int applied = 0, latchedApplied = 0;
        Dispatcher d ([&applied] (const Event&) { ++applied; });
        d.setBlockLatch ([] (const Event&, Dispatcher::LatchContext&) { return true; },
                         [&latchedApplied] (const Event&, const Dispatcher::LatchContext&) { ++latchedApplied; });
        Audio audio (d);
        d.beginRolling (120 * 48000);
        d.addRollingKeyframe (0, {});
        audio.block (2);                                             // audio is running
        d.dispatch (param (0, 1.0));
        check (applied == 1 && latchedApplied == 0, "rolling: a move is applied at once, not held for a block");
        d.beginCapture();
        audio.block (1);
        d.dispatch (param (0, 2.0));
        check (applied == 1, "in a take the same move waits for a block (unchanged)");
        d.endCapture();
    }

    {   // a take in the middle
        Dispatcher d ([] (const Event&) {});
        Audio audio (d);
        d.beginRolling (120 * 48000);
        d.addRollingKeyframe (0, {});
        d.dispatch (param (0, 1.0));
        audio.block (2);
        d.service();
        check (d.rollingStoredEvents() == 1, "a move before the take is held");

        d.beginCapture();
        d.setClockSamples (0);
        audio.next = 0;
        check (d.rollingStoredEvents() == 0 && ! d.cutRolling (48000).valid, "the take start empties the window (the clock restarts)");
        d.dispatch (param (1, 2.0));
        d.dispatch (param (1, 3.0));
        audio.block (2);
        d.endCapture();
        const auto take = d.takeRecorded();
        check (take.size() == 2, "the take holds its two moves");

        // Rolling again straight after, before the take has been written out.
        d.addRollingKeyframe (d.getSoundingSamples(), { param (1, 3.0) });
        for (int i = 0; i < 50; ++i) d.dispatch (param (2, (double) i));
        audio.block (2);
        d.service();
        const auto again = d.takeRecorded();
        bool same = again.size() == take.size();
        for (std::size_t i = 0; same && i < take.size(); ++i)
            same = again[i].seq == take[i].seq && again[i].atSample == take[i].atSample && again[i].param.value == take[i].param.value;
        check (same, "reading the take again is unchanged while rolling stores new moves");
        const auto cut = d.cutRolling (120 * 48000);
        check (cut.valid && cut.events.size() == 50 && cut.state.size() == 1, "rolling picked up again after the take");
        bool noneFromTake = true;
        for (const auto& e : cut.events) if (e.scope.channel == 1) noneFromTake = false;
        check (noneFromTake, "and holds none of the take's moves");
    }

    {   // order and rebasing with two producers
        Dispatcher d ([] (const Event&) {});
        Audio audio (d);
        d.beginRolling (120 * 48000);
        audio.block (100);
        d.addRollingKeyframe (d.getSoundingSamples(), {});
        const auto keyAt = d.getSoundingSamples();
        for (int i = 0; i < 200; ++i)
        {
            d.dispatch (param (0, (double) i));                      // UI
            audio.block (1, [&d, i] { d.dispatch (param (1, (double) i)); });   // audio thread
            if (i % 7 == 0) d.service();
        }
        const auto cut = d.cutRolling (120 * 48000);
        bool ordered = true, inRange = true;
        for (std::size_t i = 0; i < cut.events.size(); ++i)
        {
            if (i > 0 && cut.events[i] < cut.events[i - 1]) ordered = false;
            if (cut.events[i].atSample < 0 || cut.events[i].atSample > cut.lengthSamples) inRange = false;
        }
        check (cut.events.size() == 400, "all 400 moves from both threads are kept");
        check (ordered, "in (sample, seq) order");
        check (inRange && cut.startSample == keyAt, "and all inside the cut");
    }

    {   // horizon: old spans go, two minutes stay
        Dispatcher d ([] (const Event&) {});
        Audio audio (d);
        const std::int64_t rate = 48000;
        d.beginRolling (120 * rate);
        const int blocksPerSecond = (int) (rate / kBlock) + 1;
        for (int s = 0; s < 600; ++s)
        {
            if (s % 5 == 0) d.addRollingKeyframe (d.getSoundingSamples(), { param (0, (double) s) });
            d.dispatch (param (0, (double) s));
            audio.block (blocksPerSecond);
            d.service();
        }
        const auto available = d.rollingAvailableSamples();
        check (available >= 120 * rate && available <= 130 * rate, "ten minutes in, about two minutes are held");
        check (d.rollingStoredEvents() <= 140, "and old moves are forgotten");
        const auto cut = d.cutRolling (120 * rate);
        check (cut.valid && cut.lengthSamples >= 120 * rate && cut.lengthSamples <= 126 * rate, "a two-minute cut is two minutes (to the keyframe before)");
    }

    {   // bounded with no service() and no audio
        Dispatcher d ([] (const Event&) {});
        d.setClockSamples (0);
        d.beginRolling (120 * 48000, 20000);
        d.addRollingKeyframe (0, {});
        for (int i = 0; i < 200000; ++i)
        {
            if (i % 5000 == 0) { d.setClockSamples (i); d.addRollingKeyframe (i, {}); }
            d.dispatch (param (0, (double) i));
        }
        check (d.rollingStoredEvents() <= 20000 + 5000 + 8192 + 1, "200000 moves with nobody servicing stay under the cap");
    }

    {   // endRolling forgets
        Dispatcher d ([] (const Event&) {});
        Audio audio (d);
        d.beginRolling (120 * 48000);
        d.addRollingKeyframe (0, {});
        d.dispatch (param (0, 1.0));
        audio.block (2);
        d.endRolling();
        check (! d.isRolling() && d.rollingStoredEvents() == 0 && ! d.cutRolling (48000).valid, "endRolling stops and forgets");
    }

    std::cout << (failures == 0 ? "ROLLING_DISPATCH_OK" : "ROLLING_DISPATCH_FAILED") << std::endl;
    return failures == 0 ? 0 : 1;
}
