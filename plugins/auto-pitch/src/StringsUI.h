#pragma once

// =============================================================================
//  Strings — the Auto Pitch / POLY editor look.
//
//  Every control is a string between two pegs. A slider is that string pulled up
//  at its bead; anything on or chosen is the string ringing; anything that is not
//  available goes slack and quiet. There are no boxes and nothing animates: the
//  ringing strings are still drawings.
//
//  Local to this editor on purpose: every other Sattari plugin keeps the shared
//  SattariLookAndFeel exactly as it is. This class only overrides how the stock
//  JUCE controls are drawn, so no control behaviour lives here.
// =============================================================================

#include <JuceHeader.h>
#include <SattariAutoPitchFonts.h>
#include <sattari_audio_core/SattariBranding.h>
#include <sattari_audio_core/SattariLookAndFeel.h>

namespace strings
{
#if SATTARI_AUTOPITCH_POLY_VARIANT
inline const juce::Colour body   { 0xff21173f };   // the window
inline const juce::Colour plot   { 0xff2a1e4f };   // note lanes and maps
inline const juce::Colour raised { 0xff32255c };   // menus, tooltips, open text boxes
inline const juce::Colour faint  { 0xff5a4a8c };   // slack strings
inline const juce::Colour line   { 0xff8c7cc0 };   // strings at rest: 3:1 or better on every surface
inline const juce::Colour quiet  { 0xffc4b8ea };
inline const juce::Colour text   { 0xfff6f2ff };
inline const juce::Colour accent { 0xffb8a1ff };
#else
inline const juce::Colour body   { 0xff0a2a25 };
inline const juce::Colour plot   { 0xff0e342e };
inline const juce::Colour raised { 0xff133f38 };
inline const juce::Colour faint  { 0xff35695f };
inline const juce::Colour line   { 0xff5b9487 };
inline const juce::Colour quiet  { 0xffa9ccc2 };
inline const juce::Colour text   { 0xfff0f8f3 };
inline const juce::Colour accent { 0xff74f2cb };
#endif
inline const juce::Colour bead   { 0xffffe2ae };   // the thing you hold; also keyboard focus

// --- Type ------------------------------------------------------------------------
//  Jost, embedded. Sizes are in pixels per em, as in the design, not JUCE's
//  ascent-plus-descent height (Jost's is 1.445 em).
enum class Weight { light, book, medium };

struct Faces
{
    static juce::Typeface::Ptr load (const void* data, int size)
    {
        return juce::Typeface::createSystemTypefaceFor (data, (size_t) size);
    }
    juce::Typeface::Ptr light  = load (SattariAutoPitchFonts::Jost300Light_ttf,  SattariAutoPitchFonts::Jost300Light_ttfSize);
    juce::Typeface::Ptr book   = load (SattariAutoPitchFonts::Jost400Book_ttf,   SattariAutoPitchFonts::Jost400Book_ttfSize);
    juce::Typeface::Ptr medium = load (SattariAutoPitchFonts::Jost500Medium_ttf, SattariAutoPitchFonts::Jost500Medium_ttfSize);
};

inline juce::Font font (float pixels, Weight weight = Weight::book)
{
    const juce::SharedResourcePointer<Faces> faces;      // the look-and-feel keeps it loaded
    const auto& face = weight == Weight::light ? faces->light : weight == Weight::medium ? faces->medium : faces->book;
    return juce::Font (juce::FontOptions (face).withPointHeight (pixels));
}
inline juce::Font digits (float pixels, Weight weight = Weight::medium)      // equal-width figures, so live numbers do not jitter
{
    auto f = font (pixels, weight);
    f.setFeatureSetting ({ "tnum", juce::FontFeatureSetting::featureEnabled });
    return f;
}
inline juce::Font caps (float pixels) { return font (pixels, Weight::medium).withExtraKerningFactor (0.12f); }

// --- Component properties read by the look-and-feel --------------------------------
inline const juce::Identifier roleId { "stringsRole" };           // "tab", "dial", "fine", "mini"
inline const juce::Identifier overlapOkId { "overlapOk" };        // laid over a neighbour on purpose
inline const juce::Identifier valueHiddenId { "valueHidden" };     // the number is shown in words instead
inline const juce::Identifier previewFocusId { "previewFocus" };   // draw as focused; only the state sheet sets it
inline constexpr int captionStrip = 18, valueWidth = 62;          // a "fine" slider: name and number above the string

// --- Strings ------------------------------------------------------------------------
inline float crisp (float y) { return std::floor (y) + 0.5f; }    // centre of a 1x pixel row

inline void peg (juce::Graphics& g, float x, float y, juce::Colour c, float r = 2.4f)
{
    g.setColour (c);
    g.fillEllipse (x - r, y - r, 2.0f * r, 2.0f * r);
}

inline void rule (juce::Graphics& g, float x0, float x1, float y, juce::Colour c, float w = 1.2f)
{
    g.setColour (c);
    g.fillRect (juce::Rectangle<float> (x0, crisp (y) - 0.5f * w, x1 - x0, w));
}

inline void dotted (juce::Graphics& g, float x0, float x1, float y, juce::Colour c)
{
    g.setColour (c);
    juce::RectangleList<float> dots;
    for (float x = x0 + 5.0f; x < x1 - 4.0f; x += 6.0f) dots.addWithoutMerging ({ x, crisp (y) - 0.5f, 2.0f, 1.0f });
    g.fillRectList (dots);
}

// A standing wave: `loops` half-waves between the pegs.
inline void wave (juce::Graphics& g, float x0, float x1, float y, float amp, int loops, juce::Colour c, float w = 1.3f)
{
    const float step = (x1 - x0) / (float) loops;
    const auto strand = [&] (float scale)
    {
        juce::Path p;
        p.startNewSubPath (x0, y);
        for (int i = 0; i < loops; ++i)
        {
            const float a = amp * scale * (i % 2 == 0 ? -1.0f : 1.0f) * 4.0f / 3.0f, x = x0 + step * (float) i;
            p.cubicTo (x + 0.42f * step, y + a, x + 0.58f * step, y + a, x + step, y);
        }
        return p;
    };
    g.setColour (c);
    g.strokePath (strand (1.0f), juce::PathStrokeType (w));
    g.setColour (c.withMultipliedAlpha (0.85f));
    g.strokePath (strand (-1.0f), juce::PathStrokeType (w));
    g.setColour (c.withMultipliedAlpha (0.5f));
    g.strokePath (strand (0.4f), juce::PathStrokeType (1.0f));
    g.strokePath (strand (-0.4f), juce::PathStrokeType (1.0f));
}

struct Touch { bool on = false, enabled = true, over = false, down = false; };

// Every kind of control has its own cue, so it is clear what a click does:
//   a line between two dots with a bead on it   drag it (only sliders have dots, and only theirs bend)
//   a filled plate                              press it; its string rings while it is on
//   a hollow box with a chevron                 opens a menu
//   a capsule with a string inside              switches; the string rings while it is on
//   a plain line                                only divides
inline void ring (juce::Graphics& g, float x0, float x1, float y, bool enabled, float amp = 2.6f, int loops = 0)
{
    wave (g, x0, x1, crisp (y), amp, loops > 0 ? loops : juce::jmax (2, juce::roundToInt ((x1 - x0) / 26.0f)), enabled ? accent : quiet);
}

inline void plate (juce::Graphics& g, juce::Rectangle<float> r, Touch t, juce::Colour rest = raised)
{
    if (t.enabled)
    {
        g.setColour (t.down ? rest.interpolatedWith (text, 0.24f) : t.over ? rest.interpolatedWith (text, 0.11f) : rest);
        g.fillRoundedRectangle (r, 3.0f);
    }
    else
    {
        g.setColour (faint);
        g.drawRoundedRectangle (r.reduced (0.5f), 3.0f, 1.0f);
    }
}

inline void menuBox (juce::Graphics& g, juce::Rectangle<float> r, Touch t)
{
    if (t.enabled && (t.over || t.down)) { g.setColour (t.down ? raised.interpolatedWith (text, 0.11f) : raised); g.fillRoundedRectangle (r, 3.0f); }
    g.setColour (! t.enabled ? faint : t.over || t.down ? text : line);
    g.drawRoundedRectangle (r.reduced (0.6f), 3.0f, 1.2f);
}

inline void chevron (juce::Graphics& g, float cx, float cy, juce::Colour c)
{
    juce::Path p;
    p.startNewSubPath (cx - 4.5f, cy - 2.0f);
    p.lineTo (cx, cy + 2.5f);
    p.lineTo (cx + 4.5f, cy - 2.0f);
    g.setColour (c);
    g.strokePath (p, juce::PathStrokeType (1.5f));
}

// A note on a lane: two strings held between two bars. The height is the same from
// end to end, because nothing here measures loudness or shape over time.
inline juce::Path span (juce::Rectangle<float> r)
{
    juce::Path p;
    p.addRoundedRectangle (r, juce::jmin (2.5f, 0.5f * r.getWidth(), 0.5f * r.getHeight()));
    return p;
}

inline void spanBars (juce::Graphics& g, juce::Rectangle<float> r, juce::Colour c, float w = 3.0f)
{
    g.setColour (c);
    const float bar = juce::jmin (w, r.getWidth() * 0.5f);
    for (const float x : { r.getX() - 0.7f, r.getRight() + 0.7f - bar })
        g.fillRoundedRectangle (x, r.getY() - 0.7f, bar, r.getHeight() + 1.4f, juce::jmin (1.5f, bar * 0.5f));
}

inline void drawSpan (juce::Graphics& g, juce::Rectangle<float> r, juce::Colour c, juce::Colour fill, bool selected)
{
    r = r.reduced (0.0f, 1.0f);
    const auto shape = span (r);
    g.setColour (fill);
    g.fillPath (shape);
    if (selected) { g.setColour (c.withMultipliedAlpha (0.30f)); g.fillPath (shape); }
    g.setColour (c);
    g.strokePath (shape, juce::PathStrokeType (selected ? 2.2f : 1.4f));
    spanBars (g, r, selected ? bead : c, selected ? 4.0f : 3.0f);
}

// -----------------------------------------------------------------------------
//  A drawing kept as an image at the display's own resolution, and redrawn only
//  when `key`, the size or the display scale changes.
// -----------------------------------------------------------------------------
class Layer
{
public:
    // `changed`, if given, is the only part that differs from the last picture of this size.
    template <typename Draw>
    void paint (juce::Graphics& g, juce::Rectangle<int> area, const juce::String& newKey, Draw&& draw, juce::Rectangle<float> changed = {})
    {
        if (area.isEmpty()) return;
        const float s = juce::jlimit (1.0f, 4.0f, g.getInternalContext().getPhysicalPixelScaleFactor());
        const int w = juce::roundToInt (std::ceil ((float) area.getWidth() * s)), h = juce::roundToInt (std::ceil ((float) area.getHeight() * s));
        const bool sameSize = ! image.isNull() && juce::approximatelyEqual (s, scale) && image.getWidth() == w && image.getHeight() == h;
        if (newKey != key || ! sameSize)
        {
            auto part = juce::Rectangle<int> (w, h);
            if (! sameSize) image = juce::Image (juce::Image::ARGB, w, h, true);
            else
            {
                if (! changed.isEmpty()) part = part.getIntersection ((changed * s).getSmallestIntegerContainer());
                image.clear (part);
            }
            juce::Graphics into (image);
            into.reduceClipRegion (part);
            into.addTransform (juce::AffineTransform::scale (s));
            draw (into);
            key = newKey; scale = s;
            ++drawn;
        }
        g.setOpacity (1.0f);
        g.drawImageTransformed (image, juce::AffineTransform::scale (1.0f / s).translated ((float) area.getX(), (float) area.getY()));
    }
    int timesDrawn() const noexcept { return drawn; }

private:
    juce::Image image;
    juce::String key;
    float scale = 0.0f;
    int drawn = 0;
};

// -----------------------------------------------------------------------------
//  The Amount dial: two rings joined by a weave that lights up with the value.
// -----------------------------------------------------------------------------
struct DialShape
{
    explicit DialShape (float side) : outer (side * 0.5f - 10.0f), inner (outer * 0.69f) {}
    float outer, inner;
    static constexpr int steps = 96, twist = 10;       // a line joins step q outside to q +/- 10 inside
    static int litSteps (float proportion) { return (int) std::floor (proportion * (float) steps + 0.001f); }
};

class Weave
{
public:
    void paint (juce::Graphics& g, juce::Rectangle<int> area, float proportion, float start, float end, juce::Colour lit)
    {
        if (area.isEmpty()) return;
        const int upTo = DialShape::litSteps (proportion);
        const DialShape d ((float) juce::jmin (area.getWidth(), area.getHeight()));
        const juce::Point<float> c ((float) area.getWidth() * 0.5f, (float) area.getHeight() * 0.5f);
        const auto at = [&] (float r, int step)
        {
            const float a = start + (end - start) * (float) step / (float) DialShape::steps;
            return juce::Point<float> (c.x + r * std::sin (a), c.y - r * std::cos (a));
        };
        const auto eachLine = [&] (auto&& use)
        {
            for (int q = 0; q <= DialShape::steps; ++q)
                for (const int e : { q + DialShape::twist, q - DialShape::twist })
                    if (e >= 0 && e <= DialShape::steps) use (juce::jmax (q, e), juce::Line<float> (at (d.outer, q), at (d.inner, e)));
        };
        const auto room = [] (const juce::Line<float>& l) { return juce::Rectangle<float> (l.getStart(), l.getEnd()).expanded (2.0f); };

        // A step lights or dims two lines, so a drag redraws only the patch they cross.
        juce::Rectangle<float> changed;
        if (lit == lastLit && upTo != lastUpTo)
            eachLine ([&] (int step, const juce::Line<float>& l)
            {
                if (step > juce::jmin (upTo, lastUpTo) && step <= juce::jmax (upTo, lastUpTo))
                    changed = changed.isEmpty() ? room (l) : changed.getUnion (room (l));
            });
        // Nothing crosses at the first few steps: an empty patch there is still a full match.
        const bool sameLines = lit == lastLit && changed.isEmpty() && lastUpTo >= 0;
        if (! sameLines) shown = upTo;
        lastUpTo = upTo;
        lastLit = lit;
        layer.paint (g, area, juce::String (shown) + lit.toString(), [&] (juce::Graphics& ig)
        {
            const auto clip = ig.getClipBounds().toFloat();
            juce::Path bright, dim;
            eachLine ([&] (int step, const juce::Line<float>& l)
            {
                if (! clip.intersects (room (l))) return;
                auto& p = step <= upTo ? bright : dim;
                p.startNewSubPath (l.getStart());
                p.lineTo (l.getEnd());
            });
            ig.setColour (faint);
            ig.strokePath (dim, juce::PathStrokeType (1.0f));
            for (const float r : { d.outer, d.inner })
            {
                juce::Path ring;
                ring.addCentredArc (c.x, c.y, r, r, 0.0f, start, end, true);
                ig.setColour (line);
                ig.strokePath (ring, juce::PathStrokeType (1.4f));
            }
            ig.setColour (lit);
            ig.strokePath (bright, juce::PathStrokeType (1.15f));
        }, changed);
    }
    int timesDrawn() const noexcept { return layer.timesDrawn(); }

private:
    Layer layer;
    int lastUpTo = -1, shown = -1;
    juce::Colour lastLit;
};

// -----------------------------------------------------------------------------
//  A juce::Slider that can be reached and driven from the keyboard, opens its
//  value for typing with Return or a click on the number, and (for round
//  controls) only reacts inside its circle so ring buttons stay clickable.
// -----------------------------------------------------------------------------
class Slider final : public juce::Slider
{
public:
    Slider()
    {
        setWantsKeyboardFocus (true);
        // Tab reaches it; a mouse drag must not take the host's key commands.
        setMouseClickGrabsKeyboardFocus (false);
    }

