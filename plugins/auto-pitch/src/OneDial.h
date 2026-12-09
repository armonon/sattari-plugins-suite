#pragma once

// =============================================================================
//  One Dial — the main Auto Pitch / POLY view.
//
//  Amount in the middle, the twelve notes around it, and one honest line of
//  live readout. Nothing here owns state: the editor pushes the current key,
//  note mask and detector snapshot in, and the callbacks go back to parameters.
// =============================================================================

#include "GraphiteUI.h"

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

    void paintButton (juce::Graphics& g, bool over, bool down) override
    {
        const auto accent = findColour (juce::Slider::rotarySliderFillColourId);
        const bool allowed = isAllowed;
        auto r = getLocalBounds().toFloat().reduced (2.0f);
        const bool filled = sung && allowed;
        g.setColour (filled ? accent : down ? graphite::raised.brighter (0.1f) : over ? graphite::raised : graphite::background);
        g.fillEllipse (r);
        const bool target = inKey && allowed;
        g.setColour (target || sung ? accent : over ? graphite::edge.brighter (0.25f) : graphite::edge);
        g.drawEllipse (r.reduced (isRoot ? 1.0f : 0.5f), isRoot ? 2.5f : 1.25f);
        g.setColour (filled ? graphite::background : target ? graphite::text : graphite::muted);
        g.setFont (graphite::font (juce::jlimit (12.0f, 19.0f, r.getHeight() * 0.40f), true));
        g.drawText (tuning::noteNames[(size_t) pc], r, juce::Justification::centred, false);
        if (! allowed)
        {
            const float d = r.getWidth() * 0.30f;
            g.setColour (graphite::danger);
            g.drawLine (r.getCentreX() - d, r.getCentreY() + d, r.getCentreX() + d, r.getCentreY() - d, 1.6f);
        }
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
    explicit OneDial (graphite::Slider& amountSlider) : amount (amountSlider)
    {
        setFocusContainerType (FocusContainerType::none);
        amount.getProperties().set (graphite::roleId, "dial");
        amount.getProperties().set (graphite::overlapOkId, true);
        amount.setTitle ("Amount");
        addAndMakeVisible (amount);
        for (int pc = 0; pc < 12; ++pc)
        {
            notes[(size_t) pc] = std::make_unique<NoteButton> (pc);
            auto& n = *notes[(size_t) pc];
            n.getProperties().set (graphite::overlapOkId, true);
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
        overlay.repaint();
    }

    // Normally "AMOUNT"; says so when another control overrides the dial.
    void setHeading (const juce::String& text)
    {
        if (text == heading) return;
        heading = text;
        overlay.repaint();
    }

    void setNotesActive (bool on)
    {
        for (auto& n : notes)
            if (n->isEnabled() != on) { n->setEnabled (on); n->setAlpha (on ? 1.0f : 0.45f); }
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
        const int dial = (int) (2.0f * (ring - noteSize * 0.5f - 8.0f));
        amount.setBounds (juce::Rectangle<int> (dial, dial).withCentre (area.getCentre()));
        overlay.setBounds (amount.getBounds());
    }

private:
    struct Overlay final : juce::Component
    {
        void paint (juce::Graphics& g) override
        {
            const auto r = getLocalBounds().toFloat();
            const float s = r.getWidth();
            const float alpha = owner->amount.isEnabled() ? 1.0f : 0.5f;
            auto row = [&] (float y, float h) { return juce::Rectangle<float> (s * 0.64f, h).withCentre ({ s * 0.5f, s * y }); };
            g.setColour (graphite::muted.withMultipliedAlpha (alpha));
            g.setFont (graphite::font (juce::jlimit (11.0f, 15.0f, s * 0.034f), true).withExtraKerningFactor (0.12f));
            g.drawFittedText (owner->heading, row (0.335f, 20.0f).toNearestInt(), juce::Justification::centred, 1, 0.8f);
            g.setColour (owner->live ? findColour (juce::Slider::rotarySliderFillColourId) : graphite::muted);
            g.setFont (owner->live ? graphite::mono (juce::jlimit (14.0f, 22.0f, s * 0.048f))
                                   : graphite::font (juce::jlimit (12.5f, 16.0f, s * 0.038f)));
            g.drawFittedText (owner->line, row (0.665f, 26.0f).toNearestInt(), juce::Justification::centred, 1, 0.75f);
            g.setColour (graphite::muted.withMultipliedAlpha (alpha));
            g.setFont (graphite::font (juce::jlimit (11.5f, 14.0f, s * 0.034f)));
            g.drawText ("Off",  juce::Rectangle<float> (60.0f, 18.0f).withCentre ({ s * 0.29f, s * 0.925f }), juce::Justification::centred, false);
            g.drawText ("Full", juce::Rectangle<float> (60.0f, 18.0f).withCentre ({ s * 0.71f, s * 0.925f }), juce::Justification::centred, false);
        }
        OneDial* owner = nullptr;
    };

    graphite::Slider& amount;
    std::array<std::unique_ptr<NoteButton>, 12> notes;
    Overlay overlay;
    juce::String line;
    juce::String heading { "AMOUNT" };
    bool live = false;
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
        const auto accent = findColour (juce::Slider::rotarySliderFillColourId);
        auto r = getLocalBounds().toFloat().reduced (0.5f);
        g.setColour (down ? graphite::background : on || over ? graphite::raised : graphite::panel);
        g.fillRoundedRectangle (r, 8.0f);
        g.setColour (on ? accent : over ? graphite::edge : graphite::hairline);
        g.drawRoundedRectangle (r, 8.0f, on ? 1.5f : 1.0f);
        auto inner = r.reduced (13.0f, 9.0f);
        const bool wraps = juce::GlyphArrangement::getStringWidth (graphite::font (12.0f), hint) * 0.85f > inner.getWidth();
        const float total = 20.0f + (wraps ? 32.0f : 16.0f);
        inner = inner.withSizeKeepingCentre (inner.getWidth(), juce::jmin (inner.getHeight(), total));
        g.setColour (graphite::text);
        g.setFont (graphite::font (15.0f, true));
        g.drawText (name, inner.removeFromTop (20.0f), juce::Justification::centredLeft, true);
        g.setColour (graphite::muted);
        g.setFont (graphite::font (12.0f));
        g.drawFittedText (hint, inner.toNearestInt(), juce::Justification::topLeft, 2, 0.85f);
    }

private:
    const juce::String name, hint;
};
