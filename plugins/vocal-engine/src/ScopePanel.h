// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once

// The Scope panel: a phosphor oscilloscope of the dry input against the plugin's output, with
// pitch, crest factor and level readouts measured from the same samples, and the six knobs.
// Every number on it comes from the captured audio (see Scope.h for the accuracy rules).

#include "PluginEditor.h"
#include "Scope.h"

namespace ve::ui
{
// The lab instrument's front panel (the main screen and the Scope panel).
namespace lab
{
inline const juce::Colour grey { 0xffa3aaa6 }, greyDark { 0xff8b938f }, ink { 0xff1e2326 }, line { 0xff767e7a };
inline const juce::Colour quietInk { 0xff2c3336 };   // captions on the grey: >= 4.5:1 on greyDark
inline const juce::Colour phosphor { 0xff2dff8a }, phosphorHot { 0xffc2ffdc }, phosphorText { 0xff7dffb4 };
inline const juce::Colour bezel { 0xff1a1d1c };
inline const juce::Colour cream { 0xfff0e7c8 }, keyGrey { 0xffd5d9d6 }, keyEdge { 0xff5a625e };
void drawScrew (juce::Graphics&, juce::Point<float> centre, float radius);
// The CRT: bezel and glass filling `b`. Returns the tube (the glass) for drawing on.
juce::Rectangle<float> paintTube (juce::Graphics&, juce::Rectangle<float> b);
void paintGlassSheen (juce::Graphics&, juce::Rectangle<float> tube);
juce::Font mono (float size);

} // namespace lab

// Bakelite knobs with 0..10 scales and dark labels, for the lab-grey panel. A slider with the
// "alu" property is drawn as a small aluminium knob without a scale (gain, Expression, Morph).
class ScopeLook : public Look
{
public:
    ScopeLook();
    void drawRotarySlider (juce::Graphics&, int x, int y, int w, int h, float pos, float start, float end, juce::Slider&) override;
};

class ScopeScreen : public juce::Component
{
public:
    ScopeScreen() { setOpaque (true); }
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
    static void paintBackdrop (juce::Graphics&, juce::Rectangle<float> bounds, bool withGraticule);
    lab::Backdrop backdrop;                // bezel, glass, graticule and sheen
};

// The main screen's live CRT: the dry input against the output (2 ms/div, triggered on the
// dry trace) or their pitch over the last 4 s, captured 30 times a second while visible.
class LiveScope : public juce::Component, private juce::Timer
{
public:
    explicit LiveScope (VocalEngineProcessor&);
    ~LiveScope() override;
    void setPitchView (bool on);
    bool pitchView() const { return pitchOn; }
    void resized() override;
    void visibilityChanged() override;
    void refresh();
    ScopeScreen& screenForTests() { return screen; }

private:
    void timerCallback() override { refresh(); }
    void pushView();
    VocalEngineProcessor& engine;
    ScopeScreen screen;
    scope::PitchReader pitch;
    scope::Frame frame;
    scope::PitchTrail trail;
    bool pitchOn = false;
    std::uint64_t lastWritten = 0;   // the scope tap's count at the last frame
    bool shownOnce = false;
    unsigned ticks = 0;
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
