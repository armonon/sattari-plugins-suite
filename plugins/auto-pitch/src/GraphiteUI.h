#pragma once

// =============================================================================
//  Graphite Precision — the Auto Pitch / POLY editor look.
//
//  Local to this editor on purpose: every other Sattari plugin keeps the shared
//  SattariLookAndFeel exactly as it is. This class only overrides how the stock
//  JUCE controls are drawn, so no control behaviour lives here.
// =============================================================================

#include <JuceHeader.h>
#include <sattari_audio_core/SattariBranding.h>
#include <sattari_audio_core/SattariLookAndFeel.h>

namespace graphite
{
inline const juce::Colour background { 0xff0e0f12 };
inline const juce::Colour panel      { 0xff16181c };
inline const juce::Colour raised     { 0xff1f2228 };
inline const juce::Colour hairline   { 0xff2c3038 };
inline const juce::Colour edge       { 0xff5a6170 };   // control outlines: 3:1 on the panel
inline const juce::Colour text       { 0xffeceff4 };
inline const juce::Colour soft       { 0xffc4c9d3 };
inline const juce::Colour muted      { 0xff9aa2b1 };
inline const juce::Colour danger     { 0xffff7a7a };

inline juce::Font font (float height, bool bold = false)
{
    return sattari::brand::font (height, bold ? juce::Font::bold : juce::Font::plain);
}
inline juce::Font mono (float height)
{
    return juce::Font (juce::FontOptions (juce::Font::getDefaultMonospacedFontName(), height, juce::Font::plain));
}

// Component properties read by the look-and-feel.
inline const juce::Identifier roleId { "graphiteRole" };          // "tab", "dial", "fine", "mini"
inline const juce::Identifier overlapOkId { "overlapOk" };        // laid over a neighbour on purpose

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
            return juce::Slider::hitTest (x, y) && (y >= 18 || x >= getWidth() - 76);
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
    explicit LookAndFeel (juce::uint32 accentArgb) : SattariLookAndFeel (accentArgb)
    {
        setColour (juce::ResizableWindow::backgroundColourId, background);
        setColour (juce::Slider::textBoxTextColourId, text);
        setColour (juce::Slider::textBoxBackgroundColourId, juce::Colours::transparentBlack);
        setColour (juce::Slider::textBoxOutlineColourId, juce::Colours::transparentBlack);
        setColour (juce::Slider::textBoxHighlightColourId, getAccent().withAlpha (0.35f));
        setColour (juce::Label::textColourId, text);
        setColour (juce::Label::textWhenEditingColourId, text);
        setColour (juce::Label::backgroundWhenEditingColourId, raised);
        setColour (juce::ComboBox::textColourId, text);
        setColour (juce::ComboBox::arrowColourId, muted);
        setColour (juce::TextEditor::textColourId, text);
        setColour (juce::TextEditor::backgroundColourId, raised);
        setColour (juce::TextEditor::highlightColourId, getAccent().withAlpha (0.35f));
        setColour (juce::TextEditor::highlightedTextColourId, text);
        setColour (juce::CaretComponent::caretColourId, getAccent());
        setColour (juce::PopupMenu::backgroundColourId, raised);
        setColour (juce::PopupMenu::textColourId, text);
        setColour (juce::PopupMenu::highlightedBackgroundColourId, getAccent().withAlpha (0.18f));
        setColour (juce::PopupMenu::highlightedTextColourId, text);
    }

    static void paintCard (juce::Graphics& g, juce::Rectangle<float> r)
    {
        g.setColour (panel);
        g.fillRoundedRectangle (r, 8.0f);
        g.setColour (hairline);
        g.drawRoundedRectangle (r.reduced (0.5f), 8.0f, 1.0f);
    }

