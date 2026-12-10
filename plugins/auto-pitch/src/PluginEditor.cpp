#include "PluginEditor.h"
#include <sattari_audio_core/SattariMidiLearn.h>
#include <utility>

namespace
{
const juce::StringArray& scaleNames = tuning::scaleNames();

// A name for screen readers; captions are separate labels and cannot supply it.
void name (juce::Component& c, const juce::String& title) { c.setTitle (title); }

void fineLabel (juce::Label& l, const juce::String& text)
{
    l.setText (text, juce::dontSendNotification);
    l.setFont (strings::font (14.5f));
    l.setColour (juce::Label::textColourId, strings::text);
    l.setJustificationType (juce::Justification::centredLeft);
    l.setBorderSize ({ 0, 0, 0, 0 });
    l.setInterceptsMouseClicks (false, false);
}

// Place a "fine" slider and lay its caption over the slider's own caption strip.
void placeFine (juce::Slider& s, juce::Label& caption, juce::Rectangle<int> r)
{
    s.setBounds (r);
    caption.setBounds (r.withHeight (strings::captionStrip).withTrimmedRight (strings::valueWidth + 2));
}

void placeMini (juce::Slider& s, juce::Label& caption, juce::Rectangle<int> r)
{
    caption.setBounds (r.removeFromBottom (15));
    s.setBounds (r);
}
}

// ============================================================================
// KeyButton — one tactile control for the whole key story
// ============================================================================
juce::String KeyButton::keyText() const
{
    return juce::String (tuning::noteNames[(size_t) juce::jlimit (0, 11, rootIdx)])
         + " " + scaleNames[juce::jlimit (0, scaleNames.size() - 1, scaleIndex)].toLowerCase();
}

juce::String KeyButton::statusText() const
{
    if (noSongKey && mode != Mode::Map)
        return mode == Mode::Auto ? "No song key yet - auto-detecting" : "No song key yet - using yours";
    switch (mode)
    {
        case Mode::Auto:   return listening ? "Listening - all notes allowed for now"
                                : trusted ? "Detected from this track" : "Not detected yet - using yours";
        case Mode::Follow: return "Following the song key";
        case Mode::Map:    return "Following the key map";
        case Mode::Manual: break;
    }
    return "Set by hand";
}

void KeyButton::describe()
{
    setTitle ("Key: " + (listening ? juce::String ("not detected yet") : keyText()));
    setDescription (statusText() + ". Opens the key menu.");
}

void KeyButton::paintButton (juce::Graphics& g, bool over, bool down)
{
    const auto all = getLocalBounds().toFloat();
    strings::menuBox (g, all.reduced (1.0f), { false, isEnabled(), over, down });
    strings::chevron (g, all.getRight() - 16.0f, 16.0f, over ? strings::text : strings::quiet);

    auto inner = all.reduced (12.0f, 0.0f).withTrimmedTop (6.0f).withTrimmedBottom (6.0f);
    g.setColour (strings::quiet);
    g.setFont (strings::caps (12.5f));
    g.drawText ("KEY", inner.removeFromTop (18.0f), juce::Justification::centredLeft, false);
    auto status = inner.removeFromBottom (20.0f);
    if (mode != Mode::Manual)
    {
        strings::peg (g, status.getX() + 4.0f, status.getCentreY(), trusted && ! listening ? strings::accent : strings::quiet, 3.4f);
        status.removeFromLeft (15.0f);
    }
    g.setColour (strings::quiet);
    g.setFont (strings::font (14.0f));
    g.drawFittedText (statusText(), status.toNearestInt(), juce::Justification::centredLeft, 1, 0.8f);
    g.setColour (strings::text);
    g.setFont (strings::font (38.0f, strings::Weight::light));
    g.drawFittedText (listening ? juce::String ("Any key") : keyText(), inner.expanded (0.0f, 4.0f).toNearestInt(), juce::Justification::centredLeft, 1, 0.6f);
}

void KeyButton::clicked()
{
    juce::PopupMenu menu;
    menu.addItem (1, "Link AutoKey  (auto-detect from this track)", true, mode == Mode::Auto);
    menu.addItem (2, "Follow Song Key  (from Sattari Key on master)", true, mode == Mode::Follow);
    menu.addSeparator();

    juce::PopupMenu manual;
    for (int root = 0; root < 12; ++root)
    {
        juce::PopupMenu sub;
        for (int scale = 0; scale < scaleNames.size(); ++scale)
            sub.addItem (100 + root * 20 + scale, scaleNames[scale], true,
                         mode == Mode::Manual && rootIdx == root && scaleIndex == scale);
        manual.addSubMenu (tuning::noteNames[(size_t) root], sub);
    }
    menu.addSubMenu ("Set key manually", manual);

    menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (this),
        [safe = juce::Component::SafePointer<KeyButton> (this)] (int id)
        {
            if (safe == nullptr) return;
            if (id == 1)       { if (safe->onLinkAuto)   safe->onLinkAuto(); }
            else if (id == 2)  { if (safe->onLinkFollow) safe->onLinkFollow(); }
            else if (id >= 100){ const int root = (id - 100) / 20, sc = (id - 100) % 20;
                                 if (safe->onManualKey) safe->onManualKey (root, sc); }
        });
}

// ============================================================================
// PitchEditTimeline
// ============================================================================
void PitchEditTimeline::setData (std::vector<Entry> newEntries, double newPlayhead)
{
    const auto looksAlike = [] (const Entry& a, const Entry& b)
    {
        return a.id == b.id && a.sourceMidi == b.sourceMidi && a.targetMidi == b.targetMidi && a.enabled == b.enabled
            && a.startSec == b.startSec && a.endSec == b.endSec && a.timeOffsetSec == b.timeOffsetSec;
    };
    bool changed = ! std::equal (entries.begin(), entries.end(), newEntries.begin(), newEntries.end(), looksAlike);
    const double oldPlayhead = playheadSec, oldStart = viewStartSec, oldLength = viewDurationSec;
    const int oldSelected = selected;
    entries = std::move (newEntries);
    playheadSec = juce::jmax (0.0, newPlayhead);
    timelineDurationSec = 10.0;
    for (const auto& entry : entries)
        timelineDurationSec = juce::jmax (timelineDurationSec, entry.endSec + entry.timeOffsetSec + 1.0);
    selected = -1;
    for (int i = 0; i < (int) entries.size(); ++i)
        if (entries[(size_t) i].id == selectedEntryId) { selected = i; break; }
    if (selected < 0) selectedEntryId = 0;
    if (fitToContent)
    {
        viewStartSec = 0.0;
        viewDurationSec = timelineDurationSec;
    }
    viewDurationSec = juce::jlimit (0.25, timelineDurationSec, viewDurationSec);
    viewStartSec = juce::jlimit (0.0, juce::jmax (0.0, timelineDurationSec - viewDurationSec), viewStartSec);
    changed = changed || selected != oldSelected || viewStartSec != oldStart || viewDurationSec != oldLength;
    if (changed) repaint();
    else if (playheadSec != oldPlayhead)        // only the line moved: redraw where it was and where it is
        for (const double at : { oldPlayhead, playheadSec })
            repaint (juce::Rectangle<float> (playheadX (at) - 4.0f, 0.0f, 8.0f, (float) getHeight()).getSmallestIntegerContainer());
}

float PitchEditTimeline::playheadX (double seconds) const
{
    const auto plot = getLocalBounds().toFloat().reduced (44.0f, 20.0f);
    return juce::jmap ((float) seconds, (float) viewStartSec, (float) (viewStartSec + viewDurationSec), plot.getX(), plot.getRight());
}

void PitchEditTimeline::setHarmonyOverlays (std::vector<HarmonyOverlay> newOverlays)
{
    const auto looksAlike = [] (const HarmonyOverlay& a, const HarmonyOverlay& b)
    {
        return a.sourceId == b.sourceId && a.voice == b.voice && a.midi == b.midi && a.startSec == b.startSec
            && a.endSec == b.endSec && a.muted == b.muted && a.overridden == b.overridden;
    };
    const bool changed = ! std::equal (harmonyOverlays.begin(), harmonyOverlays.end(), newOverlays.begin(), newOverlays.end(), looksAlike);
    harmonyOverlays = std::move (newOverlays);
    for (const auto& voice : harmonyOverlays)
        timelineDurationSec = juce::jmax (timelineDurationSec, voice.endSec + 1.0);
    if (changed) repaint();
}

void PitchEditTimeline::zoomIn()
{
    fitToContent = false;
    const double centre = viewStartSec + 0.5 * viewDurationSec;
    viewDurationSec = juce::jmax (0.25, viewDurationSec * 0.65);
    viewStartSec = juce::jlimit (0.0, juce::jmax (0.0, timelineDurationSec - viewDurationSec), centre - 0.5 * viewDurationSec);
    repaint();
}

void PitchEditTimeline::zoomOut()
{
    fitToContent = false;
    const double centre = viewStartSec + 0.5 * viewDurationSec;
    viewDurationSec = juce::jmin (timelineDurationSec, viewDurationSec / 0.65);
    viewStartSec = juce::jlimit (0.0, juce::jmax (0.0, timelineDurationSec - viewDurationSec), centre - 0.5 * viewDurationSec);
    repaint();
}

void PitchEditTimeline::fitAll()
{
    fitToContent = true;
    viewStartSec = 0.0;
    viewDurationSec = timelineDurationSec;
    repaint();
}

int PitchEditTimeline::minMidi() const
{
    int result = 60;
    if (! entries.empty() || ! harmonyOverlays.empty())
    {
        result = 127;
        for (const auto& e : entries) result = juce::jmin (result, e.sourceMidi, e.targetMidi);
        for (const auto& voice : harmonyOverlays) result = juce::jmin (result, voice.midi);
    }
    return juce::jlimit (0, 120, result - 2);
}

int PitchEditTimeline::maxMidi() const
{
    int result = 72;
    if (! entries.empty() || ! harmonyOverlays.empty())
    {
        result = 0;
        for (const auto& e : entries) result = juce::jmax (result, e.sourceMidi, e.targetMidi);
        for (const auto& voice : harmonyOverlays) result = juce::jmax (result, voice.midi);
    }
    return juce::jlimit (7, 127, result + 2);
}

juce::Rectangle<float> PitchEditTimeline::entryRect (int index) const
{
    if (index < 0 || index >= (int) entries.size()) return {};
    const auto plot = getLocalBounds().toFloat().reduced (44.0f, 20.0f);
    const int lo = minMidi(), hi = maxMidi();
    const auto& e = entries[(size_t) index];
    const double visualStart = e.startSec + e.timeOffsetSec;
    const double visualEnd = e.endSec + e.timeOffsetSec;
    const float x0 = juce::jmap ((float) visualStart, (float) viewStartSec, (float) (viewStartSec + viewDurationSec), plot.getX(), plot.getRight());
    const float x1 = juce::jmap ((float) visualEnd,   (float) viewStartSec, (float) (viewStartSec + viewDurationSec), plot.getX(), plot.getRight());
    const float row = plot.getHeight() / (float) juce::jmax (1, hi - lo + 1);
    const float y = plot.getBottom() - ((float) (e.targetMidi - lo) + 1.0f) * row;
    return { x0, y, juce::jmax (5.0f, x1 - x0), juce::jmax (5.0f, row - 1.0f) };
}

juce::Rectangle<float> PitchEditTimeline::harmonyRect (const HarmonyOverlay& voice) const
{
    const auto plot = getLocalBounds().toFloat().reduced (44.0f, 20.0f);
    const float x0 = juce::jmap ((float) voice.startSec, (float) viewStartSec,
        (float) (viewStartSec + viewDurationSec), plot.getX(), plot.getRight());
    const float x1 = juce::jmap ((float) voice.endSec, (float) viewStartSec,
        (float) (viewStartSec + viewDurationSec), plot.getX(), plot.getRight());
    const float row = plot.getHeight() / (float) juce::jmax (1, maxMidi() - minMidi() + 1);
    const float y = plot.getBottom() - ((float) (voice.midi - minMidi()) + 1.0f) * row;
    return { x0, y, juce::jmax (5.0f, x1 - x0), juce::jmax (4.0f, row - 2.0f) };
}

int PitchEditTimeline::hitEntry (juce::Point<float> point) const
{
    for (int i = (int) entries.size() - 1; i >= 0; --i)
        if (entryRect (i).expanded (2.0f).contains (point)) return i;
    return -1;
}

void PitchEditTimeline::paint (juce::Graphics& g)
{
    const auto plot = getLocalBounds().toFloat().reduced (44.0f, 20.0f);
    const int lo = minMidi(), hi = maxMidi();
    lanes.paint (g, getLocalBounds(), juce::String (lo) + "/" + juce::String (hi), [&] (juce::Graphics& ig)
    {
        const float row = plot.getHeight() / (float) juce::jmax (1, hi - lo + 1);
        ig.setColour (strings::plot);
        ig.fillAll();
        for (int midi = lo; midi <= hi; ++midi)
        {
            const float y = plot.getBottom() - ((float) (midi - lo) + 0.5f) * row;
            const bool cLine = midi % 12 == 0;
            strings::rule (ig, plot.getX(), plot.getRight(), y, cLine ? strings::line : strings::faint, cLine ? 1.4f : 1.0f);
            strings::peg (ig, plot.getX(), strings::crisp (y), cLine ? strings::quiet : strings::faint, cLine ? 3.0f : 2.0f);
            if (cLine || row >= 15.0f)
            {
                ig.setColour (cLine ? strings::text : strings::quiet);
                ig.setFont (strings::font (13.0f, cLine ? strings::Weight::medium : strings::Weight::book));
                ig.drawText (tuning::noteName (midi), juce::Rectangle<float> (0.0f, y - 9.0f, 34.0f, 18.0f), juce::Justification::centredRight, false);
            }
        }
    });

    // H1-H4 targets are editable; their timing still belongs to the source note.
    const std::array<juce::Colour, 4> voiceColours {
        juce::Colour (0xff7db8ff), juce::Colour (0xffd9a3ff),
        juce::Colour (0xff7be38a), juce::Colour (0xffffb454)
    };
    for (const auto& voice : harmonyOverlays)
    {
        const auto r = harmonyRect (voice);
        const auto colour = voiceColours[(size_t) juce::jlimit (0, 3, voice.voice)];
        const auto shape = strings::span (r);
        g.setColour (strings::plot);
        g.fillPath (shape);
        g.setColour (colour.withAlpha (voice.muted ? 0.05f : voice.overridden ? 0.42f : 0.18f));
        g.fillPath (shape);
        g.setColour (colour.withAlpha (voice.muted ? 0.6f : 1.0f));
        g.strokePath (shape, juce::PathStrokeType (1.3f));
        strings::spanBars (g, r, colour, 2.4f);
        if (r.getWidth() > 44.0f)
        {
            g.setFont (strings::font (12.0f, strings::Weight::medium));
            g.setColour (strings::text);
            g.drawText ("H" + juce::String (voice.voice + 1) + (voice.muted ? " M" : voice.overridden ? " *" : ""), r.expanded (0.0f, 6.0f),
                        juce::Justification::centred, false);
        }
    }
    for (int i = 0; i < (int) entries.size(); ++i)
    {
        const auto& e = entries[(size_t) i];
        const auto r = entryRect (i);
        const auto colour = e.enabled ? strings::accent : strings::quiet;
        strings::drawSpan (g, r, colour, strings::body.interpolatedWith (colour, e.enabled ? 0.18f : 0.05f), i == selected);
        if (r.getWidth() > 30.0f)
        {
            g.setColour (strings::text);
            g.setFont (strings::font (13.0f, strings::Weight::medium));
            g.drawText (tuning::noteNames[(size_t) tuning::pitchClass (e.targetMidi)], r.expanded (0.0f, 6.0f), juce::Justification::centred, false);
        }
    }

    if (playheadSec >= viewStartSec && playheadSec <= viewStartSec + viewDurationSec)
    {
        g.setColour (strings::bead);
        g.fillRect (juce::Rectangle<float> (strings::crisp (playheadX (playheadSec)) - 0.7f, plot.getY(), 1.4f, plot.getHeight()));
    }

    if (entries.empty())
    {
        const auto box = juce::Rectangle<float> (330.0f, 44.0f).withCentre (plot.getCentre());
        g.setColour (strings::body);
        g.fillRect (box);
        strings::rule (g, box.getX() + 8.0f, box.getRight() - 8.0f, box.getBottom() - 6.0f, strings::line);
        g.setColour (strings::text);
        g.setFont (strings::font (16.0f));
        g.drawText ("Arm Capture notes and play the vocal", box.withTrimmedBottom (8.0f), juce::Justification::centred, false);
    }
}

void PitchEditTimeline::mouseDown (const juce::MouseEvent& e)
{
    selectedHarmony = -1;
    harmonySourceId = 0;
    dragRowHeight = getLocalBounds().toFloat().reduced (44.0f, 20.0f).getHeight()
                 / (float) juce::jmax (1, maxMidi() - minMidi() + 1);
    // Alt selects a harmony even where its rectangle overlaps the lead.
    if (hitEntry (e.position) < 0 || e.mods.isAltDown())
        for (auto it = harmonyOverlays.rbegin(); it != harmonyOverlays.rend(); ++it)
            if (harmonyRect (*it).contains (e.position))
            {
                selected = -1;
                selectedEntryId = 0;
                selectedHarmony = it->voice;
                harmonySourceId = it->sourceId;
                dragStartTarget = it->midi;
                harmonyDragTarget = it->midi;
                dragStartY = e.position.y;
                if (onSelectionChanged) onSelectionChanged (0);
                if (e.mods.isPopupMenu() || e.mods.isShiftDown())
                {
                    if (onHarmonyChanged) onHarmonyChanged (harmonySourceId, selectedHarmony,
                        e.mods.isPopupMenu() || it->muted ? -1 : -2);
                }
                repaint();
                return;
            }
    selected = hitEntry (e.position);
    selectedEntryId = selected >= 0 ? entries[(size_t) selected].id : 0;
    if (onSelectionChanged) onSelectionChanged (selectedEntryId);
    if (selected < 0) { repaint(); return; }
    dragStartY = e.position.y;
    dragStartTarget = entries[(size_t) selected].targetMidi;
    if (e.mods.isPopupMenu())
    {
        const bool next = ! entries[(size_t) selected].enabled;
        entries[(size_t) selected].enabled = next;
        if (onEntryChanged) onEntryChanged (entries[(size_t) selected]);
    }
    repaint();
}

// Opening a gesture records an undo step and clears Redo, so it waits for the
// first real change: choosing a note is not an edit.
void PitchEditTimeline::openGesture()
{
    if (std::exchange (gestureOpen, true)) return;
    if (onGestureBegin) onGestureBegin();
}

void PitchEditTimeline::mouseDrag (const juce::MouseEvent& e)
{
    if (selectedHarmony >= 0)
    {
        if (e.mods.isPopupMenu() || e.mods.isShiftDown()) return;
        const int delta = juce::roundToInt ((dragStartY - e.position.y) / juce::jmax (1.0f, dragRowHeight));
        const int target = juce::jlimit (0, 127, dragStartTarget + delta);
        if (target == harmonyDragTarget) return;
        harmonyDragTarget = target;
        openGesture();
        if (onHarmonyChanged) onHarmonyChanged (harmonySourceId, selectedHarmony, target);
        return;
    }
    if (selected < 0 || selected >= (int) entries.size()) return;
    const auto plot = getLocalBounds().toFloat().reduced (44.0f, 20.0f);
    const float row = plot.getHeight() / (float) juce::jmax (1, maxMidi() - minMidi() + 1);
    const int delta = juce::roundToInt ((dragStartY - e.position.y) / juce::jmax (1.0f, row));
    const int target = juce::jlimit (0, 127, dragStartTarget + delta);
    if (entries[(size_t) selected].targetMidi != target)
    {
        openGesture();
        entries[(size_t) selected].targetMidi = target;
        if (onEntryChanged) onEntryChanged (entries[(size_t) selected]);
        repaint();
    }
}

