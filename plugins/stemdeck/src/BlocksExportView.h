#pragma once

// The Export Center: every way a mix leaves the app, one row each, what is in it
// said in a sentence. The right side lists the tracks with the times they take over.
// The black bar says what is happening: progress and Cancel, then what was written
// and a button that shows it. The editor pushes Facts; the page owns no export state.
#include "BlocksFill.h"
#include "PlatformSupport.h"

namespace stemdeck::blocks
{

class BlocksExportView final : public juce::Component
{
public:
    enum Action { mix, mixAtTempo, stems, liveSet, tracklist, package, saveProject, bounce, lastRecording, sharePage, numActions };
    static constexpr int kTargets = 4, kRows = 5;      // loudness choices match the "exportLoudness" choices

    struct Facts
    {
        std::array<bool, numActions> can {};
        std::array<juce::String, kRows> blocked;       // why a row cannot be used, or empty
        int loudness = 0;
        juce::String tempo;                            // "Performed at 124.0 BPM"
        juce::StringArray times, tracks;               // the tracklist, as it would be written
        juce::String alsoHeard;
        bool running = false;
        float progress = 0.0f;
        juce::String words;                            // bar: what is happening, or what was done
        bool warns = false, canShow = false;
        bool operator== (const Facts& o) const
        {
            return can == o.can && blocked == o.blocked && loudness == o.loudness && tempo == o.tempo && times == o.times && tracks == o.tracks
                && alsoHeard == o.alsoHeard && running == o.running && progress == o.progress && words == o.words && warns == o.warns && canShow == o.canShow;
        }
    };
    struct Callbacks
    {
        std::function<void (Action)> onAction;
        std::function<void (int)>    onLoudness;
        std::function<void()>        onCancel, onShow, onClose;
    } callbacks;

    BlocksExportView()
    {
        setOpaque (true);
        setComponentID ("blocks-export");
        setTitle ("Export");
        setDescription ("Turn the mix into finished files.");
        setWantsKeyboardFocus (true);
        struct Entry { Action id; const char* label; const char* title; const char* hint; };
        static constexpr Entry entries[] {
            { mix,           "Export mix",       "Export the finished mix",        "One stereo WAV, with your master sound" },
            { mixAtTempo,    "Other tempo",      "Export the mix at another tempo", "Every clip, fade and move re-times. Keys stay the same." },
            { stems,         "Export stems",     "Export one file for each stem",  "Files that all start together and add up to the mix" },
            { liveSet,       "Export Live set",  "Export an Ableton Live set",     "A folder with a set you can open in Ableton Live 12" },
            { tracklist,     "Export tracklist", "Export the tracklist and cue sheet", "A text tracklist and a .cue file, with the times each track takes over" },
            { package,       "Whole session",    "Export the whole session",       "A folder with the project and every file it uses" },
            { saveProject,   "Save project",     "Save the project",               "Save this mix so you can come back to it" },
            { bounce,        "Bounce edits",     "Bounce the arrangement edits",   "Write each edited channel as a new audio file" },
            { lastRecording, "Last recording",   "Show the last recording",        "" },   // tooltip set below: it names the file manager
            { sharePage,     "Share page",       "Make a web page that plays the mix", "A folder with a web page that plays the mix and shows its tracks and stems. Open it, or upload it to a web host." } };
        static_assert (std::size (entries) == numActions);
        for (const auto& e : entries)
        {
            auto b = std::make_unique<BlockButton> (e.label, BlockButton::Style::control);
            b->setTitle (e.title); b->setTooltip (e.hint); hints[(size_t) e.id] = e.hint;
            b->setComponentID ("export-" + juce::String ((int) e.id));
            b->onClick = [this, id = e.id] { if (callbacks.onAction) callbacks.onAction (id); };
            addAndMakeVisible (*b);
            buttons[(size_t) e.id] = std::move (b);
        }
        hints[(size_t) lastRecording] = juce::String ("Show the last recorded take in ") + stemdeck::platform::fileManagerName;
        buttons[(size_t) lastRecording]->setTooltip (hints[(size_t) lastRecording]);
        static constexpr const char* names[] { "As is", "-16", "-14", "-9" };
        static constexpr const char* loudHints[] { "The mix keeps the level you performed at. The limiter still holds the ceiling.",
            "The mix is turned up or down to -16 LUFS", "The mix is turned up or down to -14 LUFS, what most streaming services use", "The mix is turned up or down to -9 LUFS, club level" };
        for (int t = 0; t < kTargets; ++t)
        {
            auto& b = loudness[(size_t) t];
            b.setButtonText (names[t]); b.setTooltip (loudHints[t]);
            b.setTitle (juce::String ("Mix loudness ") + (t == 0 ? "as performed" : juce::String (names[t]) + " LUFS"));
            b.onClick = [this, t] { if (callbacks.onLoudness) callbacks.onLoudness (t); };
            addAndMakeVisible (b);
        }
        auto bar = [this] (BlockButton& b, const char* title, const char* hint, std::function<void()> Callbacks::* call)
        {
            b.setTitle (title); b.setTooltip (hint);
            b.onClick = [this, call] { if (callbacks.*call) (callbacks.*call)(); };
            addChildComponent (b);
        };
        bar (cancel, "Cancel the export", "Stop now. Nothing unfinished is left behind.", &Callbacks::onCancel);
        bar (show, "Show the exported files", "Show what was just exported", &Callbacks::onShow);
        show.setTooltip (juce::String ("Show what was just exported in ") + stemdeck::platform::fileManagerName);
        bar (close, "Back", "Back to where you were. A running export carries on.", &Callbacks::onClose);
        close.setVisible (true);
        cancel.setComponentID ("export-cancel"); show.setComponentID ("export-show"); close.setComponentID ("export-close");
    }