    // --- Sliders ---------------------------------------------------------------
    juce::Slider::SliderLayout getSliderLayout (juce::Slider& s) override
    {
        const auto role = s.getProperties()[roleId].toString();
        const auto r = s.getLocalBounds();
        if (role == "dial")
        {
            const int side = juce::jmin (r.getWidth(), r.getHeight());
            return { r.withSizeKeepingCentre (side, side),
                     r.withSizeKeepingCentre (side * 60 / 100, side * 24 / 100) };
        }
        if (role == "mini")
        {
            const int side = juce::jmin (r.getWidth(), r.getHeight());
            return { r.withSizeKeepingCentre (side, side),
                     r.withSizeKeepingCentre (juce::jmax (20, side * 74 / 100), 18) };
        }
        if (role == "fine")
        {
            // Caption strip on top (a separate label sits on its left), value at
            // its right end, track underneath.
            auto area = r;
            auto top = area.removeFromTop (18);
            return { area.reduced (getSliderThumbRadius (s), 1), top.removeFromRight (74) };
        }
        auto layout = SattariLookAndFeel::getSliderLayout (s);
        // Keep the drawn track (which overhangs these bounds) clear of the number.
        if (s.isHorizontal() && s.getTextBoxPosition() == juce::Slider::TextBoxRight)
            layout.sliderBounds.removeFromRight (getSliderThumbRadius (s));
        if (s.isVertical() && s.getTextBoxPosition() == juce::Slider::TextBoxBelow)
            layout.sliderBounds.removeFromBottom (getSliderThumbRadius (s));
        return layout;
    }

    int getSliderThumbRadius (juce::Slider&) override { return 6; }

    juce::Label* createSliderTextBox (juce::Slider& s) override
    {
        auto* label = SattariLookAndFeel::createSliderTextBox (s);
        label->setJustificationType (s.isRotary() ? juce::Justification::centred
                                                  : juce::Justification::centredRight);
        label->setColour (juce::Label::textColourId, text);
        label->setColour (juce::Label::backgroundColourId, juce::Colours::transparentBlack);
        label->setColour (juce::Label::outlineColourId, juce::Colours::transparentBlack);
        label->setColour (juce::TextEditor::textColourId, text);
        label->setColour (juce::TextEditor::backgroundColourId, raised);
        label->setColour (juce::TextEditor::outlineColourId, edge);
        label->setBorderSize ({ 0, 0, 0, 0 });
        // Round controls show the number in the middle of the drag surface: the
        // drag passes through it, and graphite::Slider opens it on a plain click.
        if (s.isRotary()) label->setInterceptsMouseClicks (false, true);
        return label;
    }

    void drawRotarySlider (juce::Graphics& g, int x, int y, int w, int h, float pos,
                           float startAngle, float endAngle, juce::Slider& s) override
    {
        const bool hero = s.getProperties()[roleId].toString() == "dial";
        const auto bounds = juce::Rectangle<int> (x, y, w, h).toFloat();
        const float side = juce::jmin (bounds.getWidth(), bounds.getHeight());
        const auto centre = bounds.getCentre();
        const float thick = hero ? juce::jlimit (10.0f, 20.0f, side * 0.042f) : 2.5f;
        const float dot = hero ? thick * 0.72f : 3.6f;
        const float radius = side * 0.5f - (hero ? dot + 3.0f : 6.0f);
        const float angle = startAngle + pos * (endAngle - startAngle);
        const bool on = s.isEnabled();
        const bool hot = s.isMouseOverOrDragging() || s.hasKeyboardFocus (true);
        const juce::PathStrokeType stroke (thick, juce::PathStrokeType::curved, juce::PathStrokeType::rounded);

        if (hero)
        {
            const float inner = radius - thick * 0.5f - 14.0f;
            g.setColour (panel);
            g.fillEllipse (juce::Rectangle<float> (inner * 2.0f, inner * 2.0f).withCentre (centre));
            g.setColour (hairline);
            g.drawEllipse (juce::Rectangle<float> (inner * 2.0f, inner * 2.0f).withCentre (centre), 1.0f);
        }

        juce::Path track;
        track.addCentredArc (centre.x, centre.y, radius, radius, 0.0f, startAngle, endAngle, true);
        g.setColour (hero ? raised.brighter (0.06f) : (hot ? edge.brighter (0.2f) : edge));
        g.strokePath (track, stroke);

        // Bipolar controls grow from their centre, the rest from the left stop.
        const double lo = s.getMinimum(), hi = s.getMaximum();
        const float origin = lo < 0.0 && hi > 0.0
            ? startAngle + (float) s.valueToProportionOfLength (0.0) * (endAngle - startAngle) : startAngle;
        if (std::abs (angle - origin) > 0.01f)
        {
            juce::Path value;
            value.addCentredArc (centre.x, centre.y, radius, radius, 0.0f, origin, angle, true);
            g.setColour (on ? getAccent() : muted);
            g.strokePath (value, stroke);
        }
        const juce::Point<float> tip (centre.x + radius * std::sin (angle), centre.y - radius * std::cos (angle));
        g.setColour (on ? text : muted);
        g.fillEllipse (juce::Rectangle<float> (dot * 2.0f, dot * 2.0f).withCentre (tip));

        if (s.hasKeyboardFocus (true))
        {
            const float ring = hero ? radius - thick * 0.5f - 7.0f : side * 0.5f - 1.0f;
            g.setColour (getAccent());
            g.drawEllipse (juce::Rectangle<float> (ring * 2.0f, ring * 2.0f).withCentre (centre), 1.5f);
        }
    }

