// Memory with everything cleared, over repeated load / take / print / clear cycles.
//
//   StemDeckMemoryCycle <song> [mode=take] [cycles=10]
//     mode load     load the song on channel 1, play 30 s, clear it
//     mode take     the same inside a take, with stem prints, then clear
//     mode arrange  as take, with the editor open and the take loaded into Arrange
//   MEMCYCLE_REPORT=<dir>  at the end, run macOS `leaks`, `heap` and `vmmap -summary`
//                          on this process and write their output there
//
// After each clear (all channels stopped and cleared, the audio thread run on for 2 s
// so retired objects are freed) it prints the process footprint.
//
// PASS RULE (set 2026-12-17, before the fix): after 10 cycles, the footprint with
// everything cleared is within 300 MB of the level after cycle 1, and its growth over
// cycles 2-10 (least-squares slope) is under 20 MB per cycle.
//
// Material: whatever song is named; the runs reported used FMAK songs.
#include "MainPluginProcessor.h"
#include "MainPluginEditor.h"
#include <juce_audio_formats/juce_audio_formats.h>
#include <mach/mach.h>
#include <malloc/malloc.h>
#include <unistd.h>
#include <atomic>
#include <iostream>
#include <thread>
#include <vector>

struct StemDeckArrangementTestAccess
{
    static void loadTake (MainPluginEditor& e) { e.loadLastArrangementIntoView ("memory cycle"); }
};

namespace
{
constexpr double kRate = 48000.0;
constexpr int kBlock = 512;
int failures = 0;
void check (bool ok, const juce::String& what)
{
    std::cout << (ok ? "  ok   " : "  FAIL ") << what << std::endl;
    if (! ok) ++failures;
}
void pump (int ms) { juce::MessageManager::getInstance()->runDispatchLoopUntil (ms); }
double inUseMb()
{
    malloc_statistics_t st {};
    malloc_zone_statistics (nullptr, &st);
    return (double) st.size_in_use / 1048576.0;
}
double footprintMb()
{
    task_vm_info_data_t info {};
    mach_msg_type_number_t count = TASK_VM_INFO_COUNT;
    if (task_info (mach_task_self(), TASK_VM_INFO, (task_info_t) &info, &count) != KERN_SUCCESS) return -1.0;
    return (double) info.phys_footprint / (1024.0 * 1024.0);
}
double slope (const std::vector<double>& y)
{
    const int n = (int) y.size();
    if (n < 2) return 0.0;
    double sx = 0, sy = 0, sxx = 0, sxy = 0;
    for (int i = 0; i < n; ++i) { sx += i; sy += y[(size_t) i]; sxx += (double) i * i; sxy += i * y[(size_t) i]; }
    return (n * sxy - sx * sy) / (n * sxx - sx * sx);
}
} // namespace

