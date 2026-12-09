#pragma once

// =============================================================================
//  Lens — the live pitch line over note lanes (Auto Pitch only).
//
//  Everything drawn is measured: "sung" is the detector's pitch, "tuned" is that
//  pitch plus the correction the engine applied (Add Vibrato comes after it). Blocks are the captured note
//  objects of the existing pitch-edit model; dragging one edits that model and
//  nothing else. Poly has no separated voices, so this view is not built for it.
// =============================================================================

#include "OneDial.h"
#include "PluginProcessor.h"

#include <deque>
#include <utility>
#include <vector>

class PitchLens final : public juce::Component, public juce::SettableTooltipClient
{
public:
    using Entry = SattariAutoPitchAudioProcessor::PitchEditEntry;

    std::function<void (const Entry&)> onEntryChanged;
    std::function<void (juce::int64)> onSelectionChanged;
    std::function<void()> onGestureBegin, onGestureEnd;

    struct Frame
    {
        double playhead = 0.0;      // host timeline, seconds
        bool   hostMoving = false;  // the playhead advanced recently
        bool   live = false;        // voiced, and the detector is still updating
        bool   correcting = false;  // per-note correction is what the engine is doing
        float  midi = 0.0f, targetMidi = 0.0f, appliedCents = 0.0f, wantedCents = 0.0f;
    };

    PitchLens()
    {
        setWantsKeyboardFocus (true);
        setMouseClickGrabsKeyboardFocus (true);
        setTitle ("Pitch lens");
        setDescription ("Live pitch over note lanes. Left and right choose a captured note, up and down move it, Return bypasses it.");
        setTooltip ("Drag a captured note up or down to retune it. Right-click bypasses it. Wheel zooms, drag empty space to scroll.");
        setHasFocusOutline (true);
    }

    void clearTrace() { trace.clear(); repaint(); }
    int  tracePoints() const noexcept { return (int) trace.size(); }
    juce::int64 selectedId() const noexcept { return selected; }

    void setMessage (const juce::String& m) { if (m != message) { message = m; repaint(); } }

    void setKey (int newRoot, int newScale, int newMask)
    {
        if (newRoot == root && newScale == scale && newMask == mask) return;
        root = newRoot; scale = newScale; mask = newMask;
        repaint();
    }

    // The editor owns the selection and mirrors it into both note views.
    void showSelection (juce::int64 id)
    {
        if (id == selected) return;
        selected = id;
        describeSelection();
    }

    void setEntries (std::vector<Entry> newEntries)
    {
        if (dragging) return;
        const bool same = entries.size() == newEntries.size()
            && std::equal (entries.begin(), entries.end(), newEntries.begin(), [] (const Entry& a, const Entry& b)
               { return a.id == b.id && a.sourceMidi == b.sourceMidi && a.targetMidi == b.targetMidi && a.enabled == b.enabled
                     && a.startSec == b.startSec && a.endSec == b.endSec; });
        entries = std::move (newEntries);
        if (! same) repaint();
        if (selected != 0 && indexOf (selected) < 0) select (0);
    }

    void push (const Frame& f, double nowSeconds)
    {
        // Two clocks. While the host plays, time is the host's, so the line sits
        // on the captured notes. With a stopped host and a live input there is no
        // host time, so the line simply scrolls and the notes step aside.
        const bool wantHost = f.hostMoving || (! f.live && (hostClock || nowSeconds - lastLive > 2.0));
        if (wantHost != hostClock)
        {
            hostClock = wantHost;
            trace.clear();
            pan = 0.0;
        }
        const double t = hostClock ? f.playhead : nowSeconds;
        const bool still = hostClock && wantHost && ! f.live && ! current.live && f.playhead == current.playhead
                        && f.correcting == current.correcting && f.hostMoving == current.hostMoving;
        if (! trace.empty() && t < trace.back().time - 0.02) trace.clear();   // loop or locate: keep the latest pass
        if (f.hostMoving && ! dragging) pan = 0.0;

        if (f.live)
        {
            lastLive = nowSeconds;
            if (trace.empty() || t > trace.back().time)
                trace.push_back ({ t, f.midi, f.midi + f.appliedCents * 0.01f, f.targetMidi, f.correcting, silence });
            silence = false;
        }
        else silence = true;       // a breath breaks the line
        while (! trace.empty() && (trace.front().time < t - kHistory || trace.size() > 4000)) trace.pop_front();

        current = f;
        now = t;
        const float oldLo = lo, oldHi = hi;
        updateRange();
        if (! still || lo != oldLo || hi != oldHi) repaint();      // nothing to redraw while the session is parked
    }

