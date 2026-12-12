#pragma once

// =============================================================================
//  OfflineStretch — key-locked offline time-stretch for export (tempo re-export).
// -----------------------------------------------------------------------------
//  Export is non-realtime, so it uses Rubber Band's OFFLINE mode: a study pass
//  over the whole source, then the R3 ("finer") engine. That is the
//  highest-quality mode the library offers, and it's the reason a re-export can
//  sound better than the performance, which ran the realtime stretcher.
//
//  timeRatio > 1 lengthens (slower), < 1 shortens (faster). Pitch is unchanged.
//
//  Determinism: Rubber Band offline output depends only on the input, ratio,
//  options and sample rate, so identical inputs render identical samples
//  (asserted by StemDeckTempoReexport).
//
//  When the build has no Rubber Band (SATTARI_STEMDECK_HAS_RUBBERBAND=0),
//  stretch() returns false and the caller must say so. It doesn't silently
//  varispeed, because that would change pitch with tempo.
// =============================================================================

#include <juce_audio_basics/juce_audio_basics.h>
#include <cmath>
#include <map>
#include <vector>

#if SATTARI_STEMDECK_HAS_RUBBERBAND
 #include <rubberband/RubberBandStretcher.h>
#endif

namespace stemdeck::offline
{

inline constexpr bool available() noexcept
{
   #if SATTARI_STEMDECK_HAS_RUBBERBAND
    return true;
   #else
    return false;
   #endif
}

// Stretch `src` by `timeRatio` into `dst` (resized). Returns false if the build
// has no stretcher or the input is unusable; dst is then left empty.
//
// `keyFrames` (optional) pins input sample -> output sample, for a ratio that
// varies through the buffer; `timeRatio` is then the overall ratio. Rubber Band
// honours key frames in offline mode, interpolating the ratio between them.
inline bool stretch (const juce::AudioBuffer<float>& src, double sampleRate, double timeRatio,
                     juce::AudioBuffer<float>& dst,
                     const std::map<size_t, size_t>& keyFrames = {})
{
    dst.setSize (0, 0);
    const int channels = src.getNumChannels();
    const int n = src.getNumSamples();
    if (channels <= 0 || n <= 0 || ! std::isfinite (timeRatio) || timeRatio <= 0.0 || sampleRate <= 0.0)
        return false;

    if (std::abs (timeRatio - 1.0) < 1.0e-9 && keyFrames.empty())
    {
        dst.makeCopyOf (src);
        return true;
    }

   #if SATTARI_STEMDECK_HAS_RUBBERBAND
    using RB = RubberBand::RubberBandStretcher;
    RB rb ((size_t) sampleRate, (size_t) channels,
           RB::OptionProcessOffline | RB::OptionEngineFiner | RB::OptionChannelsTogether,
           timeRatio, 1.0);
    rb.setExpectedInputDuration ((size_t) n);
    constexpr int kBlock = 4096;
    rb.setMaxProcessSize ((size_t) kBlock);

    std::vector<const float*> in ((size_t) channels);
    // Pass 1: study the whole source (offline mode's quality advantage).
    for (int pos = 0; pos < n; pos += kBlock)
    {
        const int len = juce::jmin (kBlock, n - pos);
        for (int c = 0; c < channels; ++c) in[(size_t) c] = src.getReadPointer (c, pos);
        rb.study (in.data(), (size_t) len, pos + len >= n);
    }
    if (! keyFrames.empty())
        rb.setKeyFrameMap (keyFrames);

    // Output length is ~ n * ratio; allow headroom and trim at the end.
    const int expected = (int) std::ceil ((double) n * timeRatio) + kBlock;
    juce::AudioBuffer<float> out (channels, expected);
    out.clear();
    int written = 0;
    std::vector<float*> outPtrs ((size_t) channels);

    auto drain = [&]
    {
        for (;;)
        {
            const int avail = rb.available();
            if (avail <= 0) return avail;
            const int take = juce::jmin (avail, expected - written);
            if (take <= 0)
            {
                // Should not happen. Discard the excess rather than overrun.
                std::vector<float> scratch ((size_t) avail * (size_t) channels);
                std::vector<float*> sp ((size_t) channels);
                for (int c = 0; c < channels; ++c) sp[(size_t) c] = scratch.data() + (size_t) c * (size_t) avail;
                rb.retrieve (sp.data(), (size_t) avail);
                continue;
            }
            for (int c = 0; c < channels; ++c) outPtrs[(size_t) c] = out.getWritePointer (c, written);
            written += (int) rb.retrieve (outPtrs.data(), (size_t) take);
        }
    };

    for (int pos = 0; pos < n; pos += kBlock)
    {
        const int len = juce::jmin (kBlock, n - pos);
        for (int c = 0; c < channels; ++c) in[(size_t) c] = src.getReadPointer (c, pos);
        rb.process (in.data(), (size_t) len, pos + len >= n);
        drain();
    }
    // available() returns -1 once everything is out. Bound the loop anyway, so a
    // library change can't turn an export into a hang.
    for (int idle = 0; idle < 10000;)
    {
        const int r = drain();
        if (r < 0) break;
        idle = (r == 0) ? idle + 1 : 0;
    }

    dst.setSize (channels, juce::jmax (1, written));
    for (int c = 0; c < channels; ++c)
        dst.copyFrom (c, 0, out, c, 0, juce::jmax (1, written));
    return written > 0;
   #else
    juce::ignoreUnused (src, sampleRate, timeRatio, keyFrames);
    return false;
   #endif
}

} // namespace stemdeck::offline
