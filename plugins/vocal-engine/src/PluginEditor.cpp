// SPDX-License-Identifier: AGPL-3.0-or-later
#include "PluginEditor.h"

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
    juce::String text = "M" + juce::String (macro + 1);
    if (t >= 0)
    {
        const int slot = t / ve::rack::macroControls, control = t % ve::rack::macroControls;
        const auto& info = engine.controlInfo (engine.slotType (slot), control);
        text = juce::String (slot + 1) + " " + (info.valid ? info.name : "Control " + juce::String (control + 1));
        if (engine.value (ve::rack::macroId (macro, "low1")) > engine.value (ve::rack::macroId (macro, "high1"))) text << " (rev)";
    }
    if (target.getButtonText() != text) target.setButtonText (text);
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

    title.setText ("VOCAL ENGINE  v0.2", juce::dontSendNotification);
    title.setFont (juce::FontOptions (16.0f, juce::Font::bold));
    addAndMakeVisible (title);

    const auto& presets = factoryPresets();
    for (int i = 0; i < (int) presets.size(); ++i)
        presetBox.addItem (presets[(size_t) i].name, i + 1);
    presetBox.onChange = [this]
    {
        const int index = presetBox.getSelectedId() - 1;
        if (index >= 0 && index != engine.currentPreset.load())
            engine.loadPreset (index);   // records its own undo step
    };
    presetBox.setSelectedId (engine.currentPreset.load() + 1, juce::dontSendNotification);
    shownPreset = engine.currentPreset.load();
    addAndMakeVisible (presetBox);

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
        b.setClickingTogglesState (false);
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
    refreshHistoryButtons();

    addAndMakeVisible (bypassButton);
    buttonAttachments.push_back (std::make_unique<ButtonAttachment> (apvts, pid::bypass, bypassButton));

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

        auto& lock = mapLocks[(size_t) k];
        lock.setButtonText ("Map lock");
        lock.setTooltip ("Keep this knob fixed when the Performance Map moves");
        addAndMakeVisible (lock);
        buttonAttachments.push_back (std::make_unique<ButtonAttachment> (apvts, mapLockIds[k], lock));
    }

    expressionSlider.setSliderStyle (juce::Slider::LinearHorizontal);
    expressionSlider.setTextBoxStyle (juce::Slider::TextBoxRight, false, 48, 20);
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
        l.setText (t, juce::dontSendNotification);
        l.setColour (juce::Label::textColourId, ui::quietText);
        l.setFont (juce::FontOptions (12.0f));
        addAndMakeVisible (l);
    };
    setupLabel (expressionLabel, "Expression");
    setupLabel (mapLabel, "Performance Map");
    setupLabel (inLabel, "In");
    setupLabel (outLabel, "Out");
    setupLabel (quickLabel, "Quick actions");
    inLabel.setJustificationType (juce::Justification::centred);
    outLabel.setJustificationType (juce::Justification::centred);

    addAndMakeVisible (mapPad);
    addAndMakeVisible (inMeter);
    addAndMakeVisible (outMeter);

    struct Action { const char* name; const char* a; float da; const char* b; float db; };
    const Action actions[] = {
        { "More Punch", knobIds[Impact], 0.1f, nullptr, 0.0f },
        { "Smoother",   knobIds[Impact], -0.1f, nullptr, 0.0f },
        { "Grittier",   knobIds[Texture], 0.1f, nullptr, 0.0f },
        { "Cleaner",    knobIds[Texture], -0.1f, nullptr, 0.0f },
        { "Forward",    knobIds[Presence], 0.1f, nullptr, 0.0f },
        { "Push Back",  knobIds[Presence], -0.1f, knobIds[Space], 0.1f },
        { "Wider",      knobIds[Layers], 0.1f, nullptr, 0.0f },
        { "Drier",      knobIds[Space], -0.1f, nullptr, 0.0f },
    };
    for (const auto& a : actions)
    {
        auto b = std::make_unique<juce::TextButton> (a.name);
        b->onClick = [this, a]
        {
            engine.captureUndo();
            nudge (a.a, a.da);
            if (a.b != nullptr) nudge (a.b, a.db);
        };
        addAndMakeVisible (*b);
        quickActions.push_back (std::move (b));
    }

    setupLabel (rackLabel, "Rack");
    setupLabel (macroLabel, "Macros");
    collectionBox.addItemList (ve::rack::collectionNames(), 1);
    collectionBox.setSelectedItemIndex (0, juce::dontSendNotification);
    collectionBox.setTooltip ("Filter the module lists: Vocal Engine stages, or Modular's Vocal collection");
    addAndMakeVisible (collectionBox);
    resetChainButton.setTooltip ("Put the six Vocal Engine stages back in slots 1-6");
    resetChainButton.onClick = [this] { engine.resetChain(); };
    addAndMakeVisible (resetChainButton);
    for (int s = 0; s < ve::rack::slots; ++s)
    {
        slotStrips.push_back (std::make_unique<ve::ui::SlotStrip> (engine, s));
        addAndMakeVisible (*slotStrips.back());
    }
    for (int m = 0; m < ve::rack::macros; ++m)
    {
        macroControls.push_back (std::make_unique<ve::ui::MacroControl> (engine, m));
        addAndMakeVisible (*macroControls.back());
    }

    setSize (1100, 744);
    // Fill the slot strips and macro buttons now, so the first paint is complete.
    for (auto& strip : slotStrips) strip->refresh (collectionBox.getSelectedItemIndex());
    for (auto& m : macroControls) m->refresh();
    startTimerHz (30);
}

