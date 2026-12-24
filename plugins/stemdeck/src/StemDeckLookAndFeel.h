#pragma once

// =============================================================================
//  StemDeck — professional DAW console LookAndFeel
// -----------------------------------------------------------------------------
//  Ink surfaces, precise flat controls and an ice-blue interaction accent.
//  Colour identifies state, not decoration. No blur, glow or animation timers.
// =============================================================================

#include <sattari_audio_core/SattariLookAndFeel.h>
#include <sattari_audio_core/SattariBranding.h>

// StemDeck-local palette. Referenced by the editor's drawPanel() and the paint
// overrides below. A cool-neutral near-black ground with a cyan accent.
// A single systematic neutral ramp (Tailwind-zinc style) shared by the LookAndFeel,
// the editor chrome, and every component. One scale, applied everywhere, is what
// makes the surface read as cohesive + modern rather than a patchwork of greys.
#include "DesignTokens.h"

// ─────────────────────────────────────────────────────────────────────────────
// DEPRECATED — do not use in new code. Reach for stemdeck::tokens directly.
//
// This namespace is a set of pure ALIASES onto DesignTokens; every value here is
// identical to its token, so there is no colour drift left to fix. What remained
// was a naming problem: two names for one system meant a reader could not tell
// which was authoritative, and the editor mixed both (28 palette references
// against 12 token ones in MainPluginEditor.cpp alone).
//
// Every call site outside this file now names a token. What is left below exists
// only for the `using namespace stemdeck::palette` blocks in the LookAndFeel
// overrides further down, which reference these as bare identifiers. When those
// are converted, delete this namespace entirely.
//
//   kBackground -> bgApp        kHairline      -> borderSubtle
//   kPanel      -> bgPanel      kGlassEdge     -> fgFaint
//   kPanelRaised-> bgControl    kTextPrimary   -> fgPrimary
//   kPanelDeep  -> bgWell       kTextSecondary -> fgSecondary
//   kControlHover->bgControlHover  kTextMuted  -> fgTertiary
//   kWarn       -> warn2        kTextFaint     -> fgMuted
// ─────────────────────────────────────────────────────────────────────────────
namespace stemdeck::palette
{
    namespace T = stemdeck::tokens;
    inline constexpr juce::uint32 kBackground    = T::bgApp;
    inline constexpr juce::uint32 kPanel         = T::bgPanel;        // was #131316
    inline constexpr juce::uint32 kPanelRaised   = T::bgControl;
    inline constexpr juce::uint32 kControlHover  = T::bgControlHover;
    inline constexpr juce::uint32 kPanelDeep     = T::bgWell;         // was #0B0B0D (= ground)
    inline constexpr juce::uint32 kHairline      = T::borderSubtle;
    inline constexpr juce::uint32 kGlassEdge     = T::fgFaint;        // brighter border (kept name)
    inline constexpr juce::uint32 kTextPrimary   = T::fgPrimary;
    inline constexpr juce::uint32 kTextSecondary = T::fgSecondary;
    inline constexpr juce::uint32 kTextMuted     = T::fgTertiary;
    inline constexpr juce::uint32 kTextFaint     = T::fgMuted;
    inline constexpr juce::uint32 kAccent        = T::selected;
    inline constexpr juce::uint32 kDanger        = T::danger;
    inline constexpr juce::uint32 kWarn          = T::warn2;          // take marker / hot amber

    // Shared geometry tokens so radii/borders are consistent, not ad-hoc.
    inline constexpr float kRadius   = T::radiusControl;   // default corner
    inline constexpr float kRadiusLg = T::radiusPanel;     // panels (was 8, token is 9)
    inline constexpr float kBorder   = 1.0f;    // hairline stroke
}

class StemDeckLookAndFeel : public sattari::ui::SattariLookAndFeel
{
public:
    explicit StemDeckLookAndFeel (juce::uint32 accentArgb = stemdeck::tokens::selected)
        : sattari::ui::SattariLookAndFeel (accentArgb)
    {
        using namespace stemdeck::palette;
        setColour (juce::Slider::trackColourId, getAccent());
        setColour (juce::Slider::rotarySliderFillColourId, getAccent());
        setColour (juce::Label::textColourId, juce::Colour (kTextPrimary));
        setColour (juce::ComboBox::backgroundColourId, T::c (T::bgControl));
        setColour (juce::ComboBox::textColourId, T::c (T::fgPrimary));
        setColour (juce::ComboBox::outlineColourId, T::c (T::borderSubtle));
        setColour (juce::ComboBox::arrowColourId, T::c (T::fgTertiary));
        setColour (juce::TextEditor::backgroundColourId, T::c (T::bgWell));
        setColour (juce::TextEditor::textColourId, T::c (T::fgPrimary));
        setColour (juce::TextEditor::outlineColourId, juce::Colours::transparentBlack /* flat: outline only on focus */);
        setColour (juce::TextEditor::focusedOutlineColourId, T::c (T::selected));
        setColour (juce::TextEditor::highlightColourId, T::c (T::selected).withAlpha (0.25f));
        setColour (juce::PopupMenu::backgroundColourId, T::c (T::bgPanel2));
        setColour (juce::PopupMenu::textColourId, T::c (T::fgPrimary));
        setColour (juce::PopupMenu::highlightedBackgroundColourId, T::c (T::bgControlHover));
        setColour (juce::PopupMenu::highlightedTextColourId, T::c (T::fgPrimary));
        setColour (juce::Slider::textBoxTextColourId, T::c (T::fgPrimary));
    }

