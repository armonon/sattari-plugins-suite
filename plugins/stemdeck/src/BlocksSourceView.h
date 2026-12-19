#pragma once

// One microphone / line input or MIDI instrument channel, in the Blocks look: its
// level and tone on the left, where it comes from and how it is heard on the right.
// Replaces the older ChannelStrip as the page "More" opens for these channels (track
// channels open BlocksChannelView). Stem colours are not used here: these channels
// have no stems, and a colour on this page would claim one.
#include "BlocksFill.h"

namespace stemdeck::blocks
{

class BlocksSourceView : public juce::Component
{
public:
    enum Tone { level, low, mid, high, filter, echo, reverb, squash, numTones };
    enum Act { source, hear, record, lowLatency, mute, solo, effects, audioSettings, remove, numActs };

    struct Facts
    {
        bool isInput = true;                 // false: a MIDI instrument
        juce::String letter, title, status;
        std::array<float, numTones> tone {};
        std::array<juce::String, numTones> toneText;
        float meter = 0.0f;                  // 0..1, 1 = clipping
        juce::String sourceWords;            // "Input 1", "Auto / stereo", "MIDI: all channels"
        bool hearOn = false, recordOn = false, lowLatencyOn = false, muteOn = false, soloOn = false;
    };
    struct Callbacks
    {
        std::function<void()> onClose;
        std::function<void (Tone, float norm)> onTone;
        std::function<void (Act, juce::Component& from)> onAct;
    } callbacks;

    BlocksSourceView()
    {
        namespace T = stemdeck::tokens;
        setComponentID ("blocks-source");
        setWantsKeyboardFocus (true);
        close.setTitle ("Back to the board");
        close.onClick = [this] { if (callbacks.onClose) callbacks.onClose(); };
        addAndMakeVisible (close);

        struct ToneSpec { const char* name; const char* hint; double reset; bool centred; };
        static constexpr ToneSpec specs[] {
            { "Level",  "How loud this channel is. 100 is as it arrives. Double-click for 100.", 0.5, false },
            { "Low",    "Bass, from -24 dB to +9.5 dB. Double-click for 0 dB.", 0.5, true },
            { "Mid",    "Middle, from -24 dB to +9.5 dB. Double-click for 0 dB.", 0.5, true },
            { "High",   "Treble, from -24 dB to +9.5 dB. Double-click for 0 dB.", 0.5, true },
            { "Filter", "Left keeps the lows, right keeps the highs. Double-click to open it.", 0.5, true },
            { "Echo",   "Echo on this input. Double-click to turn it off.", 0.0, false },
            { "Reverb", "Room on this input. Double-click to turn it off.", 0.0, false },
            { "Squash", "Evens out loud and quiet. Double-click to turn it off.", 0.0, false } };
        static_assert (std::size (specs) == numTones);
        for (int t = 0; t < numTones; ++t)
        {
            auto& f = tones[(size_t) t];
            f.configure (specs[t].name, t == level, specs[t].reset, T::blockInk, T::barText);
            if (specs[t].centred) f.setCentred (52);
            f.setTitle (specs[t].name); f.setTooltip (specs[t].hint);
            f.onValueChange = [this, t, &f] { if (callbacks.onTone) callbacks.onTone ((Tone) t, (float) f.getValue()); };
            addAndMakeVisible (f);
        }

        struct ActSpec { const char* name; const char* hint; bool isSwitch; };
        static constexpr ActSpec acts[] {
            { "Source",          "Where this channel's sound or notes come from", false },
            { "Hear it",         "Send this input to the speakers. Off still records it.", true },
            { "Record",          "Record this input when you record a take", true },
            { "Low latency",     "Skip this channel's tone, effects and delay matching, so what you play is heard sooner", true },
            { "Mute",            "Silence this channel", true },
            { "Solo",            "Hear only the soloed channels", true },
            { "Effects",         "Add plug-ins to this channel", false },
            { "Audio setup",     "Choose the audio interface and buffer size", false },
            { "Remove channel",  "Take this channel off the board. Recordings are kept.", false } };
        static_assert (std::size (acts) == numActs);
        for (int a = 0; a < numActs; ++a)
        {
            buttons[(size_t) a] = std::make_unique<BlockButton> (acts[a].name, acts[a].isSwitch ? BlockButton::Style::toggle : BlockButton::Style::control);
            auto& b = *buttons[(size_t) a];
            b.setTitle (acts[a].name); b.setTooltip (acts[a].hint);
            b.setShowsState (acts[a].isSwitch);
            b.onClick = [this, a, &b] { if (callbacks.onAct) callbacks.onAct ((Act) a, b); };
            addAndMakeVisible (b);
        }
    }

