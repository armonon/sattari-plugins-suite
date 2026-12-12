#pragma once

// =============================================================================
//  TempoTimeMap — performed time -> re-exported time, for tempo re-export.
// -----------------------------------------------------------------------------
//  A take records its master tempo as steps: (time in seconds, bpm), one per
//  captured `master_bpm` change. Re-exporting at a constant `targetBpm` means a
//  beat that took 60/bpm(t) seconds must now take 60/targetBpm, so
//
//      d(out)/d(in) = bpm(in) / targetBpm      =>   out(t) = integral of that.
//
//  The integral is exact for step changes: a phase-continuous take whose tempo
//  moves maps every beat onto the target grid (StemDeckTempoExportJob checks a
//  124 -> 126 take exported at 128).
//
//  Caveat that belongs to the material, not the maths: this assumes the audio
//  followed the master tempo, which is true for synced channels. A channel that
//  was NOT synced keeps its own tempo during the performance and gets the same
//  time warp as everything else, so it re-times proportionally, not onto a grid.
// =============================================================================

#include <algorithm>
#include <cmath>
#include <utility>
#include <vector>

namespace stemdeck::offline
{

class TempoTimeMap
{
public:
    TempoTimeMap() = default;

    // `steps` need not be sorted; non-finite or out-of-range points are dropped.
    // An empty curve, or a non-positive target, gives the identity map.
    TempoTimeMap (std::vector<std::pair<double, double>> steps, double targetBpm)
    {
        if (! (targetBpm > 0.0) || ! std::isfinite (targetBpm)) return;
        steps.erase (std::remove_if (steps.begin(), steps.end(), [] (const auto& s)
                     { return ! std::isfinite (s.first) || ! std::isfinite (s.second)
                              || s.second < 20.0 || s.second > 400.0; }),
                     steps.end());
        if (steps.empty()) return;
        std::stable_sort (steps.begin(), steps.end(),
                          [] (const auto& a, const auto& b) { return a.first < b.first; });

        // Keep the LAST value logged at any instant, and drop repeats that do not
        // change the tempo (sliders log many identical values).
        for (const auto& s : steps)
        {
            const double t = std::max (0.0, s.first);
            if (! segments.empty() && std::abs (segments.back().start - t) < 1.0e-9)
                segments.back().slope = s.second / targetBpm;
            else if (segments.empty() || std::abs (segments.back().slope - s.second / targetBpm) > 1.0e-12)
                segments.push_back ({ t, s.second / targetBpm, 0.0 });
        }
        // The first logged tempo also covers the time before it.
        segments.front().start = 0.0;
        for (size_t i = 1; i < segments.size(); ++i)
            segments[i].outAtStart = segments[i - 1].outAtStart
                                   + (segments[i].start - segments[i - 1].start) * segments[i - 1].slope;
    }

    bool isIdentity() const noexcept
    {
        return segments.empty() || (segments.size() == 1 && std::abs (segments[0].slope - 1.0) < 1.0e-12);
    }

    // Performed seconds -> exported seconds. Negative input extrapolates the first slope.
    double map (double t) const noexcept
    {
        if (segments.empty()) return t;
        if (t <= 0.0) return t * segments.front().slope;
        auto it = std::upper_bound (segments.begin(), segments.end(), t,
                                    [] (double v, const Segment& s) { return v < s.start; });
        const auto& s = *(it - 1);
        return s.outAtStart + (t - s.start) * s.slope;
    }

    // Times inside (from, to) where the slope changes: stretch key frames.
    std::vector<double> breakpointsIn (double from, double to) const
    {
        std::vector<double> out;
        for (const auto& s : segments)
            if (s.start > from && s.start < to) out.push_back (s.start);
        return out;
    }

    // Performed tempo at time 0 divided by target: the ratio MIDI beats follow.
    double initialSlope() const noexcept { return segments.empty() ? 1.0 : segments.front().slope; }

private:
    struct Segment { double start, slope, outAtStart; };
    std::vector<Segment> segments;
};

} // namespace stemdeck::offline
