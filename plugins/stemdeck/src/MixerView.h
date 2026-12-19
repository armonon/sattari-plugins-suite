#pragma once

#include "BlocksFill.h"
#include "ChannelTypes.h"

// The mixer: every channel Perform shows, with what Perform keeps one step away (gain,
// high / mid / low, filter, each stem) and how loud each channel really is. It draws the
// same Model as the Perform board, so "Level" is the same control on both screens.
class MixerView final : public juce::Component
{
public:
    enum Tone { high, mid, low, filter, numTones };   // top to bottom, as on any mixer
    struct Strip                                  // what the mixer adds to a board channel
    {
        std::array<float, stemdeck::blocks::kNumStems> stemNorm {};
        std::array<juce::String, stemdeck::blocks::kNumStems> stemText;
        std::array<float, numTones> tone {{ 0.5f, 0.5f, 0.5f, 0.5f }};
        std::array<juce::String, numTones> toneText;
        float gainNorm = 0.5f;
        juce::String gainText;
        bool muted = false, solo = false;
    };
    struct Callbacks
    {
        std::function<void (int channel, float norm)>           onLevel, onGain;
        std::function<void (int channel, int stem, float norm)> onStemLevel;
        std::function<void (int channel, Tone, float norm)>     onTone;
        std::function<void (int channel)>                       onMute, onSolo;
        std::function<std::array<float, 2> (int channel)>       readMeter;     // every frame
        std::function<std::array<float, 2>()>                   readMaster;
        std::function<void()>                                   onClose, onOpenMaster;
    } callbacks;

    MixerView()
    {
        setOpaque (true);
        setTitle ("Mixer");
        setDescription ("Gain, high, mid, low, filter, stem levels, level, mute and solo for every channel.");
        for (auto* b : { &close, &master }) addAndMakeVisible (*b);
        close.setTitle ("Back to the board");
        master.setTooltip ("Open the master output controls");
        close.onClick  = [this] { if (callbacks.onClose) callbacks.onClose(); };
        master.onClick = [this] { if (callbacks.onOpenMaster) callbacks.onOpenMaster(); };
    }

    void setModel (stemdeck::blocks::Model m, std::vector<Strip> extra)
    {
        bool rebuilt = m.channels.size() != strips.size();
        for (size_t i = 0; ! rebuilt && i < strips.size(); ++i)
            rebuilt = strips[i]->id != m.channels[i].id || strips[i]->isTrack != m.channels[i].mix.isTrack;
        model = std::move (m); facts = std::move (extra); facts.resize (model.channels.size());
        if (rebuilt) { rebuild(); resized(); repaint(); }
        push();
    }
    // One screen refresh: only the meters, and of those only what moved.
    void step (double elapsed)
    {
        for (int i = 0; i < numStrips(); ++i)
            strips[(size_t) i]->meter.set (callbacks.readMeter ? callbacks.readMeter (i) : std::array<float, 2> {}, model.channels[(size_t) i].mix.heard(), elapsed);
        const auto next = callbacks.readMaster ? callbacks.readMaster() : model.masterPeak;
        for (int c = 0; c < 2; ++c)
        {
            const auto r = masterBar (c);
            const int before = masterY (r, masterPeak[(size_t) c]), after = masterY (r, next[(size_t) c]);
            masterPeak[(size_t) c] = next[(size_t) c];
            if (before != after) repaint (r.withTop (juce::jmin (before, after) - 1).withBottom (juce::jmax (before, after) + 1));
        }
    }
    stemdeck::blocks::ChannelMeter* meter (int channel) const { return juce::isPositiveAndBelow (channel, numStrips()) ? &strips[(size_t) channel]->meter : nullptr; }
    juce::Slider* tone (int channel, Tone t) const { return juce::isPositiveAndBelow (channel, numStrips()) ? &strips[(size_t) channel]->tones[(size_t) t] : nullptr; }
    int numStrips() const noexcept { return (int) strips.size(); }
    juce::Slider* level (int channel) const { return juce::isPositiveAndBelow (channel, numStrips()) ? &strips[(size_t) channel]->level : nullptr; }
    juce::Slider* stemLevel (int channel, int stem) const { return juce::isPositiveAndBelow (channel, numStrips()) ? &strips[(size_t) channel]->stems[(size_t) stem] : nullptr; }