    // --- painting ---------------------------------------------------------------
    void paint (juce::Graphics& g) override
    {
        const auto accent = findColour (juce::Slider::rotarySliderFillColourId);
        const auto all = getLocalBounds().toFloat();
        graphite::LookAndFeel::paintCard (g, all);
        const auto p = plot();
        juce::Graphics::ScopedSaveState saved (g);
        g.reduceClipRegion (getLocalBounds().reduced (1));

        const float h = laneHeight();
        for (int midi = (int) std::floor (lo); midi <= (int) std::ceil (hi); ++midi)
        {
            const int pc = tuning::pitchClass (midi);
            const bool allowed = ((mask >> pc) & 1) != 0;
            const bool lit = allowed && tuning::inScale (pc, root, scale);
            const bool tonic = lit && pc == root;
            const float y = yFor ((float) midi) - h * 0.5f;
            const auto lane = juce::Rectangle<float> (p.getX(), y, p.getWidth(), h);
            if (lane.getBottom() < p.getY() || lane.getY() > p.getBottom()) continue;
            const auto clipped = lane.getIntersection (p);
            g.setColour (lit ? graphite::raised.withAlpha (0.75f) : graphite::background);
            g.fillRect (clipped.reduced (0.0f, 0.5f));
            auto axis = juce::Rectangle<float> (1.0f, y, kAxis - 1.0f, h).getIntersection (juce::Rectangle<float> (1.0f, p.getY(), kAxis, p.getHeight()));
            if (lit)
            {
                g.setColour (accent.withAlpha (tonic ? 1.0f : 0.55f));
                g.fillRect (axis.removeFromRight (tonic ? 4.0f : 2.0f).reduced (0.0f, 1.0f));
            }
            if (h >= 12.0f || pc == root || (h >= 7.0f && lit))
            {
                g.setColour (tonic ? accent : lit ? graphite::text : graphite::muted.withAlpha (0.8f));
                g.setFont (graphite::mono (11.5f));
                const auto labelArea = juce::Rectangle<float> (1.0f, y + h * 0.5f - 8.0f, kAxis - 11.0f, 16.0f);
                if (labelArea.getY() >= p.getY() - 1.0f && labelArea.getBottom() <= p.getBottom() + 1.0f)
                    g.drawText (tuning::noteName (midi), labelArea, juce::Justification::centredRight, false);
            }
        }

        {
            juce::Graphics::ScopedSaveState inner (g);
            g.reduceClipRegion (p.toNearestInt());
            if (hostClock) for (int i = 0; i < (int) entries.size(); ++i) paintEntry (g, i, accent);
            paintTrace (g, accent);
            if (hostClock) for (int i = 0; i < (int) entries.size(); ++i) paintEntryName (g, i);
            const float head = xFor (now);
            if (p.contains (head, p.getCentreY()))
            {
                g.setColour (graphite::text.withAlpha (0.35f));
                g.drawVerticalLine ((int) head, p.getY(), p.getBottom());
            }
        }
        paintLegend (g, accent);
        if (current.live) paintBubble (g, accent);

        const auto hint = message.isNotEmpty() ? message
            : trace.empty() && (entries.empty() || ! hostClock) ? juce::String ("Play or sing to see the pitch line")
            : juce::String();
        if (hint.isNotEmpty())
        {
            const auto font = graphite::font (14.0f);
            const float w = juce::jmin (p.getWidth() - 20.0f, juce::GlyphArrangement::getStringWidth (font, hint) + 36.0f);
            const auto box = juce::Rectangle<float> (w, 34.0f).withCentre (p.getCentre());
            g.setColour (graphite::background.withAlpha (0.92f));
            g.fillRoundedRectangle (box, 6.0f);
            g.setColour (graphite::soft);
            g.setFont (font);
            g.drawFittedText (hint, box.reduced (10.0f, 2.0f).toNearestInt(), juce::Justification::centred, 1, 0.8f);
        }
    }

