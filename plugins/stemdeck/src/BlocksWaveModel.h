#pragma once

// The rules behind the zoomed waveform and the section markers: what a song looks like
// in detail, where its sections probably start, where a tap on one lands, and how a
// position that arrives once per audio block becomes one that moves every frame.
// No Components and no processor, so tests/stemdeck_blocks.cpp can check all of it.
#include "BlocksModel.h"
#include "StructureAnalysis.h"

namespace stemdeck::blocks
{

// A whole song, small enough to keep and fine enough to line two kicks up by eye.
struct WaveDetail
{
    juce::String path;                                        // the song this belongs to
    double binsPerSecond = 400.0, seconds = 0.0;
    std::vector<float> mix;                                   // peak, 0..1
    std::array<std::vector<float>, kNumStems> stems;          // display order; empty until separated
    std::vector<float> power;                                 // mean square, for the sections
    bool hasStems() const noexcept { return ! stems[0].empty() || ! stems[1].empty() || ! stems[2].empty() || ! stems[3].empty(); }

    // About 2 MB for a five-minute song with stems. Very long files get a coarser picture.
    static double resolutionFor (double songSeconds) noexcept { return songSeconds > 1200.0 ? 100.0 : 400.0; }
    static float peakBetween (const std::vector<float>& bins, double from, double to) noexcept
    {
        const int n = (int) bins.size(), a = juce::jmax (0, (int) from), b = juce::jmin (n, juce::jmax (a + 1, (int) std::ceil (to)));
        float p = 0.0f;
        for (int i = a; i < b; ++i) p = juce::jmax (p, bins[(size_t) i]);
        return p;
    }
    static std::vector<float> reduce (const std::vector<float>& bins, int count)
    {
        std::vector<float> out ((size_t) juce::jmax (1, count), 0.0f);
        const double step = (double) bins.size() / (double) out.size();
        if (! bins.empty())
            for (size_t i = 0; i < out.size(); ++i) out[i] = peakBetween (bins, (double) i * step, (double) (i + 1) * step);
        return out;
    }
};

// ── Sections ────────────────────────────────────────────────────────────────
// Always a guess: they come from loudness per bar (StructureAnalysis.h), nothing else.
struct SongSection { double start = 0.0, end = 0.0; juce::String name; float energy = 0.0f; };

inline std::vector<SongSection> songSections (const std::vector<float>& power, double binsPerSecond,
                                              const BeatGrid& grid, double songSeconds, int smallestBars = 4)
{
    const int beats = (int) grid.seconds.size();
    if (power.empty() || binsPerSecond <= 0.0 || beats < 2 || grid.meter < 1) return {};
    std::vector<double> bars;                                 // the downbeats the sound uses
    for (int i = grid.firstDownbeat % grid.meter; i < beats; i += grid.meter) bars.push_back (grid.seconds[(size_t) i]);
    if ((int) bars.size() < 2 * smallestBars) return {};

    // A pickup belongs to the first bar. Where the beats stop well before the song does,
    // so do the sections: nothing is known about the rest.
    const double bar = bars.back() - bars[bars.size() - 2];
    const bool whole = songSeconds - bars.back() < 2.0 * bar;
    const double last = whole ? songSeconds : bars.back() + bar;
    auto edge = [&] (size_t b) { return b == 0 ? 0.0 : b < bars.size() ? bars[b] : last; };
    std::vector<float> level (bars.size(), 0.0f);
    for (size_t b = 0; b < bars.size(); ++b)
    {
        const int from = (int) (edge (b) * binsPerSecond), to = juce::jmin ((int) power.size(), (int) (edge (b + 1) * binsPerSecond));
        double sum = 0.0;
        for (int i = from; i < to; ++i) sum += power[(size_t) i];
        level[b] = to > from ? (float) std::sqrt (sum / (to - from)) : 0.0f;
    }
    const auto rough = stemdeck::segmentBars (level, grid.meter);
    struct Run { int from, to; float energy; };
    std::vector<Run> runs;
    for (const auto& s : rough) runs.push_back ({ juce::roundToInt (s.startBeat / grid.meter), juce::roundToInt (s.endBeat / grid.meter), s.energy });
    auto join = [&] (size_t a)                                // runs[a] and the one after it
    {
        auto& x = runs[a]; const auto y = runs[a + 1];
        x.energy = (x.energy * (float) (x.to - x.from) + y.energy * (float) (y.to - y.from)) / (float) juce::jmax (1, y.to - x.from);
        x.to = y.to; runs.erase (runs.begin() + (std::ptrdiff_t) a + 1);
    };
    // One loud fill is not a section: the shortest run joins the neighbour it sounds most like.
    while (runs.size() > 1)
    {
        size_t s = 0;
        for (size_t i = 1; i < runs.size(); ++i) if (runs[i].to - runs[i].from < runs[s].to - runs[s].from) s = i;
        if (runs[s].to - runs[s].from >= smallestBars) break;
        const bool left = s + 1 == runs.size() || (s > 0 && std::abs (runs[s - 1].energy - runs[s].energy) <= std::abs (runs[s + 1].energy - runs[s].energy));
        join (left ? s - 1 : s);
    }
    auto tier = [] (float e) { return stemdeck::barEnergyClass (e); };
    for (size_t i = 0; i + 1 < runs.size();) if (tier (runs[i].energy) == tier (runs[i + 1].energy)) join (i); else ++i;
    if (runs.size() < 2) return {};                           // one level all the way through says nothing

    std::vector<SongSection> out;
    for (size_t i = 0; i < runs.size(); ++i)
    {
        const int t = tier (runs[i].energy);
        const bool rises = i + 1 < runs.size() && runs[i + 1].energy > runs[i].energy;
        const char* name = t == 2 ? "Drop" : i == 0 ? "Intro" : whole && i + 1 == runs.size() ? "Outro" : t == 1 && rises ? "Build" : "Breakdown";
        out.push_back ({ runs[i].from == 0 ? bars.front() : bars[(size_t) runs[i].from], edge ((size_t) runs[i].to), name, runs[i].energy });
    }
    return out;
}

// Where a tap on a section lands. Stopped: on its first bar line. Playing: the same
// place in the bar as now, whichever side of the line is nearer, so the beat never trips.
inline double sectionJump (const BeatGrid& grid, double sectionStart, double position, bool playing)
{
    const auto here = beatAt (grid, position);
    if (! playing || ! here.known || grid.meter < 1) return sectionStart;
    const auto& b = grid.seconds;
    const int target = (int) (std::lower_bound (b.begin(), b.end(), sectionStart - 1.0e-4) - b.begin());
    double beatsIn = here.inBar + here.phase;
    if (beatsIn > grid.meter * 0.5 && target - grid.meter >= 0) beatsIn -= grid.meter;
    const int whole = (int) std::floor (beatsIn), at = target + whole;
    if (at < 0 || at + 1 >= (int) b.size()) return sectionStart;
    return b[(size_t) at] + (beatsIn - whole) * (b[(size_t) at + 1] - b[(size_t) at]);
}

// ── A playhead for every frame ──────────────────────────────────────────────
// The engine reports a position once per audio block: 12 ms apart at best, 46 ms in some
// hosts. Drawn as it comes, a scrolling waveform shudders. This runs at the channel's own
// speed between reports and leans towards them; a jump bigger than `jump` is taken at once.
struct SmoothHead
{
    static constexpr double jump = 0.12, lean = 4.0;          // seconds, per second
    double shown = 0.0;
    bool known = false;
    void snap (double to) noexcept { shown = to; known = true; }
    double advance (double reported, double rate, double elapsed, bool moving) noexcept
    {
        if (! known || ! moving || elapsed < 0.0 || elapsed > 0.5) { snap (reported); return shown; }
        shown += rate * elapsed;
        const double off = reported - shown;
        if (std::abs (off) > jump) snap (reported);
        else shown += off * juce::jmin (1.0, lean * elapsed);
        return shown;
    }
};

// A peak on a -60 to +6 dB scale, 0..1. `zeroDb` is where full scale sits on it.
inline constexpr float kMeterFloorDb = -60.0f, kMeterTopDb = 6.0f;
inline float meterNorm (float peak) noexcept
{ return juce::jlimit (0.0f, 1.0f, (juce::Decibels::gainToDecibels (peak, kMeterFloorDb) - kMeterFloorDb) / (kMeterTopDb - kMeterFloorDb)); }

} // namespace stemdeck::blocks
