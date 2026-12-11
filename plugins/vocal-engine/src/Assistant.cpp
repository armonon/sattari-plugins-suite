// SPDX-License-Identifier: AGPL-3.0-or-later
#include "Assistant.h"
#include <juce_dsp/juce_dsp.h>
#include <sattari_audio_core/SattariLivePitchEngine.h>
#include <map>

namespace ve::assistant
{
namespace
{
// Level 2 detail indices, per knob (see detailNames).
enum { ImpPunch, ImpWeight, ImpControl, ImpSpeed };
enum { MotRate, MotDepth, MotFeedback, MotMix };
enum { TexWarmth, TexGrit, TexCrush, TexBlend };
enum { PreBody, PreClarity, PreBrightness, PreAir };
enum { LayVoices, LaySpread, LayHumanize, LayBlend };
enum { SpaDistance, SpaWidth, SpaEcho, SpaTail };

juce::String percent (float v) { return juce::String (juce::roundToInt (v * 100.0f)) + "%"; }

juce::String formatEP (int ep, float v)
{
    const auto& info = epInfo (ep);
    const juce::String unit (info.unit);
    if (unit == "dB") return (v >= 0 ? "+" : "") + juce::String (v, 1) + " dB";
    if (unit == "Hz") return juce::String (juce::roundToInt (v)) + " Hz";
    if (unit == "ms") return juce::String (v, 0) + " ms";
    if (unit == "ct") return juce::String (v, 0) + " cents";
    if (unit == "x")  return juce::String (v, 2) + "x";
    if (info.max <= 1.0f) return percent (v);
    return juce::String (v, 2);
}

int findPreset (const juce::String& name)
{
    const auto& presets = factoryPresets();
    for (size_t i = 0; i < presets.size(); ++i)
        if (presets[i].name.equalsIgnoreCase (name)) return (int) i;
    return -1;
}

// Collects intended changes, merges them and turns them into a labelled Plan.
class Builder
{
public:
    explicit Builder (const Context& c) : ctx (c)
    {
        mode.fill (-1);
        knobAbs.fill (std::numeric_limits<float>::quiet_NaN());
        knobMin.fill (0.0f);
        knobMax.fill (1.0f);
    }

    void knob (int k, float d)              { knobDelta[(size_t) k] += d; }
    void setKnob (int k, float v)           { knobAbs[(size_t) k] = v; }
    void atLeast (int k, float v)           { knobMin[(size_t) k] = std::max (knobMin[(size_t) k], v); }
    void atMost (int k, float v)            { knobMax[(size_t) k] = std::min (knobMax[(size_t) k], v); }
    void setMode (int k, int m)             { mode[(size_t) k] = m; }
    void detail (int k, int d, float delta) { detailDelta[(size_t) (k * detailsPerKnob + d)] += delta; }
    void pin (EP p, float v)                { pins[(int) p] = v; }
    void pinBy (EP p, float d)              { pins[(int) p] = (pins.count ((int) p) ? pins[(int) p] : ctx.settings[(size_t) p]) + d; }
    void expression (float d)               { expressionDelta += d; }
    void key (int k, int s)                 { keyValue = k; scaleValue = s; }
    int currentMode (int k) const           { return mode[(size_t) k] >= 0 ? mode[(size_t) k] : ctx.modes[(size_t) k]; }
    float currentKnob (int k) const         { return std::isfinite (knobAbs[(size_t) k]) ? knobAbs[(size_t) k] : ctx.knobs[(size_t) k]; }

    Suggestion finish()
    {
        auto& plan = out.plan;
        for (int k = 0; k < NumKnobs; ++k)
        {
            const int m = mode[(size_t) k];
            if (m >= 0 && m != ctx.modes[(size_t) k])
                plan.push_back ({ Edit::Param, modeIds[k], (float) m, juce::String (knobNames[k]) + " mode: " + modeChoices (k)[m] });
        }
        for (int k = 0; k < NumKnobs; ++k)
        {
            const float from = ctx.knobs[(size_t) k];
            float v = std::isfinite (knobAbs[(size_t) k]) ? knobAbs[(size_t) k] : from;
            v += knobDelta[(size_t) k];
            v = juce::jlimit (0.0f, 1.0f, std::min (std::max (v, knobMin[(size_t) k]), knobMax[(size_t) k]));
            if (std::abs (v - from) > 0.005f)
                plan.push_back ({ Edit::Param, knobIds[k], v, juce::String (knobNames[k]) + " " + percent (from) + " -> " + percent (v) });
        }
        for (int i = 0; i < (int) detailDelta.size(); ++i)
        {
            if (std::abs (detailDelta[(size_t) i]) < 0.005f) continue;
            const int k = i / detailsPerKnob, d = i % detailsPerKnob;
            const float from = ctx.details[(size_t) i];
            const float v = juce::jlimit (0.0f, 1.0f, from + detailDelta[(size_t) i]);
            if (std::abs (v - from) > 0.005f)
                plan.push_back ({ Edit::Param, detailId (k, d), v,
                                  juce::String (knobNames[k]) + " > " + detailNames[k][d] + " " + percent (from) + " -> " + percent (v) });
        }
        for (const auto& [ep, raw] : pins)
        {
            const auto& info = epInfo (ep);
            const float v = juce::jlimit (info.min, info.max, raw);
            plan.push_back ({ Edit::Pin, info.id, v, juce::String ("Studio: ") + info.name + " pinned at " + formatEP (ep, v) });
        }
        if (std::abs (expressionDelta) > 0.005f)
        {
            const float v = juce::jlimit (0.0f, 1.0f, ctx.expression + expressionDelta);
            plan.push_back ({ Edit::Param, pid::expression, v, "Expression " + percent (ctx.expression) + " -> " + percent (v) });
        }
        if (keyValue >= 0 && (keyValue != ctx.key || scaleValue != ctx.scale))
        {
            plan.push_back ({ Edit::Param, pid::key, (float) keyValue, "Key: " + keyNames()[keyValue] });
            plan.push_back ({ Edit::Param, pid::scale, (float) scaleValue, "Scale: " + scaleNames()[scaleValue] });
        }
        return std::move (out);
    }

