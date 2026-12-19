// MainPluginEditor::ArrangementRecorderView: timeline viewport (zoom/scroll), layout and paint.
// One class across MainPluginEditor_Arrangement*.cpp; see MainPluginEditor_Arrangement.cpp.
#include "MainPluginEditor.h"
#include "ArrangementComping.h"
#include "MainPluginEditorInternal.h"
#include "GainScale.h"
#include "LoopExtension.h"
#include "ChannelNaming.h"
#include "PerformanceLogTypes.h"

using namespace sdedit;

// ── Timeline viewport (zoom + horizontal scroll) ───────────────────────────────
double MainPluginEditor::ArrangementRecorderView::timelineContentSeconds() const
{
    const double maxLen = computeMaxLengthSeconds();
    if (maxLen > 0.0 && mode == Mode::Finished)
        return maxLen;
    const double bpm = juce::jlimit (40.0, 240.0, snapBpm > 0.0 ? snapBpm : 120.0);
    return 8.0 * (4.0 * 60.0 / bpm);   // empty arrangement spans 8 bars
}

double MainPluginEditor::ArrangementRecorderView::visibleSeconds() const
{
    return timelineContentSeconds() / juce::jmax (1.0, zoom);
}

void MainPluginEditor::ArrangementRecorderView::clampView()
{
    zoom = juce::jlimit (1.0, 64.0, zoom);
    const double maxStart = juce::jmax (0.0, timelineContentSeconds() - visibleSeconds());
    viewStartSeconds = juce::jlimit (0.0, maxStart, viewStartSeconds);
}

int MainPluginEditor::ArrangementRecorderView::timeToXIn (juce::Rectangle<int> track, double t) const
{
    const double vis = juce::jmax (1.0e-6, visibleSeconds());
    const double pps = (double) track.getWidth() / vis;
    return track.getX() + (int) std::round ((t - viewStartSeconds) * pps);
}

double MainPluginEditor::ArrangementRecorderView::xToTimeIn (juce::Rectangle<int> track, int x) const
{
    const double vis = juce::jmax (1.0e-6, visibleSeconds());
    const double pps = (double) track.getWidth() / vis;
    if (pps <= 0.0) return 0.0;
    return viewStartSeconds + (double) (x - track.getX()) / pps;
}

void MainPluginEditor::ArrangementRecorderView::setZoomAnchored (double newZoom, double anchorTime)
{
    newZoom = juce::jlimit (1.0, 64.0, newZoom);
    const double oldVis = visibleSeconds();
    const double frac = oldVis > 0.0 ? (anchorTime - viewStartSeconds) / oldVis : 0.0;
    zoom = newZoom;
    viewStartSeconds = anchorTime - frac * visibleSeconds();
    clampView();
    repaint();
}

void MainPluginEditor::ArrangementRecorderView::mouseWheelMove (const juce::MouseEvent& e,
                                                                const juce::MouseWheelDetails& wheel)
{
    const int labelWidth = trackHeaderWidth;
    auto track = laneRects[0].withTrimmedLeft (labelWidth).reduced (4, 3);
    if (track.getWidth() <= 0)
        track = getLocalBounds().withTrimmedLeft (labelWidth + 20).reduced (16, 12);

    if (e.mods.isCommandDown() || e.mods.isCtrlDown())   // zoom, anchored under the cursor
    {
        const double anchorTime = xToTimeIn (track, e.getPosition().x);
        setZoomAnchored (zoom * (wheel.deltaY > 0.0f ? 1.2 : 1.0 / 1.2), anchorTime);
    }
    else if (! e.mods.isShiftDown() && (int) shownLanes.size() > lanesPerPage)
    {
        const int direction = wheel.deltaY > 0.0f ? -1 : 1;
        firstVisibleLane = juce::jlimit (
            0, juce::jmax (0, (int) shownLanes.size() - lanesPerPage),
            firstVisibleLane + direction);
        repaint();
    }
    else                                                 // Shift+wheel: horizontal scroll
    {
        viewStartSeconds -= (double) wheel.deltaY * visibleSeconds() * 0.35;
        clampView();
        repaint();
    }
}

void MainPluginEditor::ArrangementRecorderView::zoomIn()    { setZoomAnchored (zoom * 1.5, viewStartSeconds + visibleSeconds() * 0.5); }
void MainPluginEditor::ArrangementRecorderView::zoomOut()   { setZoomAnchored (zoom / 1.5, viewStartSeconds + visibleSeconds() * 0.5); }
void MainPluginEditor::ArrangementRecorderView::zoomToFit() { zoom = 1.0; viewStartSeconds = 0.0; clampView(); repaint(); }

void MainPluginEditor::ArrangementRecorderView::setLoopEnabled (bool shouldLoop)
{
    loopEnabled = shouldLoop && (loopEndSeconds - loopStartSeconds > 1.0e-4);
    if (onLoopChanged) onLoopChanged (loopStartSeconds, loopEndSeconds, loopEnabled);
    repaint();
}

// ── Layout ──────────────────────────────────────────────────────────────────────
// Everything that decides WHERE something is lives here, including every hit
// target. paint() and the paint* helpers below only draw.

namespace
{
    namespace T = stemdeck::tokens;
    // The live recorder/editor is a separate surface from ArrangementView. Both
    // must use the same palette; changing only the latter leaves Replay looking
    // like a different application.
    constexpr auto kAccent = T::selected, kAccentViolet = T::effects;
    constexpr auto kDanger = T::meterHot, kHairline = T::borderFaint;
    constexpr auto kPanelDeep = T::bgWell, kTextPrimary = T::fgPrimary;
    constexpr auto kTextMuted = T::fgTertiary, kTextFaint = T::fgMuted;

    constexpr int kToolRailWidth = 42, kInspectorWidth = 244;
    constexpr int kHeaderHeight = 28, kRulerHeight = 26, kStatusHeight = 20;
    constexpr int kScrollBarHeight = 10, kDetailPanelHeight = 68;
    constexpr int kLaneGap = 2, kMinLaneHeight = 62, kMoreLanesHeight = 28;
    constexpr int kToolButtonCount = 5;

    struct ModeStyle { juce::Colour accent; juce::String label; };

    // Templated so this file-local helper can take the view's Mode enum without
    // naming ArrangementRecorderView, which is private to MainPluginEditor.
    // Lane names and kinds are stored in capitals ("CHANNEL A", "PERFORMANCE") and saved
    // in projects, so they are drawn in sentence case here rather than renamed:
    // "Channel A", "Performance". A one-letter word stays a capital (the channel letter).
    juce::String sentenceCase (const juce::String& stored)
    {
        if (stored != stored.toUpperCase()) return stored;           // a name the user typed
        auto words = juce::StringArray::fromTokens (stored.toLowerCase(), " ", "");
        for (int i = 0; i < words.size(); ++i)
            if (words[i].length() == 1 || i == 0)
                words.set (i, words[i].substring (0, 1).toUpperCase() + words[i].substring (1));
        return words.joinIntoString (" ");
    }

    template <typename ModeEnum>
    ModeStyle modeStyle (ModeEnum mode)
    {
        switch (mode)
        {
            case ModeEnum::Recording: return { juce::Colour (kDanger), "Recording" };
            case ModeEnum::Finished:  return { juce::Colour (kAccent), "" };   // the title already says Arrangement
            case ModeEnum::Idle:      break;
        }
        return { juce::Colour (kTextMuted), "Ready" };
    }
}

void MainPluginEditor::ArrangementRecorderView::resized()
{
    layoutTimeline();
}

void MainPluginEditor::ArrangementRecorderView::refreshShownLanes()
{
    auto holds = [this] (int lane)
    {
        const bool clipsHeard = ! clips[(size_t) lane].empty() && ! isSilent (lane);
        return clipsHeard || ! midiClips[(size_t) lane].empty();
    };
    bool anything = false;
    for (int lane = 0; lane < visibleLanes && ! anything; ++lane) anything = holds (lane);
    shownLanes.clear();
    foldedLanes = 0;
    for (int lane = 0; lane < visibleLanes; ++lane)
    {
        const bool empty = anything && ! holds (lane) && lane != selectedLane
                        && ! trackStates[(size_t) lane].recordArmed && ! editAuto[(size_t) lane].visible;
        if (empty && ! showEmptyLanes) { ++foldedLanes; continue; }
        shownLanes.push_back (lane);
    }
    if (shownLanes.empty()) shownLanes.push_back (0);
    if (showEmptyLanes && ! anything) showEmptyLanes = false;
}

