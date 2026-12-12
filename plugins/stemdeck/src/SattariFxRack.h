#pragma once

// SattariFxRack — the performance-safe insert router. Effects are always added to an
// explicit destination (master, channel/input, or an individual stem), and the full
// signal path remains visible while the rack is edited. The host supplies the target
// menu and insert actions via callbacks.

#include <juce_gui_basics/juce_gui_basics.h>
#include "DesignTokens.h"
#include "FxTargetModel.h"
#include <vector>
#include <functional>
#include <limits>

namespace stemdeck
{

class SattariFxRack : public juce::Component
{
public:
    using TargetKind = FxTargetModel::Kind;

    // Host wiring.
    std::function<int()>              getPluginCount;   // for the selected chain
    std::function<juce::String (int)> getPluginName;
    std::function<void()>             onAdd;
    std::function<void (int)>         onEdit, onRemove;
    std::function<void()>             onChainChanged;
    std::function<bool (int)>         isBypassed;      // per-insert bypass state
    std::function<void (int)>         onToggleBypass;
    std::function<void (int,int)>     onReorder;       // drag an insert to a new position
    std::function<bool()>             isChainBypassed;
    std::function<void()>             onToggleChainBypass;
    std::function<float()>            getChainMix;
    std::function<void(float)>        onChainMixChanged;
    // Called by the MASTER / CHANNEL / STEM chips and the current-target button.
    // A negative kind requests the complete target menu.
    std::function<void (int)>         onChooseTarget;

    // Target labels, chains, and kinds use matching indices. The selected CHAIN is
    // preserved when the channel list is rebuilt, so focusing another deck never
    // silently moves a user's effect destination.
    void setTargets (juce::StringArray names, juce::Array<int> chainIndices,
                     juce::Array<int> targetKinds)
    {
        targetModel.setTargets (std::move (names), std::move (chainIndices),
                                std::move (targetKinds));
        repaint();
    }
    int currentTarget() const noexcept { return targetModel.currentIndex(); }
    bool selectChain (int chainIndex)
    {
        if (! targetModel.selectChain (chainIndex)) return false;
        repaint();
        if (onChainChanged) onChainChanged();
        return true;
    }
    TargetKind currentTargetKind() const noexcept { return targetModel.currentKind(); }
    juce::String currentTargetName() const { return targetModel.currentName(); }

    SattariFxRack()
    {
        // The destination chips, breadcrumb and add slot are painted together so the
        // action always reads in signal-flow order: WHERE -> WHAT -> INSERT ORDER.
    }

    int currentChainIndex() const
    { return targetModel.currentChain(); }
    void setStatus (juce::String s) { status = std::move (s); repaint(); }

    // Everything is painted, so there are no child bounds to assign. Hit regions are
    // recorded during paint() and tested in mouseUp().
    void resized() override {}

    // Anchor for the add-FX popup menu; the slot is painted, not a component.
    juce::Rectangle<int> addSlotBounds() const noexcept { return addRect; }
    juce::Rectangle<int> targetPickerBounds() const noexcept { return targetRect; }