VocalEngineEditor::~VocalEngineEditor()
{
    stopTimer();
    setLookAndFeel (nullptr);
}

void VocalEngineEditor::nudge (const char* paramId, float delta)
{
    if (auto* param = engine.apvts.getParameter (paramId))
    {
        const float current = param->convertFrom0to1 (param->getValue());
        param->beginChangeGesture();
        param->setValueNotifyingHost (param->convertTo0to1 (juce::jlimit (0.0f, 1.0f, current + delta)));
        param->endChangeGesture();
    }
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

    const int preset = engine.currentPreset.load();
    if (preset != shownPreset)
    {
        shownPreset = preset;
        presetBox.setSelectedId (preset + 1, juce::dontSendNotification);
    }

    inMeter.setLevel (engine.inPeak.load());
    outMeter.setLevel (engine.outPeak.load());
    mapPad.repaint();

    undoButton.setEnabled (engine.canUndo());
    redoButton.setEnabled (engine.canRedo());
    const int collection = collectionBox.getSelectedItemIndex();
    for (auto& strip : slotStrips) strip->refresh (collection);
    if (++ticks % 3 == 0)
    {
        for (auto& m : macroControls) m->refresh();
        refreshHistoryButtons();
        for (auto& strip : slotStrips) strip->repaint();
    }
}

void VocalEngineEditor::paint (juce::Graphics& g)
{
    g.fillAll (ui::background);
    g.setColour (ui::panel);
    g.fillRect (getLocalBounds().removeFromTop (52));
    g.fillRect (getLocalBounds().removeFromBottom (52));
}