    // --- mouse --------------------------------------------------------------------
    void mouseMove (const juce::MouseEvent& e) override
    {
        setMouseCursor (hit (e.position) >= 0 ? juce::MouseCursor::UpDownResizeCursor : juce::MouseCursor::NormalCursor);
    }

    void mouseDown (const juce::MouseEvent& e) override
    {
        const int i = hit (e.position);
        select (i >= 0 ? entries[(size_t) i].id : 0);
        panStart = pan;
        if (i < 0) return;
        if (e.mods.isPopupMenu()) { toggleBypass (i); return; }
        dragging = true;
        dragTarget = entries[(size_t) i].targetMidi;
    }

    void mouseDrag (const juce::MouseEvent& e) override
    {
        if (! dragging)
        {
            if (hostClock && ! current.hostMoving && ! e.mods.isPopupMenu())
            {
                pan = panStart - (double) e.getDistanceFromDragStartX() / juce::jmax (1.0f, plot().getWidth()) * span;
                repaint();
            }
            return;
        }
        const int i = indexOf (selected);
        if (i < 0) return;
        retarget (i, dragTarget + juce::roundToInt (-(float) e.getDistanceFromDragStartY() / juce::jmax (1.0f, laneHeight())));
    }

    void mouseUp (const juce::MouseEvent&) override
    {
        dragging = false;
        if (std::exchange (gestureOpen, false) && onGestureEnd) onGestureEnd();
    }

    void mouseWheelMove (const juce::MouseEvent&, const juce::MouseWheelDetails& wheel) override
    {
        if (std::abs (wheel.deltaX) > std::abs (wheel.deltaY))
        {
            if (hostClock && ! current.hostMoving) pan -= (double) wheel.deltaX * span;
        }
        else
            span = juce::jlimit (2.0, kHistory, span * std::pow (2.0, -(double) wheel.deltaY));
        repaint();
    }

    bool keyPressed (const juce::KeyPress& key) override
    {
        if (! hostClock || entries.empty() || key.getModifiers().isAnyModifierKeyDown()) return false;
        const bool next = key == juce::KeyPress::rightKey, previous = key == juce::KeyPress::leftKey;
        int i = indexOf (selected);
        if (next || previous)
        {
            i = i < 0 ? (next ? 0 : (int) entries.size() - 1)
                      : juce::jlimit (0, (int) entries.size() - 1, i + (next ? 1 : -1));
            select (entries[(size_t) i].id);
            if (! current.hostMoving)     // bring it into view
            {
                const auto r = entryRect (i);
                if (r.getX() < plot().getX() || r.getRight() > plot().getRight())
                    pan = 0.5 * (entries[(size_t) i].startSec + entries[(size_t) i].endSec) - now + (kHead - 0.5) * span;
            }
            return true;
        }
        if (i < 0) return false;
        const int step = key == juce::KeyPress::upKey ? 1 : key == juce::KeyPress::downKey ? -1 : 0;
        if (step != 0)
        {
            if (onGestureBegin) onGestureBegin();
            retarget (i, entries[(size_t) i].targetMidi + step);
            if (onGestureEnd) onGestureEnd();
            return true;
        }
        if (key == juce::KeyPress::returnKey) { toggleBypass (i); return true; }
        return false;
    }

