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
// Several plugin instances (in one host or several) share the file: every change re-reads it
// under a lock, applies itself and writes it back atomically, so no instance's save is lost.
// Plans may only touch user-facing controls (knobs, modes, details, Expression, key and scale,
// the mixer and Studio pins); anything else in a file is dropped when it is read.
class CustomActions
{
public:
    static constexpr int maxActions = 64;
    explicit CustomActions (juce::File file = VocalEngineProcessor::userDataFolder().getChildFile ("Quick Actions.json"));
    const std::vector<CustomAction>& list() const { return actions; }
    // Adds an action, or replaces the one with the same name (case-insensitive).
    juce::Result add (const CustomAction&);
    juce::Result remove (int index);   // index into list()
    Suggestion run (int index, const Context&) const;
    void reload();
    static bool isAllowedParam (const juce::String& parameterId);

private:
    std::vector<CustomAction> readFile() const;
    juce::Result write (const std::vector<CustomAction>&) const;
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
// Reads the file in chunks (checking `cancel` between them), mixing to mono and decimating
// high sample rates as it goes, so memory stays small whatever the file's format.
juce::Result analyseFile (const juce::File&, AudioFeatures& out, const std::atomic<bool>* cancel = nullptr);
// How many analyses are running right now, on any thread (lifetime tests).
int analysesRunning();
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
// Several instances share the file (re-read under a lock before each change). Choosing again
// on the same comparison counts once; mode scores decay, so recent choices weigh more. The
// suggestion moves toward the knob values you preferred, so applying it twice does not
// push further.
class TasteModel
{
public:
    static constexpr float modeDecay = 0.85f;
    explicit TasteModel (juce::File file = VocalEngineProcessor::userDataFolder().getChildFile ("Taste.json"));
    // Fails (with a message for the user) if this comparison was already counted or the
    // file could not be written.
    juce::Result recordChoice (const juce::ValueTree& preferred, const juce::ValueTree& other);
    Suggestion suggest (const Context&) const;
    juce::StringArray summary() const;
    int choices() const { return count; }
    juce::Result clear();

private:
    void reset();
    void load();
    juce::Result save() const;
    juce::File file;
    std::array<float, NumKnobs> lean {};
    std::array<float, NumKnobs> preferred {};   // running average of the preferred side's knobs
    std::array<std::array<float, 5>, NumKnobs> modeScore {};
    int count = 0;
    juce::String lastComparison;   // fingerprint of the last counted comparison
};

// Reads one parameter's value out of a snapshot (NaN if absent).
float valueIn (const juce::ValueTree& snapshot, const juce::String& id);
} // namespace ve::assistant