void MainPluginEditor::ArrangementRecorderView::layoutTimeline()
{
    auto area = getLocalBounds().reduced (8, 7);

    // Pulsebox's most useful structural idea is a stable tool rail plus a
    // contextual inspector around one continuous timeline. Keep both adaptive:
    // the timeline gets the full component on compact windows.
    const bool showToolRail = getWidth() >= 760;
    const bool showInspector = getWidth() >= 1320 && getHeight() >= 500;
    toolRailBounds = showToolRail ? area.removeFromLeft (kToolRailWidth) : juce::Rectangle<int>();
    if (showToolRail) area.removeFromLeft (5);
    inspectorBounds = showInspector ? area.removeFromRight (kInspectorWidth) : juce::Rectangle<int>();
    if (showInspector) area.removeFromRight (5);

    toolRailButtonRects.fill ({});
    if (! toolRailBounds.isEmpty())
    {
        int y = toolRailBounds.getY() + 10;
        for (int i = 0; i < kToolButtonCount; ++i)
        {
            if (i == 3) y += 10;   // separates the edit tools from the clip actions
            toolRailButtonRects[(size_t) i] = { toolRailBounds.getX() + 4, y,
                                                toolRailBounds.getWidth() - 8, 34 };
            y += 40;
        }
    }

    auto& L = timeline;

    // Project/context row. The transport lives above this component; this row
    // answers the editing questions: where am I, how long is the take, and what
    // state is the capture in?
    L.header = area.removeFromTop (kHeaderHeight);
    area.removeFromTop (3);

    L.statusArea = area.removeFromBottom (kStatusHeight);
    area.removeFromBottom (3);

    // The wide contextual inspector owns clip/channel detail. Compact layouts
    // retain the bottom detail strip instead of squeezing the tracks.
    const bool showDetailPanel = inspectorBounds.isEmpty() && getHeight() >= 430;
    detailPanelBounds = showDetailPanel ? area.removeFromBottom (kDetailPanelHeight) : juce::Rectangle<int>();
    if (showDetailPanel)
        area.removeFromBottom (4);

    L.scrollStrip = area.removeFromBottom (kScrollBarHeight);
    area.removeFromBottom (3);

    // Bar/beat math driven by snap BPM (default 120). Empty arrangement shows 8 empty bars.
    L.maxLen      = computeMaxLengthSeconds();
    L.bpm         = juce::jlimit (40.0, 240.0, snapBpm > 0.0 ? snapBpm : 120.0);
    L.secsPerBeat = 60.0 / L.bpm;
    L.secsPerBar  = 4.0 * L.secsPerBeat;
    L.rulerLen    = timelineContentSeconds();

    // X-range shared by the ruler, grid, clips, playhead and scrollbar (zoom/scroll aware).
    L.gridLeft  = area.getX() + trackHeaderWidth + 4;
    L.gridRight = area.getRight() - 4;
    L.mapRect   = { L.gridLeft, area.getY(), juce::jmax (1, L.gridRight - L.gridLeft), 1 };
    timelineMapRect = L.mapRect;   // click-to-seek hit-testing

    // Resolve vertical paging before anything reads it. The ruler label used to
    // read the previous frame's lanesPerPage, so compact layouts claimed every
    // track was visible while one was off-screen.
    refreshShownLanes();
    const int shownCount = juce::jmax (1, (int) shownLanes.size());
    const bool moreRow = foldedLanes > 0 || showEmptyLanes;
    const int moreHeight = moreRow ? kMoreLanesHeight + kLaneGap : 0;
    const int pagingHeight = juce::jmax (1, area.getHeight() - kRulerHeight - moreHeight);
    lanesPerPage = juce::jlimit (1, shownCount,
        juce::jmax (1, (pagingHeight - kMinLaneHeight - kLaneGap) / (kMinLaneHeight + kLaneGap)));
    firstVisibleLane = juce::jlimit (0, juce::jmax (0, shownCount - lanesPerPage), firstVisibleLane);

    L.ruler = area.removeFromTop (kRulerHeight);
    auto rulerTimeline = L.ruler;
    L.rulerLabel = rulerTimeline.removeFromLeft (trackHeaderWidth);
    rulerBounds = rulerTimeline;   // timeline portion of the ruler: click here to seek

    // Only visit bars in the viewport. Long live recordings used to redraw the
    // entire song grid once per track, even when the editor showed a tiny window.
    const int totalBars = juce::jmax (1, (int) std::ceil (L.rulerLen / L.secsPerBar));
    L.firstVisibleBar = juce::jlimit (0, totalBars,
        (int) std::floor (viewStartSeconds / L.secsPerBar) - 1);
    L.lastVisibleBar = juce::jlimit (L.firstVisibleBar, totalBars,
        (int) std::ceil ((viewStartSeconds + visibleSeconds()) / L.secsPerBar) + 1);
    const int visibleBarCount = juce::jmax (1, L.lastVisibleBar - L.firstVisibleBar);
    L.labelStep = visibleBarCount > 96 ? 16
                : visibleBarCount > 48 ? 8
                : visibleBarCount > 24 ? 4
                : visibleBarCount > 12 ? 2 : 1;

    // Keep track controls finger-sized as projects grow. The master reference is
    // pinned; source tracks scroll vertically instead of collapsing into unusable
    // 16-pixel rows.
    L.shownTracks = juce::jmin (lanesPerPage, (int) shownLanes.size() - firstVisibleLane);
    const int lanesTotal = L.shownTracks + 1;
    L.laneHeight = juce::jmax (kMinLaneHeight,
                               (area.getHeight() - moreHeight - kLaneGap * (lanesTotal - 1)) / lanesTotal);
    L.gridTop    = area.getY();
    L.gridBottom = area.getY() + lanesTotal * L.laneHeight + (lanesTotal - 1) * kLaneGap;

    // Every lane's targets are cleared first, so a lane paged off-screen cannot
    // keep a live button over the lane that replaced it.
    laneRects.fill ({});
    for (auto* rects : { &muteBtnRects, &soloBtnRects, &armBtnRects,
                         &monitorBtnRects, &routeBtnRects, &gainSliderRects })
        rects->fill ({});
    autoBtnRects.fill ({});
    autoTargetRects.fill ({});

    auto placeLane = [this] (int lane, juce::Rectangle<int> laneRect)
    {
        laneRects[(size_t) lane] = laneRect;
        const auto h = laneHeaderGeometry (lane, laneRect);
        muteBtnRects[(size_t) lane]    = h.mute;
        soloBtnRects[(size_t) lane]    = h.solo;
        armBtnRects[(size_t) lane]     = h.recordable ? h.armSlot : juce::Rectangle<int>();
        monitorBtnRects[(size_t) lane] = h.monitorable ? h.monitorSlot : juce::Rectangle<int>();
        routeBtnRects[(size_t) lane]   = h.route;
        gainSliderRects[(size_t) lane] = h.gainTrack.expanded (0, 4);
        if (lane < numLanes)
        {
            autoBtnRects[(size_t) lane] = h.automation;
            if (editAuto[(size_t) lane].visible)
                autoTargetRects[(size_t) lane] = autoTargetChipRect (laneTrackRect (laneRect));
        }
    };

    // Arrangement convention: source tracks top-to-bottom, master bus anchored
    // at the bottom of the stack.
    for (int page = 0; page < L.shownTracks; ++page)
    {
        placeLane (shownLanes[(size_t) (firstVisibleLane + page)], area.removeFromTop (L.laneHeight));
        area.removeFromTop (kLaneGap);
    }
    moreLanesRect = {};
    if (moreRow)
    {
        moreLanesRect = area.removeFromTop (kMoreLanesHeight).withWidth (trackHeaderWidth + 220);
        area.removeFromTop (kLaneGap);
    }
    L.masterLaneRect = area.removeFromTop (L.laneHeight);
    placeLane (masterLane, L.masterLaneRect);

    const auto inspector = inspectorGeometry();
    inspectorMixTabRect     = inspector.mixTab;
    inspectorFxTabRect      = inspector.fxTab;
    inspectorMuteRect       = inspector.mute;
    inspectorSoloRect       = inspector.solo;
    inspectorAutomationRect = inspector.automation;
    inspectorGainTrackRect  = inspector.gainTrack;

    // Horizontal scrollbar: the visible window over the whole arrangement.
    scrollTrackBounds = { L.gridLeft, L.scrollStrip.getY(),
                          juce::jmax (1, L.gridRight - L.gridLeft), L.scrollStrip.getHeight() };
    scrollThumbBounds = {};
    if (const double content = timelineContentSeconds(); content > 0.0)
    {
        const double f0 = juce::jlimit (0.0, 1.0, viewStartSeconds / content);
        const double f1 = juce::jlimit (0.0, 1.0, (viewStartSeconds + visibleSeconds()) / content);
        const int tx = scrollTrackBounds.getX() + (int) std::round (f0 * scrollTrackBounds.getWidth());
        const int tw = juce::jmax (18, (int) std::round ((f1 - f0) * scrollTrackBounds.getWidth()));
        scrollThumbBounds = { tx, scrollTrackBounds.getY(), tw, scrollTrackBounds.getHeight() };
    }
}

MainPluginEditor::ArrangementRecorderView::LaneHeaderGeometry
MainPluginEditor::ArrangementRecorderView::laneHeaderGeometry (int lane, juce::Rectangle<int> laneRect) const
{
    LaneHeaderGeometry h;
    h.cell = laneRect.removeFromLeft (trackHeaderWidth);

    auto hc = h.cell.reduced (10, 4);
    auto topLine = hc.removeFromTop (juce::jmin (22, hc.getHeight()));
    h.numberBox = topLine.removeFromLeft (24);
    h.titleBox  = topLine.reduced (6, 0);
    h.typeBox   = h.titleBox.removeFromRight (58);

    auto controls = hc.removeFromTop (juce::jmin (18, hc.getHeight()));
    h.controls = controls;
    h.hasMixControls = lane >= 0 && lane != masterLane && lane < numEditableLanes;
    if (h.hasMixControls)
    {
        h.mute        = controls.removeFromLeft (22).reduced (1, 1);
        h.solo        = controls.removeFromLeft (22).reduced (1, 1);
        h.automation  = controls.removeFromLeft (22).reduced (1, 1);
        h.armSlot     = controls.removeFromLeft (22).reduced (1, 1);
        h.monitorSlot = controls.removeFromLeft (22).reduced (1, 1);
        const auto type = trackStates[(size_t) lane].type;
        h.recordable  = type == TrackType::Midi || type == TrackType::LiveInput;
        h.monitorable = type == TrackType::LiveInput;
        h.route       = controls.reduced (2, 1);
    }

    // Compact but real track gain: drag horizontally; double-click returns to 0 dB.
    auto gainRow = hc.getHeight() > 5 ? hc.withTrimmedTop (juce::jmax (0, hc.getHeight() - 13)) : controls;
    h.gainValue = gainRow.removeFromRight (42);
    h.gainTrack = gainRow.reduced (1, 5);
    return h;
}

MainPluginEditor::ArrangementRecorderView::InspectorGeometry
MainPluginEditor::ArrangementRecorderView::inspectorGeometry() const
{
    InspectorGeometry ig;
    if (inspectorBounds.isEmpty())
        return ig;

    auto panel = inspectorBounds.reduced (8, 7);
    auto tabs = panel.removeFromTop (30);
    ig.mixTab = tabs.removeFromLeft ((tabs.getWidth() - 4) / 2);
    tabs.removeFromLeft (4);
    ig.fxTab = tabs;
    panel.removeFromTop (10);

    if (juce::isPositiveAndBelow (selectedLane, numEditableLanes))
    {
        ig.channelHead = panel.removeFromTop (54);
        panel.removeFromTop (6);

        if (! inspectorShowsFx)
        {
            auto actions = panel.removeFromTop (28);
            const int gap = 5;
            const int bw = (actions.getWidth() - gap * 2) / 3;
            ig.mute = actions.removeFromLeft (bw);
            actions.removeFromLeft (gap);
            ig.solo = actions.removeFromLeft (bw);
            actions.removeFromLeft (gap);
            ig.automation = actions;

            panel.removeFromTop (14);
            auto mixArea = panel.removeFromTop (210);
            ig.mixTitle  = mixArea.removeFromTop (17);
            ig.faderArea = mixArea.removeFromLeft (80).withSizeKeepingCentre (72, 172);
            ig.gainTrack = { ig.faderArea.getCentreX() - 4, ig.faderArea.getY() + 12,
                             8, ig.faderArea.getHeight() - 36 };
            ig.readout   = mixArea.reduced (8, 14);
            panel.removeFromTop (8);
        }
    }

    ig.body = panel;
    return ig;
}