void PitchEditTimeline::mouseUp (const juce::MouseEvent&)
{
    if (std::exchange (gestureOpen, false) && onGestureEnd) onGestureEnd();
}

void PitchEditTimeline::mouseWheelMove (const juce::MouseEvent& e, const juce::MouseWheelDetails& wheel)
{
    fitToContent = false;
    if (std::abs (wheel.deltaY) >= std::abs (wheel.deltaX))
    {
        const auto plot = getLocalBounds().toFloat().reduced (44.0f, 20.0f);
        const double anchor = juce::jmap ((double) juce::jlimit (plot.getX(), plot.getRight(), e.position.x),
                                          (double) plot.getX(), (double) plot.getRight(),
                                          viewStartSec, viewStartSec + viewDurationSec);
        const double scale = wheel.deltaY > 0.0f ? 0.78 : 1.0 / 0.78;
        const double nextDuration = juce::jlimit (0.25, timelineDurationSec, viewDurationSec * scale);
        const double fraction = plot.getWidth() > 0.0f ? (e.position.x - plot.getX()) / plot.getWidth() : 0.5;
        viewStartSec = juce::jlimit (0.0, juce::jmax (0.0, timelineDurationSec - nextDuration),
                                     anchor - fraction * nextDuration);
        viewDurationSec = nextDuration;
    }
    else
    {
        viewStartSec = juce::jlimit (0.0, juce::jmax (0.0, timelineDurationSec - viewDurationSec),
                                     viewStartSec - (double) wheel.deltaX * viewDurationSec);
    }
    repaint();
}

// ============================================================================
// Editor
// ============================================================================
SattariAutoPitchAudioProcessorEditor::SattariAutoPitchAudioProcessorEditor (SattariAutoPitchAudioProcessor& p)
    : AudioProcessorEditor (&p),
#if JucePlugin_Enable_ARA
      AudioProcessorEditorARAExtension (&p),