    const Context& ctx;
    Suggestion out;

private:
    std::array<float, NumKnobs> knobDelta {}, knobAbs {}, knobMin {}, knobMax {};
    std::array<int, NumKnobs> mode {};
    Details detailDelta {};
    std::map<int, float> pins;
    float expressionDelta = 0.0f;
    int keyValue = -1, scaleValue = 0;
};

// ---- Vocabulary for Describe Your Sound and the Quick Actions ----
// Each concept moves real controls by `a`: positive for "more", negative for "less".
using Concept = std::function<void (Builder&, float a)>;

void aggressive (Builder& b, float a)
{
    b.knob (Impact, 0.2f * a); b.detail (Impact, ImpPunch, 0.2f * a); b.knob (Texture, 0.1f * a);
    if (a > 0.6f) b.setMode (Impact, ImpactAggressive);
    if (a < 0) b.setMode (Impact, ImpactSmooth);
}
void smooth (Builder& b, float a)
{
    b.knob (Impact, -0.12f * a); b.detail (Impact, ImpSpeed, -0.15f * a); b.knob (Texture, -0.08f * a); b.detail (Presence, PreBrightness, -0.08f * a);
    if (a > 0.5f) b.setMode (Impact, ImpactSmooth);
}
void punchy (Builder& b, float a)   { b.knob (Impact, 0.15f * a); b.detail (Impact, ImpPunch, 0.3f * a); if (a > 0 && b.currentMode (Impact) == ImpactSmooth) b.setMode (Impact, ImpactPunch); }
void loud (Builder& b, float a)     { b.knob (Impact, 0.2f * a); b.detail (Impact, ImpControl, 0.2f * a); b.knob (Presence, 0.08f * a); }
void dynamic (Builder& b, float a)  { b.knob (Impact, -0.15f * a); b.detail (Impact, ImpControl, -0.2f * a); }
void heavy (Builder& b, float a)    { b.detail (Impact, ImpWeight, 0.3f * a); b.detail (Presence, PreBody, 0.15f * a); }
// Vocal Engine does no pitch correction: tuning words change nothing and say so.
void noTuning (Builder& b, float)
{
    b.out.notes.addIfNotAlreadyThere ("Vocal Engine does no pitch correction or auto-tune: tune the vocal before it if you need to");
}
// Motion: modulation effects. Each one selects its mode and brings the knob in.
void motionMode (Builder& b, float a, int mode, float atLeast)
{
    if (a <= 0)
    {
        if (b.currentMode (Motion) == mode || a < -0.5f) b.knob (Motion, 0.3f * a);
        if (a < -1.0f) b.atMost (Motion, 0.0f);
        return;
    }
    b.setMode (Motion, mode); b.knob (Motion, 0.1f * a); b.atLeast (Motion, atLeast);
}
void chorus (Builder& b, float a)   { motionMode (b, a, MotionChorus, 0.35f); }
void flanger (Builder& b, float a)  { motionMode (b, a, MotionFlanger, 0.4f); if (a > 0) b.detail (Motion, MotFeedback, 0.15f * a); }
void phaser (Builder& b, float a)   { motionMode (b, a, MotionPhaser, 0.4f); }
void tremolo (Builder& b, float a)  { motionMode (b, a, MotionTremolo, 0.4f); }
void wah (Builder& b, float a)      { motionMode (b, a, MotionFilter, 0.45f); }
void robotic (Builder& b, float a)  { flanger (b, a); if (a > 0) { b.detail (Motion, MotFeedback, 0.3f * a); b.detail (Motion, MotRate, 0.25f * a); } }
void motion (Builder& b, float a)
{
    if (a > 0 && b.currentKnob (Motion) < 0.05f && b.currentMode (Motion) == MotionChorus) { chorus (b, a); return; }
    b.knob (Motion, 0.2f * a); b.detail (Motion, MotDepth, 0.15f * a);
}
void still (Builder& b, float a)    { motion (b, -a); if (a > 1.0f) b.atMost (Motion, 0.0f); }
void warm (Builder& b, float a)
{
    b.detail (Texture, TexWarmth, 0.25f * a); b.knob (Texture, 0.08f * a); b.detail (Presence, PreBrightness, -0.08f * a);
    if (a > 0 && b.currentMode (Texture) == TextureClean) b.setMode (Texture, TextureAnalog);
}
void gritty (Builder& b, float a)   { b.knob (Texture, 0.25f * a); b.detail (Texture, TexGrit, 0.2f * a); if (a > 0.5f) b.setMode (Texture, TextureGrit); }
void distorted (Builder& b, float a){ b.knob (Texture, 0.35f * a); b.detail (Texture, TexGrit, 0.3f * a); if (a > 0) { b.setMode (Texture, TextureGrit); b.atLeast (Texture, 0.6f); } }
void lofi (Builder& b, float a)     { b.detail (Texture, TexCrush, 0.35f * a); if (a > 0) { b.setMode (Texture, TextureDigital); b.atLeast (Texture, 0.45f); } else b.knob (Texture, 0.15f * a); }
void clean (Builder& b, float a)
{
    b.knob (Texture, -0.2f * a); b.detail (Texture, TexGrit, -0.2f * a);
    if (a > 0.5f) b.setMode (Texture, TextureClean);
}
void polished (Builder& b, float a) { clean (b, 0.6f * a); b.knob (Presence, 0.1f * a); b.detail (Presence, PreClarity, 0.15f * a); b.knob (Impact, 0.08f * a); }
void bright (Builder& b, float a)   { b.knob (Presence, 0.1f * a); b.detail (Presence, PreBrightness, 0.22f * a); if (a < -0.4f && b.currentMode (Presence) != PresenceRadio) b.setMode (Presence, PresenceDark); }
void airy (Builder& b, float a)     { b.detail (Presence, PreAir, 0.3f * a); b.knob (Presence, 0.05f * a); }
void dark (Builder& b, float a)     { bright (b, -a); b.detail (Presence, PreAir, -0.15f * a); }
void clear (Builder& b, float a)
{
    b.knob (Presence, 0.15f * a); b.detail (Presence, PreClarity, 0.25f * a);
    if (a > 0.5f && b.currentMode (Presence) == PresenceNatural) b.setMode (Presence, PresenceForward);
}
void thick (Builder& b, float a)    { b.detail (Presence, PreBody, 0.25f * a); b.knob (Layers, 0.08f * a); }
void thin (Builder& b, float a)     { thick (b, -a); }
void radio (Builder& b, float a)    { if (a > 0) { b.setMode (Presence, PresenceRadio); b.atLeast (Presence, 0.55f); } else if (b.currentMode (Presence) == PresenceRadio) b.setMode (Presence, PresenceNatural); }
void harsh (Builder& b, float a)
{
    b.detail (Presence, PreBrightness, 0.18f * a);
    if (a < 0) b.pinBy (EP::Deess, -0.2f * a);
}
void sibilant (Builder& b, float a) { b.pinBy (EP::Deess, -0.3f * a); }
void muddy (Builder& b, float a)    { b.pinBy (EP::MudDb, 2.5f * a); b.detail (Presence, PreBody, 0.1f * a); }
void doubled (Builder& b, float a)
{
    if (a <= 0) { b.knob (Layers, 0.3f * a); return; }
    if (b.currentMode (Layers) == LayersOff) b.setMode (Layers, LayersDouble);
    b.knob (Layers, 0.2f * a); b.atLeast (Layers, 0.35f); b.detail (Layers, LayVoices, 0.2f * a);
}
void wide (Builder& b, float a)
{
    if (a > 0 && (b.currentMode (Layers) == LayersOff || b.currentMode (Layers) == LayersDouble)) b.setMode (Layers, LayersWide);
    b.knob (Layers, 0.2f * a); b.detail (Layers, LaySpread, 0.25f * a); b.detail (Space, SpaWidth, 0.2f * a);
    if (a > 0) b.atLeast (Layers, 0.35f);
}
void harmony (Builder& b, float a)
{
    if (a <= 0) { if (b.currentMode (Layers) == LayersHarmony) b.setMode (Layers, LayersDouble); return; }
    b.setMode (Layers, LayersHarmony); b.atLeast (Layers, 0.5f); b.detail (Layers, LayVoices, 0.1f * a);
}
void choir (Builder& b, float a)
{
    if (a <= 0) { if (b.currentMode (Layers) == LayersChoir) b.setMode (Layers, LayersDouble); return; }
    b.setMode (Layers, LayersChoir); b.atLeast (Layers, 0.55f); b.detail (Layers, LaySpread, 0.15f * a);
}
void angelic (Builder& b, float a)  { choir (b, a); if (a > 0) { b.knob (Space, 0.15f * a); b.setMode (Space, SpaceHall); airy (b, 0.5f * a); } }
void mono (Builder& b, float a)     { b.knob (Layers, -0.3f * a); b.detail (Layers, LaySpread, -0.25f * a); b.detail (Space, SpaWidth, -0.25f * a); if (a > 1.2f) b.setMode (Layers, LayersOff); }
void reverb (Builder& b, float a)   { b.knob (Space, 0.2f * a); }
void hall (Builder& b, float a)     { if (a > 0) { b.setMode (Space, SpaceHall); b.atLeast (Space, 0.45f); } b.detail (Space, SpaTail, 0.25f * a); }
void room (Builder& b, float a)     { if (a > 0) b.setMode (Space, SpaceRoom); b.detail (Space, SpaTail, -0.15f * a); }
void echo (Builder& b, float a)
{
    if (a <= 0) { b.detail (Space, SpaEcho, 0.3f * a); b.pin (EP::ThrowAmount, 0.0f); return; }
    b.setMode (Space, SpaceEcho); b.atLeast (Space, 0.4f); b.detail (Space, SpaEcho, 0.2f * a);
}
void throws (Builder& b, float a)   { echo (b, a); if (a > 0) b.pin (EP::ThrowAmount, juce::jlimit (0.2f, 1.0f, 0.5f * a)); }
void atmospheric (Builder& b, float a)
{
    if (a <= 0) { b.knob (Space, 0.2f * a); if (b.currentMode (Space) == SpaceAtmosphere) b.setMode (Space, SpaceRoom); return; }
    b.setMode (Space, SpaceAtmosphere); b.knob (Space, 0.2f * a); b.atLeast (Space, 0.5f); b.pin (EP::AtmosSend, juce::jlimit (0.2f, 1.0f, 0.45f * a));
}
void dry (Builder& b, float a)      { b.knob (Space, -0.25f * a); b.detail (Space, SpaDistance, -0.2f * a); if (a > 1.2f) b.atMost (Space, 0.1f); }
void intimate (Builder& b, float a) { dry (b, a); if (a > 0) { b.setMode (Impact, ImpactSmooth); b.detail (Presence, PreBody, 0.1f * a); } }
void distant (Builder& b, float a)  { b.detail (Space, SpaDistance, 0.35f * a); b.knob (Space, 0.1f * a); }
void expressive (Builder& b, float a){ b.expression (0.25f * a); }

struct Entry { const char* words; Concept apply; };
// Longer phrases are listed before the words they contain.
const std::vector<Entry>& vocabulary()
{
    static const std::vector<Entry> v {
        { "auto tune", noTuning }, { "autotune", noTuning }, { "autotuned", noTuning }, { "pitch corrected", noTuning }, { "pitch correction", noTuning },
        { "in tune", noTuning }, { "hard tune", noTuning }, { "hard tuned", noTuning }, { "t pain", noTuning }, { "natural tune", noTuning },
        { "tuned", noTuning }, { "tune", noTuning }, { "pitchy", noTuning }, { "vocoder", noTuning }, { "talkbox", noTuning },
        { "auto wah", wah }, { "autowah", wah }, { "wah", wah }, { "envelope filter", wah }, { "filtered", wah }, { "filter", wah }, { "sweep", wah },
        { "chorus", chorus }, { "chorused", chorus }, { "shimmer", chorus }, { "shimmery", chorus }, { "lush", chorus },
        { "flanger", flanger }, { "flanged", flanger }, { "flange", flanger }, { "jet", flanger }, { "metallic", robotic }, { "robotic", robotic }, { "robot", robotic },
        { "phaser", phaser }, { "phased", phaser }, { "phasing", phaser }, { "swirl", phaser }, { "swirly", phaser },
        { "tremolo", tremolo }, { "pulsing", tremolo }, { "pulse", tremolo }, { "choppy", tremolo }, { "stutter", tremolo },
        { "wobble", motion }, { "wobbly", motion }, { "modulated", motion }, { "modulation", motion }, { "movement", motion }, { "moving", motion },
        { "static", still }, { "steady", still }, { "unmodulated", still },
        { "in your face", loud }, { "up front", clear }, { "upfront", clear }, { "far away", distant }, { "in the back", distant },
        { "lo fi", lofi }, { "lofi", lofi }, { "bitcrushed", lofi }, { "crushed", lofi }, { "digital", lofi }, { "glitchy", lofi }, { "glitch", lofi },
        { "aggressive", aggressive }, { "angry", aggressive }, { "hype", aggressive }, { "hard", aggressive }, { "energetic", aggressive }, { "intense", aggressive },
        { "smooth", smooth }, { "smoother", smooth }, { "soft", smooth }, { "softer", smooth }, { "gentle", smooth }, { "mellow", smooth }, { "relaxed", smooth }, { "chill", smooth },
        { "punchy", punchy }, { "punch", punchy }, { "snappy", punchy },
        { "loud", loud }, { "louder", loud }, { "compressed", loud }, { "squashed", loud }, { "controlled", loud },
        { "dynamic", dynamic }, { "open", dynamic }, { "heavy", heavy }, { "weight", heavy }, { "weighty", heavy },
        { "warm", warm }, { "warmer", warm }, { "analog", warm }, { "vintage", warm }, { "tape", warm },
        { "gritty", gritty }, { "grit", gritty }, { "dirty", gritty }, { "raw", gritty }, { "crunchy", gritty }, { "crunch", gritty },
        { "distorted", distorted }, { "distortion", distorted }, { "saturated", distorted }, { "overdriven", distorted }, { "fuzz", distorted }, { "fuzzy", distorted },
        { "clean", clean }, { "cleaner", clean }, { "pristine", clean },
        { "polished", polished }, { "pop", polished }, { "professional", polished }, { "radio ready", polished }, { "commercial", polished },
        { "bright", bright }, { "brighter", bright }, { "crisp", bright }, { "crispy", bright }, { "shiny", bright }, { "sparkle", bright }, { "sparkly", bright },
        { "airy", airy }, { "air", airy }, { "breathy", airy },
        { "dark", dark }, { "darker", dark }, { "muffled", dark }, { "moody", dark }, { "warm and dark", dark },
        { "clear", clear }, { "clearer", clear }, { "clarity", clear }, { "present", clear }, { "presence", clear }, { "forward", clear }, { "intelligible", clear },
        { "thick", thick }, { "thicker", thick }, { "full", thick }, { "fuller", thick }, { "fat", thick }, { "rich", thick }, { "body", thick },
        { "thin", thin }, { "thinner", thin },
        { "telephone", radio }, { "phone", radio }, { "radio", radio }, { "walkie talkie", radio }, { "megaphone", radio },
        { "harsh", harsh }, { "harshness", harsh }, { "piercing", harsh }, { "shrill", harsh },
        { "sibilant", sibilant }, { "sibilance", sibilant }, { "esses", sibilant }, { "ess", sibilant },
        { "muddy", muddy }, { "mud", muddy }, { "boomy", muddy }, { "boxy", muddy },
        { "doubled", doubled }, { "doubles", doubled }, { "double", doubled }, { "stacked", doubled }, { "stacks", doubled }, { "stack", doubled }, { "layered", doubled }, { "layers", doubled },
        { "wide", wide }, { "wider", wide }, { "stereo", wide }, { "spread", wide }, { "huge", wide }, { "big", wide }, { "bigger", wide },
        { "harmony", harmony }, { "harmonies", harmony }, { "harmonized", harmony }, { "thirds", harmony },
        { "choir", choir }, { "gospel", choir }, { "backing vocals", choir }, { "backing", choir }, { "backings", choir }, { "ensemble", choir },
        { "angelic", angelic }, { "ethereal", angelic }, { "heavenly", angelic }, { "church", angelic },
        { "mono", mono }, { "narrow", mono }, { "narrower", mono }, { "focused", mono },
        { "reverb", reverb }, { "reverby", reverb }, { "wet", reverb }, { "wetter", reverb }, { "space", reverb }, { "spacious", reverb }, { "roomy", reverb }, { "ambience", reverb },
        { "hall", hall }, { "cathedral", hall }, { "epic", hall }, { "cinematic", hall }, { "massive", hall },
        { "room", room }, { "booth", room },
        { "echo", echo }, { "echoes", echo }, { "delay", echo }, { "delays", echo }, { "slapback", echo }, { "slap", echo },
        { "throws", throws }, { "throw", throws }, { "delay throws", throws },
        { "atmospheric", atmospheric }, { "atmosphere", atmospheric }, { "dreamy", atmospheric }, { "ambient", atmospheric }, { "drowned", atmospheric },
        { "washed", atmospheric }, { "hazy", atmospheric }, { "haze", atmospheric }, { "underwater", atmospheric }, { "spacey", atmospheric }, { "trippy", atmospheric },
        { "dry", dry }, { "drier", dry }, { "close", dry }, { "closer", dry },
        { "intimate", intimate }, { "whispery", intimate },
        { "distant", distant }, { "far", distant }, { "background", distant }, { "behind", distant },
        { "expressive", expressive }, { "alive", expressive }, { "reactive", expressive }, { "lively", expressive },
    };
    return v;
}

// Genre and style words that point at a factory preset.
const std::vector<std::pair<const char*, const char*>>& presetWords()
{
    static const std::vector<std::pair<const char*, const char*>> v {
        { "drill", "Drill" }, { "trap", "Melodic Trap" }, { "underground", "Aggressive Underground" }, { "street", "Raw Street" },
        { "radio", "Radio Hip-Hop" }, { "hip hop", "Radio Hip-Hop" }, { "rap", "Clean Rap" }, { "ad libs", "Drowned Ad-Libs" },
        { "adlibs", "Drowned Ad-Libs" }, { "pop", "Clean Pop" }, { "psychedelic", "Psychedelic" }, { "choir", "Choir Backing" },
        { "harmonies", "Harmonic Backing" }, { "dark", "Dark Vocals" }, { "distorted", "Distorted" }, { "experimental", "Experimental Vox" },
        { "vintage", "Vintage Double" }, { "intimate", "Intimate" }, { "atmospheric", "Atmospheric" }, { "stereo", "Stereo Melodic" },
    };
    return v;
}

const juce::StringArray& stopWords()
{
    static const juce::StringArray w { "a", "an", "the", "and", "or", "but", "with", "of", "to", "my", "it", "its", "is", "be", "make", "sound",
                                       "sounds", "sounding", "vocal", "vocals", "voice", "like", "i", "want", "need", "please", "some", "bit",
                                       "lot", "little", "kind", "sort", "on", "in", "for", "that", "this", "me", "can", "you", "get", "give",
                                       "add", "keep", "also", "just", "feel", "feeling", "vibe", "style", "type", "track", "song", "beat", "so", "too",
                                       "very", "really", "super", "more", "less", "not", "no", "without", "much", "way", "slightly", "subtle",
                                       "touch", "extremely", "less", "reduce", "remove", "lower", "fewer", "dont", "don't", "isn't", "should", "would",
                                       "like", "than", "over", "under", "all", "maybe", "um", "then", "while", "at", "end", "of", "lines", "line",
                                       "key", "enough", "neither", "nor", "any", "anymore", "tweak", "change", "it", "doesnt", "shouldnt",
                                       "wont", "arent", "nothing", "never" };
    return w;
}

int parseKeyName (const juce::String& word)
{
    static const std::map<juce::String, int> names {
        { "c", 0 }, { "c#", 1 }, { "db", 1 }, { "d", 2 }, { "d#", 3 }, { "eb", 3 }, { "e", 4 }, { "f", 5 }, { "f#", 6 }, { "gb", 6 },
        { "g", 7 }, { "g#", 8 }, { "ab", 8 }, { "a", 9 }, { "a#", 10 }, { "bb", 10 }, { "b", 11 }
    };
    const auto it = names.find (word);
    return it != names.end() ? it->second : -1;
}
} // namespace

// ---------------------------------------------------------------------------------
// Context
// ---------------------------------------------------------------------------------

Context contextFrom (VocalEngineProcessor& p)
{
    Context c;
    for (int k = 0; k < NumKnobs; ++k)
    {
        c.knobs[(size_t) k] = p.value (knobIds[k]);
        c.modes[(size_t) k] = juce::roundToInt (p.value (modeIds[k]));
        for (int d = 0; d < detailsPerKnob; ++d) c.details[(size_t) (k * detailsPerKnob + d)] = p.value (detailId (k, d));
    }
    c.settings = p.liveView.load().settings;
    c.expression = p.value (pid::expression);
    c.key = juce::roundToInt (p.value (pid::key));
    c.scale = juce::roundToInt (p.value (pid::scale));
    return c;
}

// ---------------------------------------------------------------------------------
// Describe Your Sound
// ---------------------------------------------------------------------------------

namespace
{
constexpr int maxDescribeLength = 1000;   // characters; keeps the message thread responsive

bool isNegator (const juce::String& w)
{
    return w == "less" || w == "not" || w == "no" || w == "without" || w == "fewer" || w == "reduce" || w == "remove"
        || w == "lower" || w == "dont" || w == "isnt" || w == "minus" || w == "cut" || w == "never" || w == "neither"
        || w == "doesnt" || w == "shouldnt" || w == "wont" || w == "arent" || w == "nothing";
}
bool isSoftener (const juce::String& w)
{
    return w == "slightly" || w == "subtle" || w == "subtly" || w == "touch" || w == "bit" || w == "little" || w == "hint";
}
bool isIntensifier (const juce::String& w)
{
    return w == "very" || w == "really" || w == "super" || w == "much" || w == "lots" || w == "extremely" || w == "way"
        || w == "crazy" || w == "insanely" || w == "massively" || w == "heavily";
}
// "brighter", "wider", "drier": a comparative states its own direction.
bool isComparative (const juce::String& w) { return w.length() > 4 && w.endsWith ("er"); }
} // namespace

Suggestion describe (const juce::String& rawText, const Context& ctx)
{
    Builder b (ctx);

    // Bounded input; curly apostrophes and quotes read like ASCII ("don’t" is "dont").
    auto text = rawText.substring (0, maxDescribeLength)
                    .replaceCharacter ((juce::juce_wchar) 0x2019, '\'').replaceCharacter ((juce::juce_wchar) 0x2018, '\'')
                    .replaceCharacter ((juce::juce_wchar) 0x201c, '"').replaceCharacter ((juce::juce_wchar) 0x201d, '"');
    text = text.replace ("-", " ").replace ("'", "");
    // Punctuation ends a phrase: modifiers and negation never reach across it.
    for (auto c : juce::String (",.;:!?\n")) text = text.replace (juce::String::charToString (c), " | ");
    for (auto c : juce::String ("()\"/&+\t\r")) text = text.replaceCharacter (c, ' ');
    juce::StringArray original;
    original.addTokens (text, " ", "");
    original.removeEmptyStrings();
    juce::StringArray tokens;
    for (const auto& t : original) tokens.add (t == "but" || t == "But" ? juce::String ("|") : t.toLowerCase());

    auto boundaryAt = [&tokens] (int i) { return i >= tokens.size() || tokens[i] == "|"; };

    // A key name with major/minor: "in C minor", "key of F# major", "Eb maj", "F sharp minor".
    // "a" is usually the article ("a minor tweak", "a major hall"): it is a key only after
    // "in"/"key"/"key of", or as a whole phrase of its own ("A minor").
    auto keyAt = [&] (int i, int& key, int& scale) -> int
    {
        juce::String name = tokens[i];
        int next = i + 1;
        if (next < tokens.size() && (tokens[next] == "sharp" || tokens[next] == "flat"))
        {
            name += tokens[next] == "sharp" ? "#" : "b";
            ++next;
        }
        key = parseKeyName (name);
        if (key < 0 || next >= tokens.size()) return 0;
        const auto& q = tokens[next];
        const bool major = q == "major" || q == "maj", minor = q == "minor" || q == "min" || q == "m";
        if (! major && ! minor) return 0;
        scale = major ? 1 : 2;
        const bool keyContext = (i >= 1 && (tokens[i - 1] == "in" || tokens[i - 1] == "key"))
                             || (i >= 2 && tokens[i - 1] == "of" && tokens[i - 2] == "key");
        if (tokens[i] == "a" && ! keyContext && ! (boundaryAt (next + 1) && (i == 0 || boundaryAt (i - 1) || original[i] == "A")))
            return 0;
        return next + 1 - i;
    };

    float pendingAmount = 1.0f;
    int pendingLife = 0;          // words left before a modifier lapses
    bool carrying = false;        // a negation carried over "or"/"and"/"nor"
    bool matchedAny = false;
    juce::StringArray understood;

    for (int i = 0; i < tokens.size();)
    {
        const auto& w = tokens[i];
        if (w == "|") { pendingLife = 0; carrying = false; ++i; continue; }

        // Intensity and direction words apply to the next concept within three words. An
        // explicit word replaces a negation carried over a conjunction ("no reverb and more delay").
        auto modify = [&] (float amount)
        {
            if (carrying) { carrying = false; pendingLife = 0; }
            pendingAmount = (pendingLife > 0 ? pendingAmount : 1.0f) * amount;
            pendingLife = 3;
        };
        if (isNegator (w))      { modify (-1.0f); ++i; continue; }
        if (isSoftener (w))     { modify (0.5f); ++i; continue; }
        if (isIntensifier (w))  { modify (1.6f); ++i; continue; }
        if (w == "more" || w == "extra") { modify (1.0f); ++i; continue; }
        if (w == "too")
        {
            // "too bright", "not too bright", "don't make it too bright", "way too much reverb":
            // all ask for less. "too" sets the direction; a negation before it does not flip it back.
            if (carrying) { carrying = false; pendingLife = 0; }
            pendingAmount = -(pendingLife > 0 ? std::abs (pendingAmount) : 1.0f);
            pendingLife = 3;
            ++i;
            continue;
        }

        {
            int key = -1, scale = 0;
            if (const int used = keyAt (i, key, scale))
            {
                b.key (key, scale);
                understood.add (keyNames()[key] + (scale == 1 ? " major" : " minor"));
                i += used;
                matchedAny = true;
                pendingLife = 0;
                continue;
            }
        }

        // Words that never cross a phrase boundary.
        const int maxLen = [&] { int n = 0; while (n < 4 && ! boundaryAt (i + n)) ++n; return n; }();
        auto phraseOf = [&] (int len)
        {
            juce::StringArray part;
            for (int j = 0; j < len; ++j) part.add (tokens[i + j]);
            return part.joinIntoString (" ");
        };

        // Genre and style words suggest a preset, even when they also move controls ("pop", "dark").
        if (b.out.presetIndex < 0)
            for (int len = maxLen; len >= 1 && b.out.presetIndex < 0; --len)
            {
                const auto phrase = phraseOf (len);
                for (const auto& [word, preset] : presetWords())
                    if (phrase == word) { b.out.presetIndex = findPreset (preset); break; }
            }

        // Concepts: try the longest phrase first (up to four words).
        bool hit = false;
        for (int len = maxLen; len >= 1 && ! hit; --len)
        {
            const auto phrase = phraseOf (len);
            for (const auto& e : vocabulary())
            {
                if (phrase != e.words) continue;
                const bool explicitAmount = pendingLife > 0;
                float amount = explicitAmount ? pendingAmount : 1.0f;
                if (carrying && isComparative (tokens[i])) amount = 1.0f;
                int used = len;
                // "not bright enough" asks for more; "bright enough" asks for nothing.
                if (i + len < tokens.size() && tokens[i + len] == "enough")
                {
                    amount = amount < 0 ? -amount : 0.0f;
                    ++used;
                }
                if (std::abs (amount) > 1.0e-6f)
                {
                    e.apply (b, amount);
                    understood.add ((amount < 0 ? "less " : amount > 1.2f ? "very " : amount < 0.8f ? "a bit " : "") + phrase);
                }
                else understood.add (phrase + " as it is");
                i += used;
                // A negation covers a list: "no reverb or delay", "without doubles and harmonies".
                if (explicitAmount && amount < 0 && i < tokens.size() && (tokens[i] == "or" || tokens[i] == "and" || tokens[i] == "nor"))
                {
                    carrying = true;
                    pendingAmount = amount;
                    pendingLife = 3;
                }
                else
                {
                    carrying = false;
                    pendingLife = 0;
                }
                hit = matchedAny = true;
                break;
            }
        }
        if (hit) continue;
        if (pendingLife > 0) --pendingLife;
        if (! stopWords().contains (w) && w.length() > 2 && ! w.containsOnly ("0123456789") && b.out.unknown.size() < 20)
            b.out.unknown.addIfNotAlreadyThere (w);
        ++i;
    }

    if (matchedAny) b.out.notes.add ("Heard: " + understood.joinIntoString (", "));
    else            b.out.notes.add ("Nothing in that description maps to a control yet. Try words like brighter, warmer, wider, more reverb, harmonies, robotic, dry, punchy.");
    if (rawText.length() > maxDescribeLength) b.out.notes.add ("Only the first " + juce::String (maxDescribeLength) + " characters were read.");
    if (b.out.presetIndex >= 0) b.out.notes.add ("The \"" + factoryPresets()[(size_t) b.out.presetIndex].name + "\" preset is a close starting point.");
    auto s = b.finish();
    return s;
}

// ---------------------------------------------------------------------------------
// Quick Actions
// ---------------------------------------------------------------------------------

const std::vector<QuickAction>& builtInActions()
{
    static const std::vector<QuickAction> actions {
        { "More Aggressive", "More punch, a harder compressor and a little grit" },
        { "Smoother",        "Gentler compression, softer highs" },
        { "Brighter",        "More presence and air" },
        { "Warmer",          "Analog warmth, slightly darker top" },
        { "Clearer",         "Clarity forward, less mud" },
        { "Wider",           "Stereo layers and a wider room" },
        { "Add Doubles",     "Doubled vocal" },
        { "Add Harmonies",   "In-key harmony voices" },
        { "Add Choir",       "A choir behind the lead" },
        { "More Space",      "More reverb" },
        { "Drier",           "Pull the reverb and delay back" },
        { "Delay Throws",    "Echoes in the gaps between phrases" },
        { "Atmosphere",      "A long, dark wash behind the vocal" },
        { "Chorus",          "A lush chorus shimmer under the voice" },
        { "Phaser",          "A slow, swirling phaser sweep" },
        { "Auto-Wah",        "A filter that opens as you sing louder" },
        { "Less Harsh",      "Tame sibilance and brightness" },
        { "Radio Ready",     "Polished, loud, forward" },
        { "Lo-Fi",           "Crushed, digital texture" },
        { "Reset Details",   "All Level 2 details back to the preset's values" },
    };
    return actions;
}

Suggestion quickAction (int index, const Context& ctx)
{
    Builder b (ctx);
    switch (index)
    {
        case 0:  aggressive (b, 1.0f); break;
        case 1:  smooth (b, 1.0f); break;
        case 2:  bright (b, 1.0f); airy (b, 0.6f); break;
        case 3:  warm (b, 1.0f); break;
        case 4:  clear (b, 1.0f); muddy (b, -0.8f); break;
        case 5:  wide (b, 1.0f); break;
        case 6:  doubled (b, 1.0f); break;
        case 7:  harmony (b, 1.0f); break;
        case 8:  choir (b, 1.0f); break;
        case 9:  reverb (b, 1.0f); break;
        case 10: dry (b, 1.0f); b.detail (Space, SpaEcho, -0.15f); break;
        case 11: throws (b, 1.0f); break;
        case 12: atmospheric (b, 1.0f); break;
        case 13: chorus (b, 1.0f); break;
        case 14: phaser (b, 1.0f); break;
        case 15: wah (b, 1.0f); break;
        case 16: harsh (b, -1.0f); sibilant (b, -0.6f); break;
        case 17: polished (b, 1.0f); loud (b, 0.6f); break;
        case 18: lofi (b, 1.0f); break;
        case 19:
            for (int i = 0; i < (int) ctx.details.size(); ++i) b.detail (i / detailsPerKnob, i % detailsPerKnob, 0.5f - ctx.details[(size_t) i]);
            break;
        default: break;
    }
    if (juce::isPositiveAndBelow (index, (int) builtInActions().size()))
        b.out.notes.add (builtInActions()[(size_t) index].description);
    return b.finish();
}

namespace
{
juce::var planToVar (const Plan& plan)
{
    juce::Array<juce::var> list;
    for (const auto& e : plan)
    {
        auto* o = new juce::DynamicObject();
        o->setProperty ("kind", e.kind == Edit::Param ? "param" : e.kind == Edit::Pin ? "pin" : "unpin");
        o->setProperty ("id", e.id);
        o->setProperty ("value", e.value);
        o->setProperty ("label", e.label);
        list.add (juce::var (o));
    }
    return list;
}

Plan planFromVar (const juce::var& v)
{
    Plan plan;
    if (auto* list = v.getArray())
        for (const auto& item : *list)
        {
            if (plan.size() >= 256) break;
            Edit e;
            const auto kind = item["kind"].toString();
            e.kind = kind == "pin" ? Edit::Pin : kind == "unpin" ? Edit::Unpin : Edit::Param;
            e.id = item["id"].toString().substring (0, 64);
            e.value = (float) (double) item["value"];
            e.label = item["label"].toString().substring (0, 200);
            if (e.id.isNotEmpty() && std::isfinite (e.value)) plan.push_back (e);
        }
    return plan;
}

// The same limits whether an action comes from the panel or from the file.
CustomAction sanitised (const CustomAction& a)
{
    CustomAction c;
    c.name = a.name.trim().substring (0, 48);
    c.text = a.text.trim().substring (0, 500);
    for (const auto& e : a.plan)
    {
        if (c.plan.size() >= 256) break;
        const bool allowed = e.kind == Edit::Param ? CustomActions::isAllowedParam (e.id) : epFromId (e.id) >= 0;
        if (! allowed || ! std::isfinite (e.value) || e.id.length() > 64) continue;
        auto copy = e;
        copy.label = copy.label.substring (0, 200);
        c.plan.push_back (copy);
    }
    return c;
}

// User files are shared by every instance of the plugin, in this process and in others:
// an in-process mutex (InterProcessLock does not exclude threads of one process on every
// platform) and an inter-process lock named after the file.
juce::CriticalSection& userFileMutex()
{
    static juce::CriticalSection m;
    return m;
}

class UserFileLock
{
public:
    explicit UserFileLock (const juce::File& f)
        : inProcess (userFileMutex()),
          interProcess ("SattariVE-" + juce::String::toHexString (f.getFullPathName().hashCode64()))
    {
        locked = interProcess.enter (3000);
    }
    ~UserFileLock() { if (locked) interProcess.exit(); }
    bool isLocked() const { return locked; }

private:
    const juce::ScopedLock inProcess;
    juce::InterProcessLock interProcess;
    bool locked = false;
};

juce::Result writeJson (const juce::File& file, const juce::var& root)
{
    if (! file.getParentDirectory().createDirectory()) return juce::Result::fail ("Could not create " + file.getParentDirectory().getFullPathName());
    // replaceWithText writes a temporary file and moves it over the old one (atomic).
    return file.replaceWithText (juce::JSON::toString (root)) ? juce::Result::ok() : juce::Result::fail ("Could not write " + file.getFullPathName());
}
} // namespace

bool CustomActions::isAllowedParam (const juce::String& id)
{
    // User-facing controls only: never Quality, bypass, input/output gain, morphing, Smart
    // Motion or the rack (slot types, bypass, controls, macros).
    static const juce::StringArray allowed = []
    {
        juce::StringArray ids;
        for (int k = 0; k < NumKnobs; ++k)
        {
            ids.add (knobIds[k]);
            ids.add (modeIds[k]);
            for (int d = 0; d < detailsPerKnob; ++d) ids.add (detailId (k, d));
        }
        ids.add (pid::expression);
        ids.add (pid::key);
        ids.add (pid::scale);
        for (int bus = 0; bus < NumBuses; ++bus)
            for (int prop = 0; prop < NumBusProps; ++prop)
                if (busHasProp (bus, prop)) ids.add (busId (bus, prop));
        return ids;
    }();
    return allowed.contains (id);
}

CustomActions::CustomActions (juce::File f) : file (std::move (f)) { reload(); }

std::vector<CustomAction> CustomActions::readFile() const
{
    std::vector<CustomAction> list;
    if (! file.existsAsFile() || file.getSize() > 1024 * 1024) return list;
    const auto root = ve::parseJsonBounded (file.loadFileAsString());
    if (auto* items = root["actions"].getArray())
        for (const auto& item : *items)
        {
            if ((int) list.size() >= maxActions) break;
            CustomAction raw;
            raw.name = item["name"].toString();
            raw.text = item["text"].toString();
            raw.plan = planFromVar (item["plan"]);
            const auto a = sanitised (raw);
            if (a.name.isNotEmpty() && (a.text.isNotEmpty() || ! a.plan.empty())) list.push_back (a);
        }
    return list;
}

void CustomActions::reload()
{
    const juce::ScopedLock lock (userFileMutex());
    actions = readFile();
}

juce::Result CustomActions::write (const std::vector<CustomAction>& list) const
{
    juce::Array<juce::var> items;
    for (const auto& a : list)
    {
        auto* o = new juce::DynamicObject();
        o->setProperty ("name", a.name);
        o->setProperty ("text", a.text);
        o->setProperty ("plan", planToVar (a.plan));
        items.add (juce::var (o));
    }
    auto* root = new juce::DynamicObject();
    root->setProperty ("format", "sattari-vocal-engine-quick-actions");
    root->setProperty ("actions", items);
    return writeJson (file, juce::var (root));
}

juce::Result CustomActions::add (const CustomAction& a)
{
    const auto copy = sanitised (a);
    if (copy.name.isEmpty()) return juce::Result::fail ("Give the action a name.");
    if (copy.text.isEmpty() && copy.plan.empty())
        return juce::Result::fail (a.plan.empty() ? "The action needs a description or a list of changes."
                                                  : "An action can only change the knobs, modes, details, Expression, key, mixer and Studio pins.");
    UserFileLock lock (file);
    if (! lock.isLocked()) return juce::Result::fail ("Another Vocal Engine is saving its actions. Try again.");
    auto list = readFile();   // what other instances saved since we last read
    bool replaced = false;
    for (auto& existing : list)
        if (existing.name.equalsIgnoreCase (copy.name)) { existing = copy; replaced = true; break; }
    if (! replaced)
    {
        if ((int) list.size() >= maxActions)
        {
            actions = list;
            return juce::Result::fail ("You can keep up to " + juce::String (maxActions) + " custom actions. Delete one first.");
        }
        list.push_back (copy);
    }
    const auto r = write (list);
    actions = r.wasOk() ? list : readFile();
    return r;
}

juce::Result CustomActions::remove (int index)
{
    if (! juce::isPositiveAndBelow (index, (int) actions.size())) return juce::Result::fail ("No such action.");
    const auto name = actions[(size_t) index].name;
    UserFileLock lock (file);
    if (! lock.isLocked()) return juce::Result::fail ("Another Vocal Engine is saving its actions. Try again.");
    auto list = readFile();
    const auto it = std::find_if (list.begin(), list.end(), [&name] (const CustomAction& x) { return x.name.equalsIgnoreCase (name); });
    if (it == list.end()) { actions = list; return juce::Result::ok(); }   // already gone
    list.erase (it);
    const auto r = write (list);
    actions = r.wasOk() ? list : readFile();
    return r;
}

Suggestion CustomActions::run (int index, const Context& ctx) const
{
    if (! juce::isPositiveAndBelow (index, (int) actions.size())) return {};
    const auto& a = actions[(size_t) index];
    if (a.text.isNotEmpty()) return describe (a.text, ctx);
    Suggestion s;
    s.plan = a.plan;
    s.notes.add ("Your action \"" + a.name + "\"");
    return s;
}

// ---------------------------------------------------------------------------------
// Audio analysis
// ---------------------------------------------------------------------------------

namespace
{
// Krumhansl-Kessler key profiles.
constexpr float majorProfile[12] { 6.35f, 2.23f, 3.48f, 2.33f, 4.38f, 4.09f, 2.52f, 5.19f, 2.39f, 3.66f, 2.29f, 2.88f };
constexpr float minorProfile[12] { 6.33f, 2.68f, 3.52f, 5.38f, 2.60f, 3.53f, 2.54f, 4.75f, 3.98f, 2.69f, 3.34f, 3.17f };

float correlate (const std::array<float, 12>& chroma, const float* profile, int root)
{
    float mc = 0, mp = 0;
    for (int i = 0; i < 12; ++i) { mc += chroma[(size_t) i]; mp += profile[i]; }
    mc /= 12; mp /= 12;
    float num = 0, dc = 0, dp = 0;
    for (int i = 0; i < 12; ++i)
    {
        const float c = chroma[(size_t) ((i + root) % 12)] - mc, p = profile[i] - mp;
        num += c * p; dc += c * c; dp += p * p;
    }
    return dc > 0 && dp > 0 ? num / std::sqrt (dc * dp) : 0.0f;
}

float percentile (std::vector<float> v, float q)
{
    if (v.empty()) return 0.0f;
    const auto idx = (size_t) juce::jlimit (0, (int) v.size() - 1, (int) std::lround (q * (float) (v.size() - 1)));
    std::nth_element (v.begin(), v.begin() + (long) idx, v.end());
    return v[idx];
}
} // namespace

namespace
{
std::atomic<int> runningAnalyses { 0 };
struct RunningAnalysis
{
    RunningAnalysis()  { ++runningAnalyses; }
    ~RunningAnalysis() { --runningAnalyses; }
};

// Mid/side energy and peak, accumulated while the signal is mixed to mono.
struct StereoStats
{
    double mid2 = 0, side2 = 0;
    float peak = 0;
    void add (float l, float r)
    {
        const float m = 0.5f * (l + r), s = 0.5f * (l - r);
        mid2 += (double) m * m; side2 += (double) s * s;
        peak = std::max (peak, std::max (std::abs (l), std::abs (r)));
    }
};

AudioFeatures analyseMono (const std::vector<float>& mono, double sr, const StereoStats& stats, const std::atomic<bool>* cancel);
} // namespace

int analysesRunning() { return runningAnalyses.load(); }

AudioFeatures analyse (const juce::AudioBuffer<float>& input, double sr, const std::atomic<bool>* cancel)
{
    const RunningAnalysis running;
    if (sr <= 0 || input.getNumChannels() == 0 || input.getNumSamples() < 1024) return {};
    const int n = std::min (input.getNumSamples(), (int) (sr * 90.0));
    const float* l = input.getReadPointer (0);
    const float* r = input.getNumChannels() > 1 ? input.getReadPointer (1) : l;
    std::vector<float> mono ((size_t) n);
    StereoStats stats;
    for (int i = 0; i < n; ++i)
    {
        mono[(size_t) i] = 0.5f * (l[i] + r[i]);
        stats.add (l[i], r[i]);
    }
    return analyseMono (mono, sr, stats, cancel);
}

namespace
{
AudioFeatures analyseMono (const std::vector<float>& mono, double sr, const StereoStats& stats, const std::atomic<bool>* cancel)
{
    AudioFeatures f;
    const int n = (int) mono.size();
    if (sr <= 0 || n < 1024) return f;
    f.seconds = (float) (n / sr);
    auto cancelled = [cancel] { return cancel != nullptr && cancel->load(); };
    const double mid2 = stats.mid2, side2 = stats.side2;
    const float peak = stats.peak;
    f.width = mid2 > 1e-12 ? (float) std::sqrt (side2 / mid2) : 0.0f;

    // Short-term level, 10 ms frames.
    const int frame = std::max (64, (int) (sr * 0.01));
    std::vector<float> levelDb;
    for (int i = 0; i + frame <= n; i += frame)
    {
        double e = 0;
        for (int j = 0; j < frame; ++j) e += (double) mono[(size_t) (i + j)] * mono[(size_t) (i + j)];
        levelDb.push_back ((float) (10.0 * std::log10 (e / frame + 1e-12)));
    }
    const float loudest = levelDb.empty() ? -100.0f : percentile (levelDb, 0.95f);
    std::vector<float> active;
    double activeE = 0;
    for (auto d : levelDb) if (d > loudest - 30.0f && d > -60.0f) { active.push_back (d); activeE += std::pow (10.0, d / 10.0); }
    f.activeSeconds = (float) active.size() * (float) frame / (float) sr;
    if (active.empty()) return f;
    const double activeRms = std::sqrt (activeE / (double) active.size());
    f.lufs = (float) (20.0 * std::log10 (activeRms + 1e-12)) - 0.7f;
    f.crestDb = 20.0f * std::log10 (std::max (peak, 1e-6f) / (float) std::max (activeRms, 1e-9));
    f.dynamicRangeDb = percentile (active, 0.95f) - percentile (active, 0.10f);
    if (cancelled()) return f;

    // Reverb: the level 40-80 ms after a phrase drops, relative to the phrase. A dry vocal
    // falls to the noise floor (60+ dB down); a wet one keeps a tail 15-30 dB down. Short
    // windows, so the next note does not start inside them.
    std::vector<float> tails;
    for (size_t i = 1; i + 9 < levelDb.size(); ++i)
    {
        if (levelDb[i] < loudest - 12.0f || levelDb[i + 1] > levelDb[i] - 3.0f || levelDb[i - 1] < levelDb[i] - 3.0f) continue;
        float tail = levelDb[i + 4];
        for (size_t j = i + 5; j <= i + 8; ++j) tail = std::min (tail, levelDb[j]);
        if (levelDb[i] - tail < 6.0f) continue;   // not the end of a phrase
        tails.push_back (tail - levelDb[i]);
    }
    if (! tails.empty()) f.reverb = juce::jlimit (0.0f, 1.0f, (percentile (tails, 0.5f) + 60.0f) / 45.0f);

    // Spectrum of the active frames.
    constexpr int order = 11, size = 1 << order;
    juce::dsp::FFT fft (order);
    juce::dsp::WindowingFunction<float> window (size, juce::dsp::WindowingFunction<float>::hann);
    std::vector<float> buffer ((size_t) size * 2);
    double low = 0, mud = 0, pres = 0, air = 0, sib = 0, total = 0;
    const double binHz = sr / size;
    for (int start = 0; start + size <= n; start += size / 2)
    {
        if (cancelled()) return f;
        double e = 0;
        for (int j = 0; j < size; ++j) e += (double) mono[(size_t) (start + j)] * mono[(size_t) (start + j)];
        const float db = (float) (10.0 * std::log10 (e / size + 1e-12));
        if (db < loudest - 25.0f) continue;
        std::fill (buffer.begin(), buffer.end(), 0.0f);
        std::copy (mono.begin() + start, mono.begin() + start + size, buffer.begin());
        window.multiplyWithWindowingTable (buffer.data(), size);
        fft.performFrequencyOnlyForwardTransform (buffer.data());
        for (int k = 1; k < size / 2; ++k)
        {
            const double hz = k * binHz, p = (double) buffer[(size_t) k] * buffer[(size_t) k];
            if (hz < 60 || hz > 16000) continue;
            total += p;
            if (hz < 250) low += p;
            else if (hz < 500) mud += p;
            if (hz >= 2000 && hz < 5000) pres += p;
            if (hz >= 5000 && hz < 10000) sib += p;
            if (hz >= 8000) air += p;
        }
    }
    if (total > 0)
    {
        f.lowRatio = (float) (low / total); f.mudRatio = (float) (mud / total); f.presenceRatio = (float) (pres / total);
        f.airRatio = (float) (air / total); f.sibilanceRatio = (float) (sib / total);
    }

    // Pitch: distribution of sung notes and how close they sit to the semitone grid.
    sattari::dsp::LivePitchTracker tracker;
    tracker.prepare (sr, 70.0, 1100.0, 256);
    std::vector<float> hz, cents;
    int voiced = 0, frames = 0;
    for (int i = 0; i + 256 <= n; i += 256)
    {
        if ((i & 0xffff) == 0 && cancelled()) return f;
        const auto res = tracker.process (mono.data() + i, 256);
        ++frames;
        if (! res.voiced || res.confidence < 0.6f || res.frequencyHz <= 0) continue;
        ++voiced;
        const float note = 69.0f + 12.0f * std::log2 ((float) res.frequencyHz / 440.0f);
        hz.push_back ((float) res.frequencyHz);
        cents.push_back ((note - std::round (note)) * 100.0f);
        const float w = std::max (0.0f, 1.0f - std::abs (note - std::round (note)) * 2.0f);
        f.chroma[(size_t) (((int) std::lround (note) % 12 + 12) % 12)] += w;
    }
    f.voicedFraction = frames > 0 ? (float) voiced / (float) frames : 0.0f;
    if (hz.size() > 40)
    {
        f.medianHz = percentile (hz, 0.5f);
        f.lowHz = percentile (hz, 0.08f);
        f.highHz = percentile (hz, 0.92f);
        // Spread around the grid, after removing an overall tuning offset (circular mean).
        double sx = 0, sy = 0;
        for (auto c : cents) { sx += std::cos (c / 100.0 * juce::MathConstants<double>::twoPi); sy += std::sin (c / 100.0 * juce::MathConstants<double>::twoPi); }
        const float offset = (float) (std::atan2 (sy, sx) / juce::MathConstants<double>::twoPi * 100.0);
        std::vector<float> dev;
        for (auto c : cents)
        {
            float d = c - offset;
            while (d > 50) d -= 100;
            while (d < -50) d += 100;
            dev.push_back (std::abs (d));
        }
        f.pitchSpreadCents = percentile (dev, 0.5f) * 1.4826f;
        float best = -2.0f;
        for (int root = 0; root < 12; ++root)
            for (int mode = 0; mode < 2; ++mode)
            {
                const float c = correlate (f.chroma, mode == 0 ? majorProfile : minorProfile, root);
                if (c > best) { best = c; f.key = root; f.scale = mode == 0 ? 1 : 2; }
            }
        f.keyConfidence = juce::jlimit (0.0f, 1.0f, best);
        if (best < 0.55f) f.key = -1;
    }
    return f;
}
} // namespace

juce::Result analyseFile (const juce::File& file, AudioFeatures& out, const std::atomic<bool>* cancel)
{
    const RunningAnalysis running;
    auto cancelled = [cancel] { return cancel != nullptr && cancel->load(); };
    juce::AudioFormatManager formats;
    formats.registerBasicFormats();
    std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (file));
    if (reader == nullptr) return juce::Result::fail ("Could not read " + file.getFileName() + " (WAV, AIFF, FLAC, Ogg and MP3 are supported).");
    const double rate = reader->sampleRate;
    if (rate < 8000 || rate > 384000 || reader->numChannels == 0) return juce::Result::fail ("Unsupported audio format.");
    const auto total = std::min<juce::int64> (reader->lengthInSamples, (juce::int64) (rate * 90.0));
    if (total < (juce::int64) (rate * 2.0)) return juce::Result::fail ("The reference is shorter than two seconds.");

