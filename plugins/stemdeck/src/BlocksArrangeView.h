#pragma once

// ─────────────────────────────────────────────────────────────────────────────
// BlocksArrangeView — the default Arrange surface.
//
// One row per stem, one solid block per stretch a channel was heard. Pull a block's
// end and the next block's start follows, so a transition moves as one thing. The
// black bar says in words what is selected and holds the few edits a mix needs.
//
// Anything that is not a stem (a mic, an instrument, an imported file, a take not yet
// split) gets its own row: nothing audible is missing from this screen. Finer work
// (automation, splitting, routing) is in the full timeline behind "All tracks".
//
// It owns no arrangement state. The editor pushes an ArrangeModel and wires Callbacks
// to ArrangementRecorderView, whose clips are the single source of truth.
// ─────────────────────────────────────────────────────────────────────────────

#include "BlocksPerformView.h"

namespace stemdeck::blocks
{

struct ArrangeBlock
{
    int lane = -1, clip = -1;
    juce::String letter, title;
    double start = 0.0, end = 0.0, head = 0.0, tail = 0.0;
    bool hasAudio = true;                        // false: a MIDI clip, drawn without a waveform
    bool sameAs (const ArrangeBlock& o) const noexcept
    {
        return lane == o.lane && clip == o.clip && letter == o.letter && title == o.title && start == o.start
            && end == o.end && head == o.head && tail == o.tail && hasAudio == o.hasAudio;
    }
};
struct ArrangeRow
{
    int lane = -1, stem = -1;
    juce::String name;
    bool on = true;
    std::vector<ArrangeBlock> blocks;
};
struct ArrangeModel
{
    std::vector<ArrangeRow> rows;
    int selectedLane = -1, selectedClip = -1;
    double seconds = 0.0, position = 0.0, barSeconds = 2.0;
    bool playing = false, recording = false;
    juce::String emptyTitle, emptyDetail;
    MixSentence words;                           // bar, left
    int wordStem = -1;                           // colours the main action
    juce::String giveLabel, fadeLabel { "Fade the end" }, offer;   // offer: a one-click suggestion, or empty
    bool canLonger = false, canShorter = false, canFade = false, canGive = false, canUndo = false;
    bool hasTake = false;
    juce::String tempo;
};

class BlocksArrangeView : public juce::Component, public juce::FileDragAndDropTarget
{
public:
    struct Callbacks
    {
        std::function<void (int lane, int clip)> onSelect, onDelete;
        std::function<void (int lane)> onToggleRow;
        std::function<void (double seconds)> onSeek;
        // Edge drag: begin, then total seconds from where it started, then done.
        std::function<void (int lane, int clip)> onDragBegin;
        std::function<void (int lane, int clip, bool endEdge, double seconds, bool alone)> onDrag;
        std::function<void()> onDragEnd;
        std::function<void (double bars)> onResize;
        std::function<void()> onFade, onGive, onPlay, onRecord, onUndo, onAllTracks, onTempo, onExport, onOffer;
        std::function<std::vector<float> (int lane, int clip, int count)> getPeaks;
        std::function<void (const juce::StringArray&, double seconds)> onDropFiles;
    } callbacks;

