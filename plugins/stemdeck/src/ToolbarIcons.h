#pragma once

// Vector icons + pill styling for the top-toolbar transport buttons (PLAY ALL /
// REC / AUTO), matching the nav bar's drawn-icon look. Header-only so it can be
// PNG-verified standalone and reused by the editor's paint().

#include <juce_gui_basics/juce_gui_basics.h>
#include "DesignTokens.h"

namespace stemdeck
{

enum class ToolIcon { play, stop, rec, magic, keep };

inline void drawToolIcon (juce::Graphics& g, ToolIcon ic, juce::Rectangle<float> b, juce::Colour c)
{
    const float s = juce::jmin (b.getWidth(), b.getHeight());
    b = juce::Rectangle<float> (s, s).withCentre (b.getCentre());
    const float x = b.getX(), y = b.getY(), w = b.getWidth(), h = b.getHeight();
    g.setColour (c);
    switch (ic)
    {
        case ToolIcon::keep:   // an arrow down into a tray
        {
            juce::Path p;
            p.startNewSubPath (x + w * 0.50f, y + h * 0.14f); p.lineTo (x + w * 0.50f, y + h * 0.58f);
            p.startNewSubPath (x + w * 0.30f, y + h * 0.40f); p.lineTo (x + w * 0.50f, y + h * 0.60f); p.lineTo (x + w * 0.70f, y + h * 0.40f);
            p.startNewSubPath (x + w * 0.16f, y + h * 0.60f); p.lineTo (x + w * 0.16f, y + h * 0.84f);
            p.lineTo (x + w * 0.84f, y + h * 0.84f); p.lineTo (x + w * 0.84f, y + h * 0.60f);
            g.strokePath (p, juce::PathStrokeType (juce::jmax (1.4f, s * 0.11f), juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
            break;
        }
        case ToolIcon::play:
        {
            juce::Path p; p.addTriangle (x + w * 0.16f, y + h * 0.08f,
                                         x + w * 0.16f, y + h * 0.92f,
                                         x + w * 0.90f, y + h * 0.50f);
            g.fillPath (p);
            break;
        }
        case ToolIcon::stop:
            g.fillRoundedRectangle (b.reduced (w * 0.16f), 2.0f);
            break;
        case ToolIcon::rec:
            g.fillEllipse (b.reduced (w * 0.18f));
            break;
        case ToolIcon::magic:   // AUTO — a four-point sparkle
        {
            juce::Path p;
            const float cx = b.getCentreX(), cy = b.getCentreY(), r1 = w * 0.42f, r2 = w * 0.14f;
            for (int i = 0; i < 8; ++i)
            {
                const float a = juce::MathConstants<float>::pi * i / 4.0f;
                const float r = (i % 2 == 0) ? r1 : r2;
                const float px = cx + std::cos (a) * r, py = cy + std::sin (a) * r;
                if (i == 0) p.startNewSubPath (px, py); else p.lineTo (px, py);
            }
            p.closeSubPath(); g.fillPath (p);
            break;
        }
    }
}

// Calm transport: solid primary, neutral record with a red glyph, and a clear
// stop-recording state. Colour never competes with the musical content.
inline void drawToolButton (juce::Graphics& g, juce::Rectangle<float> r, ToolIcon ic,
                            const juce::String& label, juce::Colour accent, bool active,
                            bool hover = false, bool down = false)
{
    const float radius = tokens::radiusControl;
    const bool transport = ic == ToolIcon::play || ic == ToolIcon::stop;
    const bool recording = ic == ToolIcon::rec && active;
    const bool record = ic == ToolIcon::rec;   // the one red control: always solid, always findable
    const bool solid = transport || active || record;
    if (transport) accent = tokens::c (tokens::selected);
    auto face = solid ? accent : tokens::c (hover ? tokens::bgControlHover : tokens::bgControl);
    if (record) face = tokens::c (tokens::recordFill);
    if (record && hover) face = face.darker (0.08f);
    if (down) face = face.darker (0.15f);
    g.setColour (face);
    g.fillRoundedRectangle (r, radius);
    g.setColour (tokens::c (tokens::fgPrimary).withAlpha (hover ? 0.16f : 0.06f));
    g.drawRoundedRectangle (r.reduced (0.5f), radius, 0.5f);

    const auto fg = solid ? tokens::c (tokens::bgApp) : accent;
    const auto font = tokens::ui (13.0f, true);
    const float labelWidth = juce::GlyphArrangement::getStringWidth (font, label);
    if (r.getWidth() < labelWidth)   // no room for words: the icon alone (the name and tooltip still say it)
    {
        drawToolIcon (g, ic, r.withSizeKeepingCentre (16.0f, 16.0f), fg);
        return;
    }
    auto content = r.withSizeKeepingCentre (juce::jmin (r.getWidth() - 18.0f, labelWidth + 21.0f), r.getHeight());
    auto iconArea = content.removeFromLeft (12.0f).withSizeKeepingCentre (12.0f, 12.0f);
    drawToolIcon (g, recording ? ToolIcon::stop : ic, iconArea, fg);

    content.removeFromLeft (5.0f);
    g.setColour (solid ? tokens::c (tokens::bgApp) : tokens::c (tokens::fgPrimary));
    g.setFont (font);
    g.drawFittedText (label, content.toNearestInt(), juce::Justification::centredLeft, 1);
}

// A self-painting pill button matching the nav-bar look. Set the icon/label/accent
// once; supply `isActive` to drive the brightened state (e.g. recording / playing).
class ToolButton : public juce::Button
{
public:
    ToolButton (ToolIcon icon, juce::String label, juce::Colour accent)
        : juce::Button (label), ic (icon), text (std::move (label)), col (accent) {}

    void setIcon (ToolIcon icon)          { if (ic != icon) { ic = icon; repaint(); } }
    void setLabel (const juce::String& l) { if (text != l) { text = l; setName (l); repaint(); } }
    void setAccent (juce::Colour c)       { if (col != c) { col = c; repaint(); } }

    std::function<bool()> isActive;   // optional: true => brightened/active pill

    void paintButton (juce::Graphics& g, bool over, bool down) override
    {
        const bool active = isActive && isActive();
        drawToolButton (g, getLocalBounds().toFloat(), ic, text, col, active, over, down);
        if (hasKeyboardFocus (true))
        {
            g.setColour (tokens::c (tokens::fgPrimary));
            g.drawRoundedRectangle (getLocalBounds().toFloat().reduced (2.5f), tokens::radiusControl, 2.0f);
        }
    }

private:
    ToolIcon ic;
    juce::String text;
    juce::Colour col;
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (ToolButton)
};

// LookAndFeel that renders a play/pause ICON (not a text toggle) for a deck's play
// ToggleButton. Triangle when stopped, two bars when playing; accent pill while on.
class PlayIconLookAndFeel : public juce::LookAndFeel_V4
{
public:
    juce::Colour accent { tokens::c (tokens::deckA) };
    void drawToggleButton (juce::Graphics& g, juce::ToggleButton& b, bool over, bool down) override
    {
        auto r = b.getLocalBounds().toFloat().reduced (1.0f);
        const bool playing = b.getToggleState();
        g.setColour (playing ? accent.withAlpha (down ? 0.75f : 0.85f)
                             : tokens::c (over ? tokens::bgControlHover : tokens::bgControl));
        g.fillRoundedRectangle (r, 5.0f);
        g.setColour (playing ? accent.darker (0.2f) : tokens::c (tokens::borderFaint));
        g.drawRoundedRectangle (r.reduced (0.5f), 5.0f, 1.2f);
        const float s = juce::jmin (r.getWidth(), r.getHeight()) * 0.46f;
        auto ic = juce::Rectangle<float> (s, s).withCentre (r.getCentre());
        drawToolIcon (g, playing ? ToolIcon::stop : ToolIcon::play, ic,
                      playing ? tokens::c (tokens::bgApp) : tokens::c (tokens::fgPrimary));
    }
};

} // namespace stemdeck
