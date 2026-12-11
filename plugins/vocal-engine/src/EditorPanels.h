// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

// The v0.3 editor panels: Level 2 details, the effects mixer, Studio Mode and the Assistant.

#include "PluginEditor.h"
#include "Assistant.h"

namespace ve::ui
{
using SliderAttachment = juce::AudioProcessorValueTreeState::SliderAttachment;
using ButtonAttachment = juce::AudioProcessorValueTreeState::ButtonAttachment;
using ComboAttachment = juce::AudioProcessorValueTreeState::ComboBoxAttachment;

void styleCaption (juce::Label&, const juce::String& text, float size = 12.0f);

// A Studio setting's value as the user reads it: "-18.0 dB", "14 ms", "0.86".
juce::String formatSetting (int ep, float value);

// Level 2 (Sound Shaping): a knob's four descriptive controls as small sliders, each with
// its offset from the preset's own value.
class DetailStrip : public juce::Component
{
public:
    DetailStrip (VocalEngineProcessor&, int knob);
    void resized() override;   // a row of four when wide, otherwise two by two
    void setLabStyle();        // dark ink, for the instrument's grey panel

private:
    std::array<juce::Label, detailsPerKnob> labels, values;
    std::array<ParamSlider, detailsPerKnob> sliders;
    std::vector<std::unique_ptr<SliderAttachment>> attachments;
};

// One internal bus: level, pan, width, mute/solo, filters, drive, comp and its sends.
class ChannelStrip : public juce::Component
{
public:
    ChannelStrip (VocalEngineProcessor&, int bus);
    void resized() override;
    void paint (juce::Graphics&) override;

private:
    const int bus;
    juce::Label name;
    ParamSlider level, pan, width, lowCut, highCut, drive, comp, rsend, dsend, asend;
    juce::Label panL, widthL, lowL, highL, driveL, compL, rsendL, dsendL, asendL;
    juce::TextButton mute { "M" }, solo { "S" };
    std::vector<std::unique_ptr<SliderAttachment>> sliders;
    std::vector<std::unique_ptr<ButtonAttachment>> buttons;
};

class MixerPanel : public juce::Component
{
public:
    explicit MixerPanel (VocalEngineProcessor&);
    void resized() override;
    void paint (juce::Graphics&) override;

private:
    juce::Label heading, hint;
    std::vector<std::unique_ptr<ChannelStrip>> strips;
};

// Studio > Processors: every setting the knobs drive, its live value, and a pin that holds
// it at a fixed value whatever the knobs, Expression or details do.
class ProcessorsPage : public juce::Component, private juce::Timer
{
public:
    explicit ProcessorsPage (VocalEngineProcessor&);
    void resized() override;

private:
    struct Row : public juce::Component
    {
        Row (VocalEngineProcessor&, int ep);
        void resized() override;
        void refresh (const ve::Preset& arch, const EngineSettings& live);
        VocalEngineProcessor& engine;
        const int ep;
        juce::Label name, live;
        juce::ToggleButton pin { "Pin" };
        ParamSlider value;
    };
    void timerCallback() override;
    void refreshRows();
    VocalEngineProcessor& engine;
    juce::Viewport viewport;
    juce::Component content;
    std::vector<std::unique_ptr<juce::Label>> headers;
    std::vector<std::unique_ptr<Row>> rows;
    juce::TextButton unpinAll { "Unpin all" };
    juce::Label hint;
};

// Studio > Performance: what the engine hears, live.
class PerformancePage : public juce::Component, private juce::Timer
{
public:
    explicit PerformancePage (VocalEngineProcessor&);
    void resized() override;
    void paint (juce::Graphics&) override;

private:
    void timerCallback() override;
    VocalEngineProcessor& engine;
    MapPad pad;
    std::array<juce::ToggleButton, NumKnobs> locks;
    ParamSlider expression;
    juce::Label expressionLabel, locksLabel;
    std::vector<std::unique_ptr<ButtonAttachment>> buttons;
    std::unique_ptr<SliderAttachment> expressionAttachment;
    ve::LiveView view;
    juce::Rectangle<int> barsArea;
};

// Studio > Rack: the shared slot rack and its macros (v0.2's rack controls).
class RackPage : public juce::Component, private juce::Timer
{
public:
    explicit RackPage (VocalEngineProcessor&);
    void resized() override;

private:
    void timerCallback() override;
    VocalEngineProcessor& engine;
    juce::Label rackLabel, macroLabel;
    juce::ComboBox collectionBox;
    juce::TextButton resetChain { "Reset chain" };
    std::vector<std::unique_ptr<SlotStrip>> slots;
    std::vector<std::unique_ptr<MacroControl>> macros;
    int ticks = 0;
};

class StudioPanel : public juce::Component
{
public:
    explicit StudioPanel (VocalEngineProcessor&);
    void resized() override;
    void paint (juce::Graphics&) override;

private:
    juce::TabbedComponent tabs { juce::TabbedButtonBar::TabsAtTop };
};

// The changes a suggestion would make, each with a tick box, and how to apply them.
class PlanView : public juce::Component
{
public:
    std::function<void (const Plan&, bool compare)> onApply;
    std::function<void()> onLayoutChanged;   // shown, cleared: the owner re-lays out
    void show (const assistant::Suggestion&);
    void clear();
    bool hasPlan() const { return ! suggestion.plan.empty(); }
    int idealHeight (int width) const;
    void resized() override;
    void paint (juce::Graphics&) override;

private:
    const juce::TextLayout& notesLayout (int width) const;   // cached per width
    assistant::Suggestion suggestion;
    juce::String notesText;
    std::vector<std::unique_ptr<juce::ToggleButton>> ticks;
    juce::TextButton apply { "Apply" }, compare { "Apply as B" }, dismiss { "Dismiss" };
    mutable juce::TextLayout layout;
    mutable int layoutWidth = -1;
};

// A worker thread owned by a panel. Its destructor signals the job (through the panel's
// cancel flag, which the job polls) and joins it, so no analysis outlives the editor.
class BackgroundJob : public juce::Thread
{
public:
    BackgroundJob (const juce::String& name, std::function<void()> work);
    ~BackgroundJob() override;
    void run() override;

private:
    std::function<void()> job;
};

class AssistantPanel : public juce::Component, private juce::Timer
{
public:
    explicit AssistantPanel (VocalEngineProcessor&);
    ~AssistantPanel() override;
    void resized() override;
    void paint (juce::Graphics&) override;
    void showStatus (const juce::String&);
    juce::String statusText() const { return status.getText(); }

