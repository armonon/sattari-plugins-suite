#pragma once

// Holds the headphone cue back so it stays in time with the master.
//
// The master leaves late: channel delay compensation, plug-ins on the master chain,
// and the limiter's lookahead (MasterLimiter.h). Cue audio is tapped earlier than
// that (a track's pre-fader signal, or a channel's post-chain signal before its
// compensation), so without this a cued track runs ahead of the same track on the
// master. Each tap is added at its own delay into one ring indexed by output time,
// and every block reads (and clears) the next stretch of that ring. Different taps
// can have different delays with no per-tap state.
//
// Real-time safe: the ring is sized in prepare(); add() and readAdd() do not
// allocate, lock or branch per sample beyond the wrap.

#include <juce_audio_basics/juce_audio_basics.h>

namespace stemdeck
{
class CueDelay
{
public:
    // maxDelay: the longest delay add() will honour (longer is clamped).
    // maxBlock: the largest block add()/readAdd() will see.
    void prepare (int numChannels, int maxDelaySamples, int maxBlockSamples)
    {
        maxDelay = juce::jmax (0, maxDelaySamples);
        maxBlock = juce::jmax (1, maxBlockSamples);
        ring.setSize (juce::jmax (1, numChannels), maxDelay + 2 * maxBlock, false, true, false);
        reset();
    }

    void reset() noexcept
    {
        ring.clear();
        readPos = 0;
    }

    int getMaxDelay() const noexcept { return maxDelay; }

    // Add n samples of src (times gain) so they come out `delay` samples from now.
    void add (const juce::AudioBuffer<float>& src, int n, int delay, float gain) noexcept
    {
        const int len = ring.getNumSamples();
        if (n <= 0 || n > maxBlock || len <= 0)
            return;
        delay = juce::jlimit (0, maxDelay, delay);
        const int chans = juce::jmin (src.getNumChannels(), ring.getNumChannels());
        int start = (readPos + delay) % len;
        const int first = juce::jmin (n, len - start);
        for (int c = 0; c < chans; ++c)
        {
            ring.addFrom (c, start, src, c, 0, first, gain);
            if (first < n)
                ring.addFrom (c, 0, src, c, first, n - first, gain);
        }
    }

    // Add the next n samples of delayed cue to dest, clear them, and move on.
    // Call once per block, after every add() for that block.
    void readAdd (juce::AudioBuffer<float>& dest, int n) noexcept
    {
        const int len = ring.getNumSamples();
        if (n <= 0 || len <= 0)
            return;
        n = juce::jmin (n, maxBlock);
        const int chans = juce::jmin (dest.getNumChannels(), ring.getNumChannels());
        const int first = juce::jmin (n, len - readPos);
        for (int c = 0; c < chans; ++c)
        {
            dest.addFrom (c, 0, ring, c, readPos, first);
            if (first < n)
                dest.addFrom (c, first, ring, c, 0, n - first);
        }
        for (int c = 0; c < ring.getNumChannels(); ++c)
        {
            ring.clear (c, readPos, first);
            if (first < n)
                ring.clear (c, 0, n - first);
        }
        readPos = (readPos + n) % len;
    }

private:
    juce::AudioBuffer<float> ring;
    int readPos = 0, maxDelay = 0, maxBlock = 1;
};
} // namespace stemdeck