    bool hitTest (int x, int y) override
    {
        const auto role = getProperties()[roleId].toString();
        if (role == "fine")     // the caption strip is a name, not part of the track
            return juce::Slider::hitTest (x, y) && (y >= captionStrip || x >= getWidth() - valueWidth - 2);
        if (! isRotary() || role != "dial") return juce::Slider::hitTest (x, y);
        const auto centre = getLocalBounds().toFloat().getCentre();
        return centre.getDistanceFrom ({ (float) x, (float) y }) <= 0.5f * (float) juce::jmin (getWidth(), getHeight());
    }

    void mouseUp (const juce::MouseEvent& e) override
    {
        juce::Slider::mouseUp (e);
        if (isEnabled() && isRotary() && ! e.mouseWasDraggedSinceMouseDown() && ! e.mods.isPopupMenu()
            && e.getNumberOfClicks() == 1 && valueArea().contains (e.getPosition()))
            showTextBox();
    }

    bool keyPressed (const juce::KeyPress& key) override
    {
        if (key == juce::KeyPress::returnKey && isEnabled()) { showTextBox(); return true; }
        return juce::Slider::keyPressed (key);
    }

    void focusGained (FocusChangeType type) override { juce::Slider::focusGained (type); repaint(); }
    void focusLost   (FocusChangeType type) override { juce::Slider::focusLost (type);   repaint(); }

private:
    juce::Rectangle<int> valueArea()
    {
        return getLookAndFeel().getSliderLayout (*this).textBoxBounds;
    }
};

// -----------------------------------------------------------------------------
class LookAndFeel final : public sattari::ui::SattariLookAndFeel
{
public:
    LookAndFeel() : SattariLookAndFeel (strings::accent.getARGB())
    {
        const auto clear = juce::Colours::transparentBlack;
        setColour (juce::ResizableWindow::backgroundColourId, body);
        setColour (juce::Slider::textBoxTextColourId, text);
        setColour (juce::Slider::textBoxBackgroundColourId, clear);
        setColour (juce::Slider::textBoxOutlineColourId, clear);
        setColour (juce::Slider::textBoxHighlightColourId, strings::accent.withAlpha (0.35f));
        setColour (juce::Label::textColourId, text);
        setColour (juce::Label::textWhenEditingColourId, text);
        setColour (juce::Label::backgroundWhenEditingColourId, raised);
        setColour (juce::ComboBox::textColourId, text);
        setColour (juce::ComboBox::arrowColourId, quiet);
        setColour (juce::TextEditor::textColourId, text);
        setColour (juce::TextEditor::backgroundColourId, raised);
        setColour (juce::TextEditor::highlightColourId, strings::accent.withAlpha (0.35f));
        setColour (juce::TextEditor::highlightedTextColourId, text);
        setColour (juce::CaretComponent::caretColourId, bead);
        setColour (juce::PopupMenu::backgroundColourId, raised);
        setColour (juce::PopupMenu::textColourId, text);
        setColour (juce::PopupMenu::highlightedBackgroundColourId, strings::accent.withAlpha (0.18f));
        setColour (juce::PopupMenu::highlightedTextColourId, text);
        setColour (juce::AlertWindow::backgroundColourId, raised);
        setColour (juce::AlertWindow::textColourId, text);
        setColour (juce::AlertWindow::outlineColourId, line);
    }

