// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

// The Vocal Engine Assistant. Everything here runs offline on this machine: no audio,
// text or settings leave the computer. Every suggestion is a Plan of real, visible controls
// (knobs, modes, Level 2 details, key, or settings pinned in Studio), shown before it is
// applied, applied in one undo step and open to A/B comparison.

#include <juce_audio_formats/juce_audio_formats.h>
#include "PluginProcessor.h"

namespace ve::assistant
{
// What the Assistant knows about the current sound.
struct Context
{
    std::array<float, NumKnobs> knobs {};
    std::array<int, NumKnobs> modes {};
    Details details {};
    EngineSettings settings {};   // effective values, as the audio thread last computed them
    float expression = 0.5f;
    int key = 9, scale = 0;
};
Context contextFrom (VocalEngineProcessor&);

struct Suggestion
{
    Plan plan;
    juce::StringArray notes;        // why: shown above the change list
    juce::StringArray unknown;      // Describe: words that were not understood
    int presetIndex = -1;           // a factory preset that fits, offered separately
    bool empty() const { return plan.empty(); }
};

// ---- Quick Actions ----
struct QuickAction { const char* name; const char* description; };
const std::vector<QuickAction>& builtInActions();
Suggestion quickAction (int index, const Context&);

// A user's own Quick Action: a description (re-read against the current sound each time)
// or a fixed list of changes.
struct CustomAction
{
    juce::String name, text;
    Plan plan;
};
class CustomActions
{
public:
    explicit CustomActions (juce::File file = VocalEngineProcessor::userDataFolder().getChildFile ("Quick Actions.json"));
    const std::vector<CustomAction>& list() const { return actions; }
    juce::Result add (const CustomAction&);
    juce::Result remove (int index);
    Suggestion run (int index, const Context&) const;
    void reload();

private:
    juce::Result save() const;
    juce::File file;
    std::vector<CustomAction> actions;
};

// ---- Describe Your Sound ----
Suggestion describe (const juce::String& text, const Context&);

// ---- Audio analysis (Match a Reference, Learn My Voice) ----
struct AudioFeatures
{
    float seconds = 0.0f, activeSeconds = 0.0f;
    float lufs = -100.0f, crestDb = 0.0f, dynamicRangeDb = 0.0f;
    float lowRatio = 0.0f, mudRatio = 0.0f, presenceRatio = 0.0f, airRatio = 0.0f, sibilanceRatio = 0.0f;
    float width = 0.0f;              // side / mid amplitude ratio
    float reverb = 0.0f;             // 0 dry .. 1 very wet (from decay after phrases)
    float pitchSpreadCents = -1.0f;  // spread of sung notes around the nearest semitone (-1: no pitch)
    float voicedFraction = 0.0f;
    float medianHz = 0.0f, lowHz = 0.0f, highHz = 0.0f;
    std::array<float, 12> chroma {};
    int key = -1, scale = 0;         // scaleNames() index (Major 1, Minor 2); key -1 when unclear
    float keyConfidence = 0.0f;
    juce::var toVar() const;
    static AudioFeatures fromVar (const juce::var&);
};
// Analyses up to the first 90 s. `cancel` is polled; a cancelled analysis returns early.
AudioFeatures analyse (const juce::AudioBuffer<float>&, double sampleRate, const std::atomic<bool>* cancel = nullptr);
juce::Result analyseFile (const juce::File&, AudioFeatures& out, const std::atomic<bool>* cancel = nullptr);
juce::StringArray describeFeatures (const AudioFeatures&);
Suggestion matchReference (const AudioFeatures& reference, const Context&);

// ---- Learn My Voice ----
struct VoiceProfile
{
    juce::String name;
    AudioFeatures features;
};
juce::File voiceFolder();
juce::Result saveVoice (const VoiceProfile&);
std::vector<VoiceProfile> loadVoices();
juce::String voiceType (float medianHz);
Suggestion fromVoice (const VoiceProfile&, const Context&);

// ---- Learning Through Listening ----
// Each time the user says which side of an A/B comparison they prefer, the difference
// between the sides is folded into a running taste: which way each knob tends to move and
// which modes win. The model only ever suggests; it never changes anything on its own.
class TasteModel
{
public:
    explicit TasteModel (juce::File file = VocalEngineProcessor::userDataFolder().getChildFile ("Taste.json"));
    void recordChoice (const juce::ValueTree& preferred, const juce::ValueTree& other);
    Suggestion suggest (const Context&) const;
    juce::StringArray summary() const;
    int choices() const { return count; }
    void clear();

private:
    void load();
    void save() const;
    juce::File file;
    std::array<float, NumKnobs> lean {};
    std::array<std::array<float, 5>, NumKnobs> modeScore {};
    int count = 0;
};

// Reads one parameter's value out of a snapshot (NaN if absent).
float valueIn (const juce::ValueTree& snapshot, const juce::String& id);
} // namespace ve::assistant
