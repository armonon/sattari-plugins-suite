// Always-on capture, slice 2b: the real processor keeps the moves made between takes.
//
//   * off by default, and off means nothing is held
//   * on: after a few seconds of blocks a cut holds a state copy and the moves since,
//     stamped on a clock that keeps running between takes
//   * THE REGRESSION: a take recorded with rolling on is the same stream, event for
//     event and sample for sample, as the same take with rolling off
//   * a take empties the window, and rolling picks up again after it with none of the
//     take's moves
//   * the cut writes as an ordinary intent stream file and reads back
//
// Parameter moves only, no song loaded, blocks driven from this thread. It does not
// check that a cut can be turned back into a take or into sound: that is slice 3.
#include "MainPluginProcessor.h"
#include "EventStream.h"
#include <cmath>
#include <iostream>
#include <vector>

namespace
{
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

struct Rig
{
    MainPluginProcessor proc;
    juce::AudioBuffer<float> buffer { 2, kBlock };
    juce::MidiBuffer midi;
    std::int64_t blocks = 0;

    explicit Rig (bool rolling)
    {
        proc.setPlayConfigDetails (2, 2, kRate, kBlock);
        proc.setNonRealtime (true);
        proc.prepareToPlay (kRate, kBlock);
        if (rolling) proc.setRollingCaptureEnabled (true);
    }
    void run (int count)
    {
        for (int i = 0; i < count; ++i)
        {
            buffer.clear();
            midi.clear();
            proc.processBlock (buffer, midi);
            ++blocks;
            if (blocks % 3 == 0) proc.serviceRollingCapture();   // about the app's 30 Hz timer
        }
    }
    void set (const char* id, float normalised)
    {
        if (auto* p = proc.parameters().getParameter (id)) p->setValueNotifyingHost (normalised);
        else check (false, juce::String ("parameter exists: ") + id);
    }
    double seconds (double s) const { return s * kRate / kBlock; }
};

const Event* findParam (const std::vector<Event>& events, std::size_t from, std::size_t to, ParamId id, double value)
{
    for (auto i = from; i < to && i < events.size(); ++i)
        if (events[i].type == EventType::param && events[i].param.id == id && std::abs (events[i].param.value - value) < 1.0e-4)
            return &events[i];
    return nullptr;
}

// The same scripted performance for both rigs: moves before the take, a take with
// moves at fixed blocks, then stop. Returns the take's stream.
std::vector<Event> scriptedTake (Rig& rig, const juce::File& dir, const juce::String& name)
{
    rig.run (40);
    rig.set ("crossfader", 0.20f);
    rig.run (500);                                            // long enough for state copies when rolling
    rig.set ("crossfader", 0.35f);
    rig.run (10);
    check (rig.proc.beginMasterRecording (dir.getChildFile (name + ".wav")), name + ": take started");
    for (int b = 0; b < 300; ++b)
    {
        if (b == 5)   rig.set ("crossfader", 0.60f);
        if (b == 40)  rig.set ("master", 0.40f);
        if (b == 41)  rig.set ("crossfader", 0.61f);
        if (b == 150) rig.set ("masterBpm", 0.55f);
        if (b == 151) rig.set ("masterBpm", 0.56f);
        if (b == 299) rig.set ("crossfader", 0.90f);
        rig.run (1);
    }
    rig.proc.stopMasterRecording();
    return rig.proc.getIntentCaptureSnapshot();
}
} // namespace

