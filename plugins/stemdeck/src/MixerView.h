#pragma once

#include "BlocksFill.h"
#include "ChannelTypes.h"

// The mixer: every channel Perform shows, with the levels Perform keeps one step
// away (each stem, and the gain before the level). It draws the same Model as the
// Perform board, so "Level" is the same control on both screens.
class MixerView final : public juce::Component
{
public:
    struct Strip                                  // what the mixer adds to a board channel
    {
        std::array<float, stemdeck::blocks::kNumStems> stemNorm {};
        std::array<juce::String, stemdeck::blocks::kNumStems> stemText;
        float gainNorm = 0.5f, peak = 0.0f;
        juce::String gainText;
        bool muted = false, solo = false, hasGain = false;
    };
    struct Callbacks
    {
        std::function<void (int channel, float norm)>           onLevel, onGain;
        std::function<void (int channel, int stem, float norm)> onStemLevel;
        std::function<void (int channel)>                       onMute, onSolo;
        std::function<void()>                                   onClose, onOpenMaster;
    } callbacks;

    MixerView()
    {
        setOpaque (true);
        setTitle ("Mixer");
        setDescription ("Level, gain, stem levels, mute and solo for every channel.");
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
        masterPanel = area.removeFromRight (juce::jlimit (150, 220, area.getWidth() / 6));
        area.removeFromRight (kMargin);
        master.setBounds (masterPanel.reduced (T::gap10).removeFromBottom (40));

        const int n = numStrips();
        visible = juce::jlimit (0, n, (area.getWidth() + kGap) / (kMinStrip + kGap));
        first = juce::jlimit (0, juce::jmax (0, n - visible), first);
        const int width = visible > 0 ? juce::jmin (kMaxStrip, (area.getWidth() - kGap * (visible - 1)) / visible) : 0;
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
        g.setColour (T::c (T::fgPrimary));
        g.setFont (T::display (22.0f));
        g.drawText ("Mixer", words.removeFromLeft (90), juce::Justification::centredLeft, false);
        g.setColour (T::c (T::fgMuted));
        g.setFont (T::ui (T::tBody));
        juce::String hint = strips.empty() ? "" : "Double-click any level to put it back to 100.";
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
            if (s.header.isEmpty()) continue;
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

        g.setColour (T::c (T::barFace));
        g.fillRoundedRectangle (masterPanel.toFloat(), T::radiusControl);
        auto m = masterPanel.reduced (T::gap10).withTrimmedBottom (40 + T::gap10);
        g.setColour (T::c (T::barText));
        g.setFont (T::display (15.0f));
        g.drawText ("Master", m.removeFromTop (24), juce::Justification::centredLeft, false);
        auto numbers = m.removeFromBottom (54);
        g.setFont (T::display (22.0f));
        g.drawText (model.lufs > -70.0 ? juce::String (model.lufs, 1) : juce::String ("Silent"), numbers.removeFromTop (30), juce::Justification::bottomLeft, false);
        g.setColour (T::c (T::barTextDim));
        g.setFont (T::ui (T::tSmall));
        g.drawText (model.lufs > -70.0 ? "LUFS, loudness now" : "", numbers, juce::Justification::topLeft, false);
        m.removeFromBottom (T::gap10);
        const int bar = juce::jmin (36, (m.getWidth() - T::gap6) / 2);
        for (int ch = 0; ch < 2; ++ch)
        {
            auto r = m.removeFromLeft (bar).toFloat(); m.removeFromLeft (T::gap6);
            const float db = juce::Decibels::gainToDecibels (model.masterPeak[(size_t) ch], -60.0f);
            g.setColour (T::c (T::barControl)); g.fillRect (r);
            g.setColour (T::c (db > -0.3f ? T::barMeterHot : T::barMeter));
            g.fillRect (r.removeFromBottom (r.getHeight() * juce::jlimit (0.0f, 1.0f, (db + 60.0f) / 60.0f)));
        }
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
    static constexpr int kMargin = 24, kGap = 16, kMinStrip = 132, kMaxStrip = 260;

    struct Column
    {
        juce::int64 id = -1;
        bool isTrack = true;
        juce::Rectangle<int> header;
        std::array<stemdeck::blocks::Fill, stemdeck::blocks::kNumStems> stems;
        stemdeck::blocks::Fill gain, level;
        stemdeck::blocks::BlockButton mute { "Mute", stemdeck::blocks::BlockButton::Style::toggle },
                                      solo { "Solo", stemdeck::blocks::BlockButton::Style::toggle };

        void layout (juce::Rectangle<int> r)
        {
            namespace T = stemdeck::tokens;
            namespace L = stemdeck::layout;
            const int stem = isTrack ? 28 : 0, gap = isTrack ? T::gap5 : 0;
            const auto rows = L::rows (r, {
                L::Item::fixed (44, 10, T::gap7),
                L::Item::fixed (stem, 5, gap), L::Item::fixed (stem, 5, gap), L::Item::fixed (stem, 5, gap), L::Item::fixed (stem, 5, isTrack ? T::gap10 : 0),
                L::Item::fixed (isTrack ? 28 : 0, 6, gap),
                L::Item::flexible (110, 110, 1.0f, 9, T::gap6),
                L::Item::fixed (40, 8, 0) });
            header = rows[0];
            auto place = [] (juce::Component& c, juce::Rectangle<int> b) { c.setVisible (! b.isEmpty()); c.setBounds (b); };
            for (size_t s = 0; s < stems.size(); ++s) place (stems[s], rows[1 + s]);
            place (gain, rows[5]); place (level, rows[6]);
            auto foot = rows[7];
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
                f.onValueChange = [this, i, k, &f] { if (callbacks.onStemLevel) callbacks.onStemLevel (i, k, (float) f.getValue()); };
                addChildComponent (f);
            }
            raw->gain.configure ("Gain", false, 0.5, T::fgFaint, T::barText);
            raw->gain.setTitle ("Gain" + who);
            raw->gain.setTooltip ("How loud the track comes in, before the level. Use it to even out quiet and loud tracks.");
            raw->gain.onValueChange = [this, i, raw] { if (callbacks.onGain) callbacks.onGain (i, (float) raw->gain.getValue()); };
            raw->level.configure ("Level", true, c.mix.isTrack ? 1.0 : 0.5, T::blockInk, T::barText);
            raw->level.setTitle ("Level" + who);
            raw->level.setTooltip ("The same level as on Perform");
            raw->level.onValueChange = [this, i, raw] { if (callbacks.onLevel) callbacks.onLevel (i, (float) raw->level.getValue()); };
            raw->mute.onClick = [this, i] { if (callbacks.onMute) callbacks.onMute (i); };
            raw->solo.onClick = [this, i] { if (callbacks.onSolo) callbacks.onSolo (i); };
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
            s.level.show (c.levelNorm, c.levelText, f.peak);
            s.mute.setOn (f.muted); s.solo.setOn (f.solo);
            words << c.title << (int) c.mix.heard() << '|';
        }
        if (words != signature) { signature = words; repaint(); }
        else repaint (masterPanel);
    }

    stemdeck::blocks::Model model;
    std::vector<Strip> facts;
    std::vector<std::unique_ptr<Column>> strips;
    juce::Rectangle<int> heading, masterPanel;
    int first = 0, visible = 0;
    float wheel = 0.0f;
    juce::String signature;
    stemdeck::blocks::BlockButton close { stemdeck::blocks::backLabel ("Board"), stemdeck::blocks::BlockButton::Style::control },
                                  master { "Controls", stemdeck::blocks::BlockButton::Style::bar };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (MixerView)
};