    const Weave& dialWeave() const noexcept { return weave; }

    // --- Sliders ---------------------------------------------------------------
    juce::Slider::SliderLayout getSliderLayout (juce::Slider& s) override
    {
        const auto role = s.getProperties()[roleId].toString();
        const auto r = s.getLocalBounds();
        if (role == "dial")
        {
            const int side = juce::jmin (r.getWidth(), r.getHeight());
            return { r.withSizeKeepingCentre (side, side),
                     r.withSizeKeepingCentre (side * 62 / 100, side * 36 / 100) };
        }
        if (role == "mini")
        {
            const int side = juce::jmin (r.getWidth(), r.getHeight());
            return { r.withSizeKeepingCentre (side, side),
                     r.withSizeKeepingCentre (juce::jmax (20, side * 72 / 100), 18) };
        }
        if (role == "fine")
        {
            // Caption strip on top (a separate label sits on its left), value at
            // its right end, string underneath.
            auto area = r;
            auto top = area.removeFromTop (captionStrip);
            return { area.reduced (travelEnd, 1), top.removeFromRight (valueWidth) };
        }
        auto layout = SattariLookAndFeel::getSliderLayout (s);
        // Keep the peg beyond the end of the travel clear of the number.
        if (s.isHorizontal() && s.getTextBoxPosition() == juce::Slider::TextBoxRight) layout.sliderBounds.removeFromRight (6);
        if (s.isVertical() && s.getTextBoxPosition() == juce::Slider::TextBoxBelow)   layout.sliderBounds.removeFromBottom (6);
        return layout;
    }

