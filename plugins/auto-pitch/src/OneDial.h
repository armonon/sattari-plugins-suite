#pragma once

// =============================================================================
//  One Dial — the main Auto Pitch / POLY view.
//
//  Amount in the middle, the twelve notes around it, and one honest line of
//  live readout. Nothing here owns state: the editor pushes the current key,
//  note mask and detector snapshot in, and the callbacks go back to parameters.
// =============================================================================

#include "StringsUI.h"

#include <array>

namespace tuning
{
inline const std::array<const char*, 12> noteNames { "C","C#","D","D#","E","F","F#","G","G#","A","A#","B" };
inline const juce::StringArray& scaleNames()
{
    static const juce::StringArray names {
        "Major", "Minor", "Chromatic", "Dorian", "Phrygian", "Lydian",
        "Mixolydian", "Locrian", "Harmonic Minor", "Melodic Minor",
        "Major Pentatonic", "Minor Pentatonic", "Blues" };
    return names;
}
// Mirrors the processor's stable scale-index table.
inline constexpr std::array<unsigned short, 13> scaleMasks {
    (1u<<0)|(1u<<2)|(1u<<4)|(1u<<5)|(1u<<7)|(1u<<9)|(1u<<11),
    (1u<<0)|(1u<<2)|(1u<<3)|(1u<<5)|(1u<<7)|(1u<<8)|(1u<<10),
    0x0fffu,
    (1u<<0)|(1u<<2)|(1u<<3)|(1u<<5)|(1u<<7)|(1u<<9)|(1u<<10),
    (1u<<0)|(1u<<1)|(1u<<3)|(1u<<5)|(1u<<7)|(1u<<8)|(1u<<10),
    (1u<<0)|(1u<<2)|(1u<<4)|(1u<<6)|(1u<<7)|(1u<<9)|(1u<<11),
    (1u<<0)|(1u<<2)|(1u<<4)|(1u<<5)|(1u<<7)|(1u<<9)|(1u<<10),
    (1u<<0)|(1u<<1)|(1u<<3)|(1u<<5)|(1u<<6)|(1u<<8)|(1u<<10),
    (1u<<0)|(1u<<2)|(1u<<3)|(1u<<5)|(1u<<7)|(1u<<8)|(1u<<11),
    (1u<<0)|(1u<<2)|(1u<<3)|(1u<<5)|(1u<<7)|(1u<<9)|(1u<<11),
    (1u<<0)|(1u<<2)|(1u<<4)|(1u<<7)|(1u<<9),
    (1u<<0)|(1u<<3)|(1u<<5)|(1u<<7)|(1u<<10),
    (1u<<0)|(1u<<3)|(1u<<5)|(1u<<6)|(1u<<7)|(1u<<10)
};
inline int pitchClass (int midi) noexcept { return ((midi % 12) + 12) % 12; }
inline bool inScale (int pc, int root, int scale) noexcept
{
    const int degree = pitchClass (pc - root);
    return (scaleMasks[(size_t) juce::jlimit (0, (int) scaleMasks.size() - 1, scale)] & (1u << degree)) != 0;
}
inline juce::String noteName (int midi)
{
    return midi < 0 ? juce::String ("-")
                    : juce::String (noteNames[(size_t) pitchClass (midi)]) + juce::String (midi / 12 - 1);
}
inline juce::String signedCents (float cents)
{
    const int c = juce::roundToInt (cents);
    return (c > 0 ? "+" : "") + juce::String (c) + " ct";
}
} // namespace tuning

// -----------------------------------------------------------------------------
//  One note on the ring: a real button, so it has a name, focus and Space/Return.
// -----------------------------------------------------------------------------
class NoteButton final : public juce::Button
{
public:
    explicit NoteButton (int pitchClassToUse) : juce::Button ({}), pc (pitchClassToUse)
    {
        setToggleable (true);
        setWantsKeyboardFocus (true);
        setMouseClickGrabsKeyboardFocus (false);
        setMouseCursor (juce::MouseCursor::PointingHandCursor);
        getProperties().set ("parameterButton", true);
        update (0, 2, true, false, true);
    }

    std::function<void (int pc, bool setRoot)> onPick;

