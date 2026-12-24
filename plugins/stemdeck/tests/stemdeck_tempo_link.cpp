// Tempo link.
//
//   1. The follower and the clock on made-up time: a jittery shared beat is followed to
//      within 2 ms, music glides and never jumps, silence goes straight to the same beat
//      of the bar, a clock nobody shares is left alone, and with the link off the clock is
//      exactly what it was.
//   2. The real processor with a real Link peer in this process, in real time: tempo both
//      ways, the beat after a join and after the peer moves it, and a take performed on
//      the link replayed by a second processor with NO link, sample for sample.
//
// This target compiles its own TempoLink.cpp against a copy of Link's headers that uses a
// PRIVATE multicast address (CMakeLists.txt). On Link's own address the test would join
// whatever is really on the network, a running Ableton Live included, and change its
// tempo. Part 2 needs multicast on this machine; without it, it is skipped (exit 77) and
// says so. Generated audio, one machine, no sound card: the sound card's delay and two
// computers are not covered.
#include <ableton/Link.hpp>
#include "MainPluginProcessor.h"
#include "EventStream.h"
#include <cmath>
#include <cstring>
#include <functional>
#include <iostream>
#include <thread>
#include <vector>

namespace
{
using stemdeck::LinkFollower;
using stemdeck::events::Event;
using stemdeck::events::EventType;
using stemdeck::events::ParamId;
constexpr int kBlock = 512;
constexpr double kRate = 48000.0;
int failures = 0;
void check (bool ok, const juce::String& what)
{
    std::cout << (ok ? "  ok   " : "  FAIL ") << what << std::endl;
    if (! ok) ++failures;
}
double msOff (double shared, double beat, double quantum, double bpm) { return std::remainder (shared - beat, quantum) * 60000.0 / bpm; }

// ── 1. Made-up time ─────────────────────────────────────────────────────────
struct Fake { TransportSync clock; LinkFollower follower; juce::Random random { 5 }; double seconds = 0.0; int positions = 0, shifts = 0, tells = 0; double worstStep = 0.0; };

// Runs `length` seconds against a shared beat at `bpm` that stands `offset` beats ahead
// of time zero. Returns how far off the clock is at the end, in ms.
double follow (Fake& f, double length, double bpm, double offset, bool audible, bool alone = false)
{
    const double block = kBlock / kRate, step = bpm / 60.0 * block;
    double off = 0.0;
    for (int n = 0; n < (int) (length / block); ++n)
    {
        const double shared = f.seconds * bpm / 60.0 + offset, heard = shared + (f.random.nextDouble() - 0.5) * 0.008 * bpm / 60.0;   // +/-4 ms
        const double before = f.clock.nextBeat();
        off = msOff (shared, before, audible ? 1.0 : 4.0, bpm);
        const auto m = f.follower.step (before, heard, bpm, block, audible, f.clock.shiftLeft() != 0.0, alone);
        using Kind = LinkFollower::Move::Kind;
        if (m.kind == Kind::position) { f.clock.setPosition (m.beats, true); ++f.positions; }
        if (m.kind == Kind::shift)    { f.clock.setShift (m.beats, m.fast); ++f.shifts; }
        if (m.kind == Kind::tellLink) ++f.tells;
        f.clock.update (nullptr, bpm, audible, kBlock, kRate);
        if (m.kind != Kind::position) f.worstStep = juce::jmax (f.worstStep, std::abs ((f.clock.nextBeat() - before) / step - 1.0));
        f.seconds += block;
    }
    return off;
}

void madeUpTime()
{
    std::cout << "The follower, on made-up time" << std::endl;
    {
        TransportSync plain; double beat = 0.0; bool same = true;
        for (int n = 0; n < 5000; ++n)
        {
            const double bpm = n < 2000 ? 124.0 : 133.7;
            same = same && plain.update (nullptr, bpm, n > 100, kBlock, kRate).ppqPosition == beat;
            if (n > 100) beat += kBlock * bpm / (60.0 * kRate);
        }
        check (same, "link off: the clock is bit for bit what it was");
    }
    {
        Fake f; f.clock.setPosition (0.0, true);
        const double off = follow (f, 2.0, 124.0, 1.7, false);
        check (std::abs (off) < 2.0 && f.positions >= 1 && f.shifts == 0, "silence: straight to the same beat of the bar (" + juce::String (off, 2) + " ms off, " + juce::String (f.positions) + " jumps)");
        const int before = f.positions + f.shifts;
        const double later = follow (f, 60.0, 124.0, 1.7, true);
        check (std::abs (later) < 2.0 && f.positions + f.shifts == before, "a clock that is right is left alone for a minute (" + juce::String (f.positions + f.shifts - before) + " moves)");
    }
    for (const double offset : { 0.02, 0.3, -0.45, 2.4 })
    {
        Fake f; f.clock.setPosition (0.0, true); follow (f, 1.0, 128.0, 0.0, false);
        f.positions = 0;
        const double off = follow (f, 12.0, 128.0, offset, true);
        check (std::abs (off) < 2.0 && f.positions == 0 && f.worstStep < 0.0401,
               "music playing, the beat moves by " + juce::String (offset, 2) + ": on it again (" + juce::String (off, 2) + " ms), no jump, speed at most "
               + juce::String (f.worstStep * 100.0, 2) + "% off on the way");
    }
    {
        Fake f; f.clock.setPosition (0.0, true);
        follow (f, 3.0, 120.0, 0.8, true, true);
        check (f.positions == 0 && f.shifts == 0 && f.tells > 0, "nobody else there: our clock stands and Link is told");
    }
}

void lateCallbacks()
{
    std::cout << "When a block started, from callbacks that run late" << std::endl;
    juce::Random random (3);
    const double block = kBlock / kRate * 1.0e6;
    stemdeck::BlockClock clock;
    double free = 0.0, worst = 0.0, afterGap = 0.0;
    for (int i = 0; i < 3000; ++i)
    {
        // Late by up to 6 ms, one 375 ms stall with a hurried catch-up, and from block 1500
        // on the sound card has really lost 50 ms.
        const double real = i * block + (i >= 1500 ? 50000.0 : 0.0);
        double ran = juce::jmax (real + random.nextDouble() * 6000.0, free);
        if (i == 700) ran += 375000.0;
        free = ran + 300.0;
        const double off = std::abs (clock.start (ran, kBlock, kRate) - real) / 1000.0;
        if (i > 100 && i < 1500) worst = juce::jmax (worst, off);
        if (i > 1750) afterGap = juce::jmax (afterGap, off);
    }
    check (worst < 0.6, "a 375 ms stall does not move it (" + juce::String (worst, 2) + " ms off at worst)");
    check (afterGap < 0.6, "time the sound card really lost is taken up (" + juce::String (afterGap, 2) + " ms off)");
}

// ── 2. A real peer ──────────────────────────────────────────────────────────
juce::File makeClicks (const juce::File& dir)
{
    const int n = (int) (60 * kRate);
    juce::AudioBuffer<float> b (2, n);
    const double beat = 60.0 / 124.0 * kRate, pi2 = juce::MathConstants<double>::twoPi;
    for (int i = 0; i < n; ++i)
    {
        const double t = std::fmod ((double) i, beat) / kRate;
        const auto s = (float) (0.5 * std::exp (-t * 30.0) * std::sin (pi2 * 55.0 * t) + 0.12 * std::sin (pi2 * 220.0 * i / kRate));
        b.setSample (0, i, s); b.setSample (1, i, s);
    }
    const auto file = dir.getChildFile ("clicks.wav");
    juce::WavAudioFormat wav;
    std::unique_ptr<juce::OutputStream> os = file.createOutputStream();
    if (auto w = wav.createWriterFor (os, juce::AudioFormatWriterOptions{}.withSampleRate (kRate).withNumChannels (2).withBitsPerSample (24)))
        w->writeFromAudioSampleBuffer (b, 0, n);
    return file;
}

void set (MainPluginProcessor& p, const juce::String& id, float value)
{
    if (auto* q = p.parameters().getParameter (id)) q->setValueNotifyingHost (q->convertTo0to1 (value));
    else check (false, "parameter exists: " + id);
}

std::unique_ptr<MainPluginProcessor> makeRig (const juce::File& song)
{
    auto p = std::make_unique<MainPluginProcessor>();
    p->setPlayConfigDetails (2, 2, kRate, kBlock);
    p->setNonRealtime (true);
    p->prepareToPlay (kRate, kBlock);
    p->loadDeckFileAsync (0, song, false);
    for (int i = 0; i < 6000 && p->deckAt (0).getRefinedAnalysis() == nullptr; ++i) juce::MessageManager::getInstance()->runDispatchLoopUntil (10);
    for (int i = 0; i < 10; ++i) { juce::MessageManager::getInstance()->runDispatchLoopUntil (10); p->serviceDeferredActions(); }
    set (*p, "deckASync", 1.0f); set (*p, "beatSync", 1.0f); set (*p, "masterBpm", 124.0f); set (*p, "crossfader", 0.0f);
    p->serviceDeferredActions();
    return p;
}

int withAPeer()
{
    std::cout << "The processor with a real peer" << std::endl;
    const auto dir = juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("stemdeck-tempo-link-" + juce::String (juce::Time::currentTimeMillis()));
    dir.createDirectory();
    const auto song = makeClicks (dir);
    auto live = makeRig (song);
    auto& p = *live;
    check (! p.isTempoLinkEnabled() && p.getTempoLinkPeers() == 0, "off until it is turned on");

    ableton::Link peer (130.0);
    peer.enable (true);
    std::this_thread::sleep_for (std::chrono::milliseconds (300));   // the older session is the one that is joined

    using Clock = std::chrono::steady_clock;
    juce::AudioBuffer<float> b (2, kBlock); juce::MidiBuffer midi;
    std::vector<float> heard;
    std::vector<double> late;                       // how late each block ran, ms
    const double blockSeconds = kBlock / kRate, delay = p.getLatencySamples() / kRate;
    const auto start = Clock::now();
    const auto linkStart = peer.clock().micros();
    int n = 0;
    double off = 0.0;                               // clock against the peer's beat, ms, block n
    const auto run = [&] (double seconds, double quantum, std::vector<double>* offs = nullptr)
    {
        for (const int end = n + (int) (seconds / blockSeconds); n < end; ++n)
        {
            std::this_thread::sleep_until (start + std::chrono::duration_cast<Clock::duration> (std::chrono::duration<double> (n * blockSeconds)));
            late.push_back (std::chrono::duration<double, std::milli> (Clock::now() - start).count() - n * blockSeconds * 1000.0);
            b.clear(); midi.clear();
            p.processBlock (b, midi);
            heard.insert (heard.end(), b.getReadPointer (0), b.getReadPointer (0) + kBlock);
            if (n % 3 == 0) { p.serviceTempoLink(); p.serviceDeferredActions(); }
            // Where the shared beat is when this block is due to be heard.
            const auto state = peer.captureAppSessionState();
            const auto when = linkStart + std::chrono::microseconds (std::llround ((n * blockSeconds + delay) * 1.0e6));
            off = msOff (state.beatAtTime (when, 4.0), p.getProjectBeat(), quantum, state.tempo());
            if (offs != nullptr) offs->push_back (std::abs (off));
        }
    };
    const auto middle = [] (std::vector<double> v) { std::sort (v.begin(), v.end()); return v.empty() ? 1.0e9 : v[v.size() / 2]; };
    const auto tempo = [&] { return p.parameters().getRawParameterValue ("masterBpm")->load(); };

    run (0.3, 4.0);
    p.setTempoLinkEnabled (true);
    for (int i = 0; i < 20 && p.getTempoLinkPeers() == 0; ++i) run (0.5, 4.0);
    if (p.getTempoLinkPeers() == 0)
    {
        std::cout << "  SKIPPED: no peer seen in 10 s, so multicast does not work here. Nothing below was checked." << std::endl;
        dir.deleteRecursively();
        return 77;
    }
    check (p.getTempoLinkPeers() == 1 && peer.numPeers() == 1, "each sees one other app");
    run (3.0, 4.0);
    check (std::abs (tempo() - 130.0f) < 0.001f, "joining takes the tempo that was there (" + juce::String (tempo(), 3) + ")");
    std::vector<double> offs;
    run (1.0, 4.0, &offs);
    check (middle (offs) < 8.0, "in silence the clock is on the same beat of the bar (" + juce::String (middle (offs), 2) + " ms)");

    const auto takeFile = dir.getChildFile ("take.wav");
    const size_t takeFrom = heard.size();
    check (p.beginMasterRecording (takeFile), "the take starts, with the link on");
    run (0.3, 1.0);
    set (p, "deckAPlay", 1.0f);
    run (2.0, 1.0);
    { auto s = peer.captureAppSessionState(); s.setTempo (127.0, peer.clock().micros()); peer.commitAppSessionState (s); }
    run (2.5, 1.0);
    check (std::abs (tempo() - 127.0f) < 0.001f, "the peer's tempo change arrives (" + juce::String (tempo(), 3) + ")");
    {
        auto s = peer.captureAppSessionState(); const auto now = peer.clock().micros();
        s.forceBeatAtTime (s.beatAtTime (now, 4.0) + 0.3, now, 4.0); peer.commitAppSessionState (s);
    }
    run (6.0, 1.0);
    offs.clear(); run (1.0, 1.0, &offs);
    check (middle (offs) < 8.0, "the peer moves its beat by 0.3 while a song plays: on it again (" + juce::String (middle (offs), 2) + " ms)");
    set (p, "masterBpm", 122.0f);
    run (1.0, 1.0);
    check (std::abs (peer.captureAppSessionState().tempo() - 122.0) < 0.001, "our tempo change reaches the peer (" + juce::String (peer.captureAppSessionState().tempo(), 3) + ")");
    p.setTempoLinkEnabled (false);
    run (1.0, 1.0);
    { auto s = peer.captureAppSessionState(); s.setTempo (100.0, peer.clock().micros()); peer.commitAppSessionState (s); }
    run (0.5, 1.0);
    check (std::abs (tempo() - 122.0f) < 0.001f && p.getTempoLinkPeers() == 0, "off again: the peer's tempo no longer reaches us");
    const size_t takeTo = heard.size();
    p.stopMasterRecording();
    peer.enable (false);
    std::sort (late.begin(), late.end());
    std::cout << "       blocks ran " << juce::String (late[late.size() / 2], 1) << " ms late typically, " << juce::String (late.back(), 1) << " ms at worst" << std::endl;

    stemdeck::events::Header header; std::vector<Event> stream;
    check (stemdeck::events::Reader::read (p.getLastIntentStreamFile(), header, stream) == stemdeck::events::LoadResult::ok, "the take's stream reads back");
    std::stable_sort (stream.begin(), stream.end());
    int positions = 0, shifts = 0;
    for (const auto& e : stream) if (e.type == EventType::param) { positions += e.param.id == ParamId::clockPosition; shifts += e.param.id == ParamId::clockShift; }
    check (positions >= 2 && shifts >= 1, "the take holds the clock (" + juce::String (positions) + " places, " + juce::String (shifts) + " glides)");

    // Again with no link: the stream alone.
    const auto replay = [&] (const std::vector<Event>& events, const juce::String& name)
    {
        auto r = makeRig (song);
        r->adoptStreamRules (header);
        set (*r, "masterBpm", 130.0f);              // where the take began
        r->serviceDeferredActions();
        std::vector<float> out;
        check (r->beginMasterRecording (dir.getChildFile (name + ".wav")), name + " starts");
        size_t next = 0;
        for (std::int64_t block = 0; block < (std::int64_t) ((takeTo - takeFrom) / kBlock); ++block)
        {
            for (; next < events.size() && events[next].atSample < (block + 1) * kBlock; ++next) r->applyEvent (events[next]);
            b.clear(); midi.clear();
            r->processBlock (b, midi);
            out.insert (out.end(), b.getReadPointer (0), b.getReadPointer (0) + kBlock);
            if (block % 64 == 0) r->serviceDeferredActions();
        }
        r->stopMasterRecording();
        check (! r->isTempoLinkEnabled(), name + ": no link was used");
        long long different = 0; long long first = -1; double loud = 0.0;
        for (size_t i = 0; i < out.size(); ++i)
        {
            loud = juce::jmax (loud, (double) std::abs (out[i]));
            if (out[i] != heard[takeFrom + i]) { ++different; if (first < 0) first = (long long) i; }
        }
        std::cout << "       " << name << ": " << different << " of " << out.size() << " samples differ, first at "
                  << juce::String (first < 0 ? -1.0 : first / kRate, 3) << " s, peak " << juce::String (loud, 3) << std::endl;
        return loud > 0.05 ? different : -1;
    };
    check (replay (stream, "replay") == 0, "the replay is sample-identical to the take");
    auto without = stream;
    without.erase (std::remove_if (without.begin(), without.end(), [] (const Event& e)
        { return e.type == EventType::param && (e.param.id == ParamId::clockPosition || e.param.id == ParamId::clockShift); }), without.end());
    check (replay (without, "replay without the clock events") > 0, "and it is those events that make it so");
    live.reset();
    dir.deleteRecursively();
    return 0;
}
} // namespace

int main()
{
    juce::ScopedJuceInitialiser_GUI init;
    madeUpTime();
    lateCallbacks();
    const int skipped = withAPeer();
    std::cout << (failures == 0 ? "TEMPO_LINK_OK" : "TEMPO_LINK_FAILED") << std::endl;
    return failures != 0 ? 1 : skipped;
}
