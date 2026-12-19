#pragma once

#include <JuceHeader.h>
#include "DesignTokens.h"
#include "PerformanceFeatures.h"

namespace stemdeck
{
namespace workflow_detail
{
inline void styleButton (juce::TextButton& button)
{
    button.setColour (juce::TextButton::buttonColourId, tokens::c (tokens::bgControl));
    button.setColour (juce::TextButton::buttonOnColourId, tokens::c (tokens::selected));
    button.setColour (juce::TextButton::textColourOffId, tokens::c (tokens::fgSecondary));
    button.setColour (juce::TextButton::textColourOnId, tokens::c (tokens::barText));
}

inline void drawPanelBackground (juce::Graphics& g, juce::Rectangle<int> bounds,
                                 const juce::String& title,
                                 const juce::String& subtitle = {})
{
    g.fillAll (tokens::c (tokens::bgApp));
    auto header = bounds.reduced (20).removeFromTop (58);
    g.setColour (tokens::c (tokens::fgPrimary));
    g.setFont (tokens::display (22.0f));     // the same title face as every Blocks page
    g.drawText (title, header.removeFromTop (30), juce::Justification::centredLeft);
    g.setColour (tokens::c (tokens::fgMuted));
    g.setFont (tokens::ui (tokens::tBody));
    g.drawText (subtitle, header, juce::Justification::centredLeft);
}
} // namespace workflow_detail

class SessionHistoryPanel final : public juce::Component,
                                  private juce::ListBoxModel
{
public:
    explicit SessionHistoryPanel (juce::File snapshotsDirectory)
        : directory (std::move (snapshotsDirectory)), list ("Session history", this)
    {
        setSize (680, 520);
        setTitle ("Earlier versions");
        setDescription ("Versions of this project you kept. Add a note to one, or go back to it.");

        list.setRowHeight (50);
        list.setColour (juce::ListBox::backgroundColourId, tokens::c (tokens::bgWell));
        list.setColour (juce::ListBox::outlineColourId, tokens::c (tokens::borderSubtle));
        list.setOutlineThickness (1);
        list.getVerticalScrollBar().setColour (juce::ScrollBar::thumbColourId, tokens::c (tokens::fgFaint));   // was JUCE's default blue
        addAndMakeVisible (list);

        note.setMultiLine (true);
        note.setReturnKeyStartsNewLine (true);
        note.setTextToShowWhenEmpty (juce::String::fromUTF8 ("Add a note to this version\xe2\x80\xa6"),
                                     tokens::c (tokens::fgMuted));
        note.setColour (juce::TextEditor::backgroundColourId, tokens::c (tokens::bgWell));
        note.setColour (juce::TextEditor::textColourId, tokens::c (tokens::fgPrimary));
        note.setColour (juce::TextEditor::outlineColourId, tokens::c (tokens::borderSubtle));
        note.setAccessible (true);
        note.setTitle ("Note for this version");
        addAndMakeVisible (note);

        configure (create, "Keep a version");
        create.setTooltip ("Keep the project as it is now, to come back to");
        configure (restore, "Go back to this");
        restore.setTooltip ("Open the chosen version in place of the project now");
        configure (saveNote, "Save note");
        saveNote.setTooltip ("Keep the note with the chosen version");
        configure (reveal, "Show file");
        reveal.setTooltip ("Show the version's file on disk");
        configure (remove, "Delete");
        remove.setTooltip ("Delete the chosen version");
        // Red words at rest, a red tint on hover: the look's danger role. A text colour set
        // here was never drawn, because the look picks the colour by role.
        remove.getProperties().set ("buttonRole", "danger");

        create.onClick = [this] { if (onCreate) onCreate(); };
        restore.onClick = [this]
        {
            if (auto file = selectedFile(); file.existsAsFile() && onRestore)
                onRestore (file);
        };
        saveNote.onClick = [this]
        {
            if (auto file = selectedFile(); file.existsAsFile())
            {
                noteFileFor (file).replaceWithText (note.getText());
                noteLines.set (list.getSelectedRow(), juce::StringArray::fromLines (note.getText().trim())[0]);
                list.repaintRow (list.getSelectedRow());
                if (onStatus) onStatus ("Note saved");
            }
        };
        reveal.onClick = [this]
        {
            if (auto file = selectedFile(); file.existsAsFile())
                file.revealToUser();
        };
        remove.onClick = [this]
        {
            if (auto file = selectedFile(); file.existsAsFile() && onDelete)
                onDelete (file);
        };
        refresh();
    }

    std::function<void()> onCreate;
    std::function<void (juce::File)> onRestore;
    std::function<void (juce::File)> onDelete;
    std::function<void (juce::String)> onStatus;

    void refresh()
    {
        files.clear();
        directory.findChildFiles (files, juce::File::findFiles, false,
                                  "Snapshot_*.stemdeck");
        std::sort (files.begin(), files.end(), [] (const auto& a, const auto& b)
        {
            return a.getLastModificationTime() > b.getLastModificationTime();
        });
        noteLines.clear();
        for (const auto& f : files)
            noteLines.add (noteFileFor (f).existsAsFile()
                               ? juce::StringArray::fromLines (noteFileFor (f).loadFileAsString().trim())[0]
                               : juce::String());
        list.updateContent();
        if (! files.isEmpty() && list.getSelectedRow() < 0)
            list.selectRow (0);
        updateButtons();
        repaint();
    }

    void paint (juce::Graphics& g) override
    {
        workflow_detail::drawPanelBackground (
            g, getLocalBounds(), "Earlier versions",
            files.isEmpty() ? "None kept yet. Keep a version before a big change."
                            : juce::String (files.size()) + (files.size() == 1 ? " version" : " versions")
                                + juce::String::fromUTF8 (", newest first"));
        g.setColour (tokens::c (tokens::fgSecondary));
        g.setFont (tokens::ui (tokens::tCaption + 1.0f, true));
        g.drawText ("Versions", list.getBounds().translated (0, -20),
                    juce::Justification::centredLeft);
        g.drawText ("Note", note.getBounds().translated (0, -20),
                    juce::Justification::centredLeft);
    }

    void resized() override
    {
        auto bounds = getLocalBounds().reduced (20);
        bounds.removeFromTop (78);
        auto buttons = bounds.removeFromBottom (34);
        bounds.removeFromBottom (tokens::gap9);              // the actions sat flush on the list
        auto noteArea = bounds.removeFromRight (238);
        bounds.removeFromRight (12);
        list.setBounds (bounds);
        note.setBounds (noteArea);

        create.setBounds (buttons.removeFromLeft (118));
        buttons.removeFromLeft (8);
        restore.setBounds (buttons.removeFromLeft (112));
        buttons.removeFromLeft (8);
        saveNote.setBounds (buttons.removeFromLeft (94));
        buttons.removeFromLeft (8);
        reveal.setBounds (buttons.removeFromLeft (76));
        remove.setBounds (buttons.removeFromRight (76));   // the one that cannot be undone stands apart
    }

private:
    int getNumRows() override { return files.size(); }
    void selectedRowsChanged (int) override
    {
        loadSelectedNote();
        updateButtons();
    }

    void paintListBoxItem (int row, juce::Graphics& g, int width, int height,
                           bool selected) override
    {
        if (! juce::isPositiveAndBelow (row, files.size()))
            return;
        const auto& file = files.getReference (row);
        auto area = juce::Rectangle<int> (0, 0, width, height).reduced (7, 5);
        if (selected)
        {
            g.setColour (tokens::c (tokens::bgControlHover));
            g.fillRoundedRectangle (area.toFloat(), tokens::radiusControl);
        }
        // The row says when, then the note: the old title was the file's stamp
        // ("2026-12-18 05-32-16") with the same time again underneath.
        g.setColour (tokens::c (tokens::fgPrimary));
        g.setFont (tokens::ui (tokens::tBody, true));
        auto text = area.reduced (10, 4);
        // Time::formatted goes through wcsftime, which fails on any non-ASCII
        // character in the C locale; JUCE then grows its buffer forever (the
        // history page hung on the first saved version). Format each part in
        // ASCII and put the bullet in afterwards.
        const auto when = file.getLastModificationTime();
        const auto noteLine = noteLines[row];
        // A version without a note shows its time alone, centred: "No note" under every
        // row was noise that hid the rows that do have one.
        g.drawText (when.formatted ("%a %b %d, %Y") + juce::String::fromUTF8 ("  \xe2\x80\xa2  ")
                        + when.formatted ("%I:%M %p"),
                    noteLine.isEmpty() ? text : text.removeFromTop (21), juce::Justification::centredLeft, true);
        if (noteLine.isEmpty()) return;
        g.setColour (tokens::c (tokens::fgSecondary));
        g.setFont (tokens::ui (tokens::tCaption + 1.0f));
        g.drawText (noteLine, text, juce::Justification::centredLeft, true);
    }

    void configure (juce::TextButton& button, const juce::String& label)
    {
        button.setButtonText (label);
        workflow_detail::styleButton (button);
        addAndMakeVisible (button);
    }

    static juce::String displayName (const juce::File& file)
    {
        return file.getFileNameWithoutExtension()
            .replaceCharacter ('_', ' ')
            .replaceFirstOccurrenceOf ("Snapshot ", "");
    }

    static juce::File noteFileFor (const juce::File& file)
    {
        return file.getSiblingFile (file.getFileNameWithoutExtension() + ".note.txt");
    }

    juce::File selectedFile() const
    {
        const auto row = list.getSelectedRow();
        return juce::isPositiveAndBelow (row, files.size())
                   ? files.getReference (row) : juce::File();
    }

    void loadSelectedNote()
    {
        const auto file = selectedFile();
        note.setText (file.existsAsFile() && noteFileFor (file).existsAsFile()
                          ? noteFileFor (file).loadFileAsString() : juce::String(),
                      false);
    }

    void updateButtons()
    {
        const bool selected = selectedFile().existsAsFile();
        restore.setEnabled (selected);
        saveNote.setEnabled (selected);
        reveal.setEnabled (selected);
        remove.setEnabled (selected);
    }

    juce::File directory;
    juce::Array<juce::File> files;
    juce::StringArray noteLines;   // first line of each version's note, read in refresh()
    juce::ListBox list;
    juce::TextEditor note;
    juce::TextButton create, restore, saveNote, reveal, remove;
};

class DiagnosticsPanel final : public juce::Component
{
public:
    explicit DiagnosticsPanel (juce::String reportText) : report (std::move (reportText))
    {
        setSize (680, 520);
        setTitle ("Health check");
        setDescription ("A report on how Songboard is running, to send when something goes wrong. No audio or file paths.");
        text.setMultiLine (true);
        text.setReadOnly (true);
        text.setScrollbarsShown (true);
        // Colours before the text: TextEditor colours text as it is inserted, so text
        // set first came out in the default white, unreadable on the light well.
        text.setColour (juce::TextEditor::backgroundColourId, tokens::c (tokens::bgWell));
        text.setColour (juce::TextEditor::textColourId, tokens::c (tokens::fgPrimary));
        text.setColour (juce::TextEditor::outlineColourId, tokens::c (tokens::borderSubtle));
        text.setFont (juce::FontOptions (juce::Font::getDefaultMonospacedFontName(), 12.0f, juce::Font::plain));
        text.setText (report, false);
        text.setTitle ("Health report");
        addAndMakeVisible (text);
        workflow_detail::styleButton (copy);
        workflow_detail::styleButton (save);
        copy.setButtonText ("Copy report");
        copy.setTooltip ("Copy the report to paste into an email or message");
        save.setButtonText (juce::String::fromUTF8 ("Save\xe2\x80\xa6"));
        save.setTooltip ("Save the report as a text file");
        copy.onClick = [this]
        {
            juce::SystemClipboard::copyTextToClipboard (report);
            copy.setButtonText ("Copied");
        };
        save.onClick = [this] { if (onSave) onSave (report); };
        addAndMakeVisible (copy);
        addAndMakeVisible (save);
    }