    // The bead travels from one end dot to the other: at 0 it sits on the first dot.
    // The string is inset by this much so the whole bead still shows there.
    static constexpr int travelEnd = 8, travelEndVertical = 11;
    int getSliderThumbRadius (juce::Slider& s) override { return s.isVertical() ? travelEndVertical : s.isHorizontal() ? travelEnd : 6; }

    juce::Label* createSliderTextBox (juce::Slider& s) override
    {
        auto* label = SattariLookAndFeel::createSliderTextBox (s);
        const auto role = s.getProperties()[roleId].toString();
        const bool dial = role == "dial";
        // Over the string a number ends where the string ends; beside it, it stays close
        // to its own string so it is not read as the next control's.
        label->setJustificationType (role == "fine" ? juce::Justification::centredRight
                                     : s.isHorizontal() ? juce::Justification::centredLeft : juce::Justification::centred);
        label->setColour (juce::Label::textColourId, text);
        label->setColour (juce::Label::backgroundColourId, juce::Colours::transparentBlack);
        label->setColour (juce::Label::outlineColourId, juce::Colours::transparentBlack);
        label->setColour (juce::TextEditor::textColourId, text);
        label->setColour (juce::TextEditor::backgroundColourId, dial ? juce::Colours::transparentBlack : raised);
        label->setColour (juce::TextEditor::outlineColourId, line);
        label->setBorderSize ({ 0, 0, 0, 0 });
        // Round controls show the number in the middle of the drag surface: the
        // drag passes through it, and strings::Slider opens it on a plain click.
        if (s.isRotary()) label->setInterceptsMouseClicks (false, true);
        return label;
    }