    void resized() override
    {
        namespace T = stemdeck::tokens;
        namespace L = stemdeck::layout;
        auto area = getLocalBounds().reduced (kMargin, 0);
        auto top = area.removeFromTop (T::pageHeaderHeight);
        stemdeck::blocks::placeBack (close, top);
        heading = top;
        area.removeFromBottom (T::gap10);
        const int masterWidth = juce::jlimit (150, 220, area.getWidth() / 6);
        auto stripsArea = area.withTrimmedRight (masterWidth + kMargin);

        const int n = numStrips();
        visible = juce::jlimit (0, n, (stripsArea.getWidth() + kGap) / (kMinStrip + kGap));
        first = juce::jlimit (0, juce::jmax (0, n - visible), first);
        const int width = visible > 0 ? juce::jmin (kMaxStrip, (stripsArea.getWidth() - kGap * (visible - 1)) / visible) : 0;
        // The master sits right after the last strip, so the page reads as one console;
        // with few channels the spare width stays at the right edge, not in a hole
        // between the channels and the master.
        const int used = visible > 0 ? width * visible + kGap * (visible - 1) : 0;
        masterPanel = (visible > 0 ? area.withX (area.getX() + used + kMargin) : area.withX (area.getRight() - masterWidth)).withWidth (masterWidth);
        master.setBounds (masterPanel.reduced (T::gap10).removeFromBottom (40));
        area = stripsArea;
        for (int i = 0; i < n; ++i)
        {
            const bool shown = i >= first && i < first + visible;
            strips[(size_t) i]->layout (shown ? area.removeFromLeft (width) : juce::Rectangle<int>());
            if (shown) area.removeFromLeft (kGap);
        }
    }

