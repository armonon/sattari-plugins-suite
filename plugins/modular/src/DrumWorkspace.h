#pragma once
// Included after the editor's shared Knob and colour helpers.
class DrumStepButton final : public juce::TextButton
{
public:
    bool active = false, current = false, selected = false, downbeat = false;
    float velocity = .8f, probability = 1;
    void paintButton (juce::Graphics& g, bool over, bool down) override
    {
        const auto r = getLocalBounds().toFloat().reduced (.7f);
        auto colour = active ? accent.withMultipliedBrightness (.48f + .52f * velocity) : juce::Colour (downbeat ? 0xff3a4441 : 0xff29312f);
        if (over) colour = colour.brighter (.13f); if (down) colour = colour.darker (.15f);
        g.setColour (colour); g.fillRoundedRectangle (r, 3);
        g.setColour (selected ? juce::Colour (0xffebc786) : current ? juce::Colours::white : juce::Colour (0xff46504c));
        g.drawRoundedRectangle (r, 3, selected || current ? 1.8f : .7f);
        if (active) { g.setColour (juce::Colours::black.withAlpha (.4f)); g.fillRect (r.getX() + 3, r.getBottom() - 4, (r.getWidth() - 6) * probability, 2.0f); }
    }
};

class DrumWorkspace final : public juce::Component, private juce::Timer
{
public:
    explicit DrumWorkspace (P& processor) : p (processor)
    {
        setWantsKeyboardFocus (true);
        layerBox.setTitle ("Drum layer"); layerBox.onChange = [this] { layer = layerBox.getSelectedId() - 1; rebuild(); };
        addAndMakeVisible (layerBox);
        style.addItemList ({ "Four on Floor", "Boom Bap", "Trap", "Pop", "Breakbeat", "Half-Time" }, 1);
        style.setTitle ("Drum style"); style.onChange = [this] { p.captureUndo(); p.set (P::controlId (P::effectSlots + layer, 6), (float) (style.getSelectedId() - 1) / 5); };
        addAndMakeVisible (style);
        groovePreset.addItemList ({ "House", "Techno Drive", "Boom Bap", "Lo-Fi Swing", "Trap", "Pop", "Breakbeat", "Half-Time" }, 1);
        groovePreset.setTextWhenNothingSelected ("Groove presets"); groovePreset.setTitle ("Groove preset");
        groovePreset.onChange = [this] { if (groovePreset.getSelectedId() > 0) p.loadDrumGroove (layer, groovePreset.getSelectedId() - 1); groovePreset.setSelectedId (0, juce::dontSendNotification); };
        addAndMakeVisible (groovePreset);
        generate.onClick = [this] { p.generateDrums (layer); }; clear.onClick = [this] { p.generateDrums (layer, true); };
        addAndMakeVisible (generate); addAndMakeVisible (clear);
        for (int l = 0; l < 8; ++l)
        {
            pads[(size_t) l].setButtonText (names[l]); pads[(size_t) l].setTitle (juce::String (names[l]) + " pad");
            pads[(size_t) l].onClick = [this, l] { selectedLane = l; p.hitDrum (layer, l); rebuild(); grabKeyboardFocus(); };
            addAndMakeVisible (pads[(size_t) l]);
            for (int s = 0; s < 16; ++s)
            {
                auto& b = cells[(size_t) (l * 16 + s)]; b.setTitle (juce::String (names[l]) + " step " + juce::String (s + 1));
                b.setTooltip ("Click to toggle. Shift-click to select without changing the hit.");
                b.onClick = [this, l, s]
                {
                    selectedLane = l; selectedStep = s;
                    auto cell = p.drumCell (layer, l, s);
                    if (! juce::ModifierKeys::getCurrentModifiers().isShiftDown()) { cell.on = ! cell.on; if (cell.velocity <= 0) cell.velocity = .8f; p.setDrumCell (layer, l, s, cell); }
                    rebuild();
                }; addAndMakeVisible (b);
            }
        }
        load.setButtonText ("Load sound"); load.onClick = [this]
        {
            const int targetLayer = layer, targetLane = selectedLane;
            chooser = std::make_unique<juce::FileChooser> ("Load drum sound", juce::File(), "*.wav;*.aif;*.aiff;*.flac");
            chooser->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
                [safe = juce::Component::SafePointer<DrumWorkspace> (this), targetLayer, targetLane] (const juce::FileChooser& fc)
                {
                    if (! safe || ! fc.getResult().existsAsFile()) return;
                    const auto r = safe->p.loadDrumSample (targetLayer, targetLane, fc.getResult());
                    if (r.failed()) juce::AlertWindow::showMessageBoxAsync (juce::MessageBoxIconType::WarningIcon, "Drum sample", r.getErrorMessage());
                    safe->repaint();
                });
        };
        resetSound.onClick = [this] { p.clearDrumSample (layer, selectedLane); repaint(); };
        addAndMakeVisible (load); addAndMakeVisible (resetSound);
        for (auto* s : { &velocity, &probability }) { s->setRange (0, 1, .01); s->setSliderStyle (juce::Slider::LinearHorizontal); s->setTextBoxStyle (juce::Slider::TextBoxRight, false, 44, 20); addAndMakeVisible (*s); }
        velocity.setTitle ("Step velocity"); probability.setTitle ("Step probability");
        velocity.onValueChange = [this] { auto c = p.drumCell (layer, selectedLane, selectedStep); c.velocity = (float) velocity.getValue(); p.setDrumCell (layer, selectedLane, selectedStep, c); };
        probability.onValueChange = [this] { auto c = p.drumCell (layer, selectedLane, selectedStep); c.probability = (float) probability.getValue(); p.setDrumCell (layer, selectedLane, selectedStep, c); };
        learn.setButtonText ("Learn pad"); learn.onClick = [this] { p.learnDrum (layer, p.drumLearning (layer) >= 0 ? -1 : selectedLane); grabKeyboardFocus(); };
        pattern.setButtonText ("Pattern on"); pattern.onClick = [this] { p.setDrumPatternOn (layer, ! p.drumPatternOn (layer)); };
        chopBreak.setButtonText ("Chop break"); chopBreak.onClick = [this]
        {
            int target = -1; for (int l = 0; l < P::sourceSlots; ++l) if (p.nodeType (P::effectSlots + l) == P::empty) { target = l; break; }
            if (target < 0) { juce::AlertWindow::showMessageBoxAsync (juce::MessageBoxIconType::InfoIcon, "Layers full", "Free an instrument layer below to add a chopped break."); return; }
            chooser = std::make_unique<juce::FileChooser> ("Chop a drum break", juce::File(), "*.wav;*.aif;*.aiff;*.flac");
            chooser->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
                [safe = juce::Component::SafePointer<DrumWorkspace> (this), target] (const juce::FileChooser& fc)
                {
                    if (! safe || ! fc.getResult().existsAsFile()) return;
                    if (safe->p.nodeType (P::effectSlots + target) != P::empty) return;
                    const auto result = safe->p.loadSample (target, fc.getResult());
                    if (result.wasOk()) safe->p.selectModule (P::effectSlots + target, P::chop);
                    else juce::AlertWindow::showMessageBoxAsync (juce::MessageBoxIconType::WarningIcon, "Chop break", result.getErrorMessage());
                });
        };
        addAndMakeVisible (learn); addAndMakeVisible (pattern); addAndMakeVisible (chopBreak);
        refreshLayers(); rebuild(); timerCallback(); startTimerHz (20);
    }
    bool keyPressed (const juce::KeyPress& key) override
    {
        if (key.getKeyCode() == juce::KeyPress::escapeKey) { p.learnDrum (layer, -1); return true; }
        return p.drumKey (layer, (int) juce::CharacterFunctions::toUpperCase (key.getTextCharacter()));
    }
    void refreshLayers()
    {
        juce::String effectSignature; for (int n = 0; n < P::effectSlots; ++n) effectSignature += juce::String (p.nodeType (n)) + ",";
        juce::String signature;
        for (int l = 0; l < P::sourceSlots; ++l) if (p.nodeType (P::effectSlots + l) == P::rhythm) signature += juce::String (l);
        if (signature == layers && effectSignature == effects) return;
        effects = effectSignature;
        layers = signature; layerBox.clear (juce::dontSendNotification);
        for (int l = 0; l < P::sourceSlots; ++l) if (p.nodeType (P::effectSlots + l) == P::rhythm) layerBox.addItem ("Kit / layer " + juce::String (l + 1), l + 1);
        if (p.nodeType (P::effectSlots + layer) != P::rhythm && ! signature.isEmpty()) layer = signature.substring (0, 1).getIntValue();
        layerBox.setSelectedId (layer + 1, juce::dontSendNotification); rebuild();
    }
    void rebuild()
    {
        knobs.clear(); const int node = P::effectSlots + layer;
        auto add = [this] (int n, const char* id, const char* title)
        {
            const int c = p.controlFor (p.nodeType (n), id); if (c < 0) return;
            auto knob = std::make_unique<Knob> (p, P::controlId (n, c), title, p.info (p.nodeType (n), c));
            const auto meta = p.info (p.nodeType (n), c);
            if (! meta.choices.isEmpty()) knob->slider.valueFromTextFunction = [meta] (const juce::String& text) { return (double) meta.range.convertTo0to1 ((float) juce::jmax (0, meta.choices.indexOf (text))); };
            if (meta.toggle) knob->slider.valueFromTextFunction = [] (const juce::String& text) { return text == "On" ? 1.0 : 0.0; };
            if (juce::String (title) == "Tune")
            { knob->slider.textFromValueFunction = [] (double v) { return juce::String ((v - .5) * 24, 1) + " st"; };
              knob->slider.valueFromTextFunction = [] (const juce::String& t) { return t.getDoubleValue() / 24 + .5; }; }
            knob->slider.updateText();
            addAndMakeVisible (*knob); knobs.push_back (std::move (knob));
        };
        for (auto pair : { std::pair { "density", "Density" }, { "swing", "Groove" }, { "humanize", "Humanize" }, { "accent", "Accent" }, { "velocity", "Velocity" }, { "gate", "Gate" }, { "loopOn", "Record loop" }, { "loopBars", "Loop bars" }, { "kitLevel", "Kit level" } }) add (node, pair.first, pair.second);
        grooveCount = (int) knobs.size();
        if (selectedLane < 4)
        {
            const juce::String prefix = juce::StringArray { "kick", "snare", "chat", "ohat" }[selectedLane];
            add (node, (prefix + "Level").toRawUTF8(), "Level"); add (node, (prefix + "Tune").toRawUTF8(), "Tune"); add (node, (prefix + "Decay").toRawUTF8(), "Decay"); add (node, (prefix + "On").toRawUTF8(), "Lane on");
        }
        shapeCount = (int) knobs.size() - grooveCount;
        for (int n = 0; n < P::effectSlots; ++n)
        {
            const int t = p.nodeType (n);
            if (t == P::transient) { add (n, "attack", "Punch"); add (n, "sustain", "Tail"); }
            else if (t == P::bass808) add (n, "blend", "Weight");
            else if (t == P::heat) add (n, "drive", "Heat");
            else if (t == P::pulse) add (n, "depth", "Pump");
        }
        auto room = std::make_unique<Knob> (p, "return", "Space"); addAndMakeVisible (*room); knobs.push_back (std::move (room));
        const auto c = p.drumCell (layer, selectedLane, selectedStep);
        velocity.setValue (c.velocity, juce::dontSendNotification); probability.setValue (c.probability, juce::dontSendNotification);
        resized(); repaint();
    }
    void resized() override
    {
        const int w = getWidth(); layerBox.setBounds (12, 32, 150, 28); style.setBounds (170, 32, 156, 28);
        generate.setBounds (334, 32, 104, 28); clear.setBounds (446, 32, 80, 28);
        pattern.setBounds (534, 32, 96, 28); chopBreak.setBounds (638, 32, 102, 28);
        learn.setBounds (12, 417, 110, 22);
        groovePreset.setBounds (12, 65, 150, 25);
        const int cw = (w - 124) / 16;
        for (int l = 0; l < 8; ++l)
        {
            pads[(size_t) l].setBounds (12, 100 + l * 25, 100, 22);
            for (int s = 0; s < 16; ++s) cells[(size_t) (l * 16 + s)].setBounds (120 + s * cw, 100 + l * 25, cw - 3, 22);
        }
        for (int i = 0; i < grooveCount; ++i) knobs[(size_t) i]->setBounds (10 + i * (w - 20) / grooveCount, 310, (w - 20) / grooveCount - 4, 82);
        load.setBounds (12, 444, 110, 28); resetSound.setBounds (130, 444, 110, 28);
        for (int i = 0; i < shapeCount; ++i) knobs[(size_t) (grooveCount + i)]->setBounds (250 + i * 84, 404, 80, 82);
        velocity.setBounds (12, 521, w / 2 - 22, 24); probability.setBounds (w / 2, 521, w / 2 - 12, 24);
        const int start = grooveCount + shapeCount, count = (int) knobs.size() - start;
        for (int i = 0; i < count; ++i) knobs[(size_t) (start + i)]->setBounds (10 + i * (w - 20) / count, 575, (w - 20) / count - 4, 75);
    }
    void paint (juce::Graphics& g) override
    {
        g.fillAll (juce::Colour (0xff202625));
        label (g, "MAKE A BEAT", { 12, 7, 250, 20 }, 12, accent);
        label (g, "Play pads / A S D F G H J K  |  Shift-click a step to edit", { 174, 67, getWidth() - 186, 22 }, 10, muted);
        label (g, "SHAPE  /  " + juce::String (names[selectedLane]), { 12, 395, 230, 18 }, 12, accent);
        const auto sample = p.drumSampleName (layer, selectedLane);
        label (g, sample.isEmpty() ? "Synthesized drum" : sample, { 12, 485, getWidth() - 24, 20 }, 11, muted);
        label (g, "Step " + juce::String (selectedStep + 1) + " velocity", { 12, 501, 200, 20 }, 10, muted);
        label (g, "Step probability", { getWidth() / 2, 501, 200, 20 }, 10, muted);
        label (g, "FINISH", { 12, 552, 200, 20 }, 12, accent);
    }