    void setFacts (const Facts& f)
    {
        if (shown && f == facts) return;
        const bool wasDone = finished();
        bool bar = f.running != facts.running || f.canShow != facts.canShow || ! shown;
        shown = true;
        facts = f;
        bar = bar || wasDone != finished();
        for (size_t i = 0; i < buttons.size(); ++i)
        {
            const bool on = f.can[i] && ! (f.running && i != saveProject && i != lastRecording);
            buttons[i]->setEnabled (on);
            // A greyed button says why in its tooltip, not only in the row's words.
            const int row = i <= mixAtTempo ? 0 : i == stems ? 1 : i == liveSet ? 2 : i == tracklist || i == sharePage ? 3 : 4;
            buttons[i]->setTooltip (! on && f.running ? juce::String ("Wait for the export that is running, or cancel it")
                                  : ! on && f.blocked[(size_t) (i == sharePage ? 0 : row)].isNotEmpty() ? f.blocked[(size_t) (i == sharePage ? 0 : row)]
                                  : hints[i]);
        }
        for (int t = 0; t < kTargets; ++t) { loudness[(size_t) t].setOn (f.loudness == t); }       // a running export keeps the choice it started with
        if (bar) resized();
        repaint();
    }
    const Facts& getFacts() const noexcept { return facts; }
    juce::Button& button (Action a) { return *buttons[(size_t) a]; }
    juce::Button& cancelButton() { return cancel; }
    juce::Button& showButton() { return show; }
    juce::Button& loudnessButton (int t) { return loudness[(size_t) t]; }

    bool keyPressed (const juce::KeyPress& k) override
    {
        if (k != juce::KeyPress::escapeKey) return false;
        if (callbacks.onClose) callbacks.onClose();
        return true;
    }