    void drawRotarySlider (juce::Graphics& g, int x, int y, int w, int h, float pos,
                           float startAngle, float endAngle, juce::Slider& s) override
    {
        const bool hero = s.getProperties()[roleId].toString() == "dial";
        const auto bounds = juce::Rectangle<int> (x, y, w, h);
        const float side = (float) juce::jmin (w, h);
        const auto centre = bounds.toFloat().getCentre();
        if (hero) { startAngle = -0.8f * juce::MathConstants<float>::pi; endAngle = -startAngle; }
        const float angle = startAngle + pos * (endAngle - startAngle);
        const auto lit = s.isEnabled() ? strings::accent : quiet;
        const auto held = s.isEnabled() ? bead : quiet;
        const bool hot = s.isEnabled() && s.isMouseOverOrDragging();
        const auto at = [&] (float r, float a) { return juce::Point<float> (centre.x + r * std::sin (a), centre.y - r * std::cos (a)); };
        const auto arc = [&] (float r, float a0, float a1, juce::Colour c, float width)
        {
            juce::Path p;
            p.addCentredArc (centre.x, centre.y, r, r, 0.0f, a0, a1, true);
            g.setColour (c);
            g.strokePath (p, juce::PathStrokeType (width));
        };

        if (hero)
        {
            const DialShape d (side);
            weave.paint (g, bounds, s.isEnabled() ? pos : 0.0f, startAngle, endAngle, strings::accent);     // off: nothing is lit
            for (const float r : { d.outer, d.inner })
            {
                if (s.isEnabled() && pos > 0.001f) arc (r, startAngle, angle, lit, 2.0f);
                for (const float a : { startAngle, endAngle }) { const auto p = at (r, a); peg (g, p.x, p.y, quiet, 3.0f); }
            }
            const auto tip = at (d.outer + 2.0f, angle), root = at (d.inner - 4.0f, angle);
            g.setColour (held);
            g.drawLine ({ root, tip }, hot ? 4.0f : 3.2f);
            peg (g, root.x, root.y, held, 4.2f);
            peg (g, tip.x, tip.y, held, hot ? 8.0f : 7.0f);
            if (focused (s)) arc (d.inner - 11.0f, 0.0f, juce::MathConstants<float>::twoPi, bead, 1.6f);
            return;
        }

        const float radius = side * 0.5f - 7.5f;
        const double lo = s.getMinimum(), hi = s.getMaximum();
        // Bipolar controls grow from their centre, the rest from the left peg.
        const float origin = lo < 0.0 && hi > 0.0
            ? startAngle + (float) s.valueToProportionOfLength (0.0) * (endAngle - startAngle) : startAngle;
        arc (radius, startAngle, endAngle, hot ? text : line, 1.4f);
        if (std::abs (angle - origin) > 0.01f) arc (radius, juce::jmin (origin, angle), juce::jmax (origin, angle), lit, 2.2f);
        for (const float a : { startAngle, endAngle }) { const auto p = at (radius, a); peg (g, p.x, p.y, quiet, 2.2f); }
        const auto tip = at (radius, angle);
        peg (g, tip.x, tip.y, held, hot ? 5.4f : 4.8f);
        if (focused (s)) arc (side * 0.5f - 1.0f, 0.0f, juce::MathConstants<float>::twoPi, bead, 1.5f);
    }

    static bool focused (const juce::Component& c) { return c.hasKeyboardFocus (true) || c.getProperties().contains (previewFocusId); }

    // How far the bead pulls its string off the straight line between the dots: nothing
    // at the dots, and never more than the bead's own radius, so it always sits on the line.
    static constexpr float mostPull = 5.0f;
    static float pull (float distance) { return mostPull * juce::jlimit (0.0f, 1.0f, distance / 30.0f); }