// ── Paint ───────────────────────────────────────────────────────────────────────

void MainPluginEditor::ArrangementRecorderView::paint (juce::Graphics& g)
{
    // Lanes, selection, paging and zoom all change without a resize, so the
    // frame is re-laid-out before it is drawn. Layout is cheap arithmetic.
    layoutTimeline();

    const auto bounds = getLocalBounds().toFloat();

    // Neutral, low-glare DAW canvas: dense enough for long sessions while the
    // clips and performance state carry the colour.
    g.setColour (T::c (T::bgPanel));
    g.fillRoundedRectangle (bounds, 7.0f);

    // Mode reads as a flat 2px bar along the top edge, not a frame.
    g.setColour (modeStyle (mode).accent.withAlpha (0.75f));
    g.fillRoundedRectangle (bounds.getX() + 10.0f, bounds.getY(), bounds.getWidth() - 20.0f, 2.0f, 1.0f);

    paintToolRail (g);
    if (! inspectorBounds.isEmpty())
    {
        g.setColour (juce::Colour (T::bgPanel2));
        g.fillRoundedRectangle (inspectorBounds.toFloat(), 6.0f);
    }
    paintHeaderRow (g);
    paintRuler (g);

    const auto& L = timeline;
    g.setColour (juce::Colour (kPanelDeep).withAlpha (0.65f));
    g.fillRect (L.gridLeft, L.gridTop, L.gridRight - L.gridLeft, L.gridBottom - L.gridTop);

    for (int page = 0; page < L.shownTracks; ++page)
    {
        const int i = shownLanes[(size_t) (firstVisibleLane + page)];
        paintLane (g, i, laneRects[(size_t) i],
                   stemdeck::displayChannelName (laneDisplayNames[(size_t) i]), deckAccent (i));
    }
    if (! moreLanesRect.isEmpty())
    {
        const bool over = moreLanesRect.contains (getMouseXYRelative());
        g.setColour (T::c (over ? T::bgControlHover : T::bgControl));
        g.fillRoundedRectangle (moreLanesRect.toFloat().reduced (0.0f, 1.0f), T::radiusControl);
        g.setColour (T::c (T::fgSecondary));
        g.setFont (T::ui (T::tSmall, true));
        g.drawText (showEmptyLanes ? juce::String ("Hide empty tracks")
                                   : "+ " + juce::String (foldedLanes) + (foldedLanes == 1 ? " empty track" : " empty tracks"),
                    moreLanesRect.reduced (10, 0), juce::Justification::centredLeft, true);
    }
    paintLane (g, masterLane, L.masterLaneRect, "Mix as played", juce::Colour (kAccent));

    paintDetailPanel (g);
    paintInspector (g);
    paintLauncherSlotStates (g);
    paintTimelineOverlays (g);
    paintScrollbar (g);
    paintStatusBar (g);
}

void MainPluginEditor::ArrangementRecorderView::paintToolRail (juce::Graphics& g) const
{
    if (toolRailBounds.isEmpty())
        return;

    g.setColour (T::c (T::bgWell));
    g.fillRoundedRectangle (toolRailBounds.toFloat(), 6.0f);

    bool anyAutomation = false;
    for (int i = 0; i < visibleLanes; ++i)
        anyAutomation = anyAutomation || editAuto[(size_t) i].visible;
    const std::array<bool, kToolButtonCount> active {{ ! razorMode && ! anyAutomation,
                                                       razorMode, anyAutomation, false, false }};

    for (int i = 0; i < kToolButtonCount; ++i)
    {
        const auto button = toolRailButtonRects[(size_t) i];
        if (active[(size_t) i])
        {
            g.setColour (T::c (T::bgControl));
            g.fillRoundedRectangle (button.toFloat(), 6.0f);
            g.setColour (juce::Colour (kAccent));
            g.fillRoundedRectangle ((float) button.getX(), (float) button.getY() + 4.0f,
                                    2.0f, (float) button.getHeight() - 8.0f, 1.0f);
        }

        const auto icon = button.toFloat().reduced (9.0f);
        g.setColour ((active[(size_t) i] ? juce::Colour (kTextPrimary)
                                         : juce::Colour (kTextMuted)).withAlpha (0.9f));
        if (i == 0) // pointer/select
        {
            juce::Path p;
            p.startNewSubPath (icon.getX() + 2.0f, icon.getY() + 1.0f);
            p.lineTo (icon.getRight() - 2.0f, icon.getCentreY());
            p.lineTo (icon.getCentreX(), icon.getBottom() - 1.0f);
            p.closeSubPath();
            g.strokePath (p, juce::PathStrokeType (1.7f));
        }
        else if (i == 1) // razor/scissors
        {
            g.drawEllipse (icon.getX(), icon.getY() + 1.0f, 5.0f, 5.0f, 1.4f);
            g.drawEllipse (icon.getX(), icon.getBottom() - 6.0f, 5.0f, 5.0f, 1.4f);
            g.drawLine (icon.getX() + 4.5f, icon.getY() + 4.0f,
                        icon.getRight(), icon.getBottom() - 1.0f, 1.5f);
            g.drawLine (icon.getX() + 4.5f, icon.getBottom() - 4.0f,
                        icon.getRight(), icon.getY() + 1.0f, 1.5f);
        }
        else if (i == 2) // automation curve
        {
            juce::Path p;
            p.startNewSubPath (icon.getX(), icon.getBottom() - 2.0f);
            p.lineTo (icon.getCentreX(), icon.getY() + 3.0f);
            p.lineTo (icon.getRight(), icon.getCentreY());
            g.strokePath (p, juce::PathStrokeType (1.5f));
            for (auto pt : { juce::Point<float> (icon.getX(), icon.getBottom() - 2.0f),
                             juce::Point<float> (icon.getCentreX(), icon.getY() + 3.0f),
                             juce::Point<float> (icon.getRight(), icon.getCentreY()) })
                g.fillEllipse (pt.x - 2.0f, pt.y - 2.0f, 4.0f, 4.0f);
        }
        else if (i == 3) // duplicate
        {
            g.drawRoundedRectangle (icon.translated (3.0f, -2.0f), 2.0f, 1.3f);
            g.drawRoundedRectangle (icon.translated (-2.0f, 3.0f), 2.0f, 1.3f);
        }
        else // lock
        {
            auto body = icon.withTrimmedTop (icon.getHeight() * 0.42f);
            g.drawRoundedRectangle (body, 2.0f, 1.4f);
            juce::Path shackle;
            shackle.addCentredArc (icon.getCentreX(), body.getY(), icon.getWidth() * 0.28f,
                                   icon.getHeight() * 0.32f, 0.0f,
                                   juce::MathConstants<float>::pi,
                                   juce::MathConstants<float>::twoPi, true);
            g.strokePath (shackle, juce::PathStrokeType (1.4f));
        }
    }
}

void MainPluginEditor::ArrangementRecorderView::paintHeaderRow (juce::Graphics& g) const
{
    const auto& L = timeline;
    const auto style = modeStyle (mode);
    auto header = L.header;

    auto titleBox = header.removeFromLeft (trackHeaderWidth);
    g.setFont (T::section (17.0f));
    g.setColour (juce::Colour (kTextPrimary));
    g.drawText ("Arrangement", titleBox.reduced (10, 0), juce::Justification::centredLeft);

    const double projectBars = L.maxLen * L.bpm / 60.0 / 4.0;
    auto metrics = header.removeFromRight (270);
    g.setFont (T::numeric (9.5f, true));
    g.setColour (juce::Colour (kTextMuted));
    g.drawText (juce::String (L.bpm, 1) + " BPM    4/4    "
                    + juce::String (juce::jmax (1, (int) std::ceil (projectBars))) + " bars",
                metrics, juce::Justification::centredRight);

    g.setFont (T::technical (10.5f, true));
    g.setColour (style.accent.withAlpha (0.95f));
    if (mode == Mode::Recording)
    {
        const int total = (int) std::floor (elapsedSeconds);
        const auto blink = ((juce::Time::currentTimeMillis() / 500) % 2) == 0;
        const juce::String dot = blink ? juce::String (juce::CharPointer_UTF8 ("\xe2\x97\x8f ")) : juce::String ("  ");
        g.drawText (dot + style.label + "  " + juce::String::formatted ("%02d:%02d", total / 60, total % 60),
                    header.reduced (8, 0), juce::Justification::centredLeft);
    }
    else
    {
        g.drawText (style.label, header.reduced (8, 0), juce::Justification::centredLeft);
    }
}

void MainPluginEditor::ArrangementRecorderView::paintRuler (juce::Graphics& g) const
{
    const auto& L = timeline;
    g.setColour (T::c (T::bgPanel2));
    g.fillRect (L.ruler);

    g.setFont (juce::FontOptions (10.0f, juce::Font::bold));
    g.setColour (juce::Colour (kTextMuted));
    const int shownCount = (int) shownLanes.size();
    const auto trackRange = shownCount > lanesPerPage
        ? "Tracks " + juce::String (firstVisibleLane + 1) + " to "
            + juce::String (juce::jmin (shownCount, firstVisibleLane + lanesPerPage))
            + " of " + juce::String (shownCount)
        : juce::String (shownCount) + (shownCount == 1 ? " track" : " tracks");
    g.drawText (trackRange, L.rulerLabel.reduced (10, 0), juce::Justification::centredLeft);

    const auto ruler = rulerBounds;
    g.setColour (juce::Colour (kHairline));
    g.drawHorizontalLine (ruler.getBottom() - 1, (float) ruler.getX(), (float) ruler.getRight());
    g.setFont (juce::FontOptions (10.0f, juce::Font::bold));
    g.saveState();
    g.reduceClipRegion (ruler);
    for (int bar = L.firstVisibleBar; bar <= L.lastVisibleBar; ++bar)
    {
        const double t = (double) bar * L.secsPerBar;
        if (t > L.rulerLen) break;
        const int x = timeToXIn (L.mapRect, t);
        const bool labeled = (bar % L.labelStep) == 0;
        g.setColour (T::c (T::borderSubtle).withAlpha (labeled ? 0.85f : 0.45f));
        g.drawVerticalLine (x, (float) ruler.getY() + (labeled ? 3.0f : 8.0f), (float) ruler.getBottom());
        if (labeled)
        {
            const bool major = (bar % 4) == 0;   // emphasise 4-bar groups like FL
            g.setColour (major ? juce::Colour (kTextPrimary).withAlpha (0.9f) : juce::Colour (kTextMuted));
            g.drawText (juce::String (bar + 1), x + 3, ruler.getY() - 1, 30, kRulerHeight, juce::Justification::centredLeft);
        }
    }
    g.restoreState();
}

