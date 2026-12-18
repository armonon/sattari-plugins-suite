// The sentences and rules behind the Blocks screens: what the mix line says, which
// channels "Swap all stems" acts on, how a block is described, and which blocks share
// a strip. Pure logic: no editor, no processor, no audio.
#include "BlocksModel.h"
#include "BarGrid.h"
#include <iostream>

namespace
{
int failures = 0;
void check (bool ok, const juce::String& what)
{
    std::cout << (ok ? "  ok   " : "  FAIL ") << what << '\n';
    if (! ok) ++failures;
}
void says (const juce::String& got, const juce::String& want)
{
    check (got == want, want + (got == want ? juce::String() : "   <- got: " + got));
}
using namespace stemdeck::blocks;
ChannelMix track (const char* letter, bool playing, std::array<bool, 4> on = {{ true, true, true, true }}, float level = 1.0f)
{
    ChannelMix c; c.letter = letter; c.loaded = true; c.playing = playing; c.on = on; c.level = level; return c;
}
}

int main()
{
    std::cout << "stem order\n";
    check (stemName (0) == "Vocals" && stemName (1) == "Drums" && stemName (2) == "Bass" && stemName (3) == "Other", "display order is vocals, drums, bass, other");
    check (kDisplayToProcessorStem == std::array<int, 4> {{ 3, 0, 1, 2 }}, "each name reaches its own stem in the engine");

    std::cout << "what the mix line says\n";
    says (describeMix ({}).headline, "No tracks yet");
    says (describeMix ({ track ("A", false) }).detail, "Press play to start");
    says (describeMix ({ track ("A", false), track ("B", false) }).detail, "Press play on any channel");
    says (describeMix ({ track ("A", true, {{ true, true, true, true }}, 0.0f) }).headline, "Playing silently");
    says (describeMix ({ track ("A", true) }).headline, "A on its own");
    says (describeMix ({ track ("A", true) }).detail, "Everything from A");
    says (describeMix ({ track ("A", true, {{ false, false, false, false }}) }).detail, "Every stem is off");
    {
        const auto m = describeMix ({ track ("A", true, {{ true, false, false, true }}), track ("B", true, {{ false, true, true, false }}) });
        says (m.headline, "One of each, two tracks");
        says (m.detail, "Vocals and other from A, drums and bass from B");
        check (! m.clash, "a clean split is not a clash");
    }
    {
        const auto m = describeMix ({ track ("A", true), track ("B", true) });
        says (m.headline, "Vocals from A and B together");
        check (m.clash, "two vocals are flagged");
    }
    {
        const auto m = describeMix ({ track ("A", true, {{ false, true, true, true }}), track ("B", true, {{ true, true, true, true }}) });
        says (m.headline, "Bass from A and B together");
        check (m.clash, "two basslines are flagged");
    }
    {
        const auto m = describeMix ({ track ("A", true, {{ true, true, true, false }}), track ("B", true, {{ false, true, false, false }}) });
        says (m.headline, "Two tracks together");
        check (! m.clash, "doubled drums are an ordinary blend");
    }
    {
        auto muted = track ("B", true); muted.muted = true;
        says (describeMix ({ track ("A", true), muted }).headline, "A on its own");
        ChannelMix mic; mic.letter = "C"; mic.isTrack = false; mic.loaded = mic.playing = true;
        says (describeMix ({ track ("A", true), mic }).headline, "A on its own");
    }

    std::cout << "what swap acts on\n";
    using P = std::pair<int, int>;
    check (swapPair ({}, 0) == P (-1, -1), "nothing loaded: nothing to swap");
    check (swapPair ({ track ("A", true) }, 0) == P (-1, -1), "one track: nothing to swap");
    check (swapPair ({ track ("A", true), track ("B", false), track ("C", true) }, 0) == P (0, 2), "prefers the other channel that is heard");
    check (swapPair ({ track ("A", true), track ("B", false) }, 0) == P (0, 1), "a cued track still counts");
    check (swapPair ({ track ("A", true), track ("B", true), track ("C", true) }, 1) == P (1, 0), "starts from the selected channel");
    { auto v = std::vector<ChannelMix> { track ("A", true), {}, track ("C", true) }; check (swapPair (v, 1) == P (0, 2), "an empty channel is never half of a swap"); }

    {
        auto faded = track ("B", true); faded.send = 0.0f;
        says (describeMix ({ track ("A", true), faded }).headline, "A on its own");
        check (! faded.heard(), "a channel the crossfader has closed is not heard");
    }

    std::cout << "where the beat is\n";
    {
        BeatGrid g; g.firstDownbeat = 1; g.meter = 4;              // one pickup beat, then bars
        for (int i = 0; i < 10; ++i) g.seconds.push_back (1.0 + 0.5 * i);
        check (! beatAt ({}, 1.0).known, "no grid: not known");
        check (! beatAt (g, 0.9).known, "before the first beat: not known");
        check (beatAt (g, 1.0).known && beatAt (g, 1.0).inBar == 3 && beatAt (g, 1.0).bar == 0, "the pickup is beat 4 of bar 0");
        check (beatAt (g, 1.5).inBar == 0 && beatAt (g, 1.5).bar == 1, "the downbeat opens bar 1");
        check (beatAt (g, 3.49).inBar == 3 && beatAt (g, 3.49).bar == 1, "bar 1 ends on beat 4");
        check (beatAt (g, 3.5).inBar == 0 && beatAt (g, 3.5).bar == 2, "then bar 2");
        check (std::abs (beatAt (g, 2.25).phase - 0.5) < 1e-9, "half way through a beat");
        check (beatAt (g, 5.9).known && ! beatAt (g, 6.1).known, "past the last beat: not known, never a guess");
        g.meter = 3; check (beatAt (g, 3.0).inBar == 0 && beatAt (g, 3.0).bar == 2, "three beats to the bar");
        // Lines two beats apart (a half-time stretch) still count beats.
        BeatGrid half { { 1.0, 1.5, 2.5, 3.0 }, 0, 4, { -1.0, 0.0, 2.0, 3.0 } };
        check (beatAt (half, 1.2).inBar == 3 && beatAt (half, 1.2).bar == 0, "counted: the pickup");
        check (beatAt (half, 2.1).inBar == 1 && std::abs (beatAt (half, 2.1).phase - 0.2) < 1e-9, "counted: the beat between two lines");
        check (beatAt (half, 3.2).inBar == 3 && beatAt (half, 3.2).bar == 1, "counted: the last beat");
    }

    std::cout << "do the beats line up\n";
    {
        using S = BeatMatch::State;
        auto side = [] (const char* letter, double bpm, int inBar, double phase)
        { return BeatSide { letter, true, bpm, 4, { true, inBar, 1, phase } }; };
        auto a = side ("A", 120.0, 0, 0.5);
        auto stopped = a; stopped.playing = false;
        check (describeBeatMatch (a, stopped).text.isEmpty(), "one side stopped: nothing to say");
        auto unknown = side ("B", 120.0, 0, 0.5); unknown.now.known = false;
        says (describeBeatMatch (a, unknown).text, "Beat match unknown");
        says (describeBeatMatch (a, side ("B", 124.0, 0, 0.5)).text, "B is 4.0 BPM faster");
        says (describeBeatMatch (a, side ("B", 118.5, 0, 0.5)).text, "B is 1.5 BPM slower");
        says (describeBeatMatch (a, side ("B", 120.0, 0, 0.6)).text, "B is 50 ms ahead");
        says (describeBeatMatch (a, side ("B", 120.0, 0, 0.4)).text, "B is 50 ms behind");
        says (describeBeatMatch (a, side ("B", 120.0, 0, 0.51)).text, "Beats and bars line up");
        check (describeBeatMatch (a, side ("B", 120.0, 0, 0.51)).state == S::good, "and that is good");
        says (describeBeatMatch (a, side ("B", 120.0, 1, 0.5)).text, "Bars are 1 beat apart");
        says (describeBeatMatch (a, side ("B", 120.0, 3, 0.5)).text, "Bars are 1 beat apart");
        says (describeBeatMatch (a, side ("B", 120.0, 2, 0.5)).text, "Bars are 2 beats apart");
        // Either side of a beat line by 10 ms: the same beat, not a bar apart.
        says (describeBeatMatch (side ("A", 120.0, 3, 0.99), side ("B", 120.0, 0, 0.01)).text, "Beats and bars line up");
        says (describeBeatMatch (side ("A", 120.0, 0, 0.01), side ("B", 120.0, 3, 0.99)).text, "Beats and bars line up");
    }

    std::cout << "how a block is described\n";
    BlockFacts b; b.part = "Vocals"; b.title = "Night Ferry"; b.performed = true; b.start = 0.0; b.end = 32.0; b.more = 64.0; b.handsOverTo = "B";
    says (describeBlock (b).headline, "Vocals, Night Ferry");
    says (describeBlock (b).detail, "16 bars, as you played it. Hands over to B. You can pull it 32 bars further.");
    b.movedEnd = 16.0; says (describeBlock (b).detail, "Runs 8 bars longer than you played it. Hands over to B. You can pull it 32 bars further.");
    b.movedEnd = -2.0; b.handsOverTo = {}; b.more = 0.0;
    says (describeBlock (b).detail, "Ends 1 bar sooner than you played it. There is no more of it after this.");
    BlockFacts plain; plain.part = "Channel A"; plain.end = 8.0;
    says (describeBlock (plain).detail, "4 bars long.");

    std::cout << "which blocks share a strip\n";
    auto strips = [] (std::vector<BlockShape> v) { const int n = arrangeStrips (v); return std::make_pair (n, v); };
    check (strips ({}).first == 1, "an empty row still has one strip");
    check (strips ({ { 0, 10 }, { 10, 20 } }).first == 1, "back to back blocks share one strip");
    { const auto [n, v] = strips ({ { 0, 40, 0, 8 }, { 32, 80, 8, 0 } }); check (n == 1 && v[0].tail == 8.0 && v[1].head == 8.0, "a crossfade shares one strip and one slant"); }
    check (strips ({ { 0, 40 }, { 20, 80 } }).first == 2, "blocks that play together never cover each other");
    check (strips ({ { 0, 100 }, { 10, 90 }, { 20, 80 } }).first == 3, "three at once take three strips");
    { const auto [n, v] = strips ({ { 0, 40 }, { 20, 60 }, { 60, 80 } }); check (n == 2 && v[2].strip == 0, "a free strip is used again"); }

    std::cout << "where the bars fall\n";
    {
        using G = BarGrid; using U = G::Unit;
        const auto near = [] (double x, double y) { return std::abs (x - y) < 1.0e-6; };
        const auto g = G::fromClock ({ { 0.0, 0.0, 120.0 } }, 300.0);
        check (near (g.timeAtBar (0), 0.0) && near (g.timeAtBar (48), 96.0), "bar 49 of a 120 BPM take starts at 96 s");
        says (g.name (96.0), "Bar 49");
        says (g.name (97.0), "Bar 49, beat 3");
        check (near (g.snap (96.9, U::bar), 96.0) && near (g.snap (96.9, U::beat), 97.0) && near (g.snap (96.9, U::none), 96.9), "snaps to the bar, the beat, or not at all");
        check (near (g.moved (33.3, 8.0, U::bar), 49.3), "8 bars on keeps the place inside the bar");
        says (g.distance (96.0, 102.0), "3 bars later");
        says (g.distance (96.0, 93.0), "1 bar 2 beats earlier");
        says (g.distance (96.0, 96.34), "0.34 s later");
        says (g.distance (96.0, 96.0), "where it was");
        check (! g.isEstimated(), "a logged clock is not an estimate");
        // The take began on beat 3 of a bar: the first whole bar is bar 1.
        const auto mid = G::fromClock ({ { 0.0, 2.0, 120.0 } }, 120.0);
        check (near (mid.timeAtBar (0), 1.0), "a take started mid-bar counts from the first bar line");
        says (mid.name (0.2), "Before bar 1");
        // 120 for 10 s, then 150: 20 beats in, then 0.4 s each.
        const auto faster = G::fromClock ({ { 0.0, 0.0, 120.0 }, { 10.0, 0.0, 150.0 } }, 120.0);
        check (near (faster.timeAtBar (5), 10.0) && near (faster.timeAtBar (6), 11.6), "a tempo change moves the lines after it");
        check (near (faster.moved (8.0, 2.0, U::bar), 11.6), "moving across a tempo change counts bars, not seconds");
        const auto& lines = faster.getLines();
        bool apart = true; for (size_t i = 1; i < lines.size(); ++i) apart = apart && lines[i].seconds - lines[i - 1].seconds > 0.15;
        check (apart, "no two beat lines fall on top of each other at the change");
        const auto old = G::fromTempo ({ { 0.0, 120.0f } }, 3.0, 100.0, 120.0);
        check (old.isEstimated() && near (old.timeAtBar (0), 3.0) && near (old.timeAtBar (1), 5.0) && old.name (1.0) == "Before bar 1", "without a clock, bar 1 is where the first song starts, and says it is an estimate");
        check (near (G::fromTempo ({}, 0.0, 100.0, 120.0).timeAtBar (1), 2.4), "without any tempo either, the fallback tempo counts");
        check (G::fromClock ({ { std::nan (""), 0.0, 120.0 }, { 1.0, 0.0, 0.0 } }, std::nan ("")).getLines().size() > 2, "damaged anchors still give a grid");
    }

    std::cout << "sliding part of a curve\n";
    {
        const TimedCurve c { { 0.0, 1.0f }, { 10.0, 1.0f }, { 14.0, 0.0f }, { 20.0, 0.0f } };
        const auto same = [] (float a, float b) { return std::abs (a - b) < 1.0e-5f; };
        bool ok = true;
        for (double t = 0.0; t <= 24.0; t += 0.25) ok = ok && same (curveAt (slideAfter (c, 8.0, 4.0), t), curveAt (c, t <= 8.0 ? t : t <= 12.0 ? 8.0 : t - 4.0));
        check (ok, "later: the fade keeps its shape and the level before it is held");
        ok = true; const auto early = slideAfter (c, 8.0, -4.0);
        for (double t = 0.0; t <= 20.0; t += 0.25) ok = ok && same (curveAt (early, t), curveAt (c, t < 4.0 ? t : t + 4.0));
        check (ok, "earlier: the fade lands sooner and what it covers is gone");
        const TimedCurve in { { 0.0, 0.0f }, { 4.0, 1.0f }, { 20.0, 1.0f } };
        ok = true;
        for (double t = 0.0; t <= 20.0; t += 0.25) ok = ok && same (curveAt (slideBefore (in, 6.0, 4.0), t), curveAt (in, t < 10.0 ? t - 4.0 : t));
        check (ok, "a fade in slides the same way, and the rest of the song stays");
        bool sorted = true; for (const double by : { -4.0, -0.5, 0.5, 4.0 }) for (const auto& r : { slideAfter (c, 8.0, by), slideBefore (in, 6.0, by) }) for (size_t i = 1; i < r.size(); ++i) sorted = sorted && r[i].first >= r[i - 1].first;
        check (sorted, "points stay in order");
    }

    std::cout << (failures == 0 ? "BLOCKS_OK" : "BLOCKS_FAILED") << std::endl;
    return failures == 0 ? 0 : 1;
}
