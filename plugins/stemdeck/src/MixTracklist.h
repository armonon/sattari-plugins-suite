#pragma once

// ─────────────────────────────────────────────────────────────────────────────
// MixTracklist — which track leads the mix, and when the next one takes over.
//
// Worked out from the arrangement as it is now (edits included), not from when a
// track was loaded: a track loaded ten minutes early, or whose handover was dragged
// later, is listed where it is heard taking over. At every moment each track has a
// share of the mix (its blocks' levels and fades; four stems make one track). The
// handover is the moment the next track's share passes the current one's and stays
// ahead for kHoldSeconds, so a short tease is not a handover.
//
// Pure logic, checked by tests/stemdeck_export.cpp.
// ─────────────────────────────────────────────────────────────────────────────

#include <juce_core/juce_core.h>
#include <algorithm>
#include <cmath>
#include <map>
#include <utility>
#include <vector>

namespace stemdeck::session
{
struct TrackEntry
{
    double seconds = 0.0;              // when it takes over, in the exported file
    juce::String title, artist;        // artist may be empty
    double heardFrom = 0.0;            // first moment it is in the mix
};

// One block of one track. `level` is in timeline seconds, linear; empty = full.
struct HeardBlock
{
    juce::String track;                // the file name, without extension
    double start = 0.0, end = 0.0, fadeIn = 0.0, fadeOut = 0.0;
    float weight = 1.0f;               // a whole track 1, one stem of it 0.25, times its gain
    std::vector<std::pair<double, float>> level;
};

struct MixTracklist
{
    static constexpr double kHoldSeconds = 4.0, kStep = 0.05;

    std::vector<TrackEntry> entries;   // in order, one per handover
    juce::StringArray alsoHeard;       // in the mix for a while but never leading it

    static float shareAt (const HeardBlock& b, double t)
    {
        if (t < b.start || t >= b.end) return 0.0f;
        double v = b.weight;
        if (! b.level.empty())
        {
            const auto next = std::upper_bound (b.level.begin(), b.level.end(), t, [] (double x, const auto& p) { return x < p.first; });
            if (next == b.level.begin()) v *= next->second;
            else if (next == b.level.end()) v *= b.level.back().second;
            else
            {
                const auto& a = *(next - 1);
                v *= a.second + (next->second - a.second) * (t - a.first) / juce::jmax (1.0e-9, next->first - a.first);
            }
        }
        if (b.fadeIn > 0.0)  v *= juce::jlimit (0.0, 1.0, (t - b.start) / b.fadeIn);
        if (b.fadeOut > 0.0) v *= juce::jlimit (0.0, 1.0, (b.end - t) / b.fadeOut);
        return (float) v;
    }

    // "Artist - Title" is how DJ files are named. No dash: the whole name is the title.
    static TrackEntry named (const juce::String& fileName)
    {
        TrackEntry e;
        const auto name = fileName.replaceCharacter ('_', ' ').trim();
        const int dash = name.indexOf (" - ");
        if (dash > 0) { e.artist = name.substring (0, dash).trim(); e.title = name.substring (dash + 3).trim(); }
        if (e.title.isEmpty()) { e.title = name; e.artist.clear(); }
        return e;
    }

    static MixTracklist from (std::vector<HeardBlock> blocks)
    {
        MixTracklist out;
        blocks.erase (std::remove_if (blocks.begin(), blocks.end(), [] (const auto& b) { return b.track.isEmpty() || b.end <= b.start; }), blocks.end());
        if (blocks.empty()) return out;
        std::sort (blocks.begin(), blocks.end(), [] (const auto& a, const auto& b) { return a.start < b.start; });

        std::vector<juce::String> names;
        std::vector<std::vector<const HeardBlock*>> of;
        double end = 0.0;
        for (const auto& b : blocks)
        {
            const auto at = std::find (names.begin(), names.end(), b.track);
            const auto i = (size_t) (at - names.begin());
            if (at == names.end()) { names.push_back (b.track); of.emplace_back(); }
            of[i].push_back (&b);
            end = juce::jmax (end, b.end);
        }
        auto share = [&] (int track, double t) { float s = 0.0f; for (const auto* b : of[(size_t) track]) s += shareAt (*b, t); return s; };
        constexpr float heard = 0.02f;

        std::vector<double> first (names.size(), -1.0), time (names.size(), 0.0);
        std::vector<bool> led (names.size(), false);
        int leader = -1, rival = -1;
        double since = 0.0;
        auto takeOver = [&] (int track, double t)
        {
            auto e = named (names[(size_t) track]);
            e.seconds = t; e.heardFrom = first[(size_t) track];
            out.entries.push_back (std::move (e));
            leader = track; rival = -1; led[(size_t) track] = true;
        };
        for (int i = 0; i * kStep < end; ++i)
        {
            const double t = i * kStep;
            int best = -1; float top = heard, now = 0.0f;
            for (int n = 0; n < (int) names.size(); ++n)
            {
                const float s = share (n, t);
                if (s > heard) { time[(size_t) n] += kStep; if (first[(size_t) n] < 0.0) first[(size_t) n] = t; }
                if (n == leader) now = s;
                else if (s > top) { top = s; best = n; }
            }
            if (leader < 0) { if (best >= 0) takeOver (best, t); continue; }
            if (best < 0 || top <= now * 1.001f) { rival = -1; continue; }
            if (best != rival)
            {
                // Find the crossing inside this step.
                double a = juce::jmax (0.0, t - kStep), b = t;
                for (int k = 0; k < 10; ++k) { const double m = 0.5 * (a + b); (share (best, m) > juce::jmax (heard, share (leader, m) * 1.001f) ? b : a) = m; }
                rival = best; since = b;
            }
            if (t - since >= kHoldSeconds || t + kStep >= end) takeOver (best, since);
        }
        for (size_t n = 0; n < names.size(); ++n)
            if (! led[n] && time[n] >= kHoldSeconds)
            {
                const auto e = named (names[n]);
                out.alsoHeard.add (e.artist.isEmpty() ? e.title : e.artist + " - " + e.title);
            }
        return out;
    }
};
} // namespace stemdeck::session