private:
    void timerCallback() override
    {
        refreshLayers();
        style.setSelectedId (1 + juce::roundToInt (p.value (P::controlId (P::effectSlots + layer, 6)) * 5), juce::dontSendNotification);
        pattern.setToggleState (p.drumPatternOn (layer), juce::dontSendNotification);
        learn.setButtonText (p.drumLearning (layer) >= 0 ? "Play key / MIDI" : "Learn pad");
        learn.setTooltip ("MIDI " + juce::String (p.drumBinding (layer, selectedLane, false)) + " / key " + juce::String::charToString ((juce::juce_wchar) juce::jmax (0, p.drumBinding (layer, selectedLane, true))));
        const int step = p.drumPatternOn (layer) ? p.drumStep (layer) : -1;
        for (int l = 0; l < 8; ++l) for (int s = 0; s < 16; ++s)
        {
            const auto c = p.drumCell (layer, l, s); auto& b = cells[(size_t) (l * 16 + s)];
            b.active = c.on; b.velocity = c.velocity; b.probability = c.probability; b.current = s == step;
            b.selected = l == selectedLane && s == selectedStep; b.downbeat = s % 4 == 0;
            b.setToggleState (c.on, juce::dontSendNotification); b.repaint();
        }
        const auto c = p.drumCell (layer, selectedLane, selectedStep);
        if (! velocity.isMouseButtonDown()) velocity.setValue (c.velocity, juce::dontSendNotification);
        if (! probability.isMouseButtonDown()) probability.setValue (c.probability, juce::dontSendNotification);
        repaint();
    }
    P& p; int layer = 0, selectedLane = 0, selectedStep = 0, grooveCount = 0, shapeCount = 0;
    juce::String layers, effects;
    static constexpr const char* names[] { "Kick", "Snare", "Closed hat", "Open hat", "Clap", "Tom", "Rim", "Ride" };
    juce::ComboBox layerBox, style, groovePreset;
    juce::TextButton learn, pattern, chopBreak;
    juce::TextButton generate { "Generate" }, clear { "Clear" }, load, resetSound { "Use synth" };
    std::array<juce::TextButton, 8> pads;
    std::array<DrumStepButton, 128> cells;
    juce::Slider velocity, probability;
    std::vector<std::unique_ptr<Knob>> knobs;
    std::unique_ptr<juce::FileChooser> chooser;
};
