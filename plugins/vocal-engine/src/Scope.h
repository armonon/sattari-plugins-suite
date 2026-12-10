// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

// The Scope: a two-trace oscilloscope of the input (dry) and what the plugin outputs.
//
// Accuracy rules this file keeps:
//  - Both traces are captured on the audio thread at the same sample, after the dry signal
//    has been delayed by the latency the plugin reports, so a sample on one trace and the
//    sample directly above or below it on the other left the host at the same moment.
//  - The traces are the mono sum (L+R)/2 of each signal, in full-scale units (1.0 = 0 dBFS).
//  - The timebase is exact: one division is sampleRate * ms / 1000 samples.
//  - When a pixel column covers several samples it is drawn as the min..max of those samples,
//    so a one-sample peak is never dropped; when it covers less than one sample the trace is
//    linearly interpolated between real samples.
//  - The trigger is a rising zero crossing located to a fraction of a sample.
//  - Readouts are measured from the same captured samples that are drawn.

#include <juce_core/juce_core.h>
#include <sattari_audio_core/SattariPitchDetector.h>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <memory>
#include <vector>

namespace ve::scope
{
// ---- Capture: single writer (audio thread), any number of readers (message thread) ----
class Tap
{
public:
    // 2^17 samples: 1.36 s at 96 kHz, enough for the slowest timebase plus its trigger search.
    static constexpr int capacity = 1 << 17;

    Tap() : dry (new std::atomic<float>[capacity]), out (new std::atomic<float>[capacity])
    {
        for (std::size_t i = 0; i < (std::size_t) capacity; ++i) { dry[i].store (0.0f, std::memory_order_relaxed); out[i].store (0.0f, std::memory_order_relaxed); }
    }

    // Audio thread. No locks, no allocation.
    void push (float drySample, float outSample) noexcept
    {
        const auto w = written.load (std::memory_order_relaxed);
        dry[(std::size_t) (w & mask)].store (drySample, std::memory_order_relaxed);
        out[(std::size_t) (w & mask)].store (outSample, std::memory_order_relaxed);
        written.store (w + 1, std::memory_order_release);
    }

    std::uint64_t samplesWritten() const noexcept { return written.load (std::memory_order_acquire); }

    // True when samples from index `start` on cannot have been overwritten, given that the
    // writer's next index is `writeIndex`. The writer stores sample w before it publishes
    // w + 1, so the sample being written right now (writeIndex) may already be in the slot of
    // writeIndex - capacity.
    static bool intact (std::uint64_t start, std::uint64_t writeIndex) noexcept
    {
        return writeIndex < start + (std::uint64_t) capacity;
    }