    BlocksArrangeView()
    {
        setComponentID ("blocks-arrange");
        setTitle ("Arrange");
        for (auto* b : buttons()) addAndMakeVisible (*b);
        auto wire = [this] (BlockButton& b, auto member, const char* tip)
        { b.setTooltip (tip); b.onClick = [this, member] { if (callbacks.*member) (callbacks.*member)(); }; };
        wire (fade,   &Callbacks::onFade,   "Fade this block out over its last four bars, or cut it clean again");
        wire (give,   &Callbacks::onGive,   "End this block at the red line and start the next one there");
        wire (play,   &Callbacks::onPlay,   "Play the mix from the red line");
        wire (record, &Callbacks::onRecord, "Perform another take. This one is kept.");
        wire (undo,   &Callbacks::onUndo,   "Undo the last edit");
        wire (all,    &Callbacks::onAllTracks, "The full timeline: every track, automation, splitting and routing");
        wire (tempo,  &Callbacks::onTempo,  "Export the mix at another tempo. Everything re-times; the key stays.");
        wire (exportMix, &Callbacks::onExport, "Render the mix to a file");
        wire (offer,  &Callbacks::onOffer,  "Replace the channel recordings with one row per stem. You can undo it.");
        longer.setTooltip ("Pull the end 8 bars later. The next block follows.");
        shorter.setTooltip ("Pull the end 8 bars earlier. The next block follows.");
        longer.onClick  = [this] { if (callbacks.onResize) callbacks.onResize (8.0); };
        shorter.onClick = [this] { if (callbacks.onResize) callbacks.onResize (-8.0); };
        handle.onBegin = [this] { beginDrag (model.selectedLane, model.selectedClip); };
        handle.onMove  = [this] (int dx, bool alone) { drag (true, dx, alone); };
        handle.onEnd   = [this] { endDrag(); };
        addChildComponent (handle);
        addAndMakeVisible (playhead);
        playhead.setInterceptsMouseClicks (false, false);
    }

    void setModel (ArrangeModel m)
    {
        bool rebuilt = m.rows.size() != model.rows.size(), moved = m.seconds != model.seconds;
        for (size_t r = 0; ! rebuilt && r < m.rows.size(); ++r)
        {
            const auto& a = m.rows[r]; const auto& b = model.rows[r];
            rebuilt = a.lane != b.lane || a.stem != b.stem || a.name != b.name || a.blocks.size() != b.blocks.size();
            for (size_t i = 0; ! rebuilt && i < a.blocks.size(); ++i)
            {
                rebuilt = a.blocks[i].lane != b.blocks[i].lane || a.blocks[i].clip != b.blocks[i].clip;
                moved = moved || ! a.blocks[i].sameAs (b.blocks[i]);
            }
            moved = moved || a.on != b.on;
        }
        const bool selection = m.selectedLane != model.selectedLane || m.selectedClip != model.selectedClip;
        const bool barChanged = m.words.headline != model.words.headline || m.words.detail != model.words.detail
                             || m.emptyTitle != model.emptyTitle || m.emptyDetail != model.emptyDetail;
        const bool offerChanged = m.offer != model.offer;
        model = std::move (m);
        if (rebuilt) rebuild();
        if (rebuilt || moved || offerChanged) resized();
        else if (selection) placeHandle();
        if (rebuilt || moved || selection) { repaint(); for (auto& b : blocks) b->repaint(); }
        else if (barChanged) repaint();
        pushState();
    }
    const ArrangeModel& getModel() const noexcept { return model; }
    void peaksChanged() { for (auto& b : blocks) { b->peaks.clear(); b->repaint(); } }
    juce::Component* blockComponent (int lane, int clip) const
    { for (auto& b : blocks) if (b->data.lane == lane && b->data.clip == clip) return b.get(); return nullptr; }