    // Read in chunks: mix to mono, and average groups of samples down to at most 96 kHz
    // (everything the analysis measures sits far below that), so a long 384 kHz file needs
    // a few tens of MB instead of hundreds.
    const int factor = rate > 96000.0 ? (int) std::ceil (rate / 96000.0) : 1;
    const int channels = (int) std::min (2u, reader->numChannels);
    constexpr int chunk = 1 << 15;
    juce::AudioBuffer<float> buffer (channels, chunk);
    std::vector<float> mono;
    mono.reserve ((size_t) (total / factor) + 1);
    StereoStats stats;
    double sum = 0.0;
    int summed = 0;
    for (juce::int64 pos = 0; pos < total; pos += chunk)
    {
        if (cancelled()) return juce::Result::fail ("Cancelled.");
        const int n = (int) std::min<juce::int64> (chunk, total - pos);
        if (! reader->read (&buffer, 0, n, pos, true, channels > 1)) return juce::Result::fail ("Could not read " + file.getFileName() + ".");
        const float* l = buffer.getReadPointer (0);
        const float* r = buffer.getReadPointer (channels > 1 ? 1 : 0);
        for (int i = 0; i < n; ++i)
        {
            stats.add (l[i], r[i]);
            sum += 0.5 * ((double) l[i] + (double) r[i]);
            if (++summed == factor) { mono.push_back ((float) (sum / factor)); sum = 0.0; summed = 0; }
        }
    }
    reader.reset();
    out = analyseMono (mono, rate / factor, stats, cancel);
    if (cancelled()) return juce::Result::fail ("Cancelled.");
    if (out.activeSeconds < 1.0f) return juce::Result::fail ("The reference is too quiet to analyse.");
    return juce::Result::ok();
}

