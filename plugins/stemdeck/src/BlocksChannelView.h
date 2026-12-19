#pragma once

// One channel, opened up: what "More" on the Perform board leads to. Everything a
// mix reaches for on a single track, in words, with each control one size.
// Rarely used tools (plugins, MIDI, per-stem effects) stay behind "All tools".
#include "BlocksFill.h"

namespace stemdeck::blocks
{

class BlocksChannelView : public juce::Component
{
public:
    enum Tone { low, mid, high, filter, pitch, echo, reverb, numTones };
    static constexpr int kCues = 8, kLoops = 6;
    static constexpr std::array<int, kLoops> kLoopBeats {{ 1, 2, 4, 8, 16, 32 }};

    struct Facts                                  // beyond the board's ChannelView
    {
        std::array<float, kNumStems> stemNorm {};
        std::array<juce::String, kNumStems> stemText;
        std::array<float, numTones> tone {};
        std::array<juce::String, numTones> toneText;
        std::array<double, kCues> cues {};        // seconds, below zero = not set
        double loopBeats = 0.0;                   // 0 = not looping
        bool synced = false, keyLocked = false;
    };
    struct Callbacks
    {
        std::function<void()>                          onBack, onAllTools, onPlay, onTempo, onKey, onLoopOff, onToggleSync, onToggleKeyLock;
        std::function<void (float norm)>               onSeek;
        std::function<void (int stem, bool solo)>      onSwitchStem;
        std::function<void (int stem, float norm)>     onStemLevel;
        std::function<void (Tone, float norm)>         onTone;
        std::function<void (int cue, juce::ModifierKeys)> onCue;
        std::function<void (int beats)>                onLoop;
        std::function<BeatNow()>                       readBeat;
        std::function<double()>                        readPosition;   // seconds, read every screen refresh
        std::function<void (int section)>              onSection;
    } callbacks;

    BlocksChannelView()
    {
        namespace T = stemdeck::tokens;
        setComponentID ("blocks-channel");
        setOpaque (true);
        setWantsKeyboardFocus (true);
        for (auto* b : { &back, &tools, &play, &loopOff, &sync, &keyLock }) addAndMakeVisible (*b);
        for (auto* c : { (juce::Component*) &tempo, (juce::Component*) &key, (juce::Component*) &beats, (juce::Component*) &position, (juce::Component*) &sections }) addAndMakeVisible (*c);
        back.setTitle ("Back to the board");
        tools.setTooltip ("Every tool for this channel: plugins, effects on single stems, MIDI and beat grid editing");
        sync.setTooltip ("Play this channel at the project tempo");
        sync.setShowsState (true); keyLock.setShowsState (true);
        keyLock.setTooltip ("Keep the key the same when the tempo changes");
        back.onClick    = [this] { if (callbacks.onBack) callbacks.onBack(); };
        tools.onClick   = [this] { if (callbacks.onAllTools) callbacks.onAllTools(); };
        play.onClick    = [this] { if (callbacks.onPlay) callbacks.onPlay(); };
        tempo.onClick   = [this] { if (callbacks.onTempo) callbacks.onTempo(); };
        key.onClick     = [this] { if (callbacks.onKey) callbacks.onKey(); };
        sync.onClick    = [this] { if (callbacks.onToggleSync) callbacks.onToggleSync(); };
        keyLock.onClick = [this] { if (callbacks.onToggleKeyLock) callbacks.onToggleKeyLock(); };
        loopOff.onClick = [this] { if (callbacks.onLoopOff) callbacks.onLoopOff(); };
        loopOff.setTitle ("End loop"); loopOff.setTooltip ("Stop looping and play on from here");
        position.onSeek = [this] (float n) { if (callbacks.onSeek) callbacks.onSeek (n); };
        position.onSection = sections.onSection = [this] (int i) { if (callbacks.onSection) callbacks.onSection (i); };

        static constexpr juce::uint32 colours[] { T::blockVox, T::blockDrm, T::blockBas, T::blockOth };
        for (int s = 0; s < kNumStems; ++s)
        {
            stems[(size_t) s] = std::make_unique<StemBlock> (s);
            stems[(size_t) s]->onSwitch = [this, s] (bool solo) { if (callbacks.onSwitchStem) callbacks.onSwitchStem (s, solo); };
            addAndMakeVisible (*stems[(size_t) s]);
            auto& f = stemLevels[(size_t) s];
            f.configure ("Level", false, 0.5, colours[s], T::blockInk);
            f.setTitle (stemName (s) + " level");
            f.setTooltip ("Drag to set the level. Double-click for 100.");
            f.onValueChange = [this, s, &f] { if (callbacks.onStemLevel) callbacks.onStemLevel (s, (float) f.getValue()); };
            addAndMakeVisible (f);
        }
        static constexpr const char* names[] { "Low", "Mid", "High", "Filter", "Pitch", "Echo", "Reverb" };
        for (int t = 0; t < numTones; ++t)
        {
            auto& f = tones[(size_t) t];
            const bool fromMiddle = t <= pitch;
            f.configure (names[t], false, fromMiddle ? 0.5 : 0.0, T::blockInk, T::barText);
            if (fromMiddle) f.setCentred (66);
            f.setTitle (names[t]);
            f.setTooltip (t <= high ? "Drag to cut or boost, from -24 dB to +9.5 dB. Double-click for 0 dB."
                          : fromMiddle ? "Drag to change it. Double-click to put it back." : "Drag to add it. Double-click to turn it off.");
            f.onValueChange = [this, t, &f] { if (callbacks.onTone) callbacks.onTone ((Tone) t, (float) f.getValue()); };
            addAndMakeVisible (f);
        }
        for (int c = 0; c < kCues; ++c)
        {
            auto& b = cues[(size_t) c];
            b.onClick = [this, c] { if (callbacks.onCue) callbacks.onCue (c, juce::ModifierKeys::getCurrentModifiers()); };
            addAndMakeVisible (b);
        }
        for (int l = 0; l < kLoops; ++l)
        {
            auto& b = loops[(size_t) l];
            const int n = kLoopBeats[(size_t) l];
            b.setButtonText (juce::String (n));
            b.setTitle ("Loop " + juce::String (n) + (n == 1 ? " beat" : " beats"));
            b.setTooltip (b.getTitle() + ", starting now");
            b.onClick = [this, n] { if (callbacks.onLoop) callbacks.onLoop (n); };
            addAndMakeVisible (b);
        }
    }

