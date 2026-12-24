// RollingIntentWindow contract. No JUCE: builds and runs in every configuration.
//
// What must hold for "keep the last two minutes" to be an honest take:
//   1. a cut starts on a keyframe, and its events are moved so that keyframe is sample 0
//   2. a cut never contains an event from before its keyframe
//   3. the window forgets by whole keyframe spans, and always keeps enough to cover the
//      horizon (so two minutes asked means at least two minutes held, once it has run
//      that long)
//   4. the event cap is a hard bound on memory
//   5. a restarted clock never mixes two clocks in one cut
#include "RollingIntentWindow.h"

#include <cstdint>
#include <cstdio>
#include <vector>

namespace
{
struct Ev { std::int64_t atSample = 0; int id = 0; };
struct State { int version = -1; };
using Window = stemdeck::capture::RollingIntentWindow<Ev, State>;

int failures = 0;
void check (bool ok, const char* what)
{
    if (! ok) { ++failures; std::printf ("FAIL: %s\n", what); }
}

constexpr std::int64_t rate = 48000;
constexpr std::int64_t sec = rate;

// A window with a keyframe every `everySeconds`, one event a second, run for `seconds`.
Window run (int seconds, int everySeconds, std::int64_t horizonSeconds, std::size_t cap = 1u << 20)
{
    Window w;
    w.configure (horizonSeconds * sec, cap);
    for (int s = 0; s < seconds; ++s)
    {
        if (s % everySeconds == 0) w.addKeyframe (s * sec, State { s });
        w.push (Ev { s * sec + 100, s });
        w.advanceTo ((s + 1) * sec);
    }
    return w;
}
} // namespace