    void resized() override
    {
        namespace T = stemdeck::tokens;
        namespace L = stemdeck::layout;
        auto area = getLocalBounds();
        foot = area.removeFromBottom (T::actionBarHeight);
        area.reduce (T::pageMargin, 0);
        auto top = area.removeFromTop (T::pageHeaderHeight);
        placeBack (close, top);
        heading = top;
        area.removeFromBottom (T::gap10);

        const auto f = L::columns (foot.reduced (T::pageMargin, 11), { L::Item::flexible (160, 400, 1.0f, 9, T::gap6),
                                   L::Item::fixed (facts.running ? 100 : 0, 10, 0) });
        footWords = f[0];
        cancel.setBounds (f[1]); cancel.setVisible (facts.running);

        const auto cols = L::columns (area, { L::Item::flexible (560, 780, 1.4f, 10, kGap), L::Item::flexible (220, 320, 0.6f, 5, 0) });
        list = cols[1];
        // A finished export is the page's result: a card on top, Show files beside it.
        auto left = cols[0];
        result = {};
        if (finished())
        {
            result = left.removeFromTop (kResult);
            left.removeFromTop (T::gap6);
            show.setBounds (result.reduced (T::gap10, 0).removeFromRight (130).withSizeKeepingCentre (130, 42));
        }
        show.setVisible (finished());
        const auto r = L::rows (left, { L::Item::flexible (88, 116, 0.0f, 5, T::gap6), L::Item::flexible (60, 116, 0.0f, 4, T::gap6),
                                          L::Item::flexible (60, 116, 0.0f, 4, T::gap6), L::Item::flexible (60, 116, 0.0f, 4, T::gap6),
                                          L::Item::flexible (88, 116, 0.0f, 5, 0), L::Item::flexible (0, 0, 1.0f, 0, 0) });
        for (int i = 0; i < kRows; ++i)
        {
            rows[(size_t) i] = r[(size_t) i];
            auto card = r[(size_t) i].reduced (T::gap10, T::gap6);
            const bool both = i == 0;
            const auto c = L::columns (card, { L::Item::flexible (180, 300, 1.0f, 9, T::gap10),
                                               L::Item::fixed (i == 1 || i == 2 ? kButton : kButton * 2 + T::gap5, 10, 0) });
            words[(size_t) i] = c[0];
            auto side = c[1];
            if (i == 4)
            {
                const auto lines = L::rows (side.withSizeKeepingCentre (side.getWidth(), juce::jmin (side.getHeight(), 2 * 36 + T::gap5)),
                                            { L::Item::flexible (28, 36, 0.0f, 5, T::gap5), L::Item::flexible (28, 36, 0.0f, 5, 0) });
                pair (lines[0], *buttons[package], *buttons[saveProject]);
                pair (lines[1], *buttons[bounce], *buttons[lastRecording]);
                continue;
            }
            if (both)
            {
                const auto lines = L::rows (side.withSizeKeepingCentre (side.getWidth(), juce::jmin (side.getHeight(), 2 * 36 + T::gap5)),
                                            { L::Item::flexible (28, 36, 0.0f, 5, T::gap5), L::Item::flexible (28, 36, 0.0f, 5, 0) });
                pair (lines[0], *buttons[mix], *buttons[mixAtTempo]);
                const auto chips = L::columns (lines[1], std::vector<L::Item> (kTargets, L::Item::flexible (44, 60, 1.0f, 5, T::gap5)));
                for (int t = 0; t < kTargets; ++t) loudness[(size_t) t].setBounds (chips[(size_t) t]);
                continue;
            }
            if (i == 3) { pair (side.withSizeKeepingCentre (side.getWidth(), juce::jmin (side.getHeight(), 42)), *buttons[tracklist], *buttons[sharePage]); continue; }
            buttons[(size_t) (i == 1 ? stems : liveSet)]->setBounds (side.withSizeKeepingCentre (side.getWidth(), juce::jmin (side.getHeight(), 42)));
        }
    }