    void resized() override
    {
        namespace T = stemdeck::tokens;
        const bool compact = getHeight() < 600;
        auto area = getLocalBounds();
        barBounds = area.removeFromBottom (compact ? 138 : 164);
        layoutBar (compact);
        area = area.reduced (kMargin, 0);
        ruler = area.removeFromTop (30).withTrimmedLeft (nameWidth());
        area.removeFromBottom (T::gap6);
        board = area.withTrimmedLeft (nameWidth());
        const int n = (int) model.rows.size();
        // Rows share the height. A row that cannot have kMinRow scrolls instead of shrinking away.
        shownRows = n > 0 ? juce::jlimit (1, n, (area.getHeight() + T::gap6) / (kMinRow + T::gap6)) : 0;
        firstRow = juce::jlimit (0, juce::jmax (0, n - shownRows), firstRow);
        const int h = shownRows > 0 ? (area.getHeight() - T::gap6 * (shownRows - 1)) / shownRows : 0;
        size_t next = 0;
        for (int r = 0; r < n; ++r)
        {
            const bool shown = r >= firstRow && r < firstRow + shownRows;
            auto bounds = shown ? area.removeFromTop (h) : juce::Rectangle<int>();
            if (shown) area.removeFromTop (T::gap6);
            auto& name = *names[(size_t) r];
            name.setVisible (shown);
            name.setBounds (bounds.removeFromLeft (shown ? nameWidth() : 0).withTrimmedRight (T::gap6));

            auto& row = model.rows[(size_t) r];
            std::vector<BlockShape> shapes;
            for (const auto& b : row.blocks) shapes.push_back ({ b.start, b.end, b.head, b.tail, 0 });
            const int strips = arrangeStrips (shapes);
            for (size_t i = 0; i < row.blocks.size(); ++i, ++next)
            {
                auto& c = *blocks[next];
                c.data = row.blocks[i];
                c.stem = row.stem;
                c.on = row.on;
                const double from = juce::jmax (viewStart, c.data.start), to = juce::jmin (viewStart + span(), c.data.end);
                c.setVisible (shown && to > from);
                if (! c.isVisible()) continue;
                const int y = bounds.getY() + bounds.getHeight() * shapes[i].strip / strips;
                const int bottom = bounds.getY() + bounds.getHeight() * (shapes[i].strip + 1) / strips - (strips > 1 && shapes[i].strip + 1 < strips ? 2 : 0);
                const int x0 = xOf (c.data.start), x1 = juce::jmax (x0 + 3, xOf (c.data.end));
                const int left = juce::jmax (x0, board.getX()), right = juce::jmin (x1, board.getRight());
                c.headX = (float) (xOf (c.data.start + shapes[i].head) - left);
                c.tailX = (float) (xOf (c.data.end - shapes[i].tail) - left);
                c.startX = (float) (x0 - left); c.endX = (float) (x1 - left);
                c.setBounds (left, y, juce::jmax (3, right - left), juce::jmax (4, bottom - y));
            }
        }
        placeHandle();
        placePlayhead();
    }

    void paint (juce::Graphics& g) override
    {
        namespace T = stemdeck::tokens;
        g.fillAll (T::c (T::bgApp));
        if (model.rows.empty())
        {
            auto r = getLocalBounds().withBottom (barBounds.getY()).withSizeKeepingCentre (getWidth() - 2 * kMargin, 70);
            g.setColour (T::c (T::fgPrimary));
            g.setFont (T::display (26.0f));
            g.drawFittedText (model.emptyTitle, r.removeFromTop (38), juce::Justification::centred, 1);
            g.setColour (T::c (T::fgMuted));
            g.setFont (T::ui (T::tBody + 1.0f));
            g.drawFittedText (model.emptyDetail, r, juce::Justification::centredTop, 2);
        }
        else
        {
            g.setColour (T::c (T::fgMuted));
            g.setFont (T::numeric (13.0f));
            const double step = tickSeconds();
            for (double t = std::ceil (viewStart / step) * step; t <= viewStart + span() + 0.001; t += step)
                if (const int x = xOf (t); x + 44 <= getWidth())
                    g.drawText (clock (t), x, ruler.getY(), 60, ruler.getHeight(), juce::Justification::centredLeft, false);
            if (shownRows < (int) model.rows.size())
            {
                g.setFont (T::ui (T::tSmall));
                g.drawText ("Rows " + juce::String (firstRow + 1) + " to " + juce::String (firstRow + shownRows) + " of "
                                + juce::String ((int) model.rows.size()), kMargin, ruler.getY(), nameWidth() - 4, ruler.getHeight(),
                            juce::Justification::centredLeft, true);
            }
        }
        g.setColour (T::c (T::barFace));
        g.fillRect (barBounds);
        auto words = wordsBounds;
        g.setColour (T::c (T::barText));
        g.setFont (T::display (24.0f));
        g.drawFittedText (model.words.headline, words.removeFromTop (34), juce::Justification::centredLeft, 1, 0.75f);
        g.setColour (T::c (T::barTextDim));
        g.setFont (T::ui (14.0f));
        g.drawFittedText (model.words.detail, words, juce::Justification::topLeft, 3, 1.0f);
    }