    void drawLinearSlider (juce::Graphics& g, int x, int y, int w, int h, float pos, float, float,
                           juce::Slider::SliderStyle style, juce::Slider& s) override
    {
        const bool vertical = style == juce::Slider::LinearVertical;
        const bool on = s.isEnabled(), hot = on && s.isMouseOverOrDragging();
        const auto area = juce::Rectangle<int> (x, y, w, h).toFloat();
        const auto held = on ? bead : quiet;
        const float radius = (vertical ? 7.5f : 5.6f) + (hot ? 0.8f : 0.0f);

        const double lo = s.getMinimum(), hi = s.getMaximum();
        const bool bipolar = lo < 0.0 && std::abs (lo + hi) < 1.0e-6;   // a symmetric range has a centre
        // a: the peg at the minimum, b: the peg at the maximum.
        juce::Point<float> a, b, at;
        if (vertical)
        {
            const float rest = crisp (area.getCentreX());
            a = { rest, area.getBottom() }; b = { rest, area.getY() };
            at = { rest + pull (juce::jmin (a.y - pos, pos - b.y)), pos };
        }
        else
        {
            const float rest = crisp (juce::jmin (area.getBottom() - 5.0f, area.getCentreY() + 6.0f));
            a = { area.getX(), rest }; b = { area.getRight(), rest };
            at = { pos, rest - pull (juce::jmin (pos - a.x, b.x - pos)) };
        }
        if (bipolar && ! vertical)
        {
            const float zero = (float) s.getPositionOfValue (0.0);
            g.setColour (quiet);
            g.fillRect (juce::Rectangle<float> (crisp (zero) - 0.6f, a.y - 1.0f, 1.2f, 6.0f));
        }
        const auto segment = [&] (juce::Point<float> from, bool value)
        {
            juce::Path p;
            p.startNewSubPath (from);
            p.lineTo (at);
            g.setColour (value ? (on ? strings::accent : quiet) : hot ? text : line);
            g.strokePath (p, juce::PathStrokeType (value ? 2.0f : 1.4f));
        };
        // A symmetric range has no filled side: the bead's place against the tick says it.
        segment (b, false);
        segment (a, ! bipolar && s.valueToProportionOfLength (s.getValue()) > 0.0005);
        peg (g, a.x, a.y, quiet, vertical ? 3.0f : 2.4f);
        peg (g, b.x, b.y, quiet, vertical ? 3.0f : 2.4f);
        peg (g, at.x, at.y, held, radius);
        if (focused (s))
        {
            const float halo = radius + 2.0f;
            g.setColour (text);
            g.drawEllipse (juce::Rectangle<float> (2.0f * halo, 2.0f * halo).withCentre (at), 1.5f);
        }
    }

    juce::Button* createSliderButton (juce::Slider& s, bool increment) override
    {
        auto* b = SattariLookAndFeel::createSliderButton (s, increment);
        b->setWantsKeyboardFocus (false);      // the slider itself takes the arrow keys
        return b;
    }

    // --- Buttons ------------------------------------------------------------------
    static constexpr float tabLine = 6.5f;     // the header line, measured up from a tab's bottom edge

    void drawButtonBackground (juce::Graphics& g, juce::Button& b, const juce::Colour&, bool over, bool down) override
    {
        const float w = (float) b.getWidth(), h = (float) b.getHeight();
        const Touch t { b.getToggleState(), b.isEnabled(), over, down };
        if (b.getProperties()[roleId].toString() == "tab")
        {
            if (t.on)                wave (g, 4.0f, w - 4.0f, h - tabLine, 4.5f, 2, strings::accent, 1.5f);
            else if (over || down)   rule (g, 4.0f, w - 4.0f, h - tabLine, text, down ? 2.6f : 1.8f);
            return;
        }
        plate (g, b.getLocalBounds().toFloat().reduced (1.0f), t);
        if (t.on) ring (g, 7.0f, w - 7.0f, h - 5.0f, t.enabled);
    }

    void drawButtonText (juce::Graphics& g, juce::TextButton& b, bool over, bool) override
    {
        const bool tab = b.getProperties()[roleId].toString() == "tab", on = b.getToggleState();
        g.setColour (! b.isEnabled() ? quiet : tab ? (on || over ? text : quiet) : on ? strings::accent : text);
        g.setFont (tab ? font (13.5f, on ? Weight::medium : Weight::book).withExtraKerningFactor (0.07f)
                       : font (14.0f, on ? Weight::medium : Weight::book));
        const auto area = tab ? b.getLocalBounds().removeFromTop (34) : b.getLocalBounds().withTrimmedBottom (on ? 9 : 0);
        g.drawFittedText (b.getButtonText(), area.reduced (2, 0), juce::Justification::centred, 1, 0.8f);
    }

    juce::Font getTextButtonFont (juce::TextButton& b, int) override
    {
        return b.getProperties()[roleId].toString() == "tab" ? font (13.5f, Weight::medium).withExtraKerningFactor (0.07f)
                                                             : font (14.0f, Weight::medium);
    }

    void drawToggleButton (juce::Graphics& g, juce::ToggleButton& b, bool over, bool down) override
    {
        const float y = crisp ((float) b.getHeight() * 0.5f);
        const Touch t { b.getToggleState(), b.isEnabled(), over, down };
        const auto slot = juce::Rectangle<float> (33.0f, 17.0f).withCentre ({ 18.0f, y });
        if (t.enabled)
        {
            g.setColour (down ? raised.interpolatedWith (text, 0.24f) : over ? raised.interpolatedWith (text, 0.11f) : raised);
            g.fillRoundedRectangle (slot, 8.5f);
        }
        g.setColour (! t.enabled ? faint : t.on ? strings::accent : over || down ? text : line);
        g.drawRoundedRectangle (slot.reduced (0.6f), 7.9f, 1.2f);
        if (t.on) ring (g, slot.getX() + 5.0f, slot.getRight() - 5.0f, y, t.enabled, 4.5f, 1);
        else      rule (g, slot.getX() + 7.0f, slot.getRight() - 7.0f, y, t.enabled ? line : faint, 1.2f);
        g.setColour (t.enabled ? text : quiet);
        g.setFont (font (14.5f));
        g.drawFittedText (b.getButtonText(), b.getLocalBounds().withTrimmedLeft (42), juce::Justification::centredLeft, 1, 0.75f);
    }

