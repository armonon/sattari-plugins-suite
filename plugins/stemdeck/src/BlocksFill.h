#pragma once

#include "BlocksPerformView.h"

namespace stemdeck::blocks
{

// A level drawn as a filled block: sideways for stems and gain, upright for the channel.
class Fill : public juce::Slider
{
public:
    Fill()
    {
        setTextBoxStyle (juce::Slider::NoTextBox, false, 0, 0);
        setRange (0.0, 1.0, 0.0);
        setWantsKeyboardFocus (true);
        setScrollWheelEnabled (false);
        setSliderSnapsToMousePosition (false);
    }
    void configure (juce::String name, bool isUpright, double resetTo, juce::uint32 face, juce::uint32 faceText)
    {
        label = std::move (name); upright = isUpright; fill = face; fillText = faceText;
        setSliderStyle (upright ? juce::Slider::LinearVertical : juce::Slider::LinearHorizontal);
        setMouseCursor (upright ? juce::MouseCursor::UpDownResizeCursor : juce::MouseCursor::LeftRightResizeCursor);
        setDoubleClickReturnValue (true, resetTo);
    }
    void setCentred (int widthOfReadout) { centred = true; readoutWidth = widthOfReadout; }   // EQ, filter, pitch
    void setReadoutWidth (int w) { readoutWidth = w; }                                         // readings longer than "100"
    void show (float norm, const juce::String& text, float meterLevel = 0.0f)
    {
        if (! isMouseButtonDown()) setValue (norm, juce::dontSendNotification);
        if (text != readout || std::abs (meterLevel - meter) > 0.01f) { readout = text; meter = meterLevel; repaint(); }
    }
    void paint (juce::Graphics& g) override
    {
        namespace T = stemdeck::tokens;
        const auto r = getLocalBounds().toFloat();
        juce::Path clip; clip.addRoundedRectangle (r, T::radiusControl);
        auto filled = r, rest = r;
        const float v = (float) getValue();
        if (upright) { filled = r.withTop (r.getBottom() - r.getHeight() * v); rest = r.withBottom (filled.getY()); }
        else         { filled = r.withWidth (r.getWidth() * v); rest = r.withLeft (filled.getRight()); }
        if (centred)                              // filled from the middle out
        {
            const float x = r.getWidth() * v, mid = r.getWidth() * 0.5f;
            filled = juce::Rectangle<float>::leftTopRightBottom (juce::jmin (x, mid), 0.0f, juce::jmax (x, mid), r.getBottom());
            rest = r;
        }
        auto draw = [&] (juce::Rectangle<float> part, juce::uint32 face, juce::uint32 text)
        {
            if (part.isEmpty()) return;
            juce::Graphics::ScopedSaveState save (g);
            g.reduceClipRegion (clip);
            g.reduceClipRegion (part.getSmallestIntegerContainer());
            g.setColour (T::c (face));
            g.fillRect (part);
            auto words = getLocalBounds().reduced (T::gap10, upright ? T::gap7 : 0);
            if (upright) words = words.removeFromTop (22);
            g.setColour (T::c (text));
            g.setFont (T::display (upright ? 15.0f : 13.0f));
            words.removeFromRight (juce::jmin (readoutWidth, words.getWidth() / 2));
            g.drawText (label, words, juce::Justification::centredLeft, true);
        };
        draw (rest, T::blockOff, T::fgPrimary);
        draw (filled, fill, fillText);
        // The readout is drawn once, in one colour. Clipped to each side like the
        // label, a value sitting on the fill edge ("-1.0" on the ceiling) split
        // down the middle of a digit.
        if (readout.isNotEmpty())
        {
            const auto font = T::display (upright ? 15.0f : 13.0f);
            auto words = getLocalBounds().reduced (T::gap10, upright ? T::gap7 : 0);
            if (upright) words = words.removeFromTop (22);
            const auto box = words.removeFromRight (juce::jmin (readoutWidth, words.getWidth() / 2)).toFloat();
            const float w = juce::jmin (box.getWidth(), juce::GlyphArrangement::getStringWidth (font, readout));
            const auto ink = box.withLeft (box.getRight() - w).withSizeKeepingCentre (w, font.getHeight());
            const bool onFill = filled.contains (ink.getCentre());
            // Works for centred fills too, where "rest" is the whole control.
            const bool split = filled.intersects (ink) && ! filled.contains (ink);
            if (split)
            {
                juce::Graphics::ScopedSaveState save (g);
                g.reduceClipRegion (clip);
                g.setColour (T::c (onFill ? fill : T::blockOff));
                g.fillRoundedRectangle (ink.expanded ((float) T::gap2, (float) T::gap1), T::radiusControl);
            }
            g.setColour (T::c (onFill ? fillText : T::fgPrimary));
            g.setFont (font);
            g.drawText (readout, box, juce::Justification::centredRight, false);
        }
        if (centred)
        {
            g.setColour (T::c (T::fgFaint));
            g.fillRect (juce::Rectangle<float> (2.0f, r.getHeight()).withCentre (r.getCentre()));
        }
        if (upright && meter > 0.0f)
        {
            g.setColour (T::c (meter >= 1.0f ? T::danger : T::blockInk));
            g.fillRect (r.withLeft (r.getRight() - 8.0f).withTop (r.getBottom() - r.getHeight() * juce::jmin (1.0f, meter)));
        }
        paintkit::focusRing (g, *this, T::c (T::fgFaint));
    }
private:
    juce::String label, readout;
    bool upright = false, centred = false;
    int readoutWidth = 38;
    juce::uint32 fill = 0, fillText = 0;
    float meter = 0.0f;
};

// A channel's level, left and right, on a dB scale with the last peak held. Read from the
// audio thread's own atomics; a frame repaints only the part of a bar that moved.
class ChannelMeter : public juce::Component, public juce::SettableTooltipClient
{
public:
    ChannelMeter()
    {
        setOpaque (true);
        setTooltip ("How loud this channel is after its level, before the crossfader. Red is over 0 dB. Click to clear the peak.");
    }
    void set (std::array<float, 2> peaks, bool isHeard, double elapsed)
    {
        if (isHeard != heard) { heard = isHeard; repaint(); }
        for (size_t c = 0; c < 2; ++c)
        {
            auto& b = bars[c];
            const int before = yFor (b.now), heldBefore = yFor (b.held);
            b.now = peaks[c];
            if (peaks[c] >= b.held) { b.held = peaks[c]; b.age = 0.0; }
            else if ((b.age += elapsed) > 1.5) b.held = juce::jmax (peaks[c], b.held * (float) std::pow (10.0, -elapsed));   // 20 dB a second
            if (peaks[c] > 1.0f && ! over) { over = true; repaint(); }
            const int after = yFor (b.now), heldAfter = yFor (b.held);
            const auto bar = barBounds ((int) c);
            if (before != after) repaint (bar.withTop (juce::jmin (before, after) - 1).withBottom (juce::jmax (before, after) + 1));
            if (heldBefore != heldAfter)
                for (const int y : { heldBefore, heldAfter }) repaint (bar.withTop (y - 2).withBottom (y + 3));
        }
    }
    float peakShown (int c) const noexcept { return bars[(size_t) c].now; }
    bool wentOver() const noexcept { return over; }
    void mouseDown (const juce::MouseEvent&) override { over = false; for (auto& b : bars) b.held = b.now; repaint(); }
    void paint (juce::Graphics& g) override
    {
        namespace T = stemdeck::tokens;
        g.fillAll (T::c (T::bgApp));
        const int zero = yFor (1.0f);
        for (int c = 0; c < 2; ++c)
        {
            const auto& b = bars[(size_t) c];
            const auto r = barBounds (c);
            if (! g.clipRegionIntersects (r)) continue;
            g.setColour (T::c (over ? T::meterHot : T::blockOff).withAlpha (over ? 0.35f : 1.0f));
            g.fillRect (r.withBottom (zero - 1));                     // above 0 dB
            g.setColour (T::c (T::blockOff));
            g.fillRect (r.withTop (zero));
            const int y = yFor (b.now);
            g.setColour (T::c (heard ? T::blockInk : T::fgFaint));
            g.fillRect (r.withTop (juce::jmax (zero, y)));
            if (y < zero - 1) { g.setColour (T::c (T::meterHot)); g.fillRect (r.withTop (y).withBottom (zero - 1)); }
            if (b.held > 0.0011f)
            {
                g.setColour (T::c (b.held > 1.0f ? T::meterHot : T::fgTertiary));
                g.fillRect (r.withTop (yFor (b.held)).withHeight (2));
            }
        }
        const auto scale = getLocalBounds().withTrimmedLeft (barBounds (1).getRight() + T::gap2);
        if (scale.getWidth() < 14 || ! g.clipRegionIntersects (scale)) return;
        g.setColour (T::c (T::fgMuted));
        g.setFont (T::ui (T::tCaption));
        int last = -100;
        // Marks with their minus sign: "6" under "0" read as six above it.
        for (const int db : { 0, -6, -12, -24, -36, -48 })
        {
            const int y = yFor (juce::Decibels::decibelsToGain ((float) db));
            if (y - last < 12 || y > getHeight() - 6) continue;
            g.drawText (juce::String (db), scale.withY (juce::jmax (0, y - 6)).withHeight (12), juce::Justification::centredLeft, false);
            last = y;
        }
    }
    static constexpr int kWidth = 44;
private:
    struct Bar { float now = 0.0f, held = 0.0f; double age = 0.0; };
    int yFor (float peak) const noexcept { return juce::roundToInt ((float) getHeight() * (1.0f - meterNorm (peak))); }
    juce::Rectangle<int> barBounds (int c) const noexcept { return { c * 13, 0, 11, getHeight() }; }
    std::array<Bar, 2> bars;
    bool heard = false, over = false;
};

} // namespace stemdeck::blocks