    void paint (juce::Graphics& g) override
    {
        namespace T = stemdeck::tokens;
        g.fillAll (T::c (T::bgApp));
        auto words = heading;
        if (! g.clipRegionIntersects (heading)) words = {};
        g.setColour (T::c (T::fgPrimary));
        g.setFont (T::display (22.0f));
        g.drawText ("Mixer", words.removeFromLeft (90), juce::Justification::centredLeft, false);
        g.setColour (T::c (T::fgMuted));
        g.setFont (T::ui (T::tBody));
        juce::String hint = strips.empty() ? "" : "Double-click anything to put it back.";
        if (visible < numStrips())
            hint = "Channels " + juce::String (first + 1) + " to " + juce::String (first + visible) + " of " + juce::String (numStrips()) + ". Scroll sideways for more.";
        g.drawText (hint, words, juce::Justification::centredLeft, true);

        if (strips.empty())
        {
            auto empty = getLocalBounds().withRight (masterPanel.getX()).withSizeKeepingCentre (360, 60);
            g.setColour (T::c (T::fgPrimary)); g.setFont (T::display (20.0f));
            g.drawText ("Nothing to mix yet", empty.removeFromTop (30), juce::Justification::centred, false);
            g.setColour (T::c (T::fgMuted)); g.setFont (T::ui (T::tBody));
            g.drawText ("Load a track on Perform and it shows up here.", empty, juce::Justification::centredTop, false);
        }
        for (int i = 0; i < numStrips(); ++i)
        {
            const auto& s = *strips[(size_t) i];
            if (s.header.isEmpty() || ! g.clipRegionIntersects (s.header)) continue;
            const auto& c = model.channels[(size_t) i];
            auto h = s.header;
            g.setColour (T::c (c.mix.heard() ? T::fgPrimary : T::fgFaint));
            g.setFont (T::display ((float) h.getHeight()));
            const int w = juce::jmin (h.getWidth() / 3, 8 + (int) std::ceil (juce::GlyphArrangement::getStringWidth (g.getCurrentFont(), c.mix.letter)));
            g.drawText (c.mix.letter, h.removeFromLeft (w), juce::Justification::centredLeft, false);
            g.setColour (T::c (T::fgPrimary));
            g.setFont (T::display (15.0f));
            g.drawText (c.title, h.removeFromTop (h.getHeight() / 2), juce::Justification::bottomLeft, true);
            g.setColour (T::c (T::fgMuted));
            g.setFont (T::ui (T::tSmall));
            const bool left = c.mix.letter == model.crossfade.left, right = c.mix.letter == model.crossfade.right;
            g.drawText (left ? "Left of the crossfader" : right ? "Right of the crossfader" : "Not on the crossfader",
                        h.withTrimmedTop (2), juce::Justification::topLeft, true);
        }

        if (! g.clipRegionIntersects (masterPanel)) return;
        g.setColour (T::c (T::barFace));
        g.fillRoundedRectangle (masterPanel.toFloat(), T::radiusControl);
        for (int ch = 0; ch < 2; ++ch)
        {
            const auto r = masterBar (ch);
            g.setColour (T::c (T::barControl)); g.fillRect (r);
            g.setColour (T::c (juce::Decibels::gainToDecibels (masterPeak[(size_t) ch], -60.0f) > -0.3f ? T::barMeterHot : T::barMeter));
            g.fillRect (r.withTop (masterY (r, masterPeak[(size_t) ch])));
        }
        auto m = masterPanel.reduced (T::gap10).withTrimmedBottom (40 + T::gap10);
        g.setColour (T::c (T::barText));
        g.setFont (T::display (15.0f));
        if (g.clipRegionIntersects (m.removeFromTop (24))) g.drawText ("Master", masterPanel.reduced (T::gap10).removeFromTop (24), juce::Justification::centredLeft, false);
        auto numbers = m.removeFromBottom (54);
        if (! g.clipRegionIntersects (numbers)) return;
        g.setFont (T::display (22.0f));
        g.drawText (model.lufs > -70.0 ? juce::String (model.lufs, 1) : juce::String ("Silent"), numbers.removeFromTop (30), juce::Justification::bottomLeft, false);
        g.setColour (T::c (T::barTextDim));
        g.setFont (T::ui (T::tSmall));
        g.drawText (model.lufs > -70.0 ? "LUFS, loudness now" : "", numbers, juce::Justification::topLeft, false);
    }
    void mouseWheelMove (const juce::MouseEvent&, const juce::MouseWheelDetails& w) override
    {
        if (visible >= numStrips()) return;
        wheel += std::abs (w.deltaX) > std::abs (w.deltaY) ? -w.deltaX : -w.deltaY;
        if (std::abs (wheel) < 0.15f) return;
        first += wheel > 0.0f ? 1 : -1; wheel = 0.0f;
        resized(); repaint();
    }

private:
    static constexpr int kMargin = 24, kGap = 16, kMinStrip = stemdeck::tokens::mixerStripMin, kMaxStrip = stemdeck::tokens::mixerStripMax, kTwoColumns = 244;
    juce::Rectangle<int> masterBar (int c) const
    {
        namespace T = stemdeck::tokens;
        auto m = masterPanel.reduced (T::gap10).withTrimmedBottom (40 + T::gap10).withTrimmedTop (24).withTrimmedBottom (54 + T::gap10);
        const int bar = juce::jmin (36, (m.getWidth() - T::gap6) / 2);
        return m.withX (m.getX() + c * (bar + T::gap6)).withWidth (bar);
    }
    static int masterY (juce::Rectangle<int> r, float peak)
    {
        const float db = juce::Decibels::gainToDecibels (peak, -60.0f);
        return r.getBottom() - juce::roundToInt ((float) r.getHeight() * juce::jlimit (0.0f, 1.0f, (db + 60.0f) / 60.0f));
    }

