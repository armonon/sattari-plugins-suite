// A2: the audio thread must not allocate. Enforced, not reviewed.
//
// "No allocation on the audio thread" has been a code-review rule. Review does not
// scale: this session alone added stem FX chains, per-stem PDC and a two-phase load,
// all touching the render path. This arms a global operator new/delete hook for the
// duration of processBlock and FAILS if anything allocates.
//
// It runs the WHOLE processor — decks with real decoded audio, stem separation, FX,
// PDC, master chain — not an isolated component, and it churns the channel list
// concurrently so the snapshot swap is under load while allocation is banned.
//
// Deliberately NOT armed during warm-up: JUCE and the processors lazily build buffers on
// the first few blocks, which is legitimate. The ban applies to steady state.
#include "MainPluginProcessor.h"
#include "TrackDeckBody.h"
#include <juce_audio_formats/juce_audio_formats.h>
#include <atomic>
#include <thread>
#include <iostream>
#include <limits>
#include <cmath>
#include <cstdlib>
#include <new>
#if JUCE_WINDOWS
 #define NOMINMAX
 #define WIN32_LEAN_AND_MEAN
 #include <windows.h>
#else
 #include <execinfo.h>
#endif
#include <map>
#include <string>
#include <vector>
#include <algorithm>
#include <chrono>
#include <ctime>

// ── Allocation detector ──────────────────────────────────────────────────────
namespace rtcheck
{
// Thread-local so ONLY the thread pretending to be the audio thread is policed; the
// message and background threads allocate freely and legitimately.
thread_local bool armed = false;
std::atomic<int> violations { 0 };
std::atomic<int> violationBytes { 0 };
std::atomic<int> deallocations { 0 };

// Capture a few backtraces so the failure names its own call sites. "The audio thread
// allocates" is not actionable; a stack is.
constexpr int kMaxTraces = 12;
void*  traces[kMaxTraces][24];
int    traceDepth[kMaxTraces] = {};
int    tracesTaken = 0;

int captureStack (void** frames, int count)
{
   #if JUCE_WINDOWS
    return (int) ::CaptureStackBackTrace (0, (DWORD) count, frames, nullptr);
   #else
    return backtrace (frames, count);
   #endif
}

struct ScopedArm
{
    ScopedArm()  { armed = true; }
    ~ScopedArm() { armed = false; }
};
} // namespace rtcheck

void* operator new (std::size_t n)
{
    if (rtcheck::armed)
    {
        rtcheck::violations.fetch_add (1, std::memory_order_relaxed);
        rtcheck::violationBytes.fetch_add ((int) n, std::memory_order_relaxed);

        if (rtcheck::tracesTaken < rtcheck::kMaxTraces)
        {
            const int slot = rtcheck::tracesTaken++;
            rtcheck::armed = false;   // backtrace() itself may allocate — do not recurse
            rtcheck::traceDepth[slot] = rtcheck::captureStack (rtcheck::traces[slot], 24);
            rtcheck::armed = true;
        }
    }
    if (void* p = std::malloc (n ? n : 1)) return p;
    throw std::bad_alloc();
}
void* operator new[] (std::size_t n) { return operator new (n); }
void  operator delete (void* p) noexcept
{
    if (p != nullptr && rtcheck::armed)
    {
        rtcheck::deallocations.fetch_add (1, std::memory_order_relaxed);
        if (rtcheck::tracesTaken < rtcheck::kMaxTraces)
        {
            const int slot = rtcheck::tracesTaken++;
            rtcheck::armed = false;
            rtcheck::traceDepth[slot] = rtcheck::captureStack (rtcheck::traces[slot], 24);
            rtcheck::armed = true;
        }
    }
    std::free (p);
}
void  operator delete[] (void* p) noexcept { operator delete (p); }
void  operator delete (void* p, std::size_t) noexcept { operator delete (p); }
void  operator delete[] (void* p, std::size_t) noexcept { operator delete (p); }

