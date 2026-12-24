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
#include <array>
#include <algorithm>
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

    // Copies `count` samples of both traces starting at absolute index `start`. Returns false
    // when they are not all written yet or the writer lapped the copy.
    bool copyRange (std::uint64_t start, float* dryOut, float* outOut, int count) const
    {
        if (count <= 0 || count > capacity - 4096) return false;
        const auto end = written.load (std::memory_order_acquire);
        if (start + (std::uint64_t) count > end || ! intact (start, end)) return false;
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
    float cents = 0.0f;     // from that note, on the reader's concert pitch (A4 = 440 Hz unless set)
    float midi = 0.0f;      // fractional MIDI note on that concert pitch
    bool valid() const { return note >= 0; }
};

inline juce::String noteName (int midi)
{
    static const char* names[] = { "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B" };
    return midi < 0 ? juce::String ("-") : juce::String (names[midi % 12]) + juce::String (midi / 12 - 1);
}

// YIN on the newest window of `x`: the detector's own window, 45 ms rounded up to a power of
// two (4096 samples, 85 ms, at 48 kHz).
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
    void setReference (double a4Hz) { reference = juce::jlimit (400.0, 480.0, a4Hz); }
    double getReference() const { return reference; }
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
        const float midi = 69.0f + 12.0f * std::log2 (p.hz / (float) reference);
        p.midi = midi;
        p.note = juce::jlimit (0, 127, (int) std::lround (midi));
        p.cents = (midi - (float) p.note) * 100.0f;
        return p;
    }

private:
    sattari::dsp::PitchDetector detector;
    double rate = 0.0, reference = 440.0;
};

// Cents from the nearest note whose pitch class (C..B) is enabled, for a fractional MIDI
// note. 0 when no class is enabled.
inline float centsOffScale (float midi, const std::array<bool, 12>& enabled)
{
    float best = 0.0f;
    bool any = false;
    const int centre = (int) std::lround (midi);
    for (int n = centre - 12; n <= centre + 12; ++n)
        if (enabled[(size_t) (((n % 12) + 12) % 12)])
        {
            const float d = std::abs (midi - (float) n) * 100.0f;
            if (! any || d < best) { best = d; any = true; }
        }
    return any ? best : 0.0f;
}

// ---- Pitch view: measured pitch of both traces over the last few seconds ----
// One point every 10 ms, at absolute sample positions (multiples of the hop), each measured by
// YIN on the window that ends there, on the same aligned traces the waveform view draws.
// A point is unvoiced (-1) when its window is below -50 dBFS RMS or YIN finds no pitch.
class PitchTrail
{
public:
    static constexpr int points = 400;   // 4 s at 10 ms
    struct Point { float in = -1.0f, out = -1.0f; std::uint64_t at = 0; };

    void update (const Tap& tap, double sampleRate)
    {
        if (sampleRate <= 0.0) return;
        if (std::abs (sampleRate - rate) >= 0.5)
        {
            rate = sampleRate;
            reader.prepare (rate);
            hop = (std::uint64_t) std::lround (rate * 0.01);
            window = reader.windowLength();
            dry.assign ((size_t) window, 0.0f);
            out.assign ((size_t) window, 0.0f);
            clear();
        }
        const auto end = tap.samplesWritten();
        const auto span = hop * (std::uint64_t) points;
        // First call, or far behind (the panel was hidden): start a fresh window of points.
        if (next == 0 || end > next + span)
        {
            clear();
            std::uint64_t first = end > span ? end - span : 0;
            first = (first / hop + 1) * hop;
            next = std::max<std::uint64_t> (first, ((std::uint64_t) window / hop + 1) * hop);
        }
        while (next <= end)
        {
            Point p;
            p.at = next;
            if (tap.copyRange (next - (std::uint64_t) window, dry.data(), out.data(), window))
            {
                p.in = measure (dry.data());
                p.out = measure (out.data());
            }
            push (p);
            next += hop;
        }
    }

    void setReference (double a4Hz) { reader.setReference (a4Hz); }
    double reference() const { return reader.getReference(); }
    int size() const { return count; }
    // Oldest first: i = 0 .. size() - 1.
    const Point& at (int i) const { return ring[(size_t) ((head + points - count + i) % points)]; }
    std::uint64_t hopSamples() const { return hop; }

    // Mean cents from the nearest enabled note over the voiced points of the last `seconds`.
    struct Deviation { float in = -1.0f, out = -1.0f; int inPoints = 0, outPoints = 0; };
    Deviation deviation (const std::array<bool, 12>& enabled, double seconds) const
    {
        Deviation d;
        double si = 0.0, so = 0.0;
        const int want = std::min (count, (int) std::lround (seconds * 100.0));
        for (int i = count - want; i < count; ++i)
        {
            const auto& p = at (i);
            if (p.in >= 0.0f) { si += centsOffScale (p.in, enabled); ++d.inPoints; }
            if (p.out >= 0.0f) { so += centsOffScale (p.out, enabled); ++d.outPoints; }
        }
        if (d.inPoints > 0) d.in = (float) (si / d.inPoints);
        if (d.outPoints > 0) d.out = (float) (so / d.outPoints);
        return d;
    }

    void clear() { count = 0; head = 0; next = 0; }

private:
    float measure (const float* x)
    {
        const auto l = scope::measure (x, window);
        if (l.rmsDb() < -50.0f) return -1.0f;
        const auto p = reader.read (x, window);
        return p.valid() ? p.midi : -1.0f;
    }
    void push (const Point& p)
    {
        ring[(size_t) head] = p;
        head = (head + 1) % points;
        count = std::min (count + 1, points);
    }

    PitchReader reader;
    std::array<Point, points> ring {};
    std::vector<float> dry, out;
    double rate = 0.0;
    std::uint64_t hop = 480, next = 0;
    int window = 0, head = 0, count = 0;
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
// readPitch false keeps f's previous pitch readings (the pitch analysis is most of the cost;
// a live view can read pitch a few times a second and the waveform every frame).
inline bool capture (const Tap& tap, double sampleRate, double msPerDiv, TriggerSource source, PitchReader& pitch, Frame& f, bool readPitch = true)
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
    if (readPitch || ! f.dryLevels.hasSignal()) f.dryPitch = f.dryLevels.hasSignal() ? pitch.read (f.dry.data(), total) : Pitch {};
    if (readPitch || ! f.outLevels.hasSignal()) f.outPitch = f.outLevels.hasSignal() ? pitch.read (f.out.data(), total) : Pitch {};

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
