#pragma once
#include "BeatSyncEngine.h"
#include <algorithm>
#include <cmath>
#include <vector>

namespace stemdeck
{
// Where each beat of a song falls and which beat of the bar it is, as the song is PLAYED:
// with the sync mode, the grid shift and the downbeat of the moment. "Line up" moves a
// channel by it and the board's "Bars are 2 beats apart" is read from it. They used to
// count separately, one from the detected downbeat and one from the song's first beat, so
// the message could stay after a correct line-up.
struct DeckBarGrid
{
    std::vector<double> seconds;   // ascending
    std::vector<double> count;     // beats from a downbeat; a whole multiple of meter opens a bar
    int meter = 4;
    // The channel's sync plays at one speed because the song's beat wanders too much to
    // follow (BeatSyncEngine::FollowReport::uneven): set by getDeckBarGrid. The count
    // above is still what plays; the music's beat just does not stay on it.
    bool unsteady = false;

    bool valid() const noexcept { return seconds.size() >= 2; }

    // The beat at a time and back. Past either end they go on at the last beat's speed.
    double countAt (double t) const noexcept { return through (seconds, count, t); }
    double secondsAt (double beat) const noexcept { return through (count, seconds, beat); }

    static DeckBarGrid make (const BeatSyncEngine::TrackBeatGrid& grid, int beatsPerBar, double rate, double sourceLength)
    {
        DeckBarGrid out;
        out.meter = juce::jlimit (1, 12, beatsPerBar);
        const double beat = rate * 60.0 / (double) juce::jmax (1.0f, grid.effectiveSourceBpm());
        if (! (rate > 1.0 && sourceLength > beat)) return out;
        std::vector<double> beats;
        for (const auto& m : grid.warpMarkers)
            if (! m.transientAnchor) beats.push_back (m.sourceSample);
        std::sort (beats.begin(), beats.end());
        beats.erase (std::unique (beats.begin(), beats.end(), [] (double a, double b) { return b - a < 1.0; }), beats.end());

        const double shift = grid.manualGridCorrectionBeats, step = BeatSyncEngine::interpretationFactor (grid.interpretation);
        const bool downbeatSet = std::abs (grid.downbeatPositionBeats) > 1.0e-6, line = grid.playsLine() && grid.followBeat.size() >= 2;
        if (downbeatSet || grid.playsLine() || beats.size() < 2)
        {
            // Played on the project's beats, so those are the beats. A downbeat set by hand
            // or imported is one of them; the beat-following line has its own phase (the
            // downbeat alone can sit tens of ms off it). Strict at one speed (the song's
            // beats were not followed) is a straight line: counting its analysed beats
            // instead showed a song that wanders (FMAK 121213) drifting 100 ms and jumping
            // 2 beats while the sound kept time with the line (2026-12-18).
            double origin = downbeatSet ? -grid.downbeatPositionBeats
                                        : BeatSyncEngine::projectBeatForSourceSample (grid, grid.detectedDownbeatSample, beat, sourceLength);
            if (! downbeatSet && line && std::abs (step - std::round (step)) < 1.0e-6)
                origin = grid.followBeat.front() + std::round (origin - grid.followBeat.front());
            else if (! downbeatSet && grid.playsLine())
                // The phase Strict lands on: the 16 beats around the downbeat (landingPhase).
                origin += std::remainder (-BeatSyncEngine::landingPhase (grid, rate, sourceLength, 0.0, grid.detectedDownbeatSample) - origin, 1.0);
            origin += shift;
            // Only where beats were found: counting on past them would be a guess.
            const double from = beats.size() < 2 ? 0.0 : juce::jmax (0.0, beats.front() + (juce::jmin (0.0, shift) - 0.5) * beat),
                         to = beats.size() < 2 ? sourceLength - 1.0 : juce::jmin (sourceLength - 1.0, beats.back() + (juce::jmax (0.0, shift) + 0.5) * beat);
            const double first = BeatSyncEngine::projectBeatForSourceSample (grid, from, beat, sourceLength) - origin,
                         last = BeatSyncEngine::projectBeatForSourceSample (grid, to, beat, sourceLength) - origin;
            for (double n = std::ceil (first - 1.0e-6); n <= last + 1.0e-6; n += 1.0)
                out.add (BeatSyncEngine::playedSourceSample (grid, origin + n, beat, sourceLength) / rate, n);
        }
        else
        {
            // Played at one speed, or beat by beat: count the analysed beats themselves. A
            // gap of two beats is two (the model drops to half time in breakdowns). Small
            // differences add up for a while, so a stretch on the off-beat does not add one.
            std::vector<double> count { 0.0 };
            double carry = 0.0;
            for (size_t i = 1; i < beats.size(); ++i)
            {
                const double gap = carry + (beats[i] - beats[i - 1]) / (beat * step), whole = juce::jmax (1.0, std::round (gap));
                count.push_back (count.back() + whole * step);
                carry = 0.95 * (gap - whole);
            }
            size_t down = 0;
            for (size_t i = 1; i < beats.size(); ++i)
                if (std::abs (beats[i] - grid.detectedDownbeatSample) < std::abs (beats[down] - grid.detectedDownbeatSample)) down = i;
            const double origin = count[down];
            for (size_t i = 0; i < beats.size(); ++i)
            {
                // One beat can sit 70 ms off its neighbours, and a song played at one speed
                // does not follow it: the beat is where the 16 around it say. Anchor does
                // go through every beat.
                const double at = grid.syncMode == BeatSyncEngine::SyncMode::anchor ? beats[i] : fitted (count, beats, (int) i);
                out.add ((at + shift * beat) / rate, count[i] - origin);
            }
        }
        if (! out.valid()) return {};
        const double bars = std::ceil (out.count.front() / out.meter - 1.0e-6) * out.meter;   // the first whole bar starts at 0
        for (auto& n : out.count) n -= bars;
        return out;
    }

private:
    void add (double t, double n)
    {
        if (! seconds.empty() && t <= seconds.back()) return;
        seconds.push_back (t); count.push_back (n);
    }

    static double through (const std::vector<double>& from, const std::vector<double>& to, double v) noexcept
    {
        if (from.size() < 2) return 0.0;
        const auto i = (size_t) juce::jlimit<std::ptrdiff_t> (1, (std::ptrdiff_t) from.size() - 1,
                                                              std::upper_bound (from.begin(), from.end(), v) - from.begin());
        return to[i - 1] + (v - from[i - 1]) * (to[i] - to[i - 1]) / (from[i] - from[i - 1]);
    }

    static double fitted (const std::vector<double>& count, const std::vector<double>& at, int i) noexcept
    {
        double n = 0.0, x = 0.0, y = 0.0, xx = 0.0, xy = 0.0;
        for (int k = juce::jmax (0, i - 8); k <= juce::jmin ((int) at.size() - 1, i + 8); ++k)
        {
            const double d = count[(size_t) k] - count[(size_t) i], v = at[(size_t) k] - at[(size_t) i];
            const double w = 0.5 + 0.5 * std::cos (juce::MathConstants<double>::pi * (k - i) / 9.0);
            n += w; x += w * d; xx += w * d * d; y += w * v; xy += w * d * v;
        }
        const double spread = n * xx - x * x;
        return at[(size_t) i] + (spread > 1.0e-9 ? (y * xx - x * xy) / spread : 0.0);
    }
};
}