    // Shows a suggestion's changes for review.
    void present (const assistant::Suggestion&);
    // Applies the ticked changes. compare: the current sound stays on A and the changes go on
    // B; asks first when the other side holds a different version.
    void applyPlan (const Plan&, bool compare);
    // Analyses a reference track on a worker thread (what "Match a reference..." runs).
    void analyseReference (const juce::File&);
    bool isAnalysing() const;

private:
    void timerCallback() override;
    void chooseReference();
    void refreshVoices();
    void refreshCustom();
    void saveDescriptionAsAction();
    void toggleVoiceCapture();
    void finishListening (const juce::String& message);
    void confirm (const juce::String& title, const juce::String& message, const juce::String& okText, std::function<void()> onOk);
    void applyNow (const Plan&, bool compare);

    VocalEngineProcessor& engine;
    assistant::CustomActions custom;
    assistant::TasteModel taste;
    std::vector<assistant::VoiceProfile> voices;
    std::atomic<bool> cancel { false };
    std::unique_ptr<BackgroundJob> referenceJob, voiceJob;
    std::unique_ptr<juce::FileChooser> chooser;
    std::unique_ptr<juce::AlertWindow> confirmWindow;
    bool analysingVoice = false;
    bool listening = false, discardCapture = false;
    juce::uint32 listenStarted = 0;

    juce::Label heading, status;                 // fixed at the top, always visible
    juce::Viewport viewport;
    juce::Component content;
    juce::Label privacy, quickLabel, describeLabel, referenceLabel, voiceLabel, tasteLabel;
    std::vector<std::unique_ptr<juce::TextButton>> quick;
    juce::ComboBox customBox;
    juce::TextButton runCustom { "Run" }, saveCustom { "Save as action" }, deleteCustom { "Delete" };
    juce::TextEditor describeText;
    juce::TextButton describeButton { "Suggest" };
    juce::TextButton referenceButton { "Match a reference..." };
    juce::TextButton recordVoice { "Learn my voice (10 s)" };
    juce::ComboBox voiceBox;
    juce::TextEditor voiceName;
    juce::TextButton applyVoice { "Use voice" };
    juce::TextButton preferA { "I prefer A" }, preferB { "I prefer B" }, leanTaste { "My taste" };
    PlanView planView;
    assistant::AudioFeatures pendingVoice;
    bool hasPendingVoice = false;
};
} // namespace ve::ui