// ── One lane: fixed header + clipped timeline ───────────────────────────────────

void MainPluginEditor::ArrangementRecorderView::paintLane (juce::Graphics& g, int lane,
                                                          juce::Rectangle<int> laneRect,
                                                          const juce::String& laneTitle,
                                                          juce::Colour colour) const
{
    const bool isSelected = lane == selectedLane;
    paintLaneHeader (g, lane, laneRect, laneTitle, colour);

    const auto track = laneTrackRect (laneRect);   // must match hitTestAt

    // Clip everything in this lane to the track so zoomed/scrolled content never
    // bleeds into the header column or past the right edge.
    g.saveState();
    g.reduceClipRegion (track);

    // The track lane is a tinted well with one hairline above it.
    g.setColour (T::c (isSelected ? T::bgPanel : T::bgWell));
    g.fillRect (track);
    g.setColour (T::c (T::borderSubtle));
    g.drawLine ((float) track.getX(), (float) track.getY() + 0.5f, (float) track.getRight(), (float) track.getY() + 0.5f, 1.0f);

    paintLaneGrid (g, track);
    paintDemoBlock (g, lane, track, colour);

    const bool editable = lane >= 0 && lane < numEditableLanes;
    if (mode == Mode::Finished && timeline.maxLen > 0.0 && editable && ! clips[(size_t) lane].empty())
        paintAudioClips (g, lane, track, colour, isSelected);
    else if (mode == Mode::Recording)
        paintRecordingLane (g, track, colour);
    else if (! (editable && ! midiClips[(size_t) lane].empty()))
        paintEmptyLaneHint (g, lane, track);

    if (editable)
        paintMidiClips (g, lane, track, colour);
    if (lane >= 0 && lane < numLanes && editAuto[(size_t) lane].visible)
        paintAutomationEditor (g, lane, track);

    g.restoreState();   // end track clip region
}

void MainPluginEditor::ArrangementRecorderView::paintLaneHeader (juce::Graphics& g, int lane,
                                                                juce::Rectangle<int> laneRect,
                                                                const juce::String& laneTitle,
                                                                juce::Colour colour) const
{
    const auto h = laneHeaderGeometry (lane, laneRect);
    const bool isSelected = lane == selectedLane;
    const auto& state = trackStates[(size_t) lane];

    // Fixed track controls, visually separated from the scrolling timeline.
    g.setColour (T::c (isSelected ? T::bgControl : T::bgPanel2));
    g.fillRect (h.cell);
    g.setColour (colour.withAlpha (isSelected ? 1.0f : 0.78f));
    g.fillRect (h.cell.getX(), h.cell.getY(), 5, h.cell.getHeight());
    g.setColour (T::c (T::borderSubtle));
    g.drawHorizontalLine (h.cell.getBottom() - 1, (float) h.cell.getX(), (float) h.cell.getRight());

    g.setColour (colour.withAlpha (0.18f));
    g.fillRoundedRectangle (h.numberBox.toFloat().reduced (1.0f), 3.0f);
    g.setColour (colour.withAlpha (0.95f));
    g.setFont (juce::FontOptions (9.5f, juce::Font::bold));
    g.drawText (lane == masterLane ? "M" : juce::String (lane + 1), h.numberBox, juce::Justification::centred);

    g.setColour (juce::Colour (kTextPrimary).withAlpha (laneAudible (lane) ? 0.96f : 0.42f));
    g.setFont (T::ui (13.0f, true));
    g.drawText (sentenceCase (laneTitle), h.titleBox, juce::Justification::centredLeft, true);
    g.setColour (colour.withAlpha (0.16f));
    g.fillRoundedRectangle (h.typeBox.toFloat().reduced (1.0f, 3.0f), 3.0f);
    g.setColour (colour.withAlpha (0.88f));
    g.setFont (juce::FontOptions (9.0f, juce::Font::bold));
    g.drawFittedText (sentenceCase (trackTypeLabel (state.type)), h.typeBox.reduced (3, 1), juce::Justification::centred, 1);

    auto drawTag = [&] (juce::Rectangle<int> r, const char* tag, bool on, juce::Colour onCol)
    {
        g.setColour (on ? onCol.withAlpha (0.92f) : T::c (T::bgWell));
        g.fillRoundedRectangle (r.toFloat(), 3.0f);
        g.setColour (on ? T::c (T::barText) : juce::Colour (kTextMuted));
        g.setFont (juce::FontOptions (9.5f, juce::Font::bold));
        g.drawText (tag, r, juce::Justification::centred);
    };

    if (h.hasMixControls)
    {
        drawTag (h.mute, "M", laneMuted[(size_t) lane], juce::Colour (kDanger));
        drawTag (h.solo, "S", laneSoloed[(size_t) lane], juce::Colour (kAccent));
        drawTag (h.automation, "A", lane < numLanes && editAuto[(size_t) lane].visible, juce::Colour (kAccentViolet));
        drawTag (h.armSlot, h.recordable ? "R" : "-", h.recordable && state.recordArmed, juce::Colour (kDanger));
        drawTag (h.monitorSlot, h.monitorable ? "I" : "-", h.monitorable && state.monitoring, juce::Colour (kAccent));

        g.setColour (T::c (T::bgWell));
        g.fillRoundedRectangle (h.route.toFloat(), 3.0f);
        g.setColour (juce::Colour (kTextMuted));
        g.setFont (juce::FontOptions (8.0f, juce::Font::bold));
        const auto route = state.inputRoute == "None" ? state.outputRoute : state.inputRoute;
        g.drawFittedText (route, h.route.reduced (3, 0), juce::Justification::centred, 1);
    }
    else if (lane == masterLane)
    {
        g.setColour (juce::Colour (kTextFaint));
        g.setFont (juce::FontOptions (8.5f, juce::Font::bold));
        g.drawText ("To compare with. Not in the export", h.controls, juce::Justification::centredLeft);
    }

    g.setColour (T::c (T::bgWell2));
    g.fillRoundedRectangle (h.gainTrack.toFloat(), 2.0f);
    const float gainNorm = stemdeck::gainscale::bipolarDbToNorm (laneGainDb[(size_t) lane]);
    const float gainX = (float) h.gainTrack.getX() + gainNorm * (float) h.gainTrack.getWidth();
    g.setColour (colour.withAlpha (0.82f));
    g.fillRoundedRectangle (h.gainTrack.toFloat().withWidth (juce::jmax (1.0f, gainX - (float) h.gainTrack.getX())), 2.0f);
    g.setColour (juce::Colour (kTextPrimary));
    g.fillEllipse (gainX - 2.5f, (float) h.gainTrack.getCentreY() - 2.5f, 5.0f, 5.0f);
    g.setColour (juce::Colour (kTextMuted));
    g.setFont (juce::FontOptions (8.5f, juce::Font::bold));
    g.drawText (stemdeck::gainscale::percentTextFromDb (laneGainDb[(size_t) lane]) + "%",
                h.gainValue, juce::Justification::centredRight);
}

void MainPluginEditor::ArrangementRecorderView::paintLaneGrid (juce::Graphics& g, juce::Rectangle<int> track) const
{
    // Adaptive bar/beat grid over only the visible time window, drawn per lane
    // over its banding so translucent lane fills cannot wash it out.
    const auto& L = timeline;
    auto gx = [&] (double t) { return timeToXIn (track, t); };
    const float top = (float) track.getY(), bot = (float) track.getBottom();
    for (int bar = L.firstVisibleBar; bar < L.lastVisibleBar; ++bar)
    {
        const double t = (double) bar * L.secsPerBar;
        if (t > L.rulerLen) break;
        const int x  = gx (t);
        const int xN = gx (juce::jmin (L.rulerLen, (double) (bar + 1) * L.secsPerBar));
        if ((bar % 2) == 1)   // alternating bar shading
        {
            g.setColour (juce::Colour (kTextPrimary).withAlpha (0.025f));
            g.fillRect (x, track.getY(), xN - x, track.getHeight());
        }
        const bool wideBar = (xN - x) > 120;
        for (int beat = 1; beat < 4; ++beat)
        {
            const double bt = t + beat * L.secsPerBeat;
            if (bt > L.rulerLen) break;
            g.setColour (juce::Colour (kHairline).withAlpha (0.28f));
            g.drawVerticalLine (gx (bt), top, bot);
            if (wideBar)   // half-beat ticks only when there's room
            {
                g.setColour (juce::Colour (kHairline).withAlpha (0.12f));
                g.drawVerticalLine (gx (bt - 0.5 * L.secsPerBeat), top, bot);
            }
        }
    }
    for (int bar = L.firstVisibleBar; bar <= L.lastVisibleBar; ++bar)   // bar lines on top; every 4th brighter
    {
        const double t = (double) bar * L.secsPerBar;
        if (t > L.rulerLen) break;
        const bool major = (bar % 4) == 0;
        g.setColour (juce::Colour (major ? kTextFaint : kHairline).withAlpha (major ? 0.55f : 0.4f));
        g.drawVerticalLine (gx (t), top, bot);
    }
}

void MainPluginEditor::ArrangementRecorderView::paintDemoBlock (juce::Graphics& g, int lane,
                                                               juce::Rectangle<int> track,
                                                               juce::Colour colour) const
{
    // Showcase demo clip block on empty lanes (replaced by real clips once
    // anything is recorded/imported).
    if (! showDemoBlocks || lane < 0 || lane >= numLanes
        || ! clips[(size_t) lane].empty() || ! midiClips[(size_t) lane].empty())
        return;

    // Four lengths, cycled. This indexed a 4-element array with any lane below
    // 16 before, which read past its end from the fifth lane on.
    static const std::array<float, 4> demoEnd { 0.56f, 0.38f, 0.47f, 0.60f };
    auto blk = track.toFloat().reduced (0.0f, 3.0f).translated (track.getWidth() * 0.006f, 0.0f);
    blk = blk.withWidth (track.getWidth() * demoEnd[(size_t) lane % demoEnd.size()]);
    g.setColour (colour.withAlpha (0.30f));
    g.fillRoundedRectangle (blk, 3.0f);
    g.setColour (colour.withAlpha (0.45f));
    for (float bx = blk.getX() + 6.0f; bx < blk.getRight() - 4.0f; bx += 5.0f)
        g.drawVerticalLine ((int) bx, blk.getY() + 4.0f, blk.getBottom() - 4.0f);
}

