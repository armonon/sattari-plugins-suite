// SPDX-License-Identifier: AGPL-3.0-or-later
#include "Presets.h"
#include <algorithm>
#include <cmath>

namespace ve
{
// ---------------------------------------------------------------------------------
// Setting metadata
// ---------------------------------------------------------------------------------

const EPInfo& epInfo (EP p)
{
    static const EPInfo table[] = {
        { "CompThreshDb",    "Comp Threshold",    "dB",    -40.0f,  0.0f,   Impact },
        { "CompRatio",       "Comp Ratio",        ":1",    1.0f,    20.0f,  Impact },
        { "ParallelMix",     "Parallel Comp",     "",      0.0f,    1.0f,   Impact },
        { "TransientAmt",    "Syllable Punch",    "",      0.0f,    1.0f,   Impact },
        { "RetuneMs",        "Retune Speed",      "ms",    0.0f,    400.0f, -1 },
        { "Correction",      "Correction",        "",      0.0f,    1.0f,   -1 },
        { "Humanize",        "Humanize",          "",      0.0f,    1.0f,   -1 },
        { "Drive",           "Drive",             "dB",    0.0f,    40.0f,  Texture },
        { "SatMix",          "Saturation Mix",    "",      0.0f,    1.0f,   Texture },
        { "LoFi",            "Lo-Fi",             "",      0.0f,    1.0f,   Texture },
        { "HpfHz",           "High-Pass",         "Hz",    20.0f,   600.0f, Presence },
        { "BodyDb",          "Body",              "dB",    -12.0f,  12.0f,  Presence },
        { "MudDb",           "Mud",               "dB",    -12.0f,  6.0f,   Presence },
        { "PresenceDb",      "Presence",          "dB",    -12.0f,  12.0f,  Presence },
        { "AirDb",           "Air",               "dB",    -12.0f,  12.0f,  Presence },
        { "Deess",           "De-Ess",            "",      0.0f,    1.0f,   Presence },
        { "DoubleMix",       "Double Level",      "",      0.0f,    1.5f,   Layers },
        { "DoubleWidth",     "Double Width",      "",      0.0f,    1.0f,   Layers },
        { "DoubleDetune",    "Double Detune",     "ct",    0.0f,    40.0f,  Layers },
        { "DoubleDelayMs",   "Double Timing",     "ms",    1.0f,    60.0f,  Layers },
        { "ReverbSend",      "Reverb Send",       "",      0.0f,    1.0f,   Space },
        { "ReverbSize",      "Reverb Size",       "",      0.0f,    1.0f,   Space },
        { "ReverbDamp",      "Reverb Damping",    "",      0.0f,    1.0f,   Space },
        { "PreDelayMs",      "Pre-Delay",         "ms",    0.0f,    150.0f, Space },
        { "DelaySend",       "Delay Send",        "",      0.0f,    1.0f,   Space },
        { "DelayFeedback",   "Delay Feedback",    "",      0.0f,    0.95f,  Space },
        { "ReverbDuck",      "Smart Reverb",      "",      0.0f,    1.0f,   Space },
        { "DelayDuck",       "Delay Ducking",     "",      0.0f,    1.0f,   Space },
        { "ImpactSpeed",     "Comp Speed",        "x",     0.25f,   4.0f,   Impact },
        { "VoxBlend",        "Vox Tuned Voice",   "",      0.0f,    1.0f,   -1 },
        { "LockGlide",       "Note Glide",        "",      -1.0f,   1.0f,   -1 },
        { "Warmth",          "Warmth",            "dB",    -8.0f,   8.0f,   Texture },
        { "DoubleCount",     "Doubles",           "",      1.0f,    4.0f,   Layers },
        { "WideMix",         "Wide Level",        "",      0.0f,    1.5f,   Layers },
        { "WideDetune",      "Wide Detune",       "ct",    0.0f,    30.0f,  Layers },
        { "WideDelayMs",     "Wide Timing",       "ms",    0.0f,    30.0f,  Layers },
        { "HarmonyMix",      "Harmony Level",     "",      0.0f,    1.5f,   Layers },
        { "HarmonyVoices",   "Harmony Voices",    "",      1.0f,    4.0f,   Layers },
        { "HarmonySpread",   "Harmony Spread",    "",      0.0f,    1.0f,   Layers },
        { "HarmonyHumanize", "Harmony Humanize",  "",      0.0f,    1.0f,   Layers },
        { "ChoirMix",        "Choir Level",       "",      0.0f,    1.5f,   Layers },
        { "ChoirSize",       "Choir Size",        "",      1.0f,    3.0f,   Layers },
        { "ChoirSpread",     "Choir Spread",      "",      0.0f,    1.0f,   Layers },
        { "ChoirHumanize",   "Choir Humanize",    "",      0.0f,    1.0f,   Layers },
        { "ChoirDistance",   "Choir Distance",    "",      0.0f,    1.0f,   Layers },
        { "ChoirVox",        "Choir Vox Blend",   "",      0.0f,    1.0f,   Layers },
        { "ReverbWidth",     "Reverb Width",      "",      0.0f,    1.0f,   Space },
        { "Distance",        "Distance",          "",      0.0f,    1.0f,   Space },
        { "ThrowAmount",     "Delay Throws",      "",      0.0f,    1.0f,   Space },
        { "AtmosSend",       "Atmosphere",        "",      0.0f,    1.0f,   Space },
        { "MotionRate",      "Motion Rate",       "Hz",    0.05f,   12.0f,  Motion },
        { "MotionDepth",     "Motion Depth",      "",      0.0f,    1.0f,   Motion },
        { "MotionFeedback",  "Motion Feedback",   "",      0.0f,    0.9f,   Motion },
        { "MotionMix",       "Motion Mix",        "",      0.0f,    1.0f,   Motion },
    };
    static_assert (sizeof (table) / sizeof (table[0]) == (size_t) numEP, "every EP needs metadata");
    return table[(size_t) juce::jlimit (0, numEP - 1, (int) p)];
}

int epFromId (const juce::String& id)
{
    for (int i = 0; i < numEP; ++i)
        if (id == epInfo (i).id) return i;
    return -1;
}

void clampSettings (EngineSettings& s)
{
    for (int i = 0; i < numEP; ++i)
    {
        const auto& info = epInfo (i);
        auto& v = s[(size_t) i];
        v = std::isfinite (v) ? juce::jlimit (info.min, info.max, v) : info.min;
    }
}

// ---------------------------------------------------------------------------------
// Factory architecture
// ---------------------------------------------------------------------------------

namespace
{
void setTarget (KnobMap& m, EP p, float at0, float at1, float curve = 1.0f, unsigned mask = 0xffffffffu)
{
    for (auto& t : m.targets)
        if (t.param == p && t.modeMask == mask) { t.at0 = at0; t.at1 = at1; t.curve = curve; return; }
    m.targets.push_back ({ p, at0, at1, curve, mask });
}

void setRed (KnobMap& m, EP p, float value, unsigned mask = 0xffffffffu)
{
    for (auto& r : m.redZone)
        if (r.param == p && r.modeMask == mask) { r.value = value; return; }
    m.redZone.push_back ({ p, value, mask });
}

EngineSettings defaultBase()
{
    EngineSettings s {};
    at (s, EP::CompThreshDb) = -12.0f;  at (s, EP::CompRatio) = 3.0f;
    at (s, EP::ParallelMix) = 0.0f;     at (s, EP::TransientAmt) = 0.0f;
    at (s, EP::RetuneMs) = 50.0f;       at (s, EP::Correction) = 0.5f;   at (s, EP::Humanize) = 0.5f;
    at (s, EP::Drive) = 0.0f;           at (s, EP::SatMix) = 0.0f;       at (s, EP::LoFi) = 0.0f;
    at (s, EP::HpfHz) = 80.0f;          at (s, EP::BodyDb) = 0.0f;       at (s, EP::MudDb) = 0.0f;
    at (s, EP::PresenceDb) = 0.0f;      at (s, EP::AirDb) = 0.0f;        at (s, EP::Deess) = 0.3f;
    at (s, EP::DoubleMix) = 0.0f;       at (s, EP::DoubleWidth) = 0.7f;
    at (s, EP::DoubleDetune) = 6.0f;    at (s, EP::DoubleDelayMs) = 15.0f;
    at (s, EP::ReverbSend) = 0.0f;      at (s, EP::ReverbSize) = 0.5f;   at (s, EP::ReverbDamp) = 0.5f;
    at (s, EP::PreDelayMs) = 20.0f;     at (s, EP::DelaySend) = 0.0f;    at (s, EP::DelayFeedback) = 0.3f;
    at (s, EP::ReverbDuck) = 0.5f;      at (s, EP::DelayDuck) = 0.7f;
    at (s, EP::ImpactSpeed) = 1.0f;     at (s, EP::VoxBlend) = 0.0f;     at (s, EP::LockGlide) = 0.0f;
    at (s, EP::Warmth) = 0.0f;          at (s, EP::DoubleCount) = 2.0f;
    at (s, EP::WideMix) = 0.0f;         at (s, EP::WideDetune) = 9.0f;   at (s, EP::WideDelayMs) = 9.0f;
    at (s, EP::HarmonyMix) = 0.0f;      at (s, EP::HarmonyVoices) = 2.0f;
    at (s, EP::HarmonySpread) = 0.6f;   at (s, EP::HarmonyHumanize) = 0.4f;
    at (s, EP::ChoirMix) = 0.0f;        at (s, EP::ChoirSize) = 2.0f;    at (s, EP::ChoirSpread) = 0.8f;
    at (s, EP::ChoirHumanize) = 0.5f;   at (s, EP::ChoirDistance) = 0.35f; at (s, EP::ChoirVox) = 0.35f;
    at (s, EP::ReverbWidth) = 0.85f;    at (s, EP::Distance) = 0.0f;
    at (s, EP::ThrowAmount) = 0.0f;     at (s, EP::AtmosSend) = 0.0f;
    at (s, EP::MotionRate) = 0.8f;      at (s, EP::MotionDepth) = 0.5f;
    at (s, EP::MotionFeedback) = 0.1f;  at (s, EP::MotionMix) = 0.0f;
    return s;
}

// Motion at 0 is dry (Mix 0). The knob raises the blend and the depth; each mode has its own
// speed range and feedback.
KnobMap defaultMotionMap()
{
    KnobMap mo;
    const unsigned chorus = modeBit (MotionChorus), flanger = modeBit (MotionFlanger), phaser = modeBit (MotionPhaser),
                   tremolo = modeBit (MotionTremolo), filter = modeBit (MotionFilter);
    setTarget (mo, EP::MotionMix, 0.0f, 1.0f, 0.8f);
    setTarget (mo, EP::MotionDepth, 0.25f, 0.8f);
    setTarget (mo, EP::MotionRate, 0.35f, 1.2f, 1.0f, chorus);
    setTarget (mo, EP::MotionFeedback, 0.0f, 0.15f, 1.0f, chorus);
    setTarget (mo, EP::MotionRate, 0.12f, 0.45f, 1.0f, flanger);
    setTarget (mo, EP::MotionFeedback, 0.3f, 0.7f, 1.0f, flanger);
    setTarget (mo, EP::MotionRate, 0.2f, 0.9f, 1.0f, phaser);
    setTarget (mo, EP::MotionFeedback, 0.2f, 0.6f, 1.0f, phaser);
    setTarget (mo, EP::MotionRate, 2.5f, 7.0f, 1.0f, tremolo);
    setTarget (mo, EP::MotionRate, 0.3f, 1.5f, 1.0f, filter);
    setTarget (mo, EP::MotionFeedback, 0.35f, 0.7f, 1.0f, filter);
    setRed (mo, EP::MotionDepth, 1.0f);
    setRed (mo, EP::MotionFeedback, 0.85f, flanger | phaser | filter);
    setRed (mo, EP::MotionRate, 10.0f, tremolo);
    return mo;
}

std::array<KnobMap, NumKnobs> defaultMaps()
{
    std::array<KnobMap, NumKnobs> m;

    auto& im = m[Impact];
    setTarget (im, EP::CompThreshDb, -6.0f, -30.0f);
    setTarget (im, EP::CompRatio, 1.5f, 6.0f);
    setTarget (im, EP::ParallelMix, 0.0f, 0.5f, 1.5f);
    setTarget (im, EP::TransientAmt, 0.0f, 0.4f);
    setRed (im, EP::CompRatio, 20.0f);
    setRed (im, EP::ParallelMix, 0.9f);
    setRed (im, EP::TransientAmt, 0.8f);

    m[Motion] = defaultMotionMap();

    auto& te = m[Texture];
    setTarget (te, EP::Drive, 0.0f, 24.0f, 1.3f);
    setTarget (te, EP::SatMix, 0.0f, 1.0f, 0.6f);
    setRed (te, EP::Drive, 36.0f);
    setRed (te, EP::LoFi, 0.5f);

    auto& pr = m[Presence];
    setTarget (pr, EP::PresenceDb, -3.0f, 6.0f);
    setTarget (pr, EP::AirDb, -2.0f, 6.0f);
    setTarget (pr, EP::MudDb, 0.0f, -6.0f);
    setTarget (pr, EP::BodyDb, 1.5f, -1.0f);
    setTarget (pr, EP::Deess, 0.2f, 0.7f);
    setTarget (pr, EP::HpfHz, 60.0f, 110.0f);
    setRed (pr, EP::PresenceDb, 12.0f);
    setRed (pr, EP::BodyDb, -8.0f);
    setRed (pr, EP::HpfHz, 400.0f);

    // Layers: the knob drives the path its mode selects. The other paths keep their base
    // values (silent unless Studio, the mixer or a preset turns them up), so a mode change
    // or a morph between presets crossfades one bus into another instead of switching.
    auto& la = m[Layers];
    const unsigned dbl = modeBit (LayersDouble), wide = modeBit (LayersWide), har = modeBit (LayersHarmony), cho = modeBit (LayersChoir);
    setTarget (la, EP::DoubleMix, 0.0f, 0.8f, 1.0f, dbl);
    setTarget (la, EP::DoubleWidth, 0.3f, 1.0f, 1.0f, dbl);
    setTarget (la, EP::DoubleDetune, 2.0f, 12.0f, 1.0f, dbl);
    setTarget (la, EP::DoubleDelayMs, 8.0f, 25.0f, 1.0f, dbl);
    setTarget (la, EP::DoubleCount, 1.0f, 3.0f, 1.0f, dbl);
    setRed (la, EP::DoubleMix, 1.2f, dbl);
    setRed (la, EP::DoubleDetune, 30.0f, dbl);
    setRed (la, EP::DoubleCount, 4.0f, dbl);

    setTarget (la, EP::WideMix, 0.0f, 0.85f, 1.0f, wide);
    setTarget (la, EP::WideDetune, 5.0f, 14.0f, 1.0f, wide);
    setTarget (la, EP::WideDelayMs, 5.0f, 14.0f, 1.0f, wide);
    setRed (la, EP::WideMix, 1.2f, wide);
    setRed (la, EP::WideDetune, 24.0f, wide);

    setTarget (la, EP::HarmonyMix, 0.0f, 0.75f, 1.0f, har);
    setTarget (la, EP::HarmonyVoices, 1.0f, 3.0f, 1.0f, har);
    setTarget (la, EP::HarmonySpread, 0.3f, 0.9f, 1.0f, har);
    setRed (la, EP::HarmonyVoices, 4.0f, har);
    setRed (la, EP::HarmonyMix, 1.1f, har);

    setTarget (la, EP::ChoirMix, 0.0f, 0.85f, 1.0f, cho);
    setTarget (la, EP::ChoirSize, 1.0f, 2.6f, 1.0f, cho);
    setTarget (la, EP::ChoirSpread, 0.5f, 1.0f, 1.0f, cho);
    setTarget (la, EP::ChoirDistance, 0.2f, 0.55f, 1.0f, cho);
    setRed (la, EP::ChoirSize, 3.0f, cho);
    setRed (la, EP::ChoirMix, 1.2f, cho);

    // Space at 0 is dry: every send, throw and atmosphere target starts at 0.
    auto& sp = m[Space];
    setTarget (sp, EP::ReverbSend, 0.0f, 0.6f, 1.5f);
    setTarget (sp, EP::ReverbSize, 0.3f, 0.85f);
    setTarget (sp, EP::DelaySend, 0.0f, 0.35f, 2.0f);
    setTarget (sp, EP::DelayFeedback, 0.2f, 0.45f);
    setTarget (sp, EP::PreDelayMs, 0.0f, 40.0f);
    setTarget (sp, EP::ReverbDamp, 0.7f, 0.4f);
    setTarget (sp, EP::Distance, 0.0f, 0.25f);
    setTarget (sp, EP::ThrowAmount, 0.0f, 0.75f, 1.0f, modeBit (SpaceEcho));
    setTarget (sp, EP::AtmosSend, 0.0f, 0.6f, 1.0f, modeBit (SpaceAtmosphere));
    setRed (sp, EP::ReverbSize, 0.98f);
    setRed (sp, EP::ReverbSend, 1.0f);
    setRed (sp, EP::DelayFeedback, 0.85f);

    return m;
}

Preset make (const char* name, const char* category, std::array<float, NumKnobs> knobs, std::array<int, NumKnobs> modes, float expression)
{
    Preset p;
    p.name = name;
    p.category = category;
    p.knobs = knobs;
    p.modes = modes;
    p.expression = expression;
    p.base = defaultBase();
    p.maps = defaultMaps();
    return p;
}

// Knob offsets in knob order: Impact, Motion, Texture, Presence, Layers, Space.
Corner corner (std::array<float, NumKnobs> knob, float reverbDuck = 0.0f, float delayDuck = 0.0f, float delaySend = 0.0f)
{
    Corner c;
    c.knob = knob;
    c.reverbDuck = reverbDuck;
    c.delayDuck = delayDuck;
    c.delaySend = delaySend;
    return c;
}

void defaultCorners (Preset& p)
{
    p.corners[WhisperRap]    = corner ({ -0.05f, 0.0f, 0.0f, 0.10f, 0.0f, -0.05f });
    p.corners[WhisperSung]   = corner ({ 0.0f, 0.05f, 0.0f, 0.0f, 0.10f, 0.15f });
    p.corners[ProjectedRap]  = corner ({ 0.10f, 0.0f, 0.05f, 0.0f, 0.0f, -0.10f }, 0.0f, 0.0f, 0.05f);
    p.corners[ProjectedSung] = corner ({ 0.0f, 0.10f, 0.0f, 0.0f, 0.10f, 0.10f }, 0.10f);
}

std::vector<Preset> buildPresets()
{
    std::vector<Preset> v;

    // ---- v0.2 presets: same order and indices, so existing sessions keep their preset ----
    {
        auto p = make ("Aggressive Underground", "Rap", { 0.7f, 0.0f, 0.55f, 0.65f, 0.2f, 0.25f },
                       { ImpactAggressive, MotionChorus, TextureGrit, PresenceForward, LayersDouble, SpaceRoom }, 0.5f);
        setTarget (p.maps[Impact], EP::CompThreshDb, -10.0f, -34.0f);
        setTarget (p.maps[Texture], EP::Drive, 3.0f, 28.0f, 1.2f);
        p.corners[WhisperRap]    = corner ({ -0.10f, 0.0f, -0.15f, 0.10f, 0.0f, -0.10f });
        p.corners[WhisperSung]   = corner ({ 0.0f, 0.10f, 0.0f, 0.0f, 0.15f, 0.25f });
        p.corners[ProjectedRap]  = corner ({ 0.15f, 0.0f, 0.15f, 0.0f, 0.0f, -0.10f }, 0.0f, 0.0f, 0.10f);
        p.corners[ProjectedSung] = corner ({ 0.0f, 0.20f, 0.0f, 0.0f, 0.20f, 0.10f });
        v.push_back (p);
    }
    {
        auto p = make ("Melodic Trap", "Melodic", { 0.5f, 0.15f, 0.3f, 0.6f, 0.55f, 0.5f },
                       { ImpactPunch, MotionChorus, TextureAnalog, PresenceForward, LayersDouble, SpaceHall }, 0.5f);
        p.corners[WhisperRap]    = corner ({ -0.10f, 0.0f, 0.0f, 0.0f, 0.0f, -0.10f });
        p.corners[WhisperSung]   = corner ({ 0.0f, 0.0f, 0.0f, 0.0f, 0.25f, 0.30f });
        p.corners[ProjectedRap]  = corner ({ 0.15f, -0.15f, 0.0f, 0.0f, 0.0f, -0.15f }, 0.0f, 0.0f, 0.15f);
        p.corners[ProjectedSung] = corner ({ 0.0f, 0.15f, 0.0f, 0.0f, 0.20f, 0.15f }, 0.20f);
        v.push_back (p);
    }
    {
        auto p = make ("Clean Rap", "Rap", { 0.55f, 0.0f, 0.15f, 0.6f, 0.15f, 0.15f },
                       { ImpactPunch, MotionChorus, TextureClean, PresenceNatural, LayersDouble, SpaceRoom }, 0.4f);
        p.corners[WhisperRap]    = corner ({ -0.05f, 0.0f, 0.0f, 0.10f, 0.0f, -0.05f });
        p.corners[WhisperSung]   = corner ({ 0.0f, 0.10f, 0.0f, 0.0f, 0.05f, 0.10f });
        p.corners[ProjectedRap]  = corner ({ 0.10f, 0.0f, 0.05f, 0.0f, 0.0f, -0.05f }, 0.0f, 0.0f, 0.05f);
        p.corners[ProjectedSung] = corner ({ 0.0f, 0.10f, 0.0f, 0.0f, 0.10f, 0.05f });
        v.push_back (p);
    }
    {
        auto p = make ("Atmospheric", "Atmosphere", { 0.4f, 0.3f, 0.3f, 0.45f, 0.5f, 0.75f },
                       { ImpactSmooth, MotionChorus, TextureAnalog, PresenceDark, LayersDouble, SpaceAtmosphere }, 0.6f);
        setTarget (p.maps[Space], EP::ReverbSize, 0.5f, 0.92f);
        p.corners[WhisperRap]    = corner ({ 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.10f });
        p.corners[WhisperSung]   = corner ({ 0.0f, 0.0f, 0.0f, -0.10f, 0.20f, 0.20f });
        p.corners[ProjectedRap]  = corner ({ 0.10f, 0.0f, 0.10f, 0.10f, 0.0f, -0.15f }, 0.20f, 0.0f, 0.10f);
        p.corners[ProjectedSung] = corner ({ 0.0f, 0.10f, 0.0f, 0.0f, 0.15f, 0.0f }, 0.25f);
        v.push_back (p);
    }
    {
        auto p = make ("Vintage Double", "Vintage", { 0.5f, 0.2f, 0.4f, 0.5f, 0.7f, 0.35f },
                       { ImpactPunch, MotionFlanger, TextureAnalog, PresenceNatural, LayersDouble, SpaceEcho }, 0.4f);
        const unsigned dbl = modeBit (LayersDouble);
        setTarget (p.maps[Layers], EP::DoubleDelayMs, 20.0f, 45.0f, 1.0f, dbl);
        setTarget (p.maps[Layers], EP::DoubleWidth, 0.2f, 0.6f, 1.0f, dbl);
        setTarget (p.maps[Layers], EP::DoubleDetune, 3.0f, 10.0f, 1.0f, dbl);
        setTarget (p.maps[Layers], EP::DoubleCount, 1.0f, 1.0f, 1.0f, dbl);   // one classic ADT double
        p.corners[WhisperRap]    = corner ({ 0.0f, 0.0f, -0.10f, 0.0f, -0.10f, 0.0f });
        p.corners[WhisperSung]   = corner ({ 0.0f, 0.0f, 0.0f, 0.0f, 0.10f, 0.15f });
        p.corners[ProjectedRap]  = corner ({ 0.10f, 0.0f, 0.10f, 0.0f, 0.0f, 0.0f }, 0.0f, 0.0f, 0.10f);
        p.corners[ProjectedSung] = corner ({ 0.0f, 0.05f, 0.0f, 0.0f, 0.10f, 0.10f });
        v.push_back (p);
    }
    {
        auto p = make ("Intimate", "Clean", { 0.3f, 0.0f, 0.15f, 0.5f, 0.1f, 0.2f },
                       { ImpactSmooth, MotionChorus, TextureClean, PresenceNatural, LayersOff, SpaceRoom }, 0.35f);
        p.corners[WhisperRap]    = corner ({ -0.05f, 0.0f, 0.0f, 0.10f, 0.0f, -0.10f });
        p.corners[WhisperSung]   = corner ({ 0.0f, 0.0f, 0.0f, 0.05f, 0.0f, 0.05f });
        p.corners[ProjectedRap]  = corner ({ 0.10f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f });
        p.corners[ProjectedSung] = corner ({ 0.05f, 0.10f, 0.0f, 0.0f, 0.0f, 0.10f });
        v.push_back (p);
    }

    // ---- v0.3 presets ----
    {
        auto p = make ("Drill", "Rap", { 0.72f, 0.0f, 0.35f, 0.7f, 0.3f, 0.3f },
                       { ImpactAggressive, MotionChorus, TextureAnalog, PresenceForward, LayersWide, SpaceEcho }, 0.45f);
        setTarget (p.maps[Impact], EP::TransientAmt, 0.1f, 0.6f);
        at (p.base, EP::ReverbDuck) = 0.8f;
        defaultCorners (p);
        v.push_back (p);
    }
    {
        auto p = make ("Radio Hip-Hop", "Rap", { 0.62f, 0.0f, 0.2f, 0.72f, 0.35f, 0.25f },
                       { ImpactPunch, MotionChorus, TextureAnalog, PresenceForward, LayersDouble, SpaceRoom }, 0.4f);
        setTarget (p.maps[Presence], EP::AirDb, 0.0f, 7.0f);
        at (p.base, EP::Deess) = 0.45f;
        defaultCorners (p);
        v.push_back (p);
    }
    {
        auto p = make ("Raw Street", "Rap", { 0.6f, 0.0f, 0.45f, 0.55f, 0.0f, 0.1f },
                       { ImpactAggressive, MotionChorus, TextureGrit, PresenceNatural, LayersOff, SpaceRoom }, 0.3f);
        at (p.base, EP::HpfHz) = 90.0f;
        defaultCorners (p);
        v.push_back (p);
    }
    {
        auto p = make ("Drowned Ad-Libs", "Atmosphere", { 0.35f, 0.35f, 0.4f, 0.3f, 0.55f, 0.85f },
                       { ImpactSmooth, MotionPhaser, TextureAnalog, PresenceDark, LayersWide, SpaceAtmosphere }, 0.6f);
        at (p.base, EP::Distance) = 0.45f;
        setTarget (p.maps[Space], EP::Distance, 0.3f, 0.8f);
        setTarget (p.maps[Space], EP::AtmosSend, 0.0f, 0.9f, 1.0f, modeBit (SpaceAtmosphere));
        defaultCorners (p);
        v.push_back (p);
    }
    {
        auto p = make ("Stereo Melodic", "Melodic", { 0.5f, 0.2f, 0.25f, 0.62f, 0.6f, 0.45f },
                       { ImpactPunch, MotionChorus, TextureAnalog, PresenceForward, LayersWide, SpaceHall }, 0.5f);
        at (p.base, EP::DoubleMix) = 0.25f;     // a quiet double under the wide pair
        defaultCorners (p);
        v.push_back (p);
    }
    {
        auto p = make ("Choir Backing", "Backing", { 0.4f, 0.15f, 0.2f, 0.5f, 0.65f, 0.55f },
                       { ImpactSmooth, MotionChorus, TextureClean, PresenceNatural, LayersChoir, SpaceHall }, 0.45f);
        defaultCorners (p);
        v.push_back (p);
    }
    {
        auto p = make ("Harmonic Backing", "Backing", { 0.45f, 0.1f, 0.2f, 0.55f, 0.6f, 0.4f },
                       { ImpactPunch, MotionChorus, TextureClean, PresenceNatural, LayersHarmony, SpaceHall }, 0.45f);
        defaultCorners (p);
        v.push_back (p);
    }
    {
        auto p = make ("Dark Vocals", "Dark", { 0.5f, 0.1f, 0.4f, 0.35f, 0.4f, 0.6f },
                       { ImpactPunch, MotionChorus, TextureAnalog, PresenceDark, LayersDouble, SpaceHall }, 0.5f);
        at (p.base, EP::Warmth) = 3.0f;
        setTarget (p.maps[Space], EP::ReverbDamp, 0.85f, 0.65f);
        defaultCorners (p);
        v.push_back (p);
    }
    {
        auto p = make ("Distorted", "Experimental", { 0.55f, 0.25f, 0.75f, 0.6f, 0.25f, 0.3f },
                       { ImpactPunch, MotionFilter, TextureGrit, PresenceRadio, LayersDouble, SpaceRoom }, 0.5f);
        // Heavy distortion without heavy compression: Texture is independent of Impact.
        setTarget (p.maps[Impact], EP::CompRatio, 1.2f, 3.0f);
        defaultCorners (p);
        v.push_back (p);
    }
    {
        auto p = make ("Experimental Vox", "Experimental", { 0.5f, 0.55f, 0.5f, 0.55f, 0.5f, 0.5f },
                       { ImpactPunch, MotionFlanger, TextureDigital, PresenceForward, LayersChoir, SpaceEcho }, 0.7f);
        at (p.base, EP::ChoirVox) = 0.75f;
        defaultCorners (p);
        v.push_back (p);
    }
    {
        auto p = make ("Clean Pop", "Clean", { 0.5f, 0.1f, 0.15f, 0.65f, 0.45f, 0.4f },
                       { ImpactPunch, MotionChorus, TextureClean, PresenceForward, LayersDouble, SpaceHall }, 0.4f);
        setTarget (p.maps[Presence], EP::AirDb, 0.0f, 8.0f);
        defaultCorners (p);
        v.push_back (p);
    }
    {
        auto p = make ("Psychedelic", "Alternative", { 0.45f, 0.5f, 0.45f, 0.45f, 0.65f, 0.7f },
                       { ImpactSmooth, MotionPhaser, TextureAnalog, PresenceDark, LayersDouble, SpaceEcho }, 0.6f);
        setTarget (p.maps[Space], EP::AtmosSend, 0.0f, 0.45f);   // Space at 0 is dry
        at (p.base, EP::WideMix) = 0.3f;
        defaultCorners (p);
        v.push_back (p);
    }

    // The Performance Map does not move Motion in the factory presets: a modulation effect
    // that comes and goes with the delivery would sound like a fault, not a performance.
    for (auto& p : v)
        for (auto& c : p.corners) c.knob[Motion] = 0.0f;
    return v;
}

// ---- Level 2 detail mapping ----
// offset = (detail - 0.5) * 2 in -1..1. Additive entries add offset * amount; multiplicative
// entries scale by 2^(offset * amount).
struct DetailTarget { int knob, detail; EP param; float amount; bool multiply; };
const std::vector<DetailTarget>& detailTargets()
{
    static const std::vector<DetailTarget> t {
        { Impact, 0, EP::TransientAmt, 0.4f, false },
        { Impact, 1, EP::ParallelMix, 0.4f, false },
        { Impact, 2, EP::CompThreshDb, -12.0f, false },
        { Impact, 2, EP::CompRatio, 2.0f, false },
        { Impact, 3, EP::ImpactSpeed, 1.5f, true },
        { Motion, 0, EP::MotionRate, 1.5f, true },
        { Motion, 1, EP::MotionDepth, 0.4f, false },
        { Motion, 2, EP::MotionFeedback, 0.35f, false },
        { Motion, 3, EP::MotionMix, 0.5f, false },
        { Texture, 0, EP::Warmth, 6.0f, false },
        { Texture, 1, EP::Drive, 10.0f, false },
        { Texture, 2, EP::LoFi, 0.5f, false },
        { Texture, 3, EP::SatMix, 0.5f, false },
        { Presence, 0, EP::BodyDb, 5.0f, false },
        { Presence, 1, EP::MudDb, -5.0f, false },
        { Presence, 1, EP::PresenceDb, 2.0f, false },
        { Presence, 2, EP::PresenceDb, 5.0f, false },
        { Presence, 2, EP::Deess, 0.3f, false },
        { Presence, 3, EP::AirDb, 6.0f, false },
        { Layers, 0, EP::DoubleCount, 1.5f, false },
        { Layers, 0, EP::HarmonyVoices, 1.5f, false },
        { Layers, 0, EP::ChoirSize, 1.0f, false },
        { Layers, 1, EP::DoubleWidth, 0.4f, false },
        { Layers, 1, EP::WideDetune, 6.0f, false },
        { Layers, 1, EP::WideDelayMs, 5.0f, false },
        { Layers, 1, EP::HarmonySpread, 0.4f, false },
        { Layers, 1, EP::ChoirSpread, 0.4f, false },
        { Layers, 2, EP::DoubleDetune, 6.0f, false },
        { Layers, 2, EP::HarmonyHumanize, 0.4f, false },
        { Layers, 2, EP::ChoirHumanize, 0.4f, false },
        { Layers, 3, EP::DoubleMix, 1.0f, true },
        { Layers, 3, EP::WideMix, 1.0f, true },
        { Layers, 3, EP::HarmonyMix, 1.0f, true },
        { Layers, 3, EP::ChoirMix, 1.0f, true },
        { Space, 0, EP::Distance, 0.5f, false },
        { Space, 1, EP::ReverbWidth, 0.5f, false },
        { Space, 2, EP::DelaySend, 0.3f, false },
        { Space, 2, EP::DelayFeedback, 0.2f, false },
        { Space, 2, EP::ThrowAmount, 0.4f, false },
        { Space, 3, EP::ReverbSize, 0.3f, false },
        { Space, 3, EP::PreDelayMs, 20.0f, false },
    };
    return t;
}
} // namespace

const std::vector<Preset>& factoryPresets()
{
    static const std::vector<Preset> presets = buildPresets();
    return presets;
}

CompiledArch compile (const Preset& p)
{
    CompiledArch c;
    c.base = p.base;
    c.overrides = p.overrides;
    c.corners = p.corners;
    for (int k = 0; k < NumKnobs; ++k)
    {
        auto& m = c.maps[(size_t) k];
        for (const auto& t : p.maps[(size_t) k].targets)
            if (m.numTargets < CompiledArch::maxTargets) m.targets[(size_t) m.numTargets++] = t;
        for (const auto& r : p.maps[(size_t) k].redZone)
            if (m.numRed < CompiledArch::maxRed) m.red[(size_t) m.numRed++] = r;
    }
    return c;
}

EngineSettings computeSettings (const CompiledArch& arch, const std::array<float, NumKnobs>& knobs,
                                const std::array<int, NumKnobs>& modes, const Details& details)
{
    auto s = arch.base;

    for (int k = 0; k < NumKnobs; ++k)
    {
        const float v = juce::jlimit (0.0f, 1.0f, knobs[(size_t) k]);
        const auto& map = arch.maps[(size_t) k];
        const unsigned bit = modeBit (juce::jlimit (0, 31, modes[(size_t) k]));

        for (int i = 0; i < map.numTargets; ++i)
        {
            const auto& t = map.targets[(size_t) i];
            if ((t.modeMask & bit) != 0)
                at (s, t.param) = t.at0 + (t.at1 - t.at0) * std::pow (v, t.curve);
        }

        if (v > redZoneStart)
        {
            const float w = (v - redZoneStart) / (1.0f - redZoneStart);
            for (int i = 0; i < map.numRed; ++i)
            {
                const auto& r = map.red[(size_t) i];
                if ((r.modeMask & bit) != 0)
                    at (s, r.param) += (r.value - at (s, r.param)) * w;
            }
        }
    }

    // Space and Motion at 0 are dry: their details fade out over the bottom 5% of the knob.
    const float spaceGate = juce::jlimit (0.0f, 1.0f, knobs[Space] / 0.05f);
    const float motionGate = juce::jlimit (0.0f, 1.0f, knobs[Motion] / 0.05f);
    for (const auto& d : detailTargets())
    {
        float offset = (juce::jlimit (0.0f, 1.0f, details[(size_t) (d.knob * detailsPerKnob + d.detail)]) - 0.5f) * 2.0f;
        if (d.knob == Space && ! d.multiply) offset *= spaceGate;
        if (d.knob == Motion && ! d.multiply) offset *= motionGate;
        if (offset == 0.0f) continue;
        if (d.multiply) at (s, d.param) *= std::exp2 (offset * d.amount);
        else            at (s, d.param) += offset * d.amount;
    }

    clampSettings (s);

    for (int i = 0; i < numEP; ++i)
        if (std::isfinite (arch.overrides[(size_t) i]))
            s[(size_t) i] = juce::jlimit (epInfo (i).min, epInfo (i).max, arch.overrides[(size_t) i]);

    return s;
}

EngineSettings computeSettings (const Preset& preset, const std::array<float, NumKnobs>& knobs)
{
    Details neutral;
    neutral.fill (0.5f);
    return computeSettings (compile (preset), knobs, preset.modes, neutral);
}

// ---------------------------------------------------------------------------------
// Serialisation
// ---------------------------------------------------------------------------------

namespace
{
juce::var settingsToVar (const EngineSettings& s, bool skipNaN)
{
    auto* obj = new juce::DynamicObject();
    for (int i = 0; i < numEP; ++i)
        if (! skipNaN || std::isfinite (s[(size_t) i]))
            obj->setProperty (epInfo (i).id, s[(size_t) i]);
    return juce::var (obj);
}

bool settingsFromVar (const juce::var& v, EngineSettings& s)
{
    auto* obj = v.getDynamicObject();
    if (obj == nullptr) return false;
    for (const auto& prop : obj->getProperties())
    {
        const int i = epFromId (prop.name.toString());
        if (i < 0) continue;                         // unknown names from newer builds are ignored
        if (! (prop.value.isDouble() || prop.value.isInt() || prop.value.isInt64())) return false;
        const float f = (float) (double) prop.value;
        if (! std::isfinite (f)) return false;
        s[(size_t) i] = f;
    }
    return true;
}

juce::var floats (const float* f, int n)
{
    juce::Array<juce::var> a;
    for (int i = 0; i < n; ++i) a.add (f[i]);
    return a;
}

bool readFloats (const juce::var& v, float* out, int n)
{
    auto* a = v.getArray();
    if (a == nullptr || a->size() != n) return false;
    for (int i = 0; i < n; ++i)
    {
        const auto& x = a->getReference (i);
        if (! (x.isDouble() || x.isInt() || x.isInt64())) return false;
        out[i] = (float) (double) x;
        if (! std::isfinite (out[i])) return false;
    }
    return true;
}
} // namespace

juce::var toVar (const Preset& p)
{
    auto* obj = new juce::DynamicObject();
    obj->setProperty ("format", "sattari-vocal-engine-preset");
    obj->setProperty ("version", presetFormatVersion);
    obj->setProperty ("name", p.name);
    obj->setProperty ("category", p.category);
    obj->setProperty ("knobs", floats (p.knobs.data(), NumKnobs));
    juce::Array<juce::var> modes;
    for (auto m : p.modes) modes.add (m);
    obj->setProperty ("modes", modes);
    obj->setProperty ("expression", p.expression);
    obj->setProperty ("base", settingsToVar (p.base, false));
    obj->setProperty ("overrides", settingsToVar (p.overrides, true));

    juce::Array<juce::var> maps;
    for (const auto& m : p.maps)
    {
        auto* mo = new juce::DynamicObject();
        juce::Array<juce::var> targets, red;
        for (const auto& t : m.targets)
            targets.add (juce::Array<juce::var> { epInfo (t.param).id, t.at0, t.at1, t.curve, (juce::int64) t.modeMask });
        for (const auto& r : m.redZone)
            red.add (juce::Array<juce::var> { epInfo (r.param).id, r.value, (juce::int64) r.modeMask });
        mo->setProperty ("targets", targets);
        mo->setProperty ("red", red);
        maps.add (juce::var (mo));
    }
    obj->setProperty ("maps", maps);

    juce::Array<juce::var> corners;
    for (const auto& c : p.corners)
    {
        auto* co = new juce::DynamicObject();
        co->setProperty ("knob", floats (c.knob.data(), NumKnobs));
        co->setProperty ("reverbDuck", c.reverbDuck);
        co->setProperty ("delayDuck", c.delayDuck);
        co->setProperty ("delaySend", c.delaySend);
        corners.add (juce::var (co));
    }
    obj->setProperty ("corners", corners);
    return juce::var (obj);
}

void motionOff (Preset& p)
{
    // v0.1-v0.3: the second knob was Lock (pitch correction). Motion takes its place, off.
    p.maps[Motion] = defaultMotionMap();
    p.knobs[Motion] = 0.0f;
    p.modes[Motion] = MotionChorus;
    for (auto& c : p.corners) c.knob[Motion] = 0.0f;
    const auto base = defaultBase();
    for (auto ep : { EP::MotionRate, EP::MotionDepth, EP::MotionFeedback, EP::MotionMix })
    {
        at (p.base, ep) = at (base, ep);
        at (p.overrides, ep) = noOverride();
    }
}

bool fromVar (const juce::var& v, Preset& out, bool* migrated)
{
    if (migrated != nullptr) *migrated = false;
    if (! v.isObject() || v["format"].toString() != "sattari-vocal-engine-preset") return false;
    const auto versionVar = v["version"];
    const bool lockEra = ! (versionVar.isInt() || versionVar.isInt64() || versionVar.isDouble()) || (double) versionVar < 2.0;
    Preset p;
    p.name = v["name"].toString().substring (0, 64);
    p.category = v["category"].toString().substring (0, 32);
    if (! readFloats (v["knobs"], p.knobs.data(), NumKnobs)) return false;
    auto* modes = v["modes"].getArray();
    if (modes == nullptr || modes->size() != NumKnobs) return false;
    for (int k = 0; k < NumKnobs; ++k)
    {
        const auto& m = modes->getReference (k);
        if (! m.isInt() && ! m.isInt64()) return false;
        const auto mode = (juce::int64) m;
        // A mode from a newer build (or a damaged index) falls back to the default mode.
        p.modes[(size_t) k] = mode >= 0 && mode < modeChoices (k).size() ? (int) mode : 0;
    }
    for (auto& kv : p.knobs) kv = juce::jlimit (0.0f, 1.0f, kv);
    p.expression = juce::jlimit (0.0f, 1.0f, (float) (double) v["expression"]);
    p.base = factoryPresets().empty() ? EngineSettings {} : factoryPresets().front().base;
    if (! settingsFromVar (v["base"], p.base)) return false;
    if (v.hasProperty ("overrides") && ! settingsFromVar (v["overrides"], p.overrides)) return false;

    auto* maps = v["maps"].getArray();
    if (maps == nullptr || maps->size() != NumKnobs) return false;
    for (int k = 0; k < NumKnobs; ++k)
    {
        const auto& mo = maps->getReference (k);
        auto* targets = mo["targets"].getArray();
        auto* red = mo["red"].getArray();
        if (targets == nullptr || red == nullptr || targets->size() > CompiledArch::maxTargets || red->size() > CompiledArch::maxRed) return false;
        for (const auto& t : *targets)
        {
            auto* a = t.getArray();
            if (a == nullptr || a->size() != 5) return false;
            const int ep = epFromId (a->getReference (0).toString());
            if (ep < 0) continue;
            Target tt { (EP) ep, (float) (double) a->getReference (1), (float) (double) a->getReference (2),
                        (float) (double) a->getReference (3), (unsigned) (juce::int64) a->getReference (4) };
            if (! std::isfinite (tt.at0) || ! std::isfinite (tt.at1) || ! std::isfinite (tt.curve) || tt.curve <= 0.0f) return false;
            p.maps[(size_t) k].targets.push_back (tt);
        }
        for (const auto& r : *red)
        {
            auto* a = r.getArray();
            if (a == nullptr || a->size() != 3) return false;
            const int ep = epFromId (a->getReference (0).toString());
            if (ep < 0) continue;
            RedTarget rt { (EP) ep, (float) (double) a->getReference (1), (unsigned) (juce::int64) a->getReference (2) };
            if (! std::isfinite (rt.value)) return false;
            p.maps[(size_t) k].redZone.push_back (rt);
        }
    }

    auto* corners = v["corners"].getArray();
    if (corners == nullptr || corners->size() != 4) return false;
    for (int c = 0; c < 4; ++c)
    {
        const auto& co = corners->getReference (c);
        auto& corner = p.corners[(size_t) c];
        if (! readFloats (co["knob"], corner.knob.data(), NumKnobs)) return false;
        corner.reverbDuck = (float) (double) co["reverbDuck"];
        corner.delayDuck = (float) (double) co["delayDuck"];
        corner.delaySend = (float) (double) co["delaySend"];
        for (auto& x : corner.knob) x = juce::jlimit (-1.0f, 1.0f, x);
        corner.reverbDuck = juce::jlimit (-1.0f, 1.0f, std::isfinite (corner.reverbDuck) ? corner.reverbDuck : 0.0f);
        corner.delayDuck = juce::jlimit (-1.0f, 1.0f, std::isfinite (corner.delayDuck) ? corner.delayDuck : 0.0f);
        corner.delaySend = juce::jlimit (-1.0f, 1.0f, std::isfinite (corner.delaySend) ? corner.delaySend : 0.0f);
    }
    // Targets on retired settings (Lock's) have no effect: drop them, so they do not take
    // the room of real ones.
    for (auto& m : p.maps)
    {
        m.targets.erase (std::remove_if (m.targets.begin(), m.targets.end(), [] (const Target& t) { return isRetired (epInfo (t.param)); }), m.targets.end());
        m.redZone.erase (std::remove_if (m.redZone.begin(), m.redZone.end(), [] (const RedTarget& r) { return isRetired (epInfo (r.param)); }), m.redZone.end());
    }
    if (lockEra)
    {
        motionOff (p);
        if (migrated != nullptr) *migrated = true;
    }
    out = std::move (p);
    return true;
}

bool jsonNestingWithin (const juce::String& text, int maximumDepth)
{
    // juce::JSON accepts strings in double or single quotes; brackets inside either are text.
    int depth = 0;
    juce::juce_wchar quote = 0;
    bool escaped = false;
    for (auto c = text.getCharPointer(); ! c.isEmpty(); ++c)
    {
        const auto ch = *c;
        if (quote != 0)
        {
            if (escaped) escaped = false;
            else if (ch == '\\') escaped = true;
            else if (ch == quote) quote = 0;
            continue;
        }
        if (ch == '"' || ch == '\'') quote = ch;
        else if (ch == '[' || ch == '{') { if (++depth > maximumDepth) return false; }
        else if (ch == ']' || ch == '}') depth = std::max (0, depth - 1);
    }
    return true;
}

juce::var parseJsonBounded (const juce::String& text, int maximumDepth)
{
    if (! jsonNestingWithin (text, maximumDepth)) return {};
    return juce::JSON::parse (text);
}
} // namespace ve