    void mouseDown (const juce::MouseEvent& e) override { if (e.y < barBounds.getY() && e.x >= board.getX() - 4) seekTo (e.x); }
    void mouseDrag (const juce::MouseEvent& e) override { if (e.getMouseDownY() < barBounds.getY() && e.getMouseDownX() >= board.getX() - 4) seekTo (e.x); }
    void mouseWheelMove (const juce::MouseEvent& e, const juce::MouseWheelDetails& w) override
    {
        if (e.mods.isCommandDown()) { zoomAt (timeAt (e.getEventRelativeTo (this).x), std::pow (2.0, (double) w.deltaY * 2.0)); return; }
        if (zoom > 1.0 && std::abs (w.deltaX) >= std::abs (w.deltaY)) { viewStart -= w.deltaX * span(); clampView(); resized(); repaint(); return; }
        if (shownRows >= (int) model.rows.size()) return;
        wheel -= w.deltaY;
        if (std::abs (wheel) < 0.15f) return;
        firstRow += wheel > 0.0f ? 1 : -1; wheel = 0.0f;
        resized(); repaint();
    }
    void mouseMagnify (const juce::MouseEvent& e, float scale) override { zoomAt (timeAt (e.getEventRelativeTo (this).x), scale); }
    bool isInterestedInFileDrag (const juce::StringArray& files) override { return ! files.isEmpty(); }
    void filesDropped (const juce::StringArray& files, int x, int) override
    { if (callbacks.onDropFiles) callbacks.onDropFiles (files, x >= board.getX() && ! model.rows.empty() ? timeAt (x) : 0.0); }

private:
    static constexpr int kMargin = 24, kMinRow = 44, kEdgeGrab = 8;
    int nameWidth() const { return getWidth() < 1100 ? 84 : 96; }
    double span() const { return juce::jmax (1.0, model.seconds) / zoom; }
    int xOf (double t) const { return board.getX() + juce::roundToInt ((t - viewStart) / span() * board.getWidth()); }
    double timeAt (int x) const { return juce::jlimit (0.0, juce::jmax (1.0, model.seconds), viewStart + (double) (x - board.getX()) / juce::jmax (1, board.getWidth()) * span()); }
    void clampView() { viewStart = juce::jlimit (0.0, juce::jmax (0.0, juce::jmax (1.0, model.seconds) - span()), viewStart); }
    void zoomAt (double t, double factor)
    {
        const double before = span();
        zoom = juce::jlimit (1.0, juce::jmax (1.0, model.seconds / (model.barSeconds * 4.0)), zoom * factor);
        viewStart = t - (t - viewStart) * span() / before;
        clampView(); resized(); repaint();
    }
    double tickSeconds() const
    {
        for (const double s : { 1.0, 2.0, 5.0, 10.0, 15.0, 30.0, 60.0, 120.0, 300.0, 600.0, 1200.0 })
            if (s / span() * board.getWidth() >= 86.0) return s;
        return 3600.0;
    }
    static juce::String clock (double s)
    { const int t = juce::roundToInt (s); return juce::String (t / 60) + ":" + juce::String (t % 60).paddedLeft ('0', 2); }
    void seekTo (int x) { if (callbacks.onSeek && ! model.rows.empty()) callbacks.onSeek (timeAt (x)); }

    void beginDrag (int lane, int clip) { dragLane = lane; dragClip = clip; if (callbacks.onDragBegin) callbacks.onDragBegin (lane, clip); }
    void drag (bool endEdge, int dx, bool alone)
    { if (callbacks.onDrag) callbacks.onDrag (dragLane, dragClip, endEdge, (double) dx / juce::jmax (1, board.getWidth()) * span(), alone); }
    void endDrag() { if (callbacks.onDragEnd) callbacks.onDragEnd(); }

    // One stretch of one channel on one row.
    class Block : public juce::Component, public juce::SettableTooltipClient
    {
    public:
        explicit Block (BlocksArrangeView& v) : view (v)
        {
            setWantsKeyboardFocus (true);
            setTooltip ("Click to select. Drag an end to run it longer or shorter; hold Option to move only this block.");
        }
        BlocksArrangeView& view;
        ArrangeBlock data;
        int stem = -1;
        bool on = true;
        float startX = 0, headX = 0, tailX = 0, endX = 0;
        std::vector<float> peaks; juce::String peakKey;