    // Pop-up panels (search, channel details, transitions): one flat white sheet with a
    // hairline, like every other Blocks surface. JUCE's default drew a near-black
    // outline and a drop shadow, the only shadow in the app.
    void drawCallOutBoxBackground (juce::CallOutBox&, juce::Graphics& g, const juce::Path& path, juce::Image&) override
    {
        g.setColour (stemdeck::tokens::c (stemdeck::tokens::bgApp));
        g.fillPath (path);
        g.setColour (stemdeck::tokens::c (stemdeck::tokens::borderSubtle));
        g.strokePath (path, juce::PathStrokeType (1.0f));
    }
    int getCallOutBoxBorderSize (const juce::CallOutBox&) override { return 16; }

    // Menus: the same flat white sheet, ink words, a grey bar under the pointer. A tick
    // for what is on now, muted words for what cannot be picked.
    void drawPopupMenuBackground (juce::Graphics& g, int width, int height) override
    {
        namespace T = stemdeck::tokens;
        g.fillAll (T::c (T::bgApp));
        g.setColour (T::c (T::borderSubtle));
        g.drawRect (0, 0, width, height, 1);
    }
    int getPopupMenuBorderSize() override { return stemdeck::tokens::gap6; }
    juce::Font getPopupMenuFont() override { return stemdeck::tokens::ui (stemdeck::tokens::tBody); }
    void getIdealPopupMenuItemSize (const juce::String& words, bool separator, int, int& width, int& height) override
    {
        namespace T = stemdeck::tokens;
        if (separator) { width = 60; height = 9; return; }
        height = 28;
        width = juce::GlyphArrangement::getStringWidthInt (getPopupMenuFont(), words) + 2 * menuInset + T::gap10;
    }
    void drawPopupMenuSectionHeader (juce::Graphics& g, const juce::Rectangle<int>& area, const juce::String& name) override
    {
        namespace T = stemdeck::tokens;
        g.setColour (T::c (T::fgSecondary));
        g.setFont (T::ui (T::tSmall, true));
        g.drawFittedText (name, area.withTrimmedLeft (menuInset - 8).withTrimmedRight (T::gap10), juce::Justification::centredLeft, 1);
    }
    void drawPopupMenuItem (juce::Graphics& g, const juce::Rectangle<int>& area, bool separator, bool active, bool highlighted,
                            bool ticked, bool subMenu, const juce::String& words, const juce::String& shortcut,
                            const juce::Drawable*, const juce::Colour* colour) override
    {
        namespace T = stemdeck::tokens;
        if (separator)
        {
            g.setColour (T::c (T::borderSubtle));
            g.fillRect (area.withSizeKeepingCentre (area.getWidth(), 1));
            return;
        }
        if (highlighted && active)
        {
            g.setColour (T::c (T::bgControl));
            g.fillRoundedRectangle (area.reduced (T::gap6, 1).toFloat(), T::radiusControl);
        }
        const auto ink = ! active ? T::c (T::fgMuted) : colour != nullptr ? *colour : T::c (T::fgPrimary);
        const float cy = (float) area.getCentreY();
        const juce::PathStrokeType pen (1.5f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded);
        g.setColour (ink);
        if (ticked)
        {
            juce::Path tick; const float x = (float) area.getX() + 12.0f;
            tick.startNewSubPath (x, cy); tick.lineTo (x + 3.0f, cy + 3.5f); tick.lineTo (x + 9.0f, cy - 4.0f);
            g.strokePath (tick, pen);
        }
        if (subMenu)
        {
            juce::Path chevron; const float x = (float) area.getRight() - 14.0f;
            chevron.startNewSubPath (x - 2.0f, cy - 4.0f); chevron.lineTo (x + 2.0f, cy); chevron.lineTo (x - 2.0f, cy + 4.0f);
            g.strokePath (chevron, pen);
        }
        auto text = area.withTrimmedLeft (menuInset).withTrimmedRight (subMenu ? menuInset : T::gap10);
        g.setFont (getPopupMenuFont());
        if (shortcut.isNotEmpty())
        {
            g.setColour (T::c (T::fgMuted));
            g.drawText (shortcut, text, juce::Justification::centredRight, true);
            g.setColour (ink);
        }
        g.drawFittedText (words, text, juce::Justification::centredLeft, 1);
    }
    float getCallOutBoxCornerSize (const juce::CallOutBox&) override { return stemdeck::tokens::radiusPanel; }

