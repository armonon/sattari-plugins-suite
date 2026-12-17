#pragma once

// ─────────────────────────────────────────────────────────────────────────────
// BarGrid — where the bars and beats of a take fall, in take seconds.
//
// Built from the master clock the take was performed on: anchors of (time, beat in
// the bar, tempo) written whenever the clock stopped being predictable from the last
// anchor (a tempo move, a pause, the host jumping). Takes recorded before the clock
// was logged only know their tempo, so their bar 1 is put where the first channel
// starts; isEstimated() says so.
//
// Also the arithmetic a handover needs: sliding part of a performed curve without
// touching the rest of it. Pure: juce_core only, checked by tests/stemdeck_blocks.cpp.
// ─────────────────────────────────────────────────────────────────────────────

#include <juce_core/juce_core.h>
#include <algorithm>
#include <cmath>
#include <utility>
#include <vector>

namespace stemdeck::blocks
{

class BarGrid
{
public:
    static constexpr int kBeatsPerBar = 4;
    struct Anchor { double seconds = 0.0, beat = 0.0, bpm = 120.0; };   // beat counts from a bar line
    struct Line   { double seconds = 0.0; bool bar = false; };
    enum class Unit { none, beat, bar };

    BarGrid() { build ({ {} }, 600.0); }
    static BarGrid fromClock (std::vector<Anchor> anchors, double endSeconds)
    { BarGrid g; g.build (std::move (anchors), endSeconds); return g; }
    // Tempo only: the beat is counted from `firstBeat`.
    static BarGrid fromTempo (const std::vector<std::pair<double, float>>& steps, double firstBeat, double fallbackBpm, double endSeconds)
    {
        double bpm = sane (steps.empty() ? fallbackBpm : (double) steps.front().second);
        for (const auto& [t, v] : steps) if (t <= firstBeat + 1.0e-6) bpm = sane (v);
        std::vector<Anchor> anchors { { firstBeat, 0.0, bpm } };
        for (const auto& [t, v] : steps)
            if (t > firstBeat + 1.0e-6)
            {
                const auto& a = anchors.back();
                anchors.push_back ({ t, a.beat + (t - a.seconds) * a.bpm / 60.0, sane (v) });
            }
        auto g = fromClock (std::move (anchors), endSeconds);
        g.estimated = true;
        return g;
    }

    bool isEstimated() const noexcept { return estimated; }
    const std::vector<Line>& getLines() const noexcept { return lines; }
    // Positions count lines (or bar lines) from the first, with a fraction in between.
    double beatPosition (double t) const { return position (beats, t); }
    double barPosition (double t) const { return position (bars, t); }
    double timeAtBeat (double p) const { return time (beats, p); }
    double timeAtBar (double p) const { return time (bars, p); }        // 0 = the first bar line = "bar 1"
    double snap (double t, Unit u) const
    { return u == Unit::bar ? timeAtBar (std::round (barPosition (t))) : u == Unit::beat ? timeAtBeat (std::round (beatPosition (t))) : t; }
    // `t` moved by so many bars or beats, keeping its place inside the bar.
    double moved (double t, double count, Unit u) const
    { return u == Unit::beat ? timeAtBeat (beatPosition (t) + count) : timeAtBar (barPosition (t) + count); }
    double unitsBetween (double a, double b, Unit u) const
    { return u == Unit::beat ? beatPosition (b) - beatPosition (a) : barPosition (b) - barPosition (a); }