    std::function<void (juce::String)> onSave;

    void paint (juce::Graphics& g) override
    {
        workflow_detail::drawPanelBackground (
            g, getLocalBounds(), "Health check",
            "To send when something goes wrong. No audio or personal file paths are in it.");
    }

    void resized() override
    {
        auto area = getLocalBounds().reduced (20);
        area.removeFromTop (68);
        auto actions = area.removeFromBottom (34);
        text.setBounds (area);
        actions.removeFromTop (6);
        copy.setBounds (actions.removeFromLeft (110));
        actions.removeFromLeft (8);
        save.setBounds (actions.removeFromLeft (80));
    }

private:
    juce::String report;
    juce::TextEditor text;
    juce::TextButton copy, save;
};

class OnboardingPanel final : public juce::Component
{
public:
    OnboardingPanel()
    {
        setSize (640, 470);
        setTitle ("Welcome to Sattari Songboard");
        setDescription ("From an empty set to a finished live recording in four steps.");
        workflow_detail::styleButton (back);
        workflow_detail::styleButton (next);
        workflow_detail::styleButton (skip);
        back.setButtonText ("Back");
        next.setButtonText ("Continue");
        skip.setButtonText ("Skip");
        back.onClick = [this] { page = juce::jmax (0, page - 1); update(); };
        next.onClick = [this]
        {
            if (page < 3) { ++page; update(); }
            else if (onFinish) onFinish();
        };
        skip.onClick = [this] { if (onFinish) onFinish(); };
        addAndMakeVisible (back);
        addAndMakeVisible (next);
        addAndMakeVisible (skip);
        update();
    }

