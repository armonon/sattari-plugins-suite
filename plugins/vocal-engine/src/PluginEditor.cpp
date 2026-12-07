// SPDX-License-Identifier: AGPL-3.0-or-later
#include "PluginEditor.h"
#include "EditorPanels.h"
#include <map>

using namespace ve;

namespace ve::ui
{
Look::Look()
{
    setColour (juce::ComboBox::backgroundColourId, track);
    setColour (juce::ComboBox::outlineColourId, track);
    setColour (juce::ComboBox::textColourId, text);
    setColour (juce::ComboBox::arrowColourId, quietText);
    setColour (juce::PopupMenu::backgroundColourId, panel);
    setColour (juce::PopupMenu::highlightedBackgroundColourId, accent.withAlpha (0.3f));
    setColour (juce::TextButton::buttonColourId, track);
    setColour (juce::TextButton::buttonOnColourId, accent.withAlpha (0.5f));
    setColour (juce::TextButton::textColourOffId, text);
    setColour (juce::TextButton::textColourOnId, text);
    setColour (juce::ToggleButton::textColourId, quietText);
    setColour (juce::ToggleButton::tickColourId, accent);
    setColour (juce::Label::textColourId, text);
    setColour (juce::Slider::textBoxTextColourId, quietText);
    setColour (juce::Slider::textBoxOutlineColourId, juce::Colours::transparentBlack);
}

void Look::drawRotarySlider (juce::Graphics& g, int x, int y, int w, int h, float pos, float start, float end, juce::Slider& s)
{
    if (s.getProperties().contains ("compact"))
    {
        const auto b = juce::Rectangle<float> ((float) x, (float) y, (float) w, (float) h).reduced (4.0f);
        const float rr = std::min (b.getWidth(), b.getHeight()) * 0.5f - 2.0f;
        const auto c = b.getCentre();
        juce::Path back, value;
        back.addCentredArc (c.x, c.y, rr, rr, 0.0f, start, end, true);
        value.addCentredArc (c.x, c.y, rr, rr, 0.0f, start, start + pos * (end - start), true);
        g.setColour (track);
        g.strokePath (back, juce::PathStrokeType (3.0f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
        g.setColour (accent);
        g.strokePath (value, juce::PathStrokeType (3.0f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
        const auto tip = c.getPointOnCircumference (rr - 4.0f, start + pos * (end - start));
        g.setColour (text);
        g.drawLine (c.x, c.y, tip.x, tip.y, 1.5f);
        return;
    }
    const auto bounds = juce::Rectangle<float> ((float) x, (float) y, (float) w, (float) h).reduced (10.0f);
    const float radius = std::min (bounds.getWidth(), bounds.getHeight()) * 0.5f - 6.0f;
    const auto centre = bounds.getCentre();
    const float effective = (float) (double) s.getProperties().getWithDefault ("effective", (double) pos);
    auto angle = [&] (float p) { return start + p * (end - start); };

    auto arc = [&] (float r, float from, float to, juce::Colour c, float thickness)
    {
        juce::Path p;
        p.addCentredArc (centre.x, centre.y, r, r, 0.0f, from, to, true);
        g.setColour (c);
        g.strokePath (p, juce::PathStrokeType (thickness, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
    };

    const bool inRed = pos > redZoneStart;
    arc (radius, start, end, track, 6.0f);
    arc (radius, angle (redZoneStart), end, redZone.withAlpha (0.25f), 6.0f);
    arc (radius, start, angle (pos), inRed ? redZone : accent, 6.0f);

    // Outer ring: where the Performance Map is currently pushing this knob.
    arc (radius + 8.0f, start, angle (effective), text.withAlpha (0.35f), 2.0f);
    const auto marker = centre.getPointOnCircumference (radius + 8.0f, angle (effective));
    g.setColour (text.withAlpha (0.8f));
    g.fillEllipse (marker.x - 2.5f, marker.y - 2.5f, 5.0f, 5.0f);

    const auto tip = centre.getPointOnCircumference (radius - 12.0f, angle (pos));
    g.setColour (text);
    g.drawLine (centre.x, centre.y, tip.x, tip.y, 2.0f);

    g.setColour (inRed ? redZone : text);
    g.setFont (juce::FontOptions (15.0f, juce::Font::bold));
    g.drawText (juce::String (juce::roundToInt (pos * 100.0f)) + "%",
                juce::Rectangle<float> (centre.x - 30.0f, centre.y + radius * 0.35f, 60.0f, 18.0f),
                juce::Justification::centred);
}

void Look::drawLinearSlider (juce::Graphics& g, int x, int y, int w, int h, float pos, float, float,
                             juce::Slider::SliderStyle style, juce::Slider& s)
{
    if (style != juce::Slider::LinearHorizontal && style != juce::Slider::LinearVertical)
    {
        LookAndFeel_V4::drawLinearSlider (g, x, y, w, h, pos, 0, 0, style, s);
        return;
    }

    const bool horizontal = style == juce::Slider::LinearHorizontal;
    const auto r = juce::Rectangle<float> ((float) x, (float) y, (float) w, (float) h);
    auto lane = horizontal ? r.withSizeKeepingCentre (r.getWidth(), 4.0f) : r.withSizeKeepingCentre (4.0f, r.getHeight());
    g.setColour (track);
    g.fillRoundedRectangle (lane, 2.0f);

    g.setColour (accent);
    if (horizontal) g.fillRoundedRectangle (lane.withRight (pos), 2.0f);
    else            g.fillRoundedRectangle (lane.withTop (pos), 2.0f);

    const auto thumb = horizontal ? juce::Point<float> (pos, r.getCentreY()) : juce::Point<float> (r.getCentreX(), pos);
    g.setColour (text);
    g.fillEllipse (thumb.x - 6.0f, thumb.y - 6.0f, 12.0f, 12.0f);
}

void Meter::setLevel (float peak)
{
    const float db = gainToDb (peak);
    const float next = juce::jlimit (0.0f, 1.0f, (db + 60.0f) / 60.0f);
    if (std::abs (next - level) > 0.002f) { level = next; repaint(); }
}

void Meter::paint (juce::Graphics& g)
{
    auto r = getLocalBounds().toFloat();
    g.setColour (track);
    g.fillRoundedRectangle (r, 3.0f);
    const auto fill = r.withTop (r.getBottom() - r.getHeight() * level);
    g.setColour (level > 0.98f ? redZone : accent);
    g.fillRoundedRectangle (fill, 3.0f);
}

void MapPad::paint (juce::Graphics& g)
{
    auto r = getLocalBounds().toFloat().reduced (1.0f);
    g.setColour (panel);
    g.fillRoundedRectangle (r, 8.0f);
    g.setColour (track);
    g.drawRoundedRectangle (r, 8.0f, 1.0f);
    g.drawLine (r.getCentreX(), r.getY(), r.getCentreX(), r.getBottom(), 1.0f);
    g.drawLine (r.getX(), r.getCentreY(), r.getRight(), r.getCentreY(), 1.0f);

    g.setFont (juce::FontOptions (12.0f));
    g.setColour (quietText);
    const auto inner = r.reduced (10.0f);
    g.drawText ("Projected + Rap", inner, juce::Justification::topLeft);
    g.drawText ("Projected + Sung", inner, juce::Justification::topRight);
    g.drawText ("Whisper + Rap", inner, juce::Justification::bottomLeft);
    g.drawText ("Whisper + Sung", inner, juce::Justification::bottomRight);

    auto toScreen = [&] (float x, float y) { return juce::Point<float> (r.getX() + x * r.getWidth(), r.getBottom() - y * r.getHeight()); };

    const float expression = engine.apvts.getRawParameterValue (pid::expression)->load();
    const auto home = toScreen (PerformanceAnalyzer::homeX, PerformanceAnalyzer::homeY);
    const float radius = expression * 0.7072f * r.getWidth();
    g.setColour (accent.withAlpha (0.08f));
    g.fillEllipse (home.x - radius, home.y - radius, radius * 2.0f, radius * 2.0f);
    g.setColour (accent.withAlpha (0.6f));
    juce::Path ring;
    ring.addEllipse (home.x - radius, home.y - radius, radius * 2.0f, radius * 2.0f);
    const float dashes[] = { 4.0f, 4.0f };
    juce::PathStrokeType (1.0f).createDashedStroke (ring, ring, dashes, 2);
    g.fillPath (ring);

    g.setColour (quietText);
    g.fillEllipse (home.x - 3.0f, home.y - 3.0f, 6.0f, 6.0f);

    const auto dot = toScreen (engine.dotX.load(), engine.dotY.load());
    const float act = engine.activity.load();
    g.setColour (accent.withAlpha (0.7f));
    g.drawLine (home.x, home.y, dot.x, dot.y, 1.5f);
    g.setColour (accent.withAlpha (0.35f + 0.65f * act));
    g.fillEllipse (dot.x - 8.0f, dot.y - 8.0f, 16.0f, 16.0f);
}

// ---- Slot strip -------------------------------------------------------------------

SlotStrip::SlotStrip (VocalEngineProcessor& p, int slotIndex) : engine (p), slot (slotIndex)
{
    typeBox.setTooltip ("Module in slot " + juce::String (slot + 1));
    typeBox.onChange = [this]
    {
        const int index = typeBox.getSelectedItemIndex();
        const int type = index <= 0 ? (int) ve::rack::empty : listed[index - 1];
        if (type != engine.slotType (slot)) engine.selectModule (slot, type);
    };
    bypass.setButtonText ("Off");
    bypass.setTooltip ("Bypass this slot (latency stays the same)");
    bypass.onClick = [this] { engine.setSlotBypass (slot, bypass.getToggleState()); };
    left.setTooltip ("Move left");
    right.setTooltip ("Move right");
    left.onClick = [this] { engine.moveModule (slot, -1); };
    right.onClick = [this] { engine.moveModule (slot, 1); };
    edit.setTooltip ("Show this module's controls");
    edit.onClick = [this] { showControls(); };
    for (auto* c : std::initializer_list<juce::Component*> { &typeBox, &bypass, &left, &right, &edit }) addAndMakeVisible (*c);
}

void SlotStrip::refresh (int collection)
{
    const int type = engine.slotType (slot);
    if (collection != shownCollection || type != shownType)
    {
        shownCollection = collection; shownType = type;
        listed = ve::rack::collection (collection);
        if (type != ve::rack::empty && ! listed.contains (type)) listed.add (type);   // never hide what is loaded
        typeBox.clear (juce::dontSendNotification);
        typeBox.addItem ("Empty", 1);
        for (int i = 0; i < listed.size(); ++i) typeBox.addItem (ve::rack::typeName (listed[i]), i + 2);
        typeBox.setSelectedItemIndex (type == ve::rack::empty ? 0 : listed.indexOf (type) + 1, juce::dontSendNotification);
        edit.setEnabled (ve::rack::isShared (type));
    }
    bypass.setToggleState (engine.slotBypassed (slot), juce::dontSendNotification);
    left.setEnabled (slot > 0);
    right.setEnabled (slot < ve::rack::slots - 1);
}

void SlotStrip::paint (juce::Graphics& g)
{
    const int type = engine.slotType (slot);
    g.setColour (panel);
    g.fillRoundedRectangle (getLocalBounds().toFloat(), 6.0f);
    g.setColour (ve::rack::isStage (type) ? accent.withAlpha (engine.slotBypassed (slot) ? 0.3f : 0.9f)
                                          : quietText.withAlpha (type == ve::rack::empty ? 0.2f : 0.7f));
    g.fillRect (getLocalBounds().removeFromTop (3).reduced (6, 0));
    g.setColour (quietText);
    g.setFont (juce::FontOptions (11.0f));
    g.drawText (juce::String (slot + 1), getLocalBounds().reduced (6, 4).removeFromTop (14), juce::Justification::topLeft);
}

void SlotStrip::resized()
{
    auto r = getLocalBounds().reduced (6, 6);
    r.removeFromTop (12);
    typeBox.setBounds (r.removeFromTop (24));
    r.removeFromTop (4);
    auto row = r.removeFromTop (22);
    left.setBounds (row.removeFromLeft (22));
    right.setBounds (row.removeFromRight (22));
    edit.setBounds (row.removeFromRight (36).reduced (2, 0));
    bypass.setBounds (row);
}

namespace
{
// The controls of a shared module in one slot, attached to that slot's rack parameters.
class SlotControls : public juce::Component, private juce::Timer
{
public:
    SlotControls (VocalEngineProcessor& p, int slot) : engine (p), slotIndex (slot)
    {
        const int type = engine.slotType (slot);
        for (int c = 0; c < ve::rack::controls; ++c)
        {
            const auto& info = engine.controlInfo (type, c);
            if (! info.valid) continue;
            auto row = std::make_unique<Row>();
            row->name.setText (info.name, juce::dontSendNotification);
            row->name.setColour (juce::Label::textColourId, quietText);
            row->slider.setSliderStyle (juce::Slider::LinearHorizontal);
            row->slider.setTextBoxStyle (juce::Slider::NoTextBox, false, 0, 0);
            row->control = c;
            addAndMakeVisible (row->name); addAndMakeVisible (row->slider); addAndMakeVisible (row->value);
            row->attachment = std::make_unique<juce::AudioProcessorValueTreeState::SliderAttachment> (engine.apvts, ve::rack::controlId (slot, c), row->slider);
            row->slider.onDragStart = [this] { engine.captureUndo(); };
            rows.push_back (std::move (row));
        }
        setSize (380, juce::jmax (40, 26 * (int) rows.size() + 8));
        startTimerHz (15);
        timerCallback();
    }
    void resized() override
    {
        auto r = getLocalBounds().reduced (6, 4);
        for (auto& row : rows)
        {
            auto line = r.removeFromTop (26);
            row->name.setBounds (line.removeFromLeft (130));
            row->value.setBounds (line.removeFromRight (80));
            row->slider.setBounds (line);
        }
    }
private:
    void timerCallback() override
    {
        const int type = engine.slotType (slotIndex);
        for (auto& row : rows)
            row->value.setText (engine.controlInfo (type, row->control).text (engine.effectiveValue (slotIndex, row->control)), juce::dontSendNotification);
    }
    struct Row
    {
        juce::Label name, value;
        juce::Slider slider;
        int control = 0;
        std::unique_ptr<juce::AudioProcessorValueTreeState::SliderAttachment> attachment;
    };
    VocalEngineProcessor& engine;
    const int slotIndex;
    std::vector<std::unique_ptr<Row>> rows;
};
} // namespace

void SlotStrip::showControls()
{
    if (! ve::rack::isShared (engine.slotType (slot))) return;
    juce::CallOutBox::launchAsynchronously (std::make_unique<SlotControls> (engine, slot), getScreenBounds(), nullptr);
}

// ---- Macro control ------------------------------------------------------------------

MacroControl::MacroControl (VocalEngineProcessor& p, int macroIndex) : engine (p), macro (macroIndex)
{
    knob.setSliderStyle (juce::Slider::RotaryHorizontalVerticalDrag);
    knob.setTextBoxStyle (juce::Slider::NoTextBox, false, 0, 0);
    knob.setRotaryParameters (juce::degreesToRadians (225.0f), juce::degreesToRadians (495.0f), true);
    knob.onDragStart = [this] { engine.captureUndo(); };
    attachment = std::make_unique<juce::AudioProcessorValueTreeState::SliderAttachment> (engine.apvts, ve::rack::macroId (macro), knob);
    target.setTooltip ("Assign this macro to a slot control");
    target.onClick = [this] { showMenu(); };
    addAndMakeVisible (knob);
    addAndMakeVisible (target);
}

void MacroControl::refresh()
{
    const int t = engine.mappingTarget (macro, 0) - 1;
    juce::String label = "M" + juce::String (macro + 1);
    if (t >= 0)
    {
        const int slot = t / ve::rack::macroControls, control = t % ve::rack::macroControls;
        const auto& info = engine.controlInfo (engine.slotType (slot), control);
        label = juce::String (slot + 1) + " " + (info.valid ? info.name : "Control " + juce::String (control + 1));
        if (engine.value (ve::rack::macroId (macro, "low1")) > engine.value (ve::rack::macroId (macro, "high1"))) label << " (rev)";
    }
    if (target.getButtonText() != label) target.setButtonText (label);
}

void MacroControl::showMenu()
{
    juce::PopupMenu menu;
    for (int slot = 0; slot < ve::rack::slots; ++slot)
    {
        const int type = engine.slotType (slot);
        if (! ve::rack::isShared (type)) continue;
        juce::PopupMenu sub;
        for (int c = 0; c < ve::rack::macroControls; ++c)
        {
            const auto& info = engine.controlInfo (type, c);
            if (info.valid && ! info.toggle && info.choices.isEmpty())
                sub.addItem (1 + slot * ve::rack::macroControls + c, info.name, true, engine.mappingTarget (macro, 0) == slot * ve::rack::macroControls + c + 1);
        }
        menu.addSubMenu (juce::String (slot + 1) + " " + ve::rack::typeName (type), sub);
    }
    if (menu.getNumItems() == 0) menu.addItem (-3, "Load a shared module (Vocal collection) to assign macros", false);
    menu.addSeparator();
    menu.addItem (-1, "Reverse range");
    menu.addItem (-2, "Clear");
    menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (target), [this] (int result)
    {
        if (result == 0) return;
        engine.captureUndo();
        const auto low = ve::rack::macroId (macro, "low1"), high = ve::rack::macroId (macro, "high1");
        if (result == -1) { const float l = engine.value (low); engine.set (low, engine.value (high)); engine.set (high, l); }
        else if (result == -2) { engine.setMappingTarget (macro, 0, 0); engine.set (low, 0.0f); engine.set (high, 1.0f); }
        else if (result > 0) engine.setMappingTarget (macro, 0, result);
        refresh();
    });
}

void MacroControl::resized()
{
    auto r = getLocalBounds();
    target.setBounds (r.removeFromBottom (22));
    knob.setBounds (r);
}
} // namespace ve::ui

VocalEngineEditor::VocalEngineEditor (VocalEngineProcessor& p)
    : AudioProcessorEditor (&p), engine (p), mapPad (p)
{
    setLookAndFeel (&look);
    auto& apvts = engine.apvts;

    title.setText ("VOCAL ENGINE  v0.3", juce::dontSendNotification);
    title.setFont (juce::FontOptions (16.0f, juce::Font::bold));
    addAndMakeVisible (title);

    rebuildPresetMenu();
    presetBox.onChange = [this]
    {
        const int id = presetBox.getSelectedId();
        if (id <= 0) return;
        if (id < 1000) engine.loadPreset (id - 1);   // records its own undo step; honours Smart Lock
        else if (juce::isPositiveAndBelow (id - 1000, userPresets.size()))
        {
            const auto r = engine.loadUserPreset (userPresets[id - 1000]);
            if (r.failed()) juce::AlertWindow::showMessageBoxAsync (juce::MessageBoxIconType::WarningIcon, "Preset", r.getErrorMessage());
        }
    };
    addAndMakeVisible (presetBox);
    savePresetButton.setTooltip ("Save everything (knobs, modes, details, mixer, Studio pins) as your own preset");
    savePresetButton.onClick = [this] { savePreset(); };
    addAndMakeVisible (savePresetButton);

    auto addChoice = [&] (juce::ComboBox& box, const char* id, const juce::StringArray& items)
    {
        box.addItemList (items, 1);
        addAndMakeVisible (box);
        comboAttachments.push_back (std::make_unique<ComboAttachment> (apvts, id, box));
    };
    addChoice (qualityBox, pid::quality, { "Tracking", "Mix" });
    addChoice (keyBox, pid::key, keyNames());
    addChoice (scaleBox, pid::scale, scaleNames());

    undoButton.onClick = [this] { engine.undo(); };
    redoButton.onClick = [this] { engine.redo(); };
    addAndMakeVisible (undoButton);
    addAndMakeVisible (redoButton);

    for (int i = 0; i < 3; ++i)
    {
        auto& b = sceneButtons[(size_t) i];
        b.setButtonText (juce::String (i + 1));
        b.setTooltip ("Scene " + juce::String (i + 1) + ": switching keeps the scene you leave");
        b.onClick = [this, i] { engine.selectScene (i); refreshHistoryButtons(); };
        addAndMakeVisible (b);
    }
    for (int i = 0; i < 2; ++i)
    {
        auto& b = abButtons[(size_t) i];
        b.setButtonText (i == 0 ? "A" : "B");
        b.setTooltip ("Compare two versions");
        b.onClick = [this, i] { engine.selectAB (i); refreshHistoryButtons(); };
        addAndMakeVisible (b);
    }
    copyAB.setTooltip ("Copy this version to the other A/B side");
    copyAB.onClick = [this] { engine.copyAB(); };
    addAndMakeVisible (copyAB);
    matchButton.setTooltip ("Loudness-matched A/B and bypass: compare sound, not level");
    matchButton.setClickingTogglesState (true);
    addAndMakeVisible (matchButton);
    buttonAttachments.push_back (std::make_unique<ButtonAttachment> (apvts, pid::abMatch, matchButton));
    refreshHistoryButtons();

    addAndMakeVisible (bypassButton);
    buttonAttachments.push_back (std::make_unique<ButtonAttachment> (apvts, pid::bypass, bypassButton));

    for (auto* b : { &mixerButton, &studioButton, &assistantButton })
    {
        b->setClickingTogglesState (true);
        addAndMakeVisible (*b);
    }
    mixerButton.setTooltip ("The internal buses: lead, doubles, wide, harmony, choir and the effect returns");
    studioButton.setTooltip ("Studio Mode: every processor setting, pins, live analysis and the rack");
    assistantButton.setTooltip ("Quick Actions, Describe Your Sound, Match a Reference, Learn My Voice");
    mixerButton.onClick = [this] { showOverlay (mixerButton.getToggleState() ? 1 : 0); };
    studioButton.onClick = [this] { showOverlay (studioButton.getToggleState() ? 2 : 0); };
    assistantButton.onClick = [this] { assistantPanel->setVisible (assistantButton.getToggleState()); resized(); };

    for (int k = 0; k < NumKnobs; ++k)
    {
        auto& knob = knobs[(size_t) k];
        knob.setSliderStyle (juce::Slider::RotaryHorizontalVerticalDrag);
        knob.setTextBoxStyle (juce::Slider::NoTextBox, false, 0, 0);
        knob.setRotaryParameters (juce::degreesToRadians (225.0f), juce::degreesToRadians (495.0f), true);
        addAndMakeVisible (knob);
        sliderAttachments.push_back (std::make_unique<SliderAttachment> (apvts, knobIds[k], knob));
        knob.onDragStart = [this] { engine.captureUndo(); };

        auto& label = knobLabels[(size_t) k];
        label.setText (knobNames[k], juce::dontSendNotification);
        label.setJustificationType (juce::Justification::centred);
        label.setFont (juce::FontOptions (15.0f, juce::Font::bold));
        addAndMakeVisible (label);

        addChoice (modeBoxes[(size_t) k], modeIds[k], modeChoices (k));
        details.push_back (std::make_unique<ve::ui::DetailStrip> (engine, k));
        addAndMakeVisible (*details.back());
    }

    expressionSlider.setSliderStyle (juce::Slider::LinearHorizontal);
    expressionSlider.setTextBoxStyle (juce::Slider::TextBoxRight, false, 48, 20);
    expressionSlider.setTooltip ("How much your delivery moves the sound: onsets add punch, held notes open the delay, whispers bring detail forward");
    addAndMakeVisible (expressionSlider);
    sliderAttachments.push_back (std::make_unique<SliderAttachment> (apvts, pid::expression, expressionSlider));
    expressionSlider.onDragStart = [this] { engine.captureUndo(); };

    for (auto* s : { &inGainSlider, &outGainSlider })
    {
        s->setSliderStyle (juce::Slider::LinearVertical);
        s->setTextBoxStyle (juce::Slider::TextBoxBelow, false, 56, 18);
        addAndMakeVisible (*s);
    }
    sliderAttachments.push_back (std::make_unique<SliderAttachment> (apvts, pid::inGain, inGainSlider));
    sliderAttachments.push_back (std::make_unique<SliderAttachment> (apvts, pid::outGain, outGainSlider));

    auto setupLabel = [this] (juce::Label& l, const juce::String& t)
    {
        ve::ui::styleCaption (l, t);
        addAndMakeVisible (l);
    };
    setupLabel (expressionLabel, "Expression");
    setupLabel (mapLabel, "Performance Map");
    setupLabel (inLabel, "In");
    setupLabel (outLabel, "Out");
    setupLabel (morphLabel, "Morph to");
    setupLabel (smartLockLabel, "Smart Lock");
    inLabel.setJustificationType (juce::Justification::centred);
    outLabel.setJustificationType (juce::Justification::centred);

    addAndMakeVisible (mapPad);
    addAndMakeVisible (inMeter);
    addAndMakeVisible (outMeter);

    addChoice (morphTarget, pid::morphTarget, factoryPresetNames());
    morphTarget.setTooltip ("A second preset to blend toward");
    morphAmount.setSliderStyle (juce::Slider::LinearHorizontal);
    morphAmount.setTextBoxStyle (juce::Slider::TextBoxRight, false, 44, 18);
    morphAmount.setTooltip ("Blend from the current sound to the morph target");
    addAndMakeVisible (morphAmount);
    sliderAttachments.push_back (std::make_unique<SliderAttachment> (apvts, pid::morphAmount, morphAmount));
    for (int c = 0; c < NumSmartLocks; ++c)
    {
        auto& b = smartLocks[(size_t) c];
        b.setButtonText (smartLockNames[c]);
        b.setTooltip (juce::String ("Keep ") + smartLockNames[c] + " as it is when you load another preset");
        addAndMakeVisible (b);
        buttonAttachments.push_back (std::make_unique<ButtonAttachment> (apvts, smartLockId (c), b));
    }

    mixer = std::make_unique<ve::ui::MixerPanel> (engine);
    studio = std::make_unique<ve::ui::StudioPanel> (engine);
    assistantPanel = std::make_unique<ve::ui::AssistantPanel> (engine);
    addChildComponent (*mixer);
    addChildComponent (*studio);
    addChildComponent (*assistantPanel);

    setSize (1280, 800);
    startTimerHz (30);
}

VocalEngineEditor::~VocalEngineEditor()
{
    stopTimer();
    setLookAndFeel (nullptr);
}

void VocalEngineEditor::rebuildPresetMenu()
{
    presetBox.clear (juce::dontSendNotification);
    auto* menu = presetBox.getRootMenu();
    const auto& presets = factoryPresets();
    juce::String category;
    juce::PopupMenu sub;
    std::map<juce::String, juce::PopupMenu> byCategory;
    juce::StringArray order;
    for (int i = 0; i < (int) presets.size(); ++i)
    {
        const auto cat = presets[(size_t) i].category.isEmpty() ? juce::String ("Factory") : presets[(size_t) i].category;
        if (! order.contains (cat)) order.add (cat);
        byCategory[cat].addItem (i + 1, presets[(size_t) i].name);
    }
    menu->addSectionHeader ("Factory");
    for (const auto& cat : order) menu->addSubMenu (cat, byCategory[cat]);
    userPresets = VocalEngineProcessor::userPresetFolder().findChildFiles (juce::File::findFiles, false, "*.vepreset");
    userPresets.sort();
    if (! userPresets.isEmpty())
    {
        menu->addSectionHeader ("Your presets");
        for (int i = 0; i < userPresets.size() && i < 500; ++i) menu->addItem (1000 + i, userPresets[i].getFileNameWithoutExtension());
    }
    presetBox.setText (engine.presetDisplayName(), juce::dontSendNotification);
}

void VocalEngineEditor::savePreset()
{
    saveWindow = std::make_unique<juce::AlertWindow> ("Save preset", "Name your preset. It keeps the knobs, modes, details, mixer and Studio pins.",
                                                      juce::MessageBoxIconType::NoIcon, this);
    saveWindow->addTextEditor ("name", engine.presetDisplayName());
    saveWindow->addButton ("Save", 1, juce::KeyPress (juce::KeyPress::returnKey));
    saveWindow->addButton ("Cancel", 0, juce::KeyPress (juce::KeyPress::escapeKey));
    saveWindow->enterModalState (true, juce::ModalCallbackFunction::create ([this] (int result)
    {
        if (result == 1 && saveWindow != nullptr)
        {
            const auto r = engine.saveUserPreset (saveWindow->getTextEditorContents ("name"));
            if (r.failed()) juce::AlertWindow::showMessageBoxAsync (juce::MessageBoxIconType::WarningIcon, "Preset", r.getErrorMessage());
            rebuildPresetMenu();
        }
        saveWindow.reset();
    }), false);
}

void VocalEngineEditor::showOverlay (int which)
{
    overlay = which;
    mixer->setVisible (which == 1);
    studio->setVisible (which == 2);
    mixerButton.setToggleState (which == 1, juce::dontSendNotification);
    studioButton.setToggleState (which == 2, juce::dontSendNotification);
    resized();
}

void VocalEngineEditor::refreshHistoryButtons()
{
    for (int i = 0; i < 3; ++i) sceneButtons[(size_t) i].setToggleState (engine.selectedScene() == i, juce::dontSendNotification);
    for (int i = 0; i < 2; ++i) abButtons[(size_t) i].setToggleState (engine.selectedAB() == i, juce::dontSendNotification);
}

void VocalEngineEditor::timerCallback()
{
    for (int k = 0; k < NumKnobs; ++k)
    {
        const double eff = engine.effectiveKnobs[(size_t) k].load();
        auto& props = knobs[(size_t) k].getProperties();
        if (std::abs ((double) props.getWithDefault ("effective", -1.0) - eff) > 0.002)
        {
            props.set ("effective", eff);
            knobs[(size_t) k].repaint();
        }
    }

    const unsigned revision = engine.uiRevision.load();
    if (revision != shownRevision)
    {
        shownRevision = revision;
        presetBox.setText (engine.presetDisplayName(), juce::dontSendNotification);
        refreshHistoryButtons();
    }

    inMeter.setLevel (engine.inPeak.load());
    outMeter.setLevel (engine.outPeak.load());
    if (mapPad.isShowing()) mapPad.repaint();
    undoButton.setEnabled (engine.canUndo());
    redoButton.setEnabled (engine.canRedo());
}

void VocalEngineEditor::paint (juce::Graphics& g)
{
    g.fillAll (ui::background);
    g.setColour (ui::panel);
    g.fillRect (getLocalBounds().removeFromTop (52));
    g.fillRect (getLocalBounds().removeFromBottom (44));
}

void VocalEngineEditor::resized()
{
    auto area = getLocalBounds();

    auto top = area.removeFromTop (52).reduced (12, 10);
    title.setBounds (top.removeFromLeft (124));
    presetBox.setBounds (top.removeFromLeft (170));
    top.removeFromLeft (4);
    savePresetButton.setBounds (top.removeFromLeft (48));
    top.removeFromLeft (10);
    qualityBox.setBounds (top.removeFromLeft (82));
    top.removeFromLeft (6);
    keyBox.setBounds (top.removeFromLeft (60));
    top.removeFromLeft (4);
    scaleBox.setBounds (top.removeFromLeft (106));
    bypassButton.setBounds (top.removeFromRight (70));
    top.removeFromRight (6);
    assistantButton.setBounds (top.removeFromRight (74));
    top.removeFromRight (4);
    studioButton.setBounds (top.removeFromRight (54));
    top.removeFromRight (4);
    mixerButton.setBounds (top.removeFromRight (50));
    top.removeFromRight (10);
    matchButton.setBounds (top.removeFromRight (52));
    top.removeFromRight (4);
    copyAB.setBounds (top.removeFromRight (44));
    top.removeFromRight (4);
    for (int i = 1; i >= 0; --i) { abButtons[(size_t) i].setBounds (top.removeFromRight (26)); top.removeFromRight (2); }
    top.removeFromRight (8);
    for (int i = 2; i >= 0; --i) { sceneButtons[(size_t) i].setBounds (top.removeFromRight (26)); top.removeFromRight (2); }
    top.removeFromRight (8);
    redoButton.setBounds (top.removeFromRight (46));
    top.removeFromRight (4);
    undoButton.setBounds (top.removeFromRight (46));

    auto bottom = area.removeFromBottom (44).reduced (12, 9);
    morphLabel.setBounds (bottom.removeFromLeft (64));
    morphTarget.setBounds (bottom.removeFromLeft (170));
    bottom.removeFromLeft (6);
    morphAmount.setBounds (bottom.removeFromLeft (200));
    bottom.removeFromLeft (24);
    smartLockLabel.setBounds (bottom.removeFromLeft (76));
    const int lw = bottom.getWidth() / NumSmartLocks;
    for (auto& b : smartLocks) b.setBounds (bottom.removeFromLeft (lw));

    if (assistantPanel->isVisible()) assistantPanel->setBounds (area.removeFromRight (360));
    mixer->setBounds (area);
    studio->setBounds (area);

    area.reduce (12, 12);
    auto inCol = area.removeFromLeft (56);
    inLabel.setBounds (inCol.removeFromTop (18));
    inGainSlider.setBounds (inCol.removeFromBottom (150));
    inMeter.setBounds (inCol.reduced (18, 6));

    auto outCol = area.removeFromRight (56);
    outLabel.setBounds (outCol.removeFromTop (18));
    outGainSlider.setBounds (outCol.removeFromBottom (150));
    outMeter.setBounds (outCol.reduced (18, 6));

    const bool showMap = ! assistantPanel->isVisible();
    mapPad.setVisible (showMap);
    mapLabel.setVisible (showMap);
    expressionLabel.setVisible (true);
    if (showMap)
    {
        auto mapCol = area.removeFromRight (320).reduced (12, 0);
        mapLabel.setBounds (mapCol.removeFromTop (20));
        mapPad.setBounds (mapCol.removeFromTop (mapCol.getWidth()));
        mapCol.removeFromTop (12);
        auto exprRow = mapCol.removeFromTop (26);
        expressionLabel.setBounds (exprRow.removeFromLeft (76));
        expressionSlider.setBounds (exprRow);
    }
    else
    {
        auto exprRow = area.removeFromBottom (30).reduced (60, 2);
        expressionLabel.setBounds (exprRow.removeFromLeft (76));
        expressionSlider.setBounds (exprRow);
    }

    auto knobArea = area.reduced (4, 0);
    const int kw = knobArea.getWidth() / NumKnobs;
    const int dial = std::min (kw - 8, 150);
    const int blockHeight = 24 + dial + 10 + 6 + 26 + 10 + 80;
    knobArea = knobArea.withSizeKeepingCentre (knobArea.getWidth(), std::min (blockHeight, knobArea.getHeight()));
    for (int k = 0; k < NumKnobs; ++k)
    {
        auto col = knobArea.removeFromLeft (kw).reduced (4, 0);
        knobLabels[(size_t) k].setBounds (col.removeFromTop (24));
        knobs[(size_t) k].setBounds (col.removeFromTop (dial + 10).withSizeKeepingCentre (dial + 10, dial + 10));
        col.removeFromTop (6);
        modeBoxes[(size_t) k].setBounds (col.removeFromTop (26));
        col.removeFromTop (10);
        details[(size_t) k]->setBounds (col.removeFromTop (80));
    }
}
