// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include <juce_audio_processors/juce_audio_processors.h>
#include <sattari_audio_core/rack/SattariSlotRack.h>
#include <sattari_audio_core/rack/SattariRackMacros.h>
#include <sattari_audio_core/SattariHostTransport.h>
#include "../Params.h"
#include "../Presets.h"
#include "../dsp/BusStrip.h"
#include "../dsp/Dynamics.h"
#include "../dsp/Layers.h"
#include "../dsp/Lock.h"
#include "../dsp/Presence.h"
#include "../dsp/Space.h"
#include "../dsp/Texture.h"

// =============================================================================
//  Vocal Engine's rack: eight slots on the shared Sattari slot-rack engine.
//
//  Two kinds of module can sit in a slot:
//    * Vocal Engine stages (Lock, Presence, Impact, Texture, Layers, Space): the
//      plugin's own DSP, ported unchanged. They are voiced by the six knobs and the
//      Performance Map through a shared StageContext, not by rack controls.
//    * Shared Sattari modules from Modular's "Vocal" collection (Clean, Gate,
//      De-Ess, EQ, Comp, Heat, Double, Face, Glass Choir, Space FX), each with its
//      own private parameter state, driven by the slot's rack controls and macros.
//
//  Mono stages (Lock, Presence, Impact, Texture) process the mid signal and pass
//  the side through: before Layers the signal is mono, so this is exact; after
//  Layers or Space the stereo side is left unprocessed by those stages.
// =============================================================================

namespace ve::rack
{
inline constexpr int slots = 8;
inline constexpr int controls = 32;          // rack controls per slot (shared modules)
inline constexpr int macroControls = 8;      // the first 8 controls of a slot can be macro targets
inline constexpr int macros = 8;
inline constexpr int mappings = 2;

enum Type
{
    empty,
    // Vocal Engine stages
    lock, presence, impact, texture, layers, space,
    // Shared modules (Modular's Vocal collection)
    clean, gate, deess, eq, comp, heat, doubleFx, face, glassChoir, spaceFx,
    typeCount
};

inline bool isStage (int type) noexcept  { return type >= lock && type <= space; }
inline bool isShared (int type) noexcept { return type >= clean && type < typeCount; }

juce::String typeName (int type);
juce::Array<int> collection (int index);   // 0 all, 1 Vocal Engine stages, 2 Vocal (shared modules)
juce::StringArray collectionNames();
inline constexpr std::array<int, 6> defaultChain { lock, presence, impact, texture, layers, space };

juce::String slotId (int slot, const juce::String& suffix);
juce::String controlId (int slot, int control);
juce::String macroId (int macro, const juce::String& suffix = "value");
void addParameters (std::vector<std::unique_ptr<juce::RangedAudioParameter>>& out);

struct ControlInfo
{
    juce::String name, unit, parameterId;
    juce::NormalisableRange<float> range { 0.0f, 1.0f };
    juce::StringArray choices;
    float initial = 0.0f;       // normalised
    float displayScale = 1.0f;
    bool valid = false, toggle = false;
    juce::String text (float normalised) const;
};

// Everything the knob engine computed for this control chunk, read by stage units.
struct StageContext
{
    EngineSettings settings {};
    std::array<int, NumKnobs> modes {};
    SpaceProcessor::Settings space;
    LayersEngine::Settings layers;
    MixerSettings mixer;
    int key = 9;
    int scaleIndex = 0;
    std::array<bool, 12> scale {};
    // Lock (v0.4): a MIDI note to lock to (-1: none), held notes as the scale (absolute pitch
    // classes C..B, used when lockChordActive), a transpose and the concert pitch.
    int lockMidiNote = -1;
    bool lockChordActive = false;
    std::array<bool, 12> lockChord {};
    float lockTransposeCents = 0.0f, lockReferenceHz = 440.0f;
    float activity = 0.0f;
    double bpm = 120.0;
    unsigned revision = 0;      // bumped whenever the values above change
    // Sends collected by the Layers stage in the current chunk: every source bus's post-fader
    // signal times its Reverb, Delay and Atmosphere send. Space uses them when Layers ran
    // before it in this chunk (sendsValid); otherwise it sends the signal it receives, at
    // the Lead bus's send levels. The processor clears sendsValid before each chunk.
    mutable std::array<float, 64> sendRevL {}, sendRevR {}, sendDelL {}, sendDelR {}, sendAtmL {}, sendAtmR {};
    mutable bool sendsValid = false;
    // The Layers slot's sends follow its wet ramp: a bypassed (or swapped-out, fully dry)
    // Layers contributes no sends, and in between they fade with the slot. The processor
    // pre-scales the sends above by the slot's wet level and sets sendWeight per sample; Space
    // then adds (1 - sendWeight) of its own fallback (the signal it receives at the Lead bus's
    // send levels). sendsFull means every weight is 1 (the settled case, used as is).
    // sendsWritten is set by Layers whenever it writes the sends (cleared per slot).
    mutable std::array<float, 64> sendWeight {};
    mutable bool sendsFull = true, sendsWritten = false;
    // Aligned: after each slot the processor delays the sends (and sendWeight) by that slot's
    // latency budget, as the signal was (VocalEngineProcessor::sendDelays), so a module with
    // latency between Layers and Space does not make the returns early.
    // Live readouts for the editor (written by the stages, read relaxed).
    mutable std::atomic<int> leadNote { -1 }, throwCount { 0 };
    mutable std::array<std::atomic<int>, 4> harmonyNotes {}, choirNotes {};
};

class Unit
{
public:
    virtual ~Unit() = default;
    virtual void prepareUnit (double sampleRate, int block, int channels) = 0;
    virtual void resetUnit() = 0;
    virtual int unitLatency() const = 0;
    virtual bool stepped (int) const { return false; }
    virtual void apply (const std::array<float, controls>&) {}
    virtual void process (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi, const sattari::host::TransportSnapshot&) = 0;
    virtual const ControlInfo& info (int control) const;
    virtual const LockStage* pitchSource() const { return nullptr; }
    std::atomic<bool> prepared { false };   // set on the message thread, read by the audio thread
};

std::unique_ptr<Unit> makeUnit (int type, const StageContext& context);

// Shared helpers for mono stages: mid in, processed mid plus untouched side out.
// With L == R the side is exactly zero and the result equals processing the mono signal.
template <typename Fn>
inline void processMid (juce::AudioBuffer<float>& b, float* mid, float* side, Fn&& fn)
{
    const int n = b.getNumSamples();
    float* l = b.getWritePointer (0);
    float* r = b.getNumChannels() > 1 ? b.getWritePointer (1) : nullptr;
    for (int i = 0; i < n; ++i)
    {
        const float a = l[i], c = r != nullptr ? r[i] : l[i];
        mid[i] = 0.5f * (a + c);
        side[i] = 0.5f * (a - c);
    }
    fn (mid, n);
    for (int i = 0; i < n; ++i)
    {
        l[i] = mid[i] + side[i];
        if (r != nullptr) r[i] = mid[i] - side[i];
    }
}
} // namespace ve::rack
