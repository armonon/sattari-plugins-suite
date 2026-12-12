#pragma once

// LoopExtension — extend a captured Session loop region past what was performed.
//
// A Session clip that loops on the project grid prints audio that repeats
// exactly once per cycle (lengthBeats at the project tempo). So the audio that
// "would have played" if the clip had been left running longer is the print's
// own last cycle, repeated. This writes that file: the performed region, then
// as many repeats of its final cycle as the new length needs.
//
// Any period-long window of a periodic signal tiles seamlessly, so the cycle
// need not start on the launch beat; it only has to be one whole period, which
// is why the region must have run at least one full cycle.
//
// The period is fractional in samples (2 s at 44.1 kHz is exact, 4 beats at 126
// BPM is not), so repeats are read with linear interpolation at exact
// fractional positions. Rounding the period instead drifts half a sample per
// cycle against the grid.
//
// What this does NOT do: re-render from the source track. Knob moves made
// during the last performed cycle repeat with it, and a one-shot or song
// region cannot be extended this way at all. That needs an offline re-render
// from the intent stream.
//
// Message thread / worker only: file I/O. Streams in chunks, so only one cycle
// is ever held in memory.

#include <juce_audio_formats/juce_audio_formats.h>
#include <cmath>
#include <memory>

namespace stemdeck::loopext
{

// True when [regionStart, recordedEnd) holds at least one whole cycle.
inline bool canExtend (double regionStart, double recordedEnd, double periodSeconds) noexcept
{
    return periodSeconds > 0.0 && recordedEnd - regionStart >= periodSeconds - 1.0e-6;
}

// dest = src[regionStart, recordedEnd) + repeats of src[recordedEnd - period, recordedEnd),
// The caller checks canExtend() against the PERFORMED start first.
// newLengthSeconds long in total. All times in seconds of the source file.
inline bool write (juce::AudioFormatManager& formats, const juce::File& src,
                   double regionStart, double recordedEnd, double periodSeconds,
                   double newLengthSeconds, const juce::File& dest)
{
    // The cycle is [recordedEnd - period, recordedEnd); the caller guarantees it
    // lies inside the performed span (canExtend on the PERFORMED start). The copy
    // may begin later than that, if the region's in-point was trimmed.
    if (periodSeconds <= 0.0 || recordedEnd - periodSeconds < -1.0e-9 || regionStart > recordedEnd
        || newLengthSeconds <= 0.0)
        return false;
    std::unique_ptr<juce::AudioFormatReader> reader { formats.createReaderFor (src) };
    if (reader == nullptr || reader->sampleRate <= 0.0 || reader->numChannels == 0)
        return false;

    const double sr = reader->sampleRate;
    const int channels = (int) reader->numChannels;
    const auto s0 = (juce::int64) std::llround (regionStart * sr);
    const auto e  = juce::jmin ((juce::int64) std::llround (recordedEnd * sr), reader->lengthInSamples);
    const double P = periodSeconds * sr;
    const auto total = (juce::int64) std::llround (newLengthSeconds * sr);
    if (s0 < 0 || e < (juce::int64) std::floor (P) || total <= 0)
        return false;

    dest.deleteFile();
    std::unique_ptr<juce::OutputStream> os = dest.createOutputStream();
    if (os == nullptr) return false;
    juce::WavAudioFormat wav;
    auto writer = wav.createWriterFor (os, juce::AudioFormatWriterOptions {}
                                               .withSampleRate (sr)
                                               .withNumChannels (channels)
                                               .withBitsPerSample (24));
    if (writer == nullptr) return false;

    constexpr int kChunk = 32768;
    juce::AudioBuffer<float> chunk (channels, kChunk);

    // 1. The performed region, as is.
    const auto region = juce::jmin (e - s0, total);
    for (juce::int64 done = 0; done < region;)
    {
        const int n = (int) juce::jmin<juce::int64> (kChunk, region - done);
        reader->read (&chunk, 0, n, s0 + done, true, true);
        if (! writer->writeFromAudioSampleBuffer (chunk, 0, n)) return false;
        done += n;
    }

    // 2. Repeats of the last whole cycle. Hold [cStart, e) with one sample of
    //    margin below; a read position at or past e-1 wraps back by P, where the
    //    periodic signal has the same value.
    if (total > region)
    {
        const auto cStart = juce::jmax<juce::int64> (0, (juce::int64) std::floor ((double) e - P) - 1);
        const int cLen = (int) (e - cStart);
        juce::AudioBuffer<float> cycle (channels, cLen);
        reader->read (&cycle, 0, cLen, cStart, true, true);

        auto sampleAt = [&] (int ch, double abs) -> float
        {
            while (abs >= (double) (e - 1)) abs -= P;
            const double local = abs - (double) cStart;
            const int i0 = juce::jlimit (0, cLen - 1, (int) std::floor (local));
            const int i1 = juce::jmin (cLen - 1, i0 + 1);
            const float frac = (float) (local - std::floor (local));
            const float a = cycle.getSample (ch, i0), b = cycle.getSample (ch, i1);
            return a + (b - a) * frac;
        };

        const double cycleBase = (double) e - P;   // absolute position of a cycle start
        for (juce::int64 done = region; done < total;)
        {
            const int n = (int) juce::jmin<juce::int64> (kChunk, total - done);
            for (int i = 0; i < n; ++i)
            {
                // Output sample k past the region end continues the signal at
                // e + k, i.e. cycleBase + (P + k) mod P.
                const double k = (double) (done + i - region);
                const double pos = cycleBase + std::fmod (k + P, P);
                for (int ch = 0; ch < channels; ++ch)
                    chunk.setSample (ch, i, sampleAt (ch, pos));
            }
            if (! writer->writeFromAudioSampleBuffer (chunk, 0, n)) return false;
            done += n;
        }
    }
    writer.reset();
    return dest.existsAsFile();
}

} // namespace stemdeck::loopext