    juce::Rectangle<float> entryRect (int i) const
    {
        const auto& e = entries[(size_t) i];
        const float x0 = xFor (e.startSec + e.timeOffsetSec), x1 = xFor (e.endSec + e.timeOffsetSec);
        const float h = laneHeight();
        return { x0, yFor ((float) e.targetMidi) - h * 0.5f + 1.0f, juce::jmax (6.0f, x1 - x0), juce::jmax (6.0f, h - 2.0f) };
    }
    int numEntries() const noexcept { return (int) entries.size(); }

private:
    struct Point { double time; float sung, tuned, target; bool correcting, starts; };
    static constexpr float kAxis = 56.0f;
    static constexpr double kHistory = 60.0;
    static constexpr double kHead = 0.80;   // where "now" sits across the view

    juce::Rectangle<float> plot() const
    {
        return getLocalBounds().toFloat().withTrimmedLeft (kAxis).reduced (1.0f).withTrimmedTop (30.0f);
    }
    float laneHeight() const { return plot().getHeight() / juce::jmax (1.0f, hi - lo + 1.0f); }
    float yFor (float midi) const { return plot().getBottom() - (midi - lo + 0.5f) * laneHeight(); }
    float xFor (double time) const
    {
        const double left = now + pan - kHead * span;
        return plot().getX() + (float) ((time - left) / span) * plot().getWidth();
    }
    int indexOf (juce::int64 id) const
    {
        for (int i = 0; i < (int) entries.size(); ++i) if (entries[(size_t) i].id == id) return i;
        return -1;
    }
    int hit (juce::Point<float> at) const
    {
        if (! hostClock || ! plot().contains (at)) return -1;
        for (int i = (int) entries.size() - 1; i >= 0; --i) if (entryRect (i).expanded (2.0f).contains (at)) return i;
        return -1;
    }
    void select (juce::int64 id)
    {
        if (id == selected) return;
        showSelection (id);
        if (onSelectionChanged) onSelectionChanged (id);
    }
    void describeSelection()
    {
        const int i = indexOf (selected);
        if (i >= 0)
            setHelpText ("Note " + juce::String (i + 1) + " of " + juce::String ((int) entries.size()) + ", sung "
                         + tuning::noteName (entries[(size_t) i].sourceMidi) + ", tuned to " + tuning::noteName (entries[(size_t) i].targetMidi)
                         + (entries[(size_t) i].enabled ? "" : ", bypassed"));
        else
            setHelpText ({});
        repaint();
    }
    void retarget (int i, int midi)
    {
        midi = juce::jlimit (0, 127, midi);
        auto& e = entries[(size_t) i];
        if (e.targetMidi == midi) return;
        if (dragging && ! gestureOpen)      // a plain click is not an edit, so it must not touch undo
        {
            gestureOpen = true;
            if (onGestureBegin) onGestureBegin();
        }
        e.targetMidi = midi;
        if (onEntryChanged) onEntryChanged (e);
        describeSelection();
    }
    void toggleBypass (int i)
    {
        auto& e = entries[(size_t) i];
        e.enabled = ! e.enabled;
        if (onEntryChanged) onEntryChanged (e);
        describeSelection();
    }

