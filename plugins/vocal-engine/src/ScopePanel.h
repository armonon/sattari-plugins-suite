// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

// The Scope panel: a phosphor oscilloscope of the dry input against the plugin's output, with
// pitch, crest factor and level readouts measured from the same samples, and the six knobs.
// Every number on it comes from the captured audio (see Scope.h for the accuracy rules).

#include "PluginEditor.h"
#include "Scope.h"

namespace ve::ui
{
// Bakelite knobs with 0..10 scales and dark labels, for the lab-grey panel.
class ScopeLook : public Look
{
public:
    ScopeLook();
    void drawRotarySlider (juce::Graphics&, int x, int y, int w, int h, float pos, float start, float end, juce::Slider&) override;
};

class ScopeScreen : public juce::Component
{
public:
    void setFrame (const scope::Frame& f, double sampleRate);
    void setView (int timebaseIndex, int scaleIndex, scope::TriggerSource, bool showDry, bool showOut, bool frozen);
    // Pitch view: the measured pitch of both traces over the last 4 s on a note grid, with the
    // key's notes marked and how far each trace sits from them.
    void setPitchView (bool on, const scope::PitchTrail* trail, const std::array<bool, 12>& enabledNotes, const juce::String& keyText);
    bool showingPitch() const { return pitchMode; }
    void paint (juce::Graphics&) override;
    std::unique_ptr<juce::AccessibilityHandler> createAccessibilityHandler() override;

    juce::String headerText() const;    // the top line of the screen
    juce::String readoutText() const;   // the bottom lines (also read by screen readers)
    const scope::Frame& frame() const { return shown; }
    bool hasFrame() const { return valid; }

private:
    scope::Frame shown;
    double rate = 0.0;
    bool valid = false;
    int timebase = 2, scale = 2;
    scope::TriggerSource trigger = scope::TriggerSource::Dry;
    bool drawDry = true, drawOut = true, isFrozen = false;
    std::vector<scope::Column> cols;
    bool pitchMode = false;
    const scope::PitchTrail* trail = nullptr;
    std::array<bool, 12> notes {};
    juce::String keyLabel;
    void paintPitch (juce::Graphics&, juce::Rectangle<float> grid);
    float pitchCentre() const;
};

class ScopePanel : public juce::Component, private juce::Timer
{
public:
    explicit ScopePanel (VocalEngineProcessor&);
    ~ScopePanel() override;
    void paint (juce::Graphics&) override;
    void resized() override;
    void visibilityChanged() override;

    void refresh();   // captures a new frame now (the timer calls it 30 times a second)
    ScopeScreen& screenForTests() { return screen; }
    void setTimebaseIndex (int i) { timebaseBox.setSelectedItemIndex (i, juce::sendNotificationSync); }
    void setPitchViewForTests (bool on) { viewBox.setSelectedItemIndex (on ? 1 : 0, juce::sendNotificationSync); }
    const scope::PitchTrail& trailForTests() const { return trail; }

private:
    void timerCallback() override { refresh(); }
    void pushView();

    VocalEngineProcessor& engine;
    ScopeLook look;
    ScopeScreen screen;
    scope::PitchReader pitch;
    scope::Frame frame;
    scope::PitchTrail trail;

    juce::Label title, subtitle, viewLabel, timebaseLabel, scaleLabel, triggerLabel, tracesLabel;
    juce::ComboBox viewBox, timebaseBox, scaleBox, triggerBox;
    juce::ToggleButton showDry { "Dry" }, showOut { "Output" }, freeze { "Freeze" };
    std::array<ParamSlider, ve::NumKnobs> knobs;
    std::array<juce::Label, ve::NumKnobs> knobLabels;
    std::vector<std::unique_ptr<juce::AudioProcessorValueTreeState::SliderAttachment>> attachments;
};
} // namespace ve::ui