    void drawComboBox (juce::Graphics& g, int width, int height, bool down,
                       int, int, int, int, juce::ComboBox& box) override
    {
        namespace T = stemdeck::tokens;
        auto r = juce::Rectangle<float> (0, 0, (float) width, (float) height).reduced (0.5f);
        const bool focused = box.hasKeyboardFocus (true);
        if (box.isEnabled())
        {
            g.setColour (box.findColour (juce::ComboBox::backgroundColourId));
            g.fillRoundedRectangle (r, T::radiusControl);
        }
        else
        {
            // Disabled like a disabled button: an outline, words drawn by drawLabel
            // in muted ink at full strength.
            g.setColour (T::c (T::borderSubtle));
            g.drawRoundedRectangle (r.reduced (0.5f), T::radiusControl, 1.0f);
        }
        // Flat: no resting outline; keyboard focus still gets a clear ring.
        if (focused)
        {
            g.setColour (T::c (T::selected));
            g.drawRoundedRectangle (r.reduced (1.0f), T::radiusControl, 2.0f);
        }
        // The same chevron weight as the rest of the app's icons, inset like a button's text.
        const float cx = (float) width - (float) T::gap10 - 4.0f, cy = (float) height * 0.5f;
        juce::Path chevron;
        chevron.startNewSubPath (cx - 4.0f, cy - 2.0f);
        chevron.lineTo (cx, cy + 2.0f);
        chevron.lineTo (cx + 4.0f, cy - 2.0f);
        g.setColour (box.isEnabled() ? box.findColour (juce::ComboBox::arrowColourId).withMultipliedAlpha (down ? 1.0f : 0.8f)
                                     : T::c (T::fgMuted));
        g.strokePath (chevron, juce::PathStrokeType (1.5f, juce::PathStrokeType::curved,
                                                   juce::PathStrokeType::rounded));
    }

    // A disabled dropdown's words: JUCE fades a disabled label to 50%, which put
    // "Unrated" near 2:1. Muted ink at full strength is about 7:1 on white (AA).
    void drawLabel (juce::Graphics& g, juce::Label& label) override
    {
        namespace T = stemdeck::tokens;
        if (label.isEnabled() || label.isBeingEdited()
            || dynamic_cast<juce::ComboBox*> (label.getParentComponent()) == nullptr)
        {
            juce::LookAndFeel_V4::drawLabel (g, label);
            return;
        }
        g.fillAll (label.findColour (juce::Label::backgroundColourId));
        const auto font = getLabelFont (label);
        const auto area = getLabelBorderSize (label).subtractedFrom (label.getLocalBounds());
        g.setColour (T::c (T::fgMuted));
        g.setFont (font);
        g.drawFittedText (label.getText(), area, label.getJustificationType(),
                          juce::jmax (1, (int) ((float) area.getHeight() / font.getHeight())),
                          label.getMinimumHorizontalScale());
    }

    // Words start where a button's do, and stop short of the chevron.
    void positionComboBoxText (juce::ComboBox& box, juce::Label& label) override
    {
        namespace T = stemdeck::tokens;
        label.setBorderSize ({ 1, 0, 1, 0 });
        label.setBounds (T::gap10, 1, juce::jmax (0, box.getWidth() - 2 * T::gap10 - 14), box.getHeight() - 2);
        label.setFont (getComboBoxFont (box));
    }

    juce::Font getComboBoxFont (juce::ComboBox& box) override
    {
        return stemdeck::tokens::ui (juce::jlimit (10.0f, 13.0f, box.getHeight() * 0.48f));
    }

    // Calm edge-to-edge stage canvas. Musical content supplies the structure;
    // the application background must not read as graph paper or an engineering
    // console. Two extremely soft colour fields give large empty sessions depth
    // without turning every surface into glass.
    void paintModernBackground (juce::Graphics& g, juce::Rectangle<int> bounds) const
    {
        using namespace stemdeck::palette;

        g.setColour (juce::Colour (kBackground));
        g.fillRect (bounds);
    }

