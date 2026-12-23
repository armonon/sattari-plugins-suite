#pragma once
// RollingIntentWindow: the last few minutes of performed moves, kept while no take is
// running, so "keep the last two minutes" can become an ordinary editable take.
//
// A take today starts from a known state: beginMasterRecording() writes every channel's
// state at sample 0 and the events follow. A window cut out of the middle of a
// performance has no such start, so the window stores KEYFRAMES: a full copy of the
// state, taken every few seconds. A cut always begins on a keyframe, and the events
// after it are moved so the keyframe sits at sample 0. That is exactly the shape a take
// has, so everything downstream (ArrangementBuilder, the intent stream writer, replay)
// reads it unchanged.
//
// Memory is bounded twice: by time (horizon) and by event count (maxEvents). When either
// limit is passed the oldest whole keyframe span goes, never part of one, because events
// without the keyframe before them cannot be replayed.
//
// No JUCE, no locks. The owner (EventDispatcher, on the message thread, under its
// recordMutex) serialises access. Event needs a public integer member `atSample`.
#include <cstddef>
#include <cstdint>
#include <deque>
#include <utility>
#include <vector>

namespace stemdeck::capture
{

template <typename Event, typename Keyframe>
class RollingIntentWindow
{
public:
    struct Cut
    {
        bool valid = false;               // false: nothing to keep yet
        std::int64_t startSample = 0;     // on the live clock: where sample 0 of the cut was
        std::int64_t lengthSamples = 0;   // may be shorter than asked if less was held
        Keyframe state {};                // the state at sample 0 of the cut
        std::vector<Event> events;        // atSample moved so the cut starts at 0
    };

    // horizonSamples: how far back a cut may reach. maxEvents: hard cap on stored events.
    void configure (std::int64_t horizonSamples, std::size_t maxEventCount)
    {
        horizon = horizonSamples > 0 ? horizonSamples : 0;
        maxEvents = maxEventCount > 0 ? maxEventCount : 1;
        trim (newestSample);
    }

    void clear()
    {
        spans.clear();
        eventCount = 0;
        newestSample = 0;
        droppedBeforeFirstKeyframe = 0;
        clockReset = false;
    }

    // A full copy of the state at `atSample`. The first one opens the window.
    // A keyframe earlier than the newest one means the clock restarted (device change,
    // sample-rate change): the old spans describe another clock and are dropped.
    void addKeyframe (std::int64_t atSample, Keyframe state)
    {
        if (! spans.empty() && atSample < spans.back().atSample)
        {
            spans.clear();
            eventCount = 0;
            clockReset = true;
        }
        if (! spans.empty() && atSample == spans.back().atSample && spans.back().events.empty())
        {
            spans.back().state = std::move (state);   // same instant: the newer copy wins
        }
        else
        {
            spans.push_back ({ atSample, std::move (state), {} });
        }
        if (atSample > newestSample || spans.size() == 1) newestSample = atSample;
        trim (newestSample);
    }

    // Events arrive in clock order from the dispatcher. One that is earlier than the
    // newest keyframe (a late UI stamp resolved backwards) goes into the span it
    // belongs to, so a cut never replays a move before the state that includes it.
    void push (const Event& e)
    {
        if (spans.empty()) { ++droppedBeforeFirstKeyframe; return; }
        const auto at = (std::int64_t) e.atSample;
        auto index = spans.size() - 1;
        while (index > 0 && at < spans[index].atSample) --index;
        if (at < spans[index].atSample) { ++droppedBeforeFirstKeyframe; return; }   // before the oldest span
        auto& list = spans[index].events;
        auto pos = list.end();
        while (pos != list.begin() && (std::int64_t) (pos - 1)->atSample > at) --pos;   // stable: equal samples keep arrival order
        list.insert (pos, e);
        ++eventCount;
        if (at > newestSample) newestSample = at;
        trim (newestSample);
    }

    // The clock moved on with no event (silence, or nothing touched). Call it from the
    // same place keyframes are taken so old spans still age out.
    void advanceTo (std::int64_t nowSample)
    {
        if (nowSample > newestSample) newestSample = nowSample;
        trim (newestSample);
    }

    // The last `wantSamples` ending at `nowSample`. Starts on the newest keyframe at or
    // before the wanted start; if the window is younger than that, on its oldest one.
    Cut cut (std::int64_t nowSample, std::int64_t wantSamples) const
    {
        Cut out;
        if (spans.empty() || wantSamples <= 0 || nowSample <= spans.front().atSample) return out;
        const auto wantedStart = nowSample - wantSamples;
        std::size_t first = 0;
        for (std::size_t i = 0; i < spans.size(); ++i)
            if (spans[i].atSample <= wantedStart) first = i; else break;
        out.valid = true;
        out.startSample = spans[first].atSample;
        out.lengthSamples = nowSample - out.startSample;
        out.state = spans[first].state;
        std::size_t total = 0;
        for (auto i = first; i < spans.size(); ++i) total += spans[i].events.size();
        out.events.reserve (total);
        for (auto i = first; i < spans.size(); ++i)
            for (const auto& e : spans[i].events)
            {
                if ((std::int64_t) e.atSample > nowSample) continue;   // stamped after the cut point
                out.events.push_back (e);
                out.events.back().atSample = static_cast<decltype (e.atSample)> ((std::int64_t) e.atSample - out.startSample);
            }
        return out;
    }

    // How much a cut made now could hold, in samples.
    std::int64_t availableSamples (std::int64_t nowSample) const
    {
        return spans.empty() || nowSample <= spans.front().atSample ? 0 : nowSample - spans.front().atSample;
    }

    std::size_t storedEvents() const noexcept { return eventCount; }
    std::size_t storedKeyframes() const noexcept { return spans.size(); }
    std::size_t droppedEvents() const noexcept { return droppedBeforeFirstKeyframe; }
    bool clockWasReset() const noexcept { return clockReset; }

private:
    struct Span
    {
        std::int64_t atSample = 0;
        Keyframe state {};
        std::vector<Event> events;
    };

    // Drops whole spans from the front while the NEXT span still covers the horizon, or
    // while the event cap is passed. Always leaves the newest span.
    void trim (std::int64_t nowSample)
    {
        while (spans.size() > 1)
        {
            const bool nextCoversHorizon = spans[1].atSample <= nowSample - horizon;
            const bool overCap = eventCount > maxEvents;
            if (! nextCoversHorizon && ! overCap) break;
            eventCount -= spans.front().events.size();
            spans.pop_front();
        }
    }

    std::deque<Span> spans;
    std::int64_t horizon = 0;
    std::size_t maxEvents = 1 << 20;
    std::size_t eventCount = 0;
    std::int64_t newestSample = 0;
    std::size_t droppedBeforeFirstKeyframe = 0;
    bool clockReset = false;
};

} // namespace stemdeck::capture