void MainPluginEditor::ArrangementRecorderView::paintAudioClips (juce::Graphics& g, int lane,
                                                                juce::Rectangle<int> track,
                                                                juce::Colour colour,
                                                                bool laneSelected) const
{
    juce::Rectangle<int> firstBody;   // anchors the automation overlay
    const auto& laneClips = clips[(size_t) lane];
    for (int ci = 0; ci < (int) laneClips.size(); ++ci)
    {
        const auto body = paintAudioClip (g, lane, ci, track, colour, laneSelected);
        if (ci == 0) firstBody = body;
    }

    // Automation curves span the whole lane (drawn once, over the track).
    if (lane < numLanes && ! firstBody.isEmpty())
        for (const auto& curve : deckAutomation[(size_t) lane])
            drawCurve (g, track.withTrimmedTop (firstBody.getY() - track.getY()).reduced (2), curve, timeline.maxLen);
}

juce::Rectangle<int> MainPluginEditor::ArrangementRecorderView::paintAudioClip (juce::Graphics& g, int lane,
                                                                                int ci,
                                                                                juce::Rectangle<int> track,
                                                                                juce::Colour colour,
                                                                                bool laneSelected) const
{
    const auto& clip = clips[(size_t) lane][(size_t) ci];
    if (clip.durationSeconds <= 0.0)
        return {};

    auto timeToX = [&] (double t) -> int { return timeToXIn (track, t); };

    // Each clip draws from its own source thumbnail (free-imported clips) or
    // the lane's recording thumbnail (recorded / razor-split clips).
    auto* clipThumb = thumbForClip (lane, clip);
    const double laneLen = (clipThumb != nullptr && clipThumb->getTotalLength() > 0.0)
                               ? clipThumb->getTotalLength() : clip.durationSeconds;
    const juce::Colour clipColour = clip.colourArgb != 0 ? juce::Colour (clip.colourArgb) : colour;

    const double clipStart = juce::jlimit (0.0, laneLen, clip.trimStartSeconds);                          // source in-point
    const double clipEnd   = juce::jlimit (clipStart, laneLen, clip.trimEndSeconds > 0.0 ? clip.trimEndSeconds : laneLen);  // source out-point
    const double fadeIn    = juce::jlimit (0.0, clipEnd - clipStart, clip.fadeInSeconds);
    const double fadeOut   = juce::jlimit (0.0, clipEnd - clipStart - fadeIn, clip.fadeOutSeconds);
    const bool clipSelected = laneSelected && ci == selectedClip;

    // Rect comes from the timeline position; the waveform is drawn from the source region.
    // A loop region dragged past what was performed: until release writes the
    // repeats, draw the performed part from the print and the extension as
    // repeats of the last cycle.
    const bool loopExtending = clip.canLoopExtend()
                            && clip.trimEndSeconds > clip.loopRecordedEndSeconds + 1.0e-6;
    const double performedEnd = loopExtending ? juce::jlimit (clipStart, laneLen, clip.loopRecordedEndSeconds) : clipEnd;
    const double tlStart = clip.timelineStartSeconds;
    const double tlEnd   = tlStart + ((loopExtending ? clip.trimEndSeconds : clipEnd) - clipStart);
    const int clipX0 = timeToX (tlStart);
    const int clipX1 = juce::jmax (clipX0 + 6, timeToX (tlEnd));
    auto clipRect = juce::Rectangle<int> (clipX0, track.getY(), clipX1 - clipX0, track.getHeight());

    const int headerBand = juce::jlimit (10, 14, clipRect.getHeight() / 3);
    auto patternHeader = clipRect.withHeight (headerBand);
    auto patternBody   = clipRect.withTrimmedTop (headerBand);

    // FL clip block: rounded tinted body + solid rounded-top title strip.
    auto clipF = clipRect.toFloat().reduced (0.5f);
    const float radius = 3.0f;
    g.setColour (clipColour.withAlpha (clipSelected ? 0.34f : 0.20f));   // flat body
    g.fillRoundedRectangle (clipF, radius);

    juce::Path titlePath;
    titlePath.addRoundedRectangle (clipF.getX(), clipF.getY(), clipF.getWidth(), (float) headerBand,
                                   radius, radius, true, true, false, false);
    g.setColour (clipColour.withAlpha (clipSelected ? 0.98f : 0.82f));
    g.fillPath (titlePath);

    // Selection is the one place a ring stays: it must read at a glance
    // across a dense timeline. Unselected regions carry no outline.
    if (clipSelected)
    {
        g.setColour (juce::Colour (kTextPrimary));
        g.drawRoundedRectangle (clipF.reduced (0.5f), radius, 1.5f);
    }

    // Every region carries its own identity; split/duplicated clips remain
    // understandable once they are moved away from the first region.
    if (clipRect.getWidth() > 24)
    {
        g.setColour (T::c (T::barText));
        g.setFont (juce::FontOptions (10.0f, juce::Font::bold));
        const auto chevron = clipSelected ? juce::String (juce::CharPointer_UTF8 ("\xe2\x96\xb6 "))
                                          : juce::String (juce::CharPointer_UTF8 ("\xe2\x96\xbe "));
        const auto labelText = clip.label.isNotEmpty() ? clip.label : clip.file.getFileName();
        g.drawText (chevron + labelText, patternHeader.reduced (5, 0), juce::Justification::centredLeft, true);
    }

    // Lock badge: amber "L" chip on the top-right corner.
    if (clip.locked)
    {
        auto lr = patternHeader.removeFromRight (15).withSizeKeepingCentre (13, 11);
        g.setColour (T::c (T::warn).withAlpha (0.92f));
        g.fillRoundedRectangle (lr.toFloat(), 2.0f);
        g.setColour (T::c (T::barText));
        g.setFont (juce::FontOptions (8.5f, juce::Font::bold));
        g.drawText ("L", lr, juce::Justification::centred);
    }
    if (clip.sourceTake >= 0 && clipRect.getWidth() > 48)
    {
        auto tr = patternHeader.removeFromRight (25).withSizeKeepingCentre (23, 11);
        g.setColour (T::c (T::neural).withAlpha (0.94f));
        g.fillRoundedRectangle (tr.toFloat(), 3.0f);
        g.setColour (T::c (T::bgWell2));
        g.setFont (juce::FontOptions (8.0f, juce::Font::bold));
        g.drawText ("T" + juce::String (clip.sourceTake + 1), tr, juce::Justification::centred);
    }
    if (std::abs (clip.gainDb) > 0.05f && clipRect.getWidth() > 66)
    {
        auto gr = patternHeader.removeFromRight (34).withSizeKeepingCentre (32, 11);
        g.setColour (T::c (T::barFace).withAlpha (0.8f));
        g.fillRoundedRectangle (gr.toFloat(), 3.0f);
        g.setColour (T::c (T::barText));
        g.setFont (juce::FontOptions (7.8f, juce::Font::bold));
        g.drawText ((clip.gainDb > 0.0f ? "+" : "") + juce::String (clip.gainDb, 1) + "dB",
                    gr, juce::Justification::centred);
    }

    if (patternBody.getHeight() > 4 && clipThumb != nullptr && clipThumb->getTotalLength() > 0.0)
    {
        g.setColour (clipColour.withAlpha (0.92f));
        if (! loopExtending)
            clipThumb->drawChannels (g, patternBody.reduced (2, 1), clipStart, clipEnd, 0.95f);
        else
        {
            const auto body = patternBody.reduced (2, 1);
            const int xPerf = timeToX (tlStart + (performedEnd - clipStart));
            clipThumb->drawChannels (g, body.withRight (juce::jmax (body.getX() + 1, xPerf)),
                                     clipStart, performedEnd, 0.95f);
            const double P = clip.loopPeriodSeconds;
            const double cycleFrom = clip.loopRecordedEndSeconds - P;
            for (double t = clip.loopRecordedEndSeconds; t < clip.trimEndSeconds - 1.0e-6; t += P)
            {
                const double seg = juce::jmin (P, clip.trimEndSeconds - t);
                const int x0 = timeToX (tlStart + (t - clipStart));
                const int x1 = timeToX (tlStart + (t + seg - clipStart));
                if (x1 <= x0) continue;
                g.setColour (clipColour.withAlpha (0.55f));
                clipThumb->drawChannels (g, body.withX (x0).withRight (x1), cycleFrom, cycleFrom + seg, 0.95f);
                g.setColour (juce::Colour (kTextPrimary).withAlpha (0.45f));
                for (int y = body.getY(); y < body.getBottom(); y += 6)
                    g.drawVerticalLine (x0, (float) y, (float) juce::jmin (body.getBottom(), y + 3));
            }
        }
    }

    if (! clip.active)
    {
        g.setColour (juce::Colour (kPanelDeep).withAlpha (0.72f));
        g.fillRoundedRectangle (clipF, radius);
        g.setColour (juce::Colour (kTextPrimary).withAlpha (0.14f));
        for (int x = clipRect.getX() - clipRect.getHeight(); x < clipRect.getRight(); x += 10)
            g.drawLine ((float) x, (float) clipRect.getBottom(),
                        (float) (x + clipRect.getHeight()), (float) clipRect.getY(), 1.0f);
        g.setColour (juce::Colour (kTextPrimary));
        g.setFont (juce::FontOptions (9.0f, juce::Font::bold));
        g.drawText ("OFF", clipRect.reduced (5, 2), juce::Justification::bottomRight);
    }

    if (fadeIn > 0.0)
    {
        const int fadeInX = timeToX (tlStart + fadeIn);
        juce::Path tri;
        tri.startNewSubPath ((float) clipRect.getX(), (float) clipRect.getY());
        tri.lineTo ((float) fadeInX, (float) clipRect.getY());
        tri.lineTo ((float) clipRect.getX(), (float) clipRect.getBottom());
        tri.closeSubPath();
        g.setColour (juce::Colour (kPanelDeep).withAlpha (0.75f));
        g.fillPath (tri);
        g.setColour (colour.withAlpha (0.95f));
        g.drawLine ((float) clipRect.getX(), (float) clipRect.getBottom(),
                    (float) fadeInX, (float) clipRect.getY(), 1.2f);
    }
    if (fadeOut > 0.0)
    {
        const int fadeOutX = timeToX (tlEnd - fadeOut);
        juce::Path tri;
        tri.startNewSubPath ((float) fadeOutX, (float) clipRect.getY());
        tri.lineTo ((float) clipRect.getRight(), (float) clipRect.getY());
        tri.lineTo ((float) clipRect.getRight(), (float) clipRect.getBottom());
        tri.closeSubPath();
        g.setColour (juce::Colour (kPanelDeep).withAlpha (0.75f));
        g.fillPath (tri);
        g.setColour (colour.withAlpha (0.95f));
        g.drawLine ((float) fadeOutX, (float) clipRect.getY(),
                    (float) clipRect.getRight(), (float) clipRect.getBottom(), 1.2f);
    }

    const float handleW = 2.5f;
    g.setColour (juce::Colour (kTextPrimary).withAlpha (clipSelected ? 0.8f : 0.2f));
    g.fillRect (juce::Rectangle<float> ((float) clipRect.getX(), (float) clipRect.getY(),
                                        handleW, (float) clipRect.getHeight()));
    g.fillRect (juce::Rectangle<float> ((float) clipRect.getRight() - handleW, (float) clipRect.getY(),
                                        handleW, (float) clipRect.getHeight()));

    const float grabSize = 6.0f;
    g.setColour (colour.brighter (0.3f).withAlpha (clipSelected ? 0.95f : 0.6f));
    if (fadeIn <= 0.0)
    {
        juce::Path g0;
        g0.addTriangle ((float) clipRect.getX(),            (float) clipRect.getY(),
                        (float) clipRect.getX() + grabSize, (float) clipRect.getY(),
                        (float) clipRect.getX(),            (float) clipRect.getY() + grabSize);
        g.fillPath (g0);
    }
    if (fadeOut <= 0.0)
    {
        juce::Path g1;
        g1.addTriangle ((float) clipRect.getRight() - grabSize, (float) clipRect.getY(),
                        (float) clipRect.getRight(),            (float) clipRect.getY(),
                        (float) clipRect.getRight(),            (float) clipRect.getY() + grabSize);
        g.fillPath (g1);
    }
    return patternBody;
}