    void paint (juce::Graphics& g) override
    {
        namespace T = stemdeck::tokens;
        g.fillAll (T::c (T::bgApp));
        auto line = heading;
        g.setColour (T::c (T::fgPrimary)); g.setFont (T::display (22.0f));
        g.drawText ("Export", line.removeFromLeft (92), juce::Justification::centredLeft, false);
        g.setColour (T::c (T::fgMuted)); g.setFont (T::ui (T::tBody));
        // One reason that blocks everything is said once, up here, in ink. Repeated
        // on every row it read as four different problems (2026-12-18 UX review).
        const auto shared = sharedBlock();
        g.setColour (T::c (shared.isNotEmpty() ? T::fgPrimary : T::fgMuted));
        g.drawText (shared.isNotEmpty() ? shared
                    : facts.tempo.isEmpty() ? juce::String ("Made from your arrangement as it is now.") : "Made from your arrangement as it is now. " + facts.tempo + ".",
                    line, juce::Justification::centredLeft, true);

        static constexpr const char* titles[] { "Final mix", "Mix stems", "Ableton Live set", "Tracklist and share page", "Session" };
        static constexpr const char* details[] {
            "One stereo WAV with your master level, effects and limiter. Choose how loud: as you played it, or -16, -14 or -9 LUFS.",
            "One WAV per stem, all the same length. They add up to the mix before auto master and the limiter.",
            "Your blocks as clips to keep editing, with fades, names and colours. No master effects.",
            "The tracks and their times, as text and a .cue file. Or a web page that plays the mix.",
            "Take the whole project with you, or keep a copy here." };
        for (size_t i = 0; i < rows.size(); ++i)
        {
            if (rows[i].isEmpty()) continue;
            g.setColour (T::c (T::blockOff).withAlpha (0.55f));
            g.fillRoundedRectangle (rows[i].toFloat(), T::radiusControl);
            auto text = words[i];
            const auto body = facts.blocked[i].isNotEmpty() && shared.isEmpty() ? facts.blocked[i] : juce::String (details[i]);
            const bool twoLines = juce::GlyphArrangement::getStringWidth (T::ui (T::tBody), body) > 0.9f * (float) text.getWidth() && text.getHeight() >= 24 + 36;
            const int bodyHeight = twoLines ? 36 : 18;  // never less than one full line: a short row cuts the text, it does not shrink it
            text = text.withSizeKeepingCentre (text.getWidth(), 24 + bodyHeight);
            g.setColour (T::c (T::fgPrimary)); g.setFont (T::display (16.0f));
            g.drawText (titles[i], text.removeFromTop (24), juce::Justification::centredLeft, true);
            g.setColour (T::c (T::fgMuted)); g.setFont (T::ui (T::tBody));
            g.drawFittedText (body, text, juce::Justification::topLeft, 2, 1.0f);
        }
        paintTracks (g);
        if (! result.isEmpty())
        {
            // "Wrote X: figures." reads as a headline (what was made) and a line (how it came out).
            g.setColour (T::c (facts.warns ? T::warn : T::blockInk).withAlpha (facts.warns ? 0.16f : 1.0f));
            g.fillRoundedRectangle (result.toFloat(), T::radiusControl);
            auto text = result.reduced (T::gap10 + 4, T::gap6).withTrimmedRight (130 + T::gap10);
            const auto made = facts.words.upToFirstOccurrenceOf (": ", false, false).trim();
            const auto how  = facts.words.fromFirstOccurrenceOf (": ", false, false).trim();
            const auto ink = T::c (facts.warns ? T::fgPrimary : T::barText);
            text = text.withSizeKeepingCentre (text.getWidth(), how.isEmpty() ? 24 : 24 + 20);
            g.setColour (ink); g.setFont (T::display (17.0f));
            g.drawFittedText (made, text.removeFromTop (24), juce::Justification::centredLeft, 1, 0.8f);
            if (how.isNotEmpty())
            {
                g.setColour (ink.withAlpha (0.8f)); g.setFont (T::ui (T::tBody));
                g.drawFittedText (sentence (how), text, juce::Justification::centredLeft, 1, 0.9f);
            }
        }

        g.setColour (T::c (T::barFace)); g.fillRect (foot);
        if (facts.running)
        {
            g.setColour (T::c (T::barControl)); g.fillRect (foot.withHeight (kProgress));
            g.setColour (T::c (T::barMeter));
            g.fillRect (foot.withHeight (kProgress).withWidth (juce::roundToInt ((float) foot.getWidth() * juce::jlimit (0.0f, 1.0f, facts.progress))));
        }
        g.setColour (T::c (facts.warns ? T::barWarn : T::barText));
        g.setFont (T::ui (T::tBody));
        if (! finished())   // said once, on the result card
            g.drawFittedText (facts.words, footWords, juce::Justification::centredLeft, 2, 1.0f);
    }

private:
    static constexpr int kGap = 24, kButton = 136, kProgress = 4, kResult = 72;

