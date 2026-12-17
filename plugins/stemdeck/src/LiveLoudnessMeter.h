#pragma once

// LiveLoudnessMeter — BS.1770-4 / EBU R128 loudness and true peak of the master, on a
// WORKER THREAD.
//
// The audio callback only push()es the master buffer into a lock-free FIFO. The
// worker runs the same LoudnessAnalyzer as the export path (LoudnessMeter.h), so the
// master page and an export aimed at a loudness read the same numbers. Results are
// atomics the UI reads at its own rate. resetIntegration() asks the worker to start
// over (integrated, range, highest true peak); it takes no lock.

#include "LoudnessMeter.h"
#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_core/juce_core.h>
#include <atomic>
#include <array>
#include <cmath>

namespace stemdeck
{

class LiveLoudnessMeter : private juce::Thread
{
public:
    LiveLoudnessMeter() : juce::Thread ("Songboard LUFS") {}
    ~LiveLoudnessMeter() override { stop(); }

    void prepare (double sr, int /*numChannels*/)
    {
        stop();
        analyzer.prepare (sr);
        ring.setSize (2, kFifoCap);
        ring.clear();
        fifo.setTotalSize (kFifoCap);
        fifo.reset();
        publishSilence();
        resetRequested.store (false);
        startThread (juce::Thread::Priority::low);
    }

    // Never kills the thread. stopThread (1500) used to, when the low-priority thread
    // was starved past 1.5 s on a loaded machine (2026-12-13, under load 80-130): a
    // thread cancelled in its wait dies holding the event's mutex, and pthread_cancel
    // is deferred, so it could die after this object was freed and lock a mutex now
    // owned by a new processor. The next push and the new thread then waited forever
    // (a 70-minute hang in StemDeckAnalysisHold). run() checks for exit every
    // kChunk samples, so this wait is bounded by one chunk of analysis.
    void stop()
    {
        signalThreadShouldExit();
        notify();
        waitForThreadToExit (-1);
    }

    // Audio thread — RT-safe: no locks, no allocation, just a ring-buffer copy.
    void push (const juce::AudioBuffer<float>& master) noexcept
    {
        const int n = master.getNumSamples();
        if (n <= 0 || master.getNumChannels() <= 0) return;

        int s1, n1, s2, n2;
        fifo.prepareToWrite (n, s1, n1, s2, n2);
        auto blit = [&] (int dst, int src, int cnt)
        {
            for (int c = 0; c < 2; ++c)
                ring.copyFrom (c, dst, master, juce::jmin (c, master.getNumChannels() - 1), src, cnt);
        };
        if (n1 > 0) blit (s1, 0, n1);
        if (n2 > 0) blit (s2, n1, n2);
        fifo.finishedWrite (n1 + n2);
        if (n1 + n2 < n) dropped.fetch_add (n - n1 - n2, std::memory_order_relaxed);
        // No notify() here: it locks the event's mutex, which the audio thread must
        // never do. The analysis thread polls every kPollMs instead.
    }

    void resetIntegration() noexcept
    {
        resetRequested.store (true);
        integrated.store (LoudnessAnalyzer::kSilent);
        range.store (0.0);
        truePeakMax.store (LoudnessAnalyzer::kSilent);
        notify();
    }

    double getIntegratedLufs() const noexcept   { return integrated.load (std::memory_order_relaxed); }
    double getMomentaryLufs()  const noexcept   { return momentary.load  (std::memory_order_relaxed); }
    double getShortTermLufs()  const noexcept   { return shortTerm.load  (std::memory_order_relaxed); }
    double getLoudnessRange()  const noexcept   { return range.load      (std::memory_order_relaxed); }
    // Highest true peak since the last reset (dBTP).
    double getTruePeakMaxDb()  const noexcept   { return truePeakMax.load (std::memory_order_relaxed); }
    // Recent true peak per channel, linear, with a fall-back of about 20 dB/s.
    float  getTruePeakNow (int ch) const noexcept { return tpNow[(size_t) juce::jlimit (0, 1, ch)].load (std::memory_order_relaxed); }
    // Kept for older readers: the recent true peak of the louder channel, in dB.
    double getPeakDb() const noexcept
    {
        const float v = juce::jmax (getTruePeakNow (0), getTruePeakNow (1));
        return v > 0.0f ? 20.0 * std::log10 ((double) v) : LoudnessAnalyzer::kSilent;
    }
    int pendingSamples() const noexcept { return fifo.getNumReady(); }
    int getDroppedSamples() const noexcept { return dropped.load (std::memory_order_relaxed); }

private:
    void publishSilence() noexcept
    {
        integrated.store (LoudnessAnalyzer::kSilent);
        momentary.store (LoudnessAnalyzer::kSilent);
        shortTerm.store (LoudnessAnalyzer::kSilent);
        range.store (0.0);
        truePeakMax.store (LoudnessAnalyzer::kSilent);
        for (auto& t : tpNow) t.store (0.0f);
    }