int main()
{
    {   // nothing held yet
        Window w;
        w.configure (120 * sec, 1000);
        check (! w.cut (10 * sec, 5 * sec).valid, "empty window gives no cut");
        w.push (Ev { 5, 1 });
        check (w.droppedEvents() == 1 && w.storedEvents() == 0, "an event before any keyframe is counted, not stored");
    }

    {   // 1 and 2: starts on a keyframe, rebased, nothing earlier
        const auto w = run (300, 10, 120);
        const auto now = 300 * sec;
        const auto c = w.cut (now, 120 * sec);
        check (c.valid, "cut is valid after five minutes");
        check (c.startSample == 180 * sec, "cut starts on the keyframe at the wanted start");
        check (c.state.version == 180, "cut carries that keyframe's state");
        check (c.lengthSamples == 120 * sec, "cut is the length asked");
        check (c.events.size() == 120, "one event a second for 120 seconds");
        bool ordered = true, inRange = true;
        for (std::size_t i = 0; i < c.events.size(); ++i)
        {
            if (i > 0 && c.events[i].atSample < c.events[i - 1].atSample) ordered = false;
            if (c.events[i].atSample < 0 || c.events[i].atSample > c.lengthSamples) inRange = false;
        }
        check (ordered, "events stay in clock order");
        check (inRange, "every event falls inside the cut");
        check (! c.events.empty() && c.events.front().id == 180 && c.events.front().atSample == 100,
               "first event is the first after the keyframe, moved to the cut's clock");
    }

    {   // wanted start between keyframes: reach back to the one before, never forward
        const auto w = run (300, 10, 120);
        const auto c = w.cut (300 * sec, 115 * sec);
        check (c.startSample == 180 * sec && c.lengthSamples == 120 * sec,
               "a cut between keyframes starts on the earlier one (a little longer, never shorter)");
    }

    {   // 3: horizon always covered, and old spans go
        const auto w = run (3600, 10, 120);
        check (w.availableSamples (3600 * sec) >= 120 * sec, "an hour in, two minutes are still held");
        check (w.availableSamples (3600 * sec) <= 131 * sec, "and not much more than two minutes");
        check (w.storedKeyframes() <= 14, "old keyframes are forgotten");
        check (w.storedEvents() <= 140, "old events are forgotten");
    }

    {   // younger than asked: give what there is, say how long
        const auto w = run (30, 10, 120);
        const auto c = w.cut (30 * sec, 120 * sec);
        check (c.valid && c.startSample == 0 && c.lengthSamples == 30 * sec, "a young window gives its whole length");
        check (c.state.version == 0 && c.events.size() == 30, "with its first keyframe and all its events");
    }

    {   // 4: the cap is hard, and spans go whole
        Window w;
        w.configure (120 * sec, 500);
        for (int s = 0; s < 60; ++s)
        {
            if (s % 5 == 0) w.addKeyframe (s * sec, State { s });
            for (int k = 0; k < 40; ++k) w.push (Ev { s * sec + k, s });   // 200 events a span
        }
        check (w.storedEvents() <= 500 + 200, "event count stays near the cap (at most one span over while it fills)");
        const auto c = w.cut (60 * sec, 120 * sec);
        check (c.valid && c.state.version == (int) (c.startSample / sec), "a cut under the cap still starts on a real keyframe");
        check (c.startSample % (5 * sec) == 0, "and on a span boundary");
        bool none = true;
        for (const auto& e : c.events) if (e.atSample < 0) none = false;
        check (none, "no event from before the kept keyframe");
    }

    {   // a late stamp, resolved to before the newest keyframe, lands in its own span
        Window w;
        w.configure (120 * sec, 1000);
        w.addKeyframe (0, State { 0 });
        w.push (Ev { 100, 1 });
        w.addKeyframe (10 * sec, State { 10 });
        w.push (Ev { 10 * sec + 5, 3 });
        w.push (Ev { 9 * sec, 2 });   // late
        const auto all = w.cut (20 * sec, 20 * sec);
        check (all.events.size() == 3 && all.events[0].id == 1 && all.events[1].id == 2 && all.events[2].id == 3,
               "a late event is placed in clock order");
        const auto recent = w.cut (20 * sec, 10 * sec);
        check (recent.startSample == 10 * sec && recent.events.size() == 1 && recent.events[0].id == 3,
               "and is not replayed after a keyframe that already includes it");
    }

    {   // events stamped past the cut point are left for the next cut
        Window w;
        w.configure (120 * sec, 1000);
        w.addKeyframe (0, State { 0 });
        w.push (Ev { 1 * sec, 1 });
        w.push (Ev { 3 * sec, 2 });
        const auto c = w.cut (2 * sec, 2 * sec);
        check (c.events.size() == 1 && c.events[0].id == 1, "an event after the cut point is not in the cut");
    }

    {   // 5: clock restart
        Window w;
        w.configure (120 * sec, 1000);
        w.addKeyframe (500 * sec, State { 1 });
        w.push (Ev { 501 * sec, 1 });
        w.addKeyframe (0, State { 2 });   // device restarted: clock back to 0
        w.push (Ev { 1 * sec, 2 });
        const auto c = w.cut (5 * sec, 120 * sec);
        check (w.clockWasReset(), "a clock restart is reported");
        check (c.valid && c.state.version == 2 && c.events.size() == 1 && c.events[0].id == 2,
               "after a restart a cut holds only the new clock");
        check (c.lengthSamples == 5 * sec, "and is as long as the new clock has run");
    }

    {   // equal samples keep arrival order (seq order from the dispatcher)
        Window w;
        w.configure (120 * sec, 1000);
        w.addKeyframe (0, State { 0 });
        for (int i = 0; i < 5; ++i) w.push (Ev { 777, i });
        const auto c = w.cut (sec, sec);
        bool same = c.events.size() == 5;
        for (std::size_t i = 0; same && i < 5; ++i) same = c.events[i].id == (int) i;
        check (same, "events on one sample keep the order they arrived in");
    }

    if (failures == 0) std::printf ("ROLLING_INTENT_OK\n");
    return failures == 0 ? 0 : 1;
}
