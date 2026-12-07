// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

#include <juce_audio_utils/juce_audio_utils.h>
#include "PluginProcessor.h"

namespace ve::ui
{
inline const juce::Colour background { 0xff121418 };
inline const juce::Colour panel      { 0xff1b1e24 };
inline const juce::Colour track      { 0xff2a2e36 };
inline const juce::Colour accent     { 0xff4fa3ff };
inline const juce::Colour redZone    { 0xffff5a5f };
inline const juce::Colour text       { 0xffe6e8ec };
inline const juce::Colour quietText  { 0xff8a919c };

class Look : public juce::LookAndFeel_V4
{
public:
    Look();
    void drawRotarySlider (juce::Graphics&, int x, int y, int w, int h, float pos, float start, float end, juce::Slider&) override;
    void drawLinearSlider (juce::Graphics&, int x, int y, int w, int h, float pos, float min, float max,
                           juce::Slider::SliderStyle, juce::Slider&) override;
};

class Meter : public juce::Component
{
public:
    void setLevel (float peak);
    void paint (juce::Graphics&) override;

private:
    float level = 0.0f;
};

class MapPad : public juce::Component
{
public:
    explicit MapPad (VocalEngineProcessor& p) : engine (p) {}
    void paint (juce::Graphics&) override;

private:
    VocalEngineProcessor& engine;
};

// One rack slot: module picker, bypass, move left/right and a button that opens the
// module's controls (shared modules only; stages are voiced by the knobs).
class SlotStrip : public juce::Component
{
public:
    SlotStrip (VocalEngineProcessor& p, int slotIndex);
    void refresh (int collection);
    void resized() override;
    void paint (juce::Graphics&) override;

private:
    void showControls();
    VocalEngineProcessor& engine;
    const int slot;
    int shownCollection = -1, shownType = -1;
    juce::ComboBox typeBox;
    juce::ToggleButton bypass { "Off" };
    juce::TextButton left { "<" }, right { ">" }, edit { "Edit" };
    juce::Array<int> listed;
};

// One rack macro: a knob, its first target and a menu to assign, reverse or clear it.
class MacroControl : public juce::Component
{
public:
    MacroControl (VocalEngineProcessor& p, int macroIndex);
    void refresh();
    void resized() override;

private:
    void showMenu();
    VocalEngineProcessor& engine;
    const int macro;
    juce::Slider knob;
    juce::TextButton target;
    std::unique_ptr<juce::AudioProcessorValueTreeState::SliderAttachment> attachment;
};
} // namespace ve::ui

namespace ve::ui { class DetailStrip; class MixerPanel; class StudioPanel; class AssistantPanel; }

class VocalEngineEditor final : public juce::AudioProcessorEditor, private juce::Timer
{
public:
    explicit VocalEngineEditor (VocalEngineProcessor&);
    ~VocalEngineEditor() override;

    void paint (juce::Graphics&) override;
    void resized() override;

private:
    void timerCallback() override;
    void refreshHistoryButtons();
    void rebuildPresetMenu();
    void savePreset();
    void showOverlay (int which);   // 0 none, 1 mixer, 2 studio

    using SliderAttachment = juce::AudioProcessorValueTreeState::SliderAttachment;
    using ComboAttachment = juce::AudioProcessorValueTreeState::ComboBoxAttachment;
    using ButtonAttachment = juce::AudioProcessorValueTreeState::ButtonAttachment;

    VocalEngineProcessor& engine;
    ve::ui::Look look;
    juce::TooltipWindow tooltips { this, 600 };

    juce::Label title;
    juce::ComboBox presetBox, qualityBox, keyBox, scaleBox;
    juce::TextButton savePresetButton { "Save" };
    juce::TextButton undoButton { "Undo" }, redoButton { "Redo" };
    std::array<juce::TextButton, 3> sceneButtons;
    std::array<juce::TextButton, 2> abButtons;
    juce::TextButton copyAB { "Copy" }, matchButton { "Match" };
    juce::ToggleButton bypassButton { "Bypass" };
    juce::TextButton mixerButton { "Mixer" }, studioButton { "Studio" }, assistantButton { "Assistant" };

    std::array<juce::Slider, ve::NumKnobs> knobs;
    std::array<juce::Label, ve::NumKnobs> knobLabels;
    std::array<juce::ComboBox, ve::NumKnobs> modeBoxes;
    std::vector<std::unique_ptr<ve::ui::DetailStrip>> details;

    juce::Slider expressionSlider, inGainSlider, outGainSlider;
    juce::Label expressionLabel, mapLabel, inLabel, outLabel;
    ve::ui::MapPad mapPad;
    ve::ui::Meter inMeter, outMeter;

    juce::Label morphLabel, smartLockLabel;
    juce::ComboBox morphTarget;
    juce::Slider morphAmount;
    std::array<juce::ToggleButton, ve::NumSmartLocks> smartLocks;

    std::unique_ptr<ve::ui::MixerPanel> mixer;
    std::unique_ptr<ve::ui::StudioPanel> studio;
    std::unique_ptr<ve::ui::AssistantPanel> assistantPanel;
    int overlay = 0;

    juce::Array<juce::File> userPresets;
    std::unique_ptr<juce::AlertWindow> saveWindow;

    std::vector<std::unique_ptr<SliderAttachment>> sliderAttachments;
    std::vector<std::unique_ptr<ComboAttachment>> comboAttachments;
    std::vector<std::unique_ptr<ButtonAttachment>> buttonAttachments;

    unsigned shownRevision = ~0u;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (VocalEngineEditor)
};
