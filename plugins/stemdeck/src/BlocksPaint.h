#pragma once

// What every Blocks surface draws with: the focus ring, the waveform bars, a cached
// picture, and the flat button.
#include <juce_gui_basics/juce_gui_basics.h>
#include <functional>
#include <memory>
#include "BlocksModel.h"
#include "DesignTokens.h"

namespace stemdeck::blocks
{

namespace paintkit
{
    namespace T = stemdeck::tokens;
    inline constexpr int kBarPitch = 5, kBarWidth = 3;   // waveform bars, px

    inline void focusRing (juce::Graphics& g, const juce::Component& c, juce::Colour colour)
    {
        if (! c.hasKeyboardFocus (true)) return;
        g.setColour (colour);
        g.drawRoundedRectangle (c.getLocalBounds().toFloat().reduced (2.0f), T::radiusControl, 2.0f);
    }

    // Peak bars. `peaks` covers the whole track; the block shows all of it, so a
    // DJ can see where the vocal comes back, not only where it is now.
    inline void bars (juce::Graphics& g, juce::Rectangle<float> r, const std::vector<float>& peaks, juce::Colour colour)
    {
        if (r.getHeight() < 6.0f || r.getWidth() < 10.0f) return;
        g.setColour (colour);
        const int count = juce::jmax (1, (int) (r.getWidth() / (float) kBarPitch));
        const int n = (int) peaks.size();
        for (int i = 0; i < count; ++i)
        {
            float peak = 0.0f;
            if (n > 0)
                for (int k = i * n / count, end = juce::jmax (k + 1, (i + 1) * n / count); k < end && k < n; ++k)
                    peak = juce::jmax (peak, peaks[(size_t) k]);
            const float h = juce::jmax (1.0f, peak * r.getHeight());
            g.fillRect (r.getX() + (float) (i * kBarPitch), r.getCentreY() - h * 0.5f, (float) kBarWidth, h);
        }
    }

    // A drawing kept as an image at the screen's own sharpness, redrawn only when what it
    // shows changes. A playhead crossing a waveform then costs one image copy.
    class Picture
    {
    public:
        template <typename Draw>
        void paint (juce::Graphics& g, juce::Rectangle<int> area, juce::int64 what, Draw&& draw)
        {
            if (area.isEmpty()) return;
            const float scale = g.getInternalContext().getPhysicalPixelScaleFactor();
            if (image.isNull() || what != shows || ! juce::exactlyEqual (scale, drawnAt) || area.getWidth() != width || area.getHeight() != height)
            {
                shows = what; drawnAt = scale; width = area.getWidth(); height = area.getHeight();
                image = juce::Image (juce::Image::ARGB, juce::jmax (1, juce::roundToInt (width * scale)), juce::jmax (1, juce::roundToInt (height * scale)), true);
                juce::Graphics into (image);
                into.addTransform (juce::AffineTransform::scale (scale));
                draw (into, juce::Rectangle<float> ((float) width, (float) height));
                ++drawn;
            }
            g.drawImageTransformed (image, juce::AffineTransform::scale (1.0f / scale).translated ((float) area.getX(), (float) area.getY()));
        }
        void forget() { image = {}; }
        int timesDrawn() const noexcept { return drawn; }
    private:
        juce::Image image;
        juce::int64 shows = 0;
        float drawnAt = 0.0f;
        int width = 0, height = 0, drawn = 0;
    };