    void run() override
    {
        double lastPublish = juce::Time::getMillisecondCounterHiRes();
        std::array<float, 2> held { 0.0f, 0.0f };
        while (! threadShouldExit())
        {
            if (resetRequested.exchange (false))
                analyzer.reset();   // momentary and short-term refill within 0.4 s / 3 s
            const int ready = fifo.getNumReady();
            if (ready <= 0)
            {
                // Out of audio: publish the slow figures now, or the last 250 ms of
                // a run would never reach the page (nothing else wakes the update).
                if (integratedStale) publishIntegrated (juce::Time::getMillisecondCounterHiRes());
                wait (kPollMs);
                continue;
            }

            int s1, n1, s2, n2;
            fifo.prepareToRead (juce::jmin (ready, kChunk), s1, n1, s2, n2);   // bounded, so exit is prompt
            auto chew = [&] (int src, int cnt)
            {
                const float* p[2] { ring.getReadPointer (0, src), ring.getReadPointer (1, src) };
                analyzer.process (p, 2, cnt);
            };
            if (n1 > 0) chew (s1, n1);
            if (n2 > 0) chew (s2, n2);
            fifo.finishedRead (n1 + n2);

            momentary.store (analyzer.momentaryLufs(), std::memory_order_relaxed);
            shortTerm.store (analyzer.shortTermLufs(), std::memory_order_relaxed);
            truePeakMax.store (analyzer.truePeakDb(), std::memory_order_relaxed);

            const double now = juce::Time::getMillisecondCounterHiRes();
            const double elapsed = juce::jmax (0.0, now - lastPublish);
            const float fall = (float) std::pow (10.0, -20.0 * elapsed / 1000.0 / 20.0);   // 20 dB/s
            for (int c = 0; c < 2; ++c)
            {
                held[(size_t) c] = juce::jmax (analyzer.takeTruePeakNow (c), held[(size_t) c] * fall);
                tpNow[(size_t) c].store (held[(size_t) c], std::memory_order_relaxed);
            }
            integratedStale = true;
            if (now - lastIntegrated >= 250.0) publishIntegrated (now);
            lastPublish = now;
        }
    }

    void publishIntegrated (double now) noexcept
    {
        lastIntegrated = now;
        integratedStale = false;
        integrated.store (analyzer.integratedLufs(), std::memory_order_relaxed);
        range.store (analyzer.loudnessRange(), std::memory_order_relaxed);
    }

    static constexpr int kFifoCap = 1 << 16;   // 65536 samples (~1.5 s at 44.1 kHz)
    static constexpr int kChunk = 4096;         // most samples analysed between exit checks
    static constexpr int kPollMs = 10;          // how often the thread looks for new audio
    juce::AbstractFifo fifo { kFifoCap };
    juce::AudioBuffer<float> ring;
    LoudnessAnalyzer analyzer;                 // worker thread only
    double lastIntegrated = 0.0;
    bool integratedStale = false;              // worker thread only

    std::atomic<bool> resetRequested { false };
    std::atomic<int> dropped { 0 };
    std::atomic<double> integrated { LoudnessAnalyzer::kSilent }, momentary { LoudnessAnalyzer::kSilent },
                        shortTerm { LoudnessAnalyzer::kSilent }, range { 0.0 }, truePeakMax { LoudnessAnalyzer::kSilent };
    std::array<std::atomic<float>, 2> tpNow {};

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (LiveLoudnessMeter)
};

} // namespace stemdeck