    // --- Menus --------------------------------------------------------------------
    void drawComboBox (juce::Graphics& g, int w, int h, bool down, int, int, int, int, juce::ComboBox& box) override
    {
        const bool over = box.isMouseOver (true);
        menuBox (g, juce::Rectangle<float> ((float) w, (float) h).reduced (1.0f), { false, box.isEnabled(), over, down });
        chevron (g, (float) w - 13.0f, (float) h * 0.5f, ! box.isEnabled() ? line : over ? text : quiet);
    }

    void positionComboBoxText (juce::ComboBox& box, juce::Label& label) override
    {
        label.setBounds (7, 0, juce::jmax (1, box.getWidth() - 30), box.getHeight());
        label.setBorderSize ({ 0, 2, 0, 0 });
        label.setFont (getComboBoxFont (box));
    }

    void drawComboBoxTextWhenNothingSelected (juce::Graphics& g, juce::ComboBox& box, juce::Label& label) override
    {
        g.setColour (quiet);
        g.setFont (label.getFont());
        g.drawFittedText (box.getTextWhenNothingSelected(), label.getBorderSize().subtractedFrom (label.getBounds()), label.getJustificationType(), 1, 0.8f);
    }

    juce::Font getComboBoxFont (juce::ComboBox&) override { return font (14.5f); }
    juce::Font getPopupMenuFont() override { return font (14.5f); }
    juce::Font getSliderPopupFont (juce::Slider&) override { return font (14.0f, Weight::medium); }

    void drawPopupMenuBackground (juce::Graphics& g, int w, int h) override
    {
        g.fillAll (raised);
        g.setColour (line);
        g.drawRect (0, 0, w, h);
    }

    void drawPopupMenuItem (juce::Graphics& g, const juce::Rectangle<int>& area, bool separator, bool active,
                            bool highlighted, bool ticked, bool sub, const juce::String& itemText,
                            const juce::String& shortcut, const juce::Drawable* icon, const juce::Colour* colour) override
    {
        const float y = (float) area.getCentreY();
        if (separator) { rule (g, (float) area.getX() + 9.0f, (float) area.getRight() - 9.0f, y, faint); return; }
        auto r = area.toFloat().reduced (1.0f, 0.0f);
        if (highlighted && active)
        {
            g.setColour (strings::accent.withAlpha (0.18f));
            g.fillRect (r);
            g.setColour (text);
            g.fillRect (r.withWidth (3.0f));
        }
        const auto ink = ! active ? quiet.withAlpha (0.6f) : colour != nullptr ? *colour : ticked ? strings::accent : text;
        r.removeFromLeft (9.0f);
        const auto gutter = r.removeFromLeft (24.0f);
        if (icon != nullptr) icon->drawWithin (g, gutter.reduced (3.0f), juce::RectanglePlacement::centred, active ? 1.0f : 0.5f);
        else if (ticked)     ring (g, gutter.getX() + 2.0f, gutter.getX() + 18.0f, y, active, 4.0f, 1);
        if (sub)
        {
            const float cx = r.removeFromRight (18.0f).getX() + 5.0f;
            juce::Path p;
            p.startNewSubPath (cx - 2.0f, y - 4.0f); p.lineTo (cx + 2.5f, y); p.lineTo (cx - 2.0f, y + 4.0f);
            g.setColour (active ? quiet : ink);
            g.strokePath (p, juce::PathStrokeType (1.5f));
        }
        g.setColour (ink);
        g.setFont (font (14.5f, ticked ? Weight::medium : Weight::book));
        g.drawFittedText (itemText, r.toNearestInt(), juce::Justification::centredLeft, 1, 0.8f);
        if (shortcut.isNotEmpty())
        {
            g.setColour (quiet);
            g.setFont (font (12.5f));
            g.drawText (shortcut, r.withTrimmedRight (6.0f), juce::Justification::centredRight, true);
        }
    }

    void getIdealPopupMenuItemSize (const juce::String& itemText, bool separator, int standardHeight, int& w, int& h) override
    {
        h = separator ? 12 : juce::jmax (27, standardHeight);
        w = separator ? 50 : juce::roundToInt (juce::GlyphArrangement::getStringWidth (font (14.5f, Weight::medium), itemText)) + 60;
    }

    // --- Tooltips and messages ------------------------------------------------------
    void drawTooltip (juce::Graphics& g, const juce::String& tip, int w, int h) override
    {
        g.fillAll (raised);
        g.setColour (line);
        g.drawRect (0, 0, w, h);
        g.setColour (text);
        tipLayout (tip).draw (g, juce::Rectangle<int> (w, h).toFloat().reduced (11.0f, 7.0f));
    }