int main()
{
    juce::ScopedJuceInitialiser_GUI init;
    std::cout << "Rolling capture in the processor" << std::endl;
    const auto dir = juce::File::getSpecialLocation (juce::File::tempDirectory)
                        .getChildFile ("stemdeck-rolling-capture-" + juce::String (juce::Time::currentTimeMillis()));
    dir.createDirectory();

    {   // off by default
        Rig rig (false);
        check (! rig.proc.isRollingCaptureEnabled(), "rolling capture is off by default");
        rig.set ("crossfader", 0.3f);
        rig.run ((int) rig.seconds (8.0));
        check (rig.proc.getRollingSecondsAvailable() == 0.0 && ! rig.proc.cutRollingCapture (120.0).valid, "off: nothing is held");
    }

    {   // on: a state copy, then the moves
        Rig rig (true);
        rig.set ("crossfader", 0.25f);
        rig.run ((int) rig.seconds (1.0));                    // first state copy lands in here
        const auto beforeMove = rig.blocks;
        rig.set ("crossfader", 0.75f);
        rig.run ((int) rig.seconds (12.0));
        const auto take = rig.proc.cutRollingCapture (120.0);
        check (take.valid, "on: a cut is there after 13 seconds");
        check (take.stateEvents > 50, "the state copy holds the parameters (" + juce::String ((int) take.stateEvents) + " events)");
        const double raw25 = (double) rig.proc.parameters().getParameter ("crossfader")->convertFrom0to1 (0.25f);
        const double raw75 = (double) rig.proc.parameters().getParameter ("crossfader")->convertFrom0to1 (0.75f);
        check (findParam (take.events, 0, take.stateEvents, ParamId::crossfader, raw25) != nullptr,
               "the state has the crossfader where it stood at the copy");
        const auto* move = findParam (take.events, take.stateEvents, take.events.size(), ParamId::crossfader, raw75);
        check (move != nullptr, "the move after it is in the events");
        const double seconds = (double) take.lengthSamples / kRate;
        check (seconds > 11.5 && seconds < 13.5, "the cut is as long as the clock has run since the copy (" + juce::String (seconds, 2) + " s)");
        if (move != nullptr)
        {
            // The cut starts at the first state copy, a few blocks into the run.
            const auto expected = (beforeMove * kBlock) - ((std::int64_t) (13.0 * kRate) - take.lengthSamples);
            check (std::abs ((double) (move->atSample - expected)) <= 4.0 * kBlock,
                   "the move is stamped where it was made, within a few blocks (off by "
                   + juce::String ((int) (move->atSample - expected)) + " samples)");
        }
        bool ordered = true, stateAtZero = true;
        for (std::size_t i = 0; i < take.events.size(); ++i)
        {
            if (i > 0 && take.events[i] < take.events[i - 1]) ordered = false;
            if (i < take.stateEvents && take.events[i].atSample != 0) stateAtZero = false;
        }
        check (ordered && stateAtZero, "one ordered stream: the state at sample 0, then the moves");
        check (rig.proc.getRollingSecondsAvailable() > 11.0, "seconds available agrees");

        const auto file = dir.getChildFile ("rolling-intent.sdev");
        check (rig.proc.writeRollingIntentStream (file, 120.0), "the cut writes as an intent stream file");
        stemdeck::events::Header header;
        std::vector<Event> back;
        stemdeck::events::Reader::read (file, header, back);
        check (back.size() >= take.events.size() && std::abs (header.sampleRate - kRate) < 1.0e-9,
               "and reads back (" + juce::String ((int) back.size()) + " events)");
    }

    {   // horizon: three minutes kept, not more
        Rig rig (true);
        rig.run ((int) rig.seconds (400.0));
        const auto available = rig.proc.getRollingSecondsAvailable();
        check (available >= 180.0 && available <= 190.0, "after 400 s about three minutes are held (" + juce::String (available, 1) + " s)");
        const auto take = rig.proc.cutRollingCapture (120.0);
        const double seconds = (double) take.lengthSamples / kRate;
        check (take.valid && seconds >= 120.0 && seconds <= 126.0, "a two-minute cut is two minutes (" + juce::String (seconds, 1) + " s)");
    }

    {   // THE REGRESSION: a take is the same with rolling on or off
        Rig off (false), on (true);
        const auto a = scriptedTake (off, dir, "take-off");
        const auto b = scriptedTake (on, dir, "take-on");
        check (! a.empty(), "the take recorded moves (" + juce::String ((int) a.size()) + ")");
        bool same = a.size() == b.size();
        int firstDiff = -1;
        for (std::size_t i = 0; same && i < a.size(); ++i)
            if (a[i].type != b[i].type || a[i].atSample != b[i].atSample
                || (a[i].type == EventType::param && (a[i].param.id != b[i].param.id || a[i].param.value != b[i].param.value)))
            { same = false; firstDiff = (int) i; }
        check (same, "a take with rolling on is the same stream as with rolling off"
                     + (same ? juce::String() : " (sizes " + juce::String ((int) a.size()) + " / " + juce::String ((int) b.size())
                                                + ", first difference at " + juce::String (firstDiff) + ")"));
        check (off.proc.getDroppedCaptureEventCount() == 0 && on.proc.getDroppedCaptureEventCount() == 0, "no moves dropped in either take");

        // After the take, rolling starts again and holds none of the take's moves.
        check (! on.proc.cutRollingCapture (120.0).valid, "right after the take the window is empty");
        on.set ("crossfader", 0.10f);
        on.run ((int) on.seconds (7.0));
        const auto after = on.proc.cutRollingCapture (120.0);
        check (after.valid, "rolling picks up again after the take");
        const double seconds = (double) after.lengthSamples / kRate;
        check (seconds > 5.5 && seconds < 7.5, "on its own clock, from the first copy after the take (" + juce::String (seconds, 2) + " s)");
        const double raw60 = (double) on.proc.parameters().getParameter ("crossfader")->convertFrom0to1 (0.60f);
        check (findParam (after.events, after.stateEvents, after.events.size(), ParamId::crossfader, raw60) == nullptr,
               "and holds none of the take's moves");
        const auto again = on.proc.getIntentCaptureSnapshot();
        bool unchanged = again.size() == b.size();
        for (std::size_t i = 0; unchanged && i < b.size(); ++i) unchanged = again[i].atSample == b[i].atSample && again[i].seq == b[i].seq;
        check (unchanged, "the finished take reads the same after rolling has stored more");
    }

    dir.deleteRecursively();
    std::cout << (failures == 0 ? "ROLLING_CAPTURE_OK" : "ROLLING_CAPTURE_FAILED") << std::endl;
    return failures == 0 ? 0 : 1;
}
