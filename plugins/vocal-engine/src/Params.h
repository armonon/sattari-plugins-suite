// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include <juce_audio_processors/juce_audio_processors.h>
#include <array>

namespace ve
{
// The six macro knobs. Every preset maps these onto the same fixed set of processors.
// v0.4: Vocal Engine does no pitch correction. The second knob, which was Lock (pitch
// correction) up to v0.3, is Motion (modulation effects). Its stored IDs stay "lock",
// "lock_mode", "lock_dN", "maplock_lock" and "smartlock_lock" so hosts keep the parameter;
// sessions and presets from before are migrated with Motion off (see Presets.cpp, fromVar).
enum Knob { Impact, Motion, Texture, Presence, Layers, Space, NumKnobs };

inline constexpr const char* knobIds[NumKnobs]    = { "impact", "lock", "texture", "presence", "layers", "space" };
inline constexpr const char* knobNames[NumKnobs]  = { "Impact", "Motion", "Texture", "Presence", "Layers", "Space" };
inline constexpr const char* modeIds[NumKnobs]    = { "impact_mode", "lock_mode", "texture_mode", "presence_mode", "layers_mode", "space_mode" };
inline constexpr const char* mapLockIds[NumKnobs] = { "maplock_impact", "maplock_lock", "maplock_texture", "maplock_presence", "maplock_layers", "maplock_space" };

// Level 2 (Sound Shaping): four descriptive controls per knob, 0..1, 0.5 = as the preset sets it.
inline constexpr int detailsPerKnob = 4;
inline constexpr const char* detailNames[NumKnobs][detailsPerKnob] = {
    { "Punch", "Weight", "Control", "Speed" },        // Impact
    { "Rate", "Depth", "Feedback", "Mix" },           // Motion
    { "Warmth", "Grit", "Crush", "Blend" },           // Texture
    { "Body", "Clarity", "Brightness", "Air" },       // Presence
    { "Voices", "Spread", "Humanize", "Blend" },      // Layers
    { "Distance", "Width", "Echo", "Tail" },          // Space
};
juce::String detailId (int knob, int detail);

// Smart Lock: categories kept when another preset loads.
enum SmartLockCategory { SmartImpact, SmartMotion, SmartTexture, SmartPresence, SmartLayers, SmartSpace, SmartMixer, SmartKey, NumSmartLocks };
inline constexpr const char* smartLockNames[NumSmartLocks] = { "Impact", "Motion", "Texture", "Presence", "Layers", "Space", "Mixer", "Key" };
// Stored IDs (smartlock_<key>), fixed: Motion keeps Lock's.
inline constexpr const char* smartLockKeys[NumSmartLocks]  = { "impact", "lock", "texture", "presence", "layers", "space", "mixer", "key" };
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
} // namespace pid

// Mode indices, in the order of modeChoices().
enum ImpactMode   { ImpactSmooth, ImpactPunch, ImpactAggressive };
enum MotionMode   { MotionChorus, MotionFlanger, MotionPhaser, MotionTremolo, MotionFilter };
enum TextureMode  { TextureClean, TextureAnalog, TextureGrit, TextureDigital };
enum PresenceMode { PresenceNatural, PresenceForward, PresenceRadio, PresenceDark };
enum LayersMode   { LayersOff, LayersDouble, LayersWide, LayersHarmony, LayersChoir };
enum SpaceMode    { SpaceRoom, SpaceHall, SpaceEcho, SpaceAtmosphere };
enum Quality      { QualityTracking, QualityMix };

inline constexpr unsigned modeBit (int mode) { return 1u << (unsigned) mode; }

// Parameters removed with Lock (v0.4): read from old sessions and ignored without a report.
inline bool isRetiredParamId (const juce::String& id) { return id == "lock_midi" || id == "lock_transpose" || id == "lock_reference"; }
// Motion's knob, mode and shaping: reset to off when a session or preset from the Lock era loads.
inline bool isMotionParamId (const juce::String& id)
{
    return id == knobIds[Motion] || id == modeIds[Motion] || (id.startsWith (juce::String (knobIds[Motion]) + "_d") && id.length() == 7);
}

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