    // Top to bottom: where the effects sit, then each effect in the order the sound
    // passes through it, then one row to add another, then all of them at once.
    void paint (juce::Graphics& g) override
    {
        namespace T = stemdeck::tokens;
        editRects.clear(); removeRects.clear(); bypassRects.clear(); kindRects.clear();
        tileRects.clear(); insertionRects.clear(); addRect = {}; chainBypassRect = {}; chainMixRect = {};
        auto button = [&g] (juce::Rectangle<int> r, const juce::String& text, bool on)
        {
            g.setColour (T::c (on ? T::blockInk : T::blockOff));
            g.fillRoundedRectangle (r.toFloat(), T::radiusControl);
            g.setColour (T::c (on ? T::barText : T::fgPrimary));
            g.setFont (T::display (13.0f));
            g.drawFittedText (text, r.reduced (T::gap6, 0), juce::Justification::centred, 1);
        };
        auto body = getLocalBounds();

        auto kinds = body.removeFromTop (kRow);
        static const char* const names[] { "Master", "Channel", "Stem" };
        for (int i = 0; i < 3; ++i)
        {
            auto cell = kinds.removeFromLeft ((kinds.getWidth() - T::gap5 * (2 - i)) / (3 - i));
            kinds.removeFromLeft (T::gap5);
            kindRects.push_back ({ i, cell });
            button (cell, names[i], i == (int) currentTargetKind());
        }
        body.removeFromTop (T::gap5);
        targetRect = body.removeFromTop (kRow);
        button (targetRect, "Effects on: " + currentTargetName(), false);
        body.removeFromTop (T::gap10);

        auto statusRow = status.isNotEmpty() ? body.removeFromBottom (20) : juce::Rectangle<int>();
        const int count = getPluginCount ? getPluginCount() : 0;
        if (count > 0)
        {
            auto foot = body.removeFromBottom (kRow);
            body.removeFromBottom (T::gap5);
            const bool off = isChainBypassed && isChainBypassed();
            chainBypassRect = foot.removeFromLeft (juce::jmax (96, foot.getWidth() / 3));
            foot.removeFromLeft (T::gap5);
            button (chainBypassRect, off ? "All off" : "All on", ! off);
            chainMixRect = foot;
            const float mix = getChainMix ? juce::jlimit (0.0f, 1.0f, getChainMix()) : 1.0f;
            auto draw = [&] (juce::Rectangle<int> part, juce::uint32 face, juce::uint32 text)
            {
                juce::Graphics::ScopedSaveState save (g);
                juce::Path clip; clip.addRoundedRectangle (chainMixRect.toFloat(), T::radiusControl);
                g.reduceClipRegion (clip); g.reduceClipRegion (part);
                g.setColour (T::c (face)); g.fillRect (part);
                g.setColour (T::c (text)); g.setFont (T::display (13.0f));
                auto words = chainMixRect.reduced (T::gap10, 0);
                g.drawText (juce::String (juce::roundToInt (mix * 100.0f)), words.removeFromRight (36), juce::Justification::centredRight, false);
                g.drawText ("How much", words, juce::Justification::centredLeft, true);
            };
            const int edge = chainMixRect.getX() + juce::roundToInt ((float) chainMixRect.getWidth() * mix);
            draw (chainMixRect.withLeft (edge), T::blockOff, T::fgPrimary);
            draw (chainMixRect.withRight (edge), T::blockInk, T::barText);
        }

        int hidden = 0;
        for (int i = 0; i < count; ++i)
        {
            if (body.getHeight() < kRow * 2 + T::gap5) { hidden = count - i; break; }    // always leave room to add one
            insertionRects.push_back ({ i, body.withHeight (4).translated (0, -4) });
            auto row = body.removeFromTop (kRow);
            body.removeFromTop (T::gap5);
            tileRects.push_back ({ i, row });
            const bool off = isBypassed && isBypassed (i);
            auto power = row.removeFromLeft (52);   row.removeFromLeft (T::gap5);
            auto remove = row.removeFromRight (74); row.removeFromRight (T::gap5);
            auto open = row.removeFromRight (58);   row.removeFromRight (T::gap5);
            bypassRects.push_back ({ i, power }); removeRects.push_back ({ i, remove }); editRects.push_back ({ i, open });
            button (power, off ? "Off" : "On", ! off);
            g.setColour (T::c (off ? T::fgFaint : T::fgPrimary));
            g.setFont (T::display (14.0f));
            g.drawFittedText (getPluginName ? getPluginName (i) : juce::String ("Effect"), row, juce::Justification::centredLeft, 1);
            button (open, "Open", false);
            button (remove, "Remove", false);
        }
        insertionRects.push_back ({ count, body.withHeight (4).translated (0, -4) });
        if (dragFrom >= 0 && dragInsert >= 0)
            for (const auto& [index, rect] : insertionRects)
                if (index == dragInsert) { g.setColour (T::c (T::blockInk)); g.fillRect (rect); }

        addRect = body.removeFromTop (kRow);
        if (addRect.getHeight() >= kRow)
        {
            juce::Path outline, dashed;
            outline.addRoundedRectangle (addRect.toFloat().reduced (1.0f), T::radiusControl);
            const float dash[] { 5.0f, 4.0f };
            juce::PathStrokeType (1.5f).createDashedStroke (dashed, outline, dash, 2);
            g.setColour (T::c (T::fgFaint)); g.fillPath (dashed);
            g.setColour (T::c (T::fgPrimary)); g.setFont (T::display (13.0f));
            g.drawText (count == 0 ? "Add the first effect" : "Add an effect", addRect, juce::Justification::centred, false);
        }
        else addRect = {};
        if (hidden > 0)
        {
            g.setColour (T::c (T::fgMuted)); g.setFont (T::ui (T::tSmall));
            g.drawText (juce::String (hidden) + (hidden == 1 ? " more effect" : " more effects") + " than fit. Make the window taller.",
                        body, juce::Justification::centredTop, true);
        }
        g.setColour (T::c (T::fgMuted)); g.setFont (T::ui (T::tSmall));
        g.drawText (status, statusRow, juce::Justification::centredLeft, true);
    }

    void mouseDown (const juce::MouseEvent& e) override
    {
        dragFrom = -1;
        dragInsert = -1;
        adjustingChainMix = chainMixRect.contains (e.getPosition());
        if (adjustingChainMix)
        {
            updateChainMixFromX (e.x);
            return;
        }
        for (const auto& [i, rect] : tileRects)
            if (rect.contains (e.getPosition())) { dragFrom = i; break; }
    }