void MainPluginEditor::ArrangementRecorderView::paintRecordingLane (juce::Graphics& g,
                                                                   juce::Rectangle<int> track,
                                                                   juce::Colour colour) const
{
    g.setColour (colour.withAlpha (0.22f));
    const auto rect = track.toFloat().withHeight ((float) track.getHeight() * 0.55f)
                                      .withY ((float) track.getCentreY() - (float) track.getHeight() * 0.275f);
    g.fillRect (rect);
    g.setColour (colour.withAlpha (0.85f));
    g.setFont (juce::FontOptions (10.0f, juce::Font::bold));
    g.drawText (u8 ("capturing\xe2\x80\xa6"), track.reduced (8, 0), juce::Justification::centredLeft);
}

void MainPluginEditor::ArrangementRecorderView::paintEmptyLaneHint (juce::Graphics& g, int lane,
                                                                   juce::Rectangle<int> track) const
{
    const auto& state = trackStates[(size_t) lane];
    juce::String invitation;
    switch (state.type)
    {
        case TrackType::Performance:
        case TrackType::Audio:
            invitation = "Drop audio here or choose + Track"; break;
        case TrackType::Midi:
            invitation = "Double-click to create a MIDI clip"; break;
        case TrackType::LiveInput:
            invitation = state.recordArmed ? "Armed - Record captures this input into the next take"
                                           : "Choose an input, then arm R to record";
            break;
        case TrackType::StemLayer:
            invitation = "Drop a stem or separated audio layer here"; break;
        case TrackType::Group:
            invitation = "Route tracks here from their output selector"; break;
        case TrackType::Return:
            invitation = "Return bus - route sends here"; break;
        case TrackType::MasterReference:
            invitation = "The mix as you played it appears here after a take"; break;
    }
    g.setColour (T::c (T::fgMuted));
    g.setFont (T::ui (11.0f));
    g.drawText (invitation, track.reduced (10, 0), juce::Justification::centredLeft);
}

void MainPluginEditor::ArrangementRecorderView::paintMidiClips (juce::Graphics& g, int lane,
                                                               juce::Rectangle<int> track,
                                                               juce::Colour colour) const
{
    // Each MIDI clip is a mini piano-roll preview.
    for (const auto& mc : midiClips[(size_t) lane])
    {
        double lenBeats = 4.0;
        for (const auto& nn : mc.notes) lenBeats = juce::jmax (lenBeats, nn.startBeats + nn.lengthBeats);
        const double endSec = mc.timelineStartSeconds + lenBeats * timeline.secsPerBeat;
        const int mx0 = timeToXIn (track, mc.timelineStartSeconds);
        const int mx1 = juce::jmax (mx0 + 8, timeToXIn (track, endSec));
        auto mr = juce::Rectangle<int> (mx0, track.getY(), mx1 - mx0, track.getHeight());

        auto mf = mr.toFloat().reduced (0.5f);
        g.setColour (colour.withAlpha (0.20f));
        g.fillRoundedRectangle (mf, 3.0f);
        g.setColour (colour.withAlpha (0.85f));
        g.fillRoundedRectangle (mf.getX(), mf.getY(), mf.getWidth(), 2.0f, 1.0f);

        const double pps = (double) (mx1 - mx0) / juce::jmax (1.0e-6, lenBeats);
        const int lo = 36, rng = 84 - 36;
        for (const auto& nn : mc.notes)
        {
            const int nx0 = mx0 + (int) std::round (nn.startBeats * pps);
            const int nx1 = mx0 + (int) std::round ((nn.startBeats + nn.lengthBeats) * pps);
            const float fy = 1.0f - juce::jlimit (0.0f, 1.0f, (float) (nn.pitch - lo) / (float) rng);
            const int ny  = mr.getY() + 2 + (int) (fy * (float) juce::jmax (1, mr.getHeight() - 4));
            g.setColour (juce::Colour (kTextPrimary).withAlpha (0.8f));
            g.fillRect (nx0, ny, juce::jmax (2, nx1 - nx0), 2);
        }
        g.setColour (T::c (T::barText));
        g.setFont (juce::FontOptions (8.5f, juce::Font::bold));
        g.drawText ("MIDI", mr.withHeight (10).reduced (4, 0), juce::Justification::centredLeft);
    }
}

void MainPluginEditor::ArrangementRecorderView::paintAutomationEditor (juce::Graphics& g, int lane,
                                                                      juce::Rectangle<int> track) const
{
    // Editable automation overlay with draggable breakpoints.
    const auto& a = editAuto[(size_t) lane];
    static const char* targetNames[numAutoTargets] = {
        "Level", "Low", "Mid", "High", "Filter", "Reverb", "Echo"
    };
    // One automation colour (tokens: effects). Low, high and filter used the bass,
    // vocal and drum stem colours, so a filter move read as a drums line.
    static const juce::Colour targetColours[numAutoTargets] = {
        T::c (T::effects), T::c (T::effects), T::c (T::effects), T::c (T::effects),
        T::c (T::effects), T::c (T::effects), T::c (T::effects)
    };
    const int target = juce::jlimit (0, numAutoTargets - 1, a.target);
    const auto& points = a.pointsForTarget (a.target);

    // Dim the lane so the curve reads as the active editing layer.
    g.setColour (T::c (T::bgApp).withAlpha (0.45f));
    g.fillRect (track);

    const auto curveCol = targetColours[target];
    auto pointPos = [&] (const std::pair<double, float>& p) -> juce::Point<float>
    {
        return { (float) timeToXIn (track, p.first),
                 (float) track.getBottom() - juce::jlimit (0.0f, 1.0f, p.second) * (float) track.getHeight() };
    };

    if (! points.empty())
    {
        juce::Path path;
        auto first = pointPos (points.front());
        path.startNewSubPath ((float) track.getX(), first.y);
        path.lineTo (first);
        for (size_t pi = 1; pi < points.size(); ++pi)
            path.lineTo (pointPos (points[pi]));
        path.lineTo ((float) track.getRight(), pointPos (points.back()).y);
        g.setColour (curveCol.withAlpha (0.9f));
        g.strokePath (path, juce::PathStrokeType (1.6f));

        for (const auto& p : points)
        {
            const auto pp = pointPos (p);
            g.setColour (curveCol);
            g.fillEllipse (pp.x - 4.5f, pp.y - 4.5f, 9.0f, 9.0f);
            g.setColour (T::c (T::bgApp));
            g.fillEllipse (pp.x - 2.0f, pp.y - 2.0f, 4.0f, 4.0f);
        }
    }
    else
    {
        g.setColour (curveCol.withAlpha (0.6f));
        g.setFont (juce::FontOptions (10.0f));
        g.drawText ("Click to add a point", track, juce::Justification::centred);
    }

    // Target chip cycles every editable lane processor without opening a
    // modal, keeping automation viable during a live-to-arrange workflow.
    const auto chipR = autoTargetChipRect (track);
    g.setColour (curveCol.withAlpha (0.85f));
    g.fillRoundedRectangle (chipR.toFloat(), 3.0f);
    g.setColour (T::c (T::barText));
    g.setFont (juce::FontOptions (8.5f, juce::Font::bold));
    g.drawText (targetNames[target], chipR, juce::Justification::centred);
}

// ── Detail strip and inspector ──────────────────────────────────────────────────

