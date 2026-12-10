// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include <juce_audio_processors/juce_audio_processors.h>
#include <array>

namespace ve
{
// The six macro knobs. Every preset maps these onto the same fixed set of processors.
enum Knob { Impact, Lock, Texture, Presence, Layers, Space, NumKnobs };

inline constexpr const char* knobIds[NumKnobs]    = { "impact", "lock", "texture", "presence", "layers", "space" };
inline constexpr const char* knobNames[NumKnobs]  = { "Impact", "Lock", "Texture", "Presence", "Layers", "Space" };
inline constexpr const char* modeIds[NumKnobs]    = { "impact_mode", "lock_mode", "texture_mode", "presence_mode", "layers_mode", "space_mode" };
inline constexpr const char* mapLockIds[NumKnobs] = { "maplock_impact", "maplock_lock", "maplock_texture", "maplock_presence", "maplock_layers", "maplock_space" };

// Level 2 (Sound Shaping): four descriptive controls per knob, 0..1, 0.5 = as the preset sets it.
inline constexpr int detailsPerKnob = 4;
inline constexpr const char* detailNames[NumKnobs][detailsPerKnob] = {
    { "Punch", "Weight", "Control", "Speed" },        // Impact
    { "Speed", "Humanize", "Glide", "Vox" },          // Lock
    { "Warmth", "Grit", "Crush", "Blend" },           // Texture
    { "Body", "Clarity", "Brightness", "Air" },       // Presence
    { "Voices", "Spread", "Humanize", "Blend" },      // Layers
    { "Distance", "Width", "Echo", "Tail" },          // Space
};
juce::String detailId (int knob, int detail);

// Smart Lock: categories kept when another preset loads.
enum SmartLockCategory { SmartImpact, SmartLock, SmartTexture, SmartPresence, SmartLayers, SmartSpace, SmartMixer, SmartKey, NumSmartLocks };
inline constexpr const char* smartLockNames[NumSmartLocks] = { "Impact", "Lock", "Texture", "Presence", "Layers", "Space", "Mixer", "Key" };
juce::String smartLockId (int category);

// Internal buses (the effects mixer). Sources feed the Reverb, Delay and Atmosphere returns.
enum Bus { BusLead, BusDouble, BusWide, BusHarmony, BusChoir, BusReverb, BusDelay, BusAtmos, NumBuses };
inline constexpr const char* busIds[NumBuses]   = { "lead", "double", "wide", "harmony", "choir", "reverb", "delay", "atmos" };
inline constexpr const char* busNames[NumBuses] = { "Lead", "Doubles", "Wide", "Harmony", "Choir", "Reverb", "Delay", "Atmosphere" };
inline constexpr bool isSourceBus (int b) { return b <= BusChoir; }
enum BusProp { BusLevel, BusPan, BusWidth, BusMute, BusSolo, BusLowCut, BusHighCut, BusDrive, BusComp, BusReverbSend, BusDelaySend, BusAtmosSend, NumBusProps };
inline constexpr const char* busPropIds[NumBusProps] = { "level", "pan", "width", "mute", "solo", "lowcut", "highcut", "drive", "comp", "rsend", "dsend", "asend" };
juce::String busId (int bus, int prop);
inline bool busHasProp (int bus, int prop) { return isSourceBus (bus) || prop < BusReverbSend; }

namespace pid
{
inline constexpr const char* inGain      = "in_gain";
inline constexpr const char* outGain     = "out_gain";
inline constexpr const char* expression  = "expression";
inline constexpr const char* key         = "key";
inline constexpr const char* scale       = "scale";
inline constexpr const char* quality     = "quality";
inline constexpr const char* bypass      = "bypass";
// v0.3
inline constexpr const char* morphAmount = "morph_amount";
inline constexpr const char* morphTarget = "morph_target";
inline constexpr const char* abMatch     = "ab_match";
// v0.4: Lock follows MIDI, transposes, and tunes to any concert pitch.
inline constexpr const char* lockMidi      = "lock_midi";
inline constexpr const char* lockTranspose = "lock_transpose";
inline constexpr const char* lockReference = "lock_reference";
} // namespace pid

// Mode indices, in the order of modeChoices().
enum ImpactMode   { ImpactSmooth, ImpactPunch, ImpactAggressive };
enum LockMode     { LockNatural, LockTight, LockMelodic, LockRobotic, LockVox };
enum TextureMode  { TextureClean, TextureAnalog, TextureGrit, TextureDigital };
enum PresenceMode { PresenceNatural, PresenceForward, PresenceRadio, PresenceDark };
enum LayersMode   { LayersOff, LayersDouble, LayersWide, LayersHarmony, LayersChoir };
enum SpaceMode    { SpaceRoom, SpaceHall, SpaceEcho, SpaceAtmosphere };
enum Quality      { QualityTracking, QualityMix };
// Lock MIDI: Note locks the voice to the newest held note; Chord makes the held notes the
// scale. With no note held, Lock falls back to the key and scale.
enum LockMidiMode { LockMidiOff, LockMidiNote, LockMidiChord };

inline constexpr unsigned modeBit (int mode) { return 1u << (unsigned) mode; }

juce::StringArray modeChoices (int knob);
juce::StringArray keyNames();
juce::StringArray scaleNames();
std::array<bool, 12> scaleMask (int scaleIndex);
juce::StringArray factoryPresetNames();
// Morph Target is a choice over a fixed number of slots so its automation mapping
// (normalised = index / (morphTargetSlots - 1)) never moves when factory presets are added.
// Slot i morphs toward factory preset i; slots past the end of the factory list are labelled
// "Preset N (not installed)" and use the last factory preset. The stored state value is the
// slot index, as before, so sessions keep their target.
inline constexpr int morphTargetSlots = 64;
juce::StringArray morphTargetChoices();

juce::AudioProcessorValueTreeState::ParameterLayout createLayout();
} // namespace ve