juce::var AudioFeatures::toVar() const
{
    auto* o = new juce::DynamicObject();
    auto setF = [o] (const char* k, float v) { o->setProperty (k, std::isfinite (v) ? v : 0.0f); };
    setF ("seconds", seconds); setF ("activeSeconds", activeSeconds); setF ("lufs", lufs); setF ("crestDb", crestDb);
    setF ("dynamicRangeDb", dynamicRangeDb); setF ("lowRatio", lowRatio); setF ("mudRatio", mudRatio);
    setF ("presenceRatio", presenceRatio); setF ("airRatio", airRatio); setF ("sibilanceRatio", sibilanceRatio);
    setF ("width", width); setF ("reverb", reverb); setF ("pitchSpreadCents", pitchSpreadCents);
    setF ("voicedFraction", voicedFraction); setF ("medianHz", medianHz); setF ("lowHz", lowHz); setF ("highHz", highHz);
    setF ("keyConfidence", keyConfidence);
    o->setProperty ("key", key); o->setProperty ("scale", scale);
    juce::Array<juce::var> c;
    for (auto v : chroma) c.add (v);
    o->setProperty ("chroma", c);
    return juce::var (o);
}

AudioFeatures AudioFeatures::fromVar (const juce::var& v)
{
    AudioFeatures f;
    auto g = [&v] (const char* k, float fallback) { const float x = (float) (double) v.getProperty (k, fallback); return std::isfinite (x) ? x : fallback; };
    f.seconds = g ("seconds", 0); f.activeSeconds = g ("activeSeconds", 0); f.lufs = g ("lufs", -100); f.crestDb = g ("crestDb", 0);
    f.dynamicRangeDb = g ("dynamicRangeDb", 0); f.lowRatio = g ("lowRatio", 0); f.mudRatio = g ("mudRatio", 0);
    f.presenceRatio = g ("presenceRatio", 0); f.airRatio = g ("airRatio", 0); f.sibilanceRatio = g ("sibilanceRatio", 0);
    f.width = g ("width", 0); f.reverb = g ("reverb", 0); f.pitchSpreadCents = g ("pitchSpreadCents", -1);
    f.voicedFraction = g ("voicedFraction", 0); f.medianHz = g ("medianHz", 0); f.lowHz = g ("lowHz", 0); f.highHz = g ("highHz", 0);
    f.keyConfidence = g ("keyConfidence", 0);
    f.key = juce::jlimit (-1, 11, (int) v.getProperty ("key", -1));
    f.scale = juce::jlimit (0, 6, (int) v.getProperty ("scale", 0));
    if (auto* c = v["chroma"].getArray())
        for (int i = 0; i < std::min (12, c->size()); ++i) f.chroma[(size_t) i] = (float) (double) (*c)[i];
    return f;
}