    struct Column
    {
        juce::int64 id = -1;
        bool isTrack = true;
        juce::Rectangle<int> header;
        std::array<stemdeck::blocks::Fill, stemdeck::blocks::kNumStems> stems;
        std::array<stemdeck::blocks::Fill, numTones> tones;
        stemdeck::blocks::Fill gain, level;
        stemdeck::blocks::ChannelMeter meter;
        stemdeck::blocks::BlockButton mute { "Mute", stemdeck::blocks::BlockButton::Style::toggle },
                                      solo { "Solo", stemdeck::blocks::BlockButton::Style::toggle };

        // Wide strips put tone and stems side by side; narrow ones stack them.
        void layout (juce::Rectangle<int> r)
        {
            namespace T = stemdeck::tokens;
            namespace L = stemdeck::layout;
            using Rect = juce::Rectangle<int>;
            const bool pair = isTrack && r.getWidth() >= kTwoColumns;
            const auto knob = [] (bool here, int gap) { return L::Item::flexible (here ? 24 : 0, here ? 32 : 0, 0.0f, 6, here ? gap : 0); };
            std::vector<L::Item> spec { L::Item::fixed (44, 10, T::gap7), knob (isTrack, T::gap10) };
            for (int i = 0; i < 4; ++i) spec.push_back (knob (true, i < 3 ? T::gap3 : T::gap10));
            for (int i = 0; i < 4; ++i) spec.push_back (knob (isTrack && ! pair, i < 3 ? T::gap3 : T::gap10));
            spec.push_back (L::Item::flexible (90, 90, 1.0f, 9, T::gap6));
            spec.push_back (L::Item::flexible (34, 40, 0.0f, 8, 0));
            const auto rows = L::rows (r, spec);
            header = rows[0];
            auto place = [] (juce::Component& c, Rect b) { c.setVisible (! b.isEmpty()); c.setBounds (b); };
            place (gain, rows[1]);
            for (size_t i = 0; i < 4; ++i)
            {
                auto row = rows[2 + i];
                place (tones[i], pair ? row.removeFromLeft ((row.getWidth() - T::gap6) / 2) : row);
                if (pair) row.removeFromLeft (T::gap6);
                place (stems[i], pair ? row : rows[6 + i]);
            }
            auto tall = rows[10];
            place (meter, tall.isEmpty() ? tall : tall.removeFromRight (stemdeck::blocks::ChannelMeter::kWidth));
            tall.removeFromRight (T::gap6);
            place (level, tall);
            auto foot = rows[11];
            place (mute, foot.isEmpty() ? foot : foot.removeFromLeft ((foot.getWidth() - T::gap5) / 2));
            foot.removeFromLeft (T::gap5);
            place (solo, foot);
        }
    };

