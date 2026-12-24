#pragma once

// Tools: the things set up once, not reached for mid-mix. Plain buttons in four
// groups, and the effects rack for plug-ins. Every button here drives the same
// action the menus and shortcuts do.
#include "BlocksFill.h"

namespace stemdeck::blocks
{

class BlocksToolsView final : public juce::Component
{
public:
    enum Tool { save, open, exportMix, history, findMissing, importRekordbox, exportRekordbox,      // project
                onGrid, followHost, tempoLink, matchAll, keyLockAll, click, crossfadeShape, linkStems, scenes,                         // timing
                hearMic, duckUnderMic, midiKeys, learnMidi, resyncMidi,                             // microphone and MIDI
                scanPlugins,                                                                        // effects
                audioSetup, shortcuts, healthCheck, guide,                                          // bar
                numTools };

    std::function<void (Tool)>  onTool;
    std::function<void (float)> onMicLevel;
    std::function<void()>       onClose;

    BlocksToolsView()
    {
        setOpaque (true);
        setComponentID ("blocks-tools");
        setTitle ("Tools");
        setWantsKeyboardFocus (true);
        struct Entry { Tool id; const char* name; const char* hint; bool isSwitch; };
        static constexpr Entry entries[] {
            { save,            "Save project",          "Save this mix so you can come back to it", false },
            { open,            "Open project",          "Open a saved mix", false },
            { exportMix,       "Export mix",            "Turn the mix into a finished file", false },
            { history,         "Earlier versions",      "Go back to an earlier version of this session", false },
            { findMissing,     "Find missing files",    "Point Songboard at tracks that moved", false },
            { importRekordbox, "Import a DJ library", "Crates and hot cues from rekordbox, Traktor or Serato", false },
            { exportRekordbox, "Export to rekordbox",   "Write the library and cues as rekordbox.xml", false },
            { onGrid,          "Keep tracks in time",   "Synced channels follow the project tempo and bars", true },
            { followHost,      "Follow the host",       "Take the tempo from the app Songboard is loaded in", true },
            { tempoLink,       "Tempo link",            "Share tempo and beat with Ableton Live and other Link apps on this network", true },
            { matchAll,        "Match every channel",   "Put every synced channel on the project tempo and key", false },
            { keyLockAll,      "Hold every key",        "Keys stay the same when the tempo changes", true },
            { click,           "Click",                 "A metronome in the mix", true },
            { crossfadeShape,  "Crossfader: Smooth",    "How the crossfader moves from one side to the other", false },
            { linkStems,       "Move stems together",   "One stem level moves that stem on every channel", true },
            { scenes,          "Mix scenes",            "Save how the whole mix is set, and go back to it. Transitions and the looper are there too.", false },
            { hearMic,         "Microphone in the mix", "Put the microphone into the mix", true },
            { duckUnderMic,    "Dip music under voice", "Music drops while the microphone is in use", true },
            { midiKeys,        "Play MIDI keys",        "A connected keyboard plays the built-in instrument", true },
            { learnMidi,       "Learn a control",       "Turn this on, touch a control here, then move one on your controller", true },
            { resyncMidi,      "Send settings to controllers",    "Send the current settings to motorised controllers", false },
            { scanPlugins,     "Find plug-ins",         "Look for plug-ins on this computer", false },
            { audioSetup,      "Audio setup",           "Speakers, microphone and MIDI devices", false },
            { shortcuts,       "Shortcuts",             "See and change keyboard shortcuts", false },
            { healthCheck,     "Health check",          "Processor load, lost audio and disk space", false },
            { guide,           "Guide",                 "Show the welcome guide", false } };
        static_assert (std::size (entries) == numTools);
        for (const auto& e : entries)
        {
            auto b = std::make_unique<BlockButton> (e.name, e.id >= audioSetup ? BlockButton::Style::bar : e.isSwitch ? BlockButton::Style::toggle : BlockButton::Style::control);
            b->setTooltip (e.hint); b->setTitle (e.name);
            b->setShowsState (e.isSwitch && e.id < audioSetup);
            b->onClick = [this, id = e.id] { if (onTool) onTool (id); };
            addAndMakeVisible (*b);
            buttons[(size_t) e.id] = std::move (b);
        }
        mic.configure ("Microphone level", false, 0.5, stemdeck::tokens::blockInk, stemdeck::tokens::barText);
        mic.setTitle ("Microphone level"); mic.setReadoutWidth (66);
        mic.onValueChange = [this] { if (onMicLevel) onMicLevel ((float) mic.getValue()); };
        close.setTitle ("Back to the board");
        close.onClick = [this] { if (onClose) onClose(); };
        addAndMakeVisible (mic); addAndMakeVisible (close);
    }