#endif
      audioProcessor (p),
      presetManager (p.parameters(), p.isPolyVariant() ? "poly" : "auto-pitch")
{
    setLookAndFeel (&lookAndFeel);
    setResizable (true, true);
    setResizeLimits (960, 760, 1600, 1100);

    // Header
    // The shared title treatment already paints the full Sattari mark. Keep the
    // adjacent wordmark product-only so the brand is not repeated or clipped.
    sattari::ui::SattariLookAndFeel::styleTitle (title, p.isPolyVariant() ? "POLY" : "Auto Pitch");
    title.setFont (strings::font (24.0f));
    title.setColour (juce::Label::textColourId, strings::text);
    title.setTooltip (p.getName() + " candidate " + juce::String (SATTARI_CANDIDATE_ID));
    addAndMakeVisible (title);

    vocalRange.addItemList ({
        "Wide",
        "Bass Voice", "Baritone", "Tenor", "Alto / Tenor", "Alto", "Soprano",
        "Instrument: Bass", "Instrument: Mid", "Instrument: High"
    }, 1);
    // keyRoot / scale are still populated + attached (they hold the manual key),
    // but the header dropdowns are gone — the single KeyButton is now the only
    // key control, so we don't add keyRoot/scale/keyScaleCaption to the view.
    keyRoot.addItemList ({ "C","C#","D","D#","E","F","F#","G","G#","A","A#","B" }, 1);
    scale.addItemList ({ "Major", "Minor", "Chromatic" }, 1);
    scaleMode.addItemList (scaleNames, 1);
    for (auto* c : { &vocalRange, &factoryPresets, &userPresets })
        addAndMakeVisible (*c);

    styleCaption (vocalRangeCaption, "Source");
    addAndMakeVisible (vocalRangeCaption);

    factoryPresets.setTextWhenNothingSelected ("Factory");
    registerFactoryPresets();
    factoryPresets.addItemList (presetManager.factoryPresetNames(), 1);
    factoryPresets.onChange = [this] { loadFactoryWorkflow (factoryPresets.getSelectedItemIndex()); };
    userPresets.setTextWhenNothingSelected ("User presets...");
    userPresets.onChange = [this] {
        const auto n = userPresets.getText();
        if (n.isNotEmpty() && ! presetManager.loadUserPreset (n))
        {
            userPresets.setSelectedId (0, juce::dontSendNotification);
            juce::AlertWindow::showMessageBoxAsync (juce::MessageBoxIconType::WarningIcon,
                "Could not load preset", "The preset is missing, unreadable, invalid, or belongs to another product. Your current settings have not changed.", {}, this);
        }
    };
    addAndMakeVisible (savePresetButton);
    addAndMakeVisible (abRow);
    savePresetButton.onClick = [this] { saveCurrentAsUserPreset(); };
    refreshUserPresets();

    liveModeButton.setClickingTogglesState (true);
    liveModeButton.setTooltip ("Live Mode: causal tracking and monitoring. Enable FAST for "
                               "the Extreme renderer; disable it for waveform-locked Ultra. "
                               "Extended Range reaches 70 Hz at 24.27 ms at 48 kHz.");
    liveModeAttachment = std::make_unique<ButtonAttachment> (
        audioProcessor.parameters(), "liveMode", liveModeButton);
    addAndMakeVisible (liveModeButton);

    extremeLiveButton.setClickingTogglesState (true);
    extremeLiveButton.setTooltip ("Extreme Live: 224-sample / 4.67 ms plugin processing latency "
                                  "at 48 kHz, including input scheduling. Available with the Ultra profile.");
    extremeLiveAttachment = std::make_unique<ButtonAttachment> (
        audioProcessor.parameters(), "extremeLive", extremeLiveButton);
    addAndMakeVisible (extremeLiveButton);

    liveProfile.addItemList ({ "ULTRA C3+", "RANGE 70HZ" }, 1);
    liveProfile.setTooltip ("Ultra + FAST: 224 samples at 48 kHz. Ultra without FAST: "
                            "699 samples / 14.56 ms, waveform-locked for C3 and above. "
                            "Range: 1,165 samples / 24.27 ms, tracking down to 70 Hz. "
                            "All figures include input scheduling.");
    liveProfileAttachment = std::make_unique<ComboAttachment> (
        audioProcessor.parameters(), "liveProfile", liveProfile);
    addAndMakeVisible (liveProfile);

    latencyReadout.setJustificationType (juce::Justification::centredLeft);
    latencyReadout.setInterceptsMouseClicks (false, false);
    latencyReadout.setText ("60.1 ms STUDIO", juce::dontSendNotification);   // real value on the first tick
    addAndMakeVisible (latencyReadout);

    //  Workspace navigation. Radio-style; DIAL is the everyday default.
    workspaceTabs = { { &wsDialButton, Workspace::dial } };
    if (! audioProcessor.isPolyVariant()) workspaceTabs.push_back ({ &wsLensButton, Workspace::lens });
    workspaceTabs.insert (workspaceTabs.end(), { { &wsKeyButton, Workspace::key }, { &wsHarmonyButton, Workspace::harmony },
                                                 { &wsEditButton, Workspace::edit }, { &wsAdvancedButton, Workspace::advanced } });
    for (auto& [button, target] : workspaceTabs)
    {
        button->setClickingTogglesState (true);
        button->setRadioGroupId (77);
        button->getProperties().set (strings::roleId, "tab");
        button->onClick = [this, w = target] { setWorkspace (w); };
        addAndMakeVisible (*button);
    }
    wsDialButton.setToggleState (true, juce::dontSendNotification);

    headerSummary.setJustificationType (juce::Justification::centredLeft);
    headerSummary.setInterceptsMouseClicks (false, false);
    addAndMakeVisible (headerSummary);

    scanClipButton.setTooltip ("Analyse one selected, ARA-linked arrangement clip without importing a file or pressing Play. Source audio, before track effects.");
    scanClipButton.onClick = [this]
    {
        juce::String error;
        if (audioProcessor.analyseSelectedArrangementClip (error))
        {
            setWorkspace (Workspace::key);
        }
        else
            juce::AlertWindow::showMessageBoxAsync (juce::MessageBoxIconType::InfoIcon,
                                                   "Scan DAW clip", error, {}, this);
    };
    addAndMakeVisible (scanClipButton);

    //  KEY workspace. Pure view over the shared song model.
    addAndMakeVisible (keyPanel);
    keyPanel.setVisible (false);
    auto initKeyLabel = [this] (juce::Label& l, float size, strings::Weight weight = strings::Weight::book)
    {
        l.setJustificationType (juce::Justification::centredLeft);
        l.setFont (strings::font (size, weight));
        keyPanel.addAndMakeVisible (l);
    };
    initKeyLabel (keyBigLabel, 46.0f, strings::Weight::light);
    initKeyLabel (keyMetaLabel, 17.0f);
    initKeyLabel (keyAltLabel, 14.5f);
    initKeyLabel (keySectionsLabel, 14.5f);
    initKeyLabel (keyInspectorLabel, 14.5f);
    initKeyLabel (keyHintLabel, 18.0f);
    keyHintLabel.setJustificationType (juce::Justification::centred);
    keyHintLabel.setText ("Select an ARA-linked audio clip and click Scan DAW clip, or drop a song here",
                          juce::dontSendNotification);
    keyPanel.addAndMakeVisible (songMapView);
    songMapView.onSegmentClicked = [this] (double sec)
    {
        const auto a = audioProcessor.songAnalysisCopy();
        static const char* nm[] = { "C","C#","D","D#","E","F","F#","G","G#","A","A#","B" };
        for (size_t ri = 0; ri < a.scaleRegions.size(); ++ri)
        {
            const auto& r = a.scaleRegions[ri];
            if (sec < r.startSec || sec >= r.endSec) continue;
            selectedRegionIndex = (int) ri;
            regionRootBox.setSelectedId (r.root + 1, juce::dontSendNotification);
            regionScaleBox.setSelectedId (r.minor ? 2 : 1, juce::dontSendNotification);
            auto fmt = [] (double t) { return juce::String ((int) t / 60) + ":"
                + juce::String ((int) t % 60).paddedLeft ('0', 2); };
            keyInspectorLabel.setText (
                "REGION  " + fmt (r.startSec) + " - " + fmt (r.endSec)
                + "   " + juce::String (nm[juce::jlimit (0, 11, r.root)])
                + (r.minor ? " minor" : " major")
                + "   margin " + juce::String (r.confidence, 3)
                + (r.userSet ? "   USER SET"
                   : r.confidence >= SattariAutoPitchAudioProcessor::kMinBusKeyConfidence
                       ? "" : "   (below trust gate - shown, not applied)"),
                juce::dontSendNotification);
            break;
        }
    };

    //  KEY: chord + modulation readouts, Follow Song Map, and region editing.
    initKeyLabel (keyChordsLabel, 14.0f);
    initKeyLabel (keyModsLabel, 14.0f);
    keyChordsLabel.setText ("CHORDS   -", juce::dontSendNotification);
    keyModsLabel.setText ("CHANGES  -", juce::dontSendNotification);
    followSongMapButton.setClickingTogglesState (true);
    followSongMapButton.setTooltip ("Correction follows the analysed song's scale regions "
                                    "as the transport moves, so a verse and a chorus in "
                                    "different modes are both legal in their own places.");
    followSongMapAttachment = std::make_unique<ButtonAttachment> (
        audioProcessor.parameters(), "followSongMap", followSongMapButton);
    keyPanel.addAndMakeVisible (followSongMapButton);

    static const char* kNoteNames[12] = { "C","C#","D","D#","E","F","F#","G","G#","A","A#","B" };
    for (int i = 0; i < 12; ++i) regionRootBox.addItem (kNoteNames[i], i + 1);
    regionScaleBox.addItem ("major", 1);
    regionScaleBox.addItem ("minor", 2);
    regionRootBox.setSelectedId (1, juce::dontSendNotification);
    regionScaleBox.setSelectedId (1, juce::dontSendNotification);
    regionApplyButton.setTooltip ("Your key for this region outranks detection permanently, "
                                  "and reports full confidence: you asserting the key IS the evidence.");
    regionApplyButton.onClick = [this]
    {
        //  Say so rather than doing nothing. After every editor reopen no region
        //  is selected, and a silent no-op reads as a broken button.
        if (selectedRegionIndex < 0)
        {
            keyInspectorLabel.setText ("Click a region on the map first, then set its key",
                                       juce::dontSendNotification);
            return;
        }
        //  The index is only meaningful for the model it came from: a re-analysis
        //  between click and apply would stamp a permanent user key onto a region
        //  the user never selected.
        const auto model = audioProcessor.songAnalysisCopy();
        if (selectedRegionIndex >= (int) model.scaleRegions.size()
            || std::abs (model.durationSec - songModelSeenDuration) > 1.0e-6)
        {
            selectedRegionIndex = -1;
            keyInspectorLabel.setText ("The analysis changed - click the region again",
                                       juce::dontSendNotification);
            return;
        }
        audioProcessor.setRegionKey (selectedRegionIndex,
                                     regionRootBox.getSelectedId() - 1,
                                     regionScaleBox.getSelectedId() == 2);
        songModelSeenRegions = -1;   // force the page to rebuild from the model
        pendingRegionConfirm = "Region key set to "
            + regionRootBox.getText() + " " + regionScaleBox.getText() + "   USER SET";
    };
    keyPanel.addAndMakeVisible (regionRootBox);
    keyPanel.addAndMakeVisible (regionScaleBox);
    keyPanel.addAndMakeVisible (regionApplyButton);

    //  HARMONY workspace.
    addAndMakeVisible (harmonyPanel);
    harmonyPanel.setVisible (false);
    harmonyHeaderLabel.setJustificationType (juce::Justification::centredLeft);
    harmonyHeaderLabel.setFont (strings::font (24.0f));
    harmonyHeaderLabel.setBorderSize ({ 0, 1, 0, 0 });
    harmonyHeaderLabel.setText ("Harmony", juce::dontSendNotification);
    harmonyPanel.addAndMakeVisible (harmonyHeaderLabel);
    harmonyStatusLabel.setJustificationType (juce::Justification::centredLeft);
    harmonyStatusLabel.setText ("Play a vocal to hear and inspect the generated voices",
                                juce::dontSendNotification);
    harmonyPanel.addAndMakeVisible (harmonyStatusLabel);
    harmonyModeBox.addItem ("Intelligent  (chord-aware)", 1);
    harmonyModeBox.addItem ("Interval  (fixed diatonic)", 2);
    harmonyModeBox.addItem ("MIDI  (held notes)", 3);
    harmonyModeAttachment = std::make_unique<ComboAttachment> (
        audioProcessor.parameters(), "harmonyMode", harmonyModeBox);
    harmonyPanel.addAndMakeVisible (harmonyModeBox);

    const std::array<juce::Slider*, 12> macroSliders {
        &harmonyMix, &harmonyLead, &harmonyGlide, &harmonyHumanPitch,
        &harmonyHumanTime, &harmonyVibratoRate, &harmonyEnsemble, &harmonyEnsembleDepth,
        &harmonyEnsembleRate, &harmonyEnsembleSpread, &harmonyLowCut,
        &harmonyHighCut
    };
    const std::array<const char*, 12> macroIds {
        "harmonyMix", "harmonyLead", "harmonyGlide", "harmonyHumanPitch",
        "harmonyHumanTime", "harmonyVibratoRate", "harmonyEnsemble", "harmonyEnsembleDepth",
        "harmonyEnsembleRate", "harmonyEnsembleSpread", "harmonyLowCut",
        "harmonyHighCut"
    };
    const std::array<const char*, 12> macroNames {
        "HARMONY", "LEAD", "GLIDE MS", "PITCH HUMAN", "TIME HUMAN", "VIB RATE",
        "CHOIR", "CHOIR DEPTH", "CHOIR RATE", "CHOIR WIDTH", "LOW CUT", "HIGH CUT"
    };
    const std::array<const char*, 12> macroTitles {
        "level", "lead level", "glide", "pitch humanize", "time humanize", "vibrato rate",
        "choir amount", "choir depth", "choir rate", "choir width", "low cut", "high cut"
    };
    for (int i = 0; i < (int) macroSliders.size(); ++i)
    {
        auto& slider = *macroSliders[(size_t) i];
        slider.setSliderStyle (juce::Slider::LinearHorizontal);
        slider.setTextBoxStyle (juce::Slider::TextBoxRight, false, 52, 18);
        harmonyPanel.addAndMakeVisible (slider);
        auto& label = harmonyMacroLabels[(size_t) i];
        label.setText (macroNames[(size_t) i], juce::dontSendNotification);
        label.setJustificationType (juce::Justification::centredLeft);
        label.setFont (strings::caps (11.5f));
        label.setColour (juce::Label::textColourId, strings::quiet);
        label.setBorderSize ({ 0, 0, 0, 0 });
        name (slider, "Harmony " + juce::String (macroTitles[(size_t) i]));
        harmonyPanel.addAndMakeVisible (label);
        harmonyMacroAttachments[(size_t) i] = std::make_unique<SliderAttachment> (
            audioProcessor.parameters(), macroIds[(size_t) i], slider);
    }
    harmonyVoiceOnly.setClickingTogglesState (true);
    harmonyVoiceOnly.setTooltip ("Audition generated singers without the lead vocal.");
    harmonyVoiceOnlyAttachment = std::make_unique<ButtonAttachment> (
        audioProcessor.parameters(), "harmonyVoiceOnly", harmonyVoiceOnly);
    harmonyPanel.addAndMakeVisible (harmonyVoiceOnly);

    for (int v = 0; v < 4; ++v)
    {
        auto& strip = harmonyVoices[(size_t) v];
        const auto id = juce::String ("h") + juce::String (v + 1);
        strip.caption.setText ("H" + juce::String (v + 1), juce::dontSendNotification);
        strip.caption.setFont (strings::font (22.0f));
        strip.caption.setBorderSize ({ 0, 1, 0, 0 });
        harmonyPanel.addAndMakeVisible (strip.caption);

        strip.enable.setButtonText ("ON");
        strip.enable.setClickingTogglesState (true);
        strip.enableAttach = std::make_unique<ButtonAttachment> (
            audioProcessor.parameters(), id + "Enable", strip.enable);
        harmonyPanel.addAndMakeVisible (strip.enable);
        strip.solo.setButtonText ("S");
        strip.solo.setClickingTogglesState (true);
        strip.soloAttach = std::make_unique<ButtonAttachment> (
            audioProcessor.parameters(), id + "Solo", strip.solo);
        harmonyPanel.addAndMakeVisible (strip.solo);

        for (const char* r : { "Upper", "Lower", "High", "Low",
                               "Octave Up", "Octave Down", "Choir" })
            strip.role.addItem (r, strip.role.getNumItems() + 1);
        strip.roleAttach = std::make_unique<ComboAttachment> (
            audioProcessor.parameters(), id + "Role", strip.role);
        harmonyPanel.addAndMakeVisible (strip.role);

        strip.degrees.setSliderStyle (juce::Slider::IncDecButtons);
        strip.degrees.setTextBoxStyle (juce::Slider::TextBoxLeft, false, 54, 20);
        strip.degrees.setTooltip ("Interval mode: diatonic degrees from the lead "
                                  "(2 = a third in the current key).");
        strip.degreesAttach = std::make_unique<SliderAttachment> (
            audioProcessor.parameters(), id + "Degrees", strip.degrees);
        harmonyPanel.addAndMakeVisible (strip.degrees);

        strip.octave.setSliderStyle (juce::Slider::IncDecButtons);
        strip.octave.setTextBoxStyle (juce::Slider::TextBoxLeft, false, 54, 20);
        strip.octaveAttach = std::make_unique<SliderAttachment> (
            audioProcessor.parameters(), id + "Octave", strip.octave);
        harmonyPanel.addAndMakeVisible (strip.octave);

        strip.readout.setJustificationType (juce::Justification::centredLeft);
        strip.readout.setFont (strings::font (17.0f, strings::Weight::medium));
        strip.readout.setColour (juce::Label::textColourId, strings::accent);
        strip.readout.setText ("-", juce::dontSendNotification);
        harmonyPanel.addAndMakeVisible (strip.readout);

        const std::array<juce::Slider*, 6> voiceSliders {
            &strip.level, &strip.pan, &strip.delay, &strip.detune, &strip.vibrato, &strip.formant
        };
        const std::array<juce::Label*, 6> voiceLabels {
            &strip.levelLabel, &strip.panLabel, &strip.delayLabel,
            &strip.detuneLabel, &strip.vibratoLabel, &strip.formantLabel
        };
        const std::array<const char*, 6> suffixes { " dB", "", " ms", " ct", " ct", " st" };
        const std::array<const char*, 6> names { "LEVEL", "PAN", "DELAY", "DETUNE", "VIBRATO", "FORMANT (STUDIO)" };
        const std::array<const char*, 6> titles { "level", "pan", "delay", "detune", "vibrato", "formant" };
        const std::array<juce::String, 6> ids {
            id + "Level", id + "Pan", id + "Delay", id + "Detune", id + "Vibrato", id + "Formant"
        };
        for (int i = 0; i < 6; ++i)
        {
            auto& slider = *voiceSliders[(size_t) i];
            slider.setSliderStyle (juce::Slider::LinearHorizontal);
            slider.setTextBoxStyle (juce::Slider::TextBoxRight, false, 48, 17);
            slider.setTextValueSuffix (suffixes[(size_t) i]);
            harmonyPanel.addAndMakeVisible (slider);
            auto& label = *voiceLabels[(size_t) i];
            label.setText (names[(size_t) i], juce::dontSendNotification);
            label.setFont (strings::caps (11.5f));
            label.setColour (juce::Label::textColourId, strings::quiet);
            label.setBorderSize ({ 0, 0, 0, 0 });
            name (slider, "Voice " + juce::String (v + 1) + " " + juce::String (titles[(size_t) i]));
            harmonyPanel.addAndMakeVisible (label);
        }
        const auto voice = "Voice " + juce::String (v + 1) + " ";
        name (strip.enable, voice + "on");
        name (strip.solo, voice + "solo");
        name (strip.role, voice + "role");
        name (strip.degrees, voice + "degrees");
        name (strip.octave, voice + "octave");
        strip.levelAttach = std::make_unique<SliderAttachment> (audioProcessor.parameters(), ids[0], strip.level);
        strip.panAttach = std::make_unique<SliderAttachment> (audioProcessor.parameters(), ids[1], strip.pan);
        strip.delayAttach = std::make_unique<SliderAttachment> (audioProcessor.parameters(), ids[2], strip.delay);
        strip.detuneAttach = std::make_unique<SliderAttachment> (audioProcessor.parameters(), ids[3], strip.detune);
        strip.vibratoAttach = std::make_unique<SliderAttachment> (audioProcessor.parameters(), ids[4], strip.vibrato);
        strip.formantAttach = std::make_unique<SliderAttachment> (audioProcessor.parameters(), ids[5], strip.formant);
        strip.formant.setComponentID (ids[5]);
        strip.formant.setTooltip ("Independent vocal-envelope shift in Studio mode. Disabled in Live to preserve its latency. Saved values are retained.");
    }
    wsHarmonyButton.setTooltip ("Four rendered voices with chord-aware planning and choir controls.");

    songStatusLabel.setJustificationType (juce::Justification::centredRight);
    songStatusLabel.setInterceptsMouseClicks (false, false);
    songStatusLabel.setText ("Drop a song anywhere to detect its key + tempo",
                             juce::dontSendNotification);
    addAndMakeVisible (songStatusLabel);

    // Panels
    addAndMakeVisible (basicPanel);
    addChildComponent (proPanel);
    addAndMakeVisible (editPanel);

    // ----- Basic -----
    // One unified tactile key control (replaces the AutoKey / Follow toggles +
    // status label). Its menu links AutoKey / Follow or sets the key by hand;
    // Auto and Follow are mutually exclusive, and a manual pick drops both.
    basicPanel.addAndMakeVisible (keyButton);
    keyButton.onLinkAuto = [this]
    {
        const bool on = audioProcessor.parameters().getRawParameterValue ("autoKey")->load() > 0.5f;
        setKeyParam ("followSongKey", 0.0f);
        setKeyParam ("autoKey", on ? 0.0f : 1.0f);
    };
    keyButton.onLinkFollow = [this]
    {
        const bool on = audioProcessor.parameters().getRawParameterValue ("followSongKey")->load() > 0.5f;
        setKeyParam ("autoKey", 0.0f);
        setKeyParam ("followSongKey", on ? 0.0f : 1.0f);
    };
    keyButton.onManualKey = [this] (int root, int scaleIdx)
    {
        audioProcessor.confirmManualKeyChoice();
        setKeyParam ("autoKey", 0.0f);
        setKeyParam ("followSongKey", 0.0f);
        setKeyParam ("keyRoot", (float) root);
        const int legacy = scaleIdx == 2 ? 2
                         : (scaleIdx == 1 || scaleIdx == 3 || scaleIdx == 4
                            || scaleIdx == 7 || scaleIdx == 8 || scaleIdx == 9
                            || scaleIdx == 11 || scaleIdx == 12) ? 1 : 0;
        setKeyParam ("scale", (float) legacy);
        setKeyParam ("scaleMode", (float) scaleIdx);
    };

    // Three explicit action buttons under the readout — the discoverable controls.
    // AUTO-DETECT / FOLLOW toggle the live sources; SET KEY opens a direct key picker.
    // (The KeyButton readout itself still opens the same combined menu as a shortcut.)
    for (auto* b : { &autoDetectBtn, &followSongBtn, &setKeyBtn })
        basicPanel.addAndMakeVisible (*b);
    autoDetectBtn.onClick = [this] { if (keyButton.onLinkAuto)   keyButton.onLinkAuto(); };
    followSongBtn.onClick = [this] { if (keyButton.onLinkFollow) keyButton.onLinkFollow(); };
    setKeyBtn.onClick = [this]
    {
        static const char* names[] = { "C","C#","D","D#","E","F","F#","G","G#","A","A#","B" };
        auto& a = audioProcessor.parameters();
        const int curRoot  = juce::jlimit (0, 11, (int) std::round (a.getRawParameterValue ("keyRoot")->load()));
        const int curScale = juce::jlimit (0, scaleNames.size() - 1,
            (int) std::round (a.getRawParameterValue ("scaleMode")->load()));
        const bool manual  = a.getRawParameterValue ("autoKey")->load() < 0.5f
                          && a.getRawParameterValue ("followSongKey")->load() < 0.5f;
        juce::PopupMenu menu;
        for (int root = 0; root < 12; ++root)
        {
            juce::PopupMenu sub;
            for (int scaleIdx = 0; scaleIdx < scaleNames.size(); ++scaleIdx)
                sub.addItem (100 + root * 20 + scaleIdx, scaleNames[scaleIdx], true,
                             manual && curRoot == root && curScale == scaleIdx);
            menu.addSubMenu (names[root], sub);
        }
        menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&setKeyBtn),
            [safe = juce::Component::SafePointer<KeyButton> (&keyButton)] (int id)
            {
                if (safe != nullptr && id >= 100)  { const int root = (id - 100) / 20, sc = (id - 100) % 20;
                                       if (safe->onManualKey) safe->onManualKey (root, sc); }
            });
    };

    //  One Dial: the ring edits the same note mask and key root as before.
    basicPanel.addAndMakeVisible (oneDial);
    oneDial.onToggleNote = [this] (int pc)
    {
        const int current = juce::roundToInt (audioProcessor.parameters().getRawParameterValue ("enabledNotes")->load());
        setKeyParam ("enabledNotes", (float) (current ^ (1 << pc)));
    };
    oneDial.onSetRoot = [this] (int pc) { setKeyParam ("keyRoot", (float) pc); };
    fineLabel (keyHelp, "Click a note on the ring to allow or skip it.\nShift-click sets the root.");
    keyHelp.setFont (strings::font (13.5f));
    keyHelp.setColour (juce::Label::textColourId, strings::quiet);
    keyHelp.setJustificationType (juce::Justification::topLeft);
    keyHelp.setMinimumHorizontalScale (1.0f);
    basicPanel.addAndMakeVisible (keyHelp);

    flexTune.setSliderStyle (juce::Slider::RotaryHorizontalVerticalDrag);
    flexTune.setTextBoxStyle (juce::Slider::TextBoxBelow, false, 120, 60);
    retuneSpeed.setComponentID ("speed");
    flexTune.setComponentID ("amount");
    humanize.setComponentID ("humanize");
    doNoHarm.setComponentID ("doNoHarm");
    flexAmt.setComponentID ("flexTune");
    polyHarmonyKnob.setComponentID ("polyHarmony");
    highTrackKnob.setComponentID ("hiTrack");
    tonalFocusKnob.setComponentID ("tonalFocus");
    latencyReadout.setComponentID ("engineLatency");

    //  The dial view carries the controls that do something in this product's own
    //  mode; the rest sit in ADVANCED. Auto Pitch is monophonic, POLY per-peak.
    const bool polyProduct = audioProcessor.isPolyVariant();
    auto& monoHome = polyProduct ? (juce::Component&) proPanel : (juce::Component&) basicPanel;
    auto& polyHome = polyProduct ? (juce::Component&) basicPanel : (juce::Component&) proPanel;
    styleFine (retuneSpeed, retuneSpeedCaption, "Retune speed");
    styleFine (humanize, humanizeCaption, "Humanize");
    styleFine (formantShift, formantCaption, "Formant shift");
    formantShift.setTextValueSuffix (" st");
    styleFine (polyHarmonyKnob, polyHarmonyCaption, "Harmony third");
    styleFine (highTrackKnob, highTrackCaption, "High tracking");
    styleFine (tonalFocusKnob, tonalFocusCaption, "Tonal focus");
    polyHarmonyKnob.setTooltip ("Poly: adds an in-key third to the corrected chord.");
    highTrackKnob.setTooltip ("Poly: follows a corrected note's overtones so the highs land in key.");
    tonalFocusKnob.setTooltip ("Poly: spares drums, hats and air from being pitched.");
    for (auto* c : { (juce::Component*) &retuneSpeed, (juce::Component*) &retuneSpeedCaption, (juce::Component*) &humanize,
                     (juce::Component*) &humanizeCaption, (juce::Component*) &formantShift, (juce::Component*) &formantCaption })
        monoHome.addAndMakeVisible (*c);
    for (auto* c : { (juce::Component*) &polyHarmonyKnob, (juce::Component*) &polyHarmonyCaption, (juce::Component*) &highTrackKnob,
                     (juce::Component*) &highTrackCaption, (juce::Component*) &tonalFocusKnob, (juce::Component*) &tonalFocusCaption })
        polyHome.addAndMakeVisible (*c);
    styleFine (outputGain, outputCaption, "Output");
    outputGain.setTextValueSuffix (" dB");
    basicPanel.addAndMakeVisible (outputGain);
    basicPanel.addAndMakeVisible (outputCaption);
    enableCorrection.setTitle ("Correction");      // the text beside it changes with the state
    basicPanel.addAndMakeVisible (enableCorrection);

    fineLabel (styleCaptionLabel, "Style");
    styleSelect.addItemList ({ "Natural", "Classic", "Modern Rap", "Robot", "Big Harmony" }, 1);
    name (styleSelect, "Correction style");
    proPanel.addAndMakeVisible (styleCaptionLabel);
    proPanel.addAndMakeVisible (styleSelect);

    styleCaption (characterCaption, polyProduct ? "WORKFLOW PRESETS" : "CHARACTER");
    characterCaption.setFont (strings::caps (12.5f));
    characterCaption.setJustificationType (juce::Justification::centredLeft);
    characterCaption.setBorderSize ({ 0, 2, 0, 0 });
    basicPanel.addAndMakeVisible (characterCaption);
    struct Character { const char* name; const char* hint; };
    const std::vector<Character> characters = polyProduct
        ? std::vector<Character> { { "Sustained Chords", "Tunes held chords to the key you set" },
                                   { "Chromatic Center", "Centres every note, no key needed" },
                                   { "AutoKey Chords",   "Finds the key, then tunes to it" },
                                   { "Poly Harmony",     "Adds an in-key third to the chord" } }
        : std::vector<Character> { { "Natural",     "Slow glide, gentle until Amount is high" },
                                   { "Classic",     "Firmer pull, still a smooth glide" },
                                   { "Modern Rap",  "Fast glide, close to full strength" },
                                   { "Robot",       "Snaps to the note, with added grit" },
                                   { "Big Harmony", "Medium glide, medium pull" } };
    for (size_t i = 0; i < characters.size(); ++i)
    {
        auto tile = std::make_unique<CharacterTile> (characters[i].name, characters[i].hint);
        if (polyProduct) tile->setTooltip ("Loads this factory preset. It replaces the current settings.");
        tile->onClick = [this, index = (int) i]
        {
            if (audioProcessor.isPolyVariant())
            {
                factoryPresets.setSelectedItemIndex (index, juce::dontSendNotification);
                loadFactoryWorkflow (index);
            }
            else
                styleSelect.setSelectedItemIndex (index, juce::sendNotificationSync);
        };
        basicPanel.addAndMakeVisible (*tile);
        characterTiles.push_back (std::move (tile));
    }

    // ----- Lens (Auto Pitch) -----
    addChildComponent (lensPanel);
    if (! polyProduct)
    {
        lensPanel.addAndMakeVisible (pitchLens);
        for (auto* b : { &lensCapture, &lensUse }) lensPanel.addAndMakeVisible (*b);
        for (auto* b : { &lensUndo, &lensRedo }) { b->getProperties().set ("noParameter", true); lensPanel.addAndMakeVisible (*b); }
        lensCapture.setTooltip ("Turn what you sing into note blocks while the host plays.");
        lensUse.setTooltip ("Tune to the edited blocks instead of the nearest key note.");
        lensUndo.onClick = [this] { audioProcessor.undoPitchEdit(); refreshPitchEdits(); };
        lensRedo.onClick = [this] { audioProcessor.redoPitchEdit(); refreshPitchEdits(); };
        lensAmount.setSliderStyle (juce::Slider::LinearVertical);
        lensAmount.setTextBoxStyle (juce::Slider::TextBoxBelow, false, 56, 20);
        styleCaption (lensAmountCaption, "Amount");
        name (lensAmount, "Amount");
        lensPanel.addAndMakeVisible (lensAmount);
        lensPanel.addAndMakeVisible (lensAmountCaption);
        const auto fine = [this] (strings::Slider& s, juce::Label& l, const char* text)
        {
            styleFine (s, l, text);
            lensPanel.addAndMakeVisible (s);
            lensPanel.addAndMakeVisible (l);
        };
        fine (lensSpeed, lensSpeedCaption, "Retune speed");
        fine (lensTransition, lensTransitionCaption, "Transition");
        fine (lensFlex, lensFlexCaption, "Flex-tune");
        fine (lensHumanize, lensHumanizeCaption, "Humanize");
        fine (lensVibrato, lensVibratoCaption, "Natural vibrato");
        auto& a = audioProcessor.parameters();
        lensAmountAttach     = std::make_unique<SliderAttachment> (a, "amount", lensAmount);
        lensSpeedAttach      = std::make_unique<SliderAttachment> (a, "speed", lensSpeed);
        lensTransitionAttach = std::make_unique<SliderAttachment> (a, "transition", lensTransition);
        lensFlexAttach       = std::make_unique<SliderAttachment> (a, "flexTune", lensFlex);
        lensHumanizeAttach   = std::make_unique<SliderAttachment> (a, "humanize", lensHumanize);
        lensVibratoAttach    = std::make_unique<SliderAttachment> (a, "vibrato", lensVibrato);
        lensCaptureAttach    = std::make_unique<ButtonAttachment> (a, "capturePitchEdits", lensCapture);
        lensUseAttach        = std::make_unique<ButtonAttachment> (a, "usePitchEdits", lensUse);
        pitchLens.onEntryChanged = [this] (const PitchLens::Entry& entry)
        {
            // Capture may have extended this note since the drag began: change only what the Lens edits.
            for (auto latest : audioProcessor.getPitchEdits())
                if (latest.id == entry.id)
                {
                    latest.targetMidi = entry.targetMidi;
                    latest.enabled = entry.enabled;
                    audioProcessor.setPitchEditEntry (latest.id, latest);
                    break;
                }
        };
        pitchLens.onSelectionChanged = [this] (juce::int64 id) { selectPitchEdit (id); };
        pitchLens.onGestureBegin = [this] { audioProcessor.beginPitchEditGesture(); };
        pitchLens.onGestureEnd = [this] { audioProcessor.endPitchEditGesture(); };
    }

    // ----- Pro -----
    proPanel.addAndMakeVisible (doNoHarm);
    proPanel.addAndMakeVisible (formantPreserve);
    // Per-peak retuning is best-effort on separated chord tones, not a complete
    // source-separation engine for dense beats or shared note harmonics.
    proPanel.addAndMakeVisible (polyphonic);
    polyphonic.setTooltip ("Best-effort per-peak chord correction. Shared harmonics and dense mixes can be ambiguous. Use Beat / Sample Transpose to move an entire beat by one fixed interval.");
    // Never replace the chosen reference key with a guess from this input.
    // The old macro explicitly disabled Follow Song, breaking the suite workflow.
    proPanel.addAndMakeVisible (scaleLock);
    scaleLock.setTooltip ("Enable polyphonic correction with tonal protection while keeping the current manual or followed key. Not guaranteed independent note editing of a dense mix.");
    scaleLock.onClick = [this]
    {
        const bool lock = scaleLock.getToggleState();
        setKeyParam ("polyphonic", lock ? 1.0f : 0.0f);
        // Full poly high-end: follow each corrected note's tonal overtones up into the top
        // end so the HIGHS land in key too (legacy stopped at 2.5 kHz, leaving them frozen),
        // and protect percussive/noise content while doing it. Both release with the lock.
        // Measured +4.5 pts average high-band in-key across the GiantSteps corpus, 16/16 up.
        setKeyParam ("hiTrack",    lock ? 1.0f : 0.0f);
        setKeyParam ("tonalFocus", lock ? 1.0f : 0.0f);
    };
    styleFine (inputGain, inputCaption, "Input");
    inputGain.setTextValueSuffix (" dB");
    proPanel.addAndMakeVisible (inputGain);
    proPanel.addAndMakeVisible (inputCaption);

    // Antares-class behaviour controls.
    proPanel.addAndMakeVisible (classicMode);
    proPanel.addAndMakeVisible (neuralPitch);

    // Transpose to Key: whole-mix musical transpose for beats/instruments. The semitone
    // slider is a manual shift; Match Key explicitly uses the completed source
    // scan and the suite/manual target. It is a fixed match, not dynamic retuning.
    proPanel.addAndMakeVisible (transposeMode);
    styleFine (transposeSemis, transposeCaption, "Shift (beats, instruments)");
    proPanel.addAndMakeVisible (transposeCaption);
    transposeSemis.setRange (-12.0, 12.0, 1.0);
    transposeSemis.textFromValueFunction = [] (double v) {
        const int s = juce::roundToInt (v);
        return (s > 0 ? "+" : "") + juce::String (s) + " st"; };
    proPanel.addAndMakeVisible (transposeSemis);
    transposeMode.setTooltip ("Transpose the whole beat or instrument by a fixed interval. Rhythm duration is preserved; drums and all tonal layers shift together. This is not per-note correction.");
    transposeSemis.setTooltip ("Choose a fixed transpose while stopped, then restart playback so the host "
                               "can update delay compensation. Continuous pitch automation is not timing-qualified.");
    matchKeyButton.setTooltip ("Scan the original beat, then match its complete key to Sattari Key's published target (Follow Song), or your manual target. Major/minor mode must match. Apply while stopped, then restart playback for host delay compensation. Click again if the target changes.");
    matchKeyButton.onClick = [this]
    {
        juce::String error;
        if (! audioProcessor.matchScannedSourceToTargetKey (error))
            juce::AlertWindow::showMessageBoxAsync (juce::MessageBoxIconType::InfoIcon,
                                                   "Match beat / instrument key", error, {}, this);
    };
    proPanel.addAndMakeVisible (matchKeyButton);
    transposeReadout.setJustificationType (juce::Justification::centredLeft);
    transposeReadout.setColour (juce::Label::textColourId, strings::quiet);
    proPanel.addAndMakeVisible (transposeReadout);
    styleMini (flexAmt, flexAmtCaption, "Flex-tune");
    styleMini (transition, transitionCaption, "Transition");
    styleMini (throat, throatCaption, "Throat");
    styleMini (vibratoKnob, vibratoCaption, "Nat. vibrato");
    name (vibratoKnob, "Natural vibrato");
    proPanel.addAndMakeVisible (vibratoKnob);
    proPanel.addAndMakeVisible (vibratoCaption);
    throat.textFromValueFunction = [] (double v) { return juce::String (v, 2) + "x"; };
    proPanel.addAndMakeVisible (flexAmt);
    proPanel.addAndMakeVisible (transition);
    proPanel.addAndMakeVisible (throat);
    proPanel.addAndMakeVisible (flexAmtCaption);
    proPanel.addAndMakeVisible (transitionCaption);
    proPanel.addAndMakeVisible (throatCaption);

    // Full vibrato creation controls: preserve the singer's vibrato above, or
    // generate a new one with independent depth, rate, and onset.
    styleMini (addVibrato, addVibratoCaption, "Add vibrato");
    styleMini (vibratoRate, vibratoRateCaption, "Rate");
    styleMini (vibratoOnset, vibratoOnsetCaption, "Onset");
    name (vibratoRate, "Added vibrato rate");
    name (vibratoOnset, "Added vibrato onset");
    addVibrato.setTextValueSuffix (" ct");
    vibratoRate.setTextValueSuffix (" Hz");
    vibratoOnset.setTextValueSuffix (" ms");
    for (auto* c : { &addVibratoCaption, &vibratoRateCaption, &vibratoOnsetCaption })
        proPanel.addAndMakeVisible (*c);
    for (auto* s : { &addVibrato, &vibratoRate, &vibratoOnset })
        proPanel.addAndMakeVisible (*s);

    styleFine (referenceDetune, referenceDetuneCaption, "Reference tuning");
    referenceDetune.setTextValueSuffix (" ct");
    proPanel.addAndMakeVisible (referenceDetuneCaption);
    proPanel.addAndMakeVisible (referenceDetune);
    proPanel.addAndMakeVisible (followReference);
    proPanel.addAndMakeVisible (midiTarget);
    // loadTraceButton is a dev-only JSON trace import. Plumbing kept for the
    // contract test (loadTraceFromClipboard) but the button stays off-UI in
    // shipping builds - it's not a user feature.
    loadTraceButton.onClick = [this] { loadTraceFromClipboard(); };
    traceStatus.setJustificationType (juce::Justification::topLeft);
    keyDetectionStatus.setJustificationType (juce::Justification::topLeft);
    traceStatus.setColour (juce::Label::textColourId, strings::quiet);
    keyDetectionStatus.setColour (juce::Label::textColourId, strings::quiet);
    proPanel.addAndMakeVisible (traceStatus);
    proPanel.addAndMakeVisible (keyDetectionStatus);

    // Track Key Map (Pro tab) — scan a song -> key timeline, applied at playback.
    proPanel.addAndMakeVisible (scanTrackButton);
    proPanel.addAndMakeVisible (clearMapButton);
    proPanel.addAndMakeVisible (useKeyMap);
    keyMapStatusLabel.setJustificationType (juce::Justification::topLeft);
    keyMapStatusLabel.setColour (juce::Label::textColourId, strings::quiet);
    keyMapStatusLabel.setText (juce::String::fromUTF8 ("No key map \xe2\x80\x94 scan a track to follow key changes across a song."),
                               juce::dontSendNotification);
    keyMapStatusLabel.setMinimumHorizontalScale (1.0f);
    proPanel.addAndMakeVisible (keyMapStatusLabel);
    // Visual key map. Clicking a section reports its start time; we surface it in the
    // status line so the producer can find the modulation in their DAW (a plugin can't
    // seek the host transport).
    proPanel.addAndMakeVisible (keyMapTimeline);
    keyMapTimeline.onSegmentClicked = [this] (double sec)
    {
        const int mm = (int) (sec / 60.0), ss = (int) sec % 60;
        keyMapStatusLabel.setText ("Section starts at " + juce::String (mm) + ":"
                                       + juce::String (ss).paddedLeft ('0', 2),
                                   juce::dontSendNotification);
    };
    scanTrackButton.onClick = [this] { onScanTrackClicked(); };
    clearMapButton.onClick  = [this] { audioProcessor.clearKeyMap(); };
    useKeyMapAttach = std::make_unique<ButtonAttachment> (audioProcessor.parameters(), "useKeyMap", useKeyMap);

    proPanel.addAndMakeVisible (midiLearnButton);
    midiLearnButton.onClick = [this] {
        sattari::midi::showLearnPopup (audioProcessor.midiLearn, midiLearnButton, audioProcessor.parameters());
    };

    // ----- Edit -----
    editPanel.addAndMakeVisible (capturePitchEdits);
    editPanel.addAndMakeVisible (usePitchEdits);
    editPanel.addAndMakeVisible (graphTimeCorrection);
    editPanel.addAndMakeVisible (clearPitchEdits);
    for (auto* button : { &undoPitchEdit, &redoPitchEdit, &splitPitchEdit, &joinPitchEdit,
                          &deletePitchEdit, &zoomInPitchEdit, &zoomOutPitchEdit, &fitPitchEdit })
        editPanel.addAndMakeVisible (*button);
    editPanel.addAndMakeVisible (pitchEditTimeline);
    editPanel.addAndMakeVisible (pitchEditHelp);
    editPanel.addAndMakeVisible (pitchEditStatus);
    pitchEditHelp.setText (
        "Select a note, then tune its pitch, feel, formant, level or timing. Drag vertically to retarget; wheel to zoom.",
        juce::dontSendNotification);
    pitchEditHelp.setColour (juce::Label::textColourId, strings::quiet);
    pitchEditHelp.setJustificationType (juce::Justification::centredLeft);
    pitchEditStatus.setColour (juce::Label::textColourId, strings::quiet);
    clearPitchEdits.onClick = [this] { audioProcessor.clearPitchEdits(); };
    undoPitchEdit.onClick = [this] { audioProcessor.undoPitchEdit(); };
    redoPitchEdit.onClick = [this] { audioProcessor.redoPitchEdit(); };
    splitPitchEdit.onClick = [this] { if (selectedPitchEditId != 0) audioProcessor.splitPitchEdit (selectedPitchEditId, audioProcessor.getKeyMapPlayheadSec()); };
    joinPitchEdit.onClick = [this] { if (selectedPitchEditId != 0) audioProcessor.joinPitchEdit (selectedPitchEditId); };
    deletePitchEdit.onClick = [this] { if (selectedPitchEditId != 0) audioProcessor.deletePitchEdit (selectedPitchEditId); };
    zoomInPitchEdit.onClick = [this] { pitchEditTimeline.zoomIn(); };
    zoomOutPitchEdit.onClick = [this] { pitchEditTimeline.zoomOut(); };
    fitPitchEdit.onClick = [this] { pitchEditTimeline.fitAll(); };
    pitchEditTimeline.onEntryChanged = [this] (const auto& entry) { audioProcessor.setPitchEditEntry (entry.id, entry); };
    pitchEditTimeline.onHarmonyChanged = [this] (juce::int64 id, int voice, int midi)
    {
        if (audioProcessor.setHarmonyEditTarget (id, voice, midi))
            setKeyParam ("usePitchEdits", 1.0f);
    };
    pitchEditTimeline.setTooltip ("Drag lead or H1-H4 notes to change pitch. Alt selects overlapping harmony. Shift-click mutes a harmony region; right-click restores its automatic target. Harmony timing follows the source note.");
    pitchEditTimeline.onSelectionChanged = [this] (juce::int64 id) { selectPitchEdit (id); };
    pitchEditTimeline.onGestureBegin = [this] { audioProcessor.beginPitchEditGesture(); };
    pitchEditTimeline.onGestureEnd = [this] { audioProcessor.endPitchEditGesture(); };

    struct ObjectControl { juce::Slider* slider; juce::Label* label; const char* name; double lo, hi, step; const char* suffix; };
    const ObjectControl objectControls[] {
        { &objectAmount, &objectAmountLabel, "Amount", 0.0, 1.0, 0.01, "" },
        { &objectRetune, &objectRetuneLabel, "Retune", 0.05, 1.0, 0.01, "" },
        { &objectTransition, &objectTransitionLabel, "Transition", 0.0, 1.0, 0.01, "" },
        { &objectHumanize, &objectHumanizeLabel, "Humanize", 0.0, 1.0, 0.01, "" },
        { &objectVibrato, &objectVibratoLabel, "Vibrato", 0.0, 1.0, 0.01, "" },
        { &objectFormant, &objectFormantLabel, "Formant", -12.0, 12.0, 0.1, " st" },
        { &objectTime, &objectTimeLabel, "Time", -500.0, 500.0, 1.0, " ms" },
        { &objectGain, &objectGainLabel, "Gain", -24.0, 12.0, 0.1, " dB" }
    };
    for (const auto& control : objectControls)
    {
        editPanel.addAndMakeVisible (*control.slider);
        editPanel.addAndMakeVisible (*control.label);
        control.slider->setSliderStyle (juce::Slider::LinearHorizontal);
        control.slider->setTextBoxStyle (juce::Slider::TextBoxRight, false, 58, 20);
        control.slider->setRange (control.lo, control.hi, control.step);
        control.slider->setTextValueSuffix (control.suffix);
        fineLabel (*control.label, control.name);
        name (*control.slider, "Note " + juce::String (control.name).toLowerCase());
        control.slider->getProperties().set ("noParameter", true);
        control.slider->setEnabled (false);
        // The undo step opens with the first change (updateSelectedPitchEdit), not the click.
        control.slider->onDragStart = [this] { noteSliderDrag = true; };
        control.slider->onDragEnd = [this] { noteSliderDrag = false; audioProcessor.endPitchEditGesture(); };
        control.slider->onValueChange = [this] { updateSelectedPitchEdit(); };
    }

    // Attachments
    auto& params = audioProcessor.parameters();
    vocalRangeAttach     = std::make_unique<ComboAttachment> (params, "vocalRange", vocalRange);
    keyRootAttach        = std::make_unique<ComboAttachment> (params, "keyRoot", keyRoot);
    scaleAttach          = std::make_unique<ComboAttachment> (params, "scale", scale);
    scaleModeAttach      = std::make_unique<ComboAttachment> (params, "scaleMode", scaleMode);

    autoKeyAttach        = std::make_unique<ButtonAttachment> (params, "autoKey", autoKey);
    followKeyAttach      = std::make_unique<ButtonAttachment> (params, "followSongKey", followKey);

    styleAttach           = std::make_unique<ComboAttachment> (params, "style", styleSelect);

    retuneSpeedAttach    = std::make_unique<SliderAttachment> (params, "speed", retuneSpeed);
    flexTuneAttach       = std::make_unique<SliderAttachment> (params, "amount", flexTune);
    humanizeAttach       = std::make_unique<SliderAttachment> (params, "humanize", humanize);
    inputGainAttach      = std::make_unique<SliderAttachment> (params, "inputGain", inputGain);
    outputGainAttach     = std::make_unique<SliderAttachment> (params, "outputGain", outputGain);
    formantShiftAttach   = std::make_unique<SliderAttachment> (params, "formantShift", formantShift);
    polyHarmonyAttach    = std::make_unique<SliderAttachment> (params, "polyHarmony", polyHarmonyKnob);
    highTrackAttach      = std::make_unique<SliderAttachment> (params, "hiTrack", highTrackKnob);
    tonalFocusAttach     = std::make_unique<SliderAttachment> (params, "tonalFocus", tonalFocusKnob);

    enableCorrectionAttach = std::make_unique<ButtonAttachment> (params, "enableCorrection", enableCorrection);
    doNoHarmAttach         = std::make_unique<ButtonAttachment> (params, "doNoHarm", doNoHarm);
    formantPreserveAttach  = std::make_unique<ButtonAttachment> (params, "formantPreserve", formantPreserve);
    polyphonicAttach       = std::make_unique<ButtonAttachment> (params, "polyphonic", polyphonic);
    classicModeAttach      = std::make_unique<ButtonAttachment> (params, "classicMode", classicMode);
    flexAmtAttach          = std::make_unique<SliderAttachment> (params, "flexTune", flexAmt);
    transitionAttach       = std::make_unique<SliderAttachment> (params, "transition", transition);
    throatAttach           = std::make_unique<SliderAttachment> (params, "throat", throat);
    vibratoAttach          = std::make_unique<SliderAttachment> (params, "vibrato", vibratoKnob);
    addVibratoAttach       = std::make_unique<SliderAttachment> (params, "addVibrato", addVibrato);
    vibratoRateAttach      = std::make_unique<SliderAttachment> (params, "vibratoRate", vibratoRate);
    vibratoOnsetAttach     = std::make_unique<SliderAttachment> (params, "vibratoOnset", vibratoOnset);
    referenceDetuneAttach  = std::make_unique<SliderAttachment> (params, "referenceDetune", referenceDetune);
    neuralPitchAttach      = std::make_unique<ButtonAttachment> (params, "neuralPitch", neuralPitch);
    transposeModeAttach    = std::make_unique<ButtonAttachment> (params, "xposeMode", transposeMode);
    followReferenceAttach  = std::make_unique<ButtonAttachment> (params, "followReference", followReference);
    midiTargetAttach       = std::make_unique<ButtonAttachment> (params, "midiTarget", midiTarget);
    capturePitchEditsAttach = std::make_unique<ButtonAttachment> (params, "capturePitchEdits", capturePitchEdits);
    usePitchEditsAttach     = std::make_unique<ButtonAttachment> (params, "usePitchEdits", usePitchEdits);
    graphTimeCorrectionAttach = std::make_unique<ButtonAttachment> (params, "graphTimeCorrection", graphTimeCorrection);
    transposeSemisAttach   = std::make_unique<SliderAttachment> (params, "xposeSemis", transposeSemis);

    //  Attachments install their own number format, so this comes after them.
    for (auto* s : { &humanize, &flexTune, &retuneSpeed, &polyHarmonyKnob, &highTrackKnob, &tonalFocusKnob, &transition, &flexAmt, &vibratoKnob,
                     &lensAmount, &lensSpeed, &lensTransition, &lensFlex, &lensHumanize, &lensVibrato,
                     &harmonyMix, &harmonyLead, &harmonyEnsemble, &harmonyEnsembleSpread,
                     &objectAmount, &objectRetune, &objectTransition, &objectHumanize, &objectVibrato })
    {
        s->textFromValueFunction = [] (double v) { return juce::String (juce::roundToInt (v * 100.0)) + "%"; };
        s->valueFromTextFunction = [] (const juce::String& t) { return t.getDoubleValue() * 0.01; };
        s->updateText();
    }
    throat.textFromValueFunction = [] (double v) { return juce::String (v, 2) + "x"; };
    throat.updateText();

    for (auto* l : { &headerSummary, &songStatusLabel, &pitchEditStatus, &pitchEditHelp, &harmonyStatusLabel, &keyMapStatusLabel,
                     &traceStatus, &keyDetectionStatus, &transposeReadout, &keyInspectorLabel })
    {
        l->setFont (strings::font (14.0f));
        l->setColour (juce::Label::textColourId, strings::text);
        l->setBorderSize ({ 0, 0, 0, 0 });
    }
    latencyReadout.setFont (strings::digits (14.0f, strings::Weight::book));
    latencyReadout.setColour (juce::Label::textColourId, strings::text);
    keyHintLabel.setColour (juce::Label::backgroundColourId, strings::plot);
    for (auto* l : { &pitchEditHelp, &transposeReadout, &keyMapStatusLabel })
        l->setColour (juce::Label::textColourId, strings::quiet);

    //  Names and roles for the controls whose caption is a separate label, or
    //  whose button text is not a full name.
    name (vocalRange, "Sound source");
    name (factoryPresets, "Factory preset");
    name (userPresets, "User preset");
    name (savePresetButton, "Save user preset");
    name (liveModeButton, "Live mode");
    name (extremeLiveButton, "Fast live engine");
    name (liveProfile, "Live range");
    name (harmonyModeBox, "Harmony mode");
    name (regionRootBox, "Region root");
    name (regionScaleBox, "Region scale");
    name (pitchEditTimeline, "Note timeline");
    name (zoomInPitchEdit, "Zoom in");
    name (zoomOutPitchEdit, "Zoom out");
    name (fitPitchEdit, "Fit all notes");
    for (auto* b : { (juce::Component*) &regionRootBox, (juce::Component*) &regionScaleBox,
                     (juce::Component*) &factoryPresets, (juce::Component*) &userPresets })
        b->getProperties().set ("noParameter", true);

    for (const auto& [button, id] : std::initializer_list<std::pair<juce::Button*, const char*>> {
             { &liveModeButton, "liveMode" }, { &extremeLiveButton, "extremeLive" }, { &doNoHarm, "doNoHarm" },
             { &formantPreserve, "formantPreserve" }, { &polyphonic, "polyphonic" }, { &classicMode, "classicMode" },
             { &midiTarget, "midiTarget" }, { &followReference, "followReference" }, { &neuralPitch, "neuralPitch" } })
        button->getProperties().set ("paramId", id);

    lastPlayhead = audioProcessor.getKeyMapPlayheadSec();
    lastFrame = audioProcessor.getDebugFrame();
    // Sliders and menus built their text boxes before they had this parent, so with
    // the stock look. Rebuild them once, now that every role is set.
    sendLookAndFeelChange();
    setSize (1120, 820);
    setWorkspace (Workspace::dial);
    timerCallback();
    startTimerHz (30);
}

