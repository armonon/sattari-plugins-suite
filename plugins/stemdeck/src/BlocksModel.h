#pragma once

// ─────────────────────────────────────────────────────────────────────────────
// BlocksModel — the words and rules behind the Blocks perform surface.
//
// Pure logic: which stems are heard from which channel, how to say that in plain
// language, and what "swap all stems" means. No Components and no processor, so
// tests/stemdeck_blocks.cpp can check every sentence a user can be shown.
//
// Stems are in DISPLAY order everywhere here: 0 vocals, 1 drums, 2 bass, 3 other.
// ─────────────────────────────────────────────────────────────────────────────

#include <juce_core/juce_core.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

namespace stemdeck::blocks
{

inline constexpr int kNumStems = 4;
// Display order -> processor stem index (drums, bass, music, vocals).
inline constexpr std::array<int, kNumStems> kDisplayToProcessorStem {{ 3, 0, 1, 2 }};

inline juce::String stemName (int displayStem)
{
    switch (displayStem) { case 0: return "Vocals"; case 1: return "Drums";
                           case 2: return "Bass";   default: return "Other"; }
}

struct ChannelMix
{
    juce::String letter;                         // "A"
    bool isTrack = true;                         // false: a live input or an instrument
    bool loaded = false, playing = false, muted = false;
    float level = 1.0f;                          // fader, 0..1
    float send = 1.0f;                           // what the crossfader lets through
    std::array<bool, kNumStems> on {{ true, true, true, true }};