    void setFacts (const Facts& f)
    {
        const bool kindChanged = f.isInput != facts.isInput;
        if (facts.letter != f.letter || facts.title != f.title || facts.status != f.status || kindChanged) repaint();
        facts = f;
        setTitle ((f.isInput ? "Input channel " : "Instrument channel ") + f.letter);
        for (size_t t = 0; t < tones.size(); ++t) tones[t].show (f.tone[t], f.toneText[t], t == level ? f.meter : 0.0f);
        const auto words = "Source: " + f.sourceWords;
        if (buttons[source]->getButtonText() != words) { buttons[source]->setButtonText (words); buttons[source]->setTitle (words); }
        buttons[hear]->setOn (f.hearOn); buttons[record]->setOn (f.recordOn); buttons[lowLatency]->setOn (f.lowLatencyOn);
        buttons[mute]->setOn (f.muteOn); buttons[solo]->setOn (f.soloOn);
        if (kindChanged) resized();
    }

    juce::Slider& tone (Tone t) { return tones[(size_t) t]; }
    juce::Button& act (Act a) { return *buttons[(size_t) a]; }
    bool shows (Act a) const { return buttons[(size_t) a]->isVisible(); }

    void resized() override
    {
        namespace T = stemdeck::tokens;
        namespace L = stemdeck::layout;
        const bool compact = getHeight() < 600;
        auto area = getLocalBounds().reduced (24, 0).withTrimmedBottom (compact ? T::gap10 : 24);
        const auto rows = L::rows (area, { L::Item::fixed (compact ? 44 : 56, 10, T::gap5), L::Item::fixed (kTitle, 6, T::gap5),
                                           L::Item::flexible (220, 420, 1.0f, 9, 0) });
        auto top = rows[0];
        placeBack (close, top);
        heading = top.withTrimmedRight (T::gap10);
        const auto halves = [&] (juce::Rectangle<int> r) { return L::columns (r, { L::Item::flexible (420, 620, 1.3f, 10, 24), L::Item::flexible (320, 440, 1.0f, 9, 0) }); };
        const auto names = halves (rows[1]), body = halves (rows[2]);
        titles = { names[0], names[1] };
        auto place = [] (juce::Component& c, juce::Rectangle<int> b) { c.setVisible (! b.isEmpty()); c.setBounds (b); };
        auto hide = [] (juce::Component& c) { c.setVisible (false); c.setBounds ({}); };
        auto even = [] (juce::Rectangle<int> r, int n) { return L::rows (r, std::vector<L::Item> ((size_t) n, L::Item::flexible (36, 44, 1.0f, 5, T::gap6))); };

        // Left: the level upright beside the tone, one sideways block each.
        const auto left = L::columns (body[0], { L::Item::flexible (96, 132, 0.6f, 10, T::gap10), L::Item::flexible (220, 400, 1.0f, 9, 0) });
        place (tones[level], left[0]);
        std::vector<Tone> shaping { low, mid, high, filter };
        if (facts.isInput) for (auto t : { echo, reverb, squash }) shaping.push_back (t);
        else for (auto t : { echo, reverb, squash }) hide (tones[(size_t) t]);
        const auto toneRows = even (left[1], (int) shaping.size());
        for (size_t i = 0; i < shaping.size(); ++i) place (tones[(size_t) shaping[i]], toneRows[i]);

        // Right: where it comes from and how it is heard, then the rest.
        std::vector<std::vector<Act>> lines;
        if (facts.isInput) lines = { { source }, { hear, record }, { lowLatency }, { mute, solo }, { effects, audioSettings }, { remove } };
        else               lines = { { source }, { mute, solo }, { effects }, { remove } };
        for (int a = 0; a < numActs; ++a) hide (*buttons[(size_t) a]);
        const auto rightRows = L::rows (body[1], std::vector<L::Item> (lines.size(), L::Item::fixed (44, 8, T::gap6)));
        for (size_t i = 0; i < lines.size(); ++i)
        {
            const auto cells = L::columns (rightRows[i], std::vector<L::Item> (lines[i].size(), L::Item::flexible (96, 96, 1.0f, 5, T::gap6)));
            for (size_t k = 0; k < lines[i].size(); ++k) place (*buttons[(size_t) lines[i][k]], cells[k]);
        }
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
        g.drawText ("Level and tone", titles[0], juce::Justification::centredLeft, true);
        g.drawText (facts.isInput ? "Input" : "Instrument", titles[1], juce::Justification::centredLeft, true);
    }
    bool keyPressed (const juce::KeyPress& k) override
    {
        if (k == juce::KeyPress::escapeKey) { if (callbacks.onClose) callbacks.onClose(); return true; }
        return false;
    }

private:
    static constexpr int kTitle = 22;
    Facts facts;
    BlockButton close { backLabel ("Board"), BlockButton::Style::control };
    std::array<Fill, numTones> tones;
    std::array<std::unique_ptr<BlockButton>, numActs> buttons;
    juce::Rectangle<int> heading;
    std::array<juce::Rectangle<int>, 2> titles;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (BlocksSourceView)
};

} // namespace stemdeck::blocks