SattariAutoPitchAudioProcessorEditor::~SattariAutoPitchAudioProcessorEditor()
{
    stopTimer();
    audioProcessor.endPitchEditGesture();       // closed mid-drag: do not merge the next edit into this one
    setLookAndFeel (nullptr);
}

void SattariAutoPitchAudioProcessorEditor::selectPitchEdit (juce::int64 id)
{
    const auto edits = audioProcessor.getPitchEdits();
    const auto it = std::find_if (edits.begin(), edits.end(), [id] (const auto& entry) { return entry.id == id; });
    const bool valid = it != edits.end() && id != 0;
    selectedPitchEditId = valid ? id : 0;
    if (valid) selectedPitchEdit = *it;
    pitchLens.showSelection (selectedPitchEditId);
    pitchEditTimeline.showSelection (selectedPitchEditId);

    syncingPitchEditControls = true;
    for (auto* slider : { &objectAmount, &objectRetune, &objectTransition, &objectHumanize, &objectVibrato,
                          &objectFormant, &objectTime, &objectGain })
        slider->setEnabled (valid);
    splitPitchEdit.setEnabled (valid);
    joinPitchEdit.setEnabled (valid);
    deletePitchEdit.setEnabled (valid);
    if (valid)
    {
        const auto global = [this] (const char* idToRead) { return audioProcessor.parameters().getRawParameterValue (idToRead)->load(); };
        objectAmount.setValue (selectedPitchEdit.amount >= 0.0f ? selectedPitchEdit.amount : global ("amount"), juce::dontSendNotification);
        objectRetune.setValue (selectedPitchEdit.retune >= 0.0f ? selectedPitchEdit.retune : global ("speed"), juce::dontSendNotification);
        objectTransition.setValue (selectedPitchEdit.transition >= 0.0f ? selectedPitchEdit.transition : global ("transition"), juce::dontSendNotification);
        objectHumanize.setValue (selectedPitchEdit.humanize >= 0.0f ? selectedPitchEdit.humanize : global ("humanize"), juce::dontSendNotification);
        objectVibrato.setValue (selectedPitchEdit.vibrato >= 0.0f ? selectedPitchEdit.vibrato : global ("vibrato"), juce::dontSendNotification);
        objectFormant.setValue (selectedPitchEdit.formantSemitones >= -12.0f ? selectedPitchEdit.formantSemitones : global ("formantShift"), juce::dontSendNotification);
        objectTime.setValue (selectedPitchEdit.timeOffsetSec * 1000.0, juce::dontSendNotification);
        objectGain.setValue (selectedPitchEdit.gainDb, juce::dontSendNotification);
    }
    syncingPitchEditControls = false;
}

