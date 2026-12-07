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

// Level 2 (Sound Shaping): a knob's four descriptive controls as small sliders.
class DetailStrip : public juce::Component
{
public:
    DetailStrip (VocalEngineProcessor&, int knob);
    void resized() override;

private:
    std::array<juce::Label, detailsPerKnob> labels;
    std::array<juce::Slider, detailsPerKnob> sliders;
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
    juce::Slider level, pan, width, lowCut, highCut, drive, comp, rsend, dsend, asend;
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
        juce::Slider value;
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
    juce::Slider expression;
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
    void show (const assistant::Suggestion&);
    void clear();
    bool hasPlan() const { return ! suggestion.plan.empty(); }
    int idealHeight (int width) const;
    void resized() override;
    void paint (juce::Graphics&) override;

private:
    assistant::Suggestion suggestion;
    juce::String notesText;
    std::vector<std::unique_ptr<juce::ToggleButton>> ticks;
    juce::TextButton apply { "Apply" }, compare { "Apply as B" }, dismiss { "Dismiss" };
    int notesHeight = 0;
};

class AssistantPanel : public juce::Component, private juce::Timer
{
public:
    explicit AssistantPanel (VocalEngineProcessor&);
    ~AssistantPanel() override;
    void resized() override;
    void paint (juce::Graphics&) override;
    void showStatus (const juce::String&);

private:
    void timerCallback() override;
    void present (const assistant::Suggestion&);
    void applyPlan (const Plan&, bool compare);
    void chooseReference();
    void refreshVoices();
    void refreshCustom();

    VocalEngineProcessor& engine;
    assistant::CustomActions custom;
    assistant::TasteModel taste;
    std::vector<assistant::VoiceProfile> voices;
    std::shared_ptr<std::atomic<bool>> cancel = std::make_shared<std::atomic<bool>> (false);
    std::unique_ptr<juce::FileChooser> chooser;
    bool analysingVoice = false;

    juce::Viewport viewport;
    juce::Component content;
    juce::Label heading, privacy, quickLabel, describeLabel, referenceLabel, voiceLabel, tasteLabel, status;
    std::vector<std::unique_ptr<juce::TextButton>> quick;
    juce::ComboBox customBox;
    juce::TextButton runCustom { "Run" }, saveCustom { "Save" }, deleteCustom { "Delete" };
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
