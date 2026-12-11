// SPDX-License-Identifier: AGPL-3.0-or-later
#include "EditorPanels.h"

namespace ve::ui
{
void styleCaption (juce::Label& l, const juce::String& t, float size)
{
    l.setText (t, juce::dontSendNotification);
    l.setColour (juce::Label::textColourId, quietText);
    l.setFont (juce::FontOptions (size));
}

juce::String formatSetting (int ep, float v)
{
    const auto& info = epInfo (ep);
    const juce::String unit (info.unit);
    // Whole numbers for wide ranges (ms, Hz, cents), one decimal for dB, two otherwise.
    const juce::String number = info.max > 20.0f ? juce::String (juce::roundToInt (v))
                              : unit == "dB"     ? juce::String (v, 1)
                                                 : juce::String (v, 2);
    if (unit.isEmpty()) return number;
    return number + (unit.startsWith (":") ? unit : " " + unit);
}

namespace
{
void compactRotary (juce::Slider& s)
{
    s.setSliderStyle (juce::Slider::RotaryHorizontalVerticalDrag);
    s.setTextBoxStyle (juce::Slider::NoTextBox, false, 0, 0);
    s.getProperties().set ("compact", true);
    s.setPopupDisplayEnabled (true, true, nullptr);
}

// Overlays are fully opaque: nothing behind them shows through or needs repainting.
void fillPanel (juce::Graphics& g, juce::Rectangle<int> r)
{
    g.setColour (background);
    g.fillRect (r);
    g.setColour (track);
    g.drawRect (r, 1);
}

juce::String detailOffset (double v)
{
    const int offset = juce::roundToInt ((v - 0.5) * 200.0);
    return offset == 0 ? juce::String ("0") : (offset > 0 ? "+" : "") + juce::String (offset);
}
} // namespace

// ---------------------------------------------------------------------------------
// Level 2 details
// ---------------------------------------------------------------------------------

DetailStrip::DetailStrip (VocalEngineProcessor& p, int knob)
{
    setTitle (juce::String (knobNames[knob]) + " sound shaping");
    for (int d = 0; d < detailsPerKnob; ++d)
    {
        auto& l = labels[(size_t) d];
        styleCaption (l, detailNames[knob][d], 11.0f);
        addAndMakeVisible (l);
        l.setJustificationType (juce::Justification::centred);
        l.setMinimumHorizontalScale (0.7f);
        auto& v = values[(size_t) d];
        styleCaption (v, {}, 10.0f);
        v.setJustificationType (juce::Justification::centred);
        addAndMakeVisible (v);
        auto& s = sliders[(size_t) d];
        compactRotary (s);
        s.setPopupDisplayEnabled (false, false, nullptr);   // the offset is shown under the knob
        s.getProperties().set ("bipolar", true);
        s.setRotaryParameters (juce::degreesToRadians (225.0f), juce::degreesToRadians (495.0f), true);
        s.setDoubleClickReturnValue (true, 0.5);
        describe (s, juce::String (knobNames[knob]) + " " + detailNames[knob][d],
                  juce::String (knobNames[knob]) + " > " + detailNames[knob][d] + ": middle is the preset's own value (double-click to return there)");
        s.onDragStart = [&p] { p.captureUndo(); };
        s.onValueChange = [&s, &v] { v.setText (detailOffset (s.getValue()), juce::dontSendNotification); };
        addAndMakeVisible (s);
        attachments.push_back (std::make_unique<SliderAttachment> (p.apvts, detailId (knob, d), s));
        v.setText (detailOffset (s.getValue()), juce::dontSendNotification);
    }
}

void DetailStrip::setLabStyle()
{
    for (auto& l : labels) { l.setColour (juce::Label::textColourId, juce::Colour (0xff1e2326)); l.setFont (juce::FontOptions (11.0f, juce::Font::bold)); }
    for (auto& v : values) v.setColour (juce::Label::textColourId, juce::Colour (0xff2c3336));
}

void DetailStrip::resized()
{
    // A small knob, its name, and its offset from the preset's own value: in a row of four
    // when the strip is wide, two by two otherwise.
    auto r = getLocalBounds();
    const bool row = r.getWidth() > r.getHeight() * 3;
    const int cols = row ? 4 : 2;
    const int cellW = r.getWidth() / cols, cellH = row ? r.getHeight() : r.getHeight() / 2;
    for (int d = 0; d < detailsPerKnob; ++d)
    {
        auto cell = juce::Rectangle<int> (r.getX() + (d % cols) * cellW, r.getY() + (d / cols) * cellH, cellW, cellH);
        values[(size_t) d].setBounds (cell.removeFromBottom (12));
        labels[(size_t) d].setBounds (cell.removeFromBottom (13));
        const int knob = std::min (cell.getWidth(), cell.getHeight());
        sliders[(size_t) d].setBounds (cell.withSizeKeepingCentre (knob, knob));
    }
}

// ---------------------------------------------------------------------------------
// Mixer
// ---------------------------------------------------------------------------------

ChannelStrip::ChannelStrip (VocalEngineProcessor& p, int b) : bus (b)
{
    auto& apvts = p.apvts;
    setTitle (juce::String (busNames[b]) + " bus");
    name.setText (busNames[b], juce::dontSendNotification);
    name.setJustificationType (juce::Justification::centred);
    name.setFont (juce::FontOptions (13.0f, juce::Font::bold));
    addAndMakeVisible (name);

    level.setSliderStyle (juce::Slider::LinearVertical);
    level.setTextBoxStyle (juce::Slider::TextBoxBelow, false, 60, 16);
    describe (level, juce::String (busNames[b]) + " level");
    addAndMakeVisible (level);
    sliders.push_back (std::make_unique<SliderAttachment> (apvts, busId (b, BusLevel), level));
    if (auto* param = apvts.getParameter (busId (b, BusLevel))) showUnit (level, *param);

    struct Knob { juce::Slider* s; juce::Label* l; int prop; const char* caption; };
    const Knob knobs[] = { { &pan, &panL, BusPan, "Pan" }, { &width, &widthL, BusWidth, "Width" },
                           { &lowCut, &lowL, BusLowCut, "Lo cut" }, { &highCut, &highL, BusHighCut, "Hi cut" },
                           { &drive, &driveL, BusDrive, "Drive" }, { &comp, &compL, BusComp, "Comp" },
                           { &rsend, &rsendL, BusReverbSend, "Reverb" }, { &dsend, &dsendL, BusDelaySend, "Delay" },
                           { &asend, &asendL, BusAtmosSend, "Atmos" } };
    for (const auto& k : knobs)
    {
        if (! busHasProp (b, k.prop))
        {
            k.s->setAccessible (false);
            k.l->setAccessible (false);
            continue;
        }
        compactRotary (*k.s);
        describe (*k.s, juce::String (busNames[b]) + " " + (k.prop >= BusReverbSend ? juce::String (k.caption) + " send" : juce::String (k.caption)));
        addAndMakeVisible (*k.s);
        styleCaption (*k.l, k.caption, 10.0f);
        k.l->setJustificationType (juce::Justification::centred);
        addAndMakeVisible (*k.l);
        sliders.push_back (std::make_unique<SliderAttachment> (apvts, busId (b, k.prop), *k.s));
    }
    describe (mute, "Mute " + juce::String (busNames[b]), "Mute this bus");
    describe (solo, "Solo " + juce::String (busNames[b]), "Solo this bus (the effect returns stay fed)");
    for (auto* button : { &mute, &solo })
    {
        button->setClickingTogglesState (true);
        addAndMakeVisible (*button);
    }
    mute.setColour (juce::TextButton::buttonOnColourId, redZone.withAlpha (0.7f));
    solo.setColour (juce::TextButton::buttonOnColourId, juce::Colour (0xffffd166));
    buttons.push_back (std::make_unique<ButtonAttachment> (apvts, busId (b, BusMute), mute));
    buttons.push_back (std::make_unique<ButtonAttachment> (apvts, busId (b, BusSolo), solo));
}

void ChannelStrip::paint (juce::Graphics& g)
{
    g.setColour (panel);
    g.fillRoundedRectangle (getLocalBounds().toFloat(), 6.0f);
    if (! isSourceBus (bus))
    {
        g.setColour (accent.withAlpha (0.08f));
        g.fillRoundedRectangle (getLocalBounds().toFloat(), 6.0f);
    }
}

void ChannelStrip::resized()
{
    auto r = getLocalBounds().reduced (6);
    name.setBounds (r.removeFromTop (20));
    auto buttonsRow = r.removeFromBottom (24);
    mute.setBounds (buttonsRow.removeFromLeft (buttonsRow.getWidth() / 2).reduced (2, 0));
    solo.setBounds (buttonsRow.reduced (2, 0));
    r.removeFromBottom (4);
    level.setBounds (r.removeFromBottom (std::max (120, r.getHeight() - 250)));

    auto grid = [&] (juce::Slider& a, juce::Label& al, juce::Slider& b, juce::Label& bl)
    {
        auto row = r.removeFromTop (58);
        auto left = row.removeFromLeft (row.getWidth() / 2);
        al.setBounds (left.removeFromBottom (14)); a.setBounds (left);
        bl.setBounds (row.removeFromBottom (14)); b.setBounds (row);
    };
    grid (pan, panL, width, widthL);
    grid (lowCut, lowL, highCut, highL);
    grid (drive, driveL, comp, compL);
    if (isSourceBus (bus))
    {
        auto row = r.removeFromTop (58);
        const int w = row.getWidth() / 3;
        for (auto [s, l] : { std::pair<juce::Slider*, juce::Label*> { &rsend, &rsendL }, { &dsend, &dsendL }, { &asend, &asendL } })
        {
            auto cell = row.removeFromLeft (w);
            l->setBounds (cell.removeFromBottom (14));
            s->setBounds (cell);
        }
    }
}

MixerPanel::MixerPanel (VocalEngineProcessor& p)
{
    setOpaque (true);
    setTitle ("Mixer");
    heading.setText ("Mixer", juce::dontSendNotification);
    heading.setFont (juce::FontOptions (16.0f, juce::Font::bold));
    addAndMakeVisible (heading);
    styleCaption (hint, "Every layer and effect runs on its own internal bus. Sends are post-fader; solo keeps the effects returns fed.");
    addAndMakeVisible (hint);
    for (int b = 0; b < NumBuses; ++b)
    {
        strips.push_back (std::make_unique<ChannelStrip> (p, b));
        addAndMakeVisible (*strips.back());
    }
}

void MixerPanel::paint (juce::Graphics& g) { fillPanel (g, getLocalBounds()); }

void MixerPanel::resized()
{
    auto r = getLocalBounds().reduced (12);
    auto head = r.removeFromTop (24);
    heading.setBounds (head.removeFromLeft (90));
    hint.setBounds (head);
    r.removeFromTop (8);
    const int w = r.getWidth() / NumBuses;
    for (auto& s : strips) s->setBounds (r.removeFromLeft (w).reduced (4, 0));
}

// ---------------------------------------------------------------------------------
// Studio > Processors
// ---------------------------------------------------------------------------------

ProcessorsPage::Row::Row (VocalEngineProcessor& p, int e) : engine (p), ep (e)
{
    const auto& info = epInfo (ep);
    setTitle (info.name);
    name.setText (info.name, juce::dontSendNotification);
    name.setFont (juce::FontOptions (12.0f));
    addAndMakeVisible (name);
    styleCaption (live, {}, 11.0f);
    live.setJustificationType (juce::Justification::centredRight);
    addAndMakeVisible (live);
    describe (pin, juce::String ("Pin ") + info.name, "Hold this setting at the slider's value whatever the knobs do");
    addAndMakeVisible (pin);
    value.setSliderStyle (juce::Slider::LinearHorizontal);
    value.setTextBoxStyle (juce::Slider::TextBoxRight, false, 64, 18);
    value.setRange (info.min, info.max, 0.0);
    value.setTextValueSuffix (juce::String (info.unit).isEmpty() ? juce::String() : " " + juce::String (info.unit));
    value.setNumDecimalPlacesToDisplay (info.max > 20.0f ? 0 : 2);
    // The page scrolls: the wheel must scroll it, never move a pinned value by accident.
    value.setScrollWheelEnabled (false);
    describe (value, juce::String (info.name) + " pinned value", "Pin the setting to edit its value");
    addAndMakeVisible (value);
    pin.onClick = [this]
    {
        engine.setPinned (ep, pin.getToggleState() ? (float) value.getValue() : std::numeric_limits<float>::quiet_NaN());
        value.setEnabled (pin.getToggleState());
    };
    // Applied live while dragging (and on every keyboard step), not only on release.
    value.onValueChange = [this] { if (pin.getToggleState()) engine.setPinned (ep, (float) value.getValue()); };
    // A whole drag is one undo step; keyboard steps are coalesced by setPinned itself.
    value.onDragStart = [this] { engine.beginPinEdit (ep); };
    value.onDragEnd = [this] { engine.endPinEdit(); };
}

void ProcessorsPage::Row::resized()
{
    auto r = getLocalBounds();
    name.setBounds (r.removeFromLeft (150));
    live.setBounds (r.removeFromLeft (90));
    r.removeFromLeft (8);
    pin.setBounds (r.removeFromLeft (56));
    value.setBounds (r);
}

void ProcessorsPage::Row::refresh (const ve::Preset& arch, const EngineSettings& settings)
{
    const float pinned = arch.overrides[(size_t) ep];
    const bool isPinned = std::isfinite (pinned);
    pin.setToggleState (isPinned, juce::dontSendNotification);
    value.setEnabled (isPinned);
    if (! value.isMouseButtonDown())
        value.setValue (isPinned ? pinned : settings[(size_t) ep], juce::dontSendNotification);
    const auto now = "now " + formatSetting (ep, settings[(size_t) ep]);
    if (live.getText() != now) live.setText (now, juce::dontSendNotification);
}

ProcessorsPage::ProcessorsPage (VocalEngineProcessor& p) : engine (p)
{
    setTitle ("Processors");
    styleCaption (hint, "Each setting the six knobs drive. Pin one to hold it at a fixed value whatever the knobs, Expression and details do.");
    addAndMakeVisible (hint);
    describe (unpinAll, "Unpin all", "Release every pinned setting back to the knobs");
    unpinAll.onClick = [this]
    {
        auto arch = engine.workingArch();
        for (auto& o : arch.overrides) o = std::numeric_limits<float>::quiet_NaN();
        engine.setWorkingArch (arch);
    };
    addAndMakeVisible (unpinAll);
    for (int k = 0; k < NumKnobs; ++k)
    {
        auto header = std::make_unique<juce::Label>();
        header->setText (knobNames[k], juce::dontSendNotification);
        header->setFont (juce::FontOptions (14.0f, juce::Font::bold));
        header->setColour (juce::Label::textColourId, accent);
        content.addAndMakeVisible (*header);
        headers.push_back (std::move (header));
        for (int ep = 0; ep < numEP; ++ep)
            if (epInfo (ep).knob == k)
            {
                rows.push_back (std::make_unique<Row> (engine, ep));
                content.addAndMakeVisible (*rows.back());
            }
    }
    viewport.setViewedComponent (&content, false);
    viewport.setScrollBarsShown (true, false);
    viewport.setTitle ("Processor settings");
    addAndMakeVisible (viewport);
    refreshRows();
    startTimerHz (8);
}

void ProcessorsPage::resized()
{
    auto r = getLocalBounds().reduced (8);
    auto top = r.removeFromTop (26);
    unpinAll.setBounds (top.removeFromRight (90));
    hint.setBounds (top);
    r.removeFromTop (6);
    viewport.setBounds (r);

    const int w = r.getWidth() - viewport.getScrollBarThickness() - 4;
    const int columnW = w / 2;
    // Two columns: Impact, Motion, Texture, Presence on the left; Layers and Space on the right.
    int y[2] = { 0, 0 };
    size_t rowIndex = 0;
    for (int k = 0; k < NumKnobs; ++k)
    {
        const int col = k < 4 ? 0 : 1;
        headers[(size_t) k]->setBounds (col * columnW, y[col], columnW - 12, 24);
        y[col] += 26;
        for (; rowIndex < rows.size() && epInfo (rows[rowIndex]->ep).knob == k; ++rowIndex)
        {
            rows[rowIndex]->setBounds (col * columnW, y[col], columnW - 12, 24);
            y[col] += 26;
        }
        y[col] += 8;
    }
    content.setSize (w, std::max (y[0], y[1]));
}

void ProcessorsPage::timerCallback()
{
    if (isShowing()) refreshRows();
}

void ProcessorsPage::refreshRows()
{
    const auto arch = engine.workingArch();
    const auto live = engine.liveView.load().settings;
    for (auto& row : rows) row->refresh (arch, live);
}

// ---------------------------------------------------------------------------------
// Studio > Performance
// ---------------------------------------------------------------------------------

PerformancePage::PerformancePage (VocalEngineProcessor& p) : engine (p), pad (p)
{
    setTitle ("Performance");
    addAndMakeVisible (pad);
    styleCaption (locksLabel, "Map lock: keep a knob still while the Performance Map moves");
    addAndMakeVisible (locksLabel);
    for (int k = 0; k < NumKnobs; ++k)
    {
        auto& l = locks[(size_t) k];
        l.setButtonText (knobNames[k]);
        describe (l, juce::String ("Map lock ") + knobNames[k], juce::String ("Keep ") + knobNames[k] + " still while the Performance Map moves");
        addAndMakeVisible (l);
        buttons.push_back (std::make_unique<ButtonAttachment> (p.apvts, mapLockIds[k], l));
    }
    styleCaption (expressionLabel, "Expression");
    addAndMakeVisible (expressionLabel);
    expression.setSliderStyle (juce::Slider::LinearHorizontal);
    expression.setTextBoxStyle (juce::Slider::TextBoxRight, false, 48, 18);
    describe (expression, "Expression", "How much your delivery moves the sound");
    addAndMakeVisible (expression);
    expressionAttachment = std::make_unique<SliderAttachment> (p.apvts, pid::expression, expression);
    startTimerHz (20);
}

void PerformancePage::resized()
{
    auto r = getLocalBounds().reduced (12);
    auto left = r.removeFromLeft (std::min (r.getHeight(), 360));
    pad.setBounds (left.removeFromTop (left.getWidth()));
    r.removeFromLeft (20);
    locksLabel.setBounds (r.removeFromTop (20));
    auto lockRow = r.removeFromTop (26);
    const int lw = lockRow.getWidth() / NumKnobs;
    for (auto& l : locks) l.setBounds (lockRow.removeFromLeft (lw));
    r.removeFromTop (8);
    auto exprRow = r.removeFromTop (26);
    expressionLabel.setBounds (exprRow.removeFromLeft (80));
    expression.setBounds (exprRow);
    r.removeFromTop (12);
    barsArea = r;
}

void PerformancePage::timerCallback()
{
    if (! isShowing()) return;
    view = engine.liveView.load();
    pad.repaint();
    repaint (barsArea);
}

void PerformancePage::paint (juce::Graphics& g)
{
    auto r = barsArea;
    const struct { const char* name; float v; } bars[] = {
        { "Activity", view.activity }, { "Energy (whisper - projected)", view.energy }, { "Delivery (rap - sung)", view.delivery },
        { "Syllable onsets", view.onset }, { "Held note", view.sustain }, { "Whisper", view.whisper },
    };
    g.setFont (juce::FontOptions (12.0f));
    for (const auto& b : bars)
    {
        auto row = r.removeFromTop (24);
        g.setColour (quietText);
        g.drawText (b.name, row.removeFromLeft (200), juce::Justification::centredLeft);
        auto lane = row.reduced (0, 8).toFloat();
        g.setColour (track);
        g.fillRoundedRectangle (lane, 3.0f);
        g.setColour (accent);
        g.fillRoundedRectangle (lane.withWidth (lane.getWidth() * juce::jlimit (0.0f, 1.0f, b.v)), 3.0f);
    }
    r.removeFromTop (10);
    auto noteName = [] (int n) { return n < 0 ? juce::String ("-") : juce::MidiMessage::getMidiNoteName (n, true, true, 4); };
    juce::StringArray harm, choir;
    for (int i = 0; i < 4; ++i) { if (view.harmonyNotes[i] >= 0) harm.add (noteName (view.harmonyNotes[i])); if (view.choirNotes[i] >= 0) choir.add (noteName (view.choirNotes[i])); }
    const juce::String lines[] = {
        "Lead note: " + noteName (view.leadNote),
        "Harmony voices: " + (harm.isEmpty() ? juce::String ("-") : harm.joinIntoString (" ")),
        "Choir voices: " + (choir.isEmpty() ? juce::String ("-") : choir.joinIntoString (" ")),
        "Delay throws fired: " + juce::String (view.throws),
        "Loudness A " + (view.loudA > -90 ? juce::String (view.loudA, 1) : juce::String ("-")) + " / B "
            + (view.loudB > -90 ? juce::String (view.loudB, 1) : juce::String ("-")) + " LUFS, match trim " + juce::String (view.matchTrimDb, 1) + " dB",
    };
    g.setColour (text);
    for (const auto& l : lines) g.drawText (l, r.removeFromTop (22), juce::Justification::centredLeft);
}

// ---------------------------------------------------------------------------------
// Studio > Rack
// ---------------------------------------------------------------------------------

RackPage::RackPage (VocalEngineProcessor& p) : engine (p)
{
    setTitle ("Rack");
    styleCaption (rackLabel, "Rack: the six stages in any order, plus Sattari modules in the free slots");
    styleCaption (macroLabel, "Macros");
    addAndMakeVisible (rackLabel);
    addAndMakeVisible (macroLabel);
    collectionBox.addItemList (ve::rack::collectionNames(), 1);
    collectionBox.setSelectedItemIndex (0, juce::dontSendNotification);
    describe (collectionBox, "Module collection", "Which Sattari modules the slot menus list");
    addAndMakeVisible (collectionBox);
    describe (resetChain, "Reset chain", "Put the six stages back in their default order and empty the free slots");
    resetChain.onClick = [this] { engine.resetChain(); };
    addAndMakeVisible (resetChain);
    for (int s = 0; s < ve::rack::slots; ++s)
    {
        slots.push_back (std::make_unique<SlotStrip> (engine, s));
        addAndMakeVisible (*slots.back());
        slots.back()->refresh (0);
    }
    for (int m = 0; m < ve::rack::macros; ++m)
    {
        macros.push_back (std::make_unique<MacroControl> (engine, m));
        addAndMakeVisible (*macros.back());
        macros.back()->refresh();
    }
    startTimerHz (15);
}

void RackPage::resized()
{
    auto r = getLocalBounds().reduced (12);
    auto head = r.removeFromTop (26);
    resetChain.setBounds (head.removeFromRight (110));
    head.removeFromRight (8);
    collectionBox.setBounds (head.removeFromRight (180));
    rackLabel.setBounds (head);
    r.removeFromTop (8);
    auto slotRow = r.removeFromTop (78);
    const int sw = slotRow.getWidth() / ve::rack::slots;
    for (auto& s : slots) s->setBounds (slotRow.removeFromLeft (sw).reduced (3, 0));
    r.removeFromTop (16);
    macroLabel.setBounds (r.removeFromTop (20));
    auto macroRow = r.removeFromTop (std::min (120, r.getHeight()));
    const int mw = macroRow.getWidth() / ve::rack::macros;
    for (auto& m : macros) m->setBounds (macroRow.removeFromLeft (mw).reduced (8, 0));
}

void RackPage::timerCallback()
{
    if (! isShowing()) return;
    for (auto& s : slots) s->refresh (collectionBox.getSelectedItemIndex());
    if (++ticks % 3 == 0)
    {
        for (auto& m : macros) m->refresh();
        for (auto& s : slots) s->repaint();
    }
}

StudioPanel::StudioPanel (VocalEngineProcessor& p)
{
    setOpaque (true);
    setTitle ("Studio");
    tabs.setTabBarDepth (30);
    tabs.addTab ("Processors", panel, new ProcessorsPage (p), true);
    tabs.addTab ("Performance", panel, new PerformancePage (p), true);
    tabs.addTab ("Rack", panel, new RackPage (p), true);
    for (int i = 0; i < tabs.getNumTabs(); ++i)
        if (auto* tab = tabs.getTabbedButtonBar().getTabButton (i)) tab->setTitle ("Studio " + tabs.getTabNames()[i] + " tab");
    tabs.setOutline (0);
    addAndMakeVisible (tabs);
}

void StudioPanel::paint (juce::Graphics& g) { fillPanel (g, getLocalBounds()); }
void StudioPanel::resized() { tabs.setBounds (getLocalBounds().reduced (6)); }

// ---------------------------------------------------------------------------------
// Assistant
// ---------------------------------------------------------------------------------

void PlanView::show (const assistant::Suggestion& s)
{
    suggestion = s;
    juce::StringArray lines = s.notes;
    if (! s.unknown.isEmpty()) lines.add ("Not understood: " + s.unknown.joinIntoString (", "));
    if (s.plan.empty()) lines.add ("No changes to make.");
    notesText = lines.joinIntoString ("\n");
    layoutWidth = -1;
    ticks.clear();
    for (const auto& e : s.plan)
    {
        auto t = std::make_unique<juce::ToggleButton> (e.label);
        t->setTitle (e.label);
        t->setToggleState (true, juce::dontSendNotification);
        addAndMakeVisible (*t);
        ticks.push_back (std::move (t));
    }
    for (auto* b : { &apply, &compare, &dismiss }) addAndMakeVisible (*b);
    apply.setEnabled (! s.plan.empty());
    compare.setEnabled (! s.plan.empty());
    describe (apply, "Apply changes", "Apply the ticked changes (one undo step)");
    describe (compare, "Apply as B", "Keep your current sound on A and put the ticked changes on B, so you can switch between them. "
                                     "Asks before replacing a different version on the other side.");
    describe (dismiss, "Dismiss suggestion");
    auto selected = [this]
    {
        Plan plan;
        for (size_t i = 0; i < ticks.size(); ++i)
            if (ticks[i]->getToggleState()) plan.push_back (suggestion.plan[i]);
        return plan;
    };
    apply.onClick = [this, selected] { if (onApply) onApply (selected(), false); };
    compare.onClick = [this, selected] { if (onApply) onApply (selected(), true); };
    dismiss.onClick = [this] { clear(); };
    setVisible (true);
    if (onLayoutChanged) onLayoutChanged();
    resized();
    repaint();
}

void PlanView::clear()
{
    suggestion = {};
    notesText.clear();
    layoutWidth = -1;
    ticks.clear();
    setVisible (false);
    if (onLayoutChanged) onLayoutChanged();   // give back the space the plan took
}

const juce::TextLayout& PlanView::notesLayout (int width) const
{
    width = std::max (50, width - 16);
    if (width != layoutWidth)
    {
        juce::AttributedString a;
        a.append (notesText, juce::FontOptions (12.0f), quietText);
        layout.createLayout (a, (float) width);
        layoutWidth = width;
    }
    return layout;
}

int PlanView::idealHeight (int width) const
{
    return 8 + (int) std::ceil (notesLayout (width).getHeight()) + 6 + (int) ticks.size() * 22 + 8 + 26 + 8;
}

void PlanView::paint (juce::Graphics& g)
{
    g.setColour (panel);
    g.fillRoundedRectangle (getLocalBounds().toFloat(), 6.0f);
    g.setColour (accent.withAlpha (0.4f));
    g.drawRoundedRectangle (getLocalBounds().toFloat().reduced (0.5f), 6.0f, 1.0f);
    const auto& l = notesLayout (getWidth());
    l.draw (g, juce::Rectangle<float> (8.0f, 8.0f, (float) getWidth() - 16.0f, l.getHeight()));
}

void PlanView::resized()
{
    const int notesHeight = (int) std::ceil (notesLayout (getWidth()).getHeight());
    auto r = getLocalBounds().reduced (8);
    r.removeFromTop (notesHeight + 6);
    for (auto& t : ticks) t->setBounds (r.removeFromTop (22));
    r.removeFromTop (8);
    auto row = r.removeFromTop (26);
    const int w = row.getWidth() / 3;
    apply.setBounds (row.removeFromLeft (w).reduced (2, 0));
    compare.setBounds (row.removeFromLeft (w).reduced (2, 0));
    dismiss.setBounds (row.reduced (2, 0));
}

BackgroundJob::BackgroundJob (const juce::String& name, std::function<void()> work) : juce::Thread (name), job (std::move (work)) {}
BackgroundJob::~BackgroundJob() { stopThread (5000); }
void BackgroundJob::run() { if (job) job(); }

AssistantPanel::AssistantPanel (VocalEngineProcessor& p) : engine (p)
{
    setOpaque (true);
    setTitle ("Assistant");
    heading.setText ("Assistant", juce::dontSendNotification);
    heading.setFont (juce::FontOptions (16.0f, juce::Font::bold));
    styleCaption (status, "Pick a Quick Action, describe your sound, match a reference or learn your voice.", 12.0f);
    status.setColour (juce::Label::textColourId, accent);
    status.setJustificationType (juce::Justification::topLeft);
    status.setMinimumHorizontalScale (1.0f);
    status.setTitle ("Assistant status");
    addAndMakeVisible (heading);
    addAndMakeVisible (status);

    styleCaption (privacy, "Runs on this computer. Nothing is uploaded. Every change is listed before it is applied; Apply is one undo step.", 11.0f);
    styleCaption (quickLabel, "Quick actions");
    styleCaption (describeLabel, "Describe your sound");
    styleCaption (referenceLabel, "Match a reference track");
    styleCaption (voiceLabel, "Learn my voice");
    styleCaption (tasteLabel, "Learning through listening (A/B)");
    for (auto* c : std::initializer_list<juce::Component*> { &privacy, &quickLabel, &describeLabel, &referenceLabel, &voiceLabel, &tasteLabel })
        content.addAndMakeVisible (*c);

    const auto& actions = assistant::builtInActions();
    for (int i = 0; i < (int) actions.size(); ++i)
    {
        auto b = std::make_unique<juce::TextButton> (actions[(size_t) i].name);
        describe (*b, juce::String ("Quick action: ") + actions[(size_t) i].name, actions[(size_t) i].description);
        b->onClick = [this, i] { present (assistant::quickAction (i, assistant::contextFrom (engine))); };
        content.addAndMakeVisible (*b);
        quick.push_back (std::move (b));
    }

    customBox.setTextWhenNothingSelected ("Your actions");
    describe (customBox, "Your actions", "Quick Actions you saved");
    content.addAndMakeVisible (customBox);
    describe (runCustom, "Run your action");
    runCustom.onClick = [this]
    {
        const int i = customBox.getSelectedItemIndex();
        if (i >= 0) present (custom.run (i, assistant::contextFrom (engine)));
        else showStatus ("Pick one of your actions first.");
    };
    describe (saveCustom, "Save description as action", "Save the description below as your own Quick Action");
    saveCustom.onClick = [this] { saveDescriptionAsAction(); };
    describe (deleteCustom, "Delete your action");
    deleteCustom.onClick = [this]
    {
        const int i = customBox.getSelectedItemIndex();
        if (i < 0) return;
        const auto name = custom.list()[(size_t) i].name;
        const auto r = custom.remove (i);
        showStatus (r.wasOk() ? "Deleted \"" + name + "\"." : r.getErrorMessage());
        refreshCustom();
    };
    for (auto* b : { &runCustom, &saveCustom, &deleteCustom }) content.addAndMakeVisible (*b);
    refreshCustom();

    describeText.setMultiLine (true);
    describeText.setReturnKeyStartsNewLine (false);
    describeText.setInputRestrictions (1000);
    describeText.setTextToShowWhenEmpty ("e.g. warmer, a bit brighter, wide harmonies, delay throws, in A minor", quietText);
    describeText.setColour (juce::TextEditor::backgroundColourId, track);
    describeText.setColour (juce::TextEditor::outlineColourId, track);
    describe (describeText, "Describe your sound", "Words like warmer, brighter, wider, more reverb, harmonies, robotic, in C minor");
    describeText.onReturnKey = [this] { describeButton.triggerClick(); };
    content.addAndMakeVisible (describeText);
    describe (describeButton, "Suggest changes from the description");
    describeButton.onClick = [this] { present (assistant::describe (describeText.getText(), assistant::contextFrom (engine))); };
    content.addAndMakeVisible (describeButton);

    describe (referenceButton, "Match a reference", "Pick a finished track; the Assistant measures it and suggests settings to match");
    referenceButton.onClick = [this] { chooseReference(); };
    content.addAndMakeVisible (referenceButton);

    describe (recordVoice, "Learn my voice", "Sing or rap through the plugin for 10 seconds; the Assistant measures your range, sibilance, dynamics and key");
    recordVoice.onClick = [this] { toggleVoiceCapture(); };
    voiceBox.setTextWhenNothingSelected ("Saved voices");
    describe (voiceBox, "Saved voices");
    voiceName.setTextToShowWhenEmpty ("Voice name", quietText);
    voiceName.setColour (juce::TextEditor::backgroundColourId, track);
    voiceName.setColour (juce::TextEditor::outlineColourId, track);
    describe (voiceName, "Voice name");
    describe (applyVoice, "Use voice", "Save the voice you just recorded (or use the saved one you picked) and suggest settings for it");
    applyVoice.onClick = [this]
    {
        if (hasPendingVoice)
        {
            assistant::VoiceProfile v { voiceName.getText().trim().isEmpty() ? juce::String ("My voice") : voiceName.getText().trim(), pendingVoice };
            const auto r = assistant::saveVoice (v);
            hasPendingVoice = false;
            refreshVoices();
            present (assistant::fromVoice (v, assistant::contextFrom (engine)));
            if (r.failed()) showStatus (r.getErrorMessage());
            return;
        }
        const int i = voiceBox.getSelectedItemIndex();
        if (juce::isPositiveAndBelow (i, (int) voices.size())) present (assistant::fromVoice (voices[(size_t) i], assistant::contextFrom (engine)));
        else showStatus ("Record your voice first, or pick a saved one.");
    };
    for (auto* c : std::initializer_list<juce::Component*> { &recordVoice, &voiceBox, &voiceName, &applyVoice }) content.addAndMakeVisible (*c);
    refreshVoices();

    auto prefer = [this] (int side)
    {
        const auto chosen = engine.comparisonSnapshot (side), other = engine.comparisonSnapshot (1 - side);
        const auto r = taste.recordChoice (chosen, other);
        showStatus (r.wasOk() ? "Noted (" + juce::String (taste.choices()) + " choices). " + taste.summary()[0] : r.getErrorMessage());
    };
    describe (preferA, "I prefer A", "Tell the Assistant you prefer side A of the current comparison");
    describe (preferB, "I prefer B", "Tell the Assistant you prefer side B of the current comparison");
    preferA.onClick = [prefer] { prefer (0); };
    preferB.onClick = [prefer] { prefer (1); };
    describe (leanTaste, "My taste", "Nudge the sound the way your past A/B choices lean");
    leanTaste.onClick = [this] { present (taste.suggest (assistant::contextFrom (engine))); };
    for (auto* b : { &preferA, &preferB, &leanTaste }) content.addAndMakeVisible (*b);

    planView.onApply = [this] (const Plan& plan, bool compare) { applyPlan (plan, compare); };
    planView.onLayoutChanged = [this] { resized(); };
    planView.setTitle ("Suggested changes");
    content.addChildComponent (planView);

    viewport.setViewedComponent (&content, false);
    viewport.setScrollBarsShown (true, false);
    viewport.setTitle ("Assistant tools");
    addAndMakeVisible (viewport);
    startTimerHz (10);
}

AssistantPanel::~AssistantPanel()
{
    stopTimer();
    cancel.store (true);
    // Join the workers: the analysis polls `cancel` between chunks, so this is quick.
    referenceJob.reset();
    voiceJob.reset();
    if (confirmWindow != nullptr) confirmWindow->exitModalState (0);
    confirmWindow.reset();
    chooser.reset();
}

void AssistantPanel::showStatus (const juce::String& s) { status.setText (s, juce::dontSendNotification); }

void AssistantPanel::refreshCustom()
{
    custom.reload();   // other instances may have saved since
    customBox.clear (juce::dontSendNotification);
    int id = 1;
    for (const auto& a : custom.list()) customBox.addItem (a.name, id++);
}

void AssistantPanel::saveDescriptionAsAction()
{
    const auto description = describeText.getText().trim();
    if (description.isEmpty()) { showStatus ("Type a description first, then save it as an action."); return; }
    custom.reload();
    const auto base = description.substring (0, 32).trim();
    auto nameTaken = [this] (const juce::String& n, bool& sameText, const juce::String& wanted)
    {
        for (const auto& a : custom.list())
            if (a.name.equalsIgnoreCase (n)) { sameText = a.text == wanted; return true; }
        return false;
    };
    // Never replace a different action that happens to start with the same words.
    juce::String name = base;
    bool sameText = false;
    for (int n = 2; nameTaken (name, sameText, description.substring (0, 500)); ++n)
    {
        if (sameText) { showStatus ("\"" + name + "\" is already in your actions."); return; }
        name = base + " (" + juce::String (n) + ")";
    }
    assistant::CustomAction a;
    a.name = name;
    a.text = description;
    const auto r = custom.add (a);
    showStatus (r.wasOk() ? "Saved \"" + a.name + "\" to your actions." : r.getErrorMessage());
    refreshCustom();
}

void AssistantPanel::refreshVoices()
{
    voices = assistant::loadVoices();
    voiceBox.clear (juce::dontSendNotification);
    int id = 1;
    for (const auto& v : voices) voiceBox.addItem (v.name + " (" + assistant::voiceType (v.features.medianHz) + ")", id++);
}

void AssistantPanel::present (const assistant::Suggestion& s)
{
    planView.show (s);
    showStatus (s.plan.empty() ? juce::String ("Nothing to change for that. See the notes below.")
                               : juce::String ((int) s.plan.size()) + " change(s) proposed below. Untick any you do not want.");
    resized();
    viewport.setViewPosition (0, std::max (0, planView.getY() - 8));
}

void AssistantPanel::confirm (const juce::String& title, const juce::String& message, const juce::String& okText, std::function<void()> onOk)
{
    if (confirmWindow != nullptr) confirmWindow->exitModalState (0);
    confirmWindow = std::make_unique<juce::AlertWindow> (title, message, juce::MessageBoxIconType::QuestionIcon, this);
    confirmWindow->addButton (okText, 1, juce::KeyPress (juce::KeyPress::returnKey));
    confirmWindow->addButton ("Cancel", 0, juce::KeyPress (juce::KeyPress::escapeKey));
    // The panel owns the window and closes it in its destructor; the callback can still run
    // afterwards (JUCE delivers it later), so it only reaches the panel through a SafePointer.
    juce::Component::SafePointer<AssistantPanel> safe (this);
    auto* window = confirmWindow.get();
    confirmWindow->enterModalState (true, juce::ModalCallbackFunction::create ([safe, window, onOk] (int result)
    {
        if (safe == nullptr || safe->confirmWindow.get() != window) return;
        safe->confirmWindow.reset();
        if (result == 1 && onOk) onOk();
    }), false);
}

void AssistantPanel::applyPlan (const Plan& plan, bool compare)
{
    if (plan.empty()) return;
    if (! compare) { applyNow (plan, false); return; }
    // The current sound goes on A, the changes on B. The side that receives the copy is
    // overwritten: ask first when it holds a different version.
    const int side = engine.selectedAB();
    const auto current = engine.currentSnapshot();
    const auto other = engine.comparisonSnapshot (1 - side);
    if (other.isValid() && ! other.isEquivalentTo (current))
    {
        juce::Component::SafePointer<AssistantPanel> safe (this);
        confirm (side == 0 ? "Replace B?" : "Replace A?",
                 side == 0 ? "B holds a different version. Replace it with the current sound plus these changes?"
                           : "A holds a different version. Replace A with the current sound, and put these changes on B?",
                 side == 0 ? "Replace B" : "Replace A",
                 [safe, plan] { if (safe != nullptr) safe->applyNow (plan, true); });
        return;
    }
    applyNow (plan, true);
}

void AssistantPanel::applyNow (const Plan& plan, bool compare)
{
    const VocalEngineProcessor::OneUndoStep step (engine);   // A/B setup and the plan: one Undo reverts all of it
    if (compare)
    {
        if (engine.selectedAB() == 0)
        {
            engine.setComparison (1, engine.currentSnapshot());
            engine.selectAB (1);
        }
        else engine.setComparison (0, engine.currentSnapshot());
    }
    const auto done = engine.applyPlan (plan);
    juce::String message = "Applied " + juce::String (done.size()) + " change(s)";
    if (compare)
    {
        message << " on B. Your previous sound is on A: switch A/B to compare.";
        if (engine.value (pid::abMatch) < 0.5f) message << " Turn on Match to compare at equal loudness.";
    }
    else message << ". Undo reverts them.";
    showStatus (message);
    planView.clear();
}

void AssistantPanel::chooseReference()
{
    chooser = std::make_unique<juce::FileChooser> ("Choose a reference track", juce::File(), "*.wav;*.aif;*.aiff;*.flac;*.ogg;*.mp3");
    juce::Component::SafePointer<AssistantPanel> safe (this);
    chooser->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles, [safe] (const juce::FileChooser& fc)
    {
        const auto file = fc.getResult();
        if (safe == nullptr || file == juce::File()) return;
        safe->analyseReference (file);
    });
}

