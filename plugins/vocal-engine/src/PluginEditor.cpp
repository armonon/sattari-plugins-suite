// SPDX-License-Identifier: AGPL-3.0-or-later
#include "PluginEditor.h"
#include "EditorPanels.h"
#include "ScopePanel.h"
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
    setColour (juce::ToggleButton::textColourId, toggleText);
    setColour (juce::ToggleButton::tickColourId, accent);
    setColour (juce::ToggleButton::tickDisabledColourId, quietText);
    setColour (juce::Label::textColourId, text);
    setColour (juce::Slider::textBoxTextColourId, quietText);
    setColour (juce::Slider::textBoxOutlineColourId, juce::Colours::transparentBlack);
}

void Look::drawFocusRing (juce::Graphics& g, juce::Rectangle<float> r, float corner)
{
    g.setColour (focusRing);
    g.drawRoundedRectangle (r.reduced (1.0f), corner, 2.0f);
}

void Look::drawRotarySlider (juce::Graphics& g, int x, int y, int w, int h, float pos, float start, float end, juce::Slider& s)
{
    const bool enabled = s.isEnabled();
    const float dim = enabled ? 1.0f : 0.35f;
    const bool focused = s.hasKeyboardFocus (false);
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
        g.setColour (accent.withMultipliedAlpha (dim));
        g.strokePath (value, juce::PathStrokeType (3.0f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
        const auto tip = c.getPointOnCircumference (rr - 4.0f, start + pos * (end - start));
        g.setColour (text.withMultipliedAlpha (dim));
        g.drawLine (c.x, c.y, tip.x, tip.y, 1.5f);
        if (focused) drawFocusRing (g, s.getLocalBounds().toFloat(), 6.0f);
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
        g.setColour (c.withMultipliedAlpha (dim));
        g.strokePath (p, juce::PathStrokeType (thickness, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
    };

    const bool inRed = pos > redZoneStart;
    arc (radius, start, end, track, 6.0f);
    arc (radius, angle (redZoneStart), end, redZone.withAlpha (0.25f), 6.0f);
    arc (radius, start, angle (pos), inRed ? redZone : accent, 6.0f);

    // Outer ring: where the Performance Map is currently pushing this knob.
    arc (radius + 8.0f, start, angle (effective), text.withAlpha (0.35f), 2.0f);
    const auto marker = centre.getPointOnCircumference (radius + 8.0f, angle (effective));
    g.setColour (text.withAlpha (0.8f * dim));
    g.fillEllipse (marker.x - 2.5f, marker.y - 2.5f, 5.0f, 5.0f);

    const auto tip = centre.getPointOnCircumference (radius - 12.0f, angle (pos));
    g.setColour (text.withMultipliedAlpha (dim));
    g.drawLine (centre.x, centre.y, tip.x, tip.y, 2.0f);

    g.setColour ((inRed ? redZone : text).withMultipliedAlpha (dim));
    g.setFont (juce::FontOptions (15.0f, juce::Font::bold));
    g.drawText (juce::String (juce::roundToInt (pos * 100.0f)) + "%",
                juce::Rectangle<float> (centre.x - 30.0f, centre.y + radius * 0.35f, 60.0f, 18.0f),
                juce::Justification::centred);
    if (focused) drawFocusRing (g, s.getLocalBounds().toFloat(), 10.0f);
}

void Look::drawLinearSlider (juce::Graphics& g, int x, int y, int w, int h, float pos, float, float,
                             juce::Slider::SliderStyle style, juce::Slider& s)
{
    if (style != juce::Slider::LinearHorizontal && style != juce::Slider::LinearVertical)
    {
        LookAndFeel_V4::drawLinearSlider (g, x, y, w, h, pos, 0, 0, style, s);
        return;
    }

    // Disabled (for example an unpinned Studio setting, which shows the live value): a dim
    // lane and a hollow thumb, so it cannot be mistaken for something to drag.
    const bool enabled = s.isEnabled();
    const bool horizontal = style == juce::Slider::LinearHorizontal;
    const auto r = juce::Rectangle<float> ((float) x, (float) y, (float) w, (float) h);
    auto lane = horizontal ? r.withSizeKeepingCentre (r.getWidth(), 4.0f) : r.withSizeKeepingCentre (4.0f, r.getHeight());
    g.setColour (track);
    g.fillRoundedRectangle (lane, 2.0f);

    g.setColour (enabled ? accent : quietText.withAlpha (0.45f));
    if (horizontal) g.fillRoundedRectangle (lane.withRight (pos), 2.0f);
    else            g.fillRoundedRectangle (lane.withTop (pos), 2.0f);

    const auto thumb = horizontal ? juce::Point<float> (pos, r.getCentreY()) : juce::Point<float> (r.getCentreX(), pos);
    const auto thumbBox = juce::Rectangle<float> (12.0f, 12.0f).withCentre (thumb);
    if (enabled)
    {
        g.setColour (text);
        g.fillEllipse (thumbBox);
    }
    else
    {
        g.setColour (background);
        g.fillEllipse (thumbBox);
        g.setColour (quietText.withAlpha (0.6f));
        g.drawEllipse (thumbBox.reduced (0.75f), 1.5f);
    }
    if (s.hasKeyboardFocus (false))
        drawFocusRing (g, s.getLocalBounds().toFloat(), 4.0f);
}

void Look::drawButtonBackground (juce::Graphics& g, juce::Button& b, const juce::Colour& bg, bool highlighted, bool down)
{
    LookAndFeel_V4::drawButtonBackground (g, b, bg, highlighted, down);
    if (b.hasKeyboardFocus (false)) drawFocusRing (g, b.getLocalBounds().toFloat(), 6.0f);
}

void Look::drawToggleButton (juce::Graphics& g, juce::ToggleButton& b, bool highlighted, bool down)
{
    LookAndFeel_V4::drawToggleButton (g, b, highlighted, down);
    if (b.hasKeyboardFocus (false)) drawFocusRing (g, b.getLocalBounds().toFloat(), 4.0f);
}

void Look::drawComboBox (juce::Graphics& g, int width, int height, bool down, int bx, int by, int bw, int bh, juce::ComboBox& box)
{
    LookAndFeel_V4::drawComboBox (g, width, height, down, bx, by, bw, bh, box);
    if (box.hasKeyboardFocus (true)) drawFocusRing (g, juce::Rectangle<int> (width, height).toFloat(), 3.0f);
}

void describe (juce::Component& c, const juce::String& title, const juce::String& description)
{
    c.setTitle (title);
    if (description.isNotEmpty())
    {
        c.setDescription (description);
        if (auto* tip = dynamic_cast<juce::SettableTooltipClient*> (&c); tip != nullptr && tip->getTooltip().isEmpty())
            tip->setTooltip (description);
    }
}

ParamSlider::ParamSlider()
{
    setWantsKeyboardFocus (true);
}

bool ParamSlider::keyPressed (const juce::KeyPress& key)
{
    const bool step = ! key.getModifiers().isAnyModifierKeyDown()
                   && (key == juce::KeyPress::leftKey || key == juce::KeyPress::rightKey
                       || key == juce::KeyPress::upKey || key == juce::KeyPress::downKey);
    if (! step || ! isEnabled()) return juce::Slider::keyPressed (key);
    // Begin and end a gesture around the step, so hosts record it as one edit.
    ScopedDragNotification gesture (*this);
    return juce::Slider::keyPressed (key);
}

void showUnit (juce::Slider& s, const juce::RangedAudioParameter& param)
{
    const auto unit = param.getLabel().trim();
    if (unit.isEmpty()) return;
    auto toText = s.textFromValueFunction;
    s.textFromValueFunction = [toText, unit] (double v)
    {
        const auto t = toText != nullptr ? toText (v) : juce::String (v, 1);
        return t.endsWithIgnoreCase (unit) ? t : t + " " + unit;
    };
    s.updateText();
}

// ---- Meter and Performance Map ------------------------------------------------------

Meter::Meter()
{
    setTitle ("Level meter");
}

void Meter::setLevel (float peak)
{
    db = gainToDb (peak);
    const float next = juce::jlimit (0.0f, 1.0f, (db + 60.0f) / 60.0f);
    if (std::abs (next - level) > 0.002f) { level = next; if (isVisible()) repaint(); }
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

namespace
{
// A read-only value a screen reader can announce.
class ReadOnlyText : public juce::AccessibilityTextValueInterface
{
public:
    explicit ReadOnlyText (std::function<juce::String()> f) : get (std::move (f)) {}
    bool isReadOnly() const override { return true; }
    juce::String getCurrentValueAsString() const override { return get(); }
    void setValueAsString (const juce::String&) override {}
private:
    std::function<juce::String()> get;
};
} // namespace

std::unique_ptr<juce::AccessibilityHandler> Meter::createAccessibilityHandler()
{
    return std::make_unique<juce::AccessibilityHandler> (*this, juce::AccessibilityRole::progressBar, juce::AccessibilityActions(),
        juce::AccessibilityHandler::Interfaces { std::make_unique<ReadOnlyText> ([this]
        {
            return db <= -99.0f ? juce::String ("silent") : juce::String (db, 1) + " dB peak";
        }) });
}

MapPad::MapPad (VocalEngineProcessor& p) : engine (p)
{
    setTitle ("Performance Map");
    setDescription ("Where your delivery sits: up is projected, down is whisper, left is rap, right is sung. The ring shows how far Expression lets it move.");
}

juce::String MapPad::positionText() const
{
    const float x = engine.dotX.load(), y = engine.dotY.load();
    return juce::String (juce::roundToInt (y * 100.0f)) + "% projected, " + juce::String (juce::roundToInt (x * 100.0f)) + "% sung, activity "
         + juce::String (juce::roundToInt (engine.activity.load() * 100.0f)) + "%";
}

std::unique_ptr<juce::AccessibilityHandler> MapPad::createAccessibilityHandler()
{
    return std::make_unique<juce::AccessibilityHandler> (*this, juce::AccessibilityRole::image, juce::AccessibilityActions(),
        juce::AccessibilityHandler::Interfaces { std::make_unique<ReadOnlyText> ([this] { return positionText(); }) });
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

void MenuButton::paintButton (juce::Graphics& g, bool highlighted, bool down)
{
    auto& lf = getLookAndFeel();
    lf.drawButtonBackground (g, *this, findColour (getToggleState() ? buttonOnColourId : buttonColourId), highlighted, down);
    auto r = getLocalBounds().reduced (8, 0);
    const auto arrow = r.removeFromRight (14).toFloat();
    juce::Path p;
    p.startNewSubPath (arrow.getX() + 2.0f, arrow.getCentreY() - 2.0f);
    p.lineTo (arrow.getCentreX(), arrow.getCentreY() + 3.0f);
    p.lineTo (arrow.getRight() - 2.0f, arrow.getCentreY() - 2.0f);
    g.setColour (quietText);
    g.strokePath (p, juce::PathStrokeType (2.0f));
    g.setColour (findColour (textColourOffId));
    g.setFont (juce::FontOptions (15.0f));
    g.drawFittedText (getButtonText(), r.withTrimmedRight (4), juce::Justification::centredLeft, 1, 0.8f);
}

// ---- Slot strip -------------------------------------------------------------------

SlotStrip::SlotStrip (VocalEngineProcessor& p, int slotIndex) : engine (p), slot (slotIndex)
{
    const auto n = juce::String (slot + 1);
    describe (typeBox, "Slot " + n + " module", "Module in slot " + n);
    typeBox.onChange = [this]
    {
        const int index = typeBox.getSelectedItemIndex();
        const int type = index <= 0 ? (int) ve::rack::empty : listed[index - 1];
        if (type != engine.slotType (slot)) engine.selectModule (slot, type);
    };
    describe (power, "Slot " + n + " on", "Untick to bypass this slot (latency stays the same)");
    power.onClick = [this] { engine.setSlotBypass (slot, ! power.getToggleState()); };
    describe (left, "Move slot " + n + " left", "Move left");
    describe (right, "Move slot " + n + " right", "Move right");
    left.onClick = [this] { engine.moveModule (slot, -1); };
    right.onClick = [this] { engine.moveModule (slot, 1); };
    describe (edit, "Edit slot " + n, "Show this module's controls");
    edit.onClick = [this] { showControls(); };
    for (auto* c : std::initializer_list<juce::Component*> { &typeBox, &power, &left, &right, &edit }) addAndMakeVisible (*c);
}

SlotStrip::~SlotStrip()
{
    closeControls();
}

void SlotStrip::closeControls()
{
    // The CallOutBox lives on the desktop; delete it with the strip so its controls (attached
    // to this processor's parameters) never outlive the editor.
    if (callout != nullptr && callout->isCurrentlyModal (false)) callout->exitModalState (0);
    callout.reset();
    calloutContent.reset();
}

void SlotStrip::refresh (int collection)
{
    const int type = engine.slotType (slot);
    if (collection != shownCollection || type != shownType)
    {
        if (type != shownType) closeControls();   // the open controls belong to the old module
        shownCollection = collection; shownType = type;
        listed = ve::rack::collection (collection);
        if (type != ve::rack::empty && ! listed.contains (type)) listed.add (type);   // never hide what is loaded
        typeBox.clear (juce::dontSendNotification);
        typeBox.addItem ("Empty", 1);
        for (int i = 0; i < listed.size(); ++i) typeBox.addItem (ve::rack::typeName (listed[i]), i + 2);
        typeBox.setSelectedItemIndex (type == ve::rack::empty ? 0 : listed.indexOf (type) + 1, juce::dontSendNotification);
        edit.setEnabled (ve::rack::isShared (type));
    }
    power.setToggleState (! engine.slotBypassed (slot), juce::dontSendNotification);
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
    power.setBounds (row);
}

namespace
{
// The controls of a shared module in one slot, attached to that slot's rack parameters.
// Owned by a CallOutBox that its SlotStrip deletes when the strip (or the editor) goes away.
class SlotControls : public juce::Component, private juce::Timer
{
public:
    SlotControls (VocalEngineProcessor& p, int slot) : engine (p), slotIndex (slot), type (p.slotType (slot))
    {
        setTitle ("Slot " + juce::String (slot + 1) + " controls");
        for (int c = 0; c < ve::rack::controls; ++c)
        {
            const auto& info = engine.controlInfo (type, c);
            if (! info.valid) continue;
            auto row = std::make_unique<Row>();
            row->name.setText (info.name, juce::dontSendNotification);
            row->name.setColour (juce::Label::textColourId, quietText);
            row->slider.setSliderStyle (juce::Slider::LinearHorizontal);
            row->slider.setTextBoxStyle (juce::Slider::NoTextBox, false, 0, 0);
            describe (row->slider, info.name);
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
    ~SlotControls() override { stopTimer(); }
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
        // The module in the slot changed under us (preset, undo): these rows no longer apply.
        if (engine.slotType (slotIndex) != type)
        {
            stopTimer();
            for (auto& row : rows) { row->slider.setEnabled (false); row->value.setText ({}, juce::dontSendNotification); }
            return;
        }
        for (auto& row : rows)
            row->value.setText (engine.controlInfo (type, row->control).text (engine.effectiveValue (slotIndex, row->control)), juce::dontSendNotification);
    }
    struct Row
    {
        juce::Label name, value;
        ParamSlider slider;
        int control = 0;
        std::unique_ptr<juce::AudioProcessorValueTreeState::SliderAttachment> attachment;
    };
    VocalEngineProcessor& engine;
    const int slotIndex, type;
    std::vector<std::unique_ptr<Row>> rows;
};
} // namespace

void SlotStrip::showControls()
{
    if (! ve::rack::isShared (engine.slotType (slot))) return;
    closeControls();
    calloutContent = std::make_unique<SlotControls> (engine, slot);
    callout = std::make_unique<juce::CallOutBox> (*calloutContent, getScreenBounds(), nullptr);
    callout->setVisible (true);
    callout->enterModalState (true);   // no callback: dismissing only hides it; the strip deletes it
}

// ---- Macro control ------------------------------------------------------------------

MacroControl::MacroControl (VocalEngineProcessor& p, int macroIndex) : engine (p), macro (macroIndex)
{
    knob.setSliderStyle (juce::Slider::RotaryHorizontalVerticalDrag);
    knob.setTextBoxStyle (juce::Slider::NoTextBox, false, 0, 0);
    knob.setRotaryParameters (juce::degreesToRadians (225.0f), juce::degreesToRadians (495.0f), true);
    knob.onDragStart = [this] { engine.captureUndo(); };
    describe (knob, "Macro " + juce::String (macro + 1));
    attachment = std::make_unique<juce::AudioProcessorValueTreeState::SliderAttachment> (engine.apvts, ve::rack::macroId (macro), knob);
    describe (target, "Macro " + juce::String (macro + 1) + " target", "Assign this macro to a slot control");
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
    juce::Component::SafePointer<MacroControl> safe (this);
    menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (target), [safe] (int result)
    {
        if (result == 0 || safe == nullptr) return;
        auto& self = *safe;
        auto& proc = self.engine;
        const VocalEngineProcessor::OneUndoStep step (proc);   // Reverse and Clear change several controls
        const auto low = ve::rack::macroId (self.macro, "low1"), high = ve::rack::macroId (self.macro, "high1");
        if (result == -1) { const float l = proc.value (low); proc.set (low, proc.value (high)); proc.set (high, l); }
        else if (result == -2) { proc.setMappingTarget (self.macro, 0, 0); proc.set (low, 0.0f); proc.set (high, 1.0f); }
        else if (result > 0) proc.setMappingTarget (self.macro, 0, result);
        self.refresh();
    });
}

void MacroControl::resized()
{
    auto r = getLocalBounds();
    target.setBounds (r.removeFromBottom (22));
    knob.setBounds (r);
}
} // namespace ve::ui

// ---------------------------------------------------------------------------------
// Editor
// ---------------------------------------------------------------------------------

VocalEngineEditor::VocalEngineEditor (VocalEngineProcessor& p)
    : AudioProcessorEditor (&p), engine (p), mapPad (p)
{
    using ve::ui::describe;
    const int savedWidth = engine.editorWidth;   // read before anything resizes the editor
    setLookAndFeel (&look);
    setTitle ("Sattari Vocal Engine");
    auto& apvts = engine.apvts;

    title.setText ("VOCAL ENGINE", juce::dontSendNotification);
    title.setFont (juce::FontOptions (15.0f, juce::Font::bold));
    title.setMinimumHorizontalScale (1.0f);
    ve::ui::styleCaption (version, "v0.3", 11.0f);
    addAndMakeVisible (title);
    addAndMakeVisible (version);

    auto caption = [this] (juce::Label& l, const juce::String& t)
    {
        ve::ui::styleCaption (l, t, 11.0f);
        addAndMakeVisible (l);
    };
    caption (presetCaption, "Preset");
    caption (qualityCaption, "Quality");
    caption (keyCaption, "Key");
    caption (scaleCaption, "Scale");
    caption (sceneCaption, "Scene");
    caption (abCaption, "Compare");

    describe (presetButton, "Preset", "Pick a preset. Picking the one that is loaded reloads it, dropping your tweaks.");
    presetButton.setButtonText (engine.presetDisplayName());
    presetButton.onClick = [this] { showPresetMenu(); };
    addAndMakeVisible (presetButton);
    describe (savePresetButton, "Save preset", "Save everything (knobs, modes, details, mixer, Studio pins) as your own preset");
    savePresetButton.onClick = [this] { savePreset(); };
    addAndMakeVisible (savePresetButton);

    auto addChoice = [&] (juce::ComboBox& box, const char* id, const juce::StringArray& items, const juce::String& name, const juce::String& tip)
    {
        box.addItemList (items, 1);
        describe (box, name, tip);
        addAndMakeVisible (box);
        comboAttachments.push_back (std::make_unique<ComboAttachment> (apvts, id, box));
    };
    addChoice (qualityBox, pid::quality, { "Tracking", "Mix" }, "Quality", "Tracking: lowest latency while recording. Mix: higher quality, more latency.");
    addChoice (keyBox, pid::key, keyNames(), "Key", "The key Lock, harmonies and choir follow");
    addChoice (scaleBox, pid::scale, scaleNames(), "Scale", "The scale Lock, harmonies and choir follow");

    describe (undoButton, "Undo", "Undo the last change");
    describe (redoButton, "Redo", "Redo the change you undid");
    undoButton.onClick = [this] { engine.undo(); };
    redoButton.onClick = [this] { engine.redo(); };
    addAndMakeVisible (undoButton);
    addAndMakeVisible (redoButton);

    for (int i = 0; i < 3; ++i)
    {
        auto& b = sceneButtons[(size_t) i];
        b.setButtonText (juce::String (i + 1));
        describe (b, "Scene " + juce::String (i + 1), "Scene " + juce::String (i + 1) + ": switching keeps the scene you leave");
        b.onClick = [this, i] { engine.selectScene (i); refreshHistoryButtons(); };
        addAndMakeVisible (b);
    }
    for (int i = 0; i < 2; ++i)
    {
        auto& b = abButtons[(size_t) i];
        b.setButtonText (i == 0 ? "A" : "B");
        describe (b, i == 0 ? "Compare side A" : "Compare side B", "Compare two versions");
        b.onClick = [this, i] { engine.selectAB (i); refreshHistoryButtons(); };
        addAndMakeVisible (b);
    }
    describe (copyAB, "Copy to other side", "Copy this version to the other A/B side");
    copyAB.onClick = [this] { engine.copyAB(); };
    addAndMakeVisible (copyAB);
    describe (matchButton, "Loudness match", "Loudness-matched A/B and bypass: compare sound, not level");
    matchButton.setClickingTogglesState (true);
    addAndMakeVisible (matchButton);
    buttonAttachments.push_back (std::make_unique<ButtonAttachment> (apvts, pid::abMatch, matchButton));
    refreshHistoryButtons();

    describe (bypassButton, "Bypass", "Bypass the whole plugin (loudness-matched when Match is on)");
    addAndMakeVisible (bypassButton);
    buttonAttachments.push_back (std::make_unique<ButtonAttachment> (apvts, pid::bypass, bypassButton));

    for (auto* b : { &mixerButton, &studioButton, &scopeButton, &assistantButton })
    {
        b->setClickingTogglesState (true);
        addAndMakeVisible (*b);
    }
    describe (mixerButton, "Mixer", "The internal buses: lead, doubles, wide, harmony, choir and the effect returns");
    describe (studioButton, "Studio", "Studio Mode: every processor setting, pins, live analysis and the rack");
    describe (assistantButton, "Assistant", "Quick Actions, Describe Your Sound, Match a Reference, Learn My Voice");
    mixerButton.onClick = [this] { showOverlay (mixerButton.getToggleState() ? 1 : 0); };
    studioButton.onClick = [this] { showOverlay (studioButton.getToggleState() ? 2 : 0); };
    describe (scopeButton, "Scope", "Oscilloscope: the dry input against the output, with pitch, crest factor and level readouts");
    scopeButton.onClick = [this] { showOverlay (scopeButton.getToggleState() ? 3 : 0); };
    assistantButton.onClick = [this] { assistantPanel->setVisible (assistantButton.getToggleState()); resized(); };

    for (int k = 0; k < NumKnobs; ++k)
    {
        auto& knob = knobs[(size_t) k];
        knob.setSliderStyle (juce::Slider::RotaryHorizontalVerticalDrag);
        knob.setTextBoxStyle (juce::Slider::NoTextBox, false, 0, 0);
        knob.setRotaryParameters (juce::degreesToRadians (225.0f), juce::degreesToRadians (495.0f), true);
        describe (knob, knobNames[k], juce::String (knobNames[k]) + ": the outer ring shows where the Performance Map is pushing it");
        addAndMakeVisible (knob);
        sliderAttachments.push_back (std::make_unique<SliderAttachment> (apvts, knobIds[k], knob));
        knob.onDragStart = [this] { engine.captureUndo(); };

        auto& label = knobLabels[(size_t) k];
        label.setText (knobNames[k], juce::dontSendNotification);
        label.setJustificationType (juce::Justification::centred);
        label.setFont (juce::FontOptions (15.0f, juce::Font::bold));
        addAndMakeVisible (label);

        addChoice (modeBoxes[(size_t) k], modeIds[k], modeChoices (k), juce::String (knobNames[k]) + " mode", juce::String ("What ") + knobNames[k] + " does");
        details.push_back (std::make_unique<ve::ui::DetailStrip> (engine, k));
        addAndMakeVisible (*details.back());
    }
    ve::ui::styleCaption (detailsCaption, "Sound shaping: the middle of each slider is the preset's own value", 11.0f);
    detailsButton.setClickingTogglesState (true);
    detailsButton.setToggleState (engine.editorDetails.load() != 0, juce::dontSendNotification);
    describe (detailsButton, "Sound shaping", "Shows or hides the four detail sliders under each knob");
    detailsButton.onClick = [this] { engine.editorDetails = detailsButton.getToggleState() ? 1 : 0; refreshDetailsButton(); resized(); };
    addAndMakeVisible (detailsButton);
    refreshDetailsButton();
    detailsCaption.setJustificationType (juce::Justification::centredLeft);
    addAndMakeVisible (detailsCaption);

    // ---- Lock tuning ----
    ve::ui::styleCaption (lockTuningLabel, "Lock tuning", 12.0f);
    lockTuningLabel.setFont (juce::FontOptions (12.0f, juce::Font::bold));
    for (auto [label, text] : { std::pair { &lockMidiLabel, "MIDI" }, std::pair { &lockTransposeLabel, "Transpose" }, std::pair { &lockReferenceLabel, "A4 tuning" } })
    {
        ve::ui::styleCaption (*label, text, 12.0f);
        label->setJustificationType (juce::Justification::centredRight);
        addAndMakeVisible (*label);
    }
    addAndMakeVisible (lockTuningLabel);
    addChoice (lockMidiBox, pid::lockMidi, { "Off", "Note", "Chord" }, "Lock MIDI",
               "Off: Lock follows the key and scale. Note: the voice locks to the newest MIDI note you hold. Chord: the notes you hold become the scale");
    for (auto [slider, id] : { std::pair { &lockTransposeSlider, pid::lockTranspose }, std::pair { &lockReferenceSlider, pid::lockReference } })
    {
        slider->setSliderStyle (juce::Slider::LinearHorizontal);
        slider->setTextBoxStyle (juce::Slider::TextBoxRight, false, 64, 20);
        addAndMakeVisible (*slider);
        sliderAttachments.push_back (std::make_unique<SliderAttachment> (apvts, id, *slider));
        slider->onDragStart = [this] { engine.captureUndo(); };
    }
    describe (lockTransposeSlider, "Lock transpose", "Moves the corrected voice up or down in semitones, after Lock");
    describe (lockReferenceSlider, "Lock concert pitch", "The tuning of A4 that Lock's notes are anchored to, 415 to 466 Hz");
    lockTransposeSlider.textFromValueFunction = [p = apvts.getParameter (pid::lockTranspose)] (double v) { return p->getText (p->convertTo0to1 ((float) v), 16); };
    lockReferenceSlider.textFromValueFunction = [] (double v) { return juce::String (v, 1) + " Hz"; };
    lockTransposeSlider.updateText();
    lockReferenceSlider.updateText();

    expressionSlider.setSliderStyle (juce::Slider::LinearHorizontal);
    expressionSlider.setTextBoxStyle (juce::Slider::TextBoxRight, false, 48, 20);
    describe (expressionSlider, "Expression", "How much your delivery moves the sound: onsets add punch, held notes open the delay, whispers bring detail forward");
    addAndMakeVisible (expressionSlider);
    sliderAttachments.push_back (std::make_unique<SliderAttachment> (apvts, pid::expression, expressionSlider));
    expressionSlider.onDragStart = [this] { engine.captureUndo(); };

    for (auto* s : { &inGainSlider, &outGainSlider })
    {
        s->setSliderStyle (juce::Slider::LinearVertical);
        s->setTextBoxStyle (juce::Slider::TextBoxBelow, false, 60, 18);
        addAndMakeVisible (*s);
    }
    describe (inGainSlider, "Input gain", "Level into the engine, in dB");
    describe (outGainSlider, "Output gain", "Level out of the engine, in dB");
    sliderAttachments.push_back (std::make_unique<SliderAttachment> (apvts, pid::inGain, inGainSlider));
    sliderAttachments.push_back (std::make_unique<SliderAttachment> (apvts, pid::outGain, outGainSlider));
    ve::ui::showUnit (inGainSlider, *apvts.getParameter (pid::inGain));
    ve::ui::showUnit (outGainSlider, *apvts.getParameter (pid::outGain));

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
    ve::ui::styleCaption (morphHint, "Same as the loaded preset: pick another to morph toward", 10.0f);
    addChildComponent (morphHint);

    addAndMakeVisible (mapPad);
    describe (inMeter, "Input level");
    describe (outMeter, "Output level");
    addAndMakeVisible (inMeter);
    addAndMakeVisible (outMeter);

    // Not a ComboBoxParameterAttachment: that maps menu position to the parameter's range, and the
    // parameter has a fixed 64 slots (so automation never shifts) while the menu lists the
    // factory presets. Item id = preset index + 1 = parameter choice + 1, both ways.
    morphTarget.addItemList (factoryPresetNames(), 1);
    describe (morphTarget, "Morph target", "A second preset to blend toward");
    addAndMakeVisible (morphTarget);
    morphTarget.onChange = [this]
    {
        if (const int id = morphTarget.getSelectedId(); id > 0 && id - 1 != juce::roundToInt (engine.value (pid::morphTarget)))
            engine.set (pid::morphTarget, (float) (id - 1));
        refreshMorphHint();
    };
    syncMorphTarget();
    morphAmount.setSliderStyle (juce::Slider::LinearHorizontal);
    morphAmount.setTextBoxStyle (juce::Slider::TextBoxRight, false, 44, 18);
    describe (morphAmount, "Morph amount", "Blend from the current sound to the morph target");
    addAndMakeVisible (morphAmount);
    sliderAttachments.push_back (std::make_unique<SliderAttachment> (apvts, pid::morphAmount, morphAmount));
    for (int c = 0; c < NumSmartLocks; ++c)
    {
        auto& b = smartLocks[(size_t) c];
        b.setButtonText (smartLockNames[c]);
        describe (b, juce::String ("Smart Lock ") + smartLockNames[c], juce::String ("Keep ") + smartLockNames[c] + " as it is when you load another preset");
        addAndMakeVisible (b);
        buttonAttachments.push_back (std::make_unique<ButtonAttachment> (apvts, smartLockId (c), b));
    }

    // State-load report banner: non-modal, under the header. Shown only when the last session
    // or preset load had to repair or refuse data; loads that went through cleanly say nothing.
    stateReport = [this]
    {
        using Outcome = VocalEngineProcessor::StateLoadReport::Outcome;
        const auto report = engine.getLastStateLoadReport();
        return report.outcome == Outcome::repaired || report.outcome == Outcome::refused ? report.summary : juce::String();
    };
    stateBanner.setColour (juce::Label::backgroundColourId, juce::Colour (0xff5a4313));
    stateBanner.setColour (juce::Label::textColourId, ve::ui::text);
    stateBanner.setFont (juce::FontOptions (12.0f));
    stateBanner.setBorderSize ({ 2, 10, 2, 10 });
    describe (stateBanner, "Load report");
    describe (stateBannerClose, "Dismiss load report");
    stateBannerClose.onClick = [this]
    {
        dismissedReport = stateBanner.getText();
        stateBanner.setVisible (false);
        stateBannerClose.setVisible (false);
    };
    addChildComponent (stateBanner);
    addChildComponent (stateBannerClose);

    // Everything the Mixer and Studio overlays cover: hidden while one is open, so it neither
    // takes keyboard focus nor repaints behind the overlay.
    for (auto& k : knobs) mainScreen.push_back (&k);
    for (auto& l : knobLabels) mainScreen.push_back (&l);
    for (auto& m : modeBoxes) mainScreen.push_back (&m);
    for (auto& d : details) mainScreen.push_back (d.get());
    for (auto* c : std::initializer_list<juce::Component*> { &detailsCaption, &expressionSlider, &inGainSlider, &outGainSlider, &expressionLabel,
                                                             &mapLabel, &inLabel, &outLabel, &mapPad, &inMeter, &outMeter,
                                                             &lockTuningLabel, &lockMidiLabel, &lockTransposeLabel, &lockReferenceLabel,
                                                             &lockMidiBox, &lockTransposeSlider, &lockReferenceSlider, &detailsButton })
        mainScreen.push_back (c);

    mixer = std::make_unique<ve::ui::MixerPanel> (engine);
    studio = std::make_unique<ve::ui::StudioPanel> (engine);
    scope = std::make_unique<ve::ui::ScopePanel> (engine);
    assistantPanel = std::make_unique<ve::ui::AssistantPanel> (engine);
    addChildComponent (*mixer);
    addChildComponent (*studio);
    addChildComponent (*scope);
    addChildComponent (*assistantPanel);

    // Resizable at a fixed aspect ratio; the whole layout scales. Smallest size fits a
    // 1366x768 laptop screen with the host's window chrome.
    setResizable (true, true);
    setResizeLimits (minWidth, minWidth * baseHeight / baseWidth, maxWidth, maxWidth * baseHeight / baseWidth);
    if (auto* c = getConstrainer()) c->setFixedAspectRatio ((double) baseWidth / (double) baseHeight);
    const int width = savedWidth > 0 ? juce::jlimit (minWidth, maxWidth, savedWidth) : baseWidth;
    setSize (width, width * baseHeight / baseWidth);
    constructed = true;
    refreshMorphHint();
    startTimerHz (30);
}

VocalEngineEditor::~VocalEngineEditor()
{
    stopTimer();
    // Close the Save dialog first. JUCE delivers its modal callback later (result 0); the
    // callback holds only a SafePointer to this editor, so it then does nothing.
    if (saveWindow != nullptr) saveWindow->exitModalState (0);
    saveWindow.reset();
    assistantPanel.reset();
    scope.reset();
    studio.reset();
    mixer.reset();
    setLookAndFeel (nullptr);
}

juce::PopupMenu VocalEngineEditor::buildPresetMenu()
{
    juce::PopupMenu menu;
    const auto& presets = factoryPresets();
    const int current = engine.currentPreset.load();
    const auto shownName = engine.presetDisplayName();
    std::map<juce::String, juce::PopupMenu> byCategory;
    juce::StringArray order;
    for (int i = 0; i < (int) presets.size(); ++i)
    {
        const auto cat = presets[(size_t) i].category.isEmpty() ? juce::String ("Factory") : presets[(size_t) i].category;
        if (! order.contains (cat)) order.add (cat);
        byCategory[cat].addItem (i + 1, presets[(size_t) i].name, true, i == current && presets[(size_t) i].name == shownName);
    }
    menu.addSectionHeader ("Factory");
    for (const auto& cat : order) menu.addSubMenu (cat, byCategory[cat]);
    userPresets = VocalEngineProcessor::userPresetFolder().findChildFiles (juce::File::findFiles, false, "*.vepreset");
    userPresets.sort();
    if (! userPresets.isEmpty())
    {
        menu.addSectionHeader ("Your presets");
        for (int i = 0; i < userPresets.size() && i < 500; ++i)
        {
            const auto name = userPresets[i].getFileNameWithoutExtension();
            menu.addItem (1000 + i, name, true, name == shownName);
        }
    }
    return menu;
}

void VocalEngineEditor::showPresetMenu()
{
    juce::Component::SafePointer<VocalEngineEditor> safe (this);
    buildPresetMenu().showMenuAsync (juce::PopupMenu::Options().withTargetComponent (presetButton), [safe] (int id)
    {
        if (safe != nullptr && id > 0) safe->choosePreset (id);
    });
}

void VocalEngineEditor::choosePreset (int id)
{
    if (id <= 0) return;
    if (id < 1000) engine.loadPreset (id - 1);   // records its own undo step; honours Smart Lock
    else
    {
        if (userPresets.isEmpty()) buildPresetMenu();
        if (! juce::isPositiveAndBelow (id - 1000, userPresets.size())) return;
        const auto r = engine.loadUserPreset (userPresets[id - 1000]);
        if (r.failed()) juce::AlertWindow::showMessageBoxAsync (juce::MessageBoxIconType::WarningIcon, "Preset", r.getErrorMessage());
    }
    presetButton.setButtonText (engine.presetDisplayName());
}

void VocalEngineEditor::savePreset()
{
    if (saveWindow != nullptr) { saveWindow->toFront (true); return; }
    saveWindow = std::make_unique<juce::AlertWindow> ("Save preset", "Name your preset. It keeps the knobs, modes, details, mixer and Studio pins.",
                                                      juce::MessageBoxIconType::NoIcon, this);
    saveWindow->addTextEditor ("name", engine.presetDisplayName());
    if (auto* nameEditor = saveWindow->getTextEditor ("name")) nameEditor->setTitle ("Preset name");
    saveWindow->addButton ("Save", 1, juce::KeyPress (juce::KeyPress::returnKey));
    saveWindow->addButton ("Cancel", 0, juce::KeyPress (juce::KeyPress::escapeKey));
    // The callback can run after this editor is gone (closing the plugin window while the
    // dialog is open): it only touches the editor through a SafePointer.
    juce::Component::SafePointer<VocalEngineEditor> safe (this);
    saveWindow->enterModalState (true, juce::ModalCallbackFunction::create ([safe] (int result)
    {
        if (safe == nullptr) return;
        auto& self = *safe;
        if (result == 1 && self.saveWindow != nullptr)
        {
            const auto r = self.engine.saveUserPreset (self.saveWindow->getTextEditorContents ("name"));
            if (r.failed()) juce::AlertWindow::showMessageBoxAsync (juce::MessageBoxIconType::WarningIcon, "Preset", r.getErrorMessage());
            self.presetButton.setButtonText (self.engine.presetDisplayName());
        }
        self.saveWindow.reset();
    }), false);
}

void VocalEngineEditor::showOverlay (int which)
{
    overlay = which;
    mixer->setVisible (which == 1);
    studio->setVisible (which == 2);
    scope->setVisible (which == 3);
    mixerButton.setToggleState (which == 1, juce::dontSendNotification);
    studioButton.setToggleState (which == 2, juce::dontSendNotification);
    scopeButton.setToggleState (which == 3, juce::dontSendNotification);
    resized();
}

void VocalEngineEditor::refreshHistoryButtons()
{
    for (int i = 0; i < 3; ++i) sceneButtons[(size_t) i].setToggleState (engine.selectedScene() == i, juce::dontSendNotification);
    for (int i = 0; i < 2; ++i) abButtons[(size_t) i].setToggleState (engine.selectedAB() == i, juce::dontSendNotification);
}

void VocalEngineEditor::refreshMorphHint()
{
    const bool same = morphTarget.getSelectedItemIndex() == engine.currentPreset.load()
                   && morphTarget.getText() == engine.presetDisplayName();
    if (morphHint.isVisible() != same) morphHint.setVisible (same);
}

void VocalEngineEditor::refreshStateReport()
{
    const auto report = stateReport != nullptr ? stateReport().trim() : juce::String();
    const bool show = report.isNotEmpty() && report != dismissedReport;
    if (show && stateBanner.getText() != report) stateBanner.setText (report, juce::dontSendNotification);
    if (stateBanner.isVisible() != show)
    {
        stateBanner.setVisible (show);
        stateBannerClose.setVisible (show);
        if (show) { stateBanner.toFront (false); stateBannerClose.toFront (false); }
    }
}

juce::String VocalEngineEditor::shownStateReport() const
{
    return stateBanner.isVisible() ? stateBanner.getText() : juce::String();
}

void VocalEngineEditor::syncMorphTarget()
{
    const int index = juce::roundToInt (engine.value (pid::morphTarget));
    const int id = juce::isPositiveAndBelow (index, morphTarget.getNumItems()) ? index + 1 : 0;   // beyond the list: shown blank
    if (morphTarget.getSelectedId() != id) { morphTarget.setSelectedId (id, juce::dontSendNotification); refreshMorphHint(); }
}

// The button says how many detail sliders are away from the preset's value, so a hidden
// change is never a surprise.
void VocalEngineEditor::refreshDetailsButton()
{
    int changed = 0;
    for (int k = 0; k < NumKnobs; ++k)
        for (int d = 0; d < detailsPerKnob; ++d)
            changed += std::abs (engine.apvts.getRawParameterValue (detailId (k, d))->load() - 0.5f) > 0.004f ? 1 : 0;
    const juce::String text = detailsButton.getToggleState() ? juce::String ("Hide sound shaping")
                            : juce::String ("Sound shaping") + (changed > 0 ? " (" + juce::String (changed) + " changed)" : juce::String()) + juce::String::fromUTF8 (" \xe2\x96\xbe");
    if (detailsButton.getButtonText() != text) detailsButton.setButtonText (text);
}

void VocalEngineEditor::timerCallback()
{
    refreshDetailsButton();
    syncMorphTarget();   // follows automation and state loads
    const bool mainVisible = overlay == 0;
    for (int k = 0; k < NumKnobs && mainVisible; ++k)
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
        const auto name = engine.presetDisplayName();
        if (presetButton.getButtonText() != name) presetButton.setButtonText (name);
        refreshHistoryButtons();
        refreshMorphHint();
    }

    if (mainVisible)
    {
        inMeter.setLevel (engine.inPeak.load());
        outMeter.setLevel (engine.outPeak.load());
        if (mapPad.isShowing()) mapPad.repaint();
    }
    undoButton.setEnabled (engine.canUndo());
    redoButton.setEnabled (engine.canRedo());
    if (++ticks % 15 == 0) refreshStateReport();
}

void VocalEngineEditor::paint (juce::Graphics& g)
{
    g.fillAll (ui::background);
    g.addTransform (juce::AffineTransform::scale ((float) getWidth() / (float) baseWidth));
    g.setColour (ui::panel);
    g.fillRect (0, 0, baseWidth, 60);
    g.fillRect (0, baseHeight - 44, baseWidth, 44);
}

void VocalEngineEditor::resized()
{
    // Lay out at the design size, then scale every child to the window: the aspect ratio is
    // fixed, so the layout keeps its proportions at every size.
    layout();
    const float scale = (float) getWidth() / (float) baseWidth;
    for (auto* child : getChildren())
    {
        if (dynamic_cast<juce::TooltipWindow*> (child) != nullptr || dynamic_cast<juce::ResizableCornerComponent*> (child) != nullptr
            || dynamic_cast<juce::ResizableBorderComponent*> (child) != nullptr)
            continue;
        child->setTransform (juce::AffineTransform::scale (scale));
    }
    if (constructed && getWidth() >= minWidth) engine.editorWidth = getWidth();
}

void VocalEngineEditor::layout()
{
    const auto full = juce::Rectangle<int> (0, 0, baseWidth, baseHeight);
    auto area = full;

    // ---- Header: captions above the boxes they name ----
    auto top = area.removeFromTop (60).reduced (12, 6);
    auto column = [&top] (int width, bool fromRight = false) { return fromRight ? top.removeFromRight (width) : top.removeFromLeft (width); };
    auto boxRow = [] (juce::Rectangle<int> c) { return c.removeFromBottom (28); };
    auto captioned = [&] (juce::Label& cap, juce::Component& box, int width, bool fromRight = false)
    {
        auto c = column (width, fromRight);
        cap.setBounds (c.removeFromTop (14));
        box.setBounds (boxRow (c));
    };

    {
        auto t = column (120);
        title.setBounds (t.removeFromTop (26));
        version.setBounds (t.removeFromTop (16));
    }
    top.removeFromLeft (6);
    captioned (presetCaption, presetButton, 140);
    top.removeFromLeft (4);
    savePresetButton.setBounds (boxRow (column (48)));
    top.removeFromLeft (6);
    captioned (qualityCaption, qualityBox, 72);
    top.removeFromLeft (6);
    captioned (keyCaption, keyBox, 56);
    top.removeFromLeft (6);
    captioned (scaleCaption, scaleBox, 100);

    bypassButton.setBounds (boxRow (column (70, true)));
    top.removeFromRight (6);
    assistantButton.setBounds (boxRow (column (72, true)));
    top.removeFromRight (4);
    scopeButton.setBounds (boxRow (column (54, true)));
    top.removeFromRight (4);
    studioButton.setBounds (boxRow (column (56, true)));
    top.removeFromRight (4);
    mixerButton.setBounds (boxRow (column (52, true)));
    top.removeFromRight (8);
    {
        auto c = column (2 * 26 + 2 + 4 + 44 + 4 + 52, true);
        abCaption.setBounds (c.removeFromTop (14));
        auto row = boxRow (c);
        matchButton.setBounds (row.removeFromRight (52));
        row.removeFromRight (4);
        copyAB.setBounds (row.removeFromRight (44));
        row.removeFromRight (4);
        abButtons[1].setBounds (row.removeFromRight (26));
        row.removeFromRight (2);
        abButtons[0].setBounds (row.removeFromRight (26));
    }
    top.removeFromRight (6);
    {
        auto c = column (3 * 26 + 4, true);
        sceneCaption.setBounds (c.removeFromTop (14));
        auto row = boxRow (c);
        for (int i = 2; i >= 0; --i) { sceneButtons[(size_t) i].setBounds (row.removeFromRight (26)); row.removeFromRight (2); }
    }
    top.removeFromRight (6);
    redoButton.setBounds (boxRow (column (46, true)));
    top.removeFromRight (4);
    undoButton.setBounds (boxRow (column (46, true)));

    // ---- Bottom bar: Morph and Smart Lock ----
    auto bottom = area.removeFromBottom (44).reduced (12, 9);
    morphLabel.setBounds (bottom.removeFromLeft (60));
    morphTarget.setBounds (bottom.removeFromLeft (170));
    bottom.removeFromLeft (6);
    morphAmount.setBounds (bottom.removeFromLeft (170));
    bottom.removeFromLeft (6);
    morphHint.setBounds (bottom.removeFromLeft (150).expanded (0, 4));
    bottom.removeFromLeft (12);
    smartLockLabel.setBounds (bottom.removeFromLeft (70));
    {
        // Each tick box as wide as its label needs, the spare width shared out between them.
        const juce::Font font (juce::FontOptions (15.0f));
        std::array<int, NumSmartLocks> widths {};
        int total = 0;
        for (int c = 0; c < NumSmartLocks; ++c)
        {
            widths[(size_t) c] = (int) std::ceil (juce::GlyphArrangement::getStringWidth (font, smartLockNames[c])) + 34;
            total += widths[(size_t) c];
        }
        const int spare = std::max (0, bottom.getWidth() - total) / NumSmartLocks;
        for (int c = 0; c < NumSmartLocks; ++c) smartLocks[(size_t) c].setBounds (bottom.removeFromLeft (widths[(size_t) c] + spare));
    }

    // ---- Load report banner, over the top of the main area ----
    {
        auto banner = area.withHeight (28).reduced (12, 2);
        stateBannerClose.setBounds (banner.removeFromRight (80));
        stateBanner.setBounds (banner.withTrimmedRight (4));
    }

    if (assistantPanel->isVisible()) assistantPanel->setBounds (area.removeFromRight (360));
    mixer->setBounds (area);
    studio->setBounds (area);
    scope->setBounds (area.reduced (8));

    // ---- Main screen (hidden under the Mixer and Studio overlays) ----
    const bool mainVisible = overlay == 0;
    for (auto* c : mainScreen) c->setVisible (mainVisible);

    area.reduce (12, 12);
    auto inCol = area.removeFromLeft (60);
    inLabel.setBounds (inCol.removeFromTop (18));
    inGainSlider.setBounds (inCol.removeFromBottom (150));
    inMeter.setBounds (inCol.reduced (20, 6));

    auto outCol = area.removeFromRight (60);
    outLabel.setBounds (outCol.removeFromTop (18));
    outGainSlider.setBounds (outCol.removeFromBottom (150));
    outMeter.setBounds (outCol.reduced (20, 6));

    const bool showMap = ! assistantPanel->isVisible();
    mapPad.setVisible (showMap && mainVisible);
    mapLabel.setVisible (showMap && mainVisible);

    // Knob columns and the map share one top edge; the pair sits a little above centre.
    const int mapBlock = 20 + 296 + 12 + 26;
    auto knobArea = area.reduced (4, 0);
    if (showMap) knobArea.removeFromRight (320);
    const int kw = knobArea.getWidth() / NumKnobs;
    const int dial = std::min (kw - 8, 150);
    constexpr int detailRow = 34;
    const bool showDetails = detailsButton.getToggleState();
    const int knobBlock = 24 + dial + 10 + 6 + 26 + 8 + 22 + 4 + (showDetails ? detailsPerKnob * detailRow : 0);
    const int blockHeight = showMap ? std::max (knobBlock, mapBlock) : knobBlock + 40;
    const int y0 = area.getY() + std::max (0, (int) ((area.getHeight() - blockHeight) * 0.4f));

    if (showMap)
    {
        auto mapCol = area.withTrimmedLeft (area.getWidth() - 320).reduced (12, 0).withY (y0).withHeight (mapBlock);
        mapLabel.setBounds (mapCol.removeFromTop (20));
        mapPad.setBounds (mapCol.removeFromTop (mapCol.getWidth()));
        mapCol.removeFromTop (12);
        auto exprRow = mapCol.removeFromTop (26);
        expressionLabel.setBounds (exprRow.removeFromLeft (76));
        expressionSlider.setBounds (exprRow);
    }
    else
    {
        auto exprRow = knobArea.withY (y0 + knobBlock + 12).withHeight (26).reduced (60, 0);
        expressionLabel.setBounds (exprRow.removeFromLeft (76));
        expressionSlider.setBounds (exprRow);
    }
    {
        // Lock tuning sits under the knob columns (below Expression when the map is hidden).
        auto row = knobArea.withY (y0 + knobBlock + (showMap ? 14 : 12 + 26 + 10)).withHeight (26).reduced (4, 0);
        lockTuningLabel.setBounds (row.removeFromLeft (82));
        const int w = row.getWidth();
        lockMidiLabel.setBounds (row.removeFromLeft (36));
        row.removeFromLeft (6);
        lockMidiBox.setBounds (row.removeFromLeft (w * 13 / 100));
        lockTransposeLabel.setBounds (row.removeFromLeft (w * 13 / 100));
        row.removeFromLeft (6);
        lockTransposeSlider.setBounds (row.removeFromLeft (w * 27 / 100));
        lockReferenceLabel.setBounds (row.removeFromLeft (w * 15 / 100));
        row.removeFromLeft (6);
        lockReferenceSlider.setBounds (row);
    }

    knobArea = knobArea.withY (y0).withHeight (knobBlock);
    auto captionRow = knobArea.withTrimmedTop (24 + dial + 10 + 6 + 26 + 8).withHeight (22).reduced (4, 0);
    detailsButton.setBounds (captionRow.removeFromRight (showDetails ? 150 : 230));
    detailsCaption.setBounds (captionRow);
    detailsCaption.setVisible (showDetails && mainVisible);
    for (auto& d : details) d->setVisible (showDetails && mainVisible);
    for (int k = 0; k < NumKnobs; ++k)
    {
        auto col = knobArea.removeFromLeft (kw).reduced (4, 0);
        knobLabels[(size_t) k].setBounds (col.removeFromTop (24));
        knobs[(size_t) k].setBounds (col.removeFromTop (dial + 10).withSizeKeepingCentre (dial + 10, dial + 10));
        col.removeFromTop (6);
        modeBoxes[(size_t) k].setBounds (col.removeFromTop (26));
        col.removeFromTop (8 + 22 + 4);
        details[(size_t) k]->setBounds (col.removeFromTop (detailsPerKnob * detailRow));
    }
}