void MainPluginEditor::ArrangementRecorderView::paintDetailPanel (juce::Graphics& g) const
{
    // Clip detail view: a persistent, glanceable equivalent of a DAW's lower
    // inspector. The context menu remains the editing surface; this panel makes
    // the selected region's timing and fades immediately clear.
    if (detailPanelBounds.isEmpty())
        return;

    g.setColour (T::c (T::bgPanel2));
    g.fillRoundedRectangle (detailPanelBounds.toFloat(), 5.0f);

    auto detail = detailPanelBounds.reduced (10, 7);
    auto identity = detail.removeFromLeft (juce::jmin (260, detail.getWidth() / 3));
    const bool validSelection = juce::isPositiveAndBelow (selectedLane, numEditableLanes)
        && juce::isPositiveAndBelow (selectedClip, (int) clips[(size_t) selectedLane].size());

    if (! validSelection)
    {
        g.setColour (juce::Colour (kTextPrimary));
        g.setFont (juce::FontOptions (11.5f, juce::Font::bold));
        g.drawText ("Block details", identity.removeFromTop (22), juce::Justification::centredLeft);
        g.setColour (juce::Colour (kTextMuted));
        g.setFont (juce::FontOptions (10.0f));
        g.drawText ("Click a block to see its timing, trims and fades.",
                    detail, juce::Justification::centredLeft, true);
        g.setColour (juce::Colour (kAccent).withAlpha (0.75f));
        g.setFont (juce::FontOptions (9.5f, juce::Font::bold));
        g.drawText ("Drag audio onto a track. Double-click an empty place for MIDI.",
                    detail, juce::Justification::centredRight, true);
        return;
    }

    const auto& clip = clips[(size_t) selectedLane][(size_t) selectedClip];
    const auto clipColour = clip.colourArgb != 0 ? juce::Colour (clip.colourArgb)
                                                 : (selectedLane == masterLane ? juce::Colour (kAccent)
                                                                               : deckAccent (selectedLane));
    g.setColour (clipColour);
    g.fillRoundedRectangle (identity.removeFromLeft (5).toFloat(), 2.0f);
    identity.removeFromLeft (9);
    g.setColour (juce::Colour (kTextPrimary));
    g.setFont (juce::FontOptions (12.0f, juce::Font::bold));
    const auto clipName = clip.label.isNotEmpty() ? clip.label : clip.file.getFileNameWithoutExtension();
    g.drawText (clipName.isNotEmpty() ? clipName : "Recorded block",
                identity.removeFromTop (22), juce::Justification::centredLeft, true);
    g.setColour (juce::Colour (kTextMuted));
    g.setFont (juce::FontOptions (9.5f));
    g.drawText ((selectedLane == masterLane ? juce::String ("Mix as played")
                                            : stemdeck::displayChannelName (laneDisplayNames[(size_t) selectedLane]))
                    + ", audio"
                    + (clip.sourceTake >= 0 ? ", from take " + juce::String (clip.sourceTake + 1) : "")
                    + (clip.locked ? ", locked" : ""),
                identity.removeFromTop (18), juce::Justification::centredLeft, true);

    auto field = [&] (const juce::String& label, const juce::String& value)
    {
        auto box = detail.removeFromLeft (juce::jmin (118, juce::jmax (1, detail.getWidth())));
        detail.removeFromLeft (5);
        g.setColour (juce::Colour (kTextFaint));
        g.setFont (juce::FontOptions (8.5f, juce::Font::bold));
        g.drawText (label, box.removeFromTop (16), juce::Justification::centredLeft);
        g.setColour (juce::Colour (kTextPrimary));
        g.setFont (juce::FontOptions (11.0f, juce::Font::bold));
        g.drawText (value, box.removeFromTop (22), juce::Justification::centredLeft, true);
    };
    auto beatPosition = [&] (double seconds)
    {
        const double beat = seconds / timeline.secsPerBeat;
        const int bar = (int) std::floor (beat / 4.0) + 1;
        const int inBar = (int) std::floor (std::fmod (juce::jmax (0.0, beat), 4.0)) + 1;
        const int sixteenth = (int) std::floor (std::fmod (juce::jmax (0.0, beat), 1.0) * 4.0) + 1;
        return juce::String (bar) + "." + juce::String (inBar) + "." + juce::String (sixteenth);
    };
    field ("Starts at", beatPosition (clip.timelineStartSeconds));
    field ("Length", juce::String (clip.lengthSeconds(), 2) + " s");
    field ("Song starts at", juce::String (clip.trimStartSeconds, 2) + " s");
    field ("Fade in and out", juce::String (clip.fadeInSeconds, 2) + " / "
                              + juce::String (clip.fadeOutSeconds, 2) + " s");
}

void MainPluginEditor::ArrangementRecorderView::paintInspector (juce::Graphics& g) const
{
    // Contextual channel inspector. Channel mix changes update playback/export,
    // and the FX page reports captured editable automation instead of dummy knobs.
    if (inspectorBounds.isEmpty())
        return;

    const auto ig = inspectorGeometry();

    auto drawTab = [&] (juce::Rectangle<int> r, const char* label, bool activeTab)
    {
        g.setColour (T::c (activeTab ? T::bgControl : T::bgWell));
        g.fillRoundedRectangle (r.toFloat(), 5.0f);
        if (activeTab)
        {
            g.setColour (juce::Colour (kAccent));
            g.fillRoundedRectangle ((float) r.getX() + 7.0f, (float) r.getBottom() - 2.0f,
                                    (float) r.getWidth() - 14.0f, 2.0f, 1.0f);
        }
        g.setColour ((activeTab ? juce::Colour (kTextPrimary) : juce::Colour (kTextMuted)).withAlpha (0.94f));
        g.setFont (juce::FontOptions (9.5f, juce::Font::bold));
        g.drawText (label, r, juce::Justification::centred);
    };
    drawTab (ig.mixTab, "Mix", ! inspectorShowsFx);
    drawTab (ig.fxTab,  "Effects", inspectorShowsFx);

    if (! juce::isPositiveAndBelow (selectedLane, numEditableLanes))
    {
        auto panel = ig.body;
        g.setColour (juce::Colour (kTextPrimary));
        g.setFont (T::ui (14.0f, true));
        g.drawText ("Select a track", panel.removeFromTop (24), juce::Justification::centredLeft);
        g.setColour (juce::Colour (kTextMuted));
        g.setFont (T::ui (12.0f));
        g.drawFittedText ("Choose a track or clip to edit its mix, automation and captured effects.",
                          panel.removeFromTop (58), juce::Justification::topLeft, 3);
        return;
    }

    const auto channelColour = selectedLane == masterLane ? juce::Colour (kAccent) : deckAccent (selectedLane);
    auto channelHead = ig.channelHead;
    g.setColour (channelColour);
    g.fillRoundedRectangle (channelHead.removeFromLeft (5).toFloat(), 2.0f);
    channelHead.removeFromLeft (9);
    g.setColour (juce::Colour (kTextFaint));
    g.setFont (juce::FontOptions (8.5f, juce::Font::bold));
    g.drawText (selectedLane == masterLane ? "To compare with" : "Selected track",
                channelHead.removeFromTop (16), juce::Justification::centredLeft);
    g.setColour (juce::Colour (kTextPrimary));
    g.setFont (juce::FontOptions (12.0f, juce::Font::bold));
    const auto laneName = selectedLane == masterLane ? juce::String ("Mix as played")
                                                      : sentenceCase (laneDisplayNames[(size_t) selectedLane]);
    g.drawText (laneName, channelHead.removeFromTop (24), juce::Justification::centredLeft, true);

    if (inspectorShowsFx)
        paintInspectorFxPage (g, ig.body, channelColour);
    else
        paintInspectorMixPage (g, ig, channelColour);
}

void MainPluginEditor::ArrangementRecorderView::paintInspectorMixPage (juce::Graphics& g,
                                                                      const InspectorGeometry& ig,
                                                                      juce::Colour channelColour) const
{
    const auto lane = (size_t) selectedLane;
    auto drawButton = [&] (juce::Rectangle<int> r, const char* text, bool on, juce::Colour onColour)
    {
        g.setColour (on ? onColour.withAlpha (0.88f) : T::c (T::bgWell2));
        g.fillRoundedRectangle (r.toFloat(), 4.0f);
        g.setColour (on ? T::c (T::barText) : juce::Colour (kTextMuted));
        g.setFont (juce::FontOptions (9.0f, juce::Font::bold));
        g.drawText (text, r, juce::Justification::centred);
    };
    drawButton (ig.mute, "Mute", laneMuted[lane], juce::Colour (kDanger));
    drawButton (ig.solo, "Solo", laneSoloed[lane], T::c (T::warn));
    drawButton (ig.automation, "Moves", selectedLane < numLanes && editAuto[lane].visible,
                juce::Colour (kAccentViolet));

    g.setColour (juce::Colour (kTextFaint));
    g.setFont (juce::FontOptions (8.5f, juce::Font::bold));
    g.drawText ("Track level", ig.mixTitle, juce::Justification::centred);

    const auto track = ig.gainTrack;
    const auto fader = ig.faderArea;
    g.setColour (T::c (T::bgWell2));
    g.fillRoundedRectangle (track.toFloat(), 3.0f);
    const float gainNorm = stemdeck::gainscale::bipolarDbToNorm (laneGainDb[lane]);
    const float gainY = (float) track.getBottom() - gainNorm * (float) track.getHeight();
    g.setColour (channelColour.withAlpha (0.8f));
    g.fillRoundedRectangle (juce::Rectangle<float> ((float) track.getX(), gainY, (float) track.getWidth(),
                                                     (float) track.getBottom() - gainY), 3.0f);
    g.setColour (juce::Colour (kTextPrimary));
    g.fillRoundedRectangle (juce::Rectangle<float> ((float) track.getCentreX() - 12.0f, gainY - 4.0f, 24.0f, 8.0f), 3.0f);
    g.setColour (juce::Colour (kTextFaint));
    g.setFont (juce::FontOptions (8.0f));
    g.drawText ("300", fader.withHeight (12), juce::Justification::centredRight);
    g.drawText ("100", fader.withHeight (12).withCentre ({ fader.getCentreX(), track.getCentreY() }),
                juce::Justification::centredRight);
    g.drawText ("0", fader.withHeight (12).withBottomY (fader.getBottom()), juce::Justification::centredRight);

    auto readout = ig.readout;
    g.setColour (channelColour.withAlpha (0.12f));
    g.fillRoundedRectangle (readout.toFloat(), 6.0f);
    g.setColour (juce::Colour (kTextFaint));
    g.setFont (juce::FontOptions (8.5f, juce::Font::bold));
    g.drawText ("Level", readout.removeFromTop (20), juce::Justification::centred);
    g.setColour (juce::Colour (kTextPrimary));
    g.setFont (juce::FontOptions (16.0f, juce::Font::bold));
    g.drawText (stemdeck::gainscale::percentTextFromDb (laneGainDb[lane]),
                readout.removeFromTop (34), juce::Justification::centred);
    g.setColour (juce::Colour (kTextMuted));
    g.setFont (juce::FontOptions (9.0f));
    g.drawText ("%", readout.removeFromTop (16), juce::Justification::centred);

    auto panel = ig.body;
    g.setColour (juce::Colour (kHairline));
    g.fillRect (panel.removeFromTop (1));
    panel.removeFromTop (9);
    const bool validClip = juce::isPositiveAndBelow (selectedClip, (int) clips[lane].size());
    g.setColour (juce::Colour (kTextFaint));
    g.setFont (juce::FontOptions (8.5f, juce::Font::bold));
    g.drawText (validClip ? "Selected block" : "Track details", panel.removeFromTop (18),
                juce::Justification::centredLeft);
    if (! validClip)
    {
        g.setColour (juce::Colour (kTextMuted));
        g.setFont (juce::FontOptions (9.0f));
        g.drawFittedText ("Drop audio onto this lane or double-click empty space for MIDI.",
                          panel.removeFromTop (44), juce::Justification::topLeft, 3);
        return;
    }

    const auto& clip = clips[lane][(size_t) selectedClip];
    const auto name = clip.label.isNotEmpty() ? clip.label : clip.file.getFileNameWithoutExtension();
    g.setColour (juce::Colour (kTextPrimary));
    g.setFont (juce::FontOptions (10.5f, juce::Font::bold));
    g.drawText (name.isNotEmpty() ? name : juce::String ("Recorded Clip"),
                panel.removeFromTop (23), juce::Justification::centredLeft, true);
    g.setColour (juce::Colour (kTextMuted));
    g.setFont (juce::FontOptions (9.0f));
    g.drawText ("Position  " + juce::String (clip.timelineStartSeconds, 2) + " s",
                panel.removeFromTop (18), juce::Justification::centredLeft);
    g.drawText ("Length    " + juce::String (clip.lengthSeconds(), 2) + " s",
                panel.removeFromTop (18), juce::Justification::centredLeft);
    g.drawText ("Fades     " + juce::String (clip.fadeInSeconds, 2) + " / "
                    + juce::String (clip.fadeOutSeconds, 2) + " s",
                panel.removeFromTop (18), juce::Justification::centredLeft);
}