bool AssistantPanel::isAnalysing() const
{
    return (referenceJob != nullptr && referenceJob->isThreadRunning()) || (voiceJob != nullptr && voiceJob->isThreadRunning());
}

void AssistantPanel::analyseReference (const juce::File& file)
{
    if (referenceJob != nullptr && referenceJob->isThreadRunning()) { showStatus ("Still analysing the last reference..."); return; }
    referenceJob.reset();
    showStatus ("Analysing " + file.getFileName() + "...");
    referenceButton.setEnabled (false);
    const auto* flag = &cancel;   // outlives the job: the destructor joins it first
    juce::Component::SafePointer<AssistantPanel> safe (this);
    referenceJob = std::make_unique<BackgroundJob> ("Vocal Engine reference analysis", [file, flag, safe]
    {
        assistant::AudioFeatures f;
        const auto r = assistant::analyseFile (file, f, flag);
        if (flag->load()) return;
        juce::MessageManager::callAsync ([safe, r, f, name = file.getFileName()]
        {
            if (safe == nullptr) return;
            safe->referenceButton.setEnabled (true);
            if (r.failed()) { safe->showStatus (r.getErrorMessage()); return; }
            safe->present (assistant::matchReference (f, assistant::contextFrom (safe->engine)));
            safe->showStatus ("Matched to " + name + ". " + safe->statusText());
        });
    });
    referenceJob->startThread (juce::Thread::Priority::low);
}