    void drawLinearSlider (juce::Graphics& g, int x, int y, int w, int h, float pos, float, float,
                           juce::Slider::SliderStyle style, juce::Slider& s) override
    {
        const bool vertical = style == juce::Slider::LinearVertical;
        const bool on = s.isEnabled();
        const bool hot = s.isMouseOverOrDragging() || s.hasKeyboardFocus (true);
        const float thick = vertical ? 8.0f : 4.0f;
        // The handle's centre travels the layout's slider bounds, which are inset by
        // its radius. The track is drawn past them by the same amount, so the whole
        // handle fits at both ends and the track still lines up with its caption.
        const float overhang = (float) getSliderThumbRadius (s);
        const auto area = juce::Rectangle<int> (x, y, w, h).toFloat().expanded (vertical ? 0.0f : overhang, vertical ? overhang : 0.0f);
        const auto track = vertical ? area.withSizeKeepingCentre (thick, area.getHeight())
                                    : area.withSizeKeepingCentre (area.getWidth(), thick);
        g.setColour (hot ? edge.brighter (0.15f) : edge);
        g.fillRoundedRectangle (track, thick * 0.5f);

        const double lo = s.getMinimum(), hi = s.getMaximum();
        const bool bipolar = lo < 0.0 && std::abs (lo + hi) < 1.0e-6;   // a symmetric range has a centre
        const float zero = bipolar ? (float) s.getPositionOfValue (0.0) : vertical ? track.getBottom() : track.getX();
        g.setColour (! on ? muted : vertical ? getAccent() : soft);
        if (vertical)
            g.fillRoundedRectangle (track.withTop (juce::jmin (pos, zero)).withBottom (juce::jmax (pos, zero)), thick * 0.5f);
        else
            g.fillRoundedRectangle (track.withLeft (juce::jmin (pos, zero)).withRight (juce::jmax (pos, zero)), thick * 0.5f);

        g.setColour (on ? text : muted);
        if (vertical)
            g.fillRoundedRectangle (juce::Rectangle<float> (24.0f, 6.0f).withCentre ({ track.getCentreX(), pos }), 3.0f);
        else
            g.fillEllipse (juce::Rectangle<float> (11.0f, 11.0f).withCentre ({ pos, track.getCentreY() }));
        if (s.hasKeyboardFocus (true))
        {
            g.setColour (getAccent());
            g.drawRoundedRectangle (area.reduced (0.75f), 4.0f, 1.5f);
        }
    }

    juce::Button* createSliderButton (juce::Slider& s, bool increment) override
    {
        auto* b = SattariLookAndFeel::createSliderButton (s, increment);
        b->setWantsKeyboardFocus (false);      // the slider itself takes the arrow keys
        return b;
    }

