// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include "Params.h"
#include <array>
#include <cmath>
#include <limits>
#include <vector>

namespace ve
{
// Every processor setting in the signal path. A preset decides how the knobs drive these.
// New settings are appended so the order of the v0.1/v0.2 entries never changes.
enum class EP : int
{
    CompThreshDb, CompRatio, ParallelMix, TransientAmt,       // Impact
    RetuneMs, Correction, Humanize,                           // retired (Lock, v0.1-v0.3): kept for the order, unused
    Drive, SatMix, LoFi,                                      // Texture
    HpfHz, BodyDb, MudDb, PresenceDb, AirDb, Deess,           // Presence
    DoubleMix, DoubleWidth, DoubleDetune, DoubleDelayMs,      // Layers
    ReverbSend, ReverbSize, ReverbDamp, PreDelayMs,           // Space
    DelaySend, DelayFeedback, ReverbDuck, DelayDuck,
    // ---- v0.3 ----
    ImpactSpeed,                                              // Impact: attack/release multiplier
    VoxBlend, LockGlide,                                      // retired (Lock, v0.3): kept for the order, unused
    Warmth,                                                   // Texture: post-saturation tilt (dB)
    DoubleCount,                                              // Layers > Double
    WideMix, WideDetune, WideDelayMs,                         // Layers > Wide
    HarmonyMix, HarmonyVoices, HarmonySpread, HarmonyHumanize,// Layers > Harmony
    ChoirMix, ChoirSize, ChoirSpread, ChoirHumanize, ChoirDistance, ChoirVox, // Layers > Choir
    ReverbWidth, Distance, ThrowAmount, AtmosSend,            // Space
    // ---- v0.4 ----
    MotionRate, MotionDepth, MotionFeedback, MotionMix,       // Motion
    Count
};

constexpr int numEP = (int) EP::Count;
using EngineSettings = std::array<float, numEP>;

inline float& at (EngineSettings& s, EP p)             { return s[(size_t) p]; }
inline float  at (const EngineSettings& s, EP p)       { return s[(size_t) p]; }

// Name, unit, legal range and owning knob of every setting (Studio, clamping, Smart Lock).
// knob is -1 for a retired setting: still read from old files, never shown or used.
struct EPInfo { const char* id; const char* name; const char* unit; float min, max; int knob; };
inline bool isRetired (const EPInfo& info) { return info.knob < 0; }
int epFromId (const juce::String& id);   // -1 if unknown
const EPInfo& epInfo (EP p);
inline const EPInfo& epInfo (int p) { return epInfo ((EP) p); }
void clampSettings (EngineSettings& s);

// value = at0 + (at1 - at0) * knob^curve, applied when the knob's mode is in modeMask.
struct Target    { EP param; float at0, at1, curve = 1.0f; unsigned modeMask = 0xffffffffu; };
// Above 85% on the dial the knob blends toward these values (the red zone).
struct RedTarget { EP param; float value; unsigned modeMask = 0xffffffffu; };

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

inline float noOverride() { return std::numeric_limits<float>::quiet_NaN(); }

// A preset is a whole processing architecture: knob maps per mode, base settings,
// Performance Map behaviour and pinned overrides. Studio Mode and the Assistant edit
// a working copy of it, which is saved with the session and in user presets.
struct Preset
{
    juce::String name, category;
    std::array<float, NumKnobs> knobs {};
    std::array<int, NumKnobs> modes {};
    float expression = 0.5f;
    EngineSettings base {};
    std::array<KnobMap, NumKnobs> maps;
    std::array<Corner, 4> corners;
    EngineSettings overrides {};        // NaN = not pinned; a pinned value beats knobs, details and Expression

    Preset() { overrides.fill (noOverride()); }
};

inline constexpr float redZoneStart = 0.85f;

// Fixed-size form of a Preset, read by the audio thread (no allocation, trivially copyable).
struct CompiledArch
{
    static constexpr int maxTargets = 32, maxRed = 16;
    struct Map
    {
        std::array<Target, maxTargets> targets {};
        std::array<RedTarget, maxRed> red {};
        int numTargets = 0, numRed = 0;
    };
    EngineSettings base {}, overrides {};
    std::array<Map, NumKnobs> maps {};
    std::array<Corner, 4> corners {};
};
CompiledArch compile (const Preset& p);

const std::vector<Preset>& factoryPresets();

// Level 2: each knob's four descriptive controls (0..1, 0.5 = as the preset sets it).
using Details = std::array<float, NumKnobs * detailsPerKnob>;
EngineSettings computeSettings (const CompiledArch& arch, const std::array<float, NumKnobs>& knobs,
                                const std::array<int, NumKnobs>& modes, const Details& details);
// Convenience for tests and the v0.2 call sites: details at 0.5.
EngineSettings computeSettings (const Preset& preset, const std::array<float, NumKnobs>& knobs);

// ---- Serialisation (message thread) ----
juce::var toVar (const Preset& p);
// Repairs what it can: a mode index this build does not know becomes the knob's default
// mode (0) and knob values outside 0..1 are clamped. Returns false only for a structurally
// malformed architecture (out untouched).
// Migration (format version 1, v0.1-v0.3): the second knob was Lock (pitch correction). Its
// map, knob, mode and Performance Map offsets are replaced by Motion's defaults with the knob
// at 0, so an old preset sounds as it did minus the tuning; targets on retired settings are
// dropped. migrated (optional) reports whether this happened.
// Turns the Motion knob off and resets its settings, as for a Lock-era (v0.1-v0.3) preset.
void motionOff (Preset& p);
bool fromVar (const juce::var& v, Preset& out, bool* migrated = nullptr);
inline constexpr int presetFormatVersion = 2;

// JSON nesting guard. juce::JSON::parse recurses once per nesting level with no limit, so
// hostile text ("[[[[..." in a session or a preset file) could overflow the stack. The real
// documents are shallow: a session ARCH is 5 levels deep (object > maps > map > targets >
// target), a .vepreset 6 (one more for the file object). jsonNestingWithin() scans the text
// (strings and escapes aware) without recursing; parseJsonBounded() parses only text that
// passes it and returns a void var otherwise.
inline constexpr int maximumJsonDepth = 16;
bool jsonNestingWithin (const juce::String& text, int maximumDepth = maximumJsonDepth);
juce::var parseJsonBounded (const juce::String& text, int maximumDepth = maximumJsonDepth);
} // namespace ve