    std::function<void()> onFinish;

    void paint (juce::Graphics& g) override
    {
        static const char* titles[] = {
            "Connect your sound", "Load your music",
            "Perform and record", "Fix it, then export"
        };
        // Names only what is on screen today: Perform, Arrange, Library, Tools, the
        // master page. The old text sent people to "Sets", "Replay" and a "deck".
        static const char* bodies[] = {
            "Pick your speakers in Tools, Audio setup. A 256-sample buffer is a good start. For a mic, guitar or MIDI keyboard, click the empty part of the board and choose it.",
            "Open Library and choose a music folder, or click the board and choose a song. Songboard finds each song's tempo and key, and splits it into vocals, drums, bass and other.",
            "Each channel is a row of stems: tap one to switch it on or off. The crossfader is in the black bar. Press Record before you start; every move is kept, so you can change it later.",
            "Arrange shows your take as blocks: run a vocal 8 bars longer, fade an end, hand over sooner. When it sounds right, press Export mix there or on the master page."
        };
        workflow_detail::drawPanelBackground (
            g, getLocalBounds(), "Welcome to Sattari Songboard",
            "Step " + juce::String (page + 1) + " of 4");
        auto area = getLocalBounds().reduced (42);
        area.removeFromTop (102);
        // Progress: a light track with one ink segment per step done, so step 1
        // does not read as finished. Channel colours are stem colours: not here.
        {
            auto track = area.removeFromTop (5).toFloat();
            g.setColour (tokens::c (tokens::bgWell2));
            g.fillRoundedRectangle (track, 2.5f);
            g.setColour (tokens::c (tokens::fgPrimary));
            g.fillRoundedRectangle (track.withWidth (track.getWidth() * (float) (page + 1) / 4.0f), 2.5f);
        }
        area.removeFromTop (25);
        g.setColour (tokens::c (tokens::fgPrimary));
        g.setFont (juce::FontOptions (26.0f, juce::Font::bold));
        g.drawFittedText (titles[page], area.removeFromTop (54),
                          juce::Justification::centredLeft, 2);
        area.removeFromTop (12);
        g.setColour (tokens::c (tokens::fgSecondary));
        g.setFont (juce::FontOptions (15.0f));
        g.drawFittedText (bodies[page], area.removeFromTop (120),
                          juce::Justification::topLeft, 5);
        g.setColour (tokens::c (tokens::fgMuted));
        g.setFont (juce::FontOptions (11.0f));
        g.drawText ("Open this guide again any time: Tools, then Guide.",
                    area.removeFromBottom (35), juce::Justification::centredLeft);
    }