juce::StringArray describeFeatures (const AudioFeatures& f)
{
    juce::StringArray s;
    s.add (juce::String (f.seconds, 1) + " s analysed, " + juce::String (f.activeSeconds, 1) + " s of vocal");
    s.add ("Loudness " + juce::String (f.lufs, 1) + " dB, crest " + juce::String (f.crestDb, 1) + " dB ("
           + (f.crestDb < 12 ? "heavily compressed" : f.crestDb < 16 ? "compressed" : "dynamic") + ")");
    s.add ("Tone: lows " + juce::String (f.lowRatio * 100, 0) + "%, presence " + juce::String (f.presenceRatio * 100, 1)
           + "%, air " + juce::String (f.airRatio * 100, 1) + "%");
    s.add ("Stereo width " + juce::String (f.width, 2) + (f.width < 0.12f ? " (mono)" : f.width < 0.35f ? " (some width)" : " (wide)"));
    s.add ("Reverb " + percent (f.reverb));
    if (f.pitchSpreadCents >= 0)
        s.add ("Pitch spread " + juce::String (f.pitchSpreadCents, 1) + " cents ("
               + (f.pitchSpreadCents < 7 ? "hard tuned" : f.pitchSpreadCents < 14 ? "tuned" : "natural") + ")");
    if (f.key >= 0) s.add ("Key " + keyNames()[f.key] + " " + scaleNames()[f.scale] + " (confidence " + percent (f.keyConfidence) + ")");
    return s;
}