    // --- Buttons ------------------------------------------------------------------
    void drawButtonBackground (juce::Graphics& g, juce::Button& b, const juce::Colour&, bool over, bool down) override
    {
        const bool on = b.getToggleState();
        auto r = b.getLocalBounds().toFloat().reduced (0.5f);
        if (b.getProperties()[roleId].toString() == "tab")
        {
            if (over) { g.setColour (raised.withAlpha (0.6f)); g.fillRoundedRectangle (r.withTrimmedBottom (3.0f), 4.0f); }
            g.setColour (on ? getAccent() : juce::Colours::transparentBlack);
            g.fillRect (r.removeFromBottom (2.0f).reduced (4.0f, 0.0f));
            return;
        }
        g.setColour (down ? background : on ? getAccent().withAlpha (0.16f) : over ? raised.brighter (0.08f) : raised);
        g.fillRoundedRectangle (r, 5.0f);
        g.setColour (on ? getAccent() : over ? edge.brighter (0.2f) : edge.withAlpha (0.75f));
        g.drawRoundedRectangle (r, 5.0f, 1.0f);
    }

    void drawButtonText (juce::Graphics& g, juce::TextButton& b, bool, bool) override
    {
        const bool tab = b.getProperties()[roleId].toString() == "tab";
        g.setColour (! b.isEnabled() ? muted : b.getToggleState() ? text : tab ? muted : soft);
        g.setFont (getTextButtonFont (b, b.getHeight()));
        g.drawFittedText (b.getButtonText(), b.getLocalBounds().reduced (4, 1), juce::Justification::centred, 1, 0.8f);
    }

    juce::Font getTextButtonFont (juce::TextButton&, int) override { return font (12.0f, true); }

    void drawToggleButton (juce::Graphics& g, juce::ToggleButton& b, bool over, bool) override
    {
        const bool on = b.getToggleState(), enabled = b.isEnabled();
        auto r = b.getLocalBounds().toFloat();
        auto track = r.removeFromLeft (28.0f).withSizeKeepingCentre (26.0f, 14.0f);
        g.setColour (on ? (enabled ? getAccent() : muted) : raised);
        g.fillRoundedRectangle (track, 7.0f);
        g.setColour (on ? juce::Colours::transparentBlack : over ? edge.brighter (0.2f) : edge);
        g.drawRoundedRectangle (track.reduced (0.5f), 7.0f, 1.0f);
        g.setColour (on ? background : muted);
        g.fillEllipse (juce::Rectangle<float> (8.0f, 8.0f).withCentre ({ on ? track.getRight() - 7.0f : track.getX() + 7.0f, track.getCentreY() }));
        g.setColour (enabled ? (on ? text : soft) : muted);
        g.setFont (font (12.5f));
        g.drawFittedText (b.getButtonText(), r.withTrimmedLeft (6.0f).toNearestInt(), juce::Justification::centredLeft, 1, 0.75f);
    }

    // --- Menus --------------------------------------------------------------------
    void drawComboBox (juce::Graphics& g, int w, int h, bool, int, int, int, int, juce::ComboBox& box) override
    {
        const auto r = juce::Rectangle<int> (w, h).toFloat().reduced (0.5f);
        const bool over = box.isMouseOver (true);
        g.setColour (over ? raised.brighter (0.08f) : raised);
        g.fillRoundedRectangle (r, 5.0f);
        g.setColour (over ? edge.brighter (0.2f) : edge.withAlpha (0.75f));
        g.drawRoundedRectangle (r, 5.0f, 1.0f);
        juce::Path chevron;
        const float cx = (float) w - 13.0f, cy = (float) h * 0.5f;
        chevron.startNewSubPath (cx - 4.0f, cy - 2.0f);
        chevron.lineTo (cx, cy + 2.0f);
        chevron.lineTo (cx + 4.0f, cy - 2.0f);
        g.setColour (muted);
        g.strokePath (chevron, juce::PathStrokeType (1.5f));
    }