namespace
{
int failures = 0;
void check (bool ok, const juce::String& what)
{
    std::cout << (ok ? "  ok   " : "  FAIL ") << what << std::endl;
    if (! ok) ++failures;
}

juce::File writeTrack (double seconds, int sr)
{
    auto f = juce::File::getSpecialLocation (juce::File::tempDirectory)
                 .getChildFile ("stemdeck-rt-" + juce::String ((int) seconds) + "s.wav");
    if (f.existsAsFile() && f.getSize() > 1000) return f;
    const int n = (int) (seconds * sr);
    juce::AudioBuffer<float> buf (2, n);
    const double beat = 60.0 / 128.0 * sr;
    for (int i = 0; i < n; ++i)
    {
        const double t = (double) i / sr;
        const double ph = std::fmod ((double) i, beat) / beat;
        const float v = (float) (0.5 * std::exp (-ph * 16.0) * std::sin (t * 60.0 * juce::MathConstants<double>::twoPi)
                               + 0.2 * std::sin (t * 240.0 * juce::MathConstants<double>::twoPi));
        buf.setSample (0, i, juce::jlimit (-1.0f, 1.0f, v));
        buf.setSample (1, i, juce::jlimit (-1.0f, 1.0f, v * 0.9f));
    }
    f.deleteFile();
    juce::WavAudioFormat wav;
    if (std::unique_ptr<juce::OutputStream> os = f.createOutputStream())
    {
        const auto options = juce::AudioFormatWriterOptions{}
                                 .withSampleRate (sr)
                                 .withNumChannels (2)
                                 .withBitsPerSample (16);
        if (auto w = wav.createWriterFor (os, options))
            w->writeFromAudioSampleBuffer (buf, 0, n);
    }
    return f;
}
} // namespace