void VocalEngineEditor::resized()
{
    auto area = getLocalBounds();

    auto top = area.removeFromTop (52).reduced (12, 10);
    title.setBounds (top.removeFromLeft (150));
    presetBox.setBounds (top.removeFromLeft (190));
    top.removeFromLeft (10);
    qualityBox.setBounds (top.removeFromLeft (100));
    top.removeFromLeft (10);
    keyBox.setBounds (top.removeFromLeft (64));
    top.removeFromLeft (6);
    scaleBox.setBounds (top.removeFromLeft (130));
    bypassButton.setBounds (top.removeFromRight (80));
    top.removeFromRight (10);
    copyAB.setBounds (top.removeFromRight (44));
    top.removeFromRight (4);
    for (int i = 1; i >= 0; --i) { abButtons[(size_t) i].setBounds (top.removeFromRight (26)); top.removeFromRight (2); }
    top.removeFromRight (8);
    for (int i = 2; i >= 0; --i) { sceneButtons[(size_t) i].setBounds (top.removeFromRight (26)); top.removeFromRight (2); }
    top.removeFromRight (10);
    redoButton.setBounds (top.removeFromRight (52));
    top.removeFromRight (4);
    undoButton.setBounds (top.removeFromRight (52));

    auto bottom = area.removeFromBottom (52).reduced (12, 10);
    quickLabel.setBounds (bottom.removeFromLeft (100));
    const int qw = bottom.getWidth() / (int) quickActions.size();
    for (auto& b : quickActions)
        b->setBounds (bottom.removeFromLeft (qw).reduced (3, 0));

    // Rack and macro rows above the quick actions.
    auto macroRow = area.removeFromBottom (86).reduced (12, 4);
    macroLabel.setBounds (macroRow.removeFromLeft (100).removeFromTop (20));
    const int mw = macroRow.getWidth() / ve::rack::macros;
    for (auto& m : macroControls) m->setBounds (macroRow.removeFromLeft (mw).reduced (8, 0));
    auto rackRow = area.removeFromBottom (78).reduced (12, 4);
    auto rackHead = rackRow.removeFromLeft (100);
    rackLabel.setBounds (rackHead.removeFromTop (18));
    collectionBox.setBounds (rackHead.removeFromTop (24).reduced (0, 1));
    rackHead.removeFromTop (4);
    resetChainButton.setBounds (rackHead.removeFromTop (24).reduced (0, 1));
    const int sw = rackRow.getWidth() / ve::rack::slots;
    for (auto& strip : slotStrips) strip->setBounds (rackRow.removeFromLeft (sw).reduced (3, 0));

    area.reduce (12, 12);

    auto inCol = area.removeFromLeft (56);
    inLabel.setBounds (inCol.removeFromTop (18));
    inGainSlider.setBounds (inCol.removeFromBottom (150));
    inMeter.setBounds (inCol.reduced (18, 6));

    auto outCol = area.removeFromRight (56);
    outLabel.setBounds (outCol.removeFromTop (18));
    outGainSlider.setBounds (outCol.removeFromBottom (150));
    outMeter.setBounds (outCol.reduced (18, 6));

    auto mapCol = area.removeFromRight (330).reduced (12, 0);
    mapLabel.setBounds (mapCol.removeFromTop (20));
    mapPad.setBounds (mapCol.removeFromTop (mapCol.getWidth()));
    mapCol.removeFromTop (12);
    auto exprRow = mapCol.removeFromTop (26);
    expressionLabel.setBounds (exprRow.removeFromLeft (76));
    expressionSlider.setBounds (exprRow);

    auto knobArea = area.reduced (4, 0);
    const int kw = knobArea.getWidth() / NumKnobs;
    const int blockHeight = 24 + (kw - 8 + 10) + 8 + 26 + 6 + 24;
    knobArea = knobArea.withSizeKeepingCentre (knobArea.getWidth(), blockHeight).translated (0, -20);
    for (int k = 0; k < NumKnobs; ++k)
    {
        auto col = knobArea.removeFromLeft (kw).reduced (4, 0);
        knobLabels[(size_t) k].setBounds (col.removeFromTop (24));
        knobs[(size_t) k].setBounds (col.removeFromTop (col.getWidth() + 10));
        col.removeFromTop (8);
        modeBoxes[(size_t) k].setBounds (col.removeFromTop (26));
        col.removeFromTop (6);
        mapLocks[(size_t) k].setBounds (col.removeFromTop (24));
    }
}