        juce::Path outline() const
        {
            const float h = (float) getHeight();
            juce::Path p;
            p.startNewSubPath (headX, 0.0f);
            p.lineTo (endX, 0.0f);
            p.lineTo (tailX, h);
            p.lineTo (startX, h);
            p.closeSubPath();
            return p;    // the component itself clips what runs past the window
        }
        bool hitTest (int x, int y) override { return edgeAt (x) != 0 || outline().contains ((float) x, (float) y); }
        int edgeAt (int x) const      // -1 start, +1 end, 0 body
        {
            if (getWidth() < 3 * kEdgeGrab) return 0;
            if (std::abs ((float) x - endX) <= kEdgeGrab) return 1;
            if (std::abs ((float) x - startX) <= kEdgeGrab) return -1;
            return 0;
        }
        void mouseMove (const juce::MouseEvent& e) override
        { setMouseCursor (edgeAt (e.x) != 0 ? juce::MouseCursor::LeftRightResizeCursor : juce::MouseCursor::PointingHandCursor); }
        void mouseDown (const juce::MouseEvent& e) override
        {
            edge = edgeAt (e.x);
            dragging = false;
            if (view.callbacks.onSelect) view.callbacks.onSelect (data.lane, data.clip);
            if (edge == 0) view.seekTo (e.getEventRelativeTo (&view).x);
        }
        void mouseDrag (const juce::MouseEvent& e) override
        {
            if (edge == 0) return;
            if (! dragging) { if (! e.mouseWasDraggedSinceMouseDown()) return; dragging = true; view.beginDrag (data.lane, data.clip); }
            view.drag (edge > 0, e.getScreenX() - e.getMouseDownScreenX(), e.mods.isAltDown());
        }
        void mouseUp (const juce::MouseEvent&) override { if (dragging) view.endDrag(); dragging = false; }
        bool keyPressed (const juce::KeyPress& k) override
        {
            if (k == juce::KeyPress::deleteKey || k == juce::KeyPress::backspaceKey) { if (view.callbacks.onDelete) view.callbacks.onDelete (data.lane, data.clip); return true; }
            if (k == juce::KeyPress::returnKey) { if (view.callbacks.onSelect) view.callbacks.onSelect (data.lane, data.clip); return true; }
            const int code = k.getKeyCode();
            if (code != juce::KeyPress::leftKey && code != juce::KeyPress::rightKey) return false;
            if (view.callbacks.onSelect) view.callbacks.onSelect (data.lane, data.clip);
            if (view.callbacks.onResize) view.callbacks.onResize (code == juce::KeyPress::rightKey ? 1.0 : -1.0);
            return true;
        }
        std::unique_ptr<juce::AccessibilityHandler> createAccessibilityHandler() override
        {
            return std::make_unique<juce::AccessibilityHandler> (*this, juce::AccessibilityRole::button,
                juce::AccessibilityActions().addAction (juce::AccessibilityActionType::press,
                    [this] { if (view.callbacks.onSelect) view.callbacks.onSelect (data.lane, data.clip); }));
        }
        void paint (juce::Graphics& g) override
        {
            namespace T = stemdeck::tokens;
            const auto shape = outline();
            g.setColour (! on ? T::c (T::blockOff) : stem >= 0 ? T::blockFill (stem) : T::c (T::bgWell2));
            g.fillPath (shape);
            {
                juce::Graphics::ScopedSaveState save (g);
                g.reduceClipRegion (shape);
                const auto ink = T::c (on ? T::blockInk : T::fgMuted);
                const bool label = getHeight() >= 18 && getWidth() >= 26;
                if (data.hasAudio)
                {
                    auto r = getLocalBounds().toFloat().withTrimmedTop (label && getHeight() >= 60 ? 24.0f : 4.0f).withTrimmedBottom (6.0f);
                    const int count = juce::jmax (1, (int) ((endX - startX) / (float) paintkit::kBarPitch));
                    const auto key = juce::String (count) + "|" + juce::String (data.start, 4) + "|" + juce::String (data.end, 4)
                                   + "|" + juce::String (data.head, 4) + "|" + juce::String (data.tail, 4);
                    if ((peaks.empty() || key != peakKey) && view.callbacks.getPeaks)
                    { peaks = view.callbacks.getPeaks (data.lane, data.clip, count); peakKey = key; }
                    g.setColour (label && getHeight() < 60 ? ink.withAlpha (0.35f) : ink);
                    for (int i = 0; i < (int) peaks.size(); ++i)
                    {
                        const float x = startX + (float) (i * paintkit::kBarPitch) + 1.0f;
                        if (x < -4.0f || x > (float) getWidth()) continue;
                        // Drawn on a gentle curve: a quiet stem keeps a readable shape.
                        const float h = juce::jmax (1.0f, std::pow (juce::jmax (0.0f, peaks[(size_t) i] - 0.018f), 0.6f) * r.getHeight());
                        g.fillRect (x, r.getCentreY() - h * 0.5f, (float) paintkit::kBarWidth, h);
                    }
                }
                if (label)
                {
                    const int x = juce::jmax (0, (int) headX) + 10;
                    g.setColour (ink);
                    g.setFont (T::display (14.0f));
                    g.drawText ((data.letter + " " + data.title).trim(), x, 3, juce::jmax (0, (int) juce::jmin (endX, (float) getWidth()) - x - 4), 20,
                                juce::Justification::centredLeft, true);
                }
            }
            // A white seam between neighbours; a black outline on the selected block.
            const bool selected = data.lane == view.model.selectedLane && data.clip == view.model.selectedClip;
            juce::Graphics::ScopedSaveState save (g);
            g.reduceClipRegion (shape);
            g.setColour (T::c (selected ? T::blockInk : T::bgApp));
            g.strokePath (shape, juce::PathStrokeType (selected ? 8.0f : 4.0f));
            if (hasKeyboardFocus (true) && ! selected) { g.setColour (T::c (T::blockInk)); g.strokePath (shape, juce::PathStrokeType (4.0f)); }
        }
        void focusGained (FocusChangeType) override { repaint(); }
        void focusLost (FocusChangeType) override { repaint(); }
    private:
        int edge = 0; bool dragging = false;
    };

