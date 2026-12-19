#pragma once

// One channel's less common tools: effects and pitch on single stems, how the track is
// timed, moving through the song in bars, and getting stems or MIDI out of it.
// The channel page (BlocksChannelView) holds what a mix reaches for; this holds the rest.
#include "BlocksFill.h"

namespace stemdeck::blocks
{

class BlocksTrackToolsView : public juce::Component
{
public:
    enum StemTone { stemFilter, stemEcho, stemPitch, numStemTones };
    enum Choice { tempoReading, syncMode, keyTarget, side, snap, numChoices };
    enum Dial { gridShift, firstBeat, sweep, numDials };
    enum Act { loopIn, loopOut, loopHalf, loopDouble, introEnd, outroStart, slip, listenForKey,
               loadSong, getStems, melodyToMidi, drumsToMidi, channelEffects, numActs };
    static constexpr int kJumps = 4, kRolls = 6;
    static constexpr std::array<int, kJumps> kJumpBars {{ 4, 8, 16, 32 }};
    static constexpr std::array<double, kRolls> kRollBeats {{ 0.25, 0.5, 1.0, 2.0, 4.0, 8.0 }};

    struct Facts
    {
        juce::String letter, title, status;
        std::array<std::array<float, numStemTones>, kNumStems> stem {};
        std::array<std::array<juce::String, numStemTones>, kNumStems> stemText;
        std::array<juce::String, numChoices> choice;       // the answer picked, in words
        std::array<float, numDials> dial {};
        std::array<juce::String, numDials> dialText;
        bool canGetStems = true;                            // false: no stem engine on this Mac
        juce::String stemsWords;                            // what the Get stems button says now
        bool loaded = false, slipOn = false, keyOn = false, introSet = false, outroSet = false, looping = false;
    };
    struct Callbacks
    {
        std::function<void()> onClose;
        std::function<void (int stem, StemTone, float norm)> onStemTone;
        std::function<void (int stem)> onStemEffects, onStemFile;
        std::function<void (Choice, juce::Component& from)> onChoice;
        std::function<void (Dial, float norm)> onDial;
        std::function<void (Act)> onAct;
        std::function<void (int bars)> onJump;              // below zero = back
        std::function<void (double beats)> onRoll;          // 0 = let go
    } callbacks;

