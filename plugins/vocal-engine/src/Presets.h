// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "Params.h"
#include <array>
#include <vector>

namespace ve
{
// Every processor setting in the fixed signal path. A preset decides how the knobs drive these.
enum class EP : int
{
    CompThreshDb, CompRatio, ParallelMix, TransientAmt,       // Impact
    RetuneMs, Correction, Humanize,                           // Lock
    Drive, SatMix, LoFi,                                      // Texture
    HpfHz, BodyDb, MudDb, PresenceDb, AirDb, Deess,           // Presence
    DoubleMix, DoubleWidth, DoubleDetune, DoubleDelayMs,      // Layers
    ReverbSend, ReverbSize, ReverbDamp, PreDelayMs,           // Space
    DelaySend, DelayFeedback, ReverbDuck, DelayDuck,
    Count
};

constexpr int numEP = (int) EP::Count;
using EngineSettings = std::array<float, numEP>;

inline float& at (EngineSettings& s, EP p)             { return s[(size_t) p]; }
inline float  at (const EngineSettings& s, EP p)       { return s[(size_t) p]; }

// value = at0 + (at1 - at0) * knob^curve
struct Target    { EP param; float at0, at1, curve = 1.0f; };
// Above 85% on the dial the knob blends toward these values (the red zone).
struct RedTarget { EP param; float value; };

struct KnobMap
{
    std::vector<Target> targets;
    std::vector<RedTarget> redZone;
};

// A corner of the Performance Map: offsets added to the knobs when the performance sits there.
struct Corner
{
    std::array<float, NumKnobs> knob {};
    float reverbDuck = 0.0f, delayDuck = 0.0f, delaySend = 0.0f;
};

// x axis = delivery (rap 0 -> sung 1), y axis = energy (whisper 0 -> projected 1)
enum CornerIndex { WhisperRap, WhisperSung, ProjectedRap, ProjectedSung };

struct Preset
{
    juce::String name;
    std::array<float, NumKnobs> knobs {};
    std::array<int, NumKnobs> modes {};
    float expression = 0.5f;
    EngineSettings base {};
    std::array<KnobMap, NumKnobs> maps;
    std::array<Corner, 4> corners;
};

inline constexpr float redZoneStart = 0.85f;

const std::vector<Preset>& factoryPresets();
EngineSettings computeSettings (const Preset& preset, const std::array<float, NumKnobs>& knobs);
} // namespace ve