    void resized() override
    {
        auto actions = getLocalBounds().reduced (22).removeFromBottom (34);
        skip.setBounds (actions.removeFromLeft (70));
        next.setBounds (actions.removeFromRight (110));
        actions.removeFromRight (8);
        back.setBounds (actions.removeFromRight (78));
    }

private:
    void update()
    {
        back.setEnabled (page > 0);
        next.setButtonText (page == 3 ? "Start" : "Continue");
        repaint();
    }

    int page = 0;
    juce::TextButton back, next, skip;
};

class PerformanceFlowPanel final : public juce::Component
{
public:
    struct State
    {
        int recipe = 1, length = 1, macro = 0, loopBars = 4;
        bool stemMorph = true, automaticContinuity = true, safeMode = false;
        juce::String looperStatus, continuityStatus;
        performance::RehearsalReport rehearsal;
    };

    explicit PerformanceFlowPanel (State initial) : state (std::move (initial))
    {
        setSize (720, 590);
        setTitle ("Transitions and looper");
        setDescription ("Automatic transitions, effects that build, a looper for the whole mix, and a check before you play.");
        setupCombo (recipe, { "Smooth blend", "Swap the bass", "Bridge on drums", "Hand over the vocal" }, state.recipe + 1);
        setupCombo (length, { "4 bars", "8 bars", "16 bars" }, state.length + 1);
        setupCombo (macro, { "Build", "Echo out", "Open up the space", "Lift the filter" }, state.macro + 1);
        setupCombo (loopLength, { "1 bar", "2 bars", "4 bars", "8 bars" },
                    state.loopBars == 1 ? 1 : state.loopBars == 2 ? 2 : state.loopBars == 8 ? 4 : 3);
        recipe.setTitle ("Kind of transition"); length.setTitle ("Transition length");
        macro.setTitle ("Effect that follows the music"); loopLength.setTitle ("Loop length");
        setupButton (runTransition, "Play the transition");
        setupButton (capture, "Loop the mix"); setupButton (play, "Play or stop");
        setupButton (overdub, "Add to it"); setupButton (clear, "Clear");
        setupButton (refresh, "Check again"); setupButton (safe, state.safeMode ? "Effects back on" : "Safe sound now");
        stemMorph.setButtonText ("Blend stem by stem");
        autoContinuity.setButtonText ("Keep playing if something fails");
        stemMorph.setTitle ("Blend stem by stem");
        autoContinuity.setTitle ("Keep playing if something fails");
        for (auto* toggle : { &stemMorph, &autoContinuity })
        {
            toggle->setColour (juce::ToggleButton::textColourId, tokens::c (tokens::fgSecondary));
            toggle->setColour (juce::ToggleButton::tickColourId, tokens::c (tokens::selected));
            toggle->setColour (juce::ToggleButton::tickDisabledColourId, tokens::c (tokens::fgMuted));
            addAndMakeVisible (*toggle);
        }
        stemMorph.setToggleState (state.stemMorph, juce::dontSendNotification);
        autoContinuity.setToggleState (state.automaticContinuity, juce::dontSendNotification);
        report.setMultiLine (true); report.setReadOnly (true); report.setScrollbarsShown (true);
        report.setTitle ("Before you play");
        report.setDescription ("Show readiness score, live looper state, continuity state, and recommended actions");
        report.setColour (juce::TextEditor::backgroundColourId, tokens::c (tokens::bgWell));
        report.setColour (juce::TextEditor::textColourId, tokens::c (tokens::fgSecondary));
        report.setColour (juce::TextEditor::outlineColourId, tokens::c (tokens::borderSubtle));
        addAndMakeVisible (report);
        runTransition.onClick = [this] { pushSettings(); if (onRunTransition) onRunTransition(); };
        capture.onClick = [this] { if (onCaptureLoop) onCaptureLoop (loopBars()); };
        play.onClick = [this] { if (onToggleLoop) onToggleLoop(); };
        overdub.onClick = [this] { if (onOverdub) onOverdub(); };
        clear.onClick = [this] { if (onClearLoop) onClearLoop(); };
        refresh.onClick = [this] { if (onRefresh) onRefresh(); };
        safe.onClick = [this] { if (onSafeMode) onSafeMode(); };
        recipe.onChange = length.onChange = macro.onChange = [this] { pushSettings(); };
        stemMorph.onClick = autoContinuity.onClick = [this] { pushSettings(); };
        updateState (state);
    }