    // "Bar 49" on a bar line, "Bar 49, beat 3" elsewhere.
    juce::String name (double t) const
    {
        const double bar = barPosition (t);
        int whole = (int) std::floor (bar + 0.02);
        const double from = timeAtBar (whole);
        const int beat = juce::jlimit (0, kBeatsPerBar - 1, (int) std::floor (beatPosition (t) - beatPosition (from) + 0.08));
        if (whole < 0) return "Before bar 1";
        return "Bar " + juce::String (whole + 1) + (beat > 0 ? ", beat " + juce::String (beat + 1) : juce::String());
    }
    // "3 bars later", "1 bar 2 beats earlier", "0.34 s later", "where it was".
    juce::String distance (double from, double to) const
    {
        if (std::abs (to - from) < 0.0005) return "where it was";
        const juce::String way = to > from ? " later" : " earlier";
        const double b = std::abs (unitsBetween (from, to, Unit::beat)), n = std::round (b);
        if (n < 1.0 || std::abs (b - n) > 0.04) return juce::String (std::abs (to - from), 2) + " s" + way;
        const int whole = (int) n / kBeatsPerBar, rest = (int) n % kBeatsPerBar;
        juce::StringArray s;
        if (whole > 0) s.add (juce::String (whole) + (whole == 1 ? " bar" : " bars"));
        if (rest > 0)  s.add (juce::String (rest) + (rest == 1 ? " beat" : " beats"));
        return s.joinIntoString (" ") + way;
    }

private:
    static double sane (double bpm) { return bpm >= 20.0 && bpm <= 400.0 ? bpm : 120.0; }
    static double position (const std::vector<double>& v, double t)
    {
        const size_t n = v.size();
        size_t i = (size_t) (std::upper_bound (v.begin(), v.end(), t) - v.begin());
        i = i == 0 ? 0 : juce::jmin (i - 1, n - 2);
        return (double) i + (t - v[i]) / (v[i + 1] - v[i]);
    }
    static double time (const std::vector<double>& v, double p)
    {
        const size_t i = (size_t) juce::jlimit (0.0, (double) v.size() - 2.0, std::floor (p));
        return v[i] + (p - (double) i) * (v[i + 1] - v[i]);
    }
    void build (std::vector<Anchor> anchors, double end)
    {
        std::erase_if (anchors, [] (const Anchor& a) { return ! std::isfinite (a.seconds) || ! std::isfinite (a.beat) || a.seconds < 0.0; });
        if (anchors.empty()) anchors.push_back ({});
        std::stable_sort (anchors.begin(), anchors.end(), [] (const auto& a, const auto& b) { return a.seconds < b.seconds; });
        end = juce::jlimit (60.0, 48.0 * 3600.0, std::isfinite (end) ? end : 600.0);
        lines.clear(); beats.clear(); bars.clear();
        for (size_t i = 0; i < anchors.size(); ++i)
        {
            const auto& a = anchors[i];
            const double length = 60.0 / sane (a.bpm);
            // The beat stands still until something plays, so nothing is counted before the
            // first anchor. A line a hair before its anchor still counts.
            const double from = a.seconds - 0.01;
            const double to = i + 1 < anchors.size() ? anchors[i + 1].seconds - 0.01 : juce::jmax (end, a.seconds) + 8.0 * length;
            for (double k = std::ceil (a.beat + (from - a.seconds) / length - 1.0e-6);; k += 1.0)
            {
                const double t = a.seconds + (k - a.beat) * length;
                if (t >= to) break;
                // The clock jumped: the line it jumped away from would sit on top of this one.
                while (! lines.empty() && t - lines.back().seconds < 0.4 * length) lines.pop_back();
                const auto inBar = std::fmod (std::fmod (k, (double) kBeatsPerBar) + kBeatsPerBar, (double) kBeatsPerBar);
                lines.push_back ({ juce::jmax (0.0, t), inBar < 0.5 || inBar > kBeatsPerBar - 0.5 });
            }
        }
        for (const auto& l : lines) { beats.push_back (l.seconds); if (l.bar) bars.push_back (l.seconds); }
        while (beats.size() < 2) beats.push_back (beats.empty() ? 0.0 : beats.back() + 0.5);
        while (bars.size() < 2)  bars.push_back (bars.empty() ? 0.0 : bars.back() + 2.0);
    }
    std::vector<Line> lines;
    std::vector<double> beats, bars;
    bool estimated = false;
};

// ── Sliding part of a performed curve ───────────────────────────────────────
using TimedCurve = std::vector<std::pair<double, float>>;

inline float curveAt (const TimedCurve& c, double t)
{
    if (c.empty()) return 0.0f;
    if (t <= c.front().first) return c.front().second;
    if (t >= c.back().first) return c.back().second;
    const auto next = std::upper_bound (c.begin(), c.end(), t, [] (double s, const auto& p) { return s < p.first; });
    const auto& b = *next; const auto& a = *(next - 1);
    return a.second + (b.second - a.second) * (float) ((t - a.first) / juce::jmax (1.0e-9, b.first - a.first));
}

// Everything from `at` on happens `by` later (or earlier). The gap this opens is held;
// what an earlier move lands on is replaced.
inline TimedCurve slideAfter (const TimedCurve& c, double at, double by)
{
    if (c.empty() || std::abs (by) < 1.0e-9) return c;
    TimedCurve out;
    const double keep = juce::jmin (at, at + by);
    for (const auto& p : c) if (p.first < keep - (by < 0.0 ? 0.005 : 0.0)) out.push_back (p);
    if (by < 0.0) out.emplace_back (keep - 0.005, curveAt (c, keep - 0.005));
    else          out.emplace_back (at, curveAt (c, at));
    out.emplace_back (at + by, curveAt (c, at));
    for (const auto& p : c) if (p.first > at) out.emplace_back (p.first + by, p.second);
    return out;
}
// Everything up to `at` happens `by` later (or earlier); the rest stays.
inline TimedCurve slideBefore (const TimedCurve& c, double at, double by)
{
    if (c.empty() || std::abs (by) < 1.0e-9) return c;
    TimedCurve out;
    for (const auto& p : c) if (p.first < at) out.emplace_back (p.first + by, p.second);
    out.emplace_back (at + by, curveAt (c, at));
    const double keep = juce::jmax (at, at + by);
    if (by > 0.0) out.emplace_back (keep + 0.005, curveAt (c, keep + 0.005));
    else          out.emplace_back (at, curveAt (c, at));
    for (const auto& p : c) if (p.first > keep + (by > 0.0 ? 0.005 : 0.0)) out.push_back (p);
    return out;
}

} // namespace stemdeck::blocks
