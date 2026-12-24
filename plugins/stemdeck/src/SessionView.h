#pragma once

#include "StemDeckLookAndFeel.h"
#include <JuceHeader.h>
#include <array>
#include <functional>
#include "DesignTokens.h"

/**
 * SESSION surface — Songboard's Ableton-style clip launcher.
 *
 * Channels are columns, scenes are rows. Click a clip to launch it on the next
 * quantum; click a scene's launch button to launch the whole row. An empty cell
 * offers "Grab": it captures the section under that channel's playhead (snapped
 * to the bar, or the channel's active loop) as a clip. Every launched clip plays
 * through the channel's own deck, so stem knobs, key lock and key match on the
 * Perform screen keep working on whatever the grid launched.
 *
 * Callback-driven like MixerView: the view owns no engine state. Columns are
 * channel LIST positions; the editor translates to slots at the boundary.
 */
class SessionView final : public juce::Component,
                          public juce::TooltipClient
{
public:
    static constexpr int numScenes = 8;

    struct Cell
    {
        bool valid = false;
        juce::String name;
        double lengthBeats = 16.0;
        bool loop = true;
    };
    struct Column
    {
        juce::String name, detail;      // channel name; "track · 126 BPM · 9A"
        juce::Colour colour;
        bool canGrab = false;           // a track is loaded on this channel
        bool isTrackDeck = true;
    };
    struct State
    {
        int playingScene = -1, queuedScene = -1;
        bool stopping = false, inSession = false, loading = false;
        float progress = 0.0f;
    };

    std::function<int()>                    getNumColumns;
    std::function<Column (int)>             getColumn;
    std::function<Cell (int, int)>          getCell;
    std::function<State (int)>              getState;
    std::function<void (int, int)>          launchClip;
    std::function<void (int, int, double)>  grabClip;          // column, scene, lengthBeats
    std::function<void (int, int)>          deleteClip;
    std::function<void (int, int, double)>  setClipLength;
    std::function<void (int, int, bool)>    setClipLoop;
    std::function<void (int)>               launchScene;
    std::function<juce::String (int)>       getSceneName;
    std::function<void (int, juce::String)> setSceneName;
    std::function<void (int)>               stopColumn;
    std::function<void()>                   stopAll;
    std::function<int()>                    getQuantum;
    std::function<void (int)>               setQuantum;
    std::function<juce::String()>           getTempoText;      // "PROJECT 126.0 BPM · 9A"

    SessionView()
    {
        setOpaque (true);
        setTitle ("Session");
        setDescription ("Launch sections of your tracks on the bar, scene by scene. "
                        "Everything stays on the project tempo.");
        setWantsKeyboardFocus (true);
    }

    // Repaint driver: the editor timer calls this while the surface is visible.
    void tick()
    {
        ++blink;
        repaint();
    }

    void paint (juce::Graphics& g) override
    {
        namespace T = stemdeck::tokens;
        g.fillAll (T::c (T::bgApp));
        layout();

        // ── Header ──────────────────────────────────────────────────────────
        auto text = headerRect.reduced (12, 8);
        text.setRight (quantumRect.getX() - 12);
        g.setColour (T::c (T::fgPrimary));
        g.setFont (T::display (22.0f));
        g.drawText ("Session", text.removeFromTop (28), juce::Justification::centredLeft);
        g.setColour (T::c (T::fgMuted));
        g.setFont (T::ui (T::tBody));
        const auto tempo = getTempoText ? getTempoText() : juce::String();
        g.drawFittedText ("Every clip plays at the project tempo"
                              + (tempo.isNotEmpty() ? dot() + tempo : juce::String()),
                          text, juce::Justification::centredLeft, 1);

        // Launch quantize (segmented).
        g.setFont (T::ui (T::tSmall));
        g.setColour (T::c (T::fgMuted));
        g.drawText ("Clips wait for the next", quantumRect.withHeight (16).translated (0, -17),
                    juce::Justification::centredLeft);
        const int q = getQuantum ? getQuantum() : 4;
        for (size_t i = 0; i < quantumCells.size(); ++i)
        {
            const auto r = quantumCells[i].toFloat().reduced (1.0f);
            const bool on = kQuanta[i] == q;
            g.setColour (T::c (on ? T::blockInk : T::blockOff));
            g.fillRoundedRectangle (r, T::radiusControl);
            g.setColour (T::c (on ? T::barText : T::fgPrimary));
            g.setFont (T::ui (T::tBody, on));
            g.drawText (kQuantumLabels[i], r, juce::Justification::centred);
        }

        // Stop all.
        g.setColour (T::c (T::blockOff));
        g.fillRoundedRectangle (stopAllRect.toFloat(), T::radiusControl);
        g.setColour (T::c (T::fgPrimary));
        g.setFont (T::display (14.0f));
        auto sa = stopAllRect;
        drawStopGlyph (g, sa.removeFromLeft (26).toFloat().withSizeKeepingCentre (9, 9), T::c (T::fgPrimary));
        g.drawText ("Stop all", sa.withTrimmedRight (8), juce::Justification::centredLeft);

        const int columns = getNumColumns ? getNumColumns() : 0;
        if (columns <= 0)
        {
            g.setColour (T::c (T::fgSecondary));
            g.setFont (T::display (17.0f));
            g.drawFittedText ("Add a channel and load a track, then grab sections of it into the grid.",
                              gridRect, juce::Justification::centred, 2);
            return;
        }

        // ── Column headers ──────────────────────────────────────────────────
        for (int c = 0; c < columns; ++c)
        {
            const auto col = getColumn ? getColumn (c) : Column {};
            const auto st  = getState ? getState (c) : State {};
            auto h = columnHeaderRect (c);
            h = h.reduced (4, 2);
            g.setColour (T::c (T::fgPrimary));
            g.setFont (T::display (15.0f));
            g.drawText (col.name, h.removeFromTop (20), juce::Justification::centredLeft, true);
            g.setColour (T::c (T::fgMuted));
            g.setFont (T::ui (T::tSmall));
            g.drawText (col.detail, h.removeFromTop (15), juce::Justification::centredLeft, true);
            g.drawText (! col.canGrab ? "" : st.inSession ? "Playing clips" : "Playing the track", h, juce::Justification::centredLeft);
        }

        // ── Clip cells ──────────────────────────────────────────────────────
        const bool blinkOn = (blink / 6) % 2 == 0;
        for (int c = 0; c < columns; ++c)
        {
            const auto col = getColumn ? getColumn (c) : Column {};
            const auto st  = getState ? getState (c) : State {};
            for (int s = 0; s < numScenes; ++s)
            {
                const auto r = cellRect (c, s).toFloat();
                const auto cell = getCell ? getCell (c, s) : Cell {};
                const bool playing = st.playingScene == s;
                const bool queued  = st.queuedScene == s;
                const bool hover   = hoverColumn == c && hoverScene == s;

                if (! cell.valid)
                {
                    g.setColour (T::c (T::blockOff).withAlpha (0.5f));
                    g.fillRoundedRectangle (r, T::radiusControl);
                    if (hover && col.canGrab)
                    {
                        g.setColour (T::c (T::blockOff));
                        g.fillRoundedRectangle (r, T::radiusControl);
                        g.setColour (T::c (T::fgPrimary));
                        g.setFont (T::ui (T::tBody));
                        g.drawText ("+ Grab what's playing", r, juce::Justification::centred);
                    }
                    continue;
                }

                // A clip is a piece of a whole channel, not a stem: ink when it plays, the control
                // face when it waits. A stem colour here read as "drums" (2026-12-18 UX review).
                g.setColour (T::c (playing ? T::blockInk : hover ? T::bgControlHover : T::bgWell2));
                g.fillRoundedRectangle (r, T::radiusControl);
                if (queued && blinkOn)
                {
                    // Queued: the cell flashes a lighter tone, no ring.
                    g.setColour (T::c (T::fgPrimary).withAlpha (0.22f));
                    g.fillRoundedRectangle (r, T::radiusControl);
                }

                auto inner = r.reduced (7.0f, 4.0f);
                auto play = inner.removeFromLeft (14.0f).withSizeKeepingCentre (10.0f, 11.0f);
                drawPlayGlyph (g, play, playing ? T::c (T::bgApp) : T::c (T::fgPrimary).withAlpha (0.9f));
                inner.removeFromLeft (5.0f);
                g.setColour (playing ? T::c (T::bgApp) : T::c (T::fgPrimary));
                g.setFont (T::display (13.0f));
                g.drawText (cell.name, inner.removeFromTop (inner.getHeight() * 0.58f),
                            juce::Justification::bottomLeft, true);
                g.setFont (T::ui (T::tSmall));
                g.setColour (T::c (playing ? T::barText : T::blockInk));
                g.drawText (lengthText (cell.lengthBeats) + dot() + (cell.loop ? "loops" : "plays once")
                                + (queued && st.loading ? dot() + "loading" : juce::String()),
                            inner, juce::Justification::topLeft, true);

                if (playing)
                {
                    auto bar = r.reduced (4.0f, 0.0f).removeFromBottom (3.0f);
                    g.setColour (T::c (T::bgApp).withAlpha (0.35f));
                    g.fillRect (bar);
                    g.setColour (T::c (T::bgApp));
                    g.fillRect (bar.withWidth (bar.getWidth() * juce::jlimit (0.0f, 1.0f, st.progress)));
                }
            }

            // Stop button.
            const auto sr = stopRect (c).toFloat();
            const bool active = st.playingScene >= 0 || st.queuedScene >= 0;
            g.setColour (T::c (T::bgControl).withAlpha (active ? 1.0f : 0.5f));
            g.fillRoundedRectangle (sr, T::radiusControl);
            const auto glyph = st.stopping && blinkOn ? T::c (T::selected) : T::c (T::fgSecondary).withAlpha (active ? 1.0f : 0.45f);
            // Glyph plus a word: an icon alone read as a disabled checkbox.
            {
                g.setFont (T::ui (T::tCaption));
                const auto label = juce::String ("Stop");
                const float tw = (float) juce::GlyphArrangement::getStringWidthInt (g.getCurrentFont(), label);
                auto content = sr.withSizeKeepingCentre (juce::jmin (sr.getWidth(), 9.0f + 6.0f + tw), sr.getHeight());
                drawStopGlyph (g, content.removeFromLeft (9.0f).withSizeKeepingCentre (9.0f, 9.0f), glyph);
                content.removeFromLeft (6.0f);
                g.setColour (T::c (T::fgSecondary).withAlpha (active ? 1.0f : 0.45f));
                g.drawText (label, content, juce::Justification::centredLeft, false);
            }
        }

        // ── Scene launch column ─────────────────────────────────────────────
        g.setColour (T::c (T::fgMuted));
        g.setFont (T::display (15.0f));
        g.setColour (T::c (T::fgPrimary));
        g.drawText ("Scenes", sceneHeaderRect.withHeight (24), juce::Justification::centredLeft);
        for (int s = 0; s < numScenes; ++s)
        {
            const auto r = sceneRect (s).toFloat();
            bool anyPlaying = false, anyQueued = false;
            for (int c = 0; c < columns; ++c)
            {
                const auto st = getState ? getState (c) : State {};
                anyPlaying = anyPlaying || st.playingScene == s;
                anyQueued  = anyQueued  || st.queuedScene == s;
            }
            g.setColour (T::c (anyPlaying ? T::blockInk : T::blockOff));
            g.fillRoundedRectangle (r, T::radiusControl);
            if (anyQueued && blinkOn)
            {
                g.setColour (T::c (T::selected).withAlpha (0.22f));
                g.fillRoundedRectangle (r, T::radiusControl);
            }
            auto inner = r.reduced (8.0f, 4.0f);
            drawPlayGlyph (g, inner.removeFromLeft (12.0f).withSizeKeepingCentre (9.0f, 10.0f),
                           T::c (anyPlaying ? T::barText : T::fgPrimary));
            inner.removeFromLeft (6.0f);
            g.setColour (T::c (anyPlaying ? T::barText : T::fgPrimary));
            g.setFont (T::ui (T::tBody, true));
            g.drawText (getSceneName ? getSceneName (s) : "Scene " + juce::String (s + 1),
                        inner, juce::Justification::centredLeft, true);
        }
    }

    void resized() override { layout(); }

    void mouseMove (const juce::MouseEvent& e) override
    {
        int c = -1, s = -1;
        hitCell (e.getPosition(), c, s);
        if (c != hoverColumn || s != hoverScene) { hoverColumn = c; hoverScene = s; repaint(); }
    }
    void mouseExit (const juce::MouseEvent&) override { hoverColumn = hoverScene = -1; repaint(); }

    void mouseUp (const juce::MouseEvent& e) override
    {
        const auto p = e.getPosition();
        for (size_t i = 0; i < quantumCells.size(); ++i)
            if (quantumCells[i].contains (p)) { if (setQuantum) setQuantum (kQuanta[i]); repaint(); return; }
        if (stopAllRect.contains (p)) { if (stopAll) stopAll(); return; }

        const int columns = getNumColumns ? getNumColumns() : 0;
        for (int c = 0; c < columns; ++c)
            if (stopRect (c).contains (p)) { if (stopColumn) stopColumn (c); return; }
        for (int s = 0; s < numScenes; ++s)
            if (sceneRect (s).contains (p))
            {
                if (e.mods.isPopupMenu()) renameScene (s);
                else if (launchScene) launchScene (s);
                return;
            }

        int c = -1, s = -1;
        if (! hitCell (p, c, s)) return;
        const auto cell = getCell ? getCell (c, s) : Cell {};
        if (e.mods.isPopupMenu()) { showCellMenu (c, s, cell); return; }
        if (cell.valid) { if (launchClip) launchClip (c, s); }
        else if (getColumn && getColumn (c).canGrab && grabClip) grabClip (c, s, 16.0);
        repaint();
    }

    juce::String getTooltip() override
    {
        const auto p = getMouseXYRelative();
        if (stopAllRect.contains (p)) return "Stop every clip at the next wait point (Esc)";
        for (size_t i = 0; i < quantumCells.size(); ++i)
            if (quantumCells[i].contains (p))
                return "A clip you launch starts at the next " + juce::String (i == 0 ? "moment, with no wait" : "point like this, so it stays in time");
        const int columns = getNumColumns ? getNumColumns() : 0;
        for (int c = 0; c < columns; ++c)
            if (stopRect (c).contains (p)) return "Stop this channel's clip at the next wait point";
        for (int sc = 0; sc < numScenes; ++sc)
            if (sceneRect (sc).contains (p)) return "Play this row on every channel. Right-click to rename it. Keys 1-8";
        int c = -1, sc = -1;
        if (hitCell (p, c, sc))
        {
            const auto cell = getCell ? getCell (c, sc) : Cell {};
            if (cell.valid) return "Play this clip. Right-click for more";
            if (getColumn && getColumn (c).canGrab) return "Grab what this channel is playing into this slot as a clip";
        }
        return {};
    }

    bool keyPressed (const juce::KeyPress& key) override
    {
        // 1..8 launch scenes; Esc/Space stops all (quantized).
        const auto ch = key.getTextCharacter();
        if (ch >= '1' && ch <= '8') { if (launchScene) launchScene ((int) (ch - '1')); return true; }
        if (key == juce::KeyPress::escapeKey) { if (stopAll) stopAll(); return true; }
        return false;
    }

private:
    static constexpr std::array<int, 6> kQuanta { 0, 1, 2, 4, 8, 16 };
    static constexpr std::array<const char*, 6> kQuantumLabels { "No wait", "1/4 bar", "1/2 bar", "1 bar", "2 bars", "4 bars" };

    juce::Rectangle<int> headerRect, quantumRect, stopAllRect, gridRect, sceneHeaderRect;
    std::array<juce::Rectangle<int>, 6> quantumCells {};
    int columnWidth = 150, rowHeight = 44, columnsX = 0, rowsY = 0, sceneX = 0;
    int hoverColumn = -1, hoverScene = -1;
    unsigned int blink = 0;

    void layout()
    {
        namespace T = stemdeck::tokens;
        auto b = getLocalBounds();
        headerRect = b.removeFromTop (68);
        auto hr = headerRect.reduced (14, 0);
        stopAllRect = hr.removeFromRight (104).withSizeKeepingCentre (104, 30);
        hr.removeFromRight (14);
        quantumRect = hr.removeFromRight (juce::jmin (330, juce::jmax (180, hr.getWidth() / 2)))
                        .withSizeKeepingCentre (juce::jmin (330, juce::jmax (180, hr.getWidth() / 2)), 26)
                        .translated (0, 7);
        const int qw = quantumRect.getWidth() / (int) quantumCells.size();
        for (size_t i = 0; i < quantumCells.size(); ++i)
            quantumCells[i] = quantumRect.withX (quantumRect.getX() + (int) i * qw).withWidth (qw);

        b.removeFromTop ((int) T::gap3);
        gridRect = b.reduced (12, 0);
        const int columns = juce::jmax (1, getNumColumns ? getNumColumns() : 1);
        const int sceneWidth = 132;
        const int available = gridRect.getWidth() - sceneWidth - 10;
        columnWidth = juce::jlimit (96, 280, available / columns);
        columnsX = gridRect.getX();
        sceneX = juce::jmin (columnsX + columns * columnWidth + 10, gridRect.getRight() - sceneWidth);
        const int headerH = 54, stopH = 30;
        rowsY = gridRect.getY() + headerH + 6;
        rowHeight = juce::jlimit (30, 76, (gridRect.getHeight() - headerH - 6 - stopH - 12) / numScenes);
        sceneHeaderRect = { sceneX, gridRect.getY(), sceneWidth, headerH };
    }

    juce::Rectangle<int> columnHeaderRect (int c) const
    { return { columnsX + c * columnWidth + 2, gridRect.getY(), columnWidth - 4, 54 }; }
    juce::Rectangle<int> cellRect (int c, int s) const
    { return { columnsX + c * columnWidth + 2, rowsY + s * rowHeight + 2, columnWidth - 4, rowHeight - 4 }; }
    juce::Rectangle<int> stopRect (int c) const
    { return { columnsX + c * columnWidth + 2, rowsY + numScenes * rowHeight + 8, columnWidth - 4, 26 }; }
    juce::Rectangle<int> sceneRect (int s) const
    { return { sceneX, rowsY + s * rowHeight + 2, sceneHeaderRect.getWidth(), rowHeight - 4 }; }

    bool hitCell (juce::Point<int> p, int& c, int& s) const
    {
        const int columns = getNumColumns ? getNumColumns() : 0;
        for (int ci = 0; ci < columns; ++ci)
            for (int si = 0; si < numScenes; ++si)
                if (cellRect (ci, si).contains (p)) { c = ci; s = si; return true; }
        return false;
    }

    static juce::String dot() { return juce::String (juce::CharPointer_UTF8 ("  \xc2\xb7  ")); }

    static juce::String lengthText (double beats)
    {
        if (beats >= 4.0 && std::fmod (beats, 4.0) < 1.0e-6)
        {
            const int bars = (int) (beats / 4.0);
            return juce::String (bars) + (bars == 1 ? " bar" : " bars");
        }
        return juce::String (beats, beats == std::floor (beats) ? 0 : 2) + " beats";
    }

    static void drawPlayGlyph (juce::Graphics& g, juce::Rectangle<float> r, juce::Colour c)
    {
        juce::Path p;
        p.addTriangle (r.getX(), r.getY(), r.getX(), r.getBottom(), r.getRight(), r.getCentreY());
        g.setColour (c);
        g.fillPath (p);
    }
    static void drawStopGlyph (juce::Graphics& g, juce::Rectangle<float> r, juce::Colour c)
    {
        g.setColour (c);
        g.fillRoundedRectangle (r, 1.5f);
    }

    void showCellMenu (int c, int s, const Cell& cell)
    {
        juce::PopupMenu m;
        const bool canGrab = getColumn && getColumn (c).canGrab;
        if (cell.valid)
        {
            m.addItem (1, "Launch");
            m.addSeparator();
            juce::PopupMenu len;
            for (int bars : { 1, 2, 4, 8, 16, 32 })
                len.addItem (100 + bars, juce::String (bars) + (bars == 1 ? " bar" : " bars"),
                             true, std::abs (cell.lengthBeats - bars * 4.0) < 1.0e-6);
            m.addSubMenu ("Length", len);
            m.addItem (2, "Loop", true, cell.loop);
            m.addItem (3, "Grab again from here", canGrab);
            m.addSeparator();
            m.addItem (4, "Delete clip");
        }
        else
        {
            for (int bars : { 1, 2, 4, 8, 16 })
                m.addItem (200 + bars, "Grab " + juce::String (bars) + (bars == 1 ? " bar" : " bars") + " from here", canGrab);
        }
        juce::Component::SafePointer<SessionView> safe (this);
        stemdeck::inBlocksLook (m).showMenuAsync (juce::PopupMenu::Options().withTargetComponent (this)
                             .withTargetScreenArea (localAreaToGlobal (cellRect (c, s))),
            [safe, c, s, cell] (int r)
            {
                if (safe == nullptr || r == 0) return;
                auto& v = *safe;
                if (r == 1 && v.launchClip) v.launchClip (c, s);
                else if (r == 2 && v.setClipLoop) v.setClipLoop (c, s, ! cell.loop);
                else if (r == 3 && v.grabClip) v.grabClip (c, s, cell.lengthBeats);
                else if (r == 4 && v.deleteClip) v.deleteClip (c, s);
                else if (r > 100 && r < 200 && v.setClipLength) v.setClipLength (c, s, (r - 100) * 4.0);
                else if (r > 200 && v.grabClip) v.grabClip (c, s, (r - 200) * 4.0);
                v.repaint();
            });
    }

    void renameScene (int s)
    {
        auto* w = new juce::AlertWindow ("Rename scene", {}, juce::MessageBoxIconType::NoIcon, this);
        w->addTextEditor ("name", getSceneName ? getSceneName (s) : juce::String());
        w->addButton ("Rename", 1, juce::KeyPress (juce::KeyPress::returnKey));
        w->addButton ("Cancel", 0, juce::KeyPress (juce::KeyPress::escapeKey));
        juce::Component::SafePointer<SessionView> safe (this);
        w->enterModalState (true, juce::ModalCallbackFunction::create ([safe, w, s] (int r)
        {
            if (safe != nullptr && r == 1 && safe->setSceneName)
                safe->setSceneName (s, w->getTextEditorContents ("name").trim());
            if (safe != nullptr) safe->repaint();
        }), true);
    }
};