    std::function<void (int,int,bool,int,bool)> onSettings;
    std::function<void()> onRunTransition, onToggleLoop, onOverdub, onClearLoop, onRefresh, onSafeMode;
    std::function<void(int)> onCaptureLoop;

    void updateState (State next)
    {
        state = std::move (next);
        safe.setButtonText (state.safeMode ? "Effects back on" : "Safe sound now");
        juce::String text;
        text << "Ready: " << state.rehearsal.score << " of 100\n";
        text << "Looper: " << state.looperStatus << "\n";
        text << "If something fails: " << state.continuityStatus << "\n\n";
        for (const auto& finding : state.rehearsal.findings)
        {
            const auto tag = finding.severity == performance::FindingSeverity::critical ? "Fix:"
                           : finding.severity == performance::FindingSeverity::warning ? "Check:" : "Note:";
            text << tag << "  " << finding.title << "\n     " << finding.action << "\n";
        }
        report.setText (text, false);
        repaint();
    }

    void paint (juce::Graphics& g) override
    {
        workflow_detail::drawPanelBackground (g, getLocalBounds(), "Transitions and looper",
            "Hands-free moves for the mix. Each one is recorded like any other move.");
        g.setColour (tokens::c (tokens::fgPrimary));
        g.setFont (tokens::display (tokens::tSmall));
        // Each heading sits in the gap ABOVE its row. They used to be centred on the
        // row's top edge, so the controls covered their lower half.
        for (const auto& item : std::array<std::pair<juce::String, juce::Component*>, 4> {{
            { "Transition", &recipe }, { "Effect that follows the music", &macro },
            { "Looper", &loopLength }, { "Before you play", &report } }})
        {
            const auto r = item.second->getBounds();
            g.drawText (item.first, juce::Rectangle<int> (r.getX(), r.getY() - 22, getWidth() - r.getX() - 20, 18),
                        juce::Justification::centredLeft);
        }
    }

