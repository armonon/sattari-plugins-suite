#pragma once

// ─────────────────────────────────────────────────────────────────────────────
// InputBody — a live audio-interface input (mic / line / DI instrument) as a
// channel (spec §3.4 / build-order Step 3).
//
// The host captures the device input once per block into BlockContext::inputAudio;
// this body copies it (with input gain and mono/stereo handling) into the channel
// scratch. The Channel frame then applies the shared FX chain / capture / metering
// / crossfader bus, exactly as it does for a TrackDeck — which is the whole point
// of the channel architecture: reverb on a live vocal is the same mechanism as
// reverb on a deck.
//
// Low-latency mode bypasses input processing/inserts/channel compensation, not
// master processing or physical driver latency. Hardware direct monitoring is separate.
// ─────────────────────────────────────────────────────────────────────────────

#include <JuceHeader.h>
#include <atomic>
#include <cmath>
#include "ChannelBody.h"
#include "EQProcessor.h"
#include "GainScale.h"
#include "FilterProcessor.h"
#include "DeckFX.h"

class InputBody : public ChannelBody
{
public:
    InputBody() = default;

    ChannelType type() const noexcept override { return ChannelType::input; }

    // Message thread setters; read on the audio thread → atomic.
    void  setInputGain (float linear) noexcept { gain.store (bounded (linear, 0.0f, stemdeck::gainscale::kMaxLinear, 1.0f), std::memory_order_relaxed); }
    float getInputGain() const noexcept        { return gain.load (std::memory_order_relaxed); }
    void  setMonitorEnabled (bool on) noexcept { monitor.store (on, std::memory_order_relaxed); }
    bool  isMonitorEnabled() const noexcept    { return monitor.load (std::memory_order_relaxed); }
    void setRecordArmed (bool on) noexcept { armed.store (on); }
    bool isRecordArmed() const noexcept { return armed.load(); }
    void setLowLatency (bool on) noexcept { lowLatency.store (on); }
    bool bypassChannelLatency() const noexcept override { return lowLatency.load(); }
    void setPerformanceFxBypassed (bool bypassed) noexcept { performanceFxBypassed.store(bypassed,std::memory_order_relaxed); }
    bool isConnected() const noexcept { return connected.load(); }
    bool isClipping() const noexcept { return clipping.load(); }
    bool  contributesToMonitorMix() const noexcept override
    {
        return monitor.load (std::memory_order_relaxed);
    }
    // Which device input channel to take (mono source); -1 = take the buffer as-is.
    void  setSourceChannel (int ch) noexcept   { sourceChannel.store (ch, std::memory_order_relaxed); }
    int   getSourceChannel() const noexcept    { return sourceChannel.load (std::memory_order_relaxed); }

    // Peak of the last block, for the input meter / clip indication (UI thread reads).
    float getInputPeak() const noexcept { return peak.load (std::memory_order_relaxed); }

    // ── Channel-strip controls (real DSP, same processors the decks use) ──────
    void  setLowDb  (float db) noexcept { lowDb.store  (bounded (db, -24.0f, stemdeck::gainscale::kMaxDb, 0.0f), std::memory_order_relaxed); }
    void  setMidDb  (float db) noexcept { midDb.store  (bounded (db, -24.0f, stemdeck::gainscale::kMaxDb, 0.0f), std::memory_order_relaxed); }
    void  setHighDb (float db) noexcept { highDb.store (bounded (db, -24.0f, stemdeck::gainscale::kMaxDb, 0.0f), std::memory_order_relaxed); }
    float getLowDb()  const noexcept { return lowDb.load  (std::memory_order_relaxed); }
    float getMidDb()  const noexcept { return midDb.load  (std::memory_order_relaxed); }
    float getHighDb() const noexcept { return highDb.load (std::memory_order_relaxed); }

    // 0.5 = bypass; <0.5 low-pass, >0.5 high-pass (same law as the deck FILT knob).
    void  setFilter (float f) noexcept { filterControl.store (bounded (f, 0.0f, 1.0f, 0.5f), std::memory_order_relaxed); }
    float getFilter() const noexcept   { return filterControl.load (std::memory_order_relaxed); }