    bool heard() const noexcept { return loaded && playing && ! muted && level * send > 0.005f; }
    int  stemsOn() const noexcept { int n = 0; for (bool b : on) n += b ? 1 : 0; return n; }
};

struct MixSentence { juce::String headline, detail; bool clash = false; };

inline juce::String joinWords (const juce::StringArray& words)
{
    if (words.isEmpty()) return {};
    if (words.size() == 1) return words[0];
    return words.joinIntoString (", ", 0, words.size() - 1) + " and " + words[words.size() - 1];
}

inline juce::String stemsPhrase (const std::array<bool, kNumStems>& on)
{
    juce::StringArray names;
    for (int s = 0; s < kNumStems; ++s) if (on[(size_t) s]) names.add (stemName (s).toLowerCase());
    if (names.size() == kNumStems) return "everything";
    return joinWords (names);
}

inline juce::String sentenceCase (const juce::String& s)
{
    return s.isEmpty() ? s : s.substring (0, 1).toUpperCase() + s.substring (1);
}

// What is the audience hearing right now?
inline MixSentence describeMix (const std::vector<ChannelMix>& channels)
{
    std::vector<const ChannelMix*> heard;
    int loaded = 0, live = 0;
    for (const auto& c : channels)
    {
        if (! c.isTrack) { ++live; continue; }
        if (c.loaded) ++loaded;
        if (c.heard()) heard.push_back (&c);
    }
    if (loaded == 0) return { "No tracks yet", live > 0 ? "Drop a track on the board to mix it with your live channels"
                                                        : "Drop a track on the board to start", false };
    if (heard.empty())
    {
        for (const auto& c : channels)
            if (c.isTrack && c.loaded && c.playing)
                return { "Playing silently", "Bring a level up, or move the crossfader", false };
        return { "Ready", loaded == 1 ? "Press play to start" : "Press play on any channel", false };
    }

    std::array<juce::StringArray, kNumStems> owners;
    for (const auto* c : heard)
        for (int s = 0; s < kNumStems; ++s)
            if (c->on[(size_t) s]) owners[(size_t) s].add (c->letter);

    juce::StringArray parts;
    for (const auto* c : heard)
        if (c->stemsOn() > 0) parts.add (stemsPhrase (c->on) + " from " + c->letter);
    const auto detail = parts.isEmpty() ? juce::String ("Every stem is off")
                                        : sentenceCase (parts.joinIntoString (", "));

    if (heard.size() == 1)
        return { heard[0]->letter + " on its own", detail, false };

    // Two vocals or two basslines at once is the mistake worth naming. Doubled
    // drums or pads are an ordinary blend, so they are not called a clash.
    if (owners[0].size() > 1) return { "Vocals from " + joinWords (owners[0]) + " together", detail, true };
    if (owners[2].size() > 1) return { "Bass from " + joinWords (owners[2]) + " together", detail, true };

    bool oneOfEach = true;
    for (const auto& o : owners) oneOfEach = oneOfEach && o.size() == 1;
    const juce::String count = heard.size() == 2 ? "two tracks" : heard.size() == 3 ? "three tracks"
                                                 : juce::String ((int) heard.size()) + " tracks";
    if (oneOfEach) return { "One of each, " + count, detail, false };
    return { sentenceCase (count) + " together", detail, false };
}

// ── Beats ───────────────────────────────────────────────────────────────────
// ascending; count: each line's beat from a downbeat, where lines can be two beats apart
// unsteady: the channel's sync cannot follow its beat (Strict or Groove refused it as
// uneven), so it plays at one speed while the song's own beat wanders.
struct BeatGrid { std::vector<double> seconds; int firstDownbeat = 0, meter = 4; std::vector<double> count {}; bool unsteady = false; };
struct BeatNow
{
    bool known = false;
    int inBar = 0;                               // 0 = the downbeat
    int bar = 0;                                 // 1 = the first full bar; 0 or less is a pickup
    double phase = 0.0;                          // 0..1 through this beat
    bool unsteady = false;                       // see BeatGrid::unsteady; true even where the beat is not known
};

// Where a playhead sits on the grid. Outside the grid the answer is "not known":
// counting on past the last detected beat would be a guess shown as a fact.
inline BeatNow beatAt (const BeatGrid& grid, double t)
{
    BeatNow unknown; unknown.unsteady = grid.unsteady;
    const auto& b = grid.seconds;
    if (b.size() < 2 || t < b.front() || grid.meter < 1) return unknown;
    const auto it = std::upper_bound (b.begin(), b.end(), t);
    const int i = (int) (it - b.begin()) - 1;
    const double length = it != b.end() ? *it - b[(size_t) i] : b[(size_t) i] - b[(size_t) i - 1];
    if (length <= 0.0 || t >= b[(size_t) i] + length) return unknown;
    double phase = juce::jlimit (0.0, 1.0, (t - b[(size_t) i]) / length);
    int from = i - grid.firstDownbeat;
    if (const auto& n = grid.count; n.size() == b.size())
    {
        const size_t next = juce::jmin ((size_t) i + 1, n.size() - 1);
        const double beat = n[(size_t) i] + phase * (n[next] - n[next - 1]);
        from = (int) std::floor (beat + 1.0e-9); phase = juce::jlimit (0.0, 1.0, beat - from);
    }
    const int bar = from >= 0 ? from / grid.meter : -((-from + grid.meter - 1) / grid.meter);
    return { true, from - bar * grid.meter, bar + 1, phase, grid.unsteady };
}

struct BeatSide { juce::String letter; bool playing = false; double bpm = 0.0; int meter = 4; BeatNow now; };
// unsteady: said, but not an action; Line up cannot fix it.
struct BeatMatch { enum class State { none, good, off, unsteady } state = State::none; juce::String text; };

// Do the two sides of the crossfade line up? Positions are read a block apart, so
// anything inside 20 ms is called in time and nothing finer is claimed.
inline BeatMatch describeBeatMatch (const BeatSide& a, const BeatSide& b)
{
    using S = BeatMatch::State;
    if (! a.playing || ! b.playing) return {};
    // A song sync cannot follow plays at one speed while its own beat wanders, so no
    // ms or bar figure would stay true (FMAK 121213: 78-195 BPM per 16 beats).
    for (const auto* s : { &b, &a })
        if (s->now.unsteady) return { S::unsteady, s->letter + "'s beat isn't steady, so it plays to a straight line" };
    if (! a.now.known || ! b.now.known || a.bpm <= 1.0 || b.bpm <= 1.0) return { S::none, "Beat match unknown" };
    if (const double d = b.bpm - a.bpm; std::abs (d) >= 0.1)
        return { S::off, b.letter + " is " + juce::String (std::abs (d), 1) + " BPM " + (d > 0.0 ? "faster" : "slower") };
    double beats = b.now.phase - a.now.phase;
    const double whole = std::round (beats);     // B sits just over a beat line A has not reached yet
    beats -= whole;
    const double ms = beats * 60000.0 / a.bpm;
    if (std::abs (ms) >= 20.0)
        return { S::off, b.letter + " is " + juce::String (juce::roundToInt (std::abs (ms))) + " ms " + (ms > 0.0 ? "ahead" : "behind") };
    if (a.meter != b.meter) return { S::good, "Beats line up" };
    int apart = (b.now.inBar - a.now.inBar + (int) whole) % a.meter;
    if (apart < 0) apart += a.meter;
    apart = juce::jmin (apart, a.meter - apart);
    if (apart == 0) return { S::good, "Beats and bars line up" };
    return { S::off, "Bars are " + juce::String (apart) + (apart == 1 ? " beat apart" : " beats apart") };
}

// The two channels "Swap all stems" acts on: the selected channel and the most
// recently relevant other one. Heard channels are preferred; a loaded channel that
// is only cued still counts, because swapping is how you prepare the next drop.
// Returns {-1,-1} when there is nothing to swap.
inline std::pair<int, int> swapPair (const std::vector<ChannelMix>& channels, int selected)
{
    auto usable = [&] (int i) { return juce::isPositiveAndBelow (i, (int) channels.size())
                                    && channels[(size_t) i].isTrack && channels[(size_t) i].loaded; };
    auto firstOther = [&] (int except, bool mustBeHeard)
    {
        for (int i = 0; i < (int) channels.size(); ++i)
            if (i != except && usable (i) && (! mustBeHeard || channels[(size_t) i].heard())) return i;
        return -1;
    };
    int a = usable (selected) ? selected : firstOther (-1, true);
    if (a < 0) a = firstOther (-1, false);
    if (a < 0) return { -1, -1 };
    int b = firstOther (a, true);
    if (b < 0) b = firstOther (a, false);
    return b < 0 ? std::pair<int, int> { -1, -1 } : std::pair<int, int> { a, b };
}

// ── Arrange ─────────────────────────────────────────────────────────────────
struct BlockFacts
{
    juce::String part, title;                    // "Vocals", "Night Ferry"
    double barSeconds = 2.0;
    bool performed = false;                      // a stem from a take (else a plain clip)
    double start = 0.0, end = 0.0;               // now, on the timeline
    double movedEnd = 0.0;                       // later than it was performed (+), or earlier
    double more = 0.0;                           // how much further the end can be pulled
    juce::String handsOverTo;                    // channel letter, or empty
};

inline juce::String barCount (double seconds, double barSeconds)
{
    const int bars = juce::roundToInt (std::abs (seconds) / juce::jmax (0.1, barSeconds));
    return bars == 1 ? juce::String ("1 bar") : juce::String (bars) + " bars";
}

inline MixSentence describeBlock (const BlockFacts& b)
{
    juce::StringArray s;
    const double half = b.barSeconds * 0.5;
    if (b.performed && b.movedEnd > half)       s.add ("Runs " + barCount (b.movedEnd, b.barSeconds) + " longer than you played it.");
    else if (b.performed && b.movedEnd < -half) s.add ("Ends " + barCount (b.movedEnd, b.barSeconds) + " sooner than you played it.");
    else                                        s.add (barCount (b.end - b.start, b.barSeconds) + (b.performed ? ", as you played it." : " long."));
    if (b.handsOverTo.isNotEmpty()) s.add ("Hands over to " + b.handsOverTo + ".");
    if (b.more > half)     s.add ("You can pull it " + barCount (b.more, b.barSeconds) + " further.");
    else if (b.performed)  s.add ("There is no more of it after this.");
    return { b.title.isNotEmpty() ? b.part + ", " + b.title : b.part, s.joinIntoString (" "), false };
}

// How a block's sides are drawn and which blocks share a strip. Blocks that fade into
// each other share one strip and meet on a slant; blocks that truly play at the same
// time sit in separate strips, so nothing audible is ever painted over.
struct BlockShape { double start = 0.0, end = 0.0, head = 0.0, tail = 0.0; int strip = 0; };
inline int arrangeStrips (std::vector<BlockShape>& blocks)      // sorted by start
{
    std::vector<int> last;                                      // last block index per strip
    for (int i = 0; i < (int) blocks.size(); ++i)
    {
        auto& b = blocks[(size_t) i];
        b.strip = -1;
        for (int s = 0; s < (int) last.size() && b.strip < 0; ++s)
        {
            auto& a = blocks[(size_t) last[(size_t) s]];
            const double overlap = a.end - b.start;
            const double fades = juce::jmax (a.tail, b.head);
            if (overlap <= 0.02 || (overlap <= fades * 1.25 + 1.0 && overlap <= 0.5 * juce::jmin (a.end - a.start, b.end - b.start)))
            {
                b.strip = s;
                if (overlap > 0.02) a.tail = b.head = overlap;  // one shared slant
                last[(size_t) s] = i;
            }
        }
        if (b.strip < 0) { b.strip = (int) last.size(); last.push_back (i); }
    }
    return juce::jmax (1, (int) last.size());
}

} // namespace stemdeck::blocks