void MainPluginEditor::ArrangementRecorderView::paintInspectorFxPage (juce::Graphics& g,
                                                                     juce::Rectangle<int> panel,
                                                                     juce::Colour channelColour) const
{
    g.setColour (juce::Colour (kTextFaint));
    g.setFont (juce::FontOptions (8.5f, juce::Font::bold));
    g.drawText ("Effect moves you played", panel.removeFromTop (20), juce::Justification::centredLeft);
    panel.removeFromTop (5);

    auto effectRow = [&] (const char* name, bool editable)
    {
        auto row = panel.removeFromTop (38);
        g.setColour (T::c (editable ? T::bgControl : T::bgWell));
        g.fillRoundedRectangle (row.toFloat(), 5.0f);
        auto state = row.removeFromRight (62);
        g.setColour (editable ? channelColour : juce::Colour (kTextFaint));
        g.setFont (juce::FontOptions (8.0f, juce::Font::bold));
        g.drawText (editable ? "Can edit" : "Fixed", state, juce::Justification::centred);
        g.setColour (juce::Colour (kTextPrimary).withAlpha (editable ? 0.94f : 0.62f));
        g.setFont (juce::FontOptions (9.5f, juce::Font::bold));
        g.drawText (name, row.reduced (10, 0), juce::Justification::centredLeft);
        panel.removeFromTop (5);
    };

    if (selectedLane < numLanes)
    {
        const auto& dsp = capturedDsp[(size_t) selectedLane];
        effectRow ("Low",          ! dsp.lowDb.empty());
        effectRow ("Mid",          ! dsp.midDb.empty());
        effectRow ("High",         ! dsp.highDb.empty());
        effectRow ("Filter",       ! dsp.filter.empty());
        effectRow ("Reverb",  ! dsp.reverbMix.empty());
        effectRow ("Echo",    ! dsp.echoMix.empty());
    }
    else
    {
        effectRow ("Master level",  ! capturedMaster.gainDb.empty());
        effectRow ("Master filter",  ! capturedMaster.fxX.empty());
        effectRow ("Master space",  ! capturedMaster.fxY.empty());
        effectRow ("Auto master", ! capturedMaster.smartAmount.empty());
        effectRow ("Ceiling",      ! capturedMaster.limiterCeilingDb.empty());
    }

    if (! panel.isEmpty())
    {
        g.setColour (juce::Colour (kTextMuted));
        g.setFont (juce::FontOptions (8.8f));
        g.drawFittedText ("Editable lanes replay performance intent. Printed lanes preserve audio when a processor cannot be reconstructed safely.",
                          panel.reduced (2, 8), juce::Justification::topLeft, 4);
    }
}

// ── Overlays over the whole timeline ────────────────────────────────────────────

void MainPluginEditor::ArrangementRecorderView::paintLauncherSlotStates (juce::Graphics& g) const
{
    // Clip launcher slot state: WaitingToStart = pulsing amber, Running = solid green.
    const bool blink = ((juce::Time::currentTimeMillis() / 220) % 2) == 0;
    for (int i = 0; i < visibleLanes; ++i)
    {
        const auto st = slotStates[(size_t) i];
        const auto lr = laneRects[(size_t) i];
        // A lane paged off-screen has no rectangle. It used to draw its launch
        // arrow at the component's top-left corner regardless.
        if (st == SlotState::Idle || lr.isEmpty()) continue;
        const auto trackR = lr.withTrimmedLeft (trackHeaderWidth).reduced (2, 1);
        const juce::Colour col = (st == SlotState::WaitingToStart)
            ? T::c (T::warn).withAlpha (blink ? 0.95f : 0.35f)
            : T::c (T::signal).withAlpha (0.9f);
        // Flat lane state: a faint wash plus a 2px bar along the lane's left edge.
        g.setColour (col.withAlpha (col.getFloatAlpha() * 0.12f));
        g.fillRect (trackR);
        g.setColour (col);
        g.fillRect (trackR.withWidth (2));
        // Launch-arrow glyph on the left edge of the track area.
        const float cy = (float) lr.getCentreY();
        const float ax = (float) (lr.getX() + trackHeaderWidth + 5);
        juce::Path arrow;
        arrow.addTriangle (ax, cy - 5.0f, ax + 8.0f, cy, ax, cy + 5.0f);
        g.fillPath (arrow);
        g.setFont (juce::FontOptions (8.5f, juce::Font::bold));
        g.drawText (st == SlotState::WaitingToStart ? "Waiting" : "Playing",
                    trackR.withTrimmedLeft (14).withHeight (12).withY (lr.getY() + 2),
                    juce::Justification::centredLeft);
    }
}

void MainPluginEditor::ArrangementRecorderView::paintTimelineOverlays (juce::Graphics& g) const
{
    const auto& L = timeline;

    // Highlight the lane under an in-progress file drag.
    if (fileDragLane >= 0 && fileDragLane < numEditableLanes)
    {
        g.setColour (juce::Colour (kAccent).withAlpha (0.12f));
        g.fillRect (laneTrackRect (laneRects[(size_t) fileDragLane]));
    }

    // Loop region: a shaded band across the lanes plus a bracket on the ruler.
    if (loopEnabled && loopEndSeconds > loopStartSeconds && L.rulerLen > 0.0)
    {
        const int lx0 = juce::jlimit (L.gridLeft, L.gridRight, timeToXIn (L.mapRect, loopStartSeconds));
        const int lx1 = juce::jlimit (L.gridLeft, L.gridRight, timeToXIn (L.mapRect, loopEndSeconds));
        if (lx1 > lx0)
        {
            g.setColour (juce::Colour (kAccent).withAlpha (0.10f));
            g.fillRect (lx0, L.gridTop, lx1 - lx0, L.gridBottom - L.gridTop);
            g.setColour (juce::Colour (kAccent).withAlpha (0.85f));
            g.drawVerticalLine (lx0, (float) L.gridTop, (float) L.gridBottom);
            g.drawVerticalLine (lx1, (float) L.gridTop, (float) L.gridBottom);
            g.fillRect (lx0, rulerBounds.getY(), lx1 - lx0, 3);
        }
    }

    // Playhead: bright while playing, a dim play-start cursor when stopped.
    const double markT = playbackActive ? playbackPositionSeconds : cursorSeconds;
    if (L.rulerLen > 0.0 && markT >= 0.0)
    {
        const int px = timeToXIn (L.mapRect, markT);
        if (px >= L.gridLeft && px <= L.gridRight)
        {
            g.setColour (playbackActive ? T::c (T::recordFill) : juce::Colour (kTextPrimary).withAlpha (0.6f));
            g.fillRect (px - 1, rulerBounds.getY(), playbackActive ? 2 : 1, L.gridBottom - rulerBounds.getY());
            juce::Path head;
            head.addTriangle ((float) px - 6.0f, (float) rulerBounds.getY(),
                              (float) px + 6.0f, (float) rulerBounds.getY(),
                              (float) px,        (float) rulerBounds.getY() + 8.0f);
            g.setColour (juce::Colour (kAccent).withAlpha (playbackActive ? 1.0f : 0.7f));
            g.fillPath (head);
        }
    }
}

void MainPluginEditor::ArrangementRecorderView::paintScrollbar (juce::Graphics& g) const
{
    g.setColour (juce::Colour (kPanelDeep).withAlpha (0.85f));
    g.fillRoundedRectangle (scrollTrackBounds.toFloat(), 3.0f);
    if (! scrollThumbBounds.isEmpty())
    {
        g.setColour (juce::Colour (kAccent).withAlpha (zoom > 1.0001 ? 0.85f : 0.4f));
        g.fillRoundedRectangle (scrollThumbBounds.toFloat(), 3.0f);
    }
}

void MainPluginEditor::ArrangementRecorderView::paintStatusBar (juce::Graphics& g) const
{
    const auto statusArea = timeline.statusArea;
    g.setFont (juce::FontOptions (10.0f));
    const auto displayStatus = dragReadout.isNotEmpty()
                                   ? dragReadout
                                   : (mode == Mode::Recording && recordingPath.isNotEmpty()
                                       ? juce::String ("Writing: ") + recordingPath
                                       : status);
    g.setColour (dragReadout.isNotEmpty() ? juce::Colour (kAccent).withAlpha (0.92f)
                                          : juce::Colour (kTextMuted));
    g.drawText (displayStatus, statusArea, juce::Justification::centredLeft);

    if (! snapEnabled)
        return;

    const char* gridName = snapBeatGrid >= 3.999 ? "1 bar"
                         : snapBeatGrid >= 1.999 ? "1/2"
                         : snapBeatGrid >= 0.999 ? "1/4"
                         : snapBeatGrid >= 0.499 ? "1/8"
                         : snapBeatGrid >= 0.249 ? "1/16" : "1/32";
    g.setFont (juce::FontOptions (10.0f, juce::Font::bold));
    g.setColour (juce::Colour (kAccent).withAlpha (0.8f));
    g.drawText (juce::String ("Snap to ") + gridName + "    "
                    + (followPlayback ? "Following the playhead" : "Not following the playhead") + "    "
                    + juce::String (snapBpm, 1) + " BPM",
                statusArea, juce::Justification::centredRight);
}
