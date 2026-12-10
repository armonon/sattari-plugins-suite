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
inline const juce::Colour quietText  { 0xff969da8 };   // >= 4.5:1 (WCAG AA) on background, panel and track
inline const juce::Colour toggleText { 0xffc4c8cf };   // tick-box labels: readable on the panels
inline const juce::Colour focusRing  { 0xffffd166 };   // keyboard focus outline

class Look : public juce::LookAndFeel_V4
{
public:
    Look();
    void drawRotarySlider (juce::Graphics&, int x, int y, int w, int h, float pos, float start, float end, juce::Slider&) override;
    void drawLinearSlider (juce::Graphics&, int x, int y, int w, int h, float pos, float min, float max,
                           juce::Slider::SliderStyle, juce::Slider&) override;
    void drawButtonBackground (juce::Graphics&, juce::Button&, const juce::Colour& background, bool highlighted, bool down) override;
    void drawToggleButton (juce::Graphics&, juce::ToggleButton&, bool highlighted, bool down) override;
    void drawComboBox (juce::Graphics&, int width, int height, bool down, int bx, int by, int bw, int bh, juce::ComboBox&) override;
    static void drawFocusRing (juce::Graphics&, juce::Rectangle<float>, float corner = 4.0f);
};

// Gives a component a screen-reader title and, where the component shows tooltips, the
// description as its tooltip too.
void describe (juce::Component&, const juce::String& title, const juce::String& description = {});

// A slider that takes keyboard focus. Arrow keys step it, and every step reaches the host
// as one complete change gesture (begin, value, end), like a mouse drag does.
class ParamSlider : public juce::Slider
{
public:
    ParamSlider();
    bool keyPressed (const juce::KeyPress&) override;
    void focusGained (FocusChangeType) override { repaint(); }
    void focusLost (FocusChangeType) override   { repaint(); }
};

// Appends the parameter's unit ("dB") to an attached slider's readout.
void showUnit (juce::Slider&, const juce::RangedAudioParameter&);

class Meter : public juce::Component
{
public:
    Meter();
    void setLevel (float peak);
    void paint (juce::Graphics&) override;
    std::unique_ptr<juce::AccessibilityHandler> createAccessibilityHandler() override;
    float levelDb() const { return db; }

private:
    float level = 0.0f, db = -100.0f;
};

class MapPad : public juce::Component
{
public:
    explicit MapPad (VocalEngineProcessor& p);
    void paint (juce::Graphics&) override;
    std::unique_ptr<juce::AccessibilityHandler> createAccessibilityHandler() override;
    juce::String positionText() const;   // what a screen reader announces

private:
    VocalEngineProcessor& engine;
};

// A button that opens a menu: draws a small arrow on the right.
class MenuButton : public juce::TextButton
{
public:
    using juce::TextButton::TextButton;
    void paintButton (juce::Graphics&, bool highlighted, bool down) override;
};

// One rack slot: module picker, on/off, move left/right and a button that opens the
// module's controls (shared modules only; stages are voiced by the knobs).
class SlotStrip : public juce::Component
{
public:
    SlotStrip (VocalEngineProcessor& p, int slotIndex);
    ~SlotStrip() override;
    void refresh (int collection);
    void resized() override;
    void paint (juce::Graphics&) override;
    void closeControls();   // dismisses the controls pop-up, if it is open

private:
    void showControls();
    VocalEngineProcessor& engine;
    const int slot;
    int shownCollection = -1, shownType = -1;
    juce::ComboBox typeBox;
    juce::ToggleButton power { "On" };
    juce::TextButton left { "<" }, right { ">" }, edit { "Edit" };
    juce::Array<int> listed;
    // Owned here (not launchAsynchronously) so the pop-up and its parameter attachments are
    // deleted synchronously with the strip. Declared content first, so the box goes first.
    std::unique_ptr<juce::Component> calloutContent;
    std::unique_ptr<juce::CallOutBox> callout;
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
    ParamSlider knob;
    juce::TextButton target;
    std::unique_ptr<juce::AudioProcessorValueTreeState::SliderAttachment> attachment;
};
} // namespace ve::ui

namespace ve::ui { class DetailStrip; class MixerPanel; class StudioPanel; class AssistantPanel; class ScopePanel; }

class VocalEngineEditor final : public juce::AudioProcessorEditor, private juce::Timer
{
public:
    // The layout is designed at this size and scaled as a whole (fixed aspect ratio).
    static constexpr int baseWidth = 1280, baseHeight = 720;
    static constexpr int minWidth = 960, maxWidth = 1920;

    explicit VocalEngineEditor (VocalEngineProcessor&);
    ~VocalEngineEditor() override;