    void updateRange()
    {
        if (dragging) return;
        const double left = now + pan - kHead * span, right = left + span;
        float a = 200.0f, b = -200.0f;
        for (const auto& pt : trace)
            if (pt.time >= left && pt.time <= right) { a = juce::jmin (a, pt.sung, pt.tuned); b = juce::jmax (b, pt.sung, pt.tuned); }
        if (hostClock)
            for (const auto& e : entries)
                if (e.endSec >= left && e.startSec <= right)
                {
                    a = juce::jmin (a, (float) juce::jmin (e.sourceMidi, e.targetMidi));
                    b = juce::jmax (b, (float) juce::jmax (e.sourceMidi, e.targetMidi));
                }
        if (a > b) return;
        a -= 2.0f; b += 2.0f;
        if (b - a < 13.0f) { const float mid = 0.5f * (a + b); a = mid - 6.5f; b = mid + 6.5f; }
        a = std::floor (a); b = std::ceil (b);
        const bool first = ! rangeKnown;
        rangeKnown = true;
        lo = first ? a : lo + 0.2f * (a - lo);
        hi = first ? b : hi + 0.2f * (b - hi);
        if (std::abs (lo - a) < 0.02f) lo = a;
        if (std::abs (hi - b) < 0.02f) hi = b;
    }

    void paintEntry (juce::Graphics& g, int i, juce::Colour accent) const
    {
        const auto& e = entries[(size_t) i];
        const auto r = entryRect (i);
        if (r.getRight() < plot().getX() || r.getX() > plot().getRight()) return;
        const bool sel = e.id == selected;
        const auto colour = e.enabled ? accent : graphite::muted;
        if (e.sourceMidi != e.targetMidi)
        {
            const auto ghost = r.withY (yFor ((float) e.sourceMidi) - laneHeight() * 0.5f + 1.0f);
            g.setColour (graphite::edge);
            g.drawRoundedRectangle (ghost.reduced (0.5f), 4.0f, 1.0f);
        }
        g.setColour (colour.withAlpha (sel ? 0.34f : 0.16f));
        g.fillRoundedRectangle (r, 4.0f);
        g.setColour (colour.withAlpha (sel ? 1.0f : 0.7f));
        g.drawRoundedRectangle (r.reduced (0.5f), 4.0f, sel ? 2.0f : 1.0f);
    }

    // Over the trace, on its own backing, so the line never strikes a name out.
    void paintEntryName (juce::Graphics& g, int i) const
    {
        const auto& e = entries[(size_t) i];
        const auto r = entryRect (i);
        const auto seen = r.getIntersection (plot());
        if (seen.getWidth() < 34.0f || r.getHeight() < 13.0f) return;
        const auto font = graphite::font (11.0f, true);
        const auto label = tuning::noteName (e.targetMidi) + (e.enabled ? "" : " off");
        const auto tag = juce::Rectangle<float> (seen.getX() + 3.0f, seen.getY() + 3.0f,
                                                 juce::GlyphArrangement::getStringWidth (font, label) + 7.0f, juce::jmin (14.0f, seen.getHeight() - 4.0f));
        g.setColour (graphite::background.withAlpha (0.78f));
        g.fillRoundedRectangle (tag, 3.0f);
        g.setColour (graphite::text);
        g.setFont (font);
        g.drawText (label, tag, juce::Justification::centred, false);
    }

