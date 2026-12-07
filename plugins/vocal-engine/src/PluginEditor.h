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
} // namespace ve::ui

class VocalEngineEditor final : public juce::AudioProcessorEditor, private juce::Timer
{
public:
    explicit VocalEngineEditor (VocalEngineProcessor&);
    ~VocalEngineEditor() override;

    void paint (juce::Graphics&) override;
    void resized() override;

private:
    void timerCallback() override;
    void nudge (const char* paramId, float delta);
    void refreshSnapshotButtons();

    using SliderAttachment = juce::AudioProcessorValueTreeState::SliderAttachment;
    using ComboAttachment = juce::AudioProcessorValueTreeState::ComboBoxAttachment;
    using ButtonAttachment = juce::AudioProcessorValueTreeState::ButtonAttachment;

    VocalEngineProcessor& engine;
    ve::ui::Look look;

    juce::Label title;
    juce::ComboBox presetBox, qualityBox, keyBox, scaleBox;
    juce::TextButton undoButton { "Undo" }, redoButton { "Redo" };
    std::array<juce::TextButton, 4> snapshotButtons;
    juce::ToggleButton bypassButton { "Bypass" };

    std::array<juce::Slider, ve::NumKnobs> knobs;
    std::array<juce::Label, ve::NumKnobs> knobLabels;
    std::array<juce::ComboBox, ve::NumKnobs> modeBoxes;
    std::array<juce::ToggleButton, ve::NumKnobs> mapLocks;

    juce::Slider expressionSlider, inGainSlider, outGainSlider;
    juce::Label expressionLabel, mapLabel, inLabel, outLabel, quickLabel;
    ve::ui::MapPad mapPad;
    ve::ui::Meter inMeter, outMeter;
    std::vector<std::unique_ptr<juce::TextButton>> quickActions;

    std::vector<std::unique_ptr<SliderAttachment>> sliderAttachments;
    std::vector<std::unique_ptr<ComboAttachment>> comboAttachments;
    std::vector<std::unique_ptr<ButtonAttachment>> buttonAttachments;

    int shownPreset = -1;
    int ticks = 0;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (VocalEngineEditor)
};