int main (int argc, char** argv)
{
    juce::ScopedJuceInitialiser_GUI init;
    if (argc < 2) { std::cerr << "usage: StemDeckMemoryCycle <song> [load|take|arrange] [cycles]" << std::endl; return 2; }
    const juce::File song (argv[1]);
    const juce::String mode = argc > 2 ? juce::String (argv[2]) : juce::String ("take");
    const int cycles = argc > 3 ? juce::String (argv[3]).getIntValue() : 10;
    const auto reportDir = juce::SystemStats::getEnvironmentVariable ("MEMCYCLE_REPORT", {});
    const auto work = juce::File::getSpecialLocation (juce::File::tempDirectory).getNonexistentChildFile ("stemdeck-memcycle", {}, false);
    work.createDirectory();
    std::cout << "--- memory cycle: " << song.getFileName() << ", mode " << mode << ", " << cycles << " cycles" << std::endl;
    std::cout << "  ..   start " << juce::String (footprintMb(), 1) << " MB" << std::endl;

    std::vector<double> cleared;
    {
        MainPluginProcessor p;
        p.setPlayConfigDetails (2, 2, kRate, kBlock);
        p.prepareToPlay (kRate, kBlock);
        p.setNonRealtime (true);
        p.setStemPrintingEnabled (mode != "load");
        std::unique_ptr<juce::AudioProcessorEditor> editor;
        if (mode == "arrange") { editor.reset (p.createEditor()); editor->setSize (1680, 1050); }

        std::atomic<bool> running { true }, rendering { false };
        std::thread audio ([&]
        {
            juce::AudioBuffer<float> buffer (2, kBlock);
            juce::MidiBuffer midi;
            while (running.load())
            {
                if (! rendering.load()) { std::this_thread::sleep_for (std::chrono::microseconds (500)); continue; }
                buffer.clear(); midi.clear();
                const juce::ScopedLock host (p.getCallbackLock());
                p.processBlock (buffer, midi);
            }
        });
        auto set = [&p] (const juce::String& id, float v)
        { if (auto* q = p.parameters().getParameter (id)) q->setValueNotifyingHost (q->convertTo0to1 (v)); };
        auto waitFor = [] (const std::function<bool()>& done, double ms)
        {
            const double end = juce::Time::getMillisecondCounterHiRes() + ms;
            while (! done() && juce::Time::getMillisecondCounterHiRes() < end) pump (5);
            return done();
        };
        auto runAudio = [&] (double seconds)
        {
            // Offline: about 30 s of audio takes well under a second of rendering.
            const auto before = p.getRecordedSamples();
            rendering = true;
            const double end = juce::Time::getMillisecondCounterHiRes() + seconds * 1000.0 + 120000.0;
            if (p.isMasterRecording())
                waitFor ([&] { return p.getRecordedSamples() - before >= (juce::int64) (seconds * kRate); }, end - juce::Time::getMillisecondCounterHiRes());
            else
                waitFor ([] { return false; }, juce::jmin (3000.0, seconds * 100.0));
            rendering = false;
        };

        for (int cycle = 1; cycle <= cycles; ++cycle)
        {
            p.loadDeckFileAsync (0, song);
            check (waitFor ([&] { return p.deckAt (0).getRefinedAnalysis() != nullptr; }, 120000.0), "cycle " + juce::String (cycle) + ": song loaded");
            set ("masterBpm", 124.0f);
            set ("deckAPlay", 1.0f);
            pump (50);
            juce::File take;
            if (mode != "load")
            {
                take = work.getChildFile ("take-" + juce::String (cycle)).getChildFile ("take.wav");
                take.getParentDirectory().createDirectory();
                p.beginMasterRecording (take);
            }
            runAudio (30.0);
            set ("deckAPlay", 0.0f);
            if (mode != "load")
            {
                rendering = true;   // the take's tail
                pump (100);
                rendering = false;
                p.stopMasterRecording (false);
                waitFor ([&] { const auto* s = p.getStemPrintStatus (take); return s == nullptr || s->state != MainPluginProcessor::StemPrintState::printing; }, 300000.0);
                if (auto* e = dynamic_cast<MainPluginEditor*> (editor.get())) StemDeckArrangementTestAccess::loadTake (*e);
            }
            // Clear everything, let the audio thread move past what was retired, measure.
            for (int d = 0; d < p.getNumChannels(); ++d) p.clearDeck (d);
            rendering = true;
            waitFor ([] { return false; }, 2000.0);
            rendering = false;
            p.serviceDeferredActions();
            pump (200);
            if (take != juce::File()) take.getParentDirectory().deleteRecursively();
            // Let work that finishes after the clear (print jobs, retired buffers, the
            // processor's delayed memory release) end: until live malloc holds still for
            // 1 s, at most 20 s. Then measure.
            {
                const auto until = juce::Time::getMillisecondCounterHiRes() + 20000.0;
                double last = inUseMb();
                while (juce::Time::getMillisecondCounterHiRes() < until)
                {
                    pump (1000);
                    const double now = inUseMb();
                    if (std::abs (now - last) < 2.0) break;
                    last = now;
                }
            }
            cleared.push_back (footprintMb());
            std::cout << "  ..   cycle " << cycle << " live malloc " << juce::String (inUseMb(), 1) << " MB" << std::endl;
            if (juce::SystemStats::getEnvironmentVariable ("MEMCYCLE_PROBE", {}) == "1")
            {
                const double before = footprintMb();
                const auto freed = malloc_zone_pressure_relief (nullptr, 0);
                std::cout << "  ..   probe: relief now freed " << juce::String ((double) freed / 1048576.0, 1) << " MB, footprint "
                          << juce::String (before, 1) << " -> " << juce::String (footprintMb(), 1) << " MB" << std::endl;
            }
            std::cout << "  ..   cycle " << cycle << " cleared: " << juce::String (cleared.back(), 1) << " MB" << std::endl;
        }

        if (reportDir.isNotEmpty())
        {
            const juce::File dir (reportDir);
            dir.createDirectory();
            const auto pid = juce::String ((int) getpid());
            for (const auto& [tool, args] : std::vector<std::pair<juce::String, juce::String>> {
                     { "leaks", pid }, { "heap", "-s " + pid }, { "vmmap", "-summary " + pid } })
            {
                const auto file = dir.getChildFile (mode + "-" + tool + ".txt");
                std::system (("/usr/bin/" + tool + " " + args + " > '" + file.getFullPathName() + "' 2>&1").toRawUTF8());
                std::cout << "  ..   " << tool << " -> " << file.getFullPathName() << std::endl;
            }
        }
        running = false;
        audio.join();
        editor.reset();
    }
    work.deleteRecursively();

    if (cleared.size() >= 2)
    {
        const double rise = cleared.back() - cleared.front();
        std::vector<double> later (cleared.begin() + 1, cleared.end());
        check (rise <= 300.0, "cleared footprint after the last cycle is " + juce::String (rise, 1) + " MB above cycle 1 (at most 300)");
        check (slope (later) < 20.0, "growth over cycles 2-" + juce::String ((int) cleared.size()) + ": " + juce::String (slope (later), 2) + " MB per cycle (under 20)");
    }
    std::cout << (failures == 0 ? "MEMORY_CYCLE_OK" : "MEMORY_CYCLE_FAILED") << std::endl;
    return failures == 0 ? 0 : 1;
}