    void positionComboBoxText (juce::ComboBox& box, juce::Label& label) override
    {
        label.setBounds (8, 1, juce::jmax (1, box.getWidth() - 28), box.getHeight() - 2);
        label.setFont (getComboBoxFont (box));
    }

    juce::Font getComboBoxFont (juce::ComboBox&) override { return font (13.0f); }

    void drawPopupMenuBackground (juce::Graphics& g, int w, int h) override
    {
        g.fillAll (raised);
        g.setColour (edge);
        g.drawRect (0, 0, w, h);
    }

    void drawPopupMenuItem (juce::Graphics& g, const juce::Rectangle<int>& area, bool separator, bool active,
                            bool highlighted, bool ticked, bool sub, const juce::String& itemText,
                            const juce::String& shortcut, const juce::Drawable* icon, const juce::Colour* colour) override
    {
        juce::LookAndFeel_V4::drawPopupMenuItem (g, area, separator, active, highlighted, ticked, sub, itemText, shortcut, icon, colour);
    }

    void drawTooltip (juce::Graphics& g, const juce::String& tip, int w, int h) override
    {
        g.fillAll (raised);
        g.setColour (edge);
        g.drawRect (0, 0, w, h);
        g.setColour (text);
        g.setFont (font (12.5f));
        g.drawFittedText (tip, juce::Rectangle<int> (w, h).reduced (8, 5), juce::Justification::centredLeft, 12);
    }

    juce::Rectangle<int> getTooltipBounds (const juce::String& tip, juce::Point<int> pos, juce::Rectangle<int> parent) override
    {
        juce::AttributedString s;
        s.append (tip, font (12.5f), text);
        juce::TextLayout layout;
        layout.createLayout (s, 340.0f);
        const int w = (int) std::ceil (layout.getWidth()) + 20, h = (int) std::ceil (layout.getHeight()) + 14;
        return juce::Rectangle<int> (pos.x > parent.getCentreX() ? pos.x - w - 12 : pos.x + 18,
                                     pos.y > parent.getCentreY() ? pos.y - h - 6 : pos.y + 6, w, h).constrainedWithin (parent);
    }

    // --- Labels -------------------------------------------------------------------
    juce::Font getLabelFont (juce::Label& label) override
    {
        if (auto* s = dynamic_cast<juce::Slider*> (label.getParentComponent()))
        {
            const auto role = s->getProperties()[roleId].toString();
            if (role == "dial") return font (juce::jlimit (40.0f, 120.0f, (float) label.getHeight() * 0.98f), true);
            return mono (role == "mini" ? 11.5f : 12.0f);
        }
        return SattariLookAndFeel::getLabelFont (label);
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
                for (const auto& line : juce::StringArray::fromLines (label.getText()))
                    g.drawFittedText (line, r.removeFromTop (17), juce::Justification::centredLeft, 1, 0.8f);
                return;
            }
            SattariLookAndFeel::drawLabel (g, label);
            return;
        }
        if (label.isBeingEdited()) return;
        g.setColour (label.isEnabled() ? text : muted);
        g.setFont (getLabelFont (label));
        g.drawFittedText (label.getText(), label.getLocalBounds(), label.getJustificationType(), 1, 0.8f);
    }

    // --- Focus --------------------------------------------------------------------
    std::unique_ptr<juce::FocusOutline> createFocusOutlineForComponent (juce::Component&) override
    {
        struct Props final : juce::FocusOutline::OutlineWindowProperties
        {
            explicit Props (juce::Colour c) : colour (c) {}
            juce::Rectangle<int> getOutlineBounds (juce::Component& c) override { return c.getScreenBounds().expanded (2); }
            void drawOutline (juce::Graphics& g, int w, int h) override
            {
                g.setColour (colour);
                g.drawRoundedRectangle (juce::Rectangle<int> (w, h).toFloat().reduced (1.0f), 6.0f, 1.5f);
            }
            juce::Colour colour;
        };
        return std::make_unique<juce::FocusOutline> (std::make_unique<Props> (getAccent()));
    }
};
} // namespace graphite