    void mouseDrag (const juce::MouseEvent& e) override
    {
        if (adjustingChainMix)
        {
            updateChainMixFromX (e.x);
            return;
        }
        if (dragFrom < 0 || e.getDistanceFromDragStart() <= 5) return;
        int best = -1;
        int distance = std::numeric_limits<int>::max();
        for (const auto& [index, rect] : insertionRects)
        {
            const int d = std::abs (e.y - rect.getCentreY());
            if (d < distance) { distance = d; best = index; }
        }
        if (best != dragInsert) { dragInsert = best; repaint(); }
    }

    void mouseUp (const juce::MouseEvent& e) override
    {
        const auto p = e.getPosition();
        if (adjustingChainMix) { adjustingChainMix = false; updateChainMixFromX (e.x); return; }

        // A dragged tile has a visible insertion gap. Dropping outside the rack is
        // an explicit remove gesture, so an effect can be thrown out with one gesture.
        if (dragFrom >= 0 && e.getDistanceFromDragStart() > 6)
        {
            const int from = dragFrom;
            dragFrom = -1;
            if (! getLocalBounds().expanded (10).contains (p))
            { if (onRemove) onRemove (from); dragInsert = -1; repaint(); return; }
            int to = dragInsert;
            if (to > from) --to;
            dragInsert = -1;
            if (to >= 0 && to != from && onReorder) onReorder (from, to);
            repaint();
            return;
        }
        dragFrom = -1; dragInsert = -1;

        for (const auto& [i, rect] : kindRects)
            if (rect.contains (p) && onChooseTarget) { onChooseTarget (i); return; }
        if (targetRect.contains (p) && onChooseTarget) { onChooseTarget (-1); return; }
        for (const auto& [i, rect] : bypassRects) if (rect.contains (p) && onToggleBypass) { onToggleBypass (i); repaint(); return; }
        for (const auto& [i, rect] : editRects)   if (rect.contains (p) && onEdit)   { onEdit (i);   return; }
        for (const auto& [i, rect] : removeRects) if (rect.contains (p) && onRemove) { onRemove (i); return; }
        if (chainBypassRect.contains (p) && onToggleChainBypass) { onToggleChainBypass(); repaint(); return; }
        if (! addRect.isEmpty() && addRect.contains (p) && onAdd) { onAdd(); return; }
    }

private:
    static constexpr int kRow = 38;
    void updateChainMixFromX (int x)
    {
        if (chainMixRect.isEmpty() || ! onChainMixChanged) return;
        onChainMixChanged (juce::jlimit (0.0f, 1.0f,
            (float) (x - chainMixRect.getX()) / (float) juce::jmax (1, chainMixRect.getWidth())));
        repaint();
    }

    juce::String status;
    std::vector<std::pair<int, juce::Rectangle<int>>> editRects, removeRects, bypassRects,
        tileRects, kindRects, insertionRects;
    juce::Rectangle<int> addRect, targetRect, chainBypassRect, chainMixRect;
    FxTargetModel targetModel;
    int dragFrom = -1, dragInsert = -1;
    bool adjustingChainMix = false;
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (SattariFxRack)
};

// A window hosting a hosted plugin's own editor.
class PluginEditorWindow : public juce::DocumentWindow
{
public:
    PluginEditorWindow (juce::AudioProcessor& proc, const juce::String& title, std::function<void (PluginEditorWindow*)> onClose)
        : juce::DocumentWindow (title, stemdeck::tokens::c (stemdeck::tokens::bgPanel2), juce::DocumentWindow::closeButton),
          closer (std::move (onClose)), owner (&proc)
    {
        setUsingNativeTitleBar (true);
        if (auto* ed = proc.createEditorIfNeeded())
            setContentOwned (ed, true);
        else
        {
            auto* lbl = new juce::Label ({}, proc.getName() + " has no editor UI");
            lbl->setSize (280, 80); lbl->setJustificationType (juce::Justification::centred);
            setContentOwned (lbl, true);
        }
        setResizable (true, false);
        centreWithSize (juce::jmax (320, getWidth()), juce::jmax (120, getHeight()));
        setVisible (true);
    }
    void closeButtonPressed() override { if (closer) closer (this); }

    // A plugin has exactly ONE editor instance: createEditorIfNeeded() hands back the
    // same object on a second call, so a second window would co-own it and double-free.
    juce::AudioProcessor* ownedProcessor() const noexcept { return owner; }

private:
    std::function<void (PluginEditorWindow*)> closer;
    juce::AudioProcessor* owner = nullptr;
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (PluginEditorWindow)
};

} // namespace stemdeck