void SattariAutoPitchAudioProcessorEditor::updateSelectedPitchEdit()
{
    if (syncingPitchEditControls || selectedPitchEditId == 0) return;
    if (noteSliderDrag) audioProcessor.beginPitchEditGesture();
    selectedPitchEdit.amount = (float) objectAmount.getValue();
    selectedPitchEdit.retune = (float) objectRetune.getValue();
    selectedPitchEdit.transition = (float) objectTransition.getValue();
    selectedPitchEdit.humanize = (float) objectHumanize.getValue();
    selectedPitchEdit.vibrato = (float) objectVibrato.getValue();
    selectedPitchEdit.formantSemitones = (float) objectFormant.getValue();
    selectedPitchEdit.timeOffsetSec = objectTime.getValue() * 0.001;
    selectedPitchEdit.gainDb = (float) objectGain.getValue();
    audioProcessor.setPitchEditEntry (selectedPitchEditId, selectedPitchEdit);
}

void SattariAutoPitchAudioProcessorEditor::styleFine (juce::Slider& s, juce::Label& caption, const juce::String& text)
{
    s.getProperties().set (strings::roleId, "fine");
    s.setSliderStyle (juce::Slider::LinearHorizontal);
    s.setTextBoxStyle (juce::Slider::TextBoxRight, false, strings::valueWidth, strings::captionStrip);
    s.setTitle (text);
    fineLabel (caption, text);
    caption.getProperties().set (strings::overlapOkId, true);
}

void SattariAutoPitchAudioProcessorEditor::styleMini (juce::Slider& s, juce::Label& caption, const juce::String& text)
{
    s.getProperties().set (strings::roleId, "mini");
    s.setSliderStyle (juce::Slider::RotaryHorizontalVerticalDrag);
    s.setTextBoxStyle (juce::Slider::TextBoxBelow, false, 60, 18);
    s.setTitle (text);
    fineLabel (caption, text);
    caption.setFont (strings::font (13.5f));
    caption.setJustificationType (juce::Justification::centred);
}

void SattariAutoPitchAudioProcessorEditor::styleCaption (juce::Label& l, const juce::String& text)
{
    l.setText (text, juce::dontSendNotification);
    l.setFont (strings::font (14.0f));
    l.setColour (juce::Label::textColourId, strings::quiet);
    l.setJustificationType (juce::Justification::centred);
    l.setBorderSize ({ 0, 0, 0, 0 });
}

void SattariAutoPitchAudioProcessorEditor::loadFactoryWorkflow (int index)
{
    if (index >= 0 && presetManager.loadFactoryPreset (index)
        && audioProcessor.isPolyVariant() && presetManager.factoryPresetNames()[index] == "AutoKey Chords")
    {
        // This workflow asks detection to choose the key. Its modal setup
        // must not turn an inherited/default root into a manual decision.
        audioProcessor.manualKeyExplicit.store (false, std::memory_order_relaxed);
    }
}

// Which tile describes the current state? Read from parameters, so automation,
// presets and restored sessions light the right one (or none).
int SattariAutoPitchAudioProcessorEditor::activeCharacter() const
{
    auto& a = const_cast<SattariAutoPitchAudioProcessor&> (audioProcessor).parameters();
    const auto value = [&a] (const char* id) { return a.getRawParameterValue (id)->load(); };
    if (! audioProcessor.isPolyVariant()) return juce::roundToInt (value ("style"));
    if (value ("polyphonic") < 0.5f || value ("xposeMode") > 0.5f) return -1;
    if (value ("autoKey") > 0.5f) return 2;
    if (value ("polyHarmony") > 0.005f) return 3;
    return juce::roundToInt (value ("scaleMode")) == 2 ? 1 : 0;
}

void SattariAutoPitchAudioProcessorEditor::registerFactoryPresets()
{
    using PV = sattari::presets::SattariPresetManager::PresetValues;
    // Factory workflows must be deterministic. The shared preset manager is
    // intentionally sparse, so loading MIDI Directed/Graph Editor and then a
    // normal preset used to leave MIDI targeting, graph correction, generated
    // vibrato, or other advanced modes silently active. Start every workflow
    // from a neutral tuning engine, then layer its intentional differences.
    PV neutral {
        {"style",0},{"vocalRange",0},{"enableCorrection",1},{"amount",1.0f},{"speed",0.85f},
        {"doNoHarm",1},{"formantPreserve",1},{"formantShift",0},{"classicMode",0},
        {"flexTune",0},{"transition",0.5f},{"throat",1.0f},{"humanize",0},
        {"vibrato",0},{"addVibrato",0},{"midiTarget",0},{"capturePitchEdits",0},
        {"usePitchEdits",0},{"graphTimeCorrection",0},{"xposeMode",0},{"xposeSemis",0},
        {"polyphonic",0},{"polyHarmony",0},{"tonalFocus",0},{"hiTrack",0},
        {"enabledNotes",4095},{"neuralPitch",0},{"lowLatency",0},{"liveEngine",0},
        {"liveMode",0},{"extremeLive",1},
        {"liveProfile",0},
        {"inputGain",0},{"outputGain",0},
        {"harmonyMode",0},{"harmonyMix",0.72f},{"harmonyLead",1.0f},
        {"harmonyVoiceOnly",0},{"harmonyGlide",28.0f},
        {"harmonyHumanPitch",5.0f},{"harmonyHumanTime",7.0f},
        {"harmonyVibratoRate",5.2f},{"harmonyEnsemble",0.2f},
        {"harmonyEnsembleDepth",7.0f},{"harmonyEnsembleRate",0.35f},
        {"harmonyEnsembleSpread",0.75f},{"harmonyLowCut",90.0f},
        {"harmonyHighCut",16000.0f},
        {"h1Enable",0},{"h2Enable",0},{"h3Enable",0},{"h4Enable",0},
        {"h1Solo",0},{"h2Solo",0},{"h3Solo",0},{"h4Solo",0},
        {"h1Formant",0},{"h2Formant",0},{"h3Formant",0},{"h4Formant",0}
    };
    //  Every per-voice harmony parameter (h1..h4 level, pan, role, degrees, octave, delay,
    //  detune, vibrato, formant ...) returns to its default too. Listing them by hand left pan
    //  and level out, so a Harmony preset's voice placement carried into the next preset.
    //  Taken from the processor's own defaults so a new per-voice parameter is covered.
    for (auto* p : audioProcessor.getParameters())
        if (auto* rp = dynamic_cast<juce::RangedAudioParameter*> (p))
        {
            const auto id = rp->getParameterID();
            if (id.length() >= 2 && id[0] == 'h' && id[1] >= '1' && id[1] <= '4'
                && std::none_of (neutral.begin(), neutral.end(), [&] (const auto& kv) { return kv.first == id; }))
                neutral.emplace_back (id, rp->convertFrom0to1 (rp->getDefaultValue()));
        }
    auto addWorkflow = [this, &neutral] (const juce::String& name, PV values)
    {
        PV complete = neutral;
        complete.insert (complete.end(), values.begin(), values.end());
        presetManager.addFactoryPreset (name, std::move (complete));
    };

    if (audioProcessor.isPolyVariant())
    {
        addWorkflow ("Sustained Chords", PV { {"polyphonic",1},{"tonalFocus",1},{"autoKey",0} });
        addWorkflow ("Chromatic Center", PV { {"polyphonic",1},{"tonalFocus",1},{"autoKey",0},
                                              {"scale",2},{"scaleMode",2} });
        // Enter a major/minor mode so detection can select either. A previous
        // Chromatic Center workflow must not leave AutoKey limited to chromatic.
        addWorkflow ("AutoKey Chords", PV { {"polyphonic",1},{"tonalFocus",1},{"autoKey",1},
                                           {"scale",0},{"scaleMode",0} });
        addWorkflow ("Poly Harmony", PV { {"polyphonic",1},{"tonalFocus",1},{"polyHarmony",0.35f},
                                          {"autoKey",0} });
        return;
    }

    addWorkflow ("Natural", PV {
        {"style",0},{"amount",0.86f},{"speed",0.58f},{"doNoHarm",1},
        {"formantPreserve",1},{"flexTune",0.22f},{"transition",0.65f},
        {"humanize",0.16f},{"vibrato",0.4f} });
    addWorkflow ("Pitch Center", PV {
        {"style",0},{"amount",1.0f},{"speed",0.72f},{"doNoHarm",1},
        {"formantPreserve",1},{"flexTune",0.0f},{"transition",0.55f} });
    addWorkflow ("Hard Tune", PV {
        {"style",1},{"enableCorrection",1},{"amount",1.0f},{"speed",1.0f},{"doNoHarm",0},
        {"formantPreserve",1},{"formantShift",0},{"classicMode",1},{"flexTune",0.0f},
        {"humanize",0.0f},{"transition",0.0f},{"lowLatency",0} });
    addWorkflow ("Modern Rap", PV {
        {"style",2},{"enableCorrection",1},{"amount",0.95f},{"speed",0.9f},{"doNoHarm",0},
        {"formantPreserve",1},{"formantShift",0},{"classicMode",0},{"flexTune",0.08f},
        {"humanize",0.08f},{"transition",0.08f},{"lowLatency",0},{"liveEngine",0} });
    addWorkflow ("Robot", PV {
        {"style",3},{"enableCorrection",1},{"amount",1.0f},{"speed",1.0f},{"doNoHarm",0},
        {"formantPreserve",0},{"formantShift",0},{"classicMode",1},{"flexTune",0.0f},
        {"humanize",0.0f},{"vibrato",0.0f},{"lowLatency",0},{"liveEngine",0} });
    addWorkflow ("Fast Natural", PV {
        {"style",0},{"enableCorrection",1},{"amount",0.9f},{"speed",0.78f},{"doNoHarm",1},
        {"formantPreserve",1},{"classicMode",0},{"flexTune",0.14f},{"humanize",0.1f},
        {"transition",0.72f} });
    addWorkflow ("MIDI Directed", PV {
        {"style",0},{"enableCorrection",1},{"amount",1.0f},{"speed",0.82f},{"doNoHarm",1},
        {"formantPreserve",1},{"midiTarget",1},{"classicMode",0},{"liveEngine",0},{"lowLatency",0} });
    addWorkflow ("Graph Editor", PV {
        {"style",0},{"enableCorrection",1},{"amount",0.9f},{"speed",0.72f},{"doNoHarm",1},
        {"formantPreserve",1},{"capturePitchEdits",1},{"usePitchEdits",1},{"classicMode",0} });
    addWorkflow ("Natural Vibrato", PV {
        {"style",0},{"enableCorrection",1},{"amount",0.84f},{"speed",0.62f},{"doNoHarm",1},
        {"formantPreserve",1},{"flexTune",0.18f},{"humanize",0.1f},{"vibrato",0.8f},
        {"addVibrato",0.0f},{"classicMode",0} });
    addWorkflow ("Deeper Throat", PV {
        {"style",0},{"enableCorrection",1},{"amount",0.84f},{"speed",0.58f},{"doNoHarm",1},
        {"formantPreserve",1},{"flexTune",0.2f},{"humanize",0.1f},{"formantShift",-3} });
    addWorkflow ("Bright Lift", PV {
        {"style",0},{"enableCorrection",1},{"amount",0.84f},{"speed",0.58f},{"doNoHarm",1},
        {"formantPreserve",1},{"flexTune",0.2f},{"humanize",0.1f},{"formantShift",4} });
    addWorkflow ("Live Extreme", PV {
        {"style",0},{"liveMode",1},{"liveProfile",0},{"extremeLive",1},
        {"amount",0.9f},{"speed",0.78f},
        {"doNoHarm",1},{"formantPreserve",1},{"flexTune",0.12f},
        {"transition",0.7f},{"humanize",0.08f},{"vibrato",0.55f} });
    addWorkflow ("Live Ultra Quality", PV {
        {"style",0},{"liveMode",1},{"liveProfile",0},{"extremeLive",0},
        {"amount",0.9f},{"speed",0.78f},
        {"doNoHarm",1},{"formantPreserve",1},{"flexTune",0.12f},
        {"transition",0.7f},{"humanize",0.08f},{"vibrato",0.55f} });
    addWorkflow ("Live Extended", PV {
        {"style",0},{"liveMode",1},{"liveProfile",1},{"extremeLive",0},
        {"amount",0.9f},{"speed",0.75f},
        {"doNoHarm",1},{"formantPreserve",1},{"flexTune",0.12f},
        {"transition",0.7f},{"humanize",0.08f},{"vibrato",0.55f} });
    addWorkflow (juce::String::fromUTF8 ("Harmony \xc2\xb7 Pop Stack"), PV {
        {"harmonyMode",0},{"h1Enable",1},{"h2Enable",1},
        {"h1Role",0},{"h2Role",1},{"h1Level",-8.0f},{"h2Level",-9.0f},
        {"h1Pan",-0.32f},{"h2Pan",0.32f},{"harmonyMix",0.72f},
        {"harmonyHumanPitch",4.0f},{"harmonyHumanTime",6.0f},
        {"harmonyEnsemble",0.16f},{"harmonyEnsembleSpread",0.62f} });
    addWorkflow (juce::String::fromUTF8 ("Harmony \xc2\xb7 Wide Choir"), PV {
        {"harmonyMode",0},{"h1Enable",1},{"h2Enable",1},{"h3Enable",1},{"h4Enable",1},
        {"h1Role",0},{"h2Role",1},{"h3Role",2},{"h4Role",3},
        {"h1Level",-10.0f},{"h2Level",-10.0f},{"h3Level",-13.0f},{"h4Level",-13.0f},
        {"harmonyMix",0.8f},{"harmonyHumanPitch",8.0f},{"harmonyHumanTime",14.0f},
        {"harmonyEnsemble",0.72f},{"harmonyEnsembleDepth",11.0f},
        {"harmonyEnsembleRate",0.28f},{"harmonyEnsembleSpread",1.0f},
        {"harmonyLowCut",120.0f},{"harmonyHighCut",13500.0f} });
    addWorkflow (juce::String::fromUTF8 ("Harmony \xc2\xb7 MIDI Choir"), PV {
        {"harmonyMode",2},{"h1Enable",1},{"h2Enable",1},{"h3Enable",1},{"h4Enable",1},
        {"h1Level",-9.0f},{"h2Level",-9.0f},{"h3Level",-9.0f},{"h4Level",-9.0f},
        {"harmonyMix",0.76f},{"harmonyHumanPitch",3.0f},{"harmonyHumanTime",5.0f},
        {"harmonyEnsemble",0.3f},{"harmonyEnsembleSpread",0.85f} });
    addWorkflow ("Instrument - Bass", PV {
        {"vocalRange",7},{"formantPreserve",0},{"throat",1},{"speed",0.85f},
        {"autoKey",0},{"followSongMap",0},{"useKeyMap",0} });
    addWorkflow ("Instrument - Mid", PV {
        {"vocalRange",8},{"formantPreserve",0},{"throat",1},{"speed",0.85f},
        {"autoKey",0},{"followSongMap",0},{"useKeyMap",0} });
    addWorkflow ("Instrument - High", PV {
        {"vocalRange",9},{"formantPreserve",0},{"throat",1},{"speed",0.85f},
        {"autoKey",0},{"followSongMap",0},{"useKeyMap",0} });
    addWorkflow ("Beat / Sample Transpose", PV {
        {"vocalRange",0},{"formantPreserve",0},{"xposeMode",1},{"xposeSemis",0},
        {"autoKey",0},{"followSongMap",0},{"useKeyMap",0} });
}

void SattariAutoPitchAudioProcessorEditor::refreshUserPresets()
{
    userPresets.clear (juce::dontSendNotification);
    int id = 1;
    for (const auto& n : presetManager.userPresetNames())
        userPresets.addItem (n, id++);
}

void SattariAutoPitchAudioProcessorEditor::saveCurrentAsUserPreset()
{
    const auto name = presetManager.newUserPresetName();
    if (presetManager.saveUserPreset (name))
    {
        refreshUserPresets();
        userPresets.setText (name, juce::dontSendNotification);
    }
    else
        juce::AlertWindow::showMessageBoxAsync (juce::MessageBoxIconType::WarningIcon,
            "Could not save preset", "Check that your preset folder is writable and that the disk has free space. Your current settings remain active.", {}, this);
}