    void update (int root, int scale, bool allowed, bool isSung, bool force = false)
    {
        const bool key = tuning::inScale (pc, root, scale), tonic = pc == tuning::pitchClass (root);
        if (getToggleState() != allowed) setToggleState (allowed, juce::dontSendNotification);   // ignored while disabled
        if (! force && key == inKey && tonic == isRoot && isSung == sung && allowed == isAllowed) return;
        inKey = key; isRoot = tonic; sung = isSung; isAllowed = allowed;
        setTitle (juce::String (tuning::noteNames[(size_t) pc]).replace ("#", " sharp")
                  + (isRoot ? ", key root" : inKey ? ", in key" : ", outside the key")
                  + (! allowed ? ", skipped" : inKey ? ", allowed" : ", not a target"));
        repaint();
    }

    bool isSung() const noexcept { return sung; }

    bool hitTest (int x, int y) override
    {
        return getLocalBounds().toFloat().getCentre().getDistanceFrom ({ (float) x, (float) y }) <= 0.5f * (float) getWidth();
    }

    void clicked (const juce::ModifierKeys& mods) override { if (onPick) onPick (pc, mods.isShiftDown()); }

    // Allowed: a solid ring in the accent. Root: two rings. Sung: filled. Anything
    // that is not a target is a dotted ring with a quiet letter, like its lane in
    // the Lens; a key note skipped by hand also has its string cut at two corners.
    void paintButton (juce::Graphics& g, bool over, bool down) override
    {
        const auto r = getLocalBounds().toFloat().reduced (1.5f);
        const auto c = r.getCentre();
        const float radius = r.getWidth() * 0.5f;
        const bool target = inKey && isAllowed, filled = sung && isAllowed;
        g.setColour (filled ? strings::accent : down ? strings::raised.brighter (0.12f) : over ? strings::raised : strings::body);
        g.fillEllipse (r);
        if (target || filled)
        {
            g.setColour (strings::accent);
            g.drawEllipse (r.reduced (0.8f), over ? 2.2f : 1.6f);
            if (isRoot)
            {
                g.setColour (filled ? strings::body : strings::accent);
                g.drawEllipse (r.reduced (5.0f), 1.4f);
            }
        }
        else
        {
            // Strong enough to see at 1x (3:1), still broken and colourless beside an allowed note.
            // Sung all the same, it takes the accent; the key's root keeps its second ring.
            const auto weak = strings::line.interpolatedWith (strings::quiet, 0.45f);
            g.setColour (sung ? strings::accent : over ? strings::text : weak);
            const int dots = juce::roundToInt (juce::MathConstants<float>::twoPi * radius / 6.0f);
            const float gap = juce::MathConstants<float>::twoPi / (float) dots;
            juce::Path ring;
            for (int i = 0; i < dots; ++i)
                ring.addCentredArc (c.x, c.y, radius - 0.8f, radius - 0.8f, 0.0f, gap * (float) i, gap * ((float) i + 0.56f), true);
            g.strokePath (ring, juce::PathStrokeType (1.8f));
            if (isRoot)
            {
                g.setColour (weak);
                g.drawEllipse (r.reduced (5.0f), 1.2f);
            }
            if (! isAllowed)
            {
                g.setColour (strings::quiet);
                for (const float side : { -1.0f, 1.0f })
                {
                    const juce::Point<float> way (0.7071f * side, -0.7071f * side);
                    g.drawLine ({ c + way * (radius * 0.70f), c + way * radius }, 2.0f);
                }
            }
        }
        g.setColour (filled ? strings::body : target ? strings::text : strings::quiet);
        g.setFont (strings::font (juce::jlimit (15.0f, 23.0f, r.getHeight() * 0.40f), target || filled ? strings::Weight::medium : strings::Weight::book));
        g.drawText (tuning::noteNames[(size_t) pc], r, juce::Justification::centred, false);
    }

private:
    const int pc;
    bool inKey = false, isRoot = false, sung = false, isAllowed = true;
};