    juce::Rectangle<int> getTooltipBounds (const juce::String& tip, juce::Point<int> pos, juce::Rectangle<int> parent) override
    {
        const auto layout = tipLayout (tip);
        const int w = (int) std::ceil (layout.getWidth()) + 24, h = (int) std::ceil (layout.getHeight()) + 15;
        return juce::Rectangle<int> (pos.x > parent.getCentreX() ? pos.x - w - 12 : pos.x + 18,
                                     pos.y > parent.getCentreY() ? pos.y - h - 6 : pos.y + 6, w, h).constrainedWithin (parent);
    }

    juce::AlertWindow* createAlertWindow (const juce::String& title, const juce::String& message, const juce::String& b1, const juce::String& b2,
                                          const juce::String& b3, juce::MessageBoxIconType type, int count, juce::Component* over) override
    {
        auto* window = SattariLookAndFeel::createAlertWindow (title, message, b1, b2, b3, type, count, over);
        window->setLookAndFeel (this);      // held weakly, so it may outlive this editor
        return window;
    }
    void drawAlertBox (juce::Graphics& g, juce::AlertWindow& alert, const juce::Rectangle<int>&, juce::TextLayout& layout) override
    {
        const auto r = alert.getLocalBounds();
        g.fillAll (raised);
        g.setColour (line);
        g.drawRect (r);
        ring (g, 28.0f, (float) r.getWidth() - 28.0f, 22.0f, true);
        g.setColour (text);
        layout.draw (g, r.reduced (28, 0).withTrimmedTop (38).withTrimmedBottom (getAlertWindowButtonHeight() + 14).toFloat());
    }
    int getAlertWindowButtonHeight() override { return 32; }
    juce::Font getAlertWindowTitleFont() override { return font (20.0f); }
    juce::Font getAlertWindowMessageFont() override { return font (14.5f); }
    juce::Font getAlertWindowFont() override { return font (14.5f); }

    void drawCornerResizer (juce::Graphics& g, int w, int h, bool over, bool dragging) override
    {
        g.setColour (over || dragging ? text : line);
        for (const float at : { 0.45f, 0.72f })
            g.drawLine ((float) w * at, (float) h - 2.0f, (float) w - 2.0f, (float) h * at, 1.3f);
    }

    // --- Text entry -------------------------------------------------------------------
    void fillTextEditorBackground (juce::Graphics& g, int, int, juce::TextEditor& editor) override
    {
        g.fillAll (editor.findColour (juce::TextEditor::backgroundColourId));
    }
    void drawTextEditorOutline (juce::Graphics& g, int w, int h, juce::TextEditor& editor) override
    {
        const bool open = editor.hasKeyboardFocus (true) && ! editor.isReadOnly();
        const float y = (float) h - 2.5f;
        rule (g, 3.0f, (float) w - 3.0f, y, open ? bead : line, 1.5f);
    }

    // --- Labels -------------------------------------------------------------------
    juce::Font getLabelFont (juce::Label& label) override
    {
        if (auto* s = dynamic_cast<juce::Slider*> (label.getParentComponent()))
        {
            const auto role = s->getProperties()[roleId].toString();
            if (role == "dial") return font (juce::jlimit (40.0f, 170.0f, (float) label.getHeight() * 0.68f), Weight::light).withExtraKerningFactor (-0.03f);
            return digits (role == "mini" ? 12.5f : 13.5f);
        }
        return label.getFont();
    }

    void drawLabel (juce::Graphics& g, juce::Label& label) override
    {
        if (dynamic_cast<juce::Slider*> (label.getParentComponent()) == nullptr)
        {
            if (label.getText().containsChar ('\n') && ! label.isBeingEdited())     // a list of facts, with room between lines
            {
                auto r = label.getLocalBounds();
                g.setColour (label.findColour (juce::Label::textColourId));
                g.setFont (getLabelFont (label));
                for (const auto& factLine : juce::StringArray::fromLines (label.getText()))
                    g.drawFittedText (factLine, r.removeFromTop (17), juce::Justification::centredLeft, 1, 0.8f);
                return;
            }
            SattariLookAndFeel::drawLabel (g, label);
            return;
        }
        if (label.isBeingEdited() || label.getParentComponent()->getProperties().contains (valueHiddenId)) return;
        g.setColour (label.isEnabled() ? text : quiet);
        g.setFont (getLabelFont (label));
        g.drawFittedText (label.getText(), label.getLocalBounds(), label.getJustificationType(), 1, 0.8f);
    }

    // --- Focus --------------------------------------------------------------------
    std::unique_ptr<juce::FocusOutline> createFocusOutlineForComponent (juce::Component&) override
    {
        struct Props final : juce::FocusOutline::OutlineWindowProperties
        {
            juce::Rectangle<int> getOutlineBounds (juce::Component& c) override { return c.getScreenBounds().expanded (3); }
            void drawOutline (juce::Graphics& g, int w, int h) override
            {
                g.setColour (bead);
                g.drawRoundedRectangle (juce::Rectangle<int> (w, h).toFloat().reduced (1.0f), 6.0f, 1.6f);
            }
        };
        return std::make_unique<juce::FocusOutline> (std::make_unique<Props>());
    }

private:
    static juce::TextLayout tipLayout (const juce::String& tip)
    {
        juce::AttributedString s;
        s.append (tip, font (14.0f), text);
        juce::TextLayout layout;
        layout.createLayout (s, 350.0f);
        return layout;
    }

    juce::SharedResourcePointer<Faces> faces;
    Weave weave;
};
} // namespace strings