    void rebuild()
    {
        namespace T = stemdeck::tokens;
        static constexpr juce::uint32 colours[] { T::blockVox, T::blockDrm, T::blockBas, T::blockOth };
        strips.clear();
        for (int i = 0; i < (int) model.channels.size(); ++i)
        {
            auto s = std::make_unique<Column>();
            auto* raw = s.get();
            const auto& c = model.channels[(size_t) i];
            raw->id = c.id; raw->isTrack = c.mix.isTrack;
            const auto who = ", channel " + c.mix.letter;
            for (int k = 0; k < stemdeck::blocks::kNumStems; ++k)
            {
                auto& f = raw->stems[(size_t) k];
                f.configure (stemdeck::blocks::stemName (k), false, 0.5, colours[k], T::blockInk);
                f.setTitle (stemdeck::blocks::stemName (k) + " level" + who);
                f.setTooltip ("How loud this stem is. Double-click for 100.");
                f.onValueChange = [this, i, k, &f] { if (callbacks.onStemLevel) callbacks.onStemLevel (i, k, (float) f.getValue()); };
                addChildComponent (f);
            }
            static constexpr const char* toneNames[] { "High", "Mid", "Low", "Filter" };
            for (int t = 0; t < numTones; ++t)
            {
                auto& f = raw->tones[(size_t) t];
                f.configure (toneNames[t], false, 0.5, T::blockInk, T::barText);
                f.setCentred (t == filter ? 46 : 38);
                f.setTitle (toneNames[t] + who);
                f.setTooltip (t == filter ? "Left keeps only the lows, right keeps only the highs. Double-click to open it."
                                          : "Drag to cut or boost, from -24 dB to +9.5 dB. Double-click for 0 dB.");
                f.onValueChange = [this, i, t, &f] { if (callbacks.onTone) callbacks.onTone (i, (Tone) t, (float) f.getValue()); };
                addChildComponent (f);
            }
            raw->meter.setTitle ("Loudness" + who);
            addChildComponent (raw->meter);
            raw->gain.configure ("Gain", false, 0.5, T::fgMuted, T::barText);   // white on fgFaint was 3.3:1; on fgMuted about 7:1
            raw->gain.setTitle ("Gain" + who);
            raw->gain.setTooltip ("How loud the track comes in, before the level. Use it to even out quiet and loud tracks.");
            raw->gain.onValueChange = [this, i, raw] { if (callbacks.onGain) callbacks.onGain (i, (float) raw->gain.getValue()); };
            raw->level.configure ("Level", true, c.mix.isTrack ? 1.0 : 0.5, T::blockInk, T::barText);
            raw->level.setTitle ("Level" + who);
            raw->level.setTooltip ("The same level as on Perform");
            raw->level.onValueChange = [this, i, raw] { if (callbacks.onLevel) callbacks.onLevel (i, (float) raw->level.getValue()); };
            raw->mute.onClick = [this, i] { if (callbacks.onMute) callbacks.onMute (i); };
            raw->solo.onClick = [this, i] { if (callbacks.onSolo) callbacks.onSolo (i); };
            raw->mute.setTooltip ("Silence this channel"); raw->solo.setTooltip ("Hear only this channel");
            raw->mute.setShowsState (true); raw->solo.setShowsState (true);
            raw->mute.setTitle ("Mute" + who); raw->solo.setTitle ("Solo" + who);
            for (auto* comp : { (juce::Component*) &raw->gain, (juce::Component*) &raw->level, (juce::Component*) &raw->mute, (juce::Component*) &raw->solo })
                addChildComponent (*comp);
            strips.push_back (std::move (s));
        }
    }

    void push()
    {
        juce::String words = model.crossfade.left + model.crossfade.right;
        for (int i = 0; i < numStrips(); ++i)
        {
            auto& s = *strips[(size_t) i];
            const auto& c = model.channels[(size_t) i];
            const auto& f = facts[(size_t) i];
            for (size_t k = 0; k < s.stems.size(); ++k) s.stems[k].show (f.stemNorm[k], f.stemText[k]);
            s.gain.show (f.gainNorm, f.gainText);
            for (size_t t = 0; t < s.tones.size(); ++t) s.tones[t].show (f.tone[t], f.toneText[t]);
            s.level.show (c.levelNorm, c.levelText);
            s.mute.setOn (f.muted); s.solo.setOn (f.solo);
            words << c.title << (int) c.mix.heard() << '|';
        }
        if (words != signature) { signature = words; repaint(); }
        const auto loud = model.lufs > -70.0 ? juce::String (model.lufs, 1) : juce::String();
        if (loud != loudness) { loudness = loud; repaint (masterPanel.withTop (masterPanel.getBottom() - 130)); }
        frames.setRunning (isVisible());
        frames.setCalm (model.calm);
        if (! isShowing()) step (0.0);
    }

    stemdeck::blocks::Model model;
    std::vector<Strip> facts;
    std::vector<std::unique_ptr<Column>> strips;
    juce::Rectangle<int> heading, masterPanel;
    int first = 0, visible = 0;
    float wheel = 0.0f;
    juce::String signature, loudness;
    std::array<float, 2> masterPeak {};
    stemdeck::blocks::BlockButton close { stemdeck::blocks::backLabel ("Board"), stemdeck::blocks::BlockButton::Style::control },
                                  master { "Controls", stemdeck::blocks::BlockButton::Style::bar };

    stemdeck::blocks::FrameClock frames { *this, [this] (double elapsed) { step (elapsed); } };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (MixerView)
};