    void setReverbMix (float value) noexcept { reverbMix.store (bounded (value, 0.0f, 1.0f, 0.0f)); }
    void setEchoMix (float value) noexcept { echoMix.store (bounded (value, 0.0f, 1.0f, 0.0f)); }
    float getReverbMix() const noexcept { return reverbMix.load(); }
    float getEchoMix() const noexcept { return echoMix.load(); }
    void setCompThreshold (float value) noexcept { compThreshold.store (bounded(value,-60.0f,0.0f,-18.0f)); }
    void setCompRatio (float value) noexcept { compRatio.store (bounded(value,1.0f,20.0f,1.0f)); }
    void setCompAttack (float value) noexcept { compAttack.store (bounded(value,0.1f,100.0f,5.0f)); }
    void setCompRelease (float value) noexcept { compRelease.store (bounded(value,5.0f,500.0f,100.0f)); }
    float getCompThreshold() const noexcept { return compThreshold.load(); }
    float getCompRatio() const noexcept { return compRatio.load(); }
    float getCompAttack() const noexcept { return compAttack.load(); }
    float getCompRelease() const noexcept { return compRelease.load(); }

    void prepare (double sampleRate, int blockSize, int channels) override
    {
        monitor.store (false);
        connected.store (false);
        const double sr = sampleRate > 0.0 ? sampleRate : 44100.0;
        clipHoldLength = (int) (sr * 2.0);
        clipHoldRemaining = 0;
        clipping.store (false);
        eq.prepare (sr, 2);
        filter.prepare (sr);
        eq.reset();
        filter.reset();
        voiceFx.prepare (sr, blockSize);
        voiceFxWasBypassed = false;
        compressor.prepare ({sr, (juce::uint32)juce::jmax(1,blockSize), (juce::uint32)juce::jmax(1,channels)});
        compressor.reset();
    }