Suggestion matchReference (const AudioFeatures& ref, const Context& ctx)
{
    Builder b (ctx);
    auto toward = [&b, &ctx] (int k, float target) { b.setKnob (k, ctx.knobs[(size_t) k] + 0.85f * (juce::jlimit (0.0f, 1.0f, target) - ctx.knobs[(size_t) k])); };

    // Impact from how compressed the reference is.
    toward (Impact, (20.0f - ref.crestDb) / 10.0f * 0.85f + 0.1f);
    if (ref.crestDb < 11.0f) b.detail (Impact, ImpControl, 0.2f);

    // Presence and tone balance against a typical vocal (presence ~6%, air ~1.5%, lows ~25%).
    toward (Presence, 0.4f + (ref.presenceRatio - 0.06f) * 6.0f);
    b.detail (Presence, PreAir, juce::jlimit (-0.35f, 0.35f, (ref.airRatio - 0.015f) * 18.0f));
    b.detail (Presence, PreBody, juce::jlimit (-0.3f, 0.3f, (ref.lowRatio - 0.25f) * 1.5f));
    if (ref.mudRatio > 0.22f) b.pinBy (EP::MudDb, -2.0f);

    // Width tells doubles or a wide stack.
    if (ref.width > 0.3f)
    {
        if (ctx.modes[Layers] == LayersOff) b.setMode (Layers, ref.width > 0.5f ? LayersWide : LayersDouble);
        toward (Layers, 0.25f + ref.width);
    }
    else if (ref.width < 0.12f) toward (Layers, ctx.knobs[Layers] * 0.4f);

    // Reverb.
    toward (Space, ref.reverb * 0.85f);
    if (ref.reverb > 0.6f && ctx.modes[Space] == SpaceRoom) b.setMode (Space, SpaceHall);

    // The key the harmonies and choir follow. (Vocal Engine does no pitch correction, so a
    // tightly tuned reference does not change anything else.)
    if (ref.pitchSpreadCents >= 0 && ref.key >= 0 && ref.keyConfidence > 0.65f) b.key (ref.key, ref.scale);

    b.out.notes.add ("Matched from the reference's measurements:");
    b.out.notes.addArray (describeFeatures (ref));
    return b.finish();
}