int main (int argc, char** argv)
{
    int soakSeconds = 0;
    bool audioPriority = false;
    if (argc != 1)
    {
        audioPriority = argc == 4 && juce::String (argv[3]) == "--audio-priority";
        if ((argc != 3 && ! audioPriority) || juce::String (argv[1]) != "--soak-seconds"
            || (soakSeconds = juce::String (argv[2]).getIntValue()) < 1
            || soakSeconds > 3600)
        {
            std::cerr << "Usage: StemDeckRtSafety [--soak-seconds 1..3600 [--audio-priority]]\n";
            return 2;
        }
    }
    juce::ScopedJuceInitialiser_GUI init;
    std::cout << "A2 RT-safety: no allocation on the audio thread" << std::endl;

    constexpr int blockSize = 512;
    constexpr double sr = 48000.0;

    auto proc = std::make_unique<MainPluginProcessor>();
    proc->prepareToPlay (sr, blockSize);

    // Real decoded audio on two decks, with playback running — an empty deck exercises
    // almost none of the render path this is meant to police.
    const auto track = writeTrack (20.0, 44100);
    proc->loadDeckFileAsync (0, track);
    proc->loadDeckFileAsync (1, track);
    for (int i = 0; i < 400; ++i)
        juce::MessageManager::getInstance()->runDispatchLoopUntil (5);

    check (proc->deckAt (0).getStemAudio (DeckPlayer::fullMixStem) != nullptr, "deck 0 loaded real audio");

    for (int d = 0; d < 2; ++d)
        if (auto* p = dynamic_cast<juce::AudioParameterBool*> (proc->parameters().getParameter (
                juce::String ("deck") + juce::String::charToString ((juce_wchar) ('A' + d)) + "Play")))
            p->setValueNotifyingHost (1.0f);

    juce::AudioBuffer<float> buf (2, blockSize);
    juce::MidiBuffer midi;

    const auto recordingDir = juce::File::getSpecialLocation (juce::File::tempDirectory)
                                  .getNonexistentChildFile ("rt-soak", {}, false);
    check (recordingDir.createDirectory(), "isolated take directory created");
    const auto recording = recordingDir.getChildFile ("take.wav");
    check (proc->beginMasterRecording (recording),
           "master and per-channel recorders started");

    // ── Warm-up: lazy buffers are allowed to be built here ───────────────────
    for (int i = 0; i < 200; ++i) { buf.clear(); proc->processBlock (buf, midi); }

    // ── Steady state: allocation is now a failure ────────────────────────────
    rtcheck::violations.store (0);
    rtcheck::violationBytes.store (0);
    rtcheck::deallocations.store (0);
    {
        DeckPlayer retirement;
        retirement.setRefinedAnalysis (std::make_shared<TrackAnalysis>());
        retirement.setLoadedAudio (std::make_shared<DeckPlayer::LoadedAudio>());
        auto oldAnalysis = retirement.getRefinedAnalysis();
        auto oldAudio = retirement.getLoadedAudio();
        const std::weak_ptr<const TrackAnalysis> analysisLifetime = oldAnalysis;
        const std::weak_ptr<const DeckPlayer::LoadedAudio> audioLifetime = oldAudio;
        retirement.setRefinedAnalysis (std::make_shared<TrackAnalysis>());
        retirement.setLoadedAudio (std::make_shared<DeckPlayer::LoadedAudio>());
        {
            rtcheck::ScopedArm arm;
            oldAnalysis.reset();
            oldAudio.reset();
        }
        check (! analysisLifetime.expired() && ! audioLifetime.expired(),
               "analysis and source replacement defer final release off the audio thread");
        retirement.setRefinedAnalysis ({});
        retirement.setLoadedAudio ({});
        check (analysisLifetime.expired() && audioLifetime.expired(),
               "retired analysis and source are reclaimed on the next publication");
    }
    const int droppedBeforeSoak = proc->getDroppedBufferCount();
    const int deadlineBeforeSoak = proc->getAudioDeadlineMissCount();
    const int recorderBeforeSoak = proc->getRecorderDroppedBlockCount();

    std::atomic<bool> stop { false };
    std::atomic<int>  mutations { 0 };

    // Churn the channel list from another thread so the snapshot swap is under load
    // while the render path is forbidden from allocating.
    std::thread churn ([&]
    {
        while (! stop.load (std::memory_order_relaxed))
        {
            const int idx = proc->addChannel (ChannelType::input);
            if (idx >= 0) { mutations.fetch_add (1); proc->removeChannel (idx); }
            if (soakSeconds > 0)
                std::this_thread::sleep_for (std::chrono::milliseconds (1));
            else
                std::this_thread::yield();
        }
    });

    const int kBlocks = soakSeconds > 0 ? (int) (soakSeconds * sr / blockSize) : 3000;
    std::vector<double> callbackMs ((size_t) kBlocks);
    std::vector<double> callbackCpuMs ((size_t) kBlocks, 0.0);
    const auto threadCpuMs = [] () noexcept
    {
#if JUCE_WINDOWS
        FILETIME created {}, exited {}, kernel {}, user {};
        if (::GetThreadTimes (::GetCurrentThread(), &created, &exited, &kernel, &user))
        {
            const auto ticks = [] (FILETIME t) { return ((juce::uint64) t.dwHighDateTime << 32) | t.dwLowDateTime; };
            return (double) (ticks (kernel) + ticks (user)) / 10000.0;   // 100 ns units
        }
#elif defined(CLOCK_THREAD_CPUTIME_ID)
        timespec value {};
        if (clock_gettime (CLOCK_THREAD_CPUTIME_ID, &value) == 0)
            return value.tv_sec * 1000.0 + value.tv_nsec / 1000000.0;
#endif
        return 0.0;
    };
    int silentBlocks = 0;
    int nonFiniteSamples = 0;
    float minimumBlockPeak = std::numeric_limits<float>::max();
    double maxWakeLatenessMs = 0.0;
    int lateWakeups = 0;
    proc->setPerformanceSafeMode (true);
    check (proc->isPerformanceSafeMode(), "performance SAFE mode entered");
    const auto renderBlocks = [&]
    {
      const auto blockPeriod = std::chrono::duration_cast<std::chrono::steady_clock::duration> (
          std::chrono::duration<double> (blockSize / sr));
      auto nextWake = std::chrono::steady_clock::now();
      for (int i = 0; i < kBlocks; ++i)
    {
        if (soakSeconds > 0)
        {
            const double lateMs = std::chrono::duration<double, std::milli> (
                std::chrono::steady_clock::now() - nextWake).count();
            maxWakeLatenessMs = juce::jmax (maxWakeLatenessMs, lateMs);
            if (lateMs > blockSize * 1000.0 / sr) ++lateWakeups;
        }
        if (i == kBlocks / 2)
            proc->setPerformanceSafeMode (false);
        buf.clear();
        const double cpuStart = threadCpuMs();
        const double callbackStart = juce::Time::getMillisecondCounterHiRes();
        {
            rtcheck::ScopedArm arm;  // only this thread, only processBlock
            proc->processBlock (buf, midi);
        }
        callbackMs[(size_t) i] = juce::Time::getMillisecondCounterHiRes() - callbackStart;
        callbackCpuMs[(size_t) i] = threadCpuMs() - cpuStart;

        // The isolated ChannelGraph contract proves sample-exact continuity, but
        // the product gate must also prove that the complete processor does not
        // emit a silent or corrupt block while snapshots are being replaced.
        const float peak = buf.getMagnitude (0, 0, blockSize);
        minimumBlockPeak = juce::jmin (minimumBlockPeak, peak);
        if (! std::isfinite (peak) || peak < 1.0e-5f)
            ++silentBlocks;
        for (int ch = 0; ch < buf.getNumChannels(); ++ch)
        {
            const auto* samples = buf.getReadPointer (ch);
            for (int sample = 0; sample < blockSize; ++sample)
                if (! std::isfinite (samples[sample]))
                    ++nonFiniteSamples;
        }
        if (soakSeconds > 0)
        {
            // Do not burst-render an accumulated backlog after OS sleep/stalls:
            // it creates artificial recorder overflows unlike paced device I/O.
            // The missed wakeups are still reported and FAIL the timing gate.
            nextWake += blockPeriod;
            if (nextWake < std::chrono::steady_clock::now())
                nextWake = std::chrono::steady_clock::now() + blockPeriod;
            std::this_thread::sleep_until (nextWake);
        }
      }
    };
    if (audioPriority)
    {
        struct AudioSimulationThread final : juce::Thread
        {
            explicit AudioSimulationThread (std::function<void()> fn)
                : juce::Thread ("StemDeck audio-priority qualification"), render (std::move (fn)) {}
            void run() override { render(); }
            std::function<void()> render;
        } audioThread (renderBlocks);
        const bool started = audioThread.startRealtimeThread (juce::Thread::RealtimeOptions {}
            .withPeriodMs (blockSize * 1000.0 / sr)
            .withProcessingTimeMs (2.0)
            .withMaximumProcessingTimeMs (blockSize * 1000.0 / sr));
        check (started, "audio-priority simulation thread started (not a physical interface)");
        if (started) audioThread.waitForThreadToExit (-1);
    }
    else renderBlocks();

    stop.store (true);
    churn.join();

    // Exercise grid replacement deterministically, rather than relying on the
    // background analysis completing during a particular stress-test block.
    // Each new tempo causes the render body to replace its held grid. Neither
    // the old grid vectors nor its shared ownership block may be freed here.
    {
        TrackDeckBody gridBody;
        gridBody.prepare (sr, blockSize, 2);
        const auto audio = proc->deckAt (0).getLoadedAudio();
        check (audio != nullptr, "grid reclamation fixture has audio");
        if (audio != nullptr)
        {
            gridBody.deckPlayer().setLoadedAudio (audio);
            BlockContext context;
            context.numSamples = blockSize;
            context.transport.bpm = 120;
            context.midi = &midi;
            gridBody.processInto (buf, context); // initialise lazy DSP outside guard
            for (int revision = 0; revision < 12; ++revision)
            {
                gridBody.params.bpm = 120.0f + (float) revision;
                gridBody.publishGridForAnalysis (audio->analysis, audio.get(), nullptr,
                    gridBody.params.bpm, 0, 0, 0, 0);
                rtcheck::ScopedArm arm;
                gridBody.processInto (buf, context);
            }
        }
    }
    if (soakSeconds > 0)
    {
        std::cout << "  scheduler_late_wakeups=" << lateWakeups
                  << " max_wake_lateness_ms=" << maxWakeLatenessMs << std::endl;
        check (lateWakeups == 0, "paced thread wakes within one audio-block deadline");
        std::cout << "  paced recording dropped-buffer/deadline counter delta "
                  << proc->getDroppedBufferCount() - droppedBeforeSoak << std::endl;
        std::cout << "  callback_deadlines=" << proc->getAudioDeadlineMissCount() - deadlineBeforeSoak
                  << " recorder_dropped_blocks=" << proc->getRecorderDroppedBlockCount() - recorderBeforeSoak
                  << std::endl;
        check (proc->getDroppedBufferCount() == droppedBeforeSoak,
               "paced recording has no additional dropped buffers or audio deadline misses");
    }
    proc->stopMasterRecording();
    if (soakSeconds > 0)
        check (proc->getRecorderDroppedBlockCount() == recorderBeforeSoak,
               "recorders drain and finalise without additional drops or write faults");
    check (! proc->isPerformanceSafeMode(), "performance SAFE mode exited");

    const int v = rtcheck::violations.load();
    const int b = rtcheck::violationBytes.load();

    std::cout << "  " << kBlocks << " blocks rendered, "
              << mutations.load() << " concurrent channel add/removes" << std::endl;

    check (v == 0, v == 0 ? "zero allocations on the audio thread"
                          : "audio thread allocated " + juce::String (v) + " time(s), "
                            + juce::String (b) + " bytes");
    check (rtcheck::deallocations.load() == 0,
           "audio-thread heap deallocations: " + juce::String (rtcheck::deallocations.load()));
    check (silentBlocks == 0,
           silentBlocks == 0
               ? "no silent output blocks during full-processor channel churn"
               : juce::String (silentBlocks) + " silent output block(s) during channel churn");
    check (nonFiniteSamples == 0,
           nonFiniteSamples == 0
               ? "all full-processor output samples remain finite"
               : juce::String (nonFiniteSamples) + " non-finite output sample(s)");
    std::cout << "  minimum rendered block peak " << minimumBlockPeak << std::endl;
    const double blockBudgetMs = blockSize * 1000.0 / sr;
    for (int i = 0; i < kBlocks; ++i)
        if (callbackMs[(size_t) i] > blockBudgetMs)
            std::cout << "  OVERRUN at_seconds=" << i * blockSize / sr
                      << " wall_ms=" << callbackMs[(size_t) i]
                      << " thread_cpu_ms=" << callbackCpuMs[(size_t) i] << std::endl;
    std::sort (callbackMs.begin(), callbackMs.end());
    const auto timedOverruns = std::count_if (callbackMs.begin(), callbackMs.end(),
        [blockBudgetMs] (double ms) { return ms > blockBudgetMs; });
    std::cout << "  independently timed callback overruns " << timedOverruns
              << " (timing includes OS preemption; this harness is not a hardware audio callback)"
              << std::endl;
    std::cout << "  callback milliseconds: p50=" << callbackMs[callbackMs.size() / 2]
              << " p99=" << callbackMs[(callbackMs.size() - 1) * 99 / 100]
              << " max=" << callbackMs.back()
              << " block budget=" << blockSize * 1000.0 / sr << std::endl;

    // Symbolise the captured stacks, skipping the operator-new frames themselves.
    for (int t = 0; t < rtcheck::tracesTaken && t < 4; ++t)
    {
        std::cout << "\n  --- heap operation site #" << (t + 1) << " ---" << std::endl;
       #if JUCE_WINDOWS
        for (int f = 1; f < rtcheck::traceDepth[t] && f < 12; ++f)
            std::cout << "    " << rtcheck::traces[t][f] << std::endl;   // look these up in the debugger
       #else
        if (char** syms = backtrace_symbols (rtcheck::traces[t], rtcheck::traceDepth[t]))
        {
            for (int f = 1; f < rtcheck::traceDepth[t] && f < 12; ++f)
                std::cout << "    " << syms[f] << std::endl;
            std::free (syms);
        }
       #endif
    }

    std::cout << (failures == 0 ? "RTSAFETY_OK" : "RTSAFETY_FAILED") << std::endl;
    if (failures == 0) recordingDir.deleteRecursively(); // only this run's generated fixture
    else std::cout << "Failed take retained: " << recordingDir.getFullPathName() << std::endl;
    std::cout.flush();
    std::_Exit (failures == 0 ? 0 : 1);
}