    // Done and something to show: the result card replaces the footer line.
    bool finished() const { return facts.canShow && ! facts.running && facts.words.isNotEmpty(); }
    static juce::String sentence (const juce::String& s) { return s.isEmpty() ? s : s.substring (0, 1).toUpperCase() + s.substring (1); }

    // The reason every export row is blocked, when it is one reason (nothing recorded yet).
    juce::String sharedBlock() const
    {
        for (int i = 0; i < 4; ++i)
            if (facts.blocked[(size_t) i].isEmpty() || facts.blocked[(size_t) i] != facts.blocked[0]) return {};
        return facts.blocked[0];
    }

    static void pair (juce::Rectangle<int> area, juce::Component& a, juce::Component& b)
    {
        const auto c = stemdeck::layout::columns (area, std::vector<stemdeck::layout::Item> (2, stemdeck::layout::Item::flexible (80, kButton, 1.0f, 5, stemdeck::tokens::gap5)));
        a.setBounds (c[0]); b.setBounds (c[1]);
    }

    void paintTracks (juce::Graphics& g) const
    {
        namespace T = stemdeck::tokens;
        if (list.isEmpty()) return;
        auto r = list;
        g.setColour (T::c (T::fgPrimary)); g.setFont (T::display (16.0f));
        g.drawText ("Tracks in this mix", r.removeFromTop (30), juce::Justification::centredLeft, true);
        g.setFont (T::ui (T::tBody));
        if (facts.tracks.isEmpty())
        {
            g.setColour (T::c (T::fgMuted));
            // The page heading already gives a reason shared by every row; do not say it twice.
            const bool saidAbove = sharedBlock().isNotEmpty();
            g.drawFittedText (facts.blocked[3].isNotEmpty() && ! saidAbove ? facts.blocked[3]
                                  : juce::String ("The tracks and when each one comes in will be listed here."),
                              r.removeFromTop (40), juce::Justification::topLeft, 2, 1.0f);
            return;
        }
        constexpr int height = 26;
        const int also = facts.alsoHeard.isEmpty() ? 0 : 40;
        const int fit = juce::jmax (1, (r.getHeight() - also) / height);
        const int count = facts.tracks.size() <= fit ? facts.tracks.size() : fit - 1;
        for (int i = 0; i < count; ++i)
        {
            auto row = r.removeFromTop (height);
            g.setColour (T::c (T::fgMuted));
            g.drawText (facts.times[i], row.removeFromLeft (64), juce::Justification::centredLeft, false);
            g.setColour (T::c (T::fgPrimary));
            g.drawText (facts.tracks[i], row, juce::Justification::centredLeft, true);
        }
        g.setColour (T::c (T::fgMuted));
        if (count < facts.tracks.size()) g.drawText ("and " + juce::String (facts.tracks.size() - count) + " more", r.removeFromTop (height), juce::Justification::centredLeft, true);
        if (also > 0) g.drawFittedText ("Also in the mix: " + facts.alsoHeard, r.removeFromTop (also), juce::Justification::centredLeft, 2, 1.0f);
    }

    Facts facts;
    bool shown = false;
    std::array<std::unique_ptr<BlockButton>, numActions> buttons;
    std::array<juce::String, numActions> hints;
    std::array<BlockButton, kTargets> loudness {{ { "", BlockButton::Style::toggle }, { "", BlockButton::Style::toggle },
                                                  { "", BlockButton::Style::toggle }, { "", BlockButton::Style::toggle } }};
    BlockButton close { backLabel ("Back"), BlockButton::Style::control }, cancel { "Cancel", BlockButton::Style::bar }, show { "Show files", BlockButton::Style::barPrimary };
    juce::Rectangle<int> heading, foot, footWords, list;
    std::array<juce::Rectangle<int>, kRows> rows, words;
    juce::Rectangle<int> result;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (BlocksExportView)
};

} // namespace stemdeck::blocks