    inline void playGlyph (juce::Graphics& g, juce::Rectangle<float> r, bool playing, juce::Colour colour)
    {
        g.setColour (colour);
        if (playing)
        {
            const float w = r.getWidth() * 0.32f;
            g.fillRect (r.withWidth (w));
            g.fillRect (r.withLeft (r.getRight() - w));
            return;
        }
        juce::Path p;
        p.addTriangle (r.getX(), r.getY(), r.getRight(), r.getCentreY(), r.getX(), r.getBottom());
        g.fillPath (p);
    }
}

// Flat button used in the columns and on the black action bar.
class BlockButton : public juce::Button
{
public:
    enum class Style { control, toggle, play, bar, barPrimary };
    BlockButton (const juce::String& label, Style s) : juce::Button (label), style (s)
    { setButtonText (label); setWantsKeyboardFocus (true); }
    void setAccent (int displayStem) { if (accent != displayStem) { accent = displayStem; repaint(); } }   // bar style only; -1 = none
    void setOn (bool v) { if (v != getToggleState()) { setToggleState (v, juce::dontSendNotification); repaint(); } }
    // An on/off setting (not one choice of several): draws a state dot, filled when
    // on and a ring when off, so a switch never reads as an action button.
    void setShowsState (bool v) { if (v != showsState) { showsState = v; repaint(); } }
    // Still a live button, but nothing is behind it yet (a crossfader end with no track):
    // muted words on the usual face. Disabled would also stop the click.
    void setMuted (bool v) { if (v != muted) { muted = v; repaint(); } }
    void paintButton (juce::Graphics& g, bool over, bool down) override
    {
        namespace T = stemdeck::tokens;
        const bool on = getToggleState();
        auto face = T::c (T::blockOff), text = T::c (T::fgPrimary);
        if ((style == Style::play || style == Style::toggle) && on)  { face = T::c (T::blockInk); text = T::c (T::barText); }
        if (style == Style::bar)         { face = on ? T::c (T::barMeter) : T::c (T::barControl); text = on ? T::c (T::blockInk) : T::c (T::barText); }
        if (style == Style::bar && accent >= 0 && isEnabled()) { face = T::blockFill (accent); text = T::c (T::blockInk); }
        if (style == Style::barPrimary)  { face = T::c (T::barText); text = T::c (T::blockInk); }
        if (muted) text = T::c (style == Style::bar || style == Style::barPrimary ? T::barTextDim : T::fgMuted);
        // Disabled: an outline with muted words. Clearly off, still readable (AA);
        // the old 40% fade put the words at about 2.6:1.
        const float alpha = 1.0f;
        const bool dark = style == Style::bar || style == Style::barPrimary;
        if (! isEnabled())
        {
            face = juce::Colours::transparentBlack;
            text = T::c (dark ? T::barTextDim : T::fgMuted);
        }
        else if (over || down)
            face = face.interpolatedWith (style == Style::bar && ! on && accent < 0 ? T::c (T::barText) : T::c (T::blockInk), down ? 0.16f : 0.08f);
        g.setColour (face.withMultipliedAlpha (alpha));
        g.fillRoundedRectangle (getLocalBounds().toFloat(), T::radiusControl);
        if (! isEnabled())
        {
            g.setColour (T::c (dark ? T::barControl : T::borderSubtle));
            g.drawRoundedRectangle (getLocalBounds().toFloat().reduced (0.5f), T::radiusControl, 1.0f);
        }
        if (style == Style::play)
        {
            const float side = juce::jmin (14.0f, (float) getHeight() * 0.3f);
            paintkit::playGlyph (g, juce::Rectangle<float> (side * 0.86f, side).withCentre (getLocalBounds().toFloat().getCentre()),
                                 on, text.withMultipliedAlpha (alpha));
        }
        else
        {
            auto textArea = getLocalBounds().reduced (T::gap6, 0);
            g.setFont (T::display (14.0f));
            if (showsState)
            {
                // Dot and words are one centred group, a fixed gap apart, so the dot never
                // sits on the words of a narrow button or drifts off them on a wide one.
                constexpr int dotSide = 9, dotGap = T::gap6;
                const int words = juce::jmin (textArea.getWidth() - dotSide - dotGap,
                                              (int) std::ceil (juce::GlyphArrangement::getStringWidth (g.getCurrentFont(), getButtonText())));
                auto group = textArea.withSizeKeepingCentre (dotSide + dotGap + juce::jmax (0, words), textArea.getHeight());
                const auto dot = group.removeFromLeft (dotSide).toFloat().withSizeKeepingCentre ((float) dotSide, (float) dotSide);
                group.removeFromLeft (dotGap);
                textArea = group;
                g.setColour (text.withMultipliedAlpha (alpha));
                if (on) g.fillEllipse (dot);
                else    g.drawEllipse (dot.reduced (0.75f), 1.5f);
            }
            g.setColour (text.withMultipliedAlpha (alpha));
            g.drawFittedText (getButtonText(), textArea, showsState ? juce::Justification::centredLeft : juce::Justification::centred, 1);
        }
        paintkit::focusRing (g, *this, style == Style::bar ? T::c (T::barText) : T::c (T::fgFaint));
    }
private:
    Style style;
    int accent = -1;
    bool showsState = false, muted = false;
};

} // namespace stemdeck::blocks