// ---------------------------------------------------------------------------------
// Learn My Voice
// ---------------------------------------------------------------------------------

juce::File voiceFolder() { return VocalEngineProcessor::userDataFolder().getChildFile ("Voices"); }

juce::Result saveVoice (const VoiceProfile& v)
{
    const auto name = juce::File::createLegalFileName (v.name.trim()).substring (0, 48);
    if (name.isEmpty()) return juce::Result::fail ("Give the voice a name.");
    auto* o = new juce::DynamicObject();
    o->setProperty ("format", "sattari-vocal-engine-voice");
    o->setProperty ("name", v.name.trim().substring (0, 48));
    o->setProperty ("features", v.features.toVar());
    if (! voiceFolder().createDirectory()) return juce::Result::fail ("Could not create " + voiceFolder().getFullPathName());
    const auto file = voiceFolder().getChildFile (name + ".json");
    return file.replaceWithText (juce::JSON::toString (juce::var (o))) ? juce::Result::ok() : juce::Result::fail ("Could not write " + file.getFullPathName());
}

std::vector<VoiceProfile> loadVoices()
{
    std::vector<VoiceProfile> out;
    for (const auto& f : voiceFolder().findChildFiles (juce::File::findFiles, false, "*.json"))
    {
        if (f.getSize() > 256 * 1024 || out.size() >= 64) continue;
        const auto root = ve::parseJsonBounded (f.loadFileAsString());
        if (root["format"].toString() != "sattari-vocal-engine-voice") continue;
        out.push_back ({ root["name"].toString().substring (0, 48), AudioFeatures::fromVar (root["features"]) });
    }
    std::sort (out.begin(), out.end(), [] (const auto& a, const auto& b) { return a.name.compareIgnoreCase (b.name) < 0; });
    return out;
}

juce::String voiceType (float hz)
{
    if (hz <= 0) return "unknown range";
    if (hz < 120) return "bass";
    if (hz < 160) return "baritone";
    if (hz < 220) return "tenor";
    if (hz < 300) return "alto / high tenor";
    if (hz < 400) return "mezzo";
    return "soprano";
}