    void setOn (Tool t, bool on) { buttons[(size_t) t]->setOn (on); }
    void setAvailable (Tool t, bool can) { buttons[(size_t) t]->setEnabled (can); }
    void showMic (float norm, const juce::String& text) { mic.show (norm, text); }
    const juce::String& statusWords() const noexcept { return status; }
    void setStatus (const juce::String& s) { if (s != status) { status = s; repaint(); } }
    juce::Slider& micSlider() { return mic; }
    juce::Button& button (Tool t) { return *buttons[(size_t) t]; }
    juce::Rectangle<int> rackBounds() const noexcept { return rack; }     // the editor's effects rack goes here

    void resized() override
    {
        namespace T = stemdeck::tokens;
        namespace L = stemdeck::layout;
        auto area = getLocalBounds();
        foot = area.removeFromBottom (T::actionBarHeight);
        area.reduce (kMargin, 0);
        auto top = area.removeFromTop (T::pageHeaderHeight);
        placeBack (close, top);
        heading = top;
        area.removeFromBottom (T::gap10);

        const auto f = L::columns (foot.reduced (kMargin, 11), { L::Item::flexible (100, 200, 1.0f, 5, T::gap6), L::Item::fixed (110, 9, T::gap5),
                                                                 L::Item::fixed (100, 8, T::gap5), L::Item::fixed (116, 7, T::gap5), L::Item::fixed (72, 6, 0) });
        footWords = f[0];
        for (int i = 0; i < 4; ++i) place (*buttons[(size_t) (audioSetup + i)], f[(size_t) (1 + i)]);

        const auto cols = L::columns (area, { L::Item::flexible (180, 220, 0.7f, 9, kGap), L::Item::flexible (180, 220, 0.7f, 9, kGap),
                                              L::Item::flexible (180, 220, 0.7f, 9, kGap), L::Item::flexible (300, 380, 1.4f, 10, 0) });
        auto group = [this] (int title, juce::Rectangle<int> column, std::vector<juce::Component*> items)
        {
            titles[(size_t) title] = column.removeFromTop (kTitle);
            column.removeFromTop (T::gap5);
            const auto cells = L::rows (column.withHeight (juce::jmin (column.getHeight(), (int) items.size() * (kButton + T::gap5))),
                                        std::vector<L::Item> (items.size(), L::Item::flexible (32, kButton, 0.0f, 5, T::gap5)));
            for (size_t i = 0; i < items.size(); ++i) place (*items[i], cells[i]);
        };
        auto range = [this] (int from, int to) { std::vector<juce::Component*> v; for (int i = from; i <= to; ++i) v.push_back (buttons[(size_t) i].get()); return v; };
        group (0, cols[0], range (save, exportRekordbox));
        group (1, cols[1], range (onGrid, scenes));
        auto third = range (hearMic, resyncMidi); third.insert (third.begin(), &mic);
        group (2, cols[2], std::move (third));
        auto fx = cols[3];
        auto fxTop = fx.removeFromTop (kTitle + 8);
        place (*buttons[scanPlugins], fxTop.removeFromRight (126));
        titles[3] = fxTop.withHeight (kTitle);
        fx.removeFromTop (T::gap5);
        rack = fx;
    }

    void paint (juce::Graphics& g) override
    {
        namespace T = stemdeck::tokens;
        g.fillAll (T::c (T::bgApp));
        auto words = heading;
        g.setColour (T::c (T::fgPrimary)); g.setFont (T::display (22.0f));
        g.drawText ("Tools", words.removeFromLeft (80), juce::Justification::centredLeft, false);
        g.setColour (T::c (T::fgMuted)); g.setFont (T::ui (T::tBody));
        g.drawText ("Set these up once. Nothing here needs a hand during a mix.", words, juce::Justification::centredLeft, true);
        static constexpr const char* names[] { "Project", "Timing", "Microphone and MIDI", "Effects and plug-ins" };
        g.setColour (T::c (T::fgPrimary)); g.setFont (T::display (15.0f));
        for (size_t i = 0; i < titles.size(); ++i) g.drawText (names[i], titles[i], juce::Justification::centredLeft, true);
        g.setColour (T::c (T::barFace)); g.fillRect (foot);
        g.setColour (T::c (T::barTextDim)); g.setFont (T::ui (T::tBody));
        g.drawFittedText (status, footWords, juce::Justification::centredLeft, 2);
    }

private:
    static constexpr int kMargin = stemdeck::tokens::pageMargin, kGap = 24, kTitle = 24, kButton = 42;
    static void place (juce::Component& c, juce::Rectangle<int> b) { c.setVisible (! b.isEmpty()); c.setBounds (b); }

    std::array<std::unique_ptr<BlockButton>, numTools> buttons;
    Fill mic;
    BlockButton close { backLabel ("Board"), BlockButton::Style::control };
    juce::Rectangle<int> heading, foot, footWords, rack;
    std::array<juce::Rectangle<int>, 4> titles;
    juce::String status;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (BlocksToolsView)
};

} // namespace stemdeck::blocks