    BlocksTrackToolsView()
    {
        namespace T = stemdeck::tokens;
        setComponentID ("blocks-track-tools");
        setWantsKeyboardFocus (true);
        close.setTitle ("Back to the channel");
        close.onClick = [this] { if (callbacks.onClose) callbacks.onClose(); };
        addAndMakeVisible (close);

        static constexpr juce::uint32 colours[] { T::blockVox, T::blockDrm, T::blockBas, T::blockOth };
        static constexpr const char* tones[] { "Filter", "Echo", "Pitch" };
        static constexpr const char* hints[] { " filter: left keeps the lows, right keeps the highs. Double-click to open it.",
                                               " echo. Double-click to turn it off.", " pitch, in semitones. Double-click for 0." };
        for (int s = 0; s < kNumStems; ++s)
        {
            auto& r = stems[(size_t) s];
            for (int t = 0; t < numStemTones; ++t)
            {
                auto& f = r.tone[(size_t) t];
                f.configure (tones[t], false, t == stemEcho ? 0.0 : 0.5, colours[s], T::blockInk);
                if (t != stemEcho) f.setCentred (46);
                f.setTitle (stemName (s) + " " + juce::String (tones[t]).toLowerCase());
                f.setTooltip (stemName (s) + hints[t]);
                f.onValueChange = [this, s, t, &f] { if (callbacks.onStemTone) callbacks.onStemTone (s, (StemTone) t, (float) f.getValue()); };
                addAndMakeVisible (f);
            }
            r.effects.setTitle (stemName (s) + " effects");
            r.effects.setTooltip ("Add plug-ins to " + stemName (s).toLowerCase() + " only");
            r.effects.onClick = [this, s] { if (callbacks.onStemEffects) callbacks.onStemEffects (s); };
            r.file.setTitle (stemName (s) + " from a file");
            r.file.setTooltip ("Use your own recording for " + stemName (s).toLowerCase());
            r.file.onClick = [this, s] { if (callbacks.onStemFile) callbacks.onStemFile (s); };
            addAndMakeVisible (r.effects); addAndMakeVisible (r.file);
        }

        static constexpr const char* choiceHints[] {
            "Which tempo to trust when the track was read at half, double or another speed",
            "How closely this channel follows the project tempo",
            "Move this track to a key you choose",
            "Which end of the crossfader this channel sits on. The two channels picked in the mix bar ignore it.",
            "Where cues and loops land when you set them" };
        for (int c = 0; c < numChoices; ++c)
        {
            auto& b = choices[(size_t) c];
            b.setTooltip (choiceHints[c]);
            b.onClick = [this, c, &b] { if (callbacks.onChoice) callbacks.onChoice ((Choice) c, b); };
            addAndMakeVisible (b);
        }
        static constexpr const char* dialNames[] { "Grid shift", "First beat", "Sweep" };
        static constexpr const char* dialHints[] { "Slide the beat grid until it sits on the beats. Double-click for 0.",
                                                   "Move where bars are counted from. Double-click for 0.",
                                                   "Filter, echo and reverb together, for a build. Double-click to turn it off." };
        for (int d = 0; d < numDials; ++d)
        {
            auto& f = dials[(size_t) d];
            f.configure (dialNames[d], false, d == sweep ? 0.0 : 0.5, T::blockInk, T::barText);
            if (d != sweep) f.setCentred (52);
            f.setTitle (dialNames[d]); f.setTooltip (dialHints[d]);
            f.onValueChange = [this, d, &f] { if (callbacks.onDial) callbacks.onDial ((Dial) d, (float) f.getValue()); };
            addAndMakeVisible (f);
        }

        struct Spec { const char* name; const char* hint; bool isSwitch; };
        static constexpr Spec specs[] {
            { "Start here",      "Start the loop where the track is now", false },
            { "End here",        "End the loop where the track is now and play it", false },
            { "Half",            "Make the loop half as long", false },
            { "Double",          "Make the loop twice as long", false },
            { "Intro ends here", "Mark the end of the intro. Click again to clear it.", true },
            { "Outro starts here", "Mark the start of the outro. Click again to clear it.", true },
            { "Keep place",      "The song keeps moving underneath a loop, and playing carries on from there", true },
            { "Listen for key",  "Keep checking the key while the track plays", true },
            { "Load a song",     "Put another song on this channel", false },
            { "Get stems",       "Split the song into vocals, drums, bass and other", false },
            { "Melody to MIDI",  "Write the tune down as a MIDI clip, one note at a time", false },
            { "Drums to MIDI",   "Write the drums down as a MIDI clip", false },
            { "Channel effects", "Add plug-ins to the whole channel", false } };
        static_assert (std::size (specs) == numActs);
        for (int a = 0; a < numActs; ++a)
        {
            acts[(size_t) a] = std::make_unique<BlockButton> (specs[a].name, specs[a].isSwitch ? BlockButton::Style::toggle : BlockButton::Style::control);
            auto& b = *acts[(size_t) a];
            b.setTitle (specs[a].name); b.setTooltip (specs[a].hint);
            b.setShowsState (specs[a].isSwitch);
            b.onClick = [this, a] { if (callbacks.onAct) callbacks.onAct ((Act) a); };
            addAndMakeVisible (b);
        }
        for (int j = 0; j < kJumps * 2; ++j)                  // back 32 16 8 4, forward 4 8 16 32
        {
            const int bars = j < kJumps ? -kJumpBars[(size_t) (kJumps - 1 - j)] : kJumpBars[(size_t) (j - kJumps)];
            auto& b = jumps[(size_t) j];
            b.setButtonText ((bars < 0 ? "Back " : "Ahead ") + juce::String (std::abs (bars)));
            b.setTitle ("Jump " + juce::String (std::abs (bars)) + " bars " + (bars < 0 ? "back" : "ahead"));
            b.setTooltip (b.getTitle());
            b.onClick = [this, bars] { if (callbacks.onJump) callbacks.onJump (bars); };
            addAndMakeVisible (b);
        }
        static constexpr const char* rollNames[] { "1/4", "1/2", "1", "2", "4", "8" };
        for (int r = 0; r < kRolls; ++r)
        {
            auto& b = rolls[(size_t) r];
            b.setButtonText (rollNames[r]);
            b.setTitle ("Repeat " + juce::String (rollNames[r]) + " beat while held");
            b.setTooltip ("Hold to repeat. Let go and the song carries on as if it never stopped.");
            b.onStateChange = [this, r]
            {
                const bool held = rolls[(size_t) r].isDown();
                if (held == (heldRoll == r)) return;
                if (! held && heldRoll != r) return;
                heldRoll = held ? r : -1;
                if (callbacks.onRoll) callbacks.onRoll (held ? kRollBeats[(size_t) r] : 0.0);
            };
            addAndMakeVisible (b);
        }
    }