// -----------------------------------------------------------------------------
//  Amount dial + note ring + live line.
// -----------------------------------------------------------------------------
class OneDial final : public juce::Component
{
public:
    explicit OneDial (strings::Slider& amountSlider) : amount (amountSlider)
    {
        setFocusContainerType (FocusContainerType::none);
        amount.getProperties().set (strings::roleId, "dial");
        amount.getProperties().set (strings::overlapOkId, true);
        amount.setTitle ("Amount");
        addAndMakeVisible (amount);
        for (int pc = 0; pc < 12; ++pc)
        {
            notes[(size_t) pc] = std::make_unique<NoteButton> (pc);
            auto& n = *notes[(size_t) pc];
            n.getProperties().set (strings::overlapOkId, true);
            n.onPick = [this] (int note, bool root) { if (root) { if (onSetRoot) onSetRoot (note); } else if (onToggleNote) onToggleNote (note); };
            n.setTooltip ("Click to allow or skip this note. Shift-click makes it the key root.");
            addAndMakeVisible (n);
        }
        overlay.setInterceptsMouseClicks (false, false);
        overlay.owner = this;
        addAndMakeVisible (overlay);
    }

    std::function<void (int)> onToggleNote, onSetRoot;

    void setKey (int root, int scale, int mask, int sungMidi)
    {
        for (int pc = 0; pc < 12; ++pc)
            notes[(size_t) pc]->update (root, scale, ((mask >> pc) & 1) != 0,
                                        sungMidi >= 0 && tuning::pitchClass (sungMidi) == pc);
    }

    // `live` colours the line as a measurement; otherwise it is a status note.
    void setReadout (const juce::String& newLine, bool isLive)
    {
        if (newLine == line && isLive == live) return;
        line = newLine; live = isLive;
        overlay.repaint (overlay.lineArea());
    }

    // Normally "AMOUNT"; says so when another control overrides the dial.
    void setHeading (const juce::String& text)
    {
        if (text == heading) return;
        heading = text;
        overlay.repaint (overlay.headingArea());
    }

    // Correction switched off: the dial says so in place of the number it is not using.
    void setOff (bool isOff)
    {
        if (isOff == off) return;
        off = isOff;
        if (off) amount.getProperties().set (strings::valueHiddenId, true);
        else     amount.getProperties().remove (strings::valueHiddenId);
        amount.repaint();
        overlay.repaint();
    }
    bool isOff() const noexcept { return off; }

    void setNotesActive (bool on)
    {
        for (auto& n : notes)
            if (n->isEnabled() != on) { n->setEnabled (on); n->setAlpha (on ? 1.0f : 0.5f); }
    }

    void resized() override
    {
        const auto area = getLocalBounds();
        const float size = (float) juce::jmin (area.getWidth(), area.getHeight());
        const auto centre = area.toFloat().getCentre();
        const float noteSize = juce::jlimit (34.0f, 56.0f, size * 0.088f);
        const float ring = size * 0.5f - noteSize * 0.5f - 1.0f;
        for (int pc = 0; pc < 12; ++pc)
        {
            const float a = juce::MathConstants<float>::twoPi * (float) pc / 12.0f;
            notes[(size_t) pc]->setBounds (juce::Rectangle<float> (noteSize, noteSize)
                .withCentre ({ centre.x + ring * std::sin (a), centre.y - ring * std::cos (a) }).toNearestInt());
        }
        const int dial = (int) (2.0f * (ring - noteSize * 0.5f - 1.0f));
        amount.setBounds (juce::Rectangle<int> (dial, dial).withCentre (area.getCentre()));
        overlay.setBounds (amount.getBounds());
    }

private:
    struct Overlay final : juce::Component
    {
        juce::Rectangle<int> row (float y, float h) const
        {
            const float s = (float) getWidth();
            return juce::Rectangle<float> (s * 0.60f, h).withCentre ({ s * 0.5f, s * y }).toNearestInt();
        }
        juce::Rectangle<int> headingArea() const { return row (0.335f, 24.0f); }
        juce::Rectangle<int> lineArea() const    { return row (0.665f, 34.0f); }