void AssistantPanel::toggleVoiceCapture()
{
    if (listening)
    {
        finishListening ("Stopped listening.");
        return;
    }
    engine.startVoiceCapture();
    if (! engine.isCapturingVoice())
    {
        showStatus ("The plugin is not running yet. Start playback (or arm and monitor the track) so audio reaches it, then try again.");
        return;
    }
    listening = true;
    discardCapture = false;
    listenStarted = juce::Time::getMillisecondCounter();
    recordVoice.setButtonText ("Cancel");
    showStatus ("Listening... sing or rap for 10 seconds. Press Cancel to stop.");
}

void AssistantPanel::finishListening (const juce::String& message)
{
    listening = false;
    discardCapture = true;   // a capture that still completes is dropped
    recordVoice.setButtonText ("Learn my voice (10 s)");
    showStatus (message);
}

void AssistantPanel::timerCallback()
{
    if (listening)
    {
        const float progress = engine.voiceCaptureProgress();
        if (engine.isCapturingVoice())
        {
            if (progress <= 0.0f && juce::Time::getMillisecondCounter() - listenStarted > 4000)
            {
                finishListening ("No audio is reaching the plugin. Check the track's input and monitoring, then try again.");
                return;
            }
            recordVoice.setButtonText ("Cancel (" + juce::String (juce::roundToInt (progress * 100.0f)) + "%)");
            return;
        }
        listening = false;
        recordVoice.setButtonText ("Learn my voice (10 s)");
    }
    if (analysingVoice) return;
    juce::AudioBuffer<float> capture;
    double rate = 0.0;
    if (! engine.takeVoiceCapture (capture, rate)) return;
    if (discardCapture) { discardCapture = false; return; }
    analysingVoice = true;
    showStatus ("Analysing your voice...");
    voiceJob.reset();
    const auto* flag = &cancel;
    juce::Component::SafePointer<AssistantPanel> safe (this);
    voiceJob = std::make_unique<BackgroundJob> ("Vocal Engine voice analysis", [capture, rate, flag, safe]
    {
        const auto f = assistant::analyse (capture, rate, flag);
        if (flag->load()) return;
        juce::MessageManager::callAsync ([safe, f]
        {
            if (safe == nullptr) return;
            safe->analysingVoice = false;
            if (f.activeSeconds < 2.0f) { safe->showStatus ("Too little voice in those 10 seconds. Try again a little louder."); return; }
            safe->pendingVoice = f;
            safe->hasPendingVoice = true;
            safe->showStatus ("Heard " + juce::String (f.activeSeconds, 1) + " s: " + assistant::voiceType (f.medianHz)
                              + ". Name it and press Use voice to save it.");
        });
    });
    voiceJob->startThread (juce::Thread::Priority::low);
}