    const juce::String& statusWords() const noexcept { return facts.status; }
    void setFacts (const Facts& f)
    {
        if (facts.letter != f.letter || facts.title != f.title || facts.status != f.status) repaint (heading);
        facts = f;
        setTitle ("Tools for channel " + f.letter);
        for (size_t s = 0; s < stems.size(); ++s)
            for (size_t t = 0; t < numStemTones; ++t) stems[s].tone[t].show (f.stem[s][t], f.stemText[s][t]);
        static constexpr const char* names[] { "Tempo", "Sync", "Key", "Crossfader", "Snap" };
        for (size_t c = 0; c < choices.size(); ++c)
        {
            const auto words = juce::String (names[c]) + ": " + f.choice[c];
            if (choices[c].getButtonText() != words) { choices[c].setButtonText (words); choices[c].setTitle (words); }
        }
        for (size_t d = 0; d < dials.size(); ++d) dials[d].show (f.dial[d], f.dialText[d]);
        acts[slip]->setOn (f.slipOn); acts[listenForKey]->setOn (f.keyOn);
        acts[introEnd]->setOn (f.introSet); acts[outroStart]->setOn (f.outroSet);
        if (acts[getStems]->getButtonText() != f.stemsWords) acts[getStems]->setButtonText (f.stemsWords);
        for (int a = 0; a < numActs; ++a)
            acts[(size_t) a]->setEnabled (f.loaded ? ((a != loopHalf && a != loopDouble) || f.looping) : (a == loadSong || a == channelEffects || a == slip || a == listenForKey));
        if (! f.canGetStems) acts[getStems]->setEnabled (false);
        for (auto& b : jumps) b.setEnabled (f.loaded);
        for (auto& b : rolls) b.setEnabled (f.loaded);
    }

    juce::Slider& stemTone (int s, StemTone t) { return stems[(size_t) s].tone[(size_t) t]; }
    juce::Slider& dial (Dial d) { return dials[(size_t) d]; }
    juce::Button& act (Act a) { return *acts[(size_t) a]; }
    juce::Button& jump (int i) { return jumps[(size_t) i]; }
    juce::Button& roll (int i) { return rolls[(size_t) i]; }
    juce::Button& choice (Choice c) { return choices[(size_t) c]; }

    void resized() override
    {
        namespace T = stemdeck::tokens;
        namespace L = stemdeck::layout;
        const bool compact = getHeight() < 600;
        auto area = getLocalBounds().reduced (24, 0).withTrimmedBottom (compact ? T::gap10 : 24);
        const int strip = compact ? 36 : 46;
        const auto rows = L::rows (area, { L::Item::fixed (compact ? 44 : 56, 10, T::gap5), L::Item::fixed (kTitle, 6, T::gap5),
                                           L::Item::flexible (176, 240, 1.0f, 9, compact ? T::gap10 : 24),
                                           L::Item::fixed (strip, 8, T::gap6), L::Item::fixed (strip, 8, T::gap6),
                                           L::Item::fixed (strip, 8, T::gap6), L::Item::fixed (strip, 8, 0) });
        auto top = rows[0];
        placeBack (close, top);
        heading = top.withTrimmedRight (T::gap10);

        const auto halves = [&] (juce::Rectangle<int> r) { return L::columns (r, { L::Item::flexible (540, 620, 1.5f, 10, 24), L::Item::flexible (340, 400, 1.0f, 9, 0) }); };
        const auto names = halves (rows[1]), body = halves (rows[2]);
        titles = { names[0], names[1] };
        auto even = [] (juce::Rectangle<int> r, int n, int smallest) { return L::rows (r, std::vector<L::Item> ((size_t) n, L::Item::flexible (smallest, smallest, 1.0f, 5, T::gap6))); };
        auto cells = [] (juce::Rectangle<int> r, int n) { return L::columns (r, std::vector<L::Item> ((size_t) n, L::Item::flexible (44, 44, 1.0f, 5, T::gap5))); };
        auto place = [] (juce::Component& c, juce::Rectangle<int> b) { c.setVisible (! b.isEmpty()); c.setBounds (b); };
        const auto stemRows = even (body[0], kNumStems, 36);
        for (size_t s = 0; s < stems.size(); ++s)
        {
            const auto c = L::columns (stemRows[s], { L::Item::fixed (72, 10, T::gap5), L::Item::flexible (96, 120, 1.0f, 9, T::gap5), L::Item::flexible (96, 120, 1.0f, 9, T::gap5),
                                                      L::Item::flexible (96, 120, 1.0f, 9, T::gap5), L::Item::fixed (72, 8, T::gap5), L::Item::fixed (56, 7, 0) });
            stems[s].name = c[0];
            for (size_t t = 0; t < numStemTones; ++t) place (stems[s].tone[t], c[1 + t]);
            place (stems[s].effects, c[4]); place (stems[s].file, c[5]);
        }
        juce::Component* const grid[] { &choices[tempoReading], &choices[syncMode], &choices[keyTarget], acts[listenForKey].get(),
                                        &dials[gridShift], &dials[firstBeat], &choices[side], &dials[sweep] };
        const auto gridRows = even (body[1], 4, 36);
        for (size_t i = 0; i < std::size (grid); ++i) place (*grid[i], cells (gridRows[i / 2], 2)[i % 2]);

        auto line = [&] (size_t i, std::vector<juce::Component*> items)
        {
            auto r = rows[3 + i];
            lineWords[i] = r.removeFromLeft (132);
            const auto c = cells (r, (int) items.size());
            for (size_t k = 0; k < items.size(); ++k) place (*items[k], c[k]);
        };
        std::vector<juce::Component*> row;
        for (auto& b : jumps) row.push_back (&b);
        line (0, row); row.clear();
        for (auto& b : rolls) row.push_back (&b);
        row.push_back (acts[slip].get());
        line (1, row);
        line (2, { acts[loopIn].get(), acts[loopOut].get(), acts[loopHalf].get(), acts[loopDouble].get(), &choices[snap], acts[introEnd].get(), acts[outroStart].get() });
        line (3, { acts[loadSong].get(), acts[getStems].get(), acts[melodyToMidi].get(), acts[drumsToMidi].get(), acts[channelEffects].get() });
    }