void SattariAutoPitchAudioProcessorEditor::loadTraceFromClipboard()
{
    audioProcessor.applyTraceContractJson (juce::SystemClipboard::getTextFromClipboard());
}

void SattariAutoPitchAudioProcessorEditor::setKeyParam (const juce::String& id, float value)
{
    if (auto* p = audioProcessor.parameters().getParameter (id))
    {
        p->beginChangeGesture();
        p->setValueNotifyingHost (p->convertTo0to1 (value));
        p->endChangeGesture();
    }
}

void SattariAutoPitchAudioProcessorEditor::onScanTrackClicked()
{
    trackFileChooser = std::make_unique<juce::FileChooser> (
        "Pick a track to scan for the Key Map",
        juce::File::getSpecialLocation (juce::File::userMusicDirectory),
        "*.wav;*.aif;*.aiff;*.mp3;*.flac;*.ogg;*.m4a");
    const auto flags = juce::FileBrowserComponent::openMode
                     | juce::FileBrowserComponent::canSelectFiles;
    trackFileChooser->launchAsync (flags, [this] (const juce::FileChooser& fc)
    {
        const auto file = fc.getResult();
        if (file.existsAsFile())
            audioProcessor.startKeyMapScan (file);
    });
}

void SattariAutoPitchAudioProcessorEditor::updateLive()
{
    const double clock = juce::Time::getMillisecondCounterHiRes() * 0.001;
    const auto frame = audioProcessor.getDebugFrame();
    const double playhead = audioProcessor.getKeyMapPlayheadSec();
    if (frame.detectedMidi != lastFrame.detectedMidi || frame.confidence != lastFrame.confidence
        || frame.appliedCents != lastFrame.appliedCents || frame.voiced != lastFrame.voiced)
        lastFrameChange = clock;
    if (playhead != lastPlayhead) lastPlayheadMove = clock;
    lastFrame = frame;
    lastPlayhead = playhead;

    auto& a = audioProcessor.parameters();
    const auto on = [&a] (const char* id) { return a.getRawParameterValue (id)->load() > 0.5f; };
    const bool correcting = on ("enableCorrection") && ! on ("xposeMode");
    const bool poly = correcting && on ("polyphonic");
    const bool hostMoving = clock - lastPlayheadMove < 0.4;
    //  When processing stops, the last detector frame stays published. Showing it
    //  would claim someone is still singing, so a frame only counts while fresh.
    //  The detector also runs on a chord and reports one dominant pitch. That is not
    //  a sung note, so Polyphonic (even bypassed) and Transpose never light one.
    const bool live = frame.voiced && ! on ("polyphonic") && ! on ("xposeMode") && (hostMoving || clock - lastFrameChange < 0.25);
    frameIsLive = live;

    const auto origin = audioProcessor.currentKeyOrigin();
    const int mask = juce::jlimit (0, 4095, juce::roundToInt (a.getRawParameterValue ("enabledNotes")->load()));
    const int sung = live ? juce::jlimit (0, 127, juce::roundToInt (frame.detectedMidi)) : -1;
    oneDial.setKey (origin.root, origin.scale, mask, sung);
    oneDial.setNotesActive (correcting);
    //  Poly tunes every peak of the chord but publishes no note list, so the ring
    //  shows the allowed notes and the line says so instead of inventing pitches.
    const bool switchedOff = ! on ("enableCorrection");
    oneDial.setOff (switchedOff);
    enableCorrection.setButtonText (switchedOff ? "Correction Off" : "Correction On");
    const bool mono = correcting && ! poly;
    const bool liveEngine = mono && on ("liveMode"), hardTune = mono && ! liveEngine && on ("classicMode");
    oneDial.setHeading (switchedOff ? "CORRECTION" : hardTune ? "HARD TUNE - ALWAYS FULL" : "AMOUNT");
    if (! audioProcessor.isPolyVariant())
        characterCaption.setText (hardTune ? "CHARACTER  (Hard Tune overrides)"
                                  : liveEngine ? "CHARACTER  (Studio only)" : "CHARACTER", juce::dontSendNotification);
    oneDial.setReadout (on ("xposeMode")          ? juce::String ("Transposing the whole mix")
                        : ! correcting            ? "Amount stays at " + flexTune.getTextFromValue (flexTune.getValue())
                        : poly                    ? juce::String ("Tuning every chord tone")
                        : live                    ? tuning::noteName (sung) + "  tuned " + tuning::signedCents ((float) frame.appliedCents)
                                                  : juce::String ("Waiting for a voice"), live && correcting);

    if (! audioProcessor.isPolyVariant())      // records on every tab, so the line is there when you look
    {
        PitchLens::Frame f;
        f.playhead = playhead;
        f.hostMoving = hostMoving;
        f.live = live;
        f.correcting = correcting && ! poly;
        f.midi = (float) frame.detectedMidi;
        f.targetMidi = (float) frame.targetMidi;
        f.appliedCents = (float) frame.appliedCents;
        f.wantedCents = (float) frame.wantedCents;
        pitchLens.setKey (origin.root, origin.scale, mask);
        pitchLens.setMessage (on ("xposeMode") ? "Transpose shifts the whole mix, so there is no pitch line"
                              : on ("polyphonic") ? "Polyphonic mode tunes a whole chord, so there is no single pitch line"
                                   : juce::String());
        pitchLens.push (f, clock);
    }
}

// One fact per line, each with its name. The processor's one-line summaries say
// which engine and key method are running; the numbers come from the same frame.
void SattariAutoPitchAudioProcessorEditor::updateStatus()
{
    const auto on = [this] (const char* id) { return audioProcessor.parameters().getRawParameterValue (id)->load() > 0.5f; };
    const auto fields = [] (const juce::String& summary)
    {
        auto parts = juce::StringArray::fromTokens (summary, juce::String::fromUTF8 ("\xc2\xb7"), {});
        parts.trim();
        return parts;
    };
    const auto percent = [] (double v) { return juce::String (juce::roundToInt (100.0 * juce::jlimit (0.0, 1.0, v))) + "%"; };
    const auto engine = fields (audioProcessor.getLiveStatusSummary());
    juce::StringArray lines;
    if (on ("xposeMode"))                lines.add ("Engine: whole-mix transpose");
    else if (! on ("enableCorrection"))  lines.add ("Engine: correction is off");
    else if (on ("polyphonic"))          { lines.add ("Engine: Polyphonic"); lines.add ("Tuning every chord tone"); }
    else                                 lines.add ("Engine: " + engine[0] + (engine[1] == "YIN" ? " (YIN pitch detector)" : " (" + engine[1] + " pitch detector)"));
    if (frameIsLive && ! on ("enableCorrection"))      // nothing is aimed at, so there is no distance to report
        lines.add ("Sung pitch: " + tuning::noteName (juce::roundToInt (lastFrame.detectedMidi)));
    else if (frameIsLive)
    {
        // wantedCents is target minus sung: positive means the singer is below it.
        const int cents = juce::roundToInt (std::abs (lastFrame.wantedCents));
        const auto target = tuning::noteName (juce::roundToInt (lastFrame.targetMidi));
        lines.add ("Sung pitch: " + (cents == 0 ? "on " + target
                                                : juce::String (cents) + (cents == 1 ? " cent " : " cents ")
                                                      + (lastFrame.wantedCents > 0.0 ? "below " : "above ") + target));
        lines.add ("Pitch certainty: " + percent (lastFrame.confidence));
    }
    else if (! on ("polyphonic") && ! on ("xposeMode"))
        lines.add ("Waiting for a voice");
    traceStatus.setText (lines.joinIntoString ("\n"), juce::dontSendNotification);

    using Source = SattariAutoPitchAudioProcessor::KeyOrigin::Source;
    const auto origin = audioProcessor.currentKeyOrigin();
    const auto key = juce::String (tuning::noteNames[(size_t) juce::jlimit (0, 11, origin.root)]) + " "
                   + scaleNames[juce::jlimit (0, scaleNames.size() - 1, origin.scale)].toLowerCase();
    lines.clear();
    if (origin.source == Source::Manual)
        lines.add ("Key: " + key + ", set by hand");
    else
    {
        const bool found = origin.source != Source::AutoKey || origin.confidence >= SattariAutoPitchAudioProcessor::kMinBusKeyConfidence;
        if (! found)
            lines.add (audioProcessor.autoKeyFallsBackToChromatic (origin.confidence) ? juce::String ("Key: none found yet, all notes allowed")
                                                                                      : "Key: none found yet, using " + key);
        else
        {
            lines.add ("Key: " + key + (origin.source == Source::FollowBus ? ", from the song"
                                        : origin.source == Source::KeyMap  ? ", from the key map" : ", detected"));
            lines.add ("Key certainty: " + percent (origin.confidence / 0.3));      // the processor's own display scale
        }
        lines.add ("Key method: " + fields (audioProcessor.getKeyDetectionTabSummary()).strings.getLast());
    }
    keyDetectionStatus.setText (lines.joinIntoString ("\n"), juce::dontSendNotification);
}

void SattariAutoPitchAudioProcessorEditor::refreshPitchEdits()
{
    auto edits = audioProcessor.getPitchEdits();
    const int revision = audioProcessor.getPitchEditRevision();
    const bool used = audioProcessor.parameters().getRawParameterValue ("usePitchEdits")->load() > 0.5f;
    pitchEditStatus.setText (juce::String ((int) edits.size()) + (edits.size() == 1 ? " note" : " notes")
                                 + (used ? ", edits in use" : ", edits not in use"), juce::dontSendNotification);
    pitchEditTimeline.setData (edits, audioProcessor.getKeyMapPlayheadSec());
    pitchEditTimeline.setHarmonyOverlays (audioProcessor.getHarmonyEditOverlays());
    pitchLens.setEntries (std::move (edits));
    if (revision != pitchEditShownRevision && selectedPitchEditId != 0
        && ! objectAmount.isMouseButtonDown() && ! objectRetune.isMouseButtonDown()
        && ! objectTransition.isMouseButtonDown() && ! objectHumanize.isMouseButtonDown()
        && ! objectVibrato.isMouseButtonDown()
        && ! objectFormant.isMouseButtonDown() && ! objectTime.isMouseButtonDown()
        && ! objectGain.isMouseButtonDown())
        selectPitchEdit (selectedPitchEditId);
    pitchEditShownRevision = revision;
    for (auto* b : { &undoPitchEdit, &lensUndo }) b->setEnabled (audioProcessor.canUndoPitchEdit());
    for (auto* b : { &redoPitchEdit, &lensRedo }) b->setEnabled (audioProcessor.canRedoPitchEdit());
}

