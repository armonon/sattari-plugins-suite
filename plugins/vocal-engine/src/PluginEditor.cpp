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
} // namespace ve::ui

VocalEngineEditor::VocalEngineEditor (VocalEngineProcessor& p)
    : AudioProcessorEditor (&p), engine (p), mapPad (p)
{
    setLookAndFeel (&look);
    auto& apvts = engine.apvts;

    title.setText ("VOCAL ENGINE  v0.1", juce::dontSendNotification);
    title.setFont (juce::FontOptions (16.0f, juce::Font::bold));
    addAndMakeVisible (title);

    const auto& presets = factoryPresets();
    for (int i = 0; i < (int) presets.size(); ++i)
        presetBox.addItem (presets[(size_t) i].name, i + 1);
    presetBox.onChange = [this]
    {
        const int index = presetBox.getSelectedId() - 1;
        if (index >= 0 && index != engine.currentPreset.load())
        {
            engine.undoManager.beginNewTransaction ("Preset");
            engine.loadPreset (index);
        }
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

    undoButton.onClick = [this] { engine.undoManager.undo(); };
    redoButton.onClick = [this] { engine.undoManager.redo(); };
    addAndMakeVisible (undoButton);
    addAndMakeVisible (redoButton);

    const char* slotNames[] = { "A", "B", "C", "D" };
    for (int i = 0; i < 4; ++i)
    {
        auto& b = snapshotButtons[(size_t) i];
        b.setButtonText (slotNames[i]);
        b.setTooltip ("Click to store, then click to recall. Shift-click to overwrite.");
        b.onClick = [this, i]
        {
            if (juce::ModifierKeys::currentModifiers.isShiftDown() || ! engine.hasSnapshot (i))
                engine.storeSnapshot (i);
            else
                engine.recallSnapshot (i);
            refreshSnapshotButtons();
        };
        addAndMakeVisible (b);
    }
    refreshSnapshotButtons();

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
            engine.undoManager.beginNewTransaction (a.name);
            nudge (a.a, a.da);
            if (a.b != nullptr) nudge (a.b, a.db);
        };
        addAndMakeVisible (*b);
        quickActions.push_back (std::move (b));
    }

    setSize (1100, 580);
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

void VocalEngineEditor::refreshSnapshotButtons()
{
    for (int i = 0; i < 4; ++i)
        snapshotButtons[(size_t) i].setToggleState (engine.hasSnapshot (i), juce::dontSendNotification);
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

    undoButton.setEnabled (engine.undoManager.canUndo());
    redoButton.setEnabled (engine.undoManager.canRedo());
    if (++ticks % 15 == 0 && ! juce::ModifierKeys::currentModifiers.isAnyMouseButtonDown())
        engine.undoManager.beginNewTransaction();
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
    title.setBounds (top.removeFromLeft (170));
    presetBox.setBounds (top.removeFromLeft (220));
    top.removeFromLeft (10);
    qualityBox.setBounds (top.removeFromLeft (100));
    top.removeFromLeft (10);
    keyBox.setBounds (top.removeFromLeft (64));
    top.removeFromLeft (6);
    scaleBox.setBounds (top.removeFromLeft (150));
    bypassButton.setBounds (top.removeFromRight (80));
    top.removeFromRight (10);
    for (int i = 3; i >= 0; --i)
    {
        snapshotButtons[(size_t) i].setBounds (top.removeFromRight (32));
        top.removeFromRight (4);
    }
    top.removeFromRight (10);
    redoButton.setBounds (top.removeFromRight (52));
    top.removeFromRight (4);
    undoButton.setBounds (top.removeFromRight (52));

    auto bottom = area.removeFromBottom (52).reduced (12, 10);
    quickLabel.setBounds (bottom.removeFromLeft (100));
    const int qw = bottom.getWidth() / (int) quickActions.size();
    for (auto& b : quickActions)
        b->setBounds (bottom.removeFromLeft (qw).reduced (3, 0));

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