    // The grip on the end of the selected block.
    class Handle : public juce::Component, public juce::SettableTooltipClient
    {
    public:
        Handle() { setMouseCursor (juce::MouseCursor::LeftRightResizeCursor);
                   setTooltip ("Drag to move where this block ends. The next one follows; hold Option to leave it."); }
        std::function<void()> onBegin, onEnd;
        std::function<void (int dx, bool alone)> onMove;
        void mouseDown (const juce::MouseEvent&) override { moved = false; }
        void mouseDrag (const juce::MouseEvent& e) override
        {
            if (! moved) { if (! e.mouseWasDraggedSinceMouseDown()) return; moved = true; if (onBegin) onBegin(); }
            if (onMove) onMove (e.getScreenX() - e.getMouseDownScreenX(), e.mods.isAltDown());
        }
        void mouseUp (const juce::MouseEvent&) override { if (moved && onEnd) onEnd(); moved = false; }
        void paint (juce::Graphics& g) override
        {
            namespace T = stemdeck::tokens;
            g.setColour (T::c (T::blockInk));
            g.fillRoundedRectangle (getLocalBounds().toFloat(), T::radiusControl);
            g.setColour (T::c (T::barText));
            const auto c = getLocalBounds().toFloat().getCentre();
            for (const float d : { -1.0f, 1.0f })
            {
                juce::Path p;
                p.startNewSubPath (c.x + d * 4.0f, c.y - 5.0f); p.lineTo (c.x + d * 9.0f, c.y); p.lineTo (c.x + d * 4.0f, c.y + 5.0f);
                g.strokePath (p, juce::PathStrokeType (2.2f));
            }
        }
    private:
        bool moved = false;
    };