    // Hardware-style rotary: recessed track, luminous value arc and a restrained
    // metallic cap. The geometry stays precise enough for small deck controls.
    void drawRotarySlider (juce::Graphics& g, int x, int y, int width, int height,
                           float sliderPos, float startAngle, float endAngle,
                           juce::Slider& slider) override
    {
        using namespace stemdeck::palette;
        const auto bounds = juce::Rectangle<int> (x, y, width, height).toFloat().reduced (6.0f);
        const auto radius = juce::jmin (bounds.getWidth(), bounds.getHeight()) * 0.5f;
        if (radius < 4.0f) return;
        const auto centre = bounds.getCentre();
        const auto angle  = startAngle + sliderPos * (endAngle - startAngle);
        const auto lineW  = juce::jmax (2.0f, radius * 0.070f);
        const auto arcR   = radius - lineW * 0.5f;
        const auto bodyR  = radius - lineW * 2.4f;                // flat cap inside the ring

        auto fill = slider.findColour (juce::Slider::rotarySliderFillColourId);
        if (fill.isTransparent()) fill = getAccent();

        // Flat full sweep; value and pointer remain readable at small sizes.
        if (! slider.isEnabled()) fill = fill.withMultipliedAlpha (0.35f);
        juce::Path track;
        track.addCentredArc (centre.x, centre.y, arcR, arcR, 0.0f, startAngle, endAngle, true);
        g.setColour (juce::Colour (kHairline));
        g.strokePath (track, juce::PathStrokeType (lineW, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));

        // Accent value arc.
        if (sliderPos > 0.001f)
        {
            juce::Path arc;
            arc.addCentredArc (centre.x, centre.y, arcR, arcR, 0.0f, startAngle, angle, true);
            g.setColour (fill);
            g.strokePath (arc, juce::PathStrokeType (lineW, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
        }

        // Quiet matte cap; only the value arc carries the channel colour.
        const auto body = juce::Rectangle<float> (bodyR * 2.0f, bodyR * 2.0f).withCentre (centre);
        g.setColour (juce::Colour (stemdeck::tokens::bgControl));
        g.fillEllipse (body);
        if (slider.hasKeyboardFocus (true))
        {
            g.setColour (getAccent());
            g.drawEllipse (body, 2.0f);
        }

        // Single indicator line from cap centre toward the value angle.
        const float ca = std::cos (angle - juce::MathConstants<float>::halfPi);
        const float sa = std::sin (angle - juce::MathConstants<float>::halfPi);
        g.setColour (T::emphasise (fill));
        g.drawLine (centre.x + bodyR * 0.30f * ca, centre.y + bodyR * 0.30f * sa,
                    centre.x + bodyR * 0.82f * ca, centre.y + bodyR * 0.82f * sa,
                    juce::jmax (1.5f, lineW * 0.9f));
    }

    void drawLinearSlider (juce::Graphics& g, int x, int y, int width, int height,
                           float sliderPos, float /*minSliderPos*/, float /*maxSliderPos*/,
                           juce::Slider::SliderStyle style, juce::Slider& slider) override
    {
        using namespace stemdeck::palette;
        auto col = slider.findColour (juce::Slider::trackColourId);
        if (col.isTransparent()) col = getAccent();
        const auto bounds = juce::Rectangle<int> (x, y, width, height).toFloat();

        const bool vertical = style == juce::Slider::LinearVertical || style == juce::Slider::LinearBarVertical;
        if (vertical)
        {
            const float cx = bounds.getCentreX();
            const float trackW = 4.0f;
            auto track = juce::Rectangle<float> (cx - trackW * 0.5f, bounds.getY() + 4.0f, trackW, bounds.getHeight() - 8.0f);
            g.setColour (juce::Colour (stemdeck::tokens::bgWell2));
            g.fillRoundedRectangle (track, trackW * 0.5f);

            const float top = juce::jlimit (track.getY(), track.getBottom(), sliderPos);
            g.setColour (col.withAlpha (0.55f));   // dimmer level bar; the handle carries the accent
            g.fillRoundedRectangle (juce::Rectangle<float> (track.getX(), top, trackW, track.getBottom() - top), trackW * 0.5f);

            drawFaderCap (g, juce::Rectangle<float> (13.0f, 6.0f).withCentre ({ cx, top }), col);
        }
        else
        {
            const float cy = bounds.getCentreY();
            const float trackH = 4.0f;
            auto track = juce::Rectangle<float> (bounds.getX() + 4.0f, cy - trackH * 0.5f, bounds.getWidth() - 8.0f, trackH);
            g.setColour (juce::Colour (stemdeck::tokens::bgWell2));
            g.fillRoundedRectangle (track, trackH * 0.5f);

            const float right = juce::jlimit (track.getX(), track.getRight(), sliderPos);
            g.setColour (col);
            g.fillRoundedRectangle (juce::Rectangle<float> (track.getX(), track.getY(), right - track.getX(), trackH), trackH * 0.5f);

            drawFaderCap (g, juce::Rectangle<float> (6.0f, 20.0f).withCentre ({ right, cy }), col);
        }
    }

    // Tactile control face with semantic roles. Buttons still use the compact
    // console geometry, but primary/record/destructive actions no longer look
    // identical to low-priority utilities.
    void drawButtonBackground (juce::Graphics& g, juce::Button& b, const juce::Colour&,
                               bool shouldDrawHighlighted, bool shouldDrawDown) override
    {
        using namespace stemdeck::palette;
        auto r = b.getLocalBounds().toFloat().reduced (0.5f);
        const bool on = b.getToggleState();

        // The editor paints selected navigation once. Children add interaction
        // feedback only; doubling the selected wash muddied the colour hierarchy.
        if (b.getProperties().getWithDefault ("navNaked", false))
        {
            if (shouldDrawDown || shouldDrawHighlighted)
            {
                g.setColour (getAccent().withAlpha (0.06f));
                g.fillRoundedRectangle (r.reduced (2.0f), 6.0f);
            }
            drawFocusRing (g, b, r);
            return;
        }

        // Segmented-control tab (reference §3): an iOS-style segment inside a
        // bg-well-2 track. The ACTIVE segment is a raised bg-control chip with no
        // border; inactive segments are fully transparent so the track shows through.
        // Drawing a border per segment is what makes a segmented control read as five
        // separate buttons instead of one control.
        if (b.getProperties().getWithDefault ("segTab", false))
        {
            if (on)
            {
                g.setColour (juce::Colour (kPanelRaised));
                g.fillRoundedRectangle (r, T::radiusControl);
            }
            else if (shouldDrawDown || shouldDrawHighlighted)
            {
                g.setColour (juce::Colour (kPanelRaised).withAlpha (shouldDrawDown ? 0.55f : 0.30f));
                g.fillRoundedRectangle (r, T::radiusControl);
            }
            drawFocusRing (g, b, r);
            return;
        }

        // Performance pads: flat cell, coloured hairline border, subtle colour wash
        // when active/pressed. Colour identity without the rubber skeuomorphism.
        if (const int pcv = (int) b.getProperties().getWithDefault ("padColour", 0); pcv != 0)
        {
            const auto pc = juce::Colour ((juce::uint32) pcv);
            const float corner = T::radiusControl;
            const bool pressed = shouldDrawDown;

            g.setColour (juce::Colour (kPanelRaised));
            g.fillRoundedRectangle (r, corner);
            if (pressed || on || shouldDrawHighlighted)
            {
                g.setColour (pc.withAlpha (pressed ? 0.28f : on ? 0.18f : 0.10f));
                g.fillRoundedRectangle (r, corner);
            }
            // Flat: the pad's colour lives in a bottom identity bar, not an outline.
            g.setColour (pc.withAlpha (on || pressed ? 1.0f : shouldDrawHighlighted ? 0.75f : 0.55f));
            g.fillRoundedRectangle (r.getX() + 6.0f, r.getBottom() - 4.0f, juce::jmax (0.0f, r.getWidth() - 12.0f), 2.0f, 1.0f);
            drawFocusRing (g, b, r);
            return;
        }

        const auto role = b.getProperties().getWithDefault ("buttonRole", juce::var()).toString();
        const bool isRecord  = role == "record";
        const bool isPrimary = role == "primary";
        const bool isDanger  = role == "danger";
        const bool isPositive = role == "positive";
        const bool isSync    = role == "sync";
        const bool isAuto    = role == "auto";
        const bool isSafe    = role == "safe";

        auto semantic = b.findColour (juce::TextButton::buttonOnColourId);
        if (semantic.isTransparent()) semantic = getAccent();
        semantic = semantic.withAlpha (1.0f);
        if (isRecord || isDanger) semantic = juce::Colour (T::meterHot);
        else if (isPrimary)       semantic = juce::Colour (T::selected);
        else if (isPositive)      semantic = juce::Colour (T::signal);
        else if (isSync)          semantic = juce::Colour (T::deckA);
        else if (isAuto || isSafe) semantic = juce::Colour (T::warn);

        // Stable geometry: pressing changes contrast, never layout or text size.
        const float corner = kRadius;

        // Neutral controls form the material; colour is reserved for meaningful
        // active state. No permanently glowing utility buttons or layered bevels.
        auto face = juce::Colour (shouldDrawHighlighted ? kControlHover : kPanelRaised);
        auto border = juce::Colour (kHairline).withAlpha (0.3f);
        if (on) face = semantic.withAlpha (0.18f);
        if (isPrimary) face = semantic;
        // Record is always the one solid red control, armed or not.
        if (isRecord) face = juce::Colour (T::recordFill).darker (shouldDrawHighlighted ? 0.08f : 0.0f);
        if (isDanger && shouldDrawHighlighted) face = semantic.withAlpha (0.16f);
        // Buttons in the black action bar (Blocks): grey face, or white for the one
        // primary action.
        const bool isBar = role == "bar", isBarPrimary = role == "barPrimary";
        if (isBar)        face = juce::Colour (T::barControl).brighter (shouldDrawHighlighted ? 0.12f : 0.0f);
        if (isBarPrimary) face = juce::Colour (T::barText).darker (shouldDrawHighlighted ? 0.06f : 0.0f);
        if (shouldDrawDown) face = face.darker (0.16f);
        if (! b.isEnabled())
        {
            // Disabled reads as an outline with muted words: clearly off, still AA.
            // A 40% fade put the words near 2:1.
            g.setColour (juce::Colour ((isBar || isBarPrimary) ? T::barControl : T::borderSubtle));
            g.drawRoundedRectangle (r.reduced (0.5f), corner, 1.0f);
            drawFocusRing (g, b, r);
            return;
        }
        g.setColour (face);
        g.fillRoundedRectangle (r, corner);
        // Flat: the face's tone step separates it from its parent — no edge.
        juce::ignoreUnused (border);
        drawFocusRing (g, b, r);
    }

    void drawToggleButton (juce::Graphics& g, juce::ToggleButton& button,
                           bool over, bool down) override
    {
        if (! button.getProperties().getWithDefault ("playIcon", false))
        {
            namespace T = stemdeck::tokens;
            // A switch on the white surface: ink when on, grey when off.
            const float alpha = button.isEnabled() ? 1.0f : 0.45f;
            auto row = button.getLocalBounds().toFloat();
            const auto track = row.removeFromLeft (34.0f).withSizeKeepingCentre (34.0f, 18.0f);
            const bool on = button.getToggleState();
            auto face = T::c (on ? T::blockInk : T::bgWell2);
            if (over || down) face = face.interpolatedWith (T::c (T::fgFaint), down ? 0.35f : 0.18f);
            g.setColour (face.withMultipliedAlpha (alpha));
            g.fillRoundedRectangle (track, 9.0f);
            g.setColour (T::c (T::barText));
            g.fillEllipse (track.withWidth (18.0f).translated (on ? 16.0f : 0.0f, 0.0f).reduced (3.0f));
            g.setColour (T::c (T::fgPrimary).withMultipliedAlpha (alpha));
            g.setFont (T::ui (T::tControl));
            g.drawText (button.getButtonText(), row.withTrimmedLeft ((float) T::gap6), juce::Justification::centredLeft, true);
            drawFocusRing (g, button, button.getLocalBounds().toFloat().reduced (1.0f));
            return;
        }

        using namespace stemdeck::palette;
        auto face = button.getLocalBounds().toFloat().reduced (0.5f);
        const bool playing = button.getToggleState();
        auto fill = playing ? juce::Colour (T::selected).withAlpha (down ? 0.76f : 0.92f)
                            : juce::Colour (over ? T::bgControlHover : T::bgControl);
        g.setColour (fill);
        g.fillRoundedRectangle (face, T::radiusControl);
        drawFocusRing (g, button, face);

        const float iconSide = face.getHeight() * 0.46f;
        auto icon = juce::Rectangle<float> (iconSide, iconSide).withCentre (face.getCentre());
        if (down) icon.translate (0.0f, 1.0f);
        g.setColour (playing ? juce::Colour (T::bgApp) : juce::Colour (T::fgPrimary));
        if (playing)
        {
            const float barWidth = juce::jmax (2.0f, icon.getWidth() * 0.22f);
            const float gap = juce::jmax (2.0f, icon.getWidth() * 0.16f);
            const float pairWidth = barWidth * 2.0f + gap;
            const float left = icon.getCentreX() - pairWidth * 0.5f;
            g.fillRoundedRectangle ({ left, icon.getY(), barWidth, icon.getHeight() }, 1.0f);
            g.fillRoundedRectangle ({ left + barWidth + gap, icon.getY(),
                                       barWidth, icon.getHeight() }, 1.0f);
        }
        else
        {
            juce::Path triangle;
            triangle.startNewSubPath (icon.getX() + icon.getWidth() * 0.18f, icon.getY());
            triangle.lineTo (icon.getRight(), icon.getCentreY());
            triangle.lineTo (icon.getX() + icon.getWidth() * 0.18f, icon.getBottom());
            triangle.closeSubPath();
            g.fillPath (triangle);
        }
    }

    // Clean button text: medium-weight, fg-primary (accent when toggled on), padded.
    void drawButtonText (juce::Graphics& g, juce::TextButton& b, bool over, bool down) override
    {
        using namespace stemdeck::palette;
        const bool on = b.getToggleState();

        if (b.getProperties().getWithDefault ("playIcon", false))
        {
            auto icon = b.getLocalBounds().toFloat().reduced (
                juce::jmax (5.0f, (float) b.getHeight() * 0.28f));
            if (down) icon.translate (0.0f, 1.0f);
            g.setColour (on ? juce::Colour (T::bgApp) : juce::Colour (T::fgPrimary));
            if (on)
            {
                const float barWidth = juce::jmax (2.0f, icon.getWidth() * 0.22f);
                const float gap = juce::jmax (2.0f, icon.getWidth() * 0.16f);
                const float pairWidth = barWidth * 2.0f + gap;
                const float left = icon.getCentreX() - pairWidth * 0.5f;
                g.fillRoundedRectangle ({ left, icon.getY(), barWidth, icon.getHeight() }, 1.0f);
                g.fillRoundedRectangle ({ left + barWidth + gap, icon.getY(),
                                           barWidth, icon.getHeight() }, 1.0f);
            }
            else
            {
                juce::Path triangle;
                triangle.startNewSubPath (icon.getX() + icon.getWidth() * 0.18f, icon.getY());
                triangle.lineTo (icon.getRight(), icon.getCentreY());
                triangle.lineTo (icon.getX() + icon.getWidth() * 0.18f, icon.getBottom());
                triangle.closeSubPath();
                g.fillPath (triangle);
            }
            return;
        }

        // A drawn gear: the font's "\u2699" rendered at about 8 px, too small to read
        // as settings in a 42 px button.
        if (b.getProperties().getWithDefault ("gearIcon", false))
        {
            auto r = b.getLocalBounds().toFloat().withSizeKeepingCentre (18.0f, 18.0f);
            if (down) r.translate (0.0f, 1.0f);
            const auto c = r.getCentre();
            juce::Path gear;
            constexpr int teeth = 8;
            const float outer = 9.0f, inner = 6.6f;
            for (int i = 0; i < teeth * 4; ++i)
            {
                // Each tooth: two points on the outer radius, two on the inner one.
                const float a = juce::MathConstants<float>::twoPi * ((float) i - 1.5f) / (float) (teeth * 4);
                const float rad = (i % 4 == 0 || i % 4 == 1) ? outer : inner;
                const juce::Point<float> p (c.x + rad * std::sin (a), c.y - rad * std::cos (a));
                if (i == 0) gear.startNewSubPath (p); else gear.lineTo (p);
            }
            gear.closeSubPath();
            gear.addEllipse (juce::Rectangle<float> (5.6f, 5.6f).withCentre (c));
            gear.setUsingNonZeroWinding (false);
            g.setColour (juce::Colour (T::fgPrimary).withAlpha (b.isEnabled() ? 1.0f : 0.4f));
            g.fillPath (gear);
            return;
        }

        if (b.getProperties().getWithDefault ("sourceHero", false))
        {
            g.setColour (juce::Colour (T::selected).withAlpha (
                b.isEnabled() ? (over || down ? 1.0f : 0.92f) : 0.35f));
            g.setFont (T::ui (32.0f, false));
            auto textBounds = b.getLocalBounds();
            if (down) textBounds.translate (0, 1);
            g.drawText (b.getButtonText(), textBounds, juce::Justification::centred);
            return;
        }

        // Segmented-control tabs carry state in the CHIP, so their text stays neutral
        // (fg-primary active / fg-tertiary inactive, medium weight when active) per
        // the reference. They also set their own text colours, which the general path
        // below ignores in favour of a hardcoded accent.
        if (b.getProperties().getWithDefault ("segTab", false))
        {
            g.setFont (juce::FontOptions (T::tBody, on ? juce::Font::bold : juce::Font::plain));
            g.setColour (b.findColour (on ? juce::TextButton::textColourOnId
                                          : juce::TextButton::textColourOffId)
                          .withMultipliedAlpha (b.isEnabled() ? 1.0f : 0.4f));
            g.drawFittedText (b.getButtonText(), b.getLocalBounds(), juce::Justification::centred, 1);
            return;
        }

        const auto role = b.getProperties().getWithDefault ("buttonRole", juce::var()).toString();
        const bool isRecord  = role == "record";
        const bool isPrimary = role == "primary";
        const bool isDanger  = role == "danger";
        const bool isPositive = role == "positive";
        const bool isSync    = role == "sync";
        const bool isAuto    = role == "auto";
        const bool isSafe    = role == "safe";
        auto semantic = b.findColour (juce::TextButton::buttonOnColourId);
        if (semantic.isTransparent()) semantic = getAccent();
        semantic = semantic.withAlpha (1.0f);
        if (isRecord || isDanger) semantic = juce::Colour (T::meterHot);
        else if (isPrimary)       semantic = juce::Colour (T::selected);
        else if (isPositive)      semantic = juce::Colour (T::signal);
        else if (isSync)          semantic = juce::Colour (T::deckA);
        else if (isAuto || isSafe) semantic = juce::Colour (T::warn);

        const float fs = juce::jlimit (11.0f, 13.0f, (float) b.getHeight() * 0.46f);
        g.setFont (T::ui (fs, on || isRecord || isPrimary || isSync || isAuto || isSafe));
        auto text = juce::Colour (kTextPrimary);
        if (on && isRecord) text = juce::Colours::white;
        else if (on || isRecord || isPrimary || isDanger || isPositive || isSync || isAuto || isSafe)
            text = isRecord ? juce::Colours::white.withAlpha (0.96f) : T::emphasise (semantic, 0.12f);
        if (isPrimary) text = juce::Colour (T::bgApp);
        if (role == "bar")        text = juce::Colour (T::barText);
        if (role == "barPrimary") text = juce::Colour (T::blockInk);
        if (! b.isEnabled())
            text = juce::Colour ((role == "bar" || role == "barPrimary") ? T::barTextDim : T::fgMuted);
        else
            text = text.withMultipliedAlpha (over || down ? 1.0f : 0.94f);
        auto textBounds = b.getLocalBounds().reduced (8, 0);
        if (down) textBounds.translate (0, 1);
        g.setColour (text);
        auto symbol = b.getProperties().getWithDefault ("buttonIcon", juce::var()).toString();
        if (symbol.isEmpty() && isRecord) symbol = "record";
        if (symbol.isNotEmpty() && textBounds.getWidth() >= 44)
        {
            auto icon = textBounds.removeFromLeft (14).withSizeKeepingCentre (12, 12);
            drawSemanticIcon (g, icon.toFloat(), symbol,
                              text);
            textBounds.removeFromLeft (4);
            g.drawFittedText (b.getButtonText(), textBounds, juce::Justification::centredLeft, 1);
        }
        else
        {
            g.drawFittedText (b.getButtonText(), textBounds, juce::Justification::centred, 1);
        }
    }

private:
    static void drawFocusRing (juce::Graphics& g, juce::Component& component,
                               juce::Rectangle<float> bounds)
    {
        if (! component.isEnabled() || ! component.hasKeyboardFocus (true)) return;
        g.setColour (stemdeck::tokens::c (stemdeck::tokens::selected));
        g.drawRoundedRectangle (bounds.reduced (1.5f), stemdeck::tokens::radiusControl, 2.0f);
    }

    static void drawSemanticIcon (juce::Graphics& g, juce::Rectangle<float> bounds,
                                  const juce::String& symbol, juce::Colour colour)
    {
        const auto r = bounds.reduced (1.0f);
        g.setColour (colour);
        if (symbol == "record")
        {
            g.fillEllipse (r.reduced (1.0f));
            return;
        }
        if (symbol == "safe")
        {
            juce::Path shield;
            shield.startNewSubPath (r.getCentreX(), r.getY());
            shield.lineTo (r.getRight(), r.getY() + r.getHeight() * 0.22f);
            shield.lineTo (r.getRight() - 1.0f, r.getCentreY() + 1.0f);
            shield.quadraticTo (r.getCentreX(), r.getBottom(), r.getX() + 1.0f, r.getCentreY() + 1.0f);
            shield.lineTo (r.getX(), r.getY() + r.getHeight() * 0.22f);
            shield.closeSubPath();
            g.strokePath (shield, juce::PathStrokeType (1.4f, juce::PathStrokeType::curved,
                                                        juce::PathStrokeType::rounded));
            return;
        }
        if (symbol == "magic")
        {
            juce::Path star;
            star.startNewSubPath (r.getCentreX(), r.getY());
            star.lineTo (r.getCentreX() + 1.5f, r.getCentreY() - 1.5f);
            star.lineTo (r.getRight(), r.getCentreY());
            star.lineTo (r.getCentreX() + 1.5f, r.getCentreY() + 1.5f);
            star.lineTo (r.getCentreX(), r.getBottom());
            star.lineTo (r.getCentreX() - 1.5f, r.getCentreY() + 1.5f);
            star.lineTo (r.getX(), r.getCentreY());
            star.lineTo (r.getCentreX() - 1.5f, r.getCentreY() - 1.5f);
            star.closeSubPath();
            g.fillPath (star);
            return;
        }

        // Two clean opposing arrows communicate global sync without relying on a
        // font glyph, so it renders identically on macOS and Windows.
        juce::Path arrows;
        arrows.startNewSubPath (r.getX() + 1.0f, r.getCentreY() - 2.0f);
        arrows.lineTo (r.getRight() - 2.0f, r.getCentreY() - 2.0f);
        arrows.lineTo (r.getRight() - 4.5f, r.getY() + 1.0f);
        arrows.startNewSubPath (r.getRight() - 1.0f, r.getCentreY() + 2.0f);
        arrows.lineTo (r.getX() + 2.0f, r.getCentreY() + 2.0f);
        arrows.lineTo (r.getX() + 4.5f, r.getBottom() - 1.0f);
        g.strokePath (arrows, juce::PathStrokeType (1.5f, juce::PathStrokeType::curved,
                                                    juce::PathStrokeType::rounded));
    }

    // Neutral handle separates the draggable object from the coloured value.
    // Two flat fills replace the miniature bevel and grip decoration.
    static void drawFaderCap (juce::Graphics& g, juce::Rectangle<float> cap, juce::Colour)
    {
        g.setColour (stemdeck::tokens::c (stemdeck::tokens::fgPrimary));
        g.fillRoundedRectangle (cap, 2.0f);
    }

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (StemDeckLookAndFeel)

private:
    static constexpr int menuInset = 28;   // room for the tick
};

namespace stemdeck
{
// A menu takes its look from whoever opens it, or JUCE's default (dark slate, another
// font) if nobody says, so every desktop menu is shown through inBlocksLook. One look for
// all open editors; each editor holds it (MainPluginEditor::menuLook), so it outlives
// their menus.
struct BlocksMenuLook { StemDeckLookAndFeel look; };

inline juce::PopupMenu& inBlocksLook (juce::PopupMenu& menu)
{
    juce::SharedResourcePointer<BlocksMenuLook> shared;
    menu.setLookAndFeel (&shared->look);
    return menu;
}
}