Suggestion fromVoice (const VoiceProfile& v, const Context& ctx)
{
    Builder b (ctx);
    const auto& f = v.features;
    b.out.notes.add ("Set up for " + v.name + "'s voice (" + voiceType (f.medianHz) + (f.medianHz > 0 ? ", around " + juce::String (juce::roundToInt (f.medianHz)) + " Hz" : juce::String()) + "):");

    if (f.lowHz > 0)
    {
        const float hpf = juce::jlimit (50.0f, 180.0f, f.lowHz * 0.55f);
        b.pin (EP::HpfHz, hpf);
        b.out.notes.add ("High-pass just under your lowest notes (" + juce::String (juce::roundToInt (f.lowHz)) + " Hz)");
    }
    const float deess = juce::jlimit (0.1f, 0.9f, 0.3f + (f.sibilanceRatio - 0.04f) * 8.0f);
    b.pin (EP::Deess, deess);
    b.out.notes.add (f.sibilanceRatio > 0.06f ? "Your esses are strong: more de-essing" : f.sibilanceRatio < 0.025f ? "Soft esses: light de-essing" : "Normal sibilance");
    if (f.mudRatio > 0.2f)
    {
        b.pin (EP::MudDb, juce::jlimit (-6.0f, -1.0f, -(f.mudRatio - 0.15f) * 40.0f));
        b.out.notes.add ("A heavy low-mid build-up: the mud cut is deeper");
    }
    if (f.dynamicRangeDb > 0)
    {
        b.setKnob (Impact, juce::jlimit (0.2f, 0.85f, 0.25f + (f.dynamicRangeDb - 12.0f) / 25.0f));
        b.detail (Impact, ImpSpeed, f.dynamicRangeDb > 22.0f ? 0.15f : 0.0f);
        b.out.notes.add ("Dynamic range " + juce::String (f.dynamicRangeDb, 0) + " dB: compression set to hold it steady");
    }
    if (f.key >= 0 && f.keyConfidence > 0.65f)
    {
        b.key (f.key, f.scale);
        b.out.notes.add ("What you sang sits in " + keyNames()[f.key] + " " + scaleNames()[f.scale]);
    }
    if (f.airRatio < 0.008f) b.detail (Presence, PreAir, 0.2f);
    return b.finish();
}

// ---------------------------------------------------------------------------------
// Learning Through Listening
// ---------------------------------------------------------------------------------

float valueIn (const juce::ValueTree& snapshot, const juce::String& id)
{
    const auto child = snapshot.getChildWithProperty ("id", id);
    return child.isValid() ? (float) (double) child.getProperty ("value") : std::numeric_limits<float>::quiet_NaN();
}

namespace
{
// What identifies one comparison: the knob and mode values on both sides, in either order.
juce::String comparisonFingerprint (const juce::ValueTree& x, const juce::ValueTree& y)
{
    auto side = [] (const juce::ValueTree& t)
    {
        juce::String s;
        for (int k = 0; k < NumKnobs; ++k)
            s << juce::String (valueIn (t, knobIds[k]), 3) << "," << juce::String (valueIn (t, modeIds[k]), 0) << ";";
        return s;
    };
    const auto a = side (x), b = side (y);
    return a < b ? a + "|" + b : b + "|" + a;
}
} // namespace

TasteModel::TasteModel (juce::File f) : file (std::move (f))
{
    reset();
    load();
}

void TasteModel::reset()
{
    lean.fill (0.0f);
    preferred.fill (std::numeric_limits<float>::quiet_NaN());
    for (auto& m : modeScore) m.fill (0.0f);
    count = 0;
}

juce::Result TasteModel::recordChoice (const juce::ValueTree& chosen, const juce::ValueTree& other)
{
    const auto fingerprint = comparisonFingerprint (chosen, other);
    if (fingerprint == lastComparison)
        return juce::Result::fail ("Already noted for this comparison. Change A or B, then compare again.");

    bool knobsDiffer = false, modesDiffer = false;
    for (int k = 0; k < NumKnobs; ++k)
    {
        const float a = valueIn (chosen, knobIds[k]), b = valueIn (other, knobIds[k]);
        knobsDiffer = knobsDiffer || (std::isfinite (a) && std::isfinite (b) && std::abs (a - b) > 0.01f);
        const float ma = valueIn (chosen, modeIds[k]), mb = valueIn (other, modeIds[k]);
        modesDiffer = modesDiffer || (std::isfinite (ma) && std::isfinite (mb) && juce::roundToInt (ma) != juce::roundToInt (mb));
    }
    if (! knobsDiffer && ! modesDiffer)
        return juce::Result::fail ("A and B have the same knobs and modes here, so there is nothing to learn. Change one side first.");

    UserFileLock lock (file);
    if (! lock.isLocked()) return juce::Result::fail ("Another Vocal Engine is saving its taste. Try again.");
    reset();
    load();   // what other instances learned since we last read

    constexpr float rate = 0.3f;
    for (auto& row : modeScore)
        for (auto& score : row) score *= modeDecay;   // recent choices weigh more
    for (int k = 0; k < NumKnobs; ++k)
    {
        const float a = valueIn (chosen, knobIds[k]), b = valueIn (other, knobIds[k]);
        if (std::isfinite (a) && std::isfinite (b) && std::abs (a - b) > 0.01f)
        {
            lean[(size_t) k] += rate * ((a - b) - lean[(size_t) k]);
            auto& p = preferred[(size_t) k];
            p = std::isfinite (p) ? p + rate * (a - p) : a;
        }
        const float ma = valueIn (chosen, modeIds[k]), mb = valueIn (other, modeIds[k]);
        if (std::isfinite (ma) && std::isfinite (mb) && juce::roundToInt (ma) != juce::roundToInt (mb))
        {
            const int wa = juce::jlimit (0, 4, juce::roundToInt (ma)), wb = juce::jlimit (0, 4, juce::roundToInt (mb));
            modeScore[(size_t) k][(size_t) wa] += 1.0f;
            modeScore[(size_t) k][(size_t) wb] -= 0.5f;
        }
    }
    ++count;
    lastComparison = fingerprint;
    return save();
}

Suggestion TasteModel::suggest (const Context& ctx) const
{
    Builder b (ctx);
    if (count < 2)
    {
        b.out.notes.add ("Compare A and B and tell the Assistant which you prefer a few times; it learns which way you lean.");
        return b.finish();
    }
    for (int k = 0; k < NumKnobs; ++k)
    {
        const float l = lean[(size_t) k], cur = ctx.knobs[(size_t) k];
        if (std::abs (l) > 0.03f)
        {
            // Toward the setting you preferred, at most 20% at a time and never past it, so
            // applying the suggestion again does not keep pushing.
            const float target = std::isfinite (preferred[(size_t) k]) ? preferred[(size_t) k] : juce::jlimit (0.0f, 1.0f, 0.5f + l);
            const float step = juce::jlimit (-0.2f, 0.2f, target - cur);
            if ((l > 0 && step > 0.01f) || (l < 0 && step < -0.01f)) b.knob (k, step);
        }
        const auto& scores = modeScore[(size_t) k];
        const int best = (int) (std::max_element (scores.begin(), scores.begin() + modeChoices (k).size()) - scores.begin());
        if (scores[(size_t) best] >= 2.0f && best != ctx.modes[(size_t) k]) b.setMode (k, best);
    }
    b.out.notes.add ("From " + juce::String (count) + " of your A/B choices:");
    b.out.notes.addArray (summary());
    return b.finish();
}

juce::StringArray TasteModel::summary() const
{
    juce::StringArray s;
    for (int k = 0; k < NumKnobs; ++k)
    {
        if (std::abs (lean[(size_t) k]) > 0.03f)
            s.add (juce::String ("You tend to prefer ") + (lean[(size_t) k] > 0 ? "more " : "less ") + knobNames[k]);
        const auto& scores = modeScore[(size_t) k];
        const int best = (int) (std::max_element (scores.begin(), scores.begin() + modeChoices (k).size()) - scores.begin());
        if (scores[(size_t) best] >= 2.0f) s.add (juce::String (knobNames[k]) + ": you usually pick " + modeChoices (k)[best]);
    }
    if (s.isEmpty()) s.add ("No clear preference yet");
    return s;
}

juce::Result TasteModel::clear()
{
    UserFileLock lock (file);
    if (! lock.isLocked()) return juce::Result::fail ("Another Vocal Engine is saving its taste. Try again.");
    reset();
    lastComparison.clear();
    return save();
}

void TasteModel::load()
{
    if (! file.existsAsFile() || file.getSize() > 64 * 1024) return;
    const auto root = ve::parseJsonBounded (file.loadFileAsString());
    if (root["format"].toString() != "sattari-vocal-engine-taste") return;
    count = juce::jlimit (0, 1000000, (int) root["count"]);
    if (auto* l = root["lean"].getArray())
        for (int k = 0; k < std::min ((int) NumKnobs, l->size()); ++k) lean[(size_t) k] = juce::jlimit (-1.0f, 1.0f, (float) (double) (*l)[k]);
    if (auto* p = root["preferred"].getArray())
        for (int k = 0; k < std::min ((int) NumKnobs, p->size()); ++k)
        {
            const auto& v = (*p)[k];
            const float x = v.isDouble() || v.isInt() || v.isInt64() ? (float) (double) v : std::numeric_limits<float>::quiet_NaN();
            preferred[(size_t) k] = std::isfinite (x) ? juce::jlimit (0.0f, 1.0f, x) : std::numeric_limits<float>::quiet_NaN();
        }
    if (auto* m = root["modes"].getArray())
        for (int k = 0; k < std::min ((int) NumKnobs, m->size()); ++k)
            if (auto* row = (*m)[k].getArray())
                for (int i = 0; i < std::min (5, row->size()); ++i) modeScore[(size_t) k][(size_t) i] = juce::jlimit (-100.0f, 100.0f, (float) (double) (*row)[i]);
}

juce::Result TasteModel::save() const
{
    auto* o = new juce::DynamicObject();
    o->setProperty ("format", "sattari-vocal-engine-taste");
    o->setProperty ("count", count);
    juce::Array<juce::var> l, p, m;
    for (auto v : lean) l.add (v);
    for (auto v : preferred) p.add (std::isfinite (v) ? juce::var (v) : juce::var());
    for (const auto& row : modeScore) { juce::Array<juce::var> r; for (auto v : row) r.add (v); m.add (r); }
    o->setProperty ("lean", l);
    o->setProperty ("preferred", p);
    o->setProperty ("modes", m);
    const auto r = writeJson (file, juce::var (o));
    return r.wasOk() ? r : juce::Result::fail ("Could not save your A/B choices: " + r.getErrorMessage());
}
} // namespace ve::assistant