    // Row name; pressing it silences the row.
    class RowName : public juce::Button
    {
    public:
        RowName() : juce::Button ("row") { setWantsKeyboardFocus (true); setTooltip ("Click to silence this row, or bring it back"); }
        void paintButton (juce::Graphics& g, bool over, bool) override
        {
            namespace T = stemdeck::tokens;
            const bool on = getToggleState();
            auto r = getLocalBounds();
            g.setColour (T::c (! on ? T::fgMuted : over ? T::fgSecondary : T::fgPrimary));
            g.setFont (T::display (17.0f));
            if (! on && r.getHeight() >= 44)
            {
                auto middle = r.withSizeKeepingCentre (r.getWidth(), 40);
                g.drawFittedText (getButtonText(), middle.removeFromTop (22), juce::Justification::centredLeft, 1, 0.8f);
                g.setFont (T::ui (T::tBody));
                g.drawText ("Off", middle, juce::Justification::centredLeft, false);
            }
            else g.drawFittedText (getButtonText(), r, juce::Justification::centredLeft, 2, 0.8f);
            paintkit::focusRing (g, *this, T::c (T::fgPrimary));
        }
    };
    struct Playhead : public juce::Component
    { void paint (juce::Graphics& g) override { g.fillAll (stemdeck::tokens::c (stemdeck::tokens::meterHot)); } };

    void rebuild()
    {
        blocks.clear(); names.clear();
        for (const auto& row : model.rows)
        {
            auto name = std::make_unique<RowName>();
            const int lane = row.lane;
            name->onClick = [this, lane] { if (callbacks.onToggleRow) callbacks.onToggleRow (lane); };
            addAndMakeVisible (*name);
            names.push_back (std::move (name));
            for (const auto& b : row.blocks)
            {
                auto c = std::make_unique<Block> (*this);
                c->data = b;
                addAndMakeVisible (*c);
                blocks.push_back (std::move (c));
            }
        }
        handle.toFront (false);
        playhead.toFront (false);
    }

    void pushState()
    {
        for (size_t r = 0; r < names.size(); ++r)
        {
            auto& n = *names[r]; const auto& row = model.rows[r];
            if (n.getButtonText() != row.name) n.setButtonText (row.name);
            if (n.getToggleState() != row.on) { n.setToggleState (row.on, juce::dontSendNotification); n.repaint(); }
            n.setTitle (row.name + (row.on ? ", on" : ", off"));
        }
        for (auto& b : blocks)
            if (const auto t = (b->data.letter + " " + b->data.title + ", " + clock (b->data.start) + " to " + clock (b->data.end)).trim(); b->getTitle() != t) b->setTitle (t);
        auto name = [] (juce::Button& b, const juce::String& t) { if (b.getButtonText() != t) { b.setButtonText (t); b.setTitle (t); } };
        name (play, model.playing ? "Stop" : "Play from here");
        name (give, model.giveLabel.isNotEmpty() ? model.giveLabel : juce::String ("Hand over now"));
        name (fade, model.fadeLabel);
        name (record, model.recording ? "Recording" : model.hasTake ? "Record another take" : "Record a take");
        name (tempo, model.tempo);
        name (offer, model.offer);
        longer.setEnabled (model.canLonger); shorter.setEnabled (model.canShorter);
        fade.setEnabled (model.canFade); give.setEnabled (model.canGive); undo.setEnabled (model.canUndo);
        play.setEnabled (model.hasTake && ! model.recording); record.setEnabled (! model.recording);
        exportMix.setEnabled (model.hasTake && ! model.recording); tempo.setEnabled (model.hasTake && ! model.recording);
        longer.setAccent (model.wordStem);
        placePlayhead();
    }
    void placeHandle()
    {
        for (auto& b : blocks)
            if (b->isVisible() && b->data.lane == model.selectedLane && b->data.clip == model.selectedClip
                && b->endX <= (float) b->getWidth() + 1.0f)
            {
                const int h = juce::jmin (52, b->getHeight()), w = juce::jmin (48, juce::jmax (28, h));
                handle.setBounds (juce::jmin (b->getX() + (int) b->endX - w / 2, getWidth() - w), b->getBounds().getCentreY() - h / 2, w, h);
                handle.setVisible (true);
                return;
            }
        handle.setVisible (false);
    }
    void placePlayhead()
    {
        const bool show = ! model.rows.empty() && model.position >= viewStart - 0.001 && model.position <= viewStart + span() + 0.001;
        if (model.playing && ! show && zoom > 1.0) { viewStart = model.position - span() * 0.1; clampView(); resized(); repaint(); return; }
        playhead.setVisible (show);
        if (show) playhead.setBounds (xOf (model.position) - 1, ruler.getBottom() - 6, 3, barBounds.getY() - ruler.getBottom() + 4);
    }
    std::array<BlockButton*, 11> buttons()
    { return { &longer, &shorter, &fade, &give, &play, &record, &undo, &all, &tempo, &exportMix, &offer }; }

