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

namespace pid
{
inline constexpr const char* inGain     = "in_gain";
inline constexpr const char* outGain    = "out_gain";
inline constexpr const char* expression = "expression";
inline constexpr const char* key        = "key";
inline constexpr const char* scale      = "scale";
inline constexpr const char* quality    = "quality";
inline constexpr const char* bypass     = "bypass";
} // namespace pid

// Mode indices, in the order of modeChoices().
enum ImpactMode   { ImpactSmooth, ImpactPunch, ImpactAggressive };
enum LockMode     { LockNatural, LockTight, LockMelodic, LockRobotic };
enum TextureMode  { TextureClean, TextureAnalog, TextureGrit, TextureDigital };
enum PresenceMode { PresenceNatural, PresenceForward, PresenceRadio, PresenceDark };
enum LayersMode   { LayersOff, LayersDouble };
enum SpaceMode    { SpaceRoom, SpaceHall, SpaceEcho, SpaceAtmosphere };
enum Quality      { QualityTracking, QualityMix };

juce::StringArray modeChoices (int knob);
juce::StringArray keyNames();
juce::StringArray scaleNames();
std::array<bool, 12> scaleMask (int scaleIndex);

juce::AudioProcessorValueTreeState::ParameterLayout createLayout();
} // namespace ve