    void resized() override
    {
        auto area = getLocalBounds().reduced (20); area.removeFromTop (82);
        auto transition = area.removeFromTop (36);
        recipe.setBounds (transition.removeFromLeft (150)); transition.removeFromLeft (8);
        length.setBounds (transition.removeFromLeft (100)); transition.removeFromLeft (8);
        stemMorph.setBounds (transition.removeFromLeft (170)); transition.removeFromLeft (8);
        runTransition.setBounds (transition.removeFromLeft (150));
        area.removeFromTop (30);
        auto fx = area.removeFromTop (36); macro.setBounds (fx.removeFromLeft (180));
        area.removeFromTop (30);
        auto loops = area.removeFromTop (36);
        loopLength.setBounds (loops.removeFromLeft (96)); loops.removeFromLeft (8);
        capture.setBounds (loops.removeFromLeft (112)); loops.removeFromLeft (6);
        play.setBounds (loops.removeFromLeft (100)); loops.removeFromLeft (6);
        overdub.setBounds (loops.removeFromLeft (88)); loops.removeFromLeft (6);
        clear.setBounds (loops.removeFromLeft (66));
        area.removeFromTop (30);
        auto bottom = area.removeFromBottom (36);
        autoContinuity.setBounds (bottom.removeFromLeft (240)); bottom.removeFromLeft (8);
        safe.setBounds (bottom.removeFromLeft (130)); bottom.removeFromLeft (8);
        refresh.setBounds (bottom.removeFromLeft (120));
        area.removeFromBottom (8); report.setBounds (area);
    }

private:
    void setupButton (juce::TextButton& button, const juce::String& label)
    { button.setButtonText (label); workflow_detail::styleButton (button); addAndMakeVisible (button); }
    void setupCombo (juce::ComboBox& combo, std::initializer_list<const char*> values, int selected)
    {
        int id = 1; for (auto* value : values) combo.addItem (value, id++);
        combo.setSelectedId (selected, juce::dontSendNotification);
        combo.setColour (juce::ComboBox::backgroundColourId, tokens::c (tokens::bgWell));
        addAndMakeVisible (combo);
    }
    int loopBars() const
    { static constexpr int bars[] { 1, 2, 4, 8 }; return bars[juce::jlimit (0, 3, loopLength.getSelectedItemIndex())]; }
    void pushSettings()
    {
        if (onSettings) onSettings (recipe.getSelectedItemIndex(), length.getSelectedItemIndex(),
                                    stemMorph.getToggleState(), macro.getSelectedItemIndex(),
                                    autoContinuity.getToggleState());
    }
    State state;
    juce::ComboBox recipe, length, macro, loopLength;
    juce::ToggleButton stemMorph, autoContinuity;
    juce::TextButton runTransition, capture, play, overdub, clear, refresh, safe;
    juce::TextEditor report;
};

} // namespace stemdeck