        void paint (juce::Graphics& g) override
        {
            const float s = (float) getWidth();
            const float alpha = owner->amount.isEnabled() ? 1.0f : 0.6f;
            if (owner->off)
            {
                g.setColour (strings::text);
                g.setFont (strings::font (juce::jlimit (40.0f, 170.0f, s * 0.245f), strings::Weight::light).withExtraKerningFactor (-0.03f));
                g.drawText ("Off", getLocalBounds().withSizeKeepingCentre (getWidth() * 62 / 100, getHeight() * 36 / 100), juce::Justification::centred, false);
            }
            g.setColour (strings::quiet.withMultipliedAlpha (owner->off ? 1.0f : alpha));
            g.setFont (strings::font (juce::jlimit (12.0f, 18.0f, s * 0.031f), strings::Weight::medium).withExtraKerningFactor (0.22f));
            g.drawFittedText (owner->heading, headingArea(), juce::Justification::centred, 1, 0.7f);
            g.setColour (owner->live ? strings::accent : owner->off ? strings::text : strings::quiet);
            const float size = juce::jlimit (14.5f, 26.0f, s * 0.040f);
            g.setFont (owner->live ? strings::digits (size, strings::Weight::book) : strings::font (size));
            g.drawFittedText (owner->line, lineArea(), juce::Justification::centred, 1, 0.7f);
            // Beside the two ends of the rings.
            const strings::DialShape d (s);
            const float endAngle = 0.8f * juce::MathConstants<float>::pi;
            const float x = 0.5f * (d.outer + d.inner) * std::sin (endAngle), y = -0.5f * (d.outer + d.inner) * std::cos (endAngle);
            g.setColour (strings::quiet.withMultipliedAlpha (alpha));
            g.setFont (strings::font (juce::jlimit (13.0f, 16.0f, s * 0.030f)));
            for (const float side : { -1.0f, 1.0f })
                g.drawText (side < 0.0f ? "Off" : "Full", juce::Rectangle<float> (44.0f, 18.0f).withCentre ({ s * 0.5f + side * (x - 26.0f), s * 0.5f + y + 12.0f }),
                            juce::Justification::centred, false);
        }
        OneDial* owner = nullptr;
    };

    strings::Slider& amount;
    std::array<std::unique_ptr<NoteButton>, 12> notes;
    Overlay overlay;
    juce::String line;
    juce::String heading { "AMOUNT" };
    bool live = false, off = false;
};

// -----------------------------------------------------------------------------
//  Character tile: name + one line of what it does. Selection is pushed in.
// -----------------------------------------------------------------------------
class CharacterTile final : public juce::Button
{
public:
    CharacterTile (juce::String n, juce::String h) : juce::Button (n), name (std::move (n)), hint (std::move (h))
    {
        setToggleable (true);
        setWantsKeyboardFocus (true);
        setMouseClickGrabsKeyboardFocus (false);
        setMouseCursor (juce::MouseCursor::PointingHandCursor);
        setTitle (name);
        setDescription (hint);
        getProperties().set ("parameterButton", true);
    }

    void paintButton (juce::Graphics& g, bool over, bool down) override
    {
        const bool on = getToggleState();
        const auto all = getLocalBounds().toFloat();
        const float foot = all.getBottom() - 13.0f;
        strings::plate (g, all.reduced (1.0f), { on, isEnabled(), over, down }, on ? strings::raised : strings::plot);
        if (on) strings::ring (g, 12.0f, all.getRight() - 12.0f, foot, isEnabled(), 6.0f, 4);

        auto inner = all.reduced (12.0f, 0.0f).withBottom (on ? foot - 7.0f : all.getBottom() - 7.0f);
        const auto small = strings::font (13.5f);
        const bool wraps = juce::GlyphArrangement::getStringWidth (small, hint) > inner.getWidth();
        const float total = 28.0f + (wraps ? 34.0f : 18.0f);
        inner = inner.withTrimmedTop (juce::jmax (0.0f, (inner.getHeight() - total) * 0.5f));
        g.setColour (on ? strings::accent : strings::text);
        g.setFont (strings::font (wraps ? 21.0f : 24.0f));
        g.drawText (name, inner.removeFromTop (28.0f), juce::Justification::centredLeft, true);
        g.setColour (on ? strings::text : strings::quiet);
        g.setFont (small);
        if (! wraps) { g.drawText (hint, inner.removeFromTop (18.0f), juce::Justification::centredLeft, true); return; }
        // Two lines, broken where they balance.
        const auto words = juce::StringArray::fromTokens (hint, false);
        juce::String first, rest = hint;
        for (const auto& w : words)
        {
            if (first.length() >= hint.length() / 2) break;
            first << (first.isEmpty() ? "" : " ") << w;
            rest = hint.substring (first.length()).trimStart();
        }
        g.drawText (first, inner.removeFromTop (17.0f), juce::Justification::centredLeft, true);
        g.drawText (rest,  inner.removeFromTop (17.0f), juce::Justification::centredLeft, true);
    }

private:
    const juce::String name, hint;
};