void SattariAutoPitchAudioProcessorEditor::timerCallback()
{
    updateLive();
    if ((tick++ & 1u) != 0) return;     // everything below stays at 15 Hz
    refreshPitchEdits();

    const int character = activeCharacter();
    for (int i = 0; i < (int) characterTiles.size(); ++i)
        characterTiles[(size_t) i]->setToggleState (i == character, juce::dontSendNotification);

    // Keep the Scale Lock macro lit only while it is actually armed (Polyphonic + AutoKey),
    // so toggling either underlying control directly stays reflected.
    if (auto* pv = audioProcessor.parameters().getRawParameterValue ("polyphonic"))
        {
            const auto& params = audioProcessor.parameters();
            const bool locked = pv->load() > 0.5f
                && params.getRawParameterValue ("hiTrack")->load() > 0.5f
                && params.getRawParameterValue ("tonalFocus")->load() > 0.5f;
            if (scaleLock.getToggleState() != locked)
                scaleLock.setToggleState (locked, juce::dontSendNotification);
        }

    // Publish the current correction key onto the cross-plugin bus so other
    // Sattari instances (e.g. Royal Chain's Tune) can follow. Throttled to
    // ~1 Hz inside publishCurrentKeyToBus() so the JSON file never thrashes.
    audioProcessor.publishCurrentKeyToBus();

    // Drive the single KeyButton: it shows the live key + how it's driven
    // (manual / AutoKey / Follow). This is now the only key control.
    const auto origin = audioProcessor.currentKeyOrigin();
    using KBMode = KeyButton::Mode;
    const KBMode kbMode = origin.source == SattariAutoPitchAudioProcessor::KeyOrigin::Source::FollowBus ? KBMode::Follow
                        : origin.source == SattariAutoPitchAudioProcessor::KeyOrigin::Source::KeyMap    ? KBMode::Map
                        : origin.source == SattariAutoPitchAudioProcessor::KeyOrigin::Source::AutoKey  ? KBMode::Auto
                        : KBMode::Manual;
    const bool detected = kbMode == KBMode::Auto;
    const bool wantsSongKey = audioProcessor.parameters().getRawParameterValue ("followSongKey")->load() > 0.5f;
    keyButton.setState (kbMode, origin.root, origin.scale,
                        ! detected || origin.confidence >= SattariAutoPitchAudioProcessor::kMinBusKeyConfidence,
                        detected && audioProcessor.autoKeyFallsBackToChromatic (origin.confidence),
                        wantsSongKey && kbMode != KBMode::Follow);

    // Light what the user chose; the key card says when it has no result yet. A
    // driving key map overrides all three, so none is lit.
    const bool mapped = kbMode == KBMode::Map;
    followSongBtn.setToggleState (! mapped && wantsSongKey, juce::dontSendNotification);
    autoDetectBtn.setToggleState (! mapped && ! wantsSongKey && detected, juce::dontSendNotification);
    setKeyBtn.setToggleState     (! mapped && ! wantsSongKey && ! detected, juce::dontSendNotification);

    //  Persistent musical summary. The song model when it exists (it is the
    //  richer truth), otherwise the live key state — ALWAYS labelled with its
    //  source, never a bare assertion.
    {
        static const char* nm[] = { "C","C#","D","D#","E","F","F#","G","G#","A","A#","B" };
        const int modelRevision = audioProcessor.songAnalysisRevision.load();
        const auto model = audioProcessor.songAnalysisCopy();
        juce::String text;
        if (model.valid && model.globalKey.valid)
        {
            text << (audioProcessor.songSourceIsClip.load() ? "CLIP  " : "SONG  ")
                 << nm[juce::jlimit (0, 11, model.globalKey.root)]
                 << (model.globalKey.minor ? " MINOR" : " MAJOR");
            if (model.bpm > 0.0) text << "  -  " << juce::String (model.bpm, 1) << " BPM";
            text << "  -  A=" << juce::String (model.tuningHz(), 1) << " Hz"
                 << "  -  margin " << juce::String (model.globalKey.confidence, 2);
        }
        else
        {
            const auto summaryOrigin = audioProcessor.currentKeyOrigin();
            const char* src = summaryOrigin.source == SattariAutoPitchAudioProcessor::KeyOrigin::Source::FollowBus
                                  ? (summaryOrigin.dynamic ? "DYNAMIC BUS" : "BUS")
                            : summaryOrigin.source == SattariAutoPitchAudioProcessor::KeyOrigin::Source::KeyMap    ? "KEY MAP"
                            : summaryOrigin.source == SattariAutoPitchAudioProcessor::KeyOrigin::Source::AutoKey   ? "AUTO"
                                                                                                                   : "MANUAL";
            text << src << "  " << nm[juce::jlimit (0, 11, summaryOrigin.root)]
                 << " " << scaleNames[juce::jlimit (0, scaleNames.size() - 1, summaryOrigin.scale)].toLowerCase();
            if (summaryOrigin.dynamic)
                text << "  -  rev " << summaryOrigin.revision;
            if (summaryOrigin.source == SattariAutoPitchAudioProcessor::KeyOrigin::Source::AutoKey
                || summaryOrigin.dynamic)
                text << "  -  margin " << juce::String (summaryOrigin.confidence, 2);
        }
        headerSummary.setText (text, juce::dontSendNotification);

        // A different clip may have exactly the same length and region count.
        if (model.valid
            && (songModelSeenRevision != modelRevision
                || std::abs (model.durationSec - songModelSeenDuration) > 1.0e-6
                || (int) model.scaleRegions.size() != songModelSeenRegions))
        {
            songModelSeenRevision = modelRevision;
            songModelSeenDuration = model.durationSec;
            songModelSeenRegions  = (int) model.scaleRegions.size();

            keyBigLabel.setText (juce::String (nm[juce::jlimit (0, 11, model.globalKey.root)])
                                     + (model.globalKey.minor ? " MINOR" : " MAJOR"),
                                 juce::dontSendNotification);
            juce::String meta = audioProcessor.getSongSourceName() + "   -   ";
            if (model.bpm > 0.0)
                meta << juce::String (model.bpm, 1) << " BPM"
                     << (model.tempoOctaveAmbiguous ? " (octave ambiguous)" : "") << "   -   ";
            meta << "A = " << juce::String (model.tuningHz(), 1) << " Hz   -   "
                 << juce::String (model.detuneCents, 1) << " cents   -   "
                 << juce::String ((int) model.durationSec / 60) << ":"
                 << juce::String ((int) model.durationSec % 60).paddedLeft ('0', 2);
            keyMetaLabel.setText (meta, juce::dontSendNotification);

            juce::String alt ("margin " + juce::String (model.globalKey.confidence, 3));
            if (model.alternative.valid)
                alt << "   -   alternative: " << nm[juce::jlimit (0, 11, model.alternative.root)]
                    << (model.alternative.minor ? " minor" : " major");
            if (model.globalKey.confidence < SattariAutoPitchAudioProcessor::kMinBusKeyConfidence)
                alt << "   -   BELOW TRUST GATE: shown, not applied";
            keyAltLabel.setText (alt, juce::dontSendNotification);

            std::vector<sattari::ui::KeyMapSegment> segs;
            for (const auto& r : model.scaleRegions)
                segs.push_back ({ r.startSec, r.root, r.minor ? 1 : 0, (float) r.confidence });
            songMapView.setData (model.waveform, std::move (segs), model.durationSec);

            //  Chord + modulation summaries. Both say plainly when empty rather
            //  than leaving a blank the user has to interpret.
            {
                juce::String chords;
                for (size_t i = 0; i < model.chordRegions.size() && i < 10; ++i)
                {
                    const auto& cr = model.chordRegions[i];
                    if (chords.isNotEmpty()) chords << "  ";
                    chords << "| " << nm[juce::jlimit (0, 11, cr.chord.root)]
                           << sattari::dsp::chordQualityName (cr.chord.quality);
                    if (! cr.diatonic) chords << "*";
                }
                if (model.chordRegions.empty())
                    chords = "CHORDS   none confident enough to show";
                else
                    chords = "CHORDS   " + chords
                           + (model.chordRegions.size() > 10 ? "  ..." : "")
                           + "     (* = borrowed)";
                keyChordsLabel.setText (chords, juce::dontSendNotification);

                juce::String mods;
                for (const auto& m : model.modulations)
                {
                    if (mods.isNotEmpty()) mods << "   ";
                    mods << juce::String ((int) m.atSec / 60) << ":"
                         << juce::String ((int) m.atSec % 60).paddedLeft ('0', 2)
                         << " " << nm[juce::jlimit (0, 11, m.toRoot)]
                         << (m.toMinor ? " min" : " maj")
                         << " (" << sattari::dsp::modulationTypeName (m.type)
                         //  Mark the uncertain ones. Presenting a 0.03-margin
                         //  boundary in the same voice as a 0.4-margin one states
                         //  a guess as a fact.
                         << (m.confidence < SattariAutoPitchAudioProcessor::kMinBusKeyConfidence
                                 ? ", uncertain)" : ")");
                }
                //  "None detected" is not the same claim as "one key throughout":
                //  the second asserts something the analysis never established.
                keyModsLabel.setText (model.modulations.empty()
                                          ? "CHANGES  no key changes detected"
                                          : "CHANGES  " + mods,
                                      juce::dontSendNotification);
            }

            juce::String sections;
            for (const auto& sec : model.sections)
            {
                auto fmt = [] (double t) { return juce::String ((int) t / 60) + ":"
                    + juce::String ((int) t % 60).paddedLeft ('0', 2); };
                if (sections.isNotEmpty()) sections << "    ";
                sections << sec.name << " " << fmt (sec.startSec) << "-" << fmt (sec.endSec);
            }
            keySectionsLabel.setText (sections, juce::dontSendNotification);
            keyInspectorLabel.setText (pendingRegionConfirm.isNotEmpty()
                                           ? pendingRegionConfirm
                                           : juce::String ("Click a region for detail"),
                                       juce::dontSendNotification);
            pendingRegionConfirm.clear();
            if (workspace == Workspace::key)
                resized();   // swap the hint for the populated page
        }
        if (! model.valid && songModelSeenRegions > 0)
        {
            songModelSeenDuration = -1.0; songModelSeenRegions = -1;
            songMapView.clear();
            if (workspace == Workspace::key) resized();
        }
        songMapView.setPlayhead (audioProcessor.getSongPlayheadSeconds());
    }

    //  Engine + latency readout: the ACTIVE engine's reported delay, which is what
    //  the host compensates by. Reading it live means the label can never disagree
    //  with the number the host sees.
    {
        const int lat = audioProcessor.getLatencySamples();
        const double srNow = audioProcessor.getSampleRate() > 0.0 ? audioProcessor.getSampleRate() : 48000.0;
        const auto& params = audioProcessor.parameters();
        const bool transpose = params.getRawParameterValue ("xposeMode")->load() > 0.5f;
        const bool poly = params.getRawParameterValue ("polyphonic")->load() > 0.5f
                       && params.getRawParameterValue ("enableCorrection")->load() > 0.5f;
        const bool live = audioProcessor.parameters().getRawParameterValue ("liveMode")->load() > 0.5f && ! transpose && ! poly;
        const auto mode = transpose ? "TRANSPOSE" : poly ? "POLY"
                         : live ? (liveProfile.getSelectedItemIndex() == 1 ? "RANGE"
                                : extremeLiveButton.getToggleState() ? "EXTREME" : "ULTRA")
                               : "STUDIO";
        latencyReadout.setText (juce::String (lat > 0 ? 1000.0 * lat / srNow : 0.0, 1)
                                    + " ms " + mode,
                                juce::dontSendNotification);
        setControlActive (extremeLiveButton,
                          live && liveProfile.getSelectedItemIndex() == 0);
        setControlActive (liveModeButton, ! transpose && ! poly);
        setControlActive (liveProfile, ! transpose && ! poly);
    }

    //  Song drop analysis: progress while running, the verdict once done, and the
    //  No Result policy spelled out when the margin is below the trust gate.
    {
        const float prog = audioProcessor.fileProgress.load (std::memory_order_acquire);
        if (prog < 0.0f)
            songStatusLabel.setText ("Analysis failed - audio unavailable, changed, or unpitched",
                                     juce::dontSendNotification);
        else if (prog > 0.0f && prog < 1.0f)
            songStatusLabel.setText ("Analysing " + audioProcessor.getSongSourceName()
                                    + "... " + juce::String ((int) (prog * 100.0f)) + "%",
                                     juce::dontSendNotification);
        else if (audioProcessor.fileKeyValid.load (std::memory_order_acquire))
        {
            static const char* nm[] = { "C","C#","D","D#","E","F","F#","G","G#","A","A#","B" };
            const float conf = audioProcessor.fileKeyConf.load();
            const float bpm  = audioProcessor.fileBpm.load();
            juce::String text = "Song: "
                + juce::String (nm[juce::jlimit (0, 11, audioProcessor.fileKeyRoot.load())])
                + (audioProcessor.fileKeyMinor.load() != 0 ? " minor" : " major");
            if (bpm > 0.0f) text += "  -  " + juce::String (bpm, 1) + " BPM";
            text += conf >= SattariAutoPitchAudioProcessor::kMinBusKeyConfidence
                        ? "  (ready for AutoKey / Follow Song Map)"
                        : "  (low confidence - shown, not applied)";
            songStatusLabel.setText (text, juce::dontSendNotification);
        }
        else
            songStatusLabel.setText ("Drop a song anywhere to detect its key + tempo",
                                     juce::dontSendNotification);
    }

    // HARMONY: the readout is the same planner that drives the audible renderer.
    if (workspace == Workspace::harmony)
    {
        static const char* hn[12] = { "C","C#","D","D#","E","F","F#","G","G#","A","A#","B" };
        const auto h = audioProcessor.planHarmonyNow();
        auto noteName = [&] (int midi)
        {
            return midi < 0 ? juce::String ("-")
                            : juce::String (hn[((midi % 12) + 12) % 12])
                                  + juce::String (midi / 12 - 1);
        };
        const bool midiMode = harmonyModeBox.getSelectedId() == 3;
        const bool intervalMode = harmonyModeBox.getSelectedId() == 2;
        juce::String status;
        if (! h.valid)
            status = "Play a vocal to see the planned harmony";
        else if (midiMode)
            status = "Lead " + noteName (h.leadMidi)
                   + "   -   MIDI targets / Edit overrides; held notes: " + juce::String (h.heldNotes);
        else if (intervalMode)
            status = "Lead " + noteName (h.leadMidi) + "   -   diatonic intervals / Edit overrides";
        else
            status = "Lead " + noteName (h.leadMidi)
                   + (h.fromChord ? "   -   planning from the detected chord"
                                  : "   -   no chord known here, planning from the scale");
        int activeVoices = 0;
        for (bool active : h.active) if (active) ++activeVoices;
        harmonyStatusLabel.setText (
            status + "   -   " + juce::String (activeVoices) + " voices rendering"
                   + "   -   drag H1-H4 in Edit to override pitches",
            juce::dontSendNotification);
        for (int v = 0; v < 4; ++v)
        {
            setControlActive (harmonyVoices[(size_t) v].formant, audioProcessor.harmonyFormantsAvailable());
            harmonyVoices[(size_t) v].readout.setText (
                h.valid && h.active[(size_t) v]
                    ? noteName (h.midi[(size_t) v]) : juce::String ("-"),
                juce::dontSendNotification);
        }
    }

    // Show only the live engine status; the JSON-trace summary is dev-only.
    updateStatus();

    // Transpose-to-Key readout: detected source key -> shift -> resulting key.
    {
        static const char* nm[] = { "C","C#","D","D#","E","F","F#","G","G#","A","A#","B" };
        const int src = juce::jlimit (0, 11, audioProcessor.fileKeyRoot.load());
        const bool sourceReady = audioProcessor.fileProgress.load() >= 1.0f
            && audioProcessor.fileKeyValid.load()
            && audioProcessor.fileKeyConf.load() >= SattariAutoPitchAudioProcessor::kMinBusKeyConfidence;
        const int semis = juce::jlimit (-12, 12,
            (int) std::round (audioProcessor.parameters().getRawParameterValue ("xposeSemis")->load()));
        const int res   = ((src + semis) % 12 + 12) % 12;
        const bool on   = audioProcessor.parameters().getRawParameterValue ("xposeMode")->load() > 0.5f;
        transposeReadout.setText (on
            ? (sourceReady ? juce::String ("source ") + nm[src] + " -> " : juce::String ("manual shift "))
                + (semis > 0 ? "+" : "") + juce::String (semis) + " st"
                + (sourceReady ? " -> " + juce::String (nm[res]) : juce::String())
            : juce::String::fromUTF8 ("off \xe2\x80\x94 per-note correction active"),
            juce::dontSendNotification);
    }

    // Track Key Map status panel.
    const auto km = audioProcessor.getKeyMapStatus();
    juce::String s;
    if (km.scanProgress >= 0 && km.scanProgress < 100)
        s << "Scanning: " << km.scanProgress << "%\n";
    if (km.hasMap)
    {
        s << km.loadedFileName << juce::String::fromUTF8 ("   \xc2\xb7   ") << km.numSegments << " key segments";
        if (km.currentSegment >= 0)
            s << juce::String::fromUTF8 ("   \xc2\xb7   segment ") << (km.currentSegment + 1);
    }
    else if (km.lastError.isNotEmpty())
        s << "Error: " << km.lastError;
    else if (km.scanProgress < 0)
        s << juce::String::fromUTF8 ("No key map \xe2\x80\x94 scan a track to follow key changes across a song.");
    keyMapStatusLabel.setText (s, juce::dontSendNotification);

    // Key Map timeline: refetch the (potentially large) waveform + segments only when
    // the map actually changes, then just move the playhead marker each tick.
    if (km.hasMap != keyMapShown || km.numSegments != keyMapShownSegs || km.loadedFileName != keyMapShownFile)
    {
        keyMapShown = km.hasMap; keyMapShownSegs = km.numSegments; keyMapShownFile = km.loadedFileName;
        if (km.hasMap)
        {
            std::vector<sattari::ui::KeyMapSegment> segs;
            for (const auto& e : audioProcessor.getKeyMapSegments())
                segs.push_back ({ e.timeSec, e.rootIdx, e.scaleIdx, e.confidence });
            keyMapTimeline.setData (audioProcessor.getKeyMapWaveform(), std::move (segs),
                                    audioProcessor.getKeyMapDurationSec());
        }
        else
            keyMapTimeline.clear();
    }
    keyMapTimeline.setPlayhead (audioProcessor.getKeyMapPlayheadSec());

    // Honest Neural Pitch label + state: the toggle silently falls back to YIN when no
    // crepe.onnx model is installed — say so AND disable it, so it never looks functional.
    const bool neuralOk = audioProcessor.neuralPitchCorrectionQualified && audioProcessor.neuralModelPresent();
    const juce::String wantedNeuralText = ! audioProcessor.neuralPitchCorrectionQualified
        ? "Neural Pitch (not qualified)" : neuralOk ? "Neural Pitch" : "Neural Pitch (no model installed)";
    neuralPitch.setTooltip ("This candidate uses YIN correction. Neural Pitch remains unavailable "
                             "until realtime performance and render consistency are qualified. "
                             "Saved Neural Pitch settings are retained.");
    if (neuralPitch.getButtonText() != wantedNeuralText)
        neuralPitch.setButtonText (wantedNeuralText);
    setControlActive (neuralPitch, neuralOk);

    // ── Mode-aware enabled states ────────────────────────────────────────────────
    // Don't let a control look interactive when the current mode makes it do nothing.
    // Per-note correction is bypassed both when Correction is Off and when Transpose to
    // Key is On (a whole-mix shift replaces correction), so dim every correction control.
    auto& ap = audioProcessor.parameters();
    const bool corrOn  = ap.getRawParameterValue ("enableCorrection")->load() > 0.5f;
    const bool xposeOn = ap.getRawParameterValue ("xposeMode")->load() > 0.5f;
    const bool correctionActive = corrOn && ! xposeOn;
    const bool polyActive = correctionActive && ap.getRawParameterValue ("polyphonic")->load() > 0.5f;
    juce::Component* correctionControls[] = {
        &retuneSpeed, &flexTune, &humanize, &styleSelect, &styleCaptionLabel,
        &retuneSpeedCaption, &humanizeCaption, &lensAmount, &lensAmountCaption,
        &flexAmt, &transition, &throat, &vibratoKnob, &classicMode, &doNoHarm,
        &formantPreserve, &polyphonic, &scaleLock, &formantShift, &flexAmtCaption, &transitionCaption,
        &throatCaption, &vibratoCaption, &formantCaption, &addVibrato, &vibratoRate,
        &vibratoOnset, &addVibratoCaption, &vibratoRateCaption, &vibratoOnsetCaption,
        &midiTarget, &lensSpeed, &lensSpeedCaption, &lensTransition, &lensTransitionCaption,
        &lensFlex, &lensFlexCaption, &lensHumanize, &lensHumanizeCaption, &lensVibrato, &lensVibratoCaption
    };
    for (auto* c : correctionControls)
        setControlActive (*c, correctionActive);

    // The mono correction law and formant/MIDI shaping do not run in Poly.
    // Leave AMOUNT (historically named flexTune in this editor) and the note
    // mask active; disable only unsupported controls, without changing presets
    // or automation values. They become active again when returning to mono.
    juce::Component* monoOnly[] = {
        &retuneSpeed, &retuneSpeedCaption, &humanize, &humanizeCaption,
        &flexAmt, &flexAmtCaption, &transition, &transitionCaption,
        &throat, &throatCaption, &vibratoKnob, &vibratoCaption,
        &classicMode, &doNoHarm, &formantPreserve, &formantShift, &formantCaption,
        &addVibrato, &addVibratoCaption, &vibratoRate, &vibratoRateCaption,
        &vibratoOnset, &vibratoOnsetCaption, &midiTarget,
        &lensSpeed, &lensSpeedCaption, &lensTransition, &lensTransitionCaption,
        &lensFlex, &lensFlexCaption, &lensHumanize, &lensHumanizeCaption, &lensVibrato, &lensVibratoCaption
    };
    for (auto* c : monoOnly) setControlActive (*c, correctionActive && ! polyActive);
    const auto monoHint = polyActive
        ? "Not used by Poly. Use Amount, Edit Notes, High Tracking and Tonal Focus."
        : "";
    for (auto* slider : { &retuneSpeed, &humanize, &flexAmt, &lensSpeed, &lensTransition, &lensFlex, &lensHumanize, &lensVibrato })
        slider->setTooltip (monoHint);
    doNoHarm.setTooltip (polyActive ? monoHint : "Conservative monophonic correction.");
    for (auto* c : { (juce::Component*) &polyHarmonyKnob, (juce::Component*) &polyHarmonyCaption,
                     (juce::Component*) &highTrackKnob, (juce::Component*) &highTrackCaption,
                     (juce::Component*) &tonalFocusKnob, (juce::Component*) &tonalFocusCaption })
        setControlActive (*c, polyActive);

    // The transpose amount + Match Key are inert until Transpose to Key is engaged.
    setControlActive (transposeSemis, xposeOn);
    setControlActive (matchKeyButton, xposeOn);
}

void SattariAutoPitchAudioProcessorEditor::setControlActive (juce::Component& c, bool on)
{
    if (c.isEnabled() != on)
    {
        c.setEnabled (on);
        // JUCE drops toggle changes on a disabled button, so catch up with any
        // automation or preset that arrived meanwhile.
        if (const auto id = c.getProperties()["paramId"].toString(); on && id.isNotEmpty())
            if (auto* b = dynamic_cast<juce::Button*> (&c))
                b->setToggleState (audioProcessor.parameters().getRawParameterValue (id)->load() > 0.5f, juce::dontSendNotification);
    }
    const float a = on ? 1.0f : 0.6f;
    if (std::abs (c.getAlpha() - a) > 1.0e-6f) c.setAlpha (a);
}

void SattariAutoPitchAudioProcessorEditor::setWorkspace (Workspace w)
{
    if (w == Workspace::lens && audioProcessor.isPolyVariant()) w = Workspace::dial;
    workspace = w;
    for (auto& [button, target] : workspaceTabs)
        button->setToggleState (target == w, juce::dontSendNotification);
    for (auto& voice : harmonyVoices)
        setControlActive (voice.formant, audioProcessor.harmonyFormantsAvailable());
    resized();
}

void SattariAutoPitchAudioProcessorEditor::paint (juce::Graphics& g)
{
    g.fillAll (strings::body);
    strings::rule (g, 0.0f, (float) getWidth(), 84.5f, strings::line);      // the tabs ring on this one
    strings::rule (g, 0.0f, (float) getWidth(), (float) getHeight() - 32.5f, strings::line);
}

void SattariAutoPitchAudioProcessorEditor::paintOverChildren (juce::Graphics& g)
{
    //  The drop invite must go OVER the children: paint() renders beneath them,
    //  and the graph timeline fills the editor centre with an opaque panel — the
    //  first version drew the banner exactly where nobody could see it.
    if (dragActive)
    {
        //  A song is being dragged over the editor: invite the drop.
        const auto r = getLocalBounds().toFloat();
        g.setColour (strings::body.withAlpha (0.95f));
        g.fillRect (r);
        const float y = r.getCentreY() + 34.0f, half = juce::jmin (300.0f, r.getWidth() * 0.35f);
        strings::ring (g, r.getCentreX() - half, r.getCentreX() + half, y, true, 12.0f);
        g.setColour (strings::text);
        g.setFont (strings::font (34.0f, strings::Weight::light));
        g.drawText ("Drop the song to find its key and tempo", r.withSizeKeepingCentre (r.getWidth(), 60.0f).translated (0.0f, -14.0f),
                    juce::Justification::centred);
    }
}

bool SattariAutoPitchAudioProcessorEditor::isInterestedInFileDrag (const juce::StringArray& files)
{
    return files.size() == 1
        && audioProcessor.isSupportedAudioFile (juce::File (files[0]));
}

void SattariAutoPitchAudioProcessorEditor::fileDragEnter (const juce::StringArray&, int, int)
{
    dragActive = true;
    repaint();
}

void SattariAutoPitchAudioProcessorEditor::fileDragExit (const juce::StringArray&)
{
    dragActive = false;
    repaint();
}

void SattariAutoPitchAudioProcessorEditor::filesDropped (const juce::StringArray& files, int, int)
{
    dragActive = false;
    repaint();
    if (files.size() == 1)
    {
        audioProcessor.analyseSongFileAsync (juce::File (files[0]));
        //  The analysis lands in the KEY workspace — take the user there.
        setWorkspace (Workspace::key);
    }
}