    void layoutBar (bool compact)
    {
        namespace T = stemdeck::tokens;
        namespace L = stemdeck::layout;
        const int h = compact ? 44 : 52, rowGap = T::gap6;
        auto inner = barBounds.reduced (kMargin, 0);
        inner = inner.withSizeKeepingCentre (inner.getWidth(), h * 2 + rowGap);
        const bool offering = model.offer.isNotEmpty();
        const auto cells = L::columns (inner, { L::Item::flexible (200, 330, 1.0f, 9, T::gap10), L::Item::fixed (juce::jmin (560, inner.getWidth() * 56 / 100), 10, 0) });
        wordsBounds = cells[0];
        auto right = inner.withLeft (cells[1].isEmpty() ? inner.getX() : cells[1].getX() - juce::jmin (90, juce::jmax (0, cells[0].getWidth() - 330)));
        wordsBounds.setRight (right.getX() - T::gap10);
        auto top = right.removeFromTop (h); right.removeFromTop (rowGap);
        auto place = [] (juce::Component& c, juce::Rectangle<int> b) { c.setVisible (! b.isEmpty()); c.setBounds (b); };
        const auto a = L::columns (top, { L::Item::flexible (92, 122, 0.0f, 9, T::gap6), L::Item::flexible (96, 130, 0.0f, 9, T::gap6),
                                          L::Item::flexible (90, 120, 0.0f, 8, T::gap6), L::Item::flexible (94, 124, 0.0f, 8, T::gap6),
                                          L::Item::flexible (0, 0, 1.0f, 1, 0), L::Item::fixed (64, 7, 0) });
        place (longer, a[0]); place (shorter, a[1]); place (fade, a[2]); place (give, a[3]); place (undo, a[5]);
        const auto b = L::columns (right, { L::Item::flexible (104, 134, 0.0f, 9, T::gap6),
                                            L::Item::flexible (130, 162, 0.0f, 8, T::gap6),
                                            L::Item::flexible (74, 84, 0.0f, 6, T::gap6),
                                            L::Item::flexible (0, 0, 1.0f, 1, 0),
                                            L::Item::flexible (76, 84, 0.0f, 7, T::gap6), L::Item::flexible (86, 104, 0.0f, 10, 0) });
        place (play, b[0]);
        place (offer, offering ? b[1] : juce::Rectangle<int>());
        place (record, offering ? juce::Rectangle<int>() : b[1]);
        place (all, b[2]); place (tempo, b[4]); place (exportMix, b[5]);
    }

    ArrangeModel model;
    std::vector<std::unique_ptr<Block>> blocks;
    std::vector<std::unique_ptr<RowName>> names;
    juce::Rectangle<int> barBounds, wordsBounds, ruler, board;
    int firstRow = 0, shownRows = 0, dragLane = -1, dragClip = -1;
    float wheel = 0.0f;
    double zoom = 1.0, viewStart = 0.0;
    Handle handle;
    Playhead playhead;
    BlockButton longer { "8 bars longer", BlockButton::Style::bar }, shorter { "8 bars shorter", BlockButton::Style::bar },
                fade { "Fade the end", BlockButton::Style::bar }, give { "Hand over now", BlockButton::Style::bar },
                play { "Play from here", BlockButton::Style::barPrimary }, record { "Record a take", BlockButton::Style::bar },
                undo { "Undo", BlockButton::Style::bar }, all { "All tracks", BlockButton::Style::bar },
                tempo { "Tempo", BlockButton::Style::bar }, exportMix { "Export mix", BlockButton::Style::barPrimary },
                offer { "Split into stems", BlockButton::Style::barPrimary };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (BlocksArrangeView)
};

} // namespace stemdeck::blocks