    void paint (juce::Graphics& g) override
    {
        namespace T = stemdeck::tokens;
        g.fillAll (T::c (T::bgApp));
        auto h = heading;
        g.setColour (T::c (T::fgPrimary));
        g.setFont (T::display ((float) h.getHeight() * 0.95f));
        const int w = 10 + (int) std::ceil (juce::GlyphArrangement::getStringWidth (g.getCurrentFont(), facts.letter));
        g.drawText (facts.letter, h.removeFromLeft (w), juce::Justification::centredLeft, false);
        g.setFont (T::display (17.0f));
        g.drawText (facts.title, h.removeFromTop (h.getHeight() / 2), juce::Justification::bottomLeft, true);
        g.setColour (T::c (T::fgMuted)); g.setFont (T::ui (T::tBody));
        g.drawText (facts.status, h.withTrimmedTop (2), juce::Justification::topLeft, true);
        g.setColour (T::c (T::fgPrimary)); g.setFont (T::display (15.0f));
        static constexpr const char* names[] { "Each stem", "Timing, key and mix" };
        for (size_t i = 0; i < titles.size(); ++i) g.drawText (names[i], titles[i], juce::Justification::centredLeft, true);
        static constexpr const char* lines[] { "Jump, in bars", "Hold to repeat, in beats", "Loop and marks", "This song" };
        for (size_t i = 0; i < lineWords.size(); ++i) g.drawText (lines[i], lineWords[i], juce::Justification::centredLeft, true);
        g.setFont (T::display (13.0f));
        for (size_t s = 0; s < stems.size(); ++s)
        {
            g.setColour (T::blockFill ((int) s));
            g.fillRoundedRectangle (stems[s].name.toFloat(), T::radiusControl);
            g.setColour (T::c (T::blockInk));
            g.drawText (stemName ((int) s), stems[s].name, juce::Justification::centred, true);
        }
    }
    bool keyPressed (const juce::KeyPress& k) override
    {
        if (k == juce::KeyPress::escapeKey) { if (callbacks.onClose) callbacks.onClose(); return true; }
        return false;
    }

private:
    static constexpr int kTitle = 22;
    struct Pad : BlockButton { Pad() : BlockButton ({}, Style::control) {} };
    struct Row
    {
        std::array<Fill, numStemTones> tone;
        BlockButton effects { "Effects", BlockButton::Style::control }, file { "Own file", BlockButton::Style::control };
        juce::Rectangle<int> name;
    };
    Facts facts;
    BlockButton close { backLabel ("Channel"), BlockButton::Style::control };
    std::array<Row, kNumStems> stems;
    std::array<Pad, numChoices> choices;
    std::array<Fill, numDials> dials;
    std::array<std::unique_ptr<BlockButton>, numActs> acts;
    std::array<Pad, kJumps * 2> jumps;
    std::array<Pad, kRolls> rolls;
    int heldRoll = -1;
    juce::Rectangle<int> heading;
    std::array<juce::Rectangle<int>, 2> titles;
    std::array<juce::Rectangle<int>, 4> lineWords;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (BlocksTrackToolsView)
};

} // namespace stemdeck::blocks
