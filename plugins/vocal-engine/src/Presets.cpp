// SPDX-License-Identifier: AGPL-3.0-or-later
#include "Presets.h"
#include <cmath>

namespace ve
{
namespace
{
void setTarget (KnobMap& m, EP p, float at0, float at1, float curve = 1.0f)
{
    for (auto& t : m.targets)
        if (t.param == p) { t.at0 = at0; t.at1 = at1; t.curve = curve; return; }
    m.targets.push_back ({ p, at0, at1, curve });
}

void setRed (KnobMap& m, EP p, float value)
{
    for (auto& r : m.redZone)
        if (r.param == p) { r.value = value; return; }
    m.redZone.push_back ({ p, value });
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
    return s;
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

    auto& lo = m[Lock];
    setTarget (lo, EP::Correction, 0.0f, 1.0f, 0.7f);
    setTarget (lo, EP::RetuneMs, 200.0f, 5.0f, 0.5f);
    setTarget (lo, EP::Humanize, 0.8f, 0.1f);
    setRed (lo, EP::RetuneMs, 0.0f);
    setRed (lo, EP::Humanize, 0.0f);
    setRed (lo, EP::Correction, 1.0f);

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

    auto& la = m[Layers];
    setTarget (la, EP::DoubleMix, 0.0f, 0.8f);
    setTarget (la, EP::DoubleWidth, 0.3f, 1.0f);
    setTarget (la, EP::DoubleDetune, 2.0f, 12.0f);
    setTarget (la, EP::DoubleDelayMs, 8.0f, 25.0f);
    setRed (la, EP::DoubleMix, 1.2f);
    setRed (la, EP::DoubleDetune, 30.0f);

    auto& sp = m[Space];
    setTarget (sp, EP::ReverbSend, 0.0f, 0.6f, 1.5f);
    setTarget (sp, EP::ReverbSize, 0.3f, 0.85f);
    setTarget (sp, EP::DelaySend, 0.0f, 0.35f, 2.0f);
    setTarget (sp, EP::DelayFeedback, 0.2f, 0.45f);
    setTarget (sp, EP::PreDelayMs, 0.0f, 40.0f);
    setTarget (sp, EP::ReverbDamp, 0.7f, 0.4f);
    setRed (sp, EP::ReverbSize, 0.98f);
    setRed (sp, EP::ReverbSend, 1.0f);
    setRed (sp, EP::DelayFeedback, 0.85f);

    return m;
}

Preset make (const char* name, std::array<float, NumKnobs> knobs, std::array<int, NumKnobs> modes, float expression)
{
    Preset p;
    p.name = name;
    p.knobs = knobs;
    p.modes = modes;
    p.expression = expression;
    p.base = defaultBase();
    p.maps = defaultMaps();
    return p;
}

// Knob offsets in knob order: Impact, Lock, Texture, Presence, Layers, Space.
Corner corner (std::array<float, NumKnobs> knob, float reverbDuck = 0.0f, float delayDuck = 0.0f, float delaySend = 0.0f)
{
    Corner c;
    c.knob = knob;
    c.reverbDuck = reverbDuck;
    c.delayDuck = delayDuck;
    c.delaySend = delaySend;
    return c;
}

std::vector<Preset> buildPresets()
{
    std::vector<Preset> v;

    {
        auto p = make ("Aggressive Underground", { 0.7f, 0.35f, 0.55f, 0.65f, 0.2f, 0.25f },
                       { ImpactAggressive, LockTight, TextureGrit, PresenceForward, LayersDouble, SpaceRoom }, 0.5f);
        setTarget (p.maps[Impact], EP::CompThreshDb, -10.0f, -34.0f);
        setTarget (p.maps[Texture], EP::Drive, 3.0f, 28.0f, 1.2f);
        p.corners[WhisperRap]    = corner ({ -0.10f, 0.0f, -0.15f, 0.10f, 0.0f, -0.10f });
        p.corners[WhisperSung]   = corner ({ 0.0f, 0.10f, 0.0f, 0.0f, 0.15f, 0.25f });
        p.corners[ProjectedRap]  = corner ({ 0.15f, 0.0f, 0.15f, 0.0f, 0.0f, -0.10f }, 0.0f, 0.0f, 0.10f);
        p.corners[ProjectedSung] = corner ({ 0.0f, 0.20f, 0.0f, 0.0f, 0.20f, 0.10f });
        v.push_back (p);
    }
    {
        auto p = make ("Melodic Trap", { 0.5f, 0.75f, 0.3f, 0.6f, 0.55f, 0.5f },
                       { ImpactPunch, LockMelodic, TextureAnalog, PresenceForward, LayersDouble, SpaceHall }, 0.5f);
        setTarget (p.maps[Lock], EP::RetuneMs, 120.0f, 2.0f, 0.5f);
        p.corners[WhisperRap]    = corner ({ -0.10f, 0.0f, 0.0f, 0.0f, 0.0f, -0.10f });
        p.corners[WhisperSung]   = corner ({ 0.0f, 0.0f, 0.0f, 0.0f, 0.25f, 0.30f });
        p.corners[ProjectedRap]  = corner ({ 0.15f, -0.15f, 0.0f, 0.0f, 0.0f, -0.15f }, 0.0f, 0.0f, 0.15f);
        p.corners[ProjectedSung] = corner ({ 0.0f, 0.15f, 0.0f, 0.0f, 0.20f, 0.15f }, 0.20f);
        v.push_back (p);
    }
    {
        auto p = make ("Clean Rap", { 0.55f, 0.25f, 0.15f, 0.6f, 0.15f, 0.15f },
                       { ImpactPunch, LockNatural, TextureClean, PresenceNatural, LayersDouble, SpaceRoom }, 0.4f);
        p.corners[WhisperRap]    = corner ({ -0.05f, 0.0f, 0.0f, 0.10f, 0.0f, -0.05f });
        p.corners[WhisperSung]   = corner ({ 0.0f, 0.10f, 0.0f, 0.0f, 0.05f, 0.10f });
        p.corners[ProjectedRap]  = corner ({ 0.10f, 0.0f, 0.05f, 0.0f, 0.0f, -0.05f }, 0.0f, 0.0f, 0.05f);
        p.corners[ProjectedSung] = corner ({ 0.0f, 0.10f, 0.0f, 0.0f, 0.10f, 0.05f });
        v.push_back (p);
    }
    {
        auto p = make ("Atmospheric", { 0.4f, 0.5f, 0.3f, 0.45f, 0.5f, 0.75f },
                       { ImpactSmooth, LockTight, TextureAnalog, PresenceDark, LayersDouble, SpaceAtmosphere }, 0.6f);
        setTarget (p.maps[Space], EP::ReverbSize, 0.5f, 0.92f);
        p.corners[WhisperRap]    = corner ({ 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.10f });
        p.corners[WhisperSung]   = corner ({ 0.0f, 0.0f, 0.0f, -0.10f, 0.20f, 0.20f });
        p.corners[ProjectedRap]  = corner ({ 0.10f, 0.0f, 0.10f, 0.10f, 0.0f, -0.15f }, 0.20f, 0.0f, 0.10f);
        p.corners[ProjectedSung] = corner ({ 0.0f, 0.10f, 0.0f, 0.0f, 0.15f, 0.0f }, 0.25f);
        v.push_back (p);
    }
    {
        auto p = make ("Vintage Double", { 0.5f, 0.2f, 0.4f, 0.5f, 0.7f, 0.35f },
                       { ImpactPunch, LockNatural, TextureAnalog, PresenceNatural, LayersDouble, SpaceEcho }, 0.4f);
        setTarget (p.maps[Layers], EP::DoubleDelayMs, 20.0f, 45.0f);
        setTarget (p.maps[Layers], EP::DoubleWidth, 0.2f, 0.6f);
        setTarget (p.maps[Layers], EP::DoubleDetune, 3.0f, 10.0f);
        p.corners[WhisperRap]    = corner ({ 0.0f, 0.0f, -0.10f, 0.0f, -0.10f, 0.0f });
        p.corners[WhisperSung]   = corner ({ 0.0f, 0.0f, 0.0f, 0.0f, 0.10f, 0.15f });
        p.corners[ProjectedRap]  = corner ({ 0.10f, 0.0f, 0.10f, 0.0f, 0.0f, 0.0f }, 0.0f, 0.0f, 0.10f);
        p.corners[ProjectedSung] = corner ({ 0.0f, 0.05f, 0.0f, 0.0f, 0.10f, 0.10f });
        v.push_back (p);
    }
    {
        auto p = make ("Intimate", { 0.3f, 0.3f, 0.15f, 0.5f, 0.1f, 0.2f },
                       { ImpactSmooth, LockNatural, TextureClean, PresenceNatural, LayersOff, SpaceRoom }, 0.35f);
        p.corners[WhisperRap]    = corner ({ -0.05f, 0.0f, 0.0f, 0.10f, 0.0f, -0.10f });
        p.corners[WhisperSung]   = corner ({ 0.0f, 0.0f, 0.0f, 0.05f, 0.0f, 0.05f });
        p.corners[ProjectedRap]  = corner ({ 0.10f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f });
        p.corners[ProjectedSung] = corner ({ 0.05f, 0.10f, 0.0f, 0.0f, 0.0f, 0.10f });
        v.push_back (p);
    }

    return v;
}
} // namespace

const std::vector<Preset>& factoryPresets()
{
    static const std::vector<Preset> presets = buildPresets();
    return presets;
}

EngineSettings computeSettings (const Preset& preset, const std::array<float, NumKnobs>& knobs)
{
    auto s = preset.base;

    for (int k = 0; k < NumKnobs; ++k)
    {
        const float v = juce::jlimit (0.0f, 1.0f, knobs[(size_t) k]);
        const auto& map = preset.maps[(size_t) k];

        for (const auto& t : map.targets)
            at (s, t.param) = t.at0 + (t.at1 - t.at0) * std::pow (v, t.curve);

        if (v > redZoneStart)
        {
            const float w = (v - redZoneStart) / (1.0f - redZoneStart);
            for (const auto& r : map.redZone)
                at (s, r.param) += (r.value - at (s, r.param)) * w;
        }
    }

    return s;
}
} // namespace ve