    void setModel (const ChannelView& v, const Facts& f, bool keepTicking)
    {
        const bool words = view.title != v.title || view.stateLine != v.stateLine || view.mix.letter != v.mix.letter || view.mix.heard() != v.mix.heard();
        view = v;
        if (words) repaint (heading);
        setTitle ("Channel " + v.mix.letter + ", " + v.title);
        showReadouts (tempo, key, v);
        play.setOn (v.mix.playing); play.setEnabled (v.canPlay);
        play.setTitle (v.mix.playing ? "Pause" : "Play");
        // While it plays, the screen refresh moves the playhead; the model's own reading,
        // up to a tenth of a second old, would pull it back.
        if (! (v.mix.playing && smooth.known && callbacks.readPosition)) smooth.snap (v.positionSeconds);
        position.set (smooth.shown, v.totalSeconds);
        position.setSections (v.sections);
        sections.set (v.sections, v.totalSeconds, v.positionSeconds);
        const float head = v.totalSeconds > 0.0 ? (float) (smooth.shown / v.totalSeconds) : 0.0f;
        for (size_t s = 0; s < stems.size(); ++s)
        {
            stems[s]->setStemState (v.mix.on[s], v.soloed[s], v.separated, v.mix.letter);
            stems[s]->setPlayheadNorm (head);
            stemLevels[s].show (f.stemNorm[s], f.stemText[s]);
        }
        for (size_t t = 0; t < tones.size(); ++t) tones[t].show (f.tone[t], f.toneText[t]);
        for (size_t c = 0; c < cues.size(); ++c)
        {
            const bool set = f.cues[c] >= 0.0;
            const int at = (int) juce::jmax (0.0, f.cues[c]);
            const auto time = juce::String (at / 60) + ":" + juce::String (at % 60).paddedLeft ('0', 2);
            const auto text = set ? time : "Cue " + juce::String ((int) c + 1);
            if (cues[c].getButtonText() != text) cues[c].setButtonText (text);
            cues[c].setOn (set);
            const auto say = set ? "Cue " + juce::String ((int) c + 1) + ", jumps to " + time + ". Shift-click to move it here, Option-click to clear it."
                                 : "Cue " + juce::String ((int) c + 1) + ", empty. Click to set it here.";
            if (cues[c].getTooltip() != say) { cues[c].setTooltip (say); cues[c].setTitle (say.upToFirstOccurrenceOf (".", false, false)); }
        }
        for (size_t l = 0; l < loops.size(); ++l) loops[l].setOn (std::abs (f.loopBeats - kLoopBeats[l]) < 1.0e-6);
        loopOff.setEnabled (f.loopBeats > 0.0);
        sync.setOn (f.synced); keyLock.setOn (f.keyLocked);
        beats.set (callbacks.readBeat ? callbacks.readBeat() : BeatNow(), view.beatsPerBar, view.hasBeats);
        frames.setRunning (keepTicking && v.mix.playing);
    }
    void setStemPeaks (int stem, std::vector<float> p) { if (juce::isPositiveAndBelow (stem, kNumStems)) stems[(size_t) stem]->setPeaks (std::move (p)); }
    const ReadoutButton& readout (bool isKey) const noexcept { return isKey ? key : tempo; }
    juce::Button& cue (int i) noexcept { return cues[(size_t) i]; }
    juce::Button& loop (int i) noexcept { return loops[(size_t) i]; }
    juce::Slider& tone (Tone t) noexcept { return tones[(size_t) t]; }
    juce::Slider& stemLevel (int s) noexcept { return stemLevels[(size_t) s]; }
    SectionRow& sectionRow() noexcept { return sections; }
    StemBlock& stem (int s) noexcept { return *stems[(size_t) s]; }