    // AUDIO THREAD — RT-safe: a bounded copy, no allocation, no locks.
    void processInto (juce::AudioBuffer<float>& scratch, const BlockContext& ctx) noexcept override
    {
        const auto* in = ctx.inputAudio;
        if (in == nullptr || ctx.numSamples <= 0 || in->getNumChannels() <= 0
            || scratch.getNumChannels() <= 0)
        { monitor.store (false); connected.store (false); peak.store (0.0f, std::memory_order_relaxed); return; }

        const int n = juce::jmin (ctx.numSamples, in->getNumSamples(), scratch.getNumSamples());
        if (n <= 0) return;

        const float g   = gain.load (std::memory_order_relaxed);
        const int   src = sourceChannel.load (std::memory_order_relaxed);
        // Never substitute a different hardware channel after a device change.
        if (src >= in->getNumChannels())
        { monitor.store (false); connected.store (false); peak.store (0.0f); return; }
        connected.store (true);

        float blockPeak = 0.0f;
        for (int ch = 0; ch < scratch.getNumChannels(); ++ch)
        {
            // src >= 0 pins a single device input (mono source fed to both sides);
            // otherwise map channel-for-channel, duplicating a mono input.
            const int from = src >= 0 ? juce::jlimit (0, in->getNumChannels() - 1, src)
                                      : juce::jmin (ch, in->getNumChannels() - 1);
            const auto* source = in->getReadPointer (from);
            auto* destination = scratch.getWritePointer (ch);
            for (int sample = 0; sample < n; ++sample)
                // A malformed device sample must not poison recursive EQ/filter
                // state or the monitor bus for the rest of the performance.
                destination[sample] = std::isfinite (source[sample]) ? source[sample] : 0.0f;
        }

        // ── EQ + filter (same processors the decks use) ──
        const float lo = lowDb.load (std::memory_order_relaxed);
        const float mi = midDb.load (std::memory_order_relaxed);
        const float hi = highDb.load (std::memory_order_relaxed);
        const float fc = filterControl.load (std::memory_order_relaxed);
        const bool needEq     = std::abs (lo) > 0.01f || std::abs (mi) > 0.01f || std::abs (hi) > 0.01f;
        const bool needFilter = std::abs (fc - 0.5f) > 0.005f;
        const float bipolarFilter = (0.5f - fc) * 2.0f;

        const bool bypassInputFx=bypassChannelLatency()||performanceFxBypassed.load(std::memory_order_relaxed);
        if (! bypassInputFx && (needEq || needFilter))
        {
            auto* L = scratch.getWritePointer (0);
            auto* R = scratch.getNumChannels() > 1 ? scratch.getWritePointer (1) : L;
            for (int i = 0; i < n; ++i)
            {
                float l = L[i], r = R[i];
                if (needEq)     eq.processSample (l, r, lo, mi, hi);
                if (needFilter) filter.processSample (l, r, bipolarFilter);
                L[i] = l;
                if (scratch.getNumChannels() > 1) R[i] = r;
            }
        }

        // Always render the processed input at its record gain. The Channel frame
        // invokes capture/metering first, then consults contributesToMonitorMix() to
        // decide whether it reaches the master. This keeps monitor-off recordings
        // intact instead of recording silence.
        scratch.applyGain (0, n, g);
        // The dry safety recorder reads device input before this body. Only the
        // armed channel print/monitor receives these built-in vocal effects.
        // Sample processing respects the actual host block length even when the
        // channel scratch has a larger prepared capacity.
        const bool bypass = bypassInputFx;
        if (bypass && ! voiceFxWasBypassed) { voiceFx.reset(); compressor.reset(); }
        voiceFxWasBypassed = bypass;
        if (! bypass)
        {
            const float ratio = compRatio.load (std::memory_order_relaxed);
            if (ratio > 1.001f)
            {
                compressor.setThreshold (compThreshold.load (std::memory_order_relaxed));
                compressor.setRatio (ratio);
                compressor.setAttack (compAttack.load (std::memory_order_relaxed));
                compressor.setRelease (compRelease.load (std::memory_order_relaxed));
                for (int channel = 0; channel < scratch.getNumChannels(); ++channel)
                    for (int sample = 0; sample < n; ++sample)
                        scratch.setSample (channel, sample, compressor.processSample(channel,scratch.getSample(channel,sample)));
            }
            const float rev = reverbMix.load (std::memory_order_relaxed);
            const float echo = echoMix.load (std::memory_order_relaxed);
            if (rev > 0.001f || echo > 0.001f)
                for (int sample = 0; sample < n; ++sample)
                {
                    float left = scratch.getSample (0, sample);
                    float right = scratch.getNumChannels() > 1 ? scratch.getSample (1, sample) : left;
                    voiceFx.processSample (left, right, rev, echo);
                    scratch.setSample (0, sample, left);
                    if (scratch.getNumChannels() > 1) scratch.setSample (1, sample, right);
                }
        }
        for (int ch = 0; ch < scratch.getNumChannels(); ++ch)
            blockPeak = juce::jmax (blockPeak, scratch.getMagnitude (ch, 0, n));
        peak.store (blockPeak, std::memory_order_relaxed);
        clipHoldRemaining = blockPeak >= 0.99f ? clipHoldLength : juce::jmax (0, clipHoldRemaining - n);
        clipping.store (clipHoldRemaining > 0);
    }

private:
    static float bounded (float value, float minimum, float maximum, float fallback) noexcept
    {
        return std::isfinite (value) ? juce::jlimit (minimum, maximum, value) : fallback;
    }

    std::atomic<float> gain    { 1.0f };
    std::atomic<bool>  monitor { false };
    std::atomic<bool> armed { false }, lowLatency { false }, connected { false }, clipping { false };
    std::atomic<bool> performanceFxBypassed{false};
    int clipHoldLength = 96000, clipHoldRemaining = 0;
    std::atomic<int>   sourceChannel { -1 };
    std::atomic<float> peak    { 0.0f };
    std::atomic<float> lowDb { 0.0f }, midDb { 0.0f }, highDb { 0.0f };
    std::atomic<float> filterControl { 0.5f };
    EQProcessor     eq;
    FilterProcessor filter;
    DeckFX voiceFx;
    std::atomic<float> reverbMix { 0.0f }, echoMix { 0.0f };
    bool voiceFxWasBypassed = false; // audio thread only
    juce::dsp::Compressor<float> compressor;
    std::atomic<float> compThreshold{-18.0f}, compRatio{1.0f}, compAttack{5.0f}, compRelease{100.0f};

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (InputBody)
};