void AssistantPanel::paint (juce::Graphics& g) { fillPanel (g, getLocalBounds()); }

void AssistantPanel::resized()
{
    // Heading and status are fixed above the scrolling tools, so a message is always in view.
    auto area = getLocalBounds().reduced (1);
    auto top = area.removeFromTop (70).reduced (10, 6);
    heading.setBounds (top.removeFromTop (22));
    status.setBounds (top);
    viewport.setBounds (area);

    const int w = viewport.getWidth() - viewport.getScrollBarThickness() - 2;
    auto r = juce::Rectangle<int> (0, 0, w, 10000).reduced (10, 4);
    privacy.setBounds (r.removeFromTop (30));
    r.removeFromTop (6);

    quickLabel.setBounds (r.removeFromTop (18));
    const int cols = 2;
    const int bw = r.getWidth() / cols;
    for (size_t i = 0; i < quick.size(); i += cols)
    {
        auto row = r.removeFromTop (26);
        for (size_t j = i; j < std::min (quick.size(), i + cols); ++j) quick[j]->setBounds (row.removeFromLeft (bw).reduced (2, 2));
    }
    auto customRow = r.removeFromTop (28).reduced (0, 2);
    deleteCustom.setBounds (customRow.removeFromRight (54));
    customRow.removeFromRight (4);
    runCustom.setBounds (customRow.removeFromRight (44));
    customRow.removeFromRight (4);
    customBox.setBounds (customRow);
    r.removeFromTop (8);

    describeLabel.setBounds (r.removeFromTop (18));
    describeText.setBounds (r.removeFromTop (54));
    auto describeRow = r.removeFromTop (30).reduced (0, 2);
    describeButton.setBounds (describeRow.removeFromLeft (describeRow.getWidth() / 2).withTrimmedRight (2));
    saveCustom.setBounds (describeRow.withTrimmedLeft (2));
    r.removeFromTop (8);

    referenceLabel.setBounds (r.removeFromTop (18));
    referenceButton.setBounds (r.removeFromTop (28).reduced (0, 2));
    r.removeFromTop (8);

    voiceLabel.setBounds (r.removeFromTop (18));
    recordVoice.setBounds (r.removeFromTop (28).reduced (0, 2));
    auto voiceRow = r.removeFromTop (28).reduced (0, 2);
    voiceBox.setBounds (voiceRow.removeFromLeft (voiceRow.getWidth() / 2).withTrimmedRight (2));
    voiceName.setBounds (voiceRow.withTrimmedLeft (2));
    applyVoice.setBounds (r.removeFromTop (28).reduced (0, 2));
    r.removeFromTop (8);

    tasteLabel.setBounds (r.removeFromTop (18));
    auto tasteRow = r.removeFromTop (28).reduced (0, 2);
    const int tw = tasteRow.getWidth() / 3;
    preferA.setBounds (tasteRow.removeFromLeft (tw).reduced (2, 0));
    preferB.setBounds (tasteRow.removeFromLeft (tw).reduced (2, 0));
    leanTaste.setBounds (tasteRow.reduced (2, 0));

    if (planView.isVisible())
    {
        r.removeFromTop (10);
        planView.setBounds (r.removeFromTop (planView.idealHeight (r.getWidth())));
    }
    content.setSize (w, r.getY() + 12);
}
} // namespace ve::ui