    void resized() override
    {
        namespace T = stemdeck::tokens;
        namespace L = stemdeck::layout;
        const bool compact = getHeight() < 600;
        auto area = getLocalBounds().reduced (24, 0).withTrimmedBottom (compact ? T::gap10 : 24);
        const int head = compact ? 40 : 52, pad = compact ? 38 : 48;
        const auto rows = L::rows (area, { L::Item::fixed (head, 10, T::gap7), L::Item::fixed (18, 4, T::gap3), L::Item::fixed (T::hitMin, 3, T::gap7),
                                           L::Item::flexible (220, 220, 1.0f, 9, compact ? T::gap7 : T::gap10),
                                           L::Item::fixed (pad, 8, T::gap6), L::Item::fixed (pad, 8, 0) });
        const auto top = L::columns (rows[0], { L::Item::fixed (T::backButtonWidth, 10, T::gap10), L::Item::flexible (160, 300, 1.0f, 9, T::gap10),
                                                L::Item::fixed (96, 8, T::gap5), L::Item::fixed (52, 8, T::gap6), L::Item::flexible (90, 130, 0.0f, 5, T::gap10),
                                                L::Item::fixed (70, 7, T::gap5), L::Item::fixed (90, 6, T::gap10),
                                                L::Item::fixed (90, 6, T::gap10), L::Item::fixed (head, 10, 0) });
        auto place = [] (juce::Component& c, juce::Rectangle<int> b, int h = 0)
        { c.setVisible (! b.isEmpty()); c.setBounds (b.isEmpty() || h == 0 ? b : b.withSizeKeepingCentre (b.getWidth(), h)); };
        place (back, top[0], T::backButtonHeight); heading = top[1];
        place (tempo, top[2], 30); place (key, top[3], 30); place (beats, top[4], 30);
        place (sync, top[5], 36); place (keyLock, top[6], 36); place (tools, top[7], 36); place (play, top[8]);
        place (position, rows[1]);
        place (sections, rows[2]);

        const auto body = L::columns (rows[3], { L::Item::flexible (420, 520, 1.6f, 10, 24), L::Item::flexible (240, 280, 1.0f, 9, 0) });
        const auto even = [] (juce::Rectangle<int> r, int n, int gap, int smallest)
        { return L::rows (r, std::vector<L::Item> ((size_t) n, L::Item::flexible (smallest, smallest, 1.0f, 5, gap))); };
        const auto stemRows = even (body[0], kNumStems, T::gap6, 44);
        for (size_t s = 0; s < stems.size(); ++s)
        {
            auto r = stemRows[s];
            place (stemLevels[s], r.isEmpty() ? r : r.removeFromRight (juce::jlimit (110, 180, r.getWidth() / 4)));
            r.removeFromRight (T::gap6);
            place (*stems[s], r);
        }
        const auto toneRows = even (body[1], numTones, T::gap5, 24);
        for (size_t t = 0; t < tones.size(); ++t) place (tones[t], toneRows[t]);

        auto cells = [] (juce::Rectangle<int> r, int n, int gap)
        { return L::columns (r, std::vector<L::Item> ((size_t) n, L::Item::flexible (44, 44, 1.0f, 5, gap))); };
        const auto cueCells = cells (rows[4], kCues, T::gap5);
        for (size_t c = 0; c < cues.size(); ++c) place (cues[c], cueCells[c]);
        auto loopRow = rows[5];
        loopWords = loopRow.removeFromLeft (110);
        const auto loopCells = cells (loopRow, kLoops + 1, T::gap5);
        for (size_t l = 0; l < loops.size(); ++l) place (loops[l], loopCells[l]);
        place (loopOff, loopCells[kLoops]);
    }

