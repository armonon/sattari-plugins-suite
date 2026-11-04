#pragma once

// ─────────────────────────────────────────────────────────────────────────────
// MidiInstrumentBody — a playable instrument channel (spec build-order Step 4).
//
// Renders incoming MIDI through an in-tree polyphonic synth (the same voice engine
// MidiClipPlayer uses for its live path), so a controller plugged into StemDeck can
// be played as a channel alongside the decks. Being a Channel means it inherits the
// whole frame for free: per-channel FX chain, capture, metering, crossfader routing
// and delay compensation.
//
// Scope note: this is the CONTAINED tier — an internal instrument (spec §4.1
// "Tier A"). Hosting third-party VST3/AU instruments is Tier B and deliberately
// separate; it needs out-of-process sandboxing before it belongs in a live tool.
// ─────────────────────────────────────────────────────────────────────────────

#include <JuceHeader.h>
#include <atomic>
#include "ChannelBody.h"
#include "MidiVoiceEngine.h"
#include "EQProcessor.h"
#include "GainScale.h"
#include "FilterProcessor.h"

class MidiInstrumentBody : public ChannelBody
{
public:
    MidiInstrumentBody() = default;

    ChannelType type() const noexcept override { return ChannelType::midiInstrument; }

    // Message thread; read on the audio thread → atomic.
    void  setGain (float linear) noexcept { gain.store (std::isfinite(linear)?juce::jlimit (0.0f, stemdeck::gainscale::kMaxLinear, linear):0.f, std::memory_order_relaxed); }
    float getGain() const noexcept        { return gain.load (std::memory_order_relaxed); }
    // Only respond to one MIDI channel (1-16); 0 = omni.
    void  setMidiChannel (int ch) noexcept { midiChannel.store (juce::jlimit (0, 16, ch), std::memory_order_relaxed); }
    int   getMidiChannel() const noexcept  { return midiChannel.load (std::memory_order_relaxed); }
    // True while any note is sounding — drives the channel's MIDI-activity indicator.
    bool  isActive() const noexcept { return active.load (std::memory_order_relaxed); }
    // Latches on the first MIDI event this channel ever accepts. Drives the strip's
    // idle→active weight: an instrument channel that has never been played recedes.
    bool  hasReceivedMidi() const noexcept { return everPlayed.load (std::memory_order_relaxed); }

    // ── Channel-strip controls (same DSP the decks use) ──────────────────────
    void  setLowDb  (float db) noexcept { lowDb.store  (juce::jlimit (-24.0f, stemdeck::gainscale::kMaxDb, db), std::memory_order_relaxed); }
    void  setMidDb  (float db) noexcept { midDb.store  (juce::jlimit (-24.0f, stemdeck::gainscale::kMaxDb, db), std::memory_order_relaxed); }
    void  setHighDb (float db) noexcept { highDb.store (juce::jlimit (-24.0f, stemdeck::gainscale::kMaxDb, db), std::memory_order_relaxed); }
    float getLowDb()  const noexcept { return lowDb.load  (std::memory_order_relaxed); }
    float getMidDb()  const noexcept { return midDb.load  (std::memory_order_relaxed); }
    float getHighDb() const noexcept { return highDb.load (std::memory_order_relaxed); }
    void  setFilter (float f) noexcept { filterControl.store (juce::jlimit (0.0f, 1.0f, f), std::memory_order_relaxed); }
    float getFilter() const noexcept   { return filterControl.load (std::memory_order_relaxed); }

    void prepare (double sampleRate, int blockSize, int) override
    {
        const double sr = sampleRate > 0.0 ? sampleRate : 44100.0;
        synth.prepare (sr);
        eq.prepare (sr, 2);
        filter.prepare (sr);
        eq.reset();
        filter.reset();
    }

    void release() override { synth.allNotesOff(); active.store (false, std::memory_order_relaxed); }

    // AUDIO THREAD: incoming raw events are filtered directly, with a fixed budget.
    void processInto (juce::AudioBuffer<float>& scratch, const BlockContext& ctx) noexcept override
    {
        if (ctx.numSamples <= 0)
            return;

        const int wantChannel = midiChannel.load (std::memory_order_relaxed);

        if(wantChannel!=lastChannel){synth.allNotesOff();lastChannel=wantChannel;}
        const auto& source=ctx.midi?*ctx.midi:emptyMidi;
        int inspected=0;
        for(const auto meta:source)
        {if(++inspected>4096)break;if(meta.numBytes==3&&(meta.data[0]&0xf0)==0x90&&meta.data[2]>0&&(wantChannel==0||(meta.data[0]&15)+1==wantChannel)){everPlayed.store(true);break;}}

        // Mute/solo are frame-level (Channel), so the body always renders — that
        // keeps meters live and makes un-muting click-free.
        synth.processMidi (scratch, source, ctx.numSamples, gain.load (std::memory_order_relaxed), wantChannel);

        // EQ + filter, same processors as a deck.
        const float lo = lowDb.load (std::memory_order_relaxed);
        const float mi = midDb.load (std::memory_order_relaxed);
        const float hi = highDb.load (std::memory_order_relaxed);
        const float fc = filterControl.load (std::memory_order_relaxed);
        const bool needEq     = std::abs (lo) > 0.01f || std::abs (mi) > 0.01f || std::abs (hi) > 0.01f;
        const bool needFilter = std::abs (fc - 0.5f) > 0.005f;
        const float bipolarFilter = (0.5f - fc) * 2.0f;
        if ((needEq || needFilter) && scratch.getNumChannels() > 0)
        {
            auto* L = scratch.getWritePointer (0);
            auto* R = scratch.getNumChannels() > 1 ? scratch.getWritePointer (1) : L;
            for (int i = 0; i < ctx.numSamples; ++i)
            {
                float l = L[i], r = R[i];
                if (needEq)     eq.processSample (l, r, lo, mi, hi);
                if (needFilter) filter.processSample (l, r, bipolarFilter);
                L[i] = l;
                if (scratch.getNumChannels() > 1) R[i] = r;
            }
        }

        // Activity clears once the buffer goes quiet (voices released).
        active.store(synth.isActive(),std::memory_order_relaxed);
    }

private:
    MidiVoiceEngine    synth;      // fixed 24-voice engine, no arrangement buffers
    juce::MidiBuffer emptyMidi; // Never mutated or allocated in the audio callback.
    int lastChannel=0;
    std::atomic<float> gain        { 1.0f };
    std::atomic<int>   midiChannel { 0 };   // 0 = omni
    std::atomic<bool>  active      { false };
    std::atomic<bool>  everPlayed  { false };   // one-way latch: has this channel ever seen a note?
    std::atomic<float> lowDb { 0.0f }, midDb { 0.0f }, highDb { 0.0f };
    std::atomic<float> filterControl { 0.5f };
    EQProcessor     eq;
    FilterProcessor filter;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (MidiInstrumentBody)
};