    // Copies the newest `count` samples of both traces, oldest first. Returns false (and the
    // copy must not be used) when fewer have been written or the writer lapped the copy.
    bool copyLatest (float* dryOut, float* outOut, int count) const
    {
        if (count <= 0 || count > capacity - 4096) return false;
        const auto end = written.load (std::memory_order_acquire);
        if (end < (std::uint64_t) count) return false;
        const auto start = end - (std::uint64_t) count;
        for (int i = 0; i < count; ++i)
        {
            const auto slot = (std::size_t) ((start + (std::uint64_t) i) & mask);
            dryOut[i] = dry[slot].load (std::memory_order_relaxed);
            outOut[i] = out[slot].load (std::memory_order_relaxed);
        }
        std::atomic_thread_fence (std::memory_order_acquire);
        return intact (start, written.load (std::memory_order_relaxed));
    }

private:
    static constexpr std::uint64_t mask = (std::uint64_t) capacity - 1;
    std::unique_ptr<std::atomic<float>[]> dry, out;
    std::atomic<std::uint64_t> written { 0 };
};

// ---- Timebase and vertical scale ----
inline constexpr int divisionsX = 10, divisionsY = 8;
inline constexpr double timebasesMs[] = { 0.5, 1.0, 2.0, 5.0, 10.0, 20.0, 50.0 };
inline constexpr float scalesFs[] = { 0.05f, 0.1f, 0.25f, 0.5f };   // full scale per division

inline double samplesPerDivision (double sampleRate, double msPerDiv) { return sampleRate * msPerDiv / 1000.0; }
inline double windowSamples (double sampleRate, double msPerDiv) { return samplesPerDivision (sampleRate, msPerDiv) * divisionsX; }

// Vertical pixel of a sample value: centre line at height / 2, `fsPerDiv` per division.
inline float valueToY (float value, float fsPerDiv, float height)
{
    const float pxPerDiv = height / (float) divisionsY;
    return height * 0.5f - value / fsPerDiv * pxPerDiv;
}

// Linear interpolation between real samples at a fractional index (clamped to the data).
inline float sampleAt (const float* x, int n, double index)
{
    if (n <= 0) return 0.0f;
    if (index <= 0.0) return x[0];
    if (index >= (double) (n - 1)) return x[n - 1];
    const int i = (int) index;
    const float f = (float) (index - (double) i);
    return x[i] + f * (x[i + 1] - x[i]);
}

// ---- Trigger ----
// The latest rising crossing of zero at or before `latest` (a sample index), where the signal
// first fell below -hysteresis: a ripple around zero cannot fire it. Returns the crossing as a
// fractional sample index, or -1 when there is none.
inline double findRisingTrigger (const float* x, int n, int latest, float hysteresis)
{
    latest = juce::jlimit (1, n - 1, latest);
    for (int i = latest; i >= 1; --i)
    {
        if (! (x[i - 1] < 0.0f && x[i] >= 0.0f)) continue;
        // The signal must have gone below -hysteresis since the previous crossing.
        bool armed = false;
        for (int j = i - 1; j >= 0 && x[j] < 0.0f; --j)
            if (x[j] <= -hysteresis) { armed = true; break; }
        if (! armed) continue;
        const float a = x[i - 1], b = x[i];
        return (double) (i - 1) + (double) (-a / (b - a));
    }
    return -1.0;
}

// ---- Levels ----
struct Levels
{
    float peak = 0.0f, rms = 0.0f;
    float peakDb() const { return peak > 1.0e-9f ? 20.0f * std::log10 (peak) : -180.0f; }
    float rmsDb() const  { return rms > 1.0e-9f ? 20.0f * std::log10 (rms) : -180.0f; }
    float crestDb() const { return rms > 1.0e-9f ? 20.0f * std::log10 (peak / rms) : 0.0f; }
    bool hasSignal() const { return rmsDb() > -60.0f; }
};

inline Levels measure (const float* x, int n)
{
    Levels l;
    double sum = 0.0;
    for (int i = 0; i < n; ++i)
    {
        l.peak = std::max (l.peak, std::abs (x[i]));
        sum += (double) x[i] * x[i];
    }
    l.rms = n > 0 ? (float) std::sqrt (sum / n) : 0.0f;
    return l;
}

// ---- Columns ----
// One pixel column of the trace: the min and max of every sample it covers (samplesPerPixel
// >= 1), or the interpolated value at the column's left edge (samplesPerPixel < 1).
struct Column { float lo = 0.0f, hi = 0.0f; };

inline void columns (const float* x, int n, double start, double samplesPerPixel, int width, std::vector<Column>& out)
{
    out.resize ((size_t) std::max (0, width));
    for (int c = 0; c < width; ++c)
    {
        const double a = start + c * samplesPerPixel, b = a + samplesPerPixel;
        Column col;
        col.lo = col.hi = sampleAt (x, n, a);
        if (samplesPerPixel >= 1.0)
        {
            const float end = sampleAt (x, n, b);
            col.lo = std::min (col.lo, end); col.hi = std::max (col.hi, end);
            for (int i = (int) std::ceil (a); i < b && i < n; ++i)
                if (i >= 0) { col.lo = std::min (col.lo, x[i]); col.hi = std::max (col.hi, x[i]); }
        }
        out[(size_t) c] = col;
    }
}

// ---- Pitch ----
struct Pitch
{
    float hz = 0.0f;
    int note = -1;          // nearest MIDI note
    float cents = 0.0f;     // from that note, A4 = 440 Hz
    bool valid() const { return note >= 0; }
};

inline juce::String noteName (int midi)
{
    static const char* names[] = { "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B" };
    return midi < 0 ? juce::String ("-") : juce::String (names[midi % 12]) + juce::String (midi / 12 - 1);
}

// YIN on the newest window of `x` (the detector's own window length, about 45 ms).
class PitchReader
{
public:
    void prepare (double sampleRate)
    {
        if (std::abs (sampleRate - rate) < 0.5) return;
        rate = sampleRate;
        detector.prepare (sampleRate, 60.0f, 1200.0f);
    }
    int windowLength() const { return detector.windowLength(); }
    Pitch read (const float* x, int n)
    {
        Pitch p;
        const int len = detector.windowLength();
        if (len <= 0 || n < len) return p;
        detector.reset();
        detector.pushBlock (x + (n - len), len);
        const auto r = detector.analyse();
        if (! r.voiced || r.frequencyHz <= 0.0f) return p;
        p.hz = r.frequencyHz;
        const float midi = 69.0f + 12.0f * std::log2 (p.hz / 440.0f);
        p.note = juce::jlimit (0, 127, (int) std::lround (midi));
        p.cents = (midi - (float) p.note) * 100.0f;
        return p;
    }

private:
    sattari::dsp::PitchDetector detector;
    double rate = 0.0;
};

// ---- One frame: what the panel draws ----
struct Frame
{
    std::vector<float> dry, out;   // window + margin, oldest first
    double triggerAt = 0.0;        // first drawn sample (fractional index into dry / out)
    double span = 0.0;             // samples across the screen
    bool triggered = false;
    Levels dryLevels, outLevels;   // over the last 300 ms
    Pitch dryPitch, outPitch;
};

enum class TriggerSource { Dry, Output, Free };

// Fills `f` from the tap. Returns false when no complete frame is available yet.
inline bool capture (const Tap& tap, double sampleRate, double msPerDiv, TriggerSource source, PitchReader& pitch, Frame& f)
{
    if (sampleRate <= 0.0) return false;
    pitch.prepare (sampleRate);
    f.span = windowSamples (sampleRate, msPerDiv);
    const int levelSamples = (int) (sampleRate * 0.3);
    const int margin = (int) std::ceil (sampleRate / 60.0) * 2 + 2;   // two periods of 60 Hz to find a trigger
    const int total = std::max ({ (int) std::ceil (f.span) + margin, levelSamples, pitch.windowLength() });
    if (total > Tap::capacity - 4096) return false;
    f.dry.resize ((size_t) total);
    f.out.resize ((size_t) total);
    if (! tap.copyLatest (f.dry.data(), f.out.data(), total)) return false;

    f.dryLevels = measure (f.dry.data() + total - levelSamples, levelSamples);
    f.outLevels = measure (f.out.data() + total - levelSamples, levelSamples);
    f.dryPitch = f.dryLevels.hasSignal() ? pitch.read (f.dry.data(), total) : Pitch {};
    f.outPitch = f.outLevels.hasSignal() ? pitch.read (f.out.data(), total) : Pitch {};

    const int latestStart = total - (int) std::ceil (f.span) - 1;
    f.triggered = false;
    f.triggerAt = (double) latestStart;
    if (source != TriggerSource::Free)
    {
        const auto& x = source == TriggerSource::Dry ? f.dry : f.out;
        const auto& lv = source == TriggerSource::Dry ? f.dryLevels : f.outLevels;
        if (lv.hasSignal())
        {
            const double t = findRisingTrigger (x.data(), total, latestStart, 0.25f * lv.peak);
            if (t >= 0.0 && t >= (double) latestStart - margin) { f.triggerAt = t; f.triggered = true; }
        }
    }
    return true;
}
} // namespace ve::scope