    void paint (juce::Graphics& g) override
    {
        namespace T = stemdeck::tokens;
        g.fillAll (T::c (T::bgApp));
        if (! g.clipRegionIntersects (heading) && ! g.clipRegionIntersects (loopWords)) return;
        auto h = heading;
        g.setColour (T::c (view.mix.heard() ? T::fgPrimary : T::fgFaint));
        g.setFont (T::display ((float) h.getHeight() * 1.05f));
        const int w = 10 + (int) std::ceil (juce::GlyphArrangement::getStringWidth (g.getCurrentFont(), view.mix.letter));
        g.drawText (view.mix.letter, h.removeFromLeft (w), juce::Justification::centredLeft, false);
        g.setColour (T::c (T::fgPrimary));
        g.setFont (T::display (17.0f));
        g.drawText (view.title, h.removeFromTop (h.getHeight() / 2).withTrimmedBottom (-2), juce::Justification::bottomLeft, true);
        g.setColour (T::c (T::fgMuted));
        g.setFont (T::ui (T::tBody));
        g.drawText (view.stateLine, h.withTrimmedTop (2), juce::Justification::topLeft, true);
        g.setColour (T::c (T::fgPrimary));
        g.setFont (T::display (15.0f));
        g.drawText ("Loop, in beats", loopWords, juce::Justification::centredLeft, true);
    }
    bool keyPressed (const juce::KeyPress& k) override
    {
        if (k == juce::KeyPress::escapeKey) { if (callbacks.onBack) callbacks.onBack(); return true; }
        return false;
    }

private:
    void tick (double elapsed)
    {
        beats.set (callbacks.readBeat ? callbacks.readBeat() : BeatNow(), view.beatsPerBar, view.hasBeats);
        if (! callbacks.readPosition || view.totalSeconds <= 0.0) return;
        const double rate = view.trackBpm > 1.0 && view.bpm > 1.0 ? view.bpm / view.trackBpm : 1.0;
        const double at = smooth.advance (callbacks.readPosition(), rate, elapsed, view.mix.playing);
        position.set (at, view.totalSeconds);                                  // repaints only when it moved
        for (auto& stem : stems) stem->setPlayheadNorm ((float) (at / view.totalSeconds));
    }

    ChannelView view;
    juce::Rectangle<int> heading, loopWords;
    BlockButton back { backLabel ("Board"), BlockButton::Style::control }, tools { "All tools", BlockButton::Style::control },
                play { "Play", BlockButton::Style::play }, loopOff { "End loop", BlockButton::Style::control },
                sync { "Sync", BlockButton::Style::toggle }, keyLock { "Key lock", BlockButton::Style::toggle };
    ReadoutButton tempo, key;
    BeatCounter beats;
    PositionStrip position;
    SectionRow sections;
    std::array<std::unique_ptr<StemBlock>, kNumStems> stems;
    std::array<Fill, kNumStems> stemLevels;
    std::array<Fill, numTones> tones;
    struct Pad : BlockButton { Pad() : BlockButton ({}, Style::toggle) {} };
    std::array<Pad, kCues> cues;
    std::array<Pad, kLoops> loops;
    SmoothHead smooth;
    FrameClock frames { *this, [this] (double elapsed) { tick (elapsed); } };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (BlocksChannelView)
};

} // namespace stemdeck::blocks