    void paint (juce::Graphics&) override;
    void resized() override;

    // Placeholder for the processor's "last state load report": a warning after a session or
    // preset load had to repair or reject data. Returns {} when there is nothing to report.
    // Wire it to the processor getter at merge time (see the constructor).
    std::function<juce::String()> stateReport = [] { return juce::String(); };
    void syncMorphTarget();                  // Morph Target menu <- parameter (public for tests)
    void refreshStateReport();               // polled by the timer; public for tests
    juce::String shownStateReport() const;   // the banner text, empty when hidden

    // Loads the preset behind a preset-menu item id (factory: 1.., user: 1000..). Picking
    // the preset that is already loaded reloads it, dropping any tweaks.
    void choosePreset (int menuId);

private:
    void timerCallback() override;
    void refreshHistoryButtons();
    juce::PopupMenu buildPresetMenu();
    void showPresetMenu();
    void savePreset();
    void showOverlay (int which);   // 0 none, 1 mixer, 2 studio, 3 scope
    void layout();                  // in base (unscaled) coordinates
    void refreshMorphHint();

    using SliderAttachment = juce::AudioProcessorValueTreeState::SliderAttachment;
    using ComboAttachment = juce::AudioProcessorValueTreeState::ComboBoxAttachment;
    using ButtonAttachment = juce::AudioProcessorValueTreeState::ButtonAttachment;

    VocalEngineProcessor& engine;
    ve::ui::Look look;
    juce::TooltipWindow tooltips { this, 600 };

    juce::Label title, version;
    juce::Label presetCaption, qualityCaption, keyCaption, scaleCaption, sceneCaption, abCaption;
    ve::ui::MenuButton presetButton;
    juce::ComboBox qualityBox, keyBox, scaleBox;
    juce::TextButton savePresetButton { "Save" };
    juce::TextButton undoButton { "Undo" }, redoButton { "Redo" };
    std::array<juce::TextButton, 3> sceneButtons;
    std::array<juce::TextButton, 2> abButtons;
    juce::TextButton copyAB { "Copy" }, matchButton { "Match" };
    juce::ToggleButton bypassButton { "Bypass" };
    juce::TextButton mixerButton { "Mixer" }, studioButton { "Studio" }, scopeButton { "Scope" }, assistantButton { "Assistant" };

    std::array<ve::ui::ParamSlider, ve::NumKnobs> knobs;
    std::array<juce::Label, ve::NumKnobs> knobLabels;
    std::array<juce::ComboBox, ve::NumKnobs> modeBoxes;
    std::vector<std::unique_ptr<ve::ui::DetailStrip>> details;
    juce::Label detailsCaption;
    juce::TextButton detailsButton;   // Simple / Detailed: shows or hides Sound Shaping
    void refreshDetailsButton();
    // Lock tuning (v0.4): MIDI control, transpose and concert pitch.
    juce::Label lockTuningLabel, lockMidiLabel, lockTransposeLabel, lockReferenceLabel;
    juce::ComboBox lockMidiBox;
    ve::ui::ParamSlider lockTransposeSlider, lockReferenceSlider;

    ve::ui::ParamSlider expressionSlider, inGainSlider, outGainSlider;
    juce::Label expressionLabel, mapLabel, inLabel, outLabel;
    ve::ui::MapPad mapPad;
    ve::ui::Meter inMeter, outMeter;

    juce::Label morphLabel, smartLockLabel, morphHint;
    juce::ComboBox morphTarget;
    ve::ui::ParamSlider morphAmount;
    std::array<juce::ToggleButton, ve::NumSmartLocks> smartLocks;

    juce::Label stateBanner;
    juce::TextButton stateBannerClose { "Dismiss" };
    juce::String dismissedReport;

    std::unique_ptr<ve::ui::MixerPanel> mixer;
    std::unique_ptr<ve::ui::StudioPanel> studio;
    std::unique_ptr<ve::ui::ScopePanel> scope;
    std::unique_ptr<ve::ui::AssistantPanel> assistantPanel;
    int overlay = 0;
    std::vector<juce::Component*> mainScreen;   // hidden while an overlay covers them

    juce::Array<juce::File> userPresets;
    std::unique_ptr<juce::AlertWindow> saveWindow;

    std::vector<std::unique_ptr<SliderAttachment>> sliderAttachments;
    std::vector<std::unique_ptr<ComboAttachment>> comboAttachments;
    std::vector<std::unique_ptr<ButtonAttachment>> buttonAttachments;

    unsigned shownRevision = ~0u;
    int ticks = 0;
    bool constructed = false;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (VocalEngineEditor)
};