    void paintTrace (juce::Graphics& g, juce::Colour accent) const
    {
        juce::Path sung, tuned, target;
        bool open = false, openTuned = false;
        const Point* previous = nullptr;
        const double from = now + pan - kHead * span - 0.2, to = from + span + 0.4;
        for (const auto& pt : trace)
        {
            if (pt.time < from || pt.time > to) continue;
            const bool joined = previous != nullptr && ! pt.starts && pt.time - previous->time < 0.18 && std::abs (pt.sung - previous->sung) < 7.0f;
            const float x = xFor (pt.time);
            const auto add = [&] (juce::Path& path, float midi, bool& isOpen)
            {
                if (isOpen && joined) path.lineTo (x, yFor (midi)); else path.startNewSubPath (x, yFor (midi));
                isOpen = true;
            };
            add (sung, pt.sung, open);
            if (pt.correcting)
            {
                add (tuned, pt.tuned, openTuned);
                if (joined && previous->correcting) { target.startNewSubPath (xFor (previous->time), yFor (previous->target)); target.lineTo (x, yFor (previous->target)); }
            }
            else openTuned = false;
            previous = &pt;
        }
        g.setColour (graphite::muted.withAlpha (0.45f));
        g.strokePath (target, juce::PathStrokeType (1.5f));
        g.setColour (graphite::soft.withAlpha (0.85f));
        g.strokePath (sung, juce::PathStrokeType (1.5f, juce::PathStrokeType::curved));
        g.setColour (accent);
        g.strokePath (tuned, juce::PathStrokeType (3.0f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
    }

    void paintLegend (juce::Graphics& g, juce::Colour accent) const
    {
        auto r = getLocalBounds().toFloat().removeFromTop (30.0f).withTrimmedLeft (kAxis + 4.0f).withTrimmedRight (10.0f);
        g.setFont (graphite::font (12.0f));
        auto item = [&] (const juce::String& name, juce::Colour c, float thick)
        {
            auto mark = r.removeFromLeft (18.0f);
            g.setColour (c);
            g.fillRoundedRectangle (mark.withSizeKeepingCentre (16.0f, thick), thick * 0.5f);
            r.removeFromLeft (6.0f);
            const float w = juce::GlyphArrangement::getStringWidth (graphite::font (12.0f), name) + 16.0f;
            g.setColour (graphite::soft);
            g.drawText (name, r.removeFromLeft (w), juce::Justification::centredLeft, false);
        };
        item ("Sung", graphite::soft, 1.5f);
        item ("Tuned", accent, 3.0f);
        item ("Target", graphite::muted.withAlpha (0.6f), 1.5f);
        g.setColour (graphite::muted);
        g.drawFittedText (hostClock ? juce::String ((int) entries.size()) + (entries.size() == 1 ? " captured note" : " captured notes")
                                    : juce::String ("Live input - captured notes show while the host plays"),
                          r.toNearestInt(), juce::Justification::centredRight, 1, 0.8f);
    }

    void paintBubble (juce::Graphics& g, juce::Colour accent) const
    {
        const auto p = plot();
        const float shown = current.midi + (current.correcting ? current.appliedCents * 0.01f : 0.0f);
        const juce::Point<float> head (xFor (now), yFor (shown));
        if (! p.expanded (2.0f).contains (head)) return;
        g.setColour (accent);
        g.fillEllipse (juce::Rectangle<float> (11.0f, 11.0f).withCentre (head));
        auto box = juce::Rectangle<float> (118.0f, 54.0f).withCentre ({ head.x + 79.0f, head.y });
        box = box.constrainedWithin (p.reduced (4.0f));
        g.setColour (graphite::raised);
        g.fillRoundedRectangle (box, 8.0f);
        g.setColour (accent);
        g.drawRoundedRectangle (box.reduced (0.5f), 8.0f, 1.0f);
        auto inner = box.reduced (11.0f, 6.0f);
        g.setColour (graphite::text);
        g.setFont (graphite::font (25.0f, true));
        g.drawText (tuning::noteName (juce::roundToInt (current.midi)), inner.removeFromTop (26.0f), juce::Justification::centredLeft, false);
        g.setColour (accent);
        g.setFont (graphite::mono (12.0f));
        g.drawText ("tuned " + tuning::signedCents (current.correcting ? current.appliedCents : 0.0f), inner, juce::Justification::centredLeft, false);
    }

    std::deque<Point> trace;
    std::vector<Entry> entries;
    Frame current;
    juce::String message;
    int root = 9, scale = 1, mask = 4095;
    float lo = 55.0f, hi = 68.0f;
    bool rangeKnown = false, hostClock = true, dragging = false, gestureOpen = false, silence = true;
    double now = 0.0, span = 8.0, pan = 0.0, panStart = 0.0, lastLive = -100.0;
    juce::int64 selected = 0;
    int dragTarget = 60;
};