void SattariAutoPitchAudioProcessorEditor::resized()
{
    //  Header (presets, source) / tabs + engine / one workspace / status footer.
    auto all = getLocalBounds();
    auto header = all.removeFromTop (84).reduced (16, 0);
    auto footer = all.removeFromBottom (32).reduced (16, 0);
    const auto body = all.reduced (16, 12);

    auto top = header.removeFromTop (46).withTrimmedTop (9).withTrimmedBottom (7);
    title.setBounds (top.removeFromLeft (228));
    top.removeFromLeft (10);
    vocalRange.setBounds (top.removeFromRight (138));
    top.removeFromRight (6);
    vocalRangeCaption.setBounds (top.removeFromRight (46));
    top.removeFromRight (12);
    abRow.setBounds (top.removeFromRight (124));
    top.removeFromRight (8);
    savePresetButton.setBounds (top.removeFromRight (54));
    top.removeFromRight (6);
    const int presetWidth = juce::jmin (220, (top.getWidth() - 6) / 2);
    factoryPresets.setBounds (top.removeFromLeft (presetWidth));
    top.removeFromLeft (6);
    userPresets.setBounds (top.removeFromLeft (presetWidth));

    //  Tabs reach over the header line, because the chosen one rings on it.
    auto bar = header.withTrimmedTop (2).withTrimmedBottom (-7);
    for (auto& [button, target] : workspaceTabs)
    {
        const int width = juce::roundToInt (juce::GlyphArrangement::getStringWidth (lookAndFeel.getTextButtonFont (*button, 0), button->getButtonText())) + 22;
        button->setBounds (bar.removeFromLeft (width));
        bar.removeFromLeft (4);
    }
    auto engine = bar.withTrimmedTop (4).withTrimmedBottom (11);
    latencyReadout.setBounds (engine.removeFromRight (132));
    engine.removeFromRight (8);
    liveProfile.setBounds (engine.removeFromRight (132));
    engine.removeFromRight (6);
    extremeLiveButton.setBounds (engine.removeFromRight (54));
    engine.removeFromRight (6);
    liveModeButton.setBounds (engine.removeFromRight (54));

    auto foot = footer.withTrimmedTop (4).withTrimmedBottom (4);
    scanClipButton.setBounds (foot.removeFromRight (112));
    foot.removeFromRight (12);
    songStatusLabel.setBounds (foot.removeFromRight (foot.getWidth() / 2));
    foot.removeFromRight (8);
    headerSummary.setBounds (foot);

    const std::pair<juce::Component*, Workspace> panels[] {
        { &basicPanel, Workspace::dial }, { &lensPanel, Workspace::lens }, { &keyPanel, Workspace::key },
        { &harmonyPanel, Workspace::harmony }, { &editPanel, Workspace::edit }, { &proPanel, Workspace::advanced } };
    for (const auto& [panel, target] : panels)
    {
        panel->setVisible (target == workspace);
        panel->setBounds (target == workspace ? body : juce::Rectangle<int>());
    }
    const auto local = body.withZeroOrigin();
    switch (workspace)
    {
        case Workspace::dial:     layoutDial (local); break;
        case Workspace::lens:     layoutLens (local); break;
        case Workspace::key:      layoutKey (local); break;
        case Workspace::harmony:  layoutHarmony (local); break;
        case Workspace::edit:     layoutEdit (local); break;
        case Workspace::advanced: layoutAdvanced (local); break;
    }
}

void SattariAutoPitchAudioProcessorEditor::layoutDial (juce::Rectangle<int> area)
{
    auto left = area.removeFromLeft (juce::jlimit (204, 280, area.getWidth() * 21 / 100));
    auto right = area.removeFromRight (juce::jlimit (244, 330, area.getWidth() * 33 / 100));

    characterCaption.setBounds (left.removeFromTop (20));
    left.removeFromTop (4);
    const int tiles = juce::jmax (1, (int) characterTiles.size());
    const int tileHeight = juce::jmin (104, (left.getHeight() - 8 * (tiles - 1)) / tiles);
    for (auto& tile : characterTiles)
    {
        tile->setBounds (left.removeFromTop (tileHeight));
        left.removeFromTop (8);
    }

    oneDial.setBounds (area.reduced (10, 0));

    keyButton.setBounds (right.removeFromTop (96));
    right.removeFromTop (8);
    auto row = right.removeFromTop (28);
    const int third = (row.getWidth() - 12) / 3;
    followSongBtn.setBounds (row.removeFromLeft (third + 10));
    row.removeFromLeft (6);
    autoDetectBtn.setBounds (row.removeFromLeft (third + 10));
    row.removeFromLeft (6);
    setKeyBtn.setBounds (row);
    right.removeFromTop (8);
    keyHelp.setBounds (right.removeFromTop (42));
    right.removeFromTop (8);

    enableCorrection.setBounds (right.removeFromBottom (24));
    right.removeFromBottom (10);
    std::vector<std::pair<juce::Slider*, juce::Label*>> fine;
    if (audioProcessor.isPolyVariant())
        fine = { { &tonalFocusKnob, &tonalFocusCaption }, { &highTrackKnob, &highTrackCaption }, { &polyHarmonyKnob, &polyHarmonyCaption } };
    else
        fine = { { &retuneSpeed, &retuneSpeedCaption }, { &humanize, &humanizeCaption }, { &formantShift, &formantCaption } };
    fine.push_back ({ &outputGain, &outputCaption });
    const int pitch = juce::jlimit (44, 88, right.getHeight() / (int) fine.size());
    for (auto& [slider, caption] : fine)
        placeFine (*slider, *caption, right.removeFromTop (pitch).removeFromTop (40));
}

void SattariAutoPitchAudioProcessorEditor::layoutLens (juce::Rectangle<int> area)
{
    auto bar = area.removeFromTop (28);
    lensCapture.setBounds (bar.removeFromLeft (140));
    bar.removeFromLeft (8);
    lensUse.setBounds (bar.removeFromLeft (158));
    lensRedo.setBounds (bar.removeFromRight (64));
    bar.removeFromRight (6);
    lensUndo.setBounds (bar.removeFromRight (64));
    area.removeFromTop (8);

    auto fineRow = area.removeFromBottom (44);
    area.removeFromBottom (12);
    const std::pair<juce::Slider*, juce::Label*> fine[] {
        { &lensSpeed, &lensSpeedCaption }, { &lensTransition, &lensTransitionCaption }, { &lensFlex, &lensFlexCaption },
        { &lensHumanize, &lensHumanizeCaption }, { &lensVibrato, &lensVibratoCaption } };
    const int gap = 22, width = (fineRow.getWidth() - 4 * gap) / 5;
    for (const auto& [slider, caption] : fine)
    {
        placeFine (*slider, *caption, fineRow.removeFromLeft (width));
        fineRow.removeFromLeft (gap);
    }

    auto amountColumn = area.removeFromRight (64);
    area.removeFromRight (8);
    lensAmountCaption.setBounds (amountColumn.removeFromTop (20));
    lensAmount.setBounds (amountColumn);
    pitchLens.setBounds (area);
}

void SattariAutoPitchAudioProcessorEditor::layoutEdit (juce::Rectangle<int> area)
{
    auto bar = area.removeFromTop (28);
    capturePitchEdits.setBounds (bar.removeFromLeft (140));
    bar.removeFromLeft (8);
    usePitchEdits.setBounds (bar.removeFromLeft (158));
    bar.removeFromLeft (8);
    graphTimeCorrection.setBounds (bar.removeFromLeft (150));
    bar.removeFromLeft (12);
    pitchEditStatus.setBounds (bar);
    area.removeFromTop (6);

    auto commands = area.removeFromTop (28);
    for (auto* button : { &undoPitchEdit, &redoPitchEdit, &splitPitchEdit, &joinPitchEdit, &deletePitchEdit, &clearPitchEdits })
    {
        button->setBounds (commands.removeFromLeft (66));
        commands.removeFromLeft (6);
    }
    fitPitchEdit.setBounds (commands.removeFromRight (52));
    commands.removeFromRight (4);
    zoomInPitchEdit.setBounds (commands.removeFromRight (34));
    commands.removeFromRight (4);
    zoomOutPitchEdit.setBounds (commands.removeFromRight (34));
    area.removeFromTop (4);
    pitchEditHelp.setBounds (area.removeFromTop (22));
    area.removeFromTop (4);

    auto controls = area.removeFromBottom (102);
    area.removeFromBottom (10);
    const std::pair<juce::Label*, juce::Slider*> cells[] {
        { &objectAmountLabel, &objectAmount }, { &objectRetuneLabel, &objectRetune }, { &objectTransitionLabel, &objectTransition },
        { &objectHumanizeLabel, &objectHumanize }, { &objectVibratoLabel, &objectVibrato }, { &objectFormantLabel, &objectFormant },
        { &objectTimeLabel, &objectTime }, { &objectGainLabel, &objectGain } };
    const int gap = 18, width = (controls.getWidth() - 3 * gap) / 4;
    for (int i = 0; i < 8; ++i)
    {
        auto cell = juce::Rectangle<int> (controls.getX() + (i % 4) * (width + gap), controls.getY() + (i / 4) * 54, width, 46);
        cells[i].first->setBounds (cell.removeFromTop (17));
        cells[i].second->setBounds (cell);
    }
    pitchEditTimeline.setBounds (area);
}

void SattariAutoPitchAudioProcessorEditor::layoutAdvanced (juce::Rectangle<int> area)
{
    //  Three columns of cards. Heights are natural at the minimum window and
    //  stretch evenly with it, so a large window is spacious rather than empty.
    proPanel.cards.clear();
    const bool poly = audioProcessor.isPolyVariant();
    const int gap = 30, columnWidth = (area.getWidth() - 2 * gap) / 3;
    const float k = juce::jlimit (1.0f, 1.55f, (float) area.getHeight() / 606.0f);
    const auto px = [k] (int v) { return juce::roundToInt ((float) v * k); };
    const auto card = [this] (juce::Rectangle<int>& column, int height, const char* cardTitle)
    {
        const auto r = column.removeFromTop (height);
        column.removeFromTop (12);
        proPanel.cards.push_back ({ r, cardTitle });
        return r.withTrimmedTop (32).withTrimmedBottom (8);
    };

    auto c1 = area.removeFromLeft (columnWidth);
    area.removeFromLeft (gap);
    auto c2 = area.removeFromLeft (columnWidth);
    area.removeFromLeft (gap);
    auto c3 = area;

    {
        auto in = card (c1, 40 + px (25) * 7 + px (34), "ENGINE");
        for (auto* t : { &doNoHarm, &formantPreserve, &classicMode, &midiTarget, &polyphonic, &scaleLock, &neuralPitch })
            t->setBounds (in.removeFromTop (px (25)).withSizeKeepingCentre (in.getWidth(), 24));
        auto row = in.withSizeKeepingCentre (in.getWidth(), 26);
        styleCaptionLabel.setBounds (row.removeFromLeft (50));
        styleSelect.setBounds (row);
    }
    {
        auto in = card (c1, 40 + px (48) * 2 + 24, "INPUT AND REFERENCE");
        placeFine (inputGain, inputCaption, in.removeFromTop (px (48)).removeFromTop (40));
        placeFine (referenceDetune, referenceDetuneCaption, in.removeFromTop (px (48)).removeFromTop (40));
        followReference.setBounds (in.removeFromTop (24));
    }
    {
        auto in = card (c1, c1.getHeight(), "STATUS");
        midiLearnButton.setBounds (in.removeFromBottom (28).removeFromLeft (130));
        in.removeFromBottom (6);
        traceStatus.setBounds (in.removeFromTop (51));      // three lines each
        in.removeFromTop (juce::jlimit (0, 12, in.getHeight() - 51));
        keyDetectionStatus.setBounds (in.removeFromTop (51));
    }

    {
        const int knob = px (84);
        auto in = card (c2, 40 + knob * 2 + 6, "FEEL AND VIBRATO");
        const auto knobRow = [] (juce::Rectangle<int> row, int columns, std::initializer_list<std::pair<juce::Slider*, juce::Label*>> knobs)
        {
            const int w = row.getWidth() / columns;
            for (const auto& [slider, caption] : knobs) placeMini (*slider, *caption, row.removeFromLeft (w));
        };
        knobRow (in.removeFromTop (knob), 4, { { &flexAmt, &flexAmtCaption }, { &transition, &transitionCaption },
                                               { &throat, &throatCaption }, { &vibratoKnob, &vibratoCaption } });
        in.removeFromTop (6);
        knobRow (in.removeFromTop (knob), 4, { { &addVibrato, &addVibratoCaption }, { &vibratoRate, &vibratoRateCaption },
                                               { &vibratoOnset, &vibratoOnsetCaption } });
    }
    {
        auto in = card (c2, 40 + px (46) * 3, poly ? "SINGLE VOICE MODE" : "POLYPHONIC MODE");
        const std::array<std::pair<juce::Slider*, juce::Label*>, 3> rows = poly
            ? std::array<std::pair<juce::Slider*, juce::Label*>, 3> { { { &retuneSpeed, &retuneSpeedCaption }, { &humanize, &humanizeCaption }, { &formantShift, &formantCaption } } }
            : std::array<std::pair<juce::Slider*, juce::Label*>, 3> { { { &tonalFocusKnob, &tonalFocusCaption }, { &highTrackKnob, &highTrackCaption }, { &polyHarmonyKnob, &polyHarmonyCaption } } };
        for (const auto& [slider, caption] : rows)
            placeFine (*slider, *caption, in.removeFromTop (px (46)).removeFromTop (40));
    }
    {
        auto in = card (c2, c2.getHeight(), "TRANSPOSE TO KEY");
        auto row = in.removeFromTop (28);
        matchKeyButton.setBounds (row.removeFromRight (84));
        row.removeFromRight (6);
        transposeMode.setBounds (row);
        in.removeFromTop (4);
        placeFine (transposeSemis, transposeCaption, in.removeFromTop (40));
        in.removeFromTop (2);
        transposeReadout.setBounds (in.removeFromTop (20));
    }

    {
        auto in = card (c3, c3.getHeight(), "TRACK KEY MAP");
        useKeyMap.setBounds (in.removeFromTop (24));
        in.removeFromTop (6);
        auto row = in.removeFromTop (28);
        scanTrackButton.setBounds (row.removeFromLeft ((row.getWidth() - 8) / 2));
        row.removeFromLeft (8);
        clearMapButton.setBounds (row);
        in.removeFromTop (8);
        keyMapStatusLabel.setBounds (in.removeFromBottom (66));
        in.removeFromBottom (4);
        keyMapTimeline.setBounds (in);
    }
    proPanel.repaint();
}

void SattariAutoPitchAudioProcessorEditor::layoutKey (juce::Rectangle<int> area)
{
    auto k = area;
    const bool haveModel = songModelSeenRegions > 0;
    keyHintLabel.setVisible (! haveModel);
    if (! haveModel)
    {
        //  Reachable before a scan too: it is a saved parameter.
        followSongMapButton.setBounds (k.removeFromTop (28).removeFromRight (190));
        k.removeFromTop (8);
        keyHintLabel.setBounds (k);
        //  Zero EVERY populated-state child, not just some: going populated
        //  -> empty (clearSongFileResult, or loading a project) otherwise
        //  leaves these floating at their last bounds over the drop hint.
        for (auto* c : { (juce::Component*) &keyBigLabel, (juce::Component*) &keyMetaLabel,
                         (juce::Component*) &keyAltLabel, (juce::Component*) &songMapView,
                         (juce::Component*) &keySectionsLabel,
                         (juce::Component*) &keyChordsLabel, (juce::Component*) &keyModsLabel,
                         (juce::Component*) &keyInspectorLabel,
                         (juce::Component*) &regionRootBox, (juce::Component*) &regionScaleBox,
                         (juce::Component*) &regionApplyButton })
            c->setBounds ({});
    }
    else
    {
        auto head = k.removeFromTop (52);
        keyBigLabel.setBounds (head.removeFromLeft (juce::jmax (260, head.getWidth() / 2)));
        //  Follow Song Map sits WITH the map it follows, not in a drawer.
        followSongMapButton.setBounds (head.removeFromRight (190).reduced (0, 12));
        keyMetaLabel.setBounds (k.removeFromTop (24));
        keyAltLabel.setBounds (k.removeFromTop (20));
        k.removeFromTop (6);

        //  Region editing row: pick a region on the map, set its key.
        auto editRow = k.removeFromBottom (26);
        regionApplyButton.setBounds (editRow.removeFromLeft (150));
        editRow.removeFromLeft (8);
        regionRootBox.setBounds (editRow.removeFromLeft (80));
        editRow.removeFromLeft (6);
        regionScaleBox.setBounds (editRow.removeFromLeft (90));
        editRow.removeFromLeft (12);
        keyInspectorLabel.setBounds (editRow);
        k.removeFromBottom (4);
        keyModsLabel.setBounds (k.removeFromBottom (20));
        keyChordsLabel.setBounds (k.removeFromBottom (20));
        keySectionsLabel.setBounds (k.removeFromBottom (20));
        k.removeFromBottom (6);
        songMapView.setBounds (k);
    }
}

void SattariAutoPitchAudioProcessorEditor::layoutHarmony (juce::Rectangle<int> area)
{
    auto h = area;
    //  Natural at the minimum window, roomier in a larger one.
    const float k = juce::jlimit (1.0f, 1.45f, (float) area.getHeight() / 600.0f);
    harmonyPanel.cards.clear();
    auto top = h.removeFromTop (30);
    harmonyHeaderLabel.setBounds (top.removeFromLeft (118));
    harmonyModeBox.setBounds (top.removeFromLeft (230).reduced (0, 2));
    top.removeFromLeft (10);
    harmonyVoiceOnly.setBounds (top.removeFromLeft (126).reduced (0, 3));
    h.removeFromTop (4);
    harmonyStatusLabel.setBounds (h.removeFromTop (22));
    h.removeFromTop (6);

    const std::array<juce::Slider*, 12> macroSliders {
        &harmonyMix, &harmonyLead, &harmonyGlide, &harmonyHumanPitch,
        &harmonyHumanTime, &harmonyVibratoRate, &harmonyEnsemble, &harmonyEnsembleDepth,
        &harmonyEnsembleRate, &harmonyEnsembleSpread, &harmonyLowCut,
        &harmonyHighCut
    };
    for (int rowIndex = 0; rowIndex < 2; ++rowIndex)
    {
        auto macroRow = h.removeFromTop (juce::roundToInt (54.0f * k));
        const int first = rowIndex == 0 ? 0 : 6;
        const int count = 6;
        const int cells = 6;
        const int cellWidth = macroRow.getWidth() / cells;
        for (int i = 0; i < count; ++i)
        {
            auto cell = macroRow.removeFromLeft (cellWidth).reduced (3, 0);
            harmonyMacroLabels[(size_t) (first + i)].setBounds (cell.removeFromTop (16));
            macroSliders[(size_t) (first + i)]->setBounds (cell.reduced (0, 2));
        }
    }
    h.removeFromTop (6);

    for (int v = 0; v < 4; ++v)
    {
        auto& strip = harmonyVoices[(size_t) v];
        const auto card = h.removeFromTop (juce::roundToInt (96.0f * k));
        harmonyPanel.cards.push_back ({ card, {} });
        auto voiceArea = card.reduced (10, 0).withSizeKeepingCentre (card.getWidth() - 20, 84);
        auto row = voiceArea.removeFromTop (36);
        strip.caption.setBounds (row.removeFromLeft (36));
        strip.enable.setBounds (row.removeFromLeft (50).reduced (2, 6));
        strip.solo.setBounds (row.removeFromLeft (34).reduced (2, 5));
        row.removeFromLeft (6);
        strip.role.setBounds (row.removeFromLeft (138).reduced (0, 4));
        row.removeFromLeft (8);
        strip.degrees.setBounds (row.removeFromLeft (112).reduced (0, 6));
        row.removeFromLeft (6);
        strip.octave.setBounds (row.removeFromLeft (112).reduced (0, 6));
        row.removeFromLeft (10);
        strip.readout.setBounds (row);

        const std::array<juce::Slider*, 6> sliders {
            &strip.level, &strip.pan, &strip.delay, &strip.detune, &strip.vibrato, &strip.formant
        };
        const std::array<juce::Label*, 6> labels {
            &strip.levelLabel, &strip.panLabel, &strip.delayLabel,
            &strip.detuneLabel, &strip.vibratoLabel, &strip.formantLabel
        };
        const int cellWidth = voiceArea.getWidth() / 6;
        for (int i = 0; i < 6; ++i)
        {
            auto cell = voiceArea.removeFromLeft (cellWidth).reduced (4, 0);
            labels[(size_t) i]->setBounds (cell.removeFromTop (16));
            sliders[(size_t) i]->setBounds (cell);
        }
        h.removeFromTop (6);
    }
    harmonyPanel.repaint();
}
