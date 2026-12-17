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

} // namespace stemdeck::blocks
