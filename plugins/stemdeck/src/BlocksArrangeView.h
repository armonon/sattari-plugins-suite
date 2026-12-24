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
// The ruler counts bars on the take's own clock (BarGrid). Drags land on the lines that
// are drawn: bars, and beats once they are far enough apart to see. Between ruler and
// rows sit the songs with their sections, and one pill per handover: drag it and every
// stem in it moves together.
//
// It owns no arrangement state. The editor pushes an ArrangeModel and wires Callbacks
// to ArrangementRecorderView, whose clips are the single source of truth.
// ─────────────────────────────────────────────────────────────────────────────

#include "StemDeckLookAndFeel.h"
#include "BarGrid.h"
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
    // The row's own level and pitch. Pitch only on stem rows that can be rendered again
    // from their song; `pitchWhy` says why not, `pitchBusy` what is being done now.
    float levelDb = 0.0f;
    int pitch = 0;
    bool canPitch = false;
    juce::String pitchWhy, pitchBusy;
};
// One channel giving way to the next. `index` is the editor's own number for it.
struct ArrangeHandover { int index = -1; juce::String name; double start = 0.0, end = 0.0; };
struct ArrangeSection { juce::String name; double start = 0.0, end = 0.0; float energy = 0.0f; };
struct ArrangeSong { juce::String letter, title; double start = 0.0, end = 0.0; std::vector<ArrangeSection> sections; };
struct ArrangeModel
{
    std::shared_ptr<const BarGrid> grid;         // never null once a take is shown
    std::vector<ArrangeHandover> handovers;
    std::vector<ArrangeSong> songs;
    int selectedHandover = -1;                   // else a block, or nothing
    std::vector<ArrangeRow> rows;
    int selectedLane = -1, selectedClip = -1;
    double seconds = 0.0, position = 0.0, barSeconds = 2.0;
    bool playing = false, recording = false;
    juce::String emptyTitle, emptyDetail;
    MixSentence words;                           // bar, left
    int wordStem = -1;                           // colours the main action
    juce::String giveLabel, fadeLabel { "Fade the end" }, offer;   // offer: a one-click suggestion, or empty
    bool canLonger = false, canShorter = false, canFade = false, canGive = false, canUndo = false, canRedo = false;
    bool canSplit = false, canDelete = false;
    juce::String splitTip, deleteTitle;          // the reason when it cannot, the block's name when it can
    juce::String longerLabel { "8 bars longer" }, shorterLabel { "8 bars shorter" };
    juce::String undoStep, redoStep;             // what Undo and Redo would do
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
        // Edge drag: begin, then total seconds from where it started, then done. Drags
        // answer with what to show beside the pointer.
        std::function<void (int lane, int clip, bool endEdge)> onDragBegin;
        std::function<juce::String (double seconds, BarGrid::Unit snap, bool alone)> onDrag;
        std::function<void()> onDragEnd;
        std::function<void (int index)> onSelectHandover, onHandoverBegin;
        std::function<juce::String (double seconds, BarGrid::Unit snap, bool slide)> onHandoverDrag;
        std::function<void()> onHandoverEnd;
        std::function<void (int index, double bars, bool slide)> onHandoverNudge;
        std::function<void (double bars)> onResize;
        std::function<void()> onFade, onGive, onPlay, onRecord, onUndo, onRedo, onAllTracks, onTempo, onExport, onOffer;
        std::function<std::vector<float> (int lane, int clip, int count)> getPeaks;
        std::function<void (const juce::StringArray&, double seconds)> onDropFiles;
        // Moving a whole block: begin, then seconds from where it started (answers with the
        // readout), then done or cancelled (Esc).
        std::function<void (int lane, int clip)> onMoveBegin;
        std::function<juce::String (double seconds, BarGrid::Unit snap)> onMove;
        std::function<void (bool cancelled)> onMoveEnd;
        std::function<void()> onSplit, onDeleteSelected;
        std::function<void (int lane)> onDeleteRow, onResetRow;
        // Row level: phase 0 begins a change, 1 moves it, 2 ends it (one undo step).
        std::function<void (int lane, float db, int phase)> onRowLevel;
        std::function<void (int lane, int semitones)> onRowPitch;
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
        wire (redo,   &Callbacks::onRedo,   "Redo the last edit");
        undo.setComponentID ("arrange-undo"); redo.setComponentID ("arrange-redo");
        wire (all,    &Callbacks::onAllTracks, "The full timeline: every track, automation, splitting and routing");
        wire (tempo,  &Callbacks::onTempo,  "Export the mix at another tempo. Everything re-times; the key stays.");
        wire (exportMix, &Callbacks::onExport, "Render the mix to a file");
        wire (offer,  &Callbacks::onOffer,  "Replace the channel recordings with one row per stem. You can undo it.");
        wire (split,  &Callbacks::onSplit,  "Split at the playhead (S)");
        wire (remove, &Callbacks::onDeleteSelected, "Delete this block (Delete). Cmd-Z brings it back.");
        split.setComponentID ("arrange-split"); remove.setComponentID ("arrange-delete");
        const auto eight = [this] (double bars)
        {
            if (model.selectedHandover >= 0) { if (callbacks.onHandoverNudge) callbacks.onHandoverNudge (model.selectedHandover, bars, juce::ModifierKeys::currentModifiers.isShiftDown()); }
            else if (callbacks.onResize) callbacks.onResize (bars);
        };
        longer.onClick  = [eight] { eight (8.0); };
        shorter.onClick = [eight] { eight (-8.0); };
        handle.onBegin = [this] { beginDrag (model.selectedLane, model.selectedClip, true); };
        handle.onMove  = [this] (const juce::MouseEvent& e) { drag (e); };
        handle.onEnd   = [this] { endDrag(); };
        for (auto* b : { &zoomOut, &zoomIn, &zoomFit }) addAndMakeVisible (*b);
        zoomOut.setComponentID ("arrange-zoom-out"); zoomIn.setComponentID ("arrange-zoom-in"); zoomFit.setComponentID ("arrange-zoom-fit");
        zoomOut.setTooltip ("Zoom out. Cmd-scroll does the same."); zoomIn.setTooltip ("Zoom in, down to single beats. Cmd-scroll does the same.");
        zoomFit.setTooltip ("Show the whole mix");
        zoomOut.setTitle ("Zoom out"); zoomIn.setTitle ("Zoom in"); zoomFit.setTitle ("Show the whole mix");
        zoomOut.onClick = [this] { zoomAt (focusTime(), 0.5); };
        zoomIn.onClick  = [this] { zoomAt (focusTime(), 2.0); };
        zoomFit.onClick = [this] { zoomAt (0.0, 1.0e-9); };
        addChildComponent (scroll);
        scroll.setAutoHide (false);
        scroll.setTitle ("Scroll along the mix");
        scroll.setColour (juce::ScrollBar::thumbColourId, stemdeck::tokens::c (stemdeck::tokens::fgFaint));
        scroll.setColour (juce::ScrollBar::trackColourId, stemdeck::tokens::c (stemdeck::tokens::bgPanel2));
        scroll.addListener (&scrolled);
        addChildComponent (handle);
        addAndMakeVisible (guides);
        guides.setInterceptsMouseClicks (false, false);
        addAndMakeVisible (playhead);
        playhead.setInterceptsMouseClicks (false, false);
        addChildComponent (bubble);
        bubble.setInterceptsMouseClicks (false, false);
        setWantsKeyboardFocus (true);
    }
    ~BlocksArrangeView() override { scroll.removeListener (&scrolled); }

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
        const bool offerChanged = m.offer != model.offer || m.undoStep != model.undoStep || m.redoStep != model.redoStep;
        const auto handoverKey = [] (const ArrangeModel& x)
        {
            juce::String k; k << x.selectedHandover;
            for (const auto& h : x.handovers) k << "|" << h.index << h.name << juce::String (h.start, 4) << " " << juce::String (h.end, 4);
            for (const auto& s : x.songs) { k << "#" << s.letter << s.title << juce::String (s.start, 3) << " " << juce::String (s.end, 3); for (const auto& p : s.sections) k << p.name << juce::String (p.start, 3); }
            return k;
        };
        const bool strips = m.grid != model.grid || m.songs.size() != model.songs.size() || handoverKey (m) != handoverKey (model);
        model = std::move (m);
        if (rebuilt) rebuild();
        if (rebuilt || moved || offerChanged || strips) resized();
        else if (selection) placeHandle();
        if (rebuilt || moved || selection || strips) { repaint(); for (auto& b : blocks) b->repaint(); }
        else if (barChanged) repaint();
        pushState();
    }
    const ArrangeModel& getModel() const noexcept { return model; }
    void peaksChanged() { for (auto& b : blocks) { b->peaks.clear(); b->repaint(); } }
    juce::Component* blockComponent (int lane, int clip) const
    { for (auto& b : blocks) if (b->data.lane == lane && b->data.clip == clip) return b.get(); return nullptr; }
    juce::Component* handoverComponent (int index) const
    { for (auto& p : pills) if (p->isVisible() && p->data.index == index) return p.get(); return nullptr; }
    juce::Component& endGrip() { return handle; }
    juce::Button& splitButton() { return split; }
    juce::Button& deleteButton() { return remove; }
    // The row's level and pitch controls, by lane (null when the row is not shown).
    juce::Button* rowName (int lane) const { for (size_t r = 0; r < names.size(); ++r) if (model.rows[r].lane == lane) return &names[r]->name; return nullptr; }
    juce::Component* rowLevel (int lane) const { for (size_t r = 0; r < names.size(); ++r) if (model.rows[r].lane == lane) return names[r]->level.get(); return nullptr; }
    juce::Component* rowPitch (int lane) const { for (size_t r = 0; r < names.size(); ++r) if (model.rows[r].lane == lane) return names[r]->pitch.get(); return nullptr; }
    juce::String readout() const { return bubble.isVisible() ? bubble.text : juce::String(); }
    juce::Rectangle<int> boardArea() const { return board; }
    juce::Rectangle<int> songArea() const { return songBounds; }
    double secondsPerPixel() const { return span() / juce::jmax (1, board.getWidth()); }
    int xForTime (double t) const { return xOf (t); }
    // What a drag lands on: the finest lines on screen.
    BarGrid::Unit snapUnit() const { return beatPixels() >= kBeatPixels ? BarGrid::Unit::beat : BarGrid::Unit::bar; }
    // The bar numbers written on the ruler, with where they stand.
    std::vector<std::pair<double, int>> rulerBars() const
    {
        std::vector<std::pair<double, int>> out;
        if (model.grid == nullptr) return out;
        const double bar = model.grid->timeAtBar (1.0) - model.grid->timeAtBar (0.0);
        const int first = juce::jmax (0, (int) std::floor (model.grid->barPosition (viewStart) - 0.001));
        const double local = model.grid->timeAtBar (first + 1.0) - model.grid->timeAtBar ((double) first);
        const double px = juce::jmax (1.0e-6, juce::jmin (bar, local) / span() * board.getWidth());
        int step = 1;
        while (step * px < 58.0) step *= 2;
        for (int i = (first + step - 1) / step * step; i < first + 100000; i += step)
        {
            const double t = model.grid->timeAtBar ((double) i);
            if (t > juce::jmin (viewStart + span(), juce::jmax (1.0, model.seconds)) + 0.001) break;
            if (t >= viewStart - 0.001) out.emplace_back (t, i + 1);
        }
        return out;
    }

    void resized() override
    {
        namespace T = stemdeck::tokens;
        const bool compact = getHeight() < 600;
        auto area = getLocalBounds();
        barBounds = area.removeFromBottom (compact ? 138 : 164);
        layoutBar (compact);
        area = area.reduced (kMargin, 0);
        ruler = area.removeFromTop (compact ? 34 : 40).withTrimmedLeft (nameWidth());
        {
            auto tools = ruler.removeFromRight (T::hitMin * 2 + 40 + T::gap3 * 2 + T::gap6);
            tools.removeFromLeft (T::gap6);
            tools = tools.withSizeKeepingCentre (tools.getWidth(), T::hitMin);
            zoomOut.setBounds (tools.removeFromLeft (T::hitMin)); tools.removeFromLeft (T::gap3);
            zoomIn.setBounds (tools.removeFromLeft (T::hitMin)); tools.removeFromLeft (T::gap3);
            zoomFit.setBounds (tools);
            const bool any = ! model.rows.empty();
            for (auto* b : { &zoomOut, &zoomIn, &zoomFit }) b->setVisible (any);
            zoomOut.setEnabled (zoom > 1.0001); zoomFit.setEnabled (zoom > 1.0001); zoomIn.setEnabled (zoom < maxZoom() - 0.001);
        }
        placeSongs (area, compact);
        pillBounds = model.handovers.empty() || area.getHeight() < 200 ? juce::Rectangle<int>()
                                                                       : area.removeFromTop (T::hitMin).withTrimmedLeft (nameWidth());
        if (! pillBounds.isEmpty()) area.removeFromTop (T::gap3);
        area.removeFromBottom (T::gap3);
        {
            const bool scrolls = zoom > 1.0001 && ! model.rows.empty();
            const auto strip = area.removeFromBottom (12).withTrimmedLeft (nameWidth());
            scroll.setVisible (scrolls);
            scroll.setBounds (strip);
            scroll.setRangeLimits (0.0, juce::jmax (1.0, model.seconds), juce::dontSendNotification);
            scroll.setCurrentRange (viewStart, span(), juce::dontSendNotification);
        }
        area.removeFromBottom (T::gap3);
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
            name.layout();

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
        placePills();
        guides.setBounds (board.withTop (ruler.getBottom() - 8).withBottom (barBounds.getY() - 2));
        guides.repaint();
        placeHandle();
        placePlayhead();
    }

    void paint (juce::Graphics& g) override
    {
        namespace T = stemdeck::tokens;
        g.fillAll (T::c (T::bgApp));
        if (model.rows.empty())
        {
            // A reading measure, not one line across the window: the steps read in three lines.
            auto r = getLocalBounds().withBottom (barBounds.getY()).withSizeKeepingCentre (juce::jmin (getWidth() - 2 * kMargin, 560), 110);
            g.setColour (T::c (T::fgPrimary));
            g.setFont (T::display (26.0f));
            g.drawFittedText (model.emptyTitle, r.removeFromTop (38), juce::Justification::centred, 1);
            r.removeFromTop (T::gap6);
            g.setColour (T::c (T::fgSecondary));
            g.setFont (T::ui (T::tBody + 1.0f));
            g.drawFittedText (model.emptyDetail, r, juce::Justification::centredTop, 4, 1.0f);
        }
        else
        {
            // Bars lead; the clock is the smaller line under them.
            for (const auto& [t, bar] : rulerBars())
                if (const int x = xOf (t) + 5; x + 34 <= ruler.getRight())
                {
                    auto r = juce::Rectangle<int> (x, ruler.getY() + 1, 60, ruler.getHeight() - 3);
                    g.setColour (T::c (T::fgMuted));
                    g.setFont (T::numeric (T::tLabel));
                    g.drawText (clock (t), r.removeFromBottom (13), juce::Justification::centredLeft, false);
                    g.setColour (T::c (T::fgPrimary));
                    g.setFont (T::display (15.0f));
                    g.drawText (juce::String (bar), r, juce::Justification::bottomLeft, false);
                }
            if (nameWidth() > 0)
            {
                const bool about = model.grid != nullptr && model.grid->isEstimated();
                auto r = juce::Rectangle<int> (kMargin, ruler.getY() + 1, nameWidth() - 4, ruler.getHeight() - 3);
                g.setFont (T::ui (T::tLabel)); g.setColour (T::c (T::fgMuted));
                g.drawText (about ? "estimated" : "time", r.removeFromBottom (13), juce::Justification::centredLeft, false);
                g.setFont (T::ui (T::tSmall)); g.setColour (T::c (T::fgSecondary));
                g.drawText ("Bars", r, juce::Justification::bottomLeft, false);
            }
            paintSongs (g);
            if (! pillBounds.isEmpty() && nameWidth() > 0 && shownRows >= (int) model.rows.size())
            {
                g.setColour (T::c (T::fgMuted)); g.setFont (T::ui (T::tSmall));
                g.drawText ("Handovers", kMargin, pillBounds.getY(), nameWidth() - 4, pillBounds.getHeight(), juce::Justification::centredLeft, true);
            }
            if (shownRows < (int) model.rows.size())
            {
                g.setFont (T::ui (T::tSmall));
                g.drawText ("Rows " + juce::String (firstRow + 1) + " to " + juce::String (firstRow + shownRows) + " of "
                                + juce::String ((int) model.rows.size()), kMargin, ruler.getY(), nameWidth() - 4, ruler.getHeight(),
                            juce::Justification::centredLeft, true);
            }
        }
        if (moving.active && ! moving.ghost.isEmpty())
        {
            // Where the block was, faint, under the block that follows the pointer.
            g.setColour (T::c (T::blockOff).withAlpha (0.6f));
            g.fillRect (moving.ghost);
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
    bool keyPressed (const juce::KeyPress& k) override
    {
        if (moving.active && k == juce::KeyPress::escapeKey) { endMove (true); return true; }
        if ((k.getTextCharacter() == 's' || k.getTextCharacter() == 'S') && ! k.getModifiers().isCommandDown() && ! k.getModifiers().isCtrlDown() && ! k.getModifiers().isAltDown())
        { if (model.canSplit && callbacks.onSplit) callbacks.onSplit(); return true; }
        if ((k.getKeyCode() == juce::KeyPress::deleteKey || k.getKeyCode() == juce::KeyPress::backspaceKey) && ! k.getModifiers().isCommandDown() && model.canDelete)
        { if (callbacks.onDeleteSelected) callbacks.onDeleteSelected(); return true; }
        return false;
    }
    void mouseMagnify (const juce::MouseEvent& e, float scale) override { zoomAt (timeAt (e.getEventRelativeTo (this).x), scale); }
    bool isInterestedInFileDrag (const juce::StringArray& files) override { return ! files.isEmpty(); }
    void filesDropped (const juce::StringArray& files, int x, int) override
    { if (callbacks.onDropFiles) callbacks.onDropFiles (files, x >= board.getX() && ! model.rows.empty() ? timeAt (x) : 0.0); }

private:
    static constexpr int kMargin = 24, kMinRow = 44, kEdgeGrab = 8;
    static constexpr double kBeatPixels = 14.0;
    double maxZoom() const { return juce::jmax (1.0, model.seconds / (model.barSeconds * 4.0)); }
    double beatPixels() const { return model.barSeconds / BarGrid::kBeatsPerBar / span() * board.getWidth(); }
    // Zoom buttons keep the thing being worked on in view.
    double focusTime() const
    {
        for (const auto& h : model.handovers) if (h.index == model.selectedHandover && h.index >= 0) return (h.start + h.end) * 0.5;
        for (const auto& r : model.rows) for (const auto& b : r.blocks)
            if (b.lane == model.selectedLane && b.clip == model.selectedClip) return b.end;
        return model.position >= viewStart && model.position <= viewStart + span() ? model.position : viewStart + span() * 0.5;
    }
    int nameWidth() const { return getWidth() < 1100 ? 132 : 150; }
    double span() const { return juce::jmax (1.0, model.seconds) / zoom; }
    int xOf (double t) const { return board.getX() + juce::roundToInt ((t - viewStart) / span() * board.getWidth()); }
    double timeAt (int x) const { return juce::jlimit (0.0, juce::jmax (1.0, model.seconds), viewStart + (double) (x - board.getX()) / juce::jmax (1, board.getWidth()) * span()); }
    void clampView() { viewStart = juce::jlimit (0.0, juce::jmax (0.0, juce::jmax (1.0, model.seconds) - span()), viewStart); }
    void zoomAt (double t, double factor)
    {
        const double before = span();
        // What is zoomed on stays where it is, or comes to the middle if it was off screen.
        const double place = t >= viewStart && t <= viewStart + before ? (t - viewStart) / before : 0.5;
        zoom = juce::jlimit (1.0, maxZoom(), zoom * factor);
        viewStart = t - place * span();
        clampView(); resized(); repaint();
    }
    static juce::String clock (double s)
    { const int t = juce::roundToInt (s); return juce::String (t / 60) + ":" + juce::String (t % 60).paddedLeft ('0', 2); }
    void seekTo (int x) { if (callbacks.onSeek && ! model.rows.empty()) callbacks.onSeek (timeAt (x)); }

    // A few pixels either way is where it was: a drag can always be taken back.
    double dragSeconds (const juce::MouseEvent& e) const
    {
        const int dx = e.getScreenX() - e.getMouseDownScreenX();
        return std::abs (dx) < 4 ? 0.0 : (double) dx / juce::jmax (1, board.getWidth()) * span();
    }
    BarGrid::Unit dragSnap (const juce::MouseEvent& e) const { return e.mods.isCommandDown() ? BarGrid::Unit::none : snapUnit(); }
    void beginDrag (int lane, int clip, bool endEdge) { if (callbacks.onDragBegin) callbacks.onDragBegin (lane, clip, endEdge); }
    void drag (const juce::MouseEvent& e)
    { if (callbacks.onDrag) tell (callbacks.onDrag (dragSeconds (e), dragSnap (e), e.mods.isAltDown()), e); }
    void endDrag() { bubble.setVisible (false); if (callbacks.onDragEnd) callbacks.onDragEnd(); }
    void dragHandover (const juce::MouseEvent& e)
    { if (callbacks.onHandoverDrag) tell (callbacks.onHandoverDrag (dragSeconds (e), dragSnap (e), e.mods.isShiftDown()), e); }
    void endHandover() { bubble.setVisible (false); if (callbacks.onHandoverEnd) callbacks.onHandoverEnd(); }
    // A whole block taken by its body. The ghost stays where it began.
    struct Moving { bool active = false; juce::Rectangle<int> ghost; int lineX = -1; } moving;
    void beginMove (const juce::Component& block, int lane, int clip)
    {
        moving = { true, block.getBounds(), -1 };
        if (callbacks.onMoveBegin) callbacks.onMoveBegin (lane, clip);
        repaint (moving.ghost);
    }
    void moveBy (const juce::MouseEvent& e, double startSeconds)
    {
        if (! moving.active || ! callbacks.onMove) return;
        const auto words = callbacks.onMove (dragSeconds (e), dragSnap (e));
        tell (words, e);
        for (const auto& r : model.rows) for (const auto& b : r.blocks)
            if (b.lane == model.selectedLane && b.clip == model.selectedClip) moving.lineX = xOf (b.start);
        juce::ignoreUnused (startSeconds);
        guides.repaint();
    }
    void endMove (bool cancelled)
    {
        if (! moving.active) return;
        const auto ghost = moving.ghost;
        moving = {};
        bubble.setVisible (false);
        if (callbacks.onMoveEnd) callbacks.onMoveEnd (cancelled);
        repaint (ghost); guides.repaint();
    }
    void tell (const juce::String& words, const juce::MouseEvent& e)
    {
        bubble.setVisible (words.isNotEmpty());
        if (words.isEmpty()) return;
        bubble.text = words;
        const auto at = e.getEventRelativeTo (this).getPosition();
        const int w = juce::jmin (getWidth() - 2 * kMargin, bubble.widthFor (words)), h = 30;
        // Above the pointer, and below it where there is no room.
        const int y = at.y - h - 18 >= ruler.getY() ? at.y - h - 18 : at.y + 22;
        bubble.setBounds (juce::jlimit (kMargin, juce::jmax (kMargin, getWidth() - kMargin - w), at.x - w / 2), y, w, h);
        bubble.toFront (false);
        bubble.repaint();
    }

    // One stretch of one channel on one row.
    class Block : public juce::Component, public juce::SettableTooltipClient
    {
    public:
        explicit Block (BlocksArrangeView& v) : view (v)
        {
            setWantsKeyboardFocus (true);
            setTooltip ("Click to select and put the playhead there. Drag the middle to move the block, an end to run it longer or shorter, "
                        "beat by beat. Cmd places it freely, Esc puts it back. Option moves only this block's end.");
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
        { setMouseCursor (edgeAt (e.x) != 0 ? juce::MouseCursor::LeftRightResizeCursor : juce::MouseCursor::DraggingHandCursor); }
        void mouseDown (const juce::MouseEvent& e) override
        {
            edge = edgeAt (e.x);
            dragging = false;
            if (view.callbacks.onSelect) view.callbacks.onSelect (data.lane, data.clip);
        }
        void mouseDrag (const juce::MouseEvent& e) override
        {
            if (! dragging)
            {
                // Four pixels before anything moves: a click stays a click.
                if (std::abs (e.getDistanceFromDragStartX()) < 4) return;
                dragging = true;
                if (edge == 0) view.beginMove (*this, data.lane, data.clip);
                else view.beginDrag (data.lane, data.clip, edge > 0);
            }
            if (edge == 0) view.moveBy (e, data.start);
            else view.drag (e);
        }
        void mouseUp (const juce::MouseEvent& e) override
        {
            if (dragging) { if (edge == 0) view.endMove (false); else view.endDrag(); }
            else if (edge == 0) view.seekTo (e.getEventRelativeTo (&view).x);    // a click puts the playhead there
            dragging = false;
        }
        bool keyPressed (const juce::KeyPress& k) override
        {
            if (k == juce::KeyPress::escapeKey && view.moving.active) { view.endMove (true); dragging = false; return true; }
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
                        // The same rule as Perform's stem blocks (paintkit::bars): height is the
                        // peak, linear. The old 0.6 power curve lifted every quiet passage to
                        // nearly full height, so a stem read as one thick bar.
                        const float h = juce::jmax (1.0f, peaks[(size_t) i] * r.getHeight());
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
                   setTooltip ("Drag to move where this block ends, bar by bar. The next one follows. Hold Option to leave it, Cmd to place it freely."); }
        std::function<void()> onBegin, onEnd;
        std::function<void (const juce::MouseEvent&)> onMove;
        void mouseDown (const juce::MouseEvent&) override { moved = false; }
        void mouseDrag (const juce::MouseEvent& e) override
        {
            if (! moved) { if (! e.mouseWasDraggedSinceMouseDown()) return; moved = true; if (onBegin) onBegin(); }
            if (onMove) onMove (e);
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

    // Row name; pressing it opens the row's menu. It used to silence the whole row at
    // once, both songs' blocks, so one stray click took B's drums out with A's (seen in
    // the owner's flow, 2026-12-19). Muting is now a named item in the menu.
    class RowName : public juce::Button
    {
    public:
        RowName() : juce::Button ("row") { setWantsKeyboardFocus (true); setTooltip ("This row's options: mute it, delete it, its level and pitch"); }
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
    // A compact number you drag sideways: the row's level in dB or its pitch in semitones.
    // Double-click resets it, arrow keys step it. Phases: 0 begin, 1 move, 2 end.
    class RowValue : public juce::Component, public juce::SettableTooltipClient, private juce::Timer
    {
    public:
        RowValue (float lowest, float highest, float stepBy, float pixelsPerStep, juce::String unitWord)
            : lo (lowest), hi (highest), step (stepBy), pxPerStep (pixelsPerStep), unit (std::move (unitWord))
        { setWantsKeyboardFocus (true); setMouseCursor (juce::MouseCursor::LeftRightResizeCursor); }
        std::function<void (float value, int phase)> onChange;
        juce::String what;                       // "Vocals level", for the accessible name
        float value = 0.0f;
        // Arrow keys: how long to wait for another press before the value is used. The pitch
        // renders the row again and locks the box meanwhile, so two quick presses used to
        // give one semitone (2026-12-23). 0: each press counts at once.
        int settleMs = 0;
        void show (float v) { if (dragging || juce::approximatelyEqual (v, value)) return; value = v; refreshTitle(); repaint(); }
        // Short form ("-2 st") for tight places; the long form spells the unit out
        // ("-2 semitones") where it fits, and is always what a screen reader hears.
        juce::String text (bool spelled = false) const
        {
            const auto minus = juce::String (juce::CharPointer_UTF8 ("\xe2\x88\x92"));
            const auto magnitude = step < 1.0f ? juce::String (std::abs (value), 1) : juce::String (juce::roundToInt (std::abs (value)));
            const auto word = spelled && unit == "st" ? juce::String (std::abs (std::abs (value) - 1.0f) < 1.0e-4f ? "semitone" : "semitones") : unit;
            return (value < -1.0e-4f ? minus : value > 1.0e-4f ? juce::String ("+") : juce::String()) + magnitude + " " + word;
        }
        void mouseDown (const juce::MouseEvent&) override { if (! settle() || ! isEnabled()) return; from = value; dragging = true; send (0); }
        void mouseDrag (const juce::MouseEvent& e) override
        {
            if (! dragging) return;
            const float v = juce::jlimit (lo, hi, from + step * std::round ((float) e.getDistanceFromDragStartX() / pxPerStep));
            if (! juce::approximatelyEqual (v, value)) { value = v; refreshTitle(); repaint(); send (1); }
        }
        void mouseUp (const juce::MouseEvent&) override { if (! dragging) return; dragging = false; send (2); }
        void mouseDoubleClick (const juce::MouseEvent&) override { set (0.0f); }
        bool keyPressed (const juce::KeyPress& k) override
        {
            const int code = k.getKeyCode();
            if (code == juce::KeyPress::leftKey || code == juce::KeyPress::downKey) { nudge (-step); return true; }
            if (code == juce::KeyPress::rightKey || code == juce::KeyPress::upKey) { nudge (step); return true; }
            return false;
        }
        void nudge (float by)
        {
            if (settleMs <= 0) { set (value + by); return; }
            const float v = juce::jlimit (lo, hi, value + by);
            if (! isEnabled() || juce::approximatelyEqual (v, value)) return;
            if (! dragging) { dragging = true; send (0); }
            value = v; refreshTitle(); repaint(); send (1);
            startTimer (settleMs);
        }
        // Uses the pending key presses. False when that rebuilt the rows, and this with them.
        bool settle()
        {
            if (! isTimerRunning()) return true;
            const juce::Component::SafePointer<juce::Component> alive (this);
            stopTimer(); dragging = false; send (2);
            return alive != nullptr;
        }
        void set (float v)
        {
            if (! settle()) return;
            v = juce::jlimit (lo, hi, v);
            if (! isEnabled() || juce::approximatelyEqual (v, value)) return;
            value = v; refreshTitle(); repaint();
            send (0); send (1); send (2);
        }
        void paint (juce::Graphics& g) override
        {
            namespace T = stemdeck::tokens;
            auto r = getLocalBounds().toFloat();
            g.setColour (T::c (isMouseOverOrDragging() && isEnabled() ? T::bgControlHover : T::bgControl));
            g.fillRoundedRectangle (r, T::radiusControl);
            // How far from zero, as a thin ink line along the bottom.
            const float span = juce::jmax (std::abs (lo), std::abs (hi));
            if (span > 0.0f && std::abs (value) > 1.0e-4f)
            {
                const float mid = r.getCentreX(), w = (r.getWidth() * 0.5f - 4.0f) * std::abs (value) / span;
                g.setColour (T::c (T::fgTertiary));
                g.fillRect (value > 0.0f ? mid : mid - w, r.getBottom() - 4.0f, w, 2.0f);
            }
            const bool changed = std::abs (value) > 1.0e-4f;
            g.setColour (T::c (! isEnabled() ? T::fgFaint : changed ? T::fgSecondary : T::fgMuted));
            g.setFont (T::numeric (T::tSmall));
            const auto area = getLocalBounds().reduced (4, 0);
            const auto spelled = text (true);
            const bool roomy = juce::GlyphArrangement::getStringWidth (g.getCurrentFont(), spelled) <= (float) area.getWidth();
            g.drawFittedText (roomy ? spelled : text(), area, juce::Justification::centred, 1, 0.8f);
            if (hasKeyboardFocus (false)) { g.setColour (T::c (T::fgPrimary)); g.drawRoundedRectangle (r.reduced (0.75f), T::radiusControl, 1.5f); }
        }
        void focusGained (FocusChangeType) override { repaint(); }
        void focusLost (FocusChangeType) override { if (settle()) repaint(); }
        void mouseEnter (const juce::MouseEvent&) override { repaint(); }
        void mouseExit (const juce::MouseEvent&) override { repaint(); }
        void refreshTitle() { const auto t = what + ", " + text (true); if (getTitle() != t) setTitle (t); }
        std::unique_ptr<juce::AccessibilityHandler> createAccessibilityHandler() override
        {
            struct Value : juce::AccessibilityRangedNumericValueInterface
            {
                explicit Value (RowValue& o) : owner (o) {}
                bool isReadOnly() const override { return ! owner.isEnabled(); }
                double getCurrentValue() const override { return owner.value; }
                void setValue (double v) override { owner.set ((float) v); }
                AccessibleValueRange getRange() const override { return { { (double) owner.lo, (double) owner.hi }, (double) owner.step }; }
                RowValue& owner;
            };
            return std::make_unique<juce::AccessibilityHandler> (*this, juce::AccessibilityRole::slider, juce::AccessibilityActions(),
                                                                 juce::AccessibilityHandler::Interfaces { std::make_unique<Value> (*this) });
        }
    private:
        void timerCallback() override { settle(); }
        void send (int phase) { if (onChange) onChange (value, phase); }
        float lo, hi, step, pxPerStep, from = 0.0f;
        juce::String unit;
        bool dragging = false;
    };

    // A row's head: its name (press: on or off), a menu, and its level and pitch.
    class RowHead : public juce::Component
    {
    public:
        RowName name;
        BlockButton more { juce::String (juce::CharPointer_UTF8 ("\xe2\x8b\xaf")), BlockButton::Style::control };
        std::unique_ptr<RowValue> level = std::make_unique<RowValue> (-24.0f, 6.0f, 0.5f, 6.0f, "dB"),
                                  pitch = std::make_unique<RowValue> (-12.0f, 12.0f, 1.0f, 14.0f, "st");
        bool compact = false;                     // too short for the two values: they live in the menu
        RowHead() { pitch->settleMs = 500; for (auto* c : { (juce::Component*) &name, (juce::Component*) &more, (juce::Component*) level.get(), (juce::Component*) pitch.get() }) addAndMakeVisible (*c); }
        void layout()
        {
            namespace T = stemdeck::tokens;
            auto r = getLocalBounds();
            compact = r.getHeight() < T::hitMin * 2 + T::gap3;
            // Room for three lines: level and pitch each get the full width, which is what
            // lets the pitch say "semitones" rather than "st".
            const bool stacked = r.getHeight() >= T::hitMin * 3 + T::gap3 * 2;
            const int values = stacked ? T::hitMin * 2 + T::gap3 * 2 : T::hitMin + T::gap3;
            // Tall rows keep the name and its values together at the top, beside the block
            // titles, instead of the name mid-row and the values at the bottom.
            auto top = r.removeFromTop (compact ? r.getHeight() : juce::jlimit (T::hitMin, T::hitMin * 2, r.getHeight() - values));
            more.setBounds (top.removeFromRight (T::hitMin).withSizeKeepingCentre (T::hitMin, T::hitMin));
            top.removeFromRight (T::gap3);
            name.setBounds (top);
            level->setVisible (! compact); pitch->setVisible (! compact);
            if (compact) return;
            r.removeFromTop (T::gap3);
            if (stacked)
            {
                level->setBounds (r.removeFromTop (T::hitMin));
                r.removeFromTop (T::gap3);
                pitch->setBounds (r.removeFromTop (T::hitMin));
                return;
            }
            auto pair = r.removeFromTop (T::hitMin);
            level->setBounds (pair.removeFromLeft ((pair.getWidth() - T::gap3) / 2));
            pair.removeFromLeft (T::gap3);
            pitch->setBounds (pair);
        }
        void paint (juce::Graphics& g) override
        {
            // Compact: a changed level or pitch stays visible under the name.
            namespace T = stemdeck::tokens;
            if (! compact) return;
            juce::StringArray changed;
            if (std::abs (level->value) > 1.0e-4f) changed.add (level->text());
            if (std::abs (pitch->value) > 1.0e-4f) changed.add (pitch->text());
            if (changed.isEmpty()) return;
            g.setColour (T::c (T::fgSecondary)); g.setFont (T::numeric (T::tLabel));
            g.drawText (changed.joinIntoString (" "), name.getBounds().removeFromBottom (12), juce::Justification::bottomLeft, true);
        }
        void resized() override { layout(); }
    };

    // Level and pitch for a short row, in a call-out.
    class RowPopover : public juce::Component
    {
    public:
        RowPopover (const juce::String& rowName, float db, int st, bool canPitch, const juce::String& pitchTip,
                    std::function<void (float, int)> onLevel, std::function<void (int)> onPitch)
        {
            namespace T = stemdeck::tokens;
            title = rowName;
            level.what = rowName + " level"; pitch.what = rowName + " pitch";
            level.value = db; pitch.value = (float) st;
            level.refreshTitle(); pitch.refreshTitle();
            level.onChange = std::move (onLevel);
            pitch.onChange = [onPitch] (float v, int phase) { if (phase == 2 && onPitch) onPitch (juce::roundToInt (v)); };
            pitch.setEnabled (canPitch);
            pitch.setTooltip (pitchTip);
            level.setTooltip ("Drag sideways to set this row's level. Double-click for 0 dB, arrow keys step 0.5 dB.");
            addAndMakeVisible (level); addAndMakeVisible (pitch);
            setSize (2 * 96 + T::gap6 + 2 * T::gap10, T::hitMin + 2 * T::gap10 + 18);
        }
        void resized() override
        {
            namespace T = stemdeck::tokens;
            auto r = getLocalBounds().reduced (T::gap10);
            r.removeFromTop (18);
            level.setBounds (r.removeFromLeft ((r.getWidth() - T::gap6) / 2));
            r.removeFromLeft (T::gap6);
            pitch.setBounds (r);
        }
        void paint (juce::Graphics& g) override
        {
            namespace T = stemdeck::tokens;
            g.setColour (T::c (T::fgSecondary)); g.setFont (T::ui (T::tSmall));
            g.drawText (title + ": level and pitch", getLocalBounds().reduced (T::gap10).removeFromTop (16), juce::Justification::centredLeft, true);
        }
        RowValue level { -24.0f, 6.0f, 0.5f, 6.0f, "dB" }, pitch { -12.0f, 12.0f, 1.0f, 14.0f, "st" };
    private:
        juce::String title;
    };

    void showRowMenu (int r)
    {
        if (! juce::isPositiveAndBelow (r, (int) model.rows.size())) return;
        const auto row = model.rows[(size_t) r];
        auto* head = names[(size_t) r].get();
        juce::PopupMenu menu;
        menu.addSectionHeader (row.name);
        menu.addItem (1, row.on ? "Mute row" : "Unmute row");
        menu.addItem (2, "Delete row", ! row.blocks.empty());
        menu.addSeparator();
        if (head->compact) menu.addItem (3, juce::String (juce::CharPointer_UTF8 ("Level and pitch\xe2\x80\xa6")));
        menu.addItem (4, "Reset level and pitch", std::abs (row.levelDb) > 1.0e-4f || row.pitch != 0);
        juce::Component::SafePointer<BlocksArrangeView> safe (this);
        const int lane = row.lane;
        stemdeck::inBlocksLook (menu).showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&head->more), [safe, lane, r] (int chosen)
        {
            if (safe == nullptr) return;
            auto& v = *safe;
            if (chosen == 1 && v.callbacks.onToggleRow) v.callbacks.onToggleRow (lane);
            if (chosen == 2 && v.callbacks.onDeleteRow) v.callbacks.onDeleteRow (lane);
            if (chosen == 4 && v.callbacks.onResetRow) v.callbacks.onResetRow (lane);
            if (chosen == 3 && juce::isPositiveAndBelow (r, (int) v.model.rows.size()))
            {
                const auto& row = v.model.rows[(size_t) r];
                auto pop = std::make_unique<RowPopover> (row.name, row.levelDb, row.pitch, row.canPitch, row.canPitch ? juce::String ("Drag sideways to pitch this row in semitones. Its tempo stays.") : row.pitchWhy,
                    [safe, lane] (float db, int phase) { if (safe != nullptr && safe->callbacks.onRowLevel) safe->callbacks.onRowLevel (lane, db, phase); },
                    [safe, lane] (int st) { if (safe != nullptr && safe->callbacks.onRowPitch) safe->callbacks.onRowPitch (lane, st); });
                juce::CallOutBox::launchAsynchronously (std::move (pop), v.names[(size_t) r]->getScreenBounds(), nullptr);
            }
        });
    }

    struct Playhead : public juce::Component
    { void paint (juce::Graphics& g) override { g.fillAll (stemdeck::tokens::c (stemdeck::tokens::meterHot)); } };

    // Bar lines over the board, beats once they can be told apart, and the stretch a
    // selected handover covers.
    class Guides : public juce::Component
    {
    public:
        explicit Guides (BlocksArrangeView& v) : view (v) {}
        void paint (juce::Graphics& g) override
        {
            namespace T = stemdeck::tokens;
            const auto& m = view.model;
            if (m.rows.empty() || m.grid == nullptr) return;
            const int left = getX(), h = getHeight();
            if (view.moving.active && view.moving.lineX >= 0)
            {
                // Where the moved block now starts, on the line it snapped to.
                g.setColour (T::c (T::blockInk));
                g.fillRect (view.moving.lineX - left, 0, 1, h);
            }
            for (const auto& o : m.handovers)
                if (o.index == m.selectedHandover)
                {
                    const int a = view.xOf (o.start) - left, b = view.xOf (o.end) - left;
                    const int top = view.board.getY() - getY();
                    g.setColour (T::c (T::blockInk).withAlpha (0.08f));
                    g.fillRect (a, top, juce::jmax (2, b - a), h - top);
                    g.setColour (T::c (T::blockInk).withAlpha (0.7f));
                    g.fillRect (a, top, 1, h - top); g.fillRect (b, top, 1, h - top);
                }
            const bool beats = view.snapUnit() == BarGrid::Unit::beat;
            const double bar = m.barSeconds / view.span() * view.board.getWidth();
            int every = 1; while (every * bar < 14.0) every *= 2;
            const auto& lines = m.grid->getLines();
            auto it = std::lower_bound (lines.begin(), lines.end(), view.viewStart - 0.001, [] (const auto& l, double t) { return l.seconds < t; });
            int number = (int) std::ceil (m.grid->barPosition (view.viewStart) - 0.001);
            const double last = juce::jmin (view.viewStart + view.span(), juce::jmax (1.0, m.seconds));
            for (; it != lines.end() && it->seconds <= last; ++it)
            {
                const bool shown = it->bar ? number % every == 0 : beats;
                if (it->bar) ++number;
                if (! shown) continue;
                const int x = view.xOf (it->seconds) - left;
                g.setColour (T::c (T::blockInk).withAlpha (it->bar ? (beats ? 0.34f : 0.16f) : 0.12f));
                g.fillRect (x, it->bar ? 0 : view.board.getY() - getY(), 1, h);
            }
        }
    private:
        BlocksArrangeView& view;
    };

    // One handover, as a thing to take hold of.
    class Pill : public juce::Component, public juce::SettableTooltipClient
    {
    public:
        explicit Pill (BlocksArrangeView& v) : view (v)
        {
            setWantsKeyboardFocus (true);
            setMouseCursor (juce::MouseCursor::DraggingHandCursor);
            setTooltip ("Drag to make this handover earlier or later: every stem in it moves together. "
                        "Hold Shift to bring the next song along, Cmd to place it freely. Arrow keys move it a bar.");
        }
        ArrangeHandover data;
        void mouseDown (const juce::MouseEvent&) override { dragging = false; select(); }
        void mouseDrag (const juce::MouseEvent& e) override
        {
            if (! dragging) { if (! e.mouseWasDraggedSinceMouseDown()) return; dragging = true; if (view.callbacks.onHandoverBegin) view.callbacks.onHandoverBegin (data.index); }
            view.dragHandover (e);
        }
        void mouseUp (const juce::MouseEvent&) override { if (dragging) view.endHandover(); dragging = false; }
        bool keyPressed (const juce::KeyPress& k) override
        {
            if (k == juce::KeyPress::returnKey) { select(); return true; }
            const int code = k.getKeyCode();
            if (code != juce::KeyPress::leftKey && code != juce::KeyPress::rightKey) return false;
            if (view.callbacks.onHandoverNudge) view.callbacks.onHandoverNudge (data.index, code == juce::KeyPress::rightKey ? 1.0 : -1.0, k.getModifiers().isShiftDown());
            return true;
        }
        std::unique_ptr<juce::AccessibilityHandler> createAccessibilityHandler() override
        {
            return std::make_unique<juce::AccessibilityHandler> (*this, juce::AccessibilityRole::button,
                juce::AccessibilityActions().addAction (juce::AccessibilityActionType::press, [this] { select(); }));
        }
        void paint (juce::Graphics& g) override
        {
            namespace T = stemdeck::tokens;
            const bool selected = data.index == view.model.selectedHandover;
            auto r = getLocalBounds().toFloat().reduced (1.0f, 3.0f);
            g.setColour (T::c (selected ? T::blockInk : isMouseOver() ? T::bgControlHover : T::bgControl));
            g.fillRoundedRectangle (r, T::radiusControl);
            g.setColour (T::c (selected ? T::barText : T::fgPrimary));
            g.setFont (T::display (T::tBody));
            const auto c = r.getCentre();
            const bool arrows = r.getWidth() >= 84.0f;
            g.drawText (data.name, r.reduced (arrows ? 16.0f : 2.0f, 0.0f), juce::Justification::centred, false);
            if (arrows)
                for (const float d : { -1.0f, 1.0f })
                {
                    const float x = d < 0.0f ? r.getX() + 8.0f : r.getRight() - 8.0f;
                    juce::Path p; p.startNewSubPath (x - d * 2.0f, c.y - 4.0f); p.lineTo (x + d * 2.0f, c.y); p.lineTo (x - d * 2.0f, c.y + 4.0f);
                    g.strokePath (p, juce::PathStrokeType (1.6f));
                }
            if (hasKeyboardFocus (true)) { g.setColour (T::c (T::fgPrimary)); g.drawRoundedRectangle (getLocalBounds().toFloat().reduced (0.75f), T::radiusControl + 1.0f, 1.5f); }
        }
        void mouseEnter (const juce::MouseEvent&) override { repaint(); }
        void mouseExit (const juce::MouseEvent&) override { repaint(); }
        void focusGained (FocusChangeType) override { repaint(); }
        void focusLost (FocusChangeType) override { repaint(); }
    private:
        void select() { if (view.callbacks.onSelectHandover) view.callbacks.onSelectHandover (data.index); }
        BlocksArrangeView& view;
        bool dragging = false;
    };

    // Where a drag would land, beside the pointer.
    struct Bubble : public juce::Component
    {
        juce::String text;
        static juce::Font font() { return stemdeck::tokens::display (14.0f); }
        int widthFor (const juce::String& s) const { return (int) std::ceil (juce::GlyphArrangement::getStringWidth (font(), s)) + 24; }
        void paint (juce::Graphics& g) override
        {
            namespace T = stemdeck::tokens;
            g.setColour (T::c (T::barFace)); g.fillRoundedRectangle (getLocalBounds().toFloat(), T::radiusControl);
            g.setColour (T::c (T::barText)); g.setFont (font());
            g.drawFittedText (text, getLocalBounds().reduced (10, 0), juce::Justification::centred, 1, 0.8f);
        }
    };
    struct Scrolled : public juce::ScrollBar::Listener
    {
        explicit Scrolled (BlocksArrangeView& v) : view (v) {}
        void scrollBarMoved (juce::ScrollBar*, double start) override
        { if (std::abs (start - view.viewStart) > 1.0e-6) { view.viewStart = start; view.clampView(); view.resized(); view.repaint(); } }
        BlocksArrangeView& view;
    };

    // Pills stand over the stretch they cover; a short one keeps a size a hand can hit.
    // They are reused, never deleted: one may be under the pointer.
    void placePills()
    {
        while (pills.size() < model.handovers.size())
        {
            pills.push_back (std::make_unique<Pill> (*this));
            addChildComponent (*pills.back());
        }
        int free = pillBounds.getX();
        for (size_t i = 0; i < pills.size(); ++i)
        {
            auto& p = *pills[i];
            const bool used = i < model.handovers.size() && ! pillBounds.isEmpty();
            if (! used) { p.setVisible (false); continue; }
            p.data = model.handovers[i];
            const int a = xOf (p.data.start), b = xOf (p.data.end);
            const bool onScreen = b >= pillBounds.getX() && a <= pillBounds.getRight();
            const int need = 58, mid = (juce::jmax (a, pillBounds.getX()) + juce::jmin (b, pillBounds.getRight())) / 2;
            int left = juce::jmax (a, pillBounds.getX()), right = juce::jmin (b, pillBounds.getRight());
            if (right - left < need) { left = mid - need / 2; right = left + need; }
            if (right > pillBounds.getRight()) { left -= right - pillBounds.getRight(); right = pillBounds.getRight(); }
            left = juce::jmax (left, free);
            const bool fits = onScreen && right - left >= 40;
            p.setVisible (fits);
            if (! fits) continue;
            p.setBounds (left, pillBounds.getY(), right - left, pillBounds.getHeight());
            free = right + 2;
            const auto title = "Handover " + p.data.name + ", " + (model.grid != nullptr ? model.grid->name (p.data.start) + " to " + model.grid->name (p.data.end).toLowerCase() : clock (p.data.start));
            if (p.getTitle() != title) p.setTitle (title);
            p.repaint();
        }
    }

    // Songs and their sections, two lines at most: while one plays into the next.
    void placeSongs (juce::Rectangle<int>& area, bool compact)
    {
        songLine.assign (model.songs.size(), -1);
        std::vector<double> ends;
        for (size_t i = 0; i < model.songs.size(); ++i)
        {
            if (model.songs[i].sections.empty()) continue;
            int line = -1;
            for (int l = 0; l < (int) ends.size() && line < 0; ++l) if (model.songs[i].start >= ends[(size_t) l] - 0.01) line = l;
            if (line < 0 && ends.size() < 2) { line = (int) ends.size(); ends.push_back (0.0); }
            if (line < 0) continue;
            ends[(size_t) line] = model.songs[i].end;
            songLine[i] = line;
        }
        songLineHeight = compact ? 15 : 18;
        songBounds = ends.empty() || area.getHeight() < 240 ? juce::Rectangle<int>()
                   : area.removeFromTop ((int) ends.size() * songLineHeight).withTrimmedLeft (nameWidth());
        if (! songBounds.isEmpty()) area.removeFromTop (stemdeck::tokens::gap3);
    }
    void paintSongs (juce::Graphics& g)
    {
        namespace T = stemdeck::tokens;
        if (songBounds.isEmpty()) return;
        juce::Graphics::ScopedSaveState save (g);
        g.setColour (T::c (T::fgMuted)); g.setFont (T::ui (T::tSmall));
        g.drawText ("Sections", kMargin, songBounds.getY(), nameWidth() - 4, songLineHeight, juce::Justification::centredLeft, true);
        g.reduceClipRegion (songBounds);
        for (size_t i = 0; i < model.songs.size(); ++i)
        {
            if (songLine[i] < 0) continue;
            const int y = songBounds.getY() + songLine[i] * songLineHeight;
            bool first = true;
            for (const auto& s : model.songs[i].sections)
            {
                const int a = xOf (s.start), b = xOf (s.end);
                if (b <= songBounds.getX() || a >= songBounds.getRight()) continue;     // the first one on screen carries the letter
                auto r = juce::Rectangle<int> (a, y, juce::jmax (1, b - a - 1), songLineHeight - 2);
                g.setColour (T::c (T::bgPanel).interpolatedWith (T::c (T::bgWell2), juce::jlimit (0.0f, 1.0f, s.energy)));
                g.fillRect (r);
                g.setColour (T::c (T::fgFaint));
                g.fillRect (r.withWidth (2));
                g.setColour (T::c (T::fgSecondary));
                g.setFont (T::ui (T::tLabel));
                const auto words = (first ? model.songs[i].letter + " " : juce::String()) + s.name;
                auto text = r.withLeft (juce::jmax (r.getX(), songBounds.getX())).withTrimmedLeft (5);
                if (text.getWidth() >= 14) g.drawText (words, text, juce::Justification::centredLeft, true);
                first = false;
            }
        }
    }

    void rebuild()
    {
        blocks.clear(); names.clear();
        for (const auto& row : model.rows)
        {
            auto name = std::make_unique<RowHead>();
            const int lane = row.lane, index = (int) names.size();
            name->name.onClick = [this, index] { showRowMenu (index); };
            name->more.onClick = [this, index] { showRowMenu (index); };
            name->level->onChange = [this, lane] (float db, int phase) { if (callbacks.onRowLevel) callbacks.onRowLevel (lane, db, phase); };
            name->pitch->onChange = [this, lane] (float st, int phase) { if (phase == 2 && callbacks.onRowPitch) callbacks.onRowPitch (lane, juce::roundToInt (st)); };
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
        guides.toFront (false);
        handle.toFront (false);
        playhead.toFront (false);
        bubble.toFront (false);
    }

    void pushState()
    {
        for (size_t r = 0; r < names.size(); ++r)
        {
            auto& head = *names[r]; auto& n = head.name; const auto& row = model.rows[r];
            if (n.getButtonText() != row.name) n.setButtonText (row.name);
            if (n.getToggleState() != row.on) { n.setToggleState (row.on, juce::dontSendNotification); n.repaint(); }
            n.setTitle (row.name + (row.on ? ", on" : ", off"));
            head.more.setTitle (row.name + " row: mute, delete, level and pitch");
            head.more.setTooltip ("Mute or delete the " + row.name.toLowerCase() + " row, or set its level and pitch");
            head.level->what = row.name + " level"; head.pitch->what = row.name + " pitch";
            head.level->show (row.levelDb); head.pitch->show ((float) row.pitch);
            head.level->refreshTitle(); head.pitch->refreshTitle();
            head.level->setTooltip ("Drag sideways to set the " + row.name.toLowerCase() + " row's level. Double-click for 0 dB, arrow keys step 0.5 dB.");
            head.pitch->setEnabled (row.canPitch && row.pitchBusy.isEmpty());
            head.pitch->setTooltip (row.pitchBusy.isNotEmpty() ? row.pitchBusy
                                    : row.canPitch ? "Drag sideways to pitch the " + row.name.toLowerCase() + " row in semitones; its tempo stays. Double-click for 0."
                                                   : row.pitchWhy);
            head.repaint();
        }
        for (auto& b : blocks)
        {
            const auto at = [this] (double s) { return model.grid != nullptr ? model.grid->name (s) : clock (s); };
            if (const auto t = (b->data.letter + " " + b->data.title + ", " + at (b->data.start) + " to " + at (b->data.end).toLowerCase()).trim(); b->getTitle() != t) b->setTitle (t);
        }
        auto name = [] (juce::Button& b, const juce::String& t) { if (b.getButtonText() != t) { b.setButtonText (t); b.setTitle (t); } };
        name (play, model.playing ? "Stop" : "Play from here");
        name (give, model.giveLabel.isNotEmpty() ? model.giveLabel : juce::String ("Hand over now"));
        name (fade, model.fadeLabel);
        name (record, model.recording ? "Stop recording" : model.hasTake ? "Record another take" : "Record a take");
        name (tempo, model.tempo);
        name (offer, model.offer);
        name (longer, model.longerLabel); name (shorter, model.shorterLabel);
        const auto tip = [] (BlockButton& b, const juce::String& t) { if (b.getTooltip() != t) b.setTooltip (t); };
        tip (record, model.recording ? juce::String ("Stop and keep this take") : juce::String ("Perform another take. This one is kept."));
        const bool moving = model.selectedHandover >= 0;
        tip (longer, moving ? "Move the whole handover 8 bars later. Hold Shift to bring the next song along." : "Pull the end 8 bars later. The next block follows.");
        tip (shorter, moving ? "Move the whole handover 8 bars earlier. Hold Shift to bring the next song along." : "Pull the end 8 bars earlier. The next block follows.");
        const auto step = [&] (BlockButton& b, const char* verb, bool can, const juce::String& what)
        {
            // The name goes on the button when it fits, and is always in the tooltip.
            const auto full = can && what.isNotEmpty() ? juce::String (verb) + ": " + what : juce::String (verb);
            const bool fits = juce::GlyphArrangement::getStringWidth (stemdeck::tokens::display (14.0f), full) <= (float) (b.getWidth() - 2 * stemdeck::tokens::gap6);
            if (const auto words = fits ? full : juce::String (verb); b.getButtonText() != words) b.setButtonText (words);
            if (b.getTitle() != full) b.setTitle (full);
            tip (b, can ? full : "Nothing to " + juce::String (verb).toLowerCase());
        };
        step (undo, "Undo", model.canUndo, model.undoStep); step (redo, "Redo", model.canRedo, model.redoStep);
        redo.setEnabled (model.canRedo);
        longer.setEnabled (model.canLonger); shorter.setEnabled (model.canShorter);
        fade.setEnabled (model.canFade); give.setEnabled (model.canGive); undo.setEnabled (model.canUndo);
        split.setEnabled (model.canSplit); remove.setEnabled (model.canDelete);
        tip (split, model.canSplit ? juce::String ("Split at the playhead (S)") : model.splitTip);
        split.setTitle (model.canSplit ? model.splitTip : juce::String ("Split here"));
        remove.setTitle (model.canDelete ? model.deleteTitle : juce::String ("Delete"));
        tip (remove, model.canDelete ? model.deleteTitle + " (Delete). Cmd-Z brings it back." : juce::String ("Pick a block to delete it"));
        play.setEnabled (model.hasTake && ! model.recording); record.setEnabled (true);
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
    std::array<BlockButton*, 14> buttons()
    { return { &longer, &shorter, &fade, &give, &play, &record, &undo, &redo, &all, &tempo, &exportMix, &offer, &split, &remove }; }

    void layoutBar (bool compact)
    {
        namespace T = stemdeck::tokens;
        namespace L = stemdeck::layout;
        const int h = compact ? 44 : 52, rowGap = T::gap6;
        auto inner = barBounds.reduced (kMargin, 0);
        inner = inner.withSizeKeepingCentre (inner.getWidth(), h * 2 + rowGap);
        const bool offering = model.offer.isNotEmpty();
        const auto cells = L::columns (inner, { L::Item::flexible (200, 330, 1.0f, 9, T::gap10), L::Item::fixed (juce::jmin (740, inner.getWidth() * 60 / 100), 10, 0) });
        wordsBounds = cells[0];
        auto right = inner.withLeft (cells[1].isEmpty() ? inner.getX() : cells[1].getX() - juce::jmin (90, juce::jmax (0, cells[0].getWidth() - 330)));
        wordsBounds.setRight (right.getX() - T::gap10);
        auto top = right.removeFromTop (h); right.removeFromTop (rowGap);
        auto place = [] (juce::Component& c, juce::Rectangle<int> b) { c.setVisible (! b.isEmpty()); c.setBounds (b); };
        // Top row: what happens to the picked block. Bottom row: play, record, history, out.
        // Split here used to sit on the bottom row because, on the top one, it pushed Undo
        // and Redo off at 1024 px (StemDeckBlocksArrangeSmall); Undo and Redo now live below.
        const auto a = L::columns (top, { L::Item::flexible (92, 122, 0.0f, 9, T::gap6), L::Item::flexible (96, 130, 0.0f, 9, T::gap6),
                                          L::Item::flexible (90, 120, 0.0f, 8, T::gap6), L::Item::flexible (94, 124, 0.0f, 8, T::gap6),
                                          L::Item::flexible (0, 0, 1.0f, 1, 0),
                                          L::Item::flexible (82, 100, 0.0f, 8, T::gap6), L::Item::flexible (68, 80, 0.0f, 9, 0) });
        place (longer, a[0]); place (shorter, a[1]); place (fade, a[2]); place (give, a[3]);
        place (split, a[5]); place (remove, a[6]);
        // Minimums sum to 604 px with gaps; the 1024 px window leaves this side about 632.
        const auto b = L::columns (right, { L::Item::flexible (96, 134, 0.0f, 9, T::gap6),
                                            L::Item::flexible (124, 162, 0.0f, 8, T::gap6),
                                            L::Item::flexible (72, 84, 0.0f, 7, T::gap6),
                                            L::Item::flexible (0, 0, 0.2f, 1, 0),
                                            L::Item::flexible (60, 150, 1.0f, 7, T::gap6),
                                            L::Item::flexible (56, 64, 0.3f, 7, T::gap6),
                                            L::Item::flexible (76, 84, 0.0f, 7, T::gap6), L::Item::flexible (84, 104, 0.0f, 10, 0) });
        place (play, b[0]);
        place (offer, offering ? b[1] : juce::Rectangle<int>());
        place (record, offering ? juce::Rectangle<int>() : b[1]);
        place (all, b[2]); place (undo, b[4]); place (redo, b[5]); place (tempo, b[6]); place (exportMix, b[7]);
    }

    ArrangeModel model;
    std::vector<std::unique_ptr<Block>> blocks;
    std::vector<std::unique_ptr<RowHead>> names;
    std::vector<std::unique_ptr<Pill>> pills;
    juce::Rectangle<int> barBounds, wordsBounds, ruler, board, pillBounds, songBounds;
    std::vector<int> songLine;                   // per song; -1 = not shown
    int firstRow = 0, shownRows = 0, songLineHeight = 18;
    float wheel = 0.0f;
    double zoom = 1.0, viewStart = 0.0;
    Handle handle;
    Guides guides { *this };
    Playhead playhead;
    Bubble bubble;
    juce::ScrollBar scroll { false };
    Scrolled scrolled { *this };
    BlockButton zoomOut { juce::String (juce::CharPointer_UTF8 ("\xe2\x88\x92")), BlockButton::Style::control },
                zoomIn { "+", BlockButton::Style::control }, zoomFit { "Fit", BlockButton::Style::control };
    BlockButton longer { "8 bars longer", BlockButton::Style::bar }, shorter { "8 bars shorter", BlockButton::Style::bar },
                fade { "Fade the end", BlockButton::Style::bar }, give { "Hand over now", BlockButton::Style::bar },
                play { "Play from here", BlockButton::Style::barPrimary }, record { "Record a take", BlockButton::Style::bar },
                undo { "Undo", BlockButton::Style::bar }, redo { "Redo", BlockButton::Style::bar }, all { "All tracks", BlockButton::Style::bar },
                tempo { "Tempo", BlockButton::Style::bar }, exportMix { "Export mix", BlockButton::Style::barPrimary },
                offer { "Split into stems", BlockButton::Style::barPrimary },
                split { "Split here", BlockButton::Style::bar }, remove { "Delete", BlockButton::Style::bar };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (BlocksArrangeView)
};

} // namespace stemdeck::blocks
