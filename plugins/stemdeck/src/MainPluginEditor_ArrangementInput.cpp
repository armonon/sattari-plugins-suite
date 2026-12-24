// MainPluginEditor::ArrangementRecorderView: hit testing, mouse gestures, automation curves.
// One class across MainPluginEditor_Arrangement*.cpp; see MainPluginEditor_Arrangement.cpp.
#include "MainPluginEditor.h"
#include "ArrangementComping.h"
#include "MainPluginEditorInternal.h"
#include "GainScale.h"
#include "LoopExtension.h"
#include "ChannelNaming.h"
#include "PerformanceLogTypes.h"
#include "PlatformSupport.h"

using namespace sdedit;

MainPluginEditor::ArrangementRecorderView::HitTest
MainPluginEditor::ArrangementRecorderView::hitTestAt (juce::Point<int> p) const
{
    HitTest h;
    if (mode != Mode::Finished)
        return h;
    const double maxLen = computeMaxLengthSeconds();
    if (maxLen <= 0.0)
        return h;

    for (int i = 0; i < numEditableLanes; ++i)
    {
        auto laneRect = laneRects[(size_t) i];
        if (! laneRect.contains (p))
            continue;

        h.lane = i;
        const auto& laneClips = clips[(size_t) i];
        if (laneClips.empty())
        {
            h.handle = Handle::Body;
            return h;
        }

        const int labelWidth = trackHeaderWidth;
        auto track = laneRect.withTrimmedLeft (labelWidth).reduced (4, 3);
        auto timeToX = [&] (double t) -> int { return timeToXIn (track, t); };
        const int edgeBand = 8;
        const int cornerH = juce::jmax (16, juce::jmin (28, track.getHeight() * 2 / 3));

        for (int c = 0; c < (int) laneClips.size(); ++c)
        {
            const auto& clip = laneClips[(size_t) c];
            if (clip.durationSeconds <= 0.0)
            {
                h.clip = c;
                h.handle = Handle::Body;
                return h;
            }
            const int clipX0 = timeToX (clip.timelineStartSeconds);
            const int clipX1 = timeToX (clip.timelineEndSeconds());
            if (p.x < clipX0 - 6 || p.x > clipX1 + 6)
                continue;

            h.clip = c;
            if (std::abs (p.x - clipX0) <= edgeBand)
                h.handle = (p.y - track.getY() <= cornerH) ? Handle::FadeIn : Handle::TrimStart;
            else if (std::abs (p.x - clipX1) <= edgeBand)
                h.handle = (p.y - track.getY() <= cornerH) ? Handle::FadeOut : Handle::TrimEnd;
            else
                h.handle = Handle::Body;
            return h;
        }

        // Inside the lane but not over a clip.
        h.handle = Handle::None;
        return h;
    }
    return h;
}

juce::MouseCursor MainPluginEditor::ArrangementRecorderView::cursorForHandle (Handle h) const
{
    switch (h)
    {
        case Handle::TrimStart:
        case Handle::TrimEnd:
            return juce::MouseCursor::LeftRightResizeCursor;
        case Handle::FadeIn:
        case Handle::FadeOut:
            return juce::MouseCursor::PointingHandCursor;
        case Handle::Body:
            return juce::MouseCursor::PointingHandCursor;
        case Handle::None:
        default:
            return juce::MouseCursor::NormalCursor;
    }
}

void MainPluginEditor::ArrangementRecorderView::mouseMove (const juce::MouseEvent& e)
{
    const auto hit = hitTestAt (e.getPosition());
    setMouseCursor (cursorForHandle (hit.handle));
}

double MainPluginEditor::ArrangementRecorderView::timeAtX (int laneIndex, int x) const
{
    const double maxLen = computeMaxLengthSeconds();
    if (maxLen <= 0.0 || ! juce::isPositiveAndBelow (laneIndex, numEditableLanes))
        return 0.0;
    const int labelWidth = trackHeaderWidth;
    const auto track = laneRects[(size_t) laneIndex].withTrimmedLeft (labelWidth).reduced (4, 3);
    if (track.getWidth() <= 0) return 0.0;
    return juce::jlimit (0.0, maxLen, xToTimeIn (track, x));
}

float MainPluginEditor::ArrangementRecorderView::automationValueAt (int lane, double seconds, int& targetOut) const
{
    targetOut = -1;
    if (! juce::isPositiveAndBelow (lane, numLanes))
        return -1.0f;
    const auto& a = editAuto[(size_t) lane];
    const auto& points = a.pointsForTarget (a.target);
    if (! a.visible || points.empty())
        return -1.0f;

    targetOut = a.target;
    if (seconds <= points.front().first)  return points.front().second;
    if (seconds >= points.back().first)   return points.back().second;
    for (size_t i = 1; i < points.size(); ++i)
    {
        if (seconds <= points[i].first)
        {
            const auto& [t0, v0] = points[i - 1];
            const auto& [t1, v1] = points[i];
            const double span = juce::jmax (1.0e-9, t1 - t0);
            return (float) juce::jmap ((seconds - t0) / span, (double) v0, (double) v1);
        }
    }
    return points.back().second;
}

void MainPluginEditor::ArrangementRecorderView::mouseDown (const juce::MouseEvent& e)
{
    if (moreLanesRect.contains (e.getPosition()) && ! e.mods.isPopupMenu())
    {
        showEmptyLanes = ! showEmptyLanes;     // fold or unfold the empty tracks
        layoutTimeline();
        repaint();
        return;
    }
    const int headerLane = laneAtY (e.getPosition().y);
    if (e.mods.isPopupMenu()
        && juce::isPositiveAndBelow (headerLane, visibleLanes)
        && e.getPosition().x < laneRects[(size_t) headerLane].getX()
                                      + trackHeaderWidth)
    {
        juce::PopupMenu menu;
        menu.addSectionHeader (trackStates[(size_t) headerLane].name);
        menu.addItem (1, "Remove Track", visibleLanes > 1);
        stemdeck::inBlocksLook (menu).showMenuAsync (
            juce::PopupMenu::Options().withTargetComponent (this),
            [safe = juce::Component::SafePointer<ArrangementRecorderView> (this),
             headerLane] (int result)
            {
                if (safe != nullptr && result == 1)
                    safe->removeTrack (headerLane);
            });
        return;
    }

    // Pulsebox-style editing rail. Every action maps to an existing native edit
    // operation, so the rail is a faster entry point rather than parallel state.
    for (int toolIndex = 0; toolIndex < (int) toolRailButtonRects.size(); ++toolIndex)
    {
        if (! toolRailButtonRects[(size_t) toolIndex].contains (e.getPosition()))
            continue;
        if (toolIndex == 0)
        {
            razorMode = false;
            for (int i = 0; i < numLanes; ++i) editAuto[(size_t) i].visible = false;
        }
        else if (toolIndex == 1)
        {
            razorMode = true;
            for (int i = 0; i < numLanes; ++i) editAuto[(size_t) i].visible = false;
        }
        else if (toolIndex == 2)
        {
            razorMode = false;
            if (juce::isPositiveAndBelow (selectedLane, numLanes))
                editAuto[(size_t) selectedLane].visible = ! editAuto[(size_t) selectedLane].visible;
            else
            {
                bool anyVisible = false;
                for (int i = 0; i < visibleLanes; ++i)
                    anyVisible = anyVisible || editAuto[(size_t) i].visible;
                for (int i = 0; i < visibleLanes; ++i)
                    editAuto[(size_t) i].visible = ! anyVisible;
            }
        }
        else if (toolIndex == 3)
        {
            if (juce::isPositiveAndBelow (selectedLane, numEditableLanes)
                && juce::isPositiveAndBelow (selectedClip, (int) clips[(size_t) selectedLane].size()))
                duplicateClip (selectedLane, selectedClip);
        }
        else if (toolIndex == 4)
        {
            if (juce::isPositiveAndBelow (selectedLane, numEditableLanes)
                && juce::isPositiveAndBelow (selectedClip, (int) clips[(size_t) selectedLane].size()))
                setClipLocked (selectedLane, selectedClip,
                               ! clips[(size_t) selectedLane][(size_t) selectedClip].locked);
        }
        repaint();
        return;
    }

    if (inspectorMixTabRect.contains (e.getPosition()))
    {
        inspectorShowsFx = false;
        repaint();
        return;
    }
    if (inspectorFxTabRect.contains (e.getPosition()))
    {
        inspectorShowsFx = true;
        repaint();
        return;
    }
    if (juce::isPositiveAndBelow (selectedLane, numEditableLanes))
    {
        if (inspectorMuteRect.contains (e.getPosition()))
        {
            toggleLaneMute (selectedLane);
            return;
        }
        if (inspectorSoloRect.contains (e.getPosition()))
        {
            toggleLaneSolo (selectedLane);
            return;
        }
        if (inspectorAutomationRect.contains (e.getPosition()) && selectedLane < numLanes)
        {
            editAuto[(size_t) selectedLane].visible = ! editAuto[(size_t) selectedLane].visible;
            repaint();
            return;
        }
        if (inspectorGainTrackRect.expanded (14, 5).contains (e.getPosition()))
        {
            pendingEditSnapshot = captureFullState();
            draggingInspectorGain = true;
            const float norm = juce::jlimit (0.0f, 1.0f,
                (float) (inspectorGainTrackRect.getBottom() - e.getPosition().y)
                    / (float) juce::jmax (1, inspectorGainTrackRect.getHeight()));
            laneGainDb[(size_t) selectedLane] = stemdeck::gainscale::normToBipolarDb (norm);
            if (onLaneMixChanged) onLaneMixChanged();
            repaint();
            return;
        }
    }

    if (scrollThumbBounds.contains (e.getPosition()) || scrollTrackBounds.contains (e.getPosition()))
    {
        draggingScrollBar = true;
        if (! scrollThumbBounds.contains (e.getPosition()))   // clicked the track: center the window on the click
        {
            const double content = timelineContentSeconds();
            const double frac = juce::jlimit (0.0, 1.0,
                (double) (e.getPosition().x - scrollTrackBounds.getX()) / (double) juce::jmax (1, scrollTrackBounds.getWidth()));
            viewStartSeconds = frac * content - visibleSeconds() * 0.5;
            clampView();
        }
        scrollDragAnchorX = e.getPosition().x;
        scrollDragAnchorView = viewStartSeconds;
        repaint();
        return;
    }

    if (rulerBounds.contains (e.getPosition()))   // ruler: click to seek, drag to set a loop region
    {
        const double t = juce::jlimit (0.0, timelineContentSeconds(), xToTimeIn (timelineMapRect, e.getPosition().x));
        cursorSeconds = t;
        if (onSeek) onSeek (t);
        rulerDragActive = true;
        pendingEditSnapshot = captureFullState();
        loopAnchorSeconds = t;
        rulerDownX = e.getPosition().x;
        repaint();
        return;
    }

    for (int i = 0; i < numLanes; ++i)   // track-header controls
    {
        if (muteBtnRects[(size_t) i].contains (e.getPosition())) { toggleLaneMute (i); return; }
        if (soloBtnRects[(size_t) i].contains (e.getPosition())) { toggleLaneSolo (i); return; }
        if (autoBtnRects[(size_t) i].contains (e.getPosition())) { editAuto[(size_t) i].visible = ! editAuto[(size_t) i].visible; repaint(); return; }
        if (armBtnRects[(size_t) i].contains (e.getPosition()))
        {
            setTrackRecordArmed (i, ! trackStates[(size_t) i].recordArmed);
            return;
        }
        if (monitorBtnRects[(size_t) i].contains (e.getPosition()))
        {
            setTrackMonitoring (i, ! trackStates[(size_t) i].monitoring);
            return;
        }
        if (routeBtnRects[(size_t) i].contains (e.getPosition()))
        {
            if (onRouteRequest) onRouteRequest (i);
            return;
        }
        if (editAuto[(size_t) i].visible && autoTargetRects[(size_t) i].contains (e.getPosition()))
        {
            editAuto[(size_t) i].target = (editAuto[(size_t) i].target + 1) % numAutoTargets;
            repaint();
            return;
        }
    }

    for (int i = 0; i < numEditableLanes; ++i)
    {
        if (! gainSliderRects[(size_t) i].contains (e.getPosition()))
            continue;
        pendingEditSnapshot = captureFullState();
        dragGainLane = i;
        const auto r = gainSliderRects[(size_t) i];
        const float n = juce::jlimit (0.0f, 1.0f,
            (float) (e.getPosition().x - r.getX()) / (float) juce::jmax (1, r.getWidth()));
        laneGainDb[(size_t) i] = stemdeck::gainscale::normToBipolarDb (n);
        if (onLaneMixChanged) onLaneMixChanged();
        repaint();
        return;
    }

    // Automation editing takes over a lane while its curve is visible: click adds
    // a point, dragging an existing point moves it, right-click deletes it.
    for (int i = 0; i < numLanes; ++i)
    {
        auto& a = editAuto[(size_t) i];
        if (! a.visible) continue;
        auto& points = a.pointsForTarget (a.target);
        const int labelWidth = trackHeaderWidth;
        const auto track = laneRects[(size_t) i].withTrimmedLeft (labelWidth).reduced (4, 3);
        if (! track.contains (e.getPosition())) continue;

        auto pointPos = [&] (const std::pair<double, float>& p) -> juce::Point<int>
        {
            return { timeToXIn (track, p.first),
                     track.getBottom() - (int) (juce::jlimit (0.0f, 1.0f, p.second) * (float) track.getHeight()) };
        };

        // Hit an existing point?
        for (size_t pi = 0; pi < points.size(); ++pi)
        {
            if (pointPos (points[pi]).getDistanceFrom (e.getPosition()) <= 7)
            {
                if (e.mods.isPopupMenu())
                {
                    commitEdit (captureFullState(), "Delete automation point");   // point delete is undoable
                    points.erase (points.begin() + (long) pi);
                    repaint();
                    return;
                }
                pendingEditSnapshot = captureFullState();   // point move is undoable
                dragAutoLane = i;
                dragAutoPointIdx = (int) pi;
                return;
            }
        }
        if (e.mods.isPopupMenu())
            return;

        // Add a new point where clicked, then drag it.
        pendingEditSnapshot = captureFullState();   // point add is undoable
        const double t = timeAtX (i, e.getPosition().x);
        const float  v = juce::jlimit (0.0f, 1.0f,
                          (float) (track.getBottom() - e.getPosition().y) / (float) juce::jmax (1, track.getHeight()));
        auto insertAt = std::upper_bound (points.begin(), points.end(), std::pair<double, float> (t, v),
                                          [] (const auto& lhs, const auto& rhs) { return lhs.first < rhs.first; });
        dragAutoPointIdx = (int) std::distance (points.begin(), insertAt);
        points.insert (insertAt, { t, v });
        dragAutoLane = i;
        repaint();
        return;
    }

    // MIDI clip blocks: right-click deletes, drag moves (and can change lane).
    if (const auto mref = midiClipAt (e.getPosition()); mref.valid())
    {
        if (e.mods.isPopupMenu())
        {
            commitEdit (captureFullState(), "Delete MIDI clip");   // snapshot before delete (undoable)
            midiClips[(size_t) mref.lane].erase (midiClips[(size_t) mref.lane].begin() + mref.clip);
            repaint();
            return;
        }
        activeMidiDrag      = mref;
        dragOrigLane        = mref.lane;
        dragStartPoint      = e.getPosition();
        dragStartMidiStart  = midiClips[(size_t) mref.lane][(size_t) mref.clip].timelineStartSeconds;
        pendingEditSnapshot = captureFullState();   // snapshot before drag (undoable)
        return;
    }

    const auto hit = hitTestAt (e.getPosition());

    if (e.mods.isPopupMenu())
    {
        if (hit.lane >= 0)
        {
            if (selectedLane != hit.lane || selectedClip != hit.clip)
            {
                selectedLane = hit.lane;
                selectedClip = hit.clip;
                repaint();
            }
            const int lane = hit.lane;
            const int clipIdx = hit.clip;
            lastContextPos = e.getPosition();
            const bool overClip = clipIdx >= 0 && clipIdx < (int) clips[(size_t) lane].size();
            const bool hasClip = overClip && clips[(size_t) lane][(size_t) clipIdx].durationSeconds > 0.0;
            const juce::File sourceFile = overClip ? clips[(size_t) lane][(size_t) clipIdx].file : juce::File();

            const std::array<juce::uint32, 8> clipPalette {
                0xffe2564f, 0xffe08a3a, 0xffd9c84a, 0xff5fae6e,
                0xff4fb6c9, 0xff5b8def, 0xff9a6bff, 0xffd86bb0 };
            const juce::String currentClipName = overClip
                ? (clips[(size_t) lane][(size_t) clipIdx].label.isNotEmpty()
                       ? clips[(size_t) lane][(size_t) clipIdx].label
                       : sourceFile.getFileNameWithoutExtension())
                : juce::String();

            juce::PopupMenu menu;
            menu.addSectionHeader (lane == masterLane
                                      ? juce::String ("Master lane")
                                      : stemdeck::channelLetterLabel (lane));
            menu.addItem (6, "Split clip here", hasClip);
            menu.addItem (8, "Duplicate clip", overClip);
            menu.addItem (14, overClip && clips[(size_t) lane][(size_t) clipIdx].active
                                  ? "Deactivate clip" : "Activate clip", overClip);
            menu.addItem (9, u8 ("Rename clip\xe2\x80\xa6"), overClip);
            menu.addItem (7, "Delete this clip", overClip && clips[(size_t) lane].size() > 1);
            if (overClip && onGetCompTakeNames && onCompFromTakeRequest)
            {
                juce::PopupMenu compMenu;
                const auto takes = onGetCompTakeNames();
                for (int take = 0; take < takes.size(); ++take)
                    compMenu.addItem (3000 + take, takes[take]);
                menu.addSubMenu ("Comp this region from take", compMenu,
                                 ! takes.isEmpty());
            }
            {
                juce::PopupMenu colourMenu;
                colourMenu.addItem (128, "Default (lane colour)");
                static const char* const names[] = { "Red", "Orange", "Yellow", "Green", "Cyan", "Blue", "Purple", "Pink" };
                for (int i = 0; i < 8; ++i)
                    colourMenu.addItem (120 + i, names[i]);
                menu.addSubMenu ("Clip colour", colourMenu, overClip);
            }
            menu.addSeparator();
            menu.addItem (1, "Reset edits on this lane", ! clips[(size_t) lane].empty());
            menu.addItem (2, "Reveal source in " + juce::String (stemdeck::platform::fileManagerName), sourceFile.existsAsFile());
            if (lane != masterLane)
            {
                menu.addItem (3, "Clear this channel", onClearDeckRequest != nullptr);
                menu.addSeparator();
                juce::PopupMenu copyTo;
                for (int i = 0; i < numLanes; ++i)
                {
                    if (i == lane) continue;
                    copyTo.addItem (100 + i, stemdeck::channelLetterLabel (i));
                }
                menu.addSubMenu (u8 ("Copy lane to\xe2\x80\xa6"), copyTo);
            }
            if (overClip)
            {
                const bool isLocked = clips[(size_t) lane][(size_t) clipIdx].locked;
                menu.addSeparator();
                juce::PopupMenu gainMenu;
                gainMenu.addItem (140, "-12 dB");
                gainMenu.addItem (141, "-6 dB");
                gainMenu.addItem (142, "0 dB");
                gainMenu.addItem (143, "+3 dB");
                gainMenu.addItem (144, "+6 dB");
                menu.addSubMenu ("Clip gain", gainMenu);
                menu.addItem (12, isLocked ? "Unlock clip" : "Lock clip");
                menu.addItem (13, u8 ("Follow action\xe2\x80\xa6"));
            }
            if (lane != masterLane)
            {
                menu.addSeparator();
                menu.addItem (10, "Launch at next beat", hasClip);
                menu.addItem (11, "Stop this channel and its launcher", slotStates[(size_t) lane] != SlotState::Idle);
            }
            menu.addSeparator();
            const auto stepName = [this] (bool redoing) { return undoStepName ? undoStepName (redoing) : juce::String(); };
            menu.addItem (4, stepName (false).isEmpty() ? juce::String ("Undo") : "Undo: " + stepName (false), undoStepName ? stepName (false).isNotEmpty() : canUndo());
            menu.addItem (5, stepName (true).isEmpty() ? juce::String ("Redo") : "Redo: " + stepName (true), undoStepName ? stepName (true).isNotEmpty() : canRedo());

            const juce::Component::SafePointer<ArrangementRecorderView> safeThis (this);
            const double splitTime = timeAtX (lane, e.getPosition().x);
            stemdeck::inBlocksLook (menu).showMenuAsync (juce::PopupMenu::Options(),
                [safeThis, lane, clipIdx, splitTime, sourceFile, clipPalette, currentClipName] (int choice)
                {
                    if (safeThis == nullptr) return;
                    auto& self = *safeThis;
                    switch (choice)
                    {
                        case 6: self.splitClipAt (lane, clipIdx, splitTime); break;
                        case 7: self.deleteClip (lane, clipIdx); break;
                        case 8: self.duplicateClip (lane, clipIdx); break;
                        case 14:
                            if (juce::isPositiveAndBelow (clipIdx, (int) self.clips[(size_t) lane].size()))
                                self.setClipActive (lane, clipIdx, ! self.clips[(size_t) lane][(size_t) clipIdx].active);
                            break;
                        case 9:
                        {
                            auto* w = new juce::AlertWindow ("Rename clip", "Display name:",
                                                             juce::MessageBoxIconType::NoIcon);
                            w->addTextEditor ("name", currentClipName);
                            w->addButton ("OK",     1, juce::KeyPress (juce::KeyPress::returnKey));
                            w->addButton ("Cancel", 0, juce::KeyPress (juce::KeyPress::escapeKey));
                            w->enterModalState (true, juce::ModalCallbackFunction::create (
                                [safeThis, lane, clipIdx, w] (int r)
                                {
                                    if (r == 1 && safeThis != nullptr)
                                        safeThis->setClipLabel (lane, clipIdx, w->getTextEditorContents ("name").trim());
                                    delete w;
                                }), false);
                            break;
                        }
                        case 1: self.resetClipEdits (lane); break;
                        case 2: if (sourceFile.existsAsFile()) sourceFile.revealToUser(); break;
                        case 3: if (self.onClearDeckRequest) self.onClearDeckRequest (lane); break;
                        case 4: if (self.onUndoRequest) self.onUndoRequest (false); else self.undo(); break;
                        case 5: if (self.onUndoRequest) self.onUndoRequest (true); else self.redo(); break;
                        case 10: self.triggerSlot (lane, clipIdx); break;
                        case 11:
                            // Stop = reset the launcher AND actually stop the deck.
                            self.setSlotState (lane, SlotState::Idle);
                            if (self.onStopDeckRequest) self.onStopDeckRequest (lane);
                            break;
                        case 12:
                            if (juce::isPositiveAndBelow (clipIdx, (int) self.clips[(size_t) lane].size()))
                                self.setClipLocked (lane, clipIdx, ! self.clips[(size_t) lane][(size_t) clipIdx].locked);
                            break;
                        case 13:
                            if (self.onFollowActionRequest)
                                self.onFollowActionRequest (lane, clipIdx);
                            break;
                        default:
                            if      (choice == 128)                       self.setClipColour (lane, clipIdx, 0);
                            else if (choice >= 140 && choice <= 144)
                            {
                                static constexpr float gains[] = { -12.0f, -6.0f, 0.0f, 3.0f, 6.0f };
                                self.setClipGainDb (lane, clipIdx, gains[choice - 140]);
                            }
                            else if (choice >= 120 && choice < 128)       self.setClipColour (lane, clipIdx, clipPalette[(size_t) (choice - 120)]);
                            else if (choice >= 100 && choice < 100 + numLanes) self.copyClip (lane, choice - 100);
                            else if (choice >= 3000 && self.onCompFromTakeRequest)
                                self.onCompFromTakeRequest (lane, clipIdx,
                                                            choice - 3000);
                            break;
                    }
                });
        }
        activeDrag = {};
        return;
    }

    // Razor mode: a plain click splits the clip under the cursor.
    if (razorMode && hit.lane >= 0 && hit.clip >= 0)
    {
        splitClipAt (hit.lane, hit.clip, timeAtX (hit.lane, e.getPosition().x));
        activeDrag = {};
        return;
    }

    // Locked clip: allow selection but block all drag operations. Clicking the
    // amber "L" badge itself (top-right of the clip) unlocks — the badge is a
    // real control, not just an indicator.
    if (hit.clip >= 0
        && juce::isPositiveAndBelow (hit.clip, (int) clips[(size_t) hit.lane].size())
        && clips[(size_t) hit.lane][(size_t) hit.clip].locked)
    {
        const auto& clip = clips[(size_t) hit.lane][(size_t) hit.clip];
        const auto track = laneRects[(size_t) hit.lane].withTrimmedLeft (trackHeaderWidth).reduced (4, 3);
        const int clipX1 = timeToXIn (track, clip.timelineEndSeconds());
        const juce::Rectangle<int> badgeZone (clipX1 - 20, track.getY(), 20, 16);
        if (badgeZone.contains (e.getPosition()))
        {
            setClipLocked (hit.lane, hit.clip, false);
            return;
        }
        if (selectedLane != hit.lane || selectedClip != hit.clip)
        {
            selectedLane = hit.lane;
            selectedClip = hit.clip;
            repaint();
        }
        return;
    }

    activeDrag = hit;
    if (activeDrag.lane < 0)
    {
        if (selectedLane != -1 || selectedClip != -1) { selectedLane = -1; selectedClip = -1; repaint(); }
        return;
    }
    if (selectedLane != activeDrag.lane || selectedClip != activeDrag.clip)
    {
        selectedLane = activeDrag.lane;
        selectedClip = activeDrag.clip;
        repaint();
    }

    if (activeDrag.clip < 0 || activeDrag.clip >= (int) clips[(size_t) activeDrag.lane].size())
    {
        pendingEditSnapshot = {};
        return;
    }
    const auto& clip = clips[(size_t) activeDrag.lane][(size_t) activeDrag.clip];
    switch (activeDrag.handle)
    {
        case Handle::TrimStart: dragStartValue = clip.trimStartSeconds;     break;
        case Handle::TrimEnd:   dragStartValue = clip.trimEndSeconds;       break;
        case Handle::FadeIn:    dragStartValue = clip.fadeInSeconds;        break;
        case Handle::FadeOut:   dragStartValue = clip.fadeOutSeconds;       break;
        case Handle::Body:      dragStartValue = clip.timelineStartSeconds; break;
        case Handle::None:      dragStartValue = 0.0;                       break;
    }
    dragStartPoint = e.getPosition();
    // Every clip-targeted handle snapshots for undo. Body drags can cross lanes, so
    // they snapshot the whole arrangement; other handles snapshot just their lane.
    dragOrigLane = activeDrag.lane;
    pendingEditSnapshot = (activeDrag.handle == Handle::Body) ? captureFullState()
                                                             : captureLaneState (activeDrag.lane);
}

void MainPluginEditor::ArrangementRecorderView::mouseDrag (const juce::MouseEvent& e)
{
    if (draggingInspectorGain && juce::isPositiveAndBelow (selectedLane, numEditableLanes))
    {
        const float norm = juce::jlimit (0.0f, 1.0f,
            (float) (inspectorGainTrackRect.getBottom() - e.getPosition().y)
                / (float) juce::jmax (1, inspectorGainTrackRect.getHeight()));
        laneGainDb[(size_t) selectedLane] = stemdeck::gainscale::normToBipolarDb (norm);
        dragReadout = (selectedLane == masterLane ? juce::String ("Master")
                                                  : stemdeck::displayChannelName (laneDisplayNames[(size_t) selectedLane]))
                    + " gain: " + stemdeck::gainscale::percentTextFromDb (
                                        laneGainDb[(size_t) selectedLane]) + "%";
        if (onLaneMixChanged) onLaneMixChanged();
        repaint();
        return;
    }

    if (dragGainLane >= 0 && juce::isPositiveAndBelow (dragGainLane, numEditableLanes))
    {
        const auto r = gainSliderRects[(size_t) dragGainLane];
        const float n = juce::jlimit (0.0f, 1.0f,
            (float) (e.getPosition().x - r.getX()) / (float) juce::jmax (1, r.getWidth()));
        laneGainDb[(size_t) dragGainLane] = stemdeck::gainscale::normToBipolarDb (n);
        dragReadout = (dragGainLane == masterLane ? juce::String ("Master")
                                                   : stemdeck::displayChannelName (laneDisplayNames[(size_t) dragGainLane]))
                    + " gain: " + stemdeck::gainscale::percentTextFromDb (
                                        laneGainDb[(size_t) dragGainLane]) + "%";
        if (onLaneMixChanged) onLaneMixChanged();
        repaint();
        return;
    }

    // Automation point drag: clamp between neighbouring points so order holds.
    if (dragAutoLane >= 0 && juce::isPositiveAndBelow (dragAutoLane, numLanes))
    {
        auto& a = editAuto[(size_t) dragAutoLane];
        auto& points = a.pointsForTarget (a.target);
        if (juce::isPositiveAndBelow (dragAutoPointIdx, (int) points.size()))
        {
            const int labelWidth = trackHeaderWidth;
            const auto track = laneRects[(size_t) dragAutoLane].withTrimmedLeft (labelWidth).reduced (4, 3);
            double t = timeAtX (dragAutoLane, e.getPosition().x);
            const double lo = dragAutoPointIdx > 0 ? points[(size_t) (dragAutoPointIdx - 1)].first + 0.01 : 0.0;
            const double hi = dragAutoPointIdx + 1 < (int) points.size()
                            ? points[(size_t) (dragAutoPointIdx + 1)].first - 0.01
                            : computeMaxLengthSeconds() + 60.0;
            t = juce::jlimit (lo, juce::jmax (lo, hi), t);
            const float v = juce::jlimit (0.0f, 1.0f,
                             (float) (track.getBottom() - e.getPosition().y) / (float) juce::jmax (1, track.getHeight()));
            points[(size_t) dragAutoPointIdx] = { t, v };
            repaint();
        }
        return;
    }

    if (activeMidiDrag.valid())
    {
        // Keep MIDI movement locked to the same track geometry used by paint/hit-test.
        const int trackW = juce::jmax (1, laneRects[(size_t) activeMidiDrag.lane].getWidth() - trackHeaderWidth - 8);
        const double secondsPerPixel = visibleSeconds() / (double) trackW;
        const double newStart = juce::jmax (0.0, snapTime (dragStartMidiStart
                                              + (double) (e.getPosition().x - dragStartPoint.x) * secondsPerPixel));
        int targetLane = laneAtY (e.getPosition().y);
        if (! juce::isPositiveAndBelow (targetLane, numEditableLanes)) targetLane = activeMidiDrag.lane;
        if (targetLane != activeMidiDrag.lane)   // move the clip to another lane
        {
            auto mc = midiClips[(size_t) activeMidiDrag.lane][(size_t) activeMidiDrag.clip];
            midiClips[(size_t) activeMidiDrag.lane].erase (midiClips[(size_t) activeMidiDrag.lane].begin() + activeMidiDrag.clip);
            midiClips[(size_t) targetLane].push_back (mc);
            activeMidiDrag.lane = targetLane;
            activeMidiDrag.clip = (int) midiClips[(size_t) targetLane].size() - 1;
        }
        midiClips[(size_t) activeMidiDrag.lane][(size_t) activeMidiDrag.clip].timelineStartSeconds = newStart;
        dragReadout = "MIDI clip: " + juce::String (newStart, 2) + " s";
        repaint();
        return;
    }

    if (rulerDragActive)
    {
        if (std::abs (e.getPosition().x - rulerDownX) > 4)   // a real drag → define a loop region
        {
            const double t = juce::jlimit (0.0, timelineContentSeconds(), xToTimeIn (timelineMapRect, e.getPosition().x));
            loopStartSeconds = juce::jmin (loopAnchorSeconds, t);
            loopEndSeconds   = juce::jmax (loopAnchorSeconds, t);
            loopEnabled = loopEndSeconds - loopStartSeconds > 1.0e-4;
            if (onLoopChanged) onLoopChanged (loopStartSeconds, loopEndSeconds, loopEnabled);
            repaint();
        }
        return;
    }

    if (draggingScrollBar)
    {
        const double content = timelineContentSeconds();
        const double perPixel = scrollTrackBounds.getWidth() > 0 ? content / (double) scrollTrackBounds.getWidth() : 0.0;
        viewStartSeconds = scrollDragAnchorView + (double) (e.getPosition().x - scrollDragAnchorX) * perPixel;
        clampView();
        repaint();
        return;
    }

    if (activeDrag.lane < 0 || activeDrag.handle == Handle::None)
        return;
    const double maxLen = computeMaxLengthSeconds();
    if (maxLen <= 0.0)
        return;
    int laneIdx = activeDrag.lane;
    if (activeDrag.clip < 0 || activeDrag.clip >= (int) clips[(size_t) laneIdx].size())
        return;

    // Body drag can move the clip to another lane (follow the cursor's y).
    if (activeDrag.handle == Handle::Body)
    {
        const int targetLane = laneAtY (e.getPosition().y);
        if (targetLane >= 0 && targetLane < numEditableLanes && targetLane != laneIdx)
        {
            LaneClip moved = clips[(size_t) laneIdx][(size_t) activeDrag.clip];
            clips[(size_t) laneIdx].erase (clips[(size_t) laneIdx].begin() + activeDrag.clip);
            clips[(size_t) targetLane].push_back (moved);

            // Give the moved clip its own thumbnail so its waveform follows it across lanes.
            const auto key = moved.file.getFullPathName();
            if (moved.file.existsAsFile() && formatManager != nullptr && thumbnailCache != nullptr
                && clipThumbs.find (key) == clipThumbs.end())
            {
                auto t = std::make_unique<juce::AudioThumbnail> (512, *formatManager, *thumbnailCache);
                t->addChangeListener (this);
                t->setSource (new juce::FileInputSource (moved.file));
                clipThumbs[key] = std::move (t);
            }

            laneIdx          = targetLane;
            activeDrag.lane  = targetLane;
            activeDrag.clip  = (int) clips[(size_t) targetLane].size() - 1;
            selectedLane     = targetLane;
            selectedClip     = activeDrag.clip;
        }
    }

    const auto laneRect = laneRects[(size_t) laneIdx];
    const int labelWidth = trackHeaderWidth;
    const int trackWidth = juce::jmax (1, laneRect.getWidth() - labelWidth - 8);
    const double secondsPerPixel = visibleSeconds() / (double) trackWidth;
    const double delta = (double) (e.getPosition().x - dragStartPoint.x) * secondsPerPixel;

    auto& clip = clips[(size_t) laneIdx][(size_t) activeDrag.clip];
    const double total = clip.durationSeconds;
    const double minClipWidth = 0.05;
    double readoutValue = 0.0;
    juce::String readoutLabel;
    switch (activeDrag.handle)
    {
        case Handle::TrimStart:
        {
            const double oldStart = clip.trimStartSeconds;
            clip.trimStartSeconds = juce::jlimit (0.0, juce::jmax (0.0, clip.trimEndSeconds - minClipWidth), snapTime (dragStartValue + delta));
            // Keep the clip's right edge fixed on the timeline as the in-point moves.
            clip.timelineStartSeconds = juce::jmax (0.0, clip.timelineStartSeconds + (clip.trimStartSeconds - oldStart));
            if (clip.fadeInSeconds > clip.trimEndSeconds - clip.trimStartSeconds)
                clip.fadeInSeconds = juce::jmax (0.0, clip.trimEndSeconds - clip.trimStartSeconds);
            readoutValue = clip.trimStartSeconds;
            readoutLabel = "Start";
            break;
        }
        case Handle::TrimEnd:
        {
            // A loop region may run past the performed audio (and past the end
            // of the print): the extension is written on release.
            const double limit = clip.canLoopExtend()
                ? juce::jmax (total, clip.loopRecordedEndSeconds + 256.0 * clip.loopPeriodSeconds) : total;
            clip.trimEndSeconds = juce::jlimit (clip.trimStartSeconds + minClipWidth, limit, snapTime (dragStartValue + delta));
        }
            if (clip.fadeOutSeconds > clip.trimEndSeconds - clip.trimStartSeconds - clip.fadeInSeconds)
                clip.fadeOutSeconds = juce::jmax (0.0, clip.trimEndSeconds - clip.trimStartSeconds - clip.fadeInSeconds);
            readoutValue = clip.trimEndSeconds;
            readoutLabel = "End";
            break;
        case Handle::FadeIn:
            clip.fadeInSeconds = juce::jlimit (0.0, juce::jmax (0.0, clip.trimEndSeconds - clip.trimStartSeconds - clip.fadeOutSeconds), snapTime (dragStartValue + delta));
            readoutValue = clip.fadeInSeconds;
            readoutLabel = "Fade In";
            break;
        case Handle::FadeOut:
            clip.fadeOutSeconds = juce::jlimit (0.0, juce::jmax (0.0, clip.trimEndSeconds - clip.trimStartSeconds - clip.fadeInSeconds), snapTime (dragStartValue - delta));
            readoutValue = clip.fadeOutSeconds;
            readoutLabel = "Fade Out";
            break;
        case Handle::Body:
            clip.timelineStartSeconds = juce::jmax (0.0, snapTime (dragStartValue + delta));
            readoutValue = clip.timelineStartSeconds;
            readoutLabel = "Move";
            break;
        case Handle::None: break;
    }
    const double beats = snapBpm > 0.0 ? readoutValue * snapBpm / 60.0 : 0.0;
    dragReadout = readoutLabel + ": " + juce::String (readoutValue, 3) + " s  (" + juce::String (beats, 2) + " beats)";
    repaint();
}

void MainPluginEditor::ArrangementRecorderView::mouseUp (const juce::MouseEvent& e)
{
    if (draggingInspectorGain)
    {
        if (pendingEditSnapshot.full
            && juce::isPositiveAndBelow (selectedLane, numEditableLanes)
            && std::abs (pendingEditSnapshot.allGainDb[(size_t) selectedLane]
                         - laneGainDb[(size_t) selectedLane]) > 1.0e-6f)
            commitEdit (std::move (pendingEditSnapshot), "Row level");
        pendingEditSnapshot = {};
        draggingInspectorGain = false;
        dragReadout.clear();
        repaint();
        return;
    }

    if (dragGainLane >= 0)
    {
        if (pendingEditSnapshot.full
            && juce::isPositiveAndBelow (dragGainLane, numEditableLanes)
            && std::abs (pendingEditSnapshot.allGainDb[(size_t) dragGainLane]
                         - laneGainDb[(size_t) dragGainLane]) > 1.0e-6f)
            commitEdit (std::move (pendingEditSnapshot), "Row level");
        pendingEditSnapshot = {};
        dragGainLane = -1;
        dragReadout.clear();
        repaint();
        return;
    }

    if (dragAutoLane >= 0)
    {
        // Automation edit finished — push the pre-edit snapshot so it is undoable
        // like every other timeline edit.
        if (pendingEditSnapshot.full)
            commitEdit (std::move (pendingEditSnapshot), "Automation");
        pendingEditSnapshot = {};
        dragAutoLane = -1;
        dragAutoPointIdx = -1;
        repaint();
        return;
    }

    if (activeMidiDrag.valid())
    {
        bool changed = (activeMidiDrag.lane != dragOrigLane);
        if (! changed && juce::isPositiveAndBelow (activeMidiDrag.clip, (int) midiClips[(size_t) activeMidiDrag.lane].size()))
            changed = std::abs (midiClips[(size_t) activeMidiDrag.lane][(size_t) activeMidiDrag.clip].timelineStartSeconds
                                - dragStartMidiStart) > 1.0e-9;
        if (changed && pendingEditSnapshot.full)
            commitEdit (std::move (pendingEditSnapshot), "Move MIDI clip");
        pendingEditSnapshot = {};
        activeMidiDrag = {};
        dragOrigLane = -1;
        dragReadout.clear();
        repaint();
        return;
    }
    if (rulerDragActive)
    {
        if (pendingEditSnapshot.full
            && (pendingEditSnapshot.savedLoopEnabled != loopEnabled
                || std::abs (pendingEditSnapshot.savedLoopStart - loopStartSeconds) > 1.0e-9
                || std::abs (pendingEditSnapshot.savedLoopEnd - loopEndSeconds) > 1.0e-9))
            commitEdit (std::move (pendingEditSnapshot), "Loop region");
        pendingEditSnapshot = {};
        rulerDragActive = false;
        return;
    }
    if (draggingScrollBar) { draggingScrollBar = false; repaint(); return; }

    if (pendingEditSnapshot.full)   // Body drag (possibly cross-lane)
    {
        bool changed = (activeDrag.lane != dragOrigLane);
        if (! changed && activeDrag.lane >= 0 && activeDrag.clip >= 0
            && activeDrag.clip < (int) clips[(size_t) activeDrag.lane].size())
            changed = std::abs (clips[(size_t) activeDrag.lane][(size_t) activeDrag.clip].timelineStartSeconds
                                - dragStartValue) > 1.0e-9;
        if (changed)
            commitEdit (std::move (pendingEditSnapshot), "Move clip");
    }
    else if (pendingEditSnapshot.lane >= 0 && activeDrag.clip >= 0)
    {
        const auto& beforeVec = pendingEditSnapshot.state;
        const auto& afterVec  = clips[(size_t) pendingEditSnapshot.lane];
        bool changed = false;
        if (activeDrag.clip < (int) beforeVec.size() && activeDrag.clip < (int) afterVec.size())
        {
            const auto& before = beforeVec[(size_t) activeDrag.clip];
            const auto& after  = afterVec[(size_t) activeDrag.clip];
            constexpr double editEpsilon = 1.0e-9;
            changed = std::abs (before.trimStartSeconds - after.trimStartSeconds) > editEpsilon
                   || std::abs (before.trimEndSeconds - after.trimEndSeconds) > editEpsilon
                   || std::abs (before.timelineStartSeconds - after.timelineStartSeconds) > editEpsilon
                   || std::abs (before.fadeInSeconds - after.fadeInSeconds) > editEpsilon
                   || std::abs (before.fadeOutSeconds - after.fadeOutSeconds) > editEpsilon;
        }
        if (changed)
        {
            const int lane = pendingEditSnapshot.lane;
            commitEdit (std::move (pendingEditSnapshot), "Trim clip");
            if (activeDrag.handle == Handle::TrimEnd)
            {
                const auto& c = clips[(size_t) lane][(size_t) activeDrag.clip];
                if (c.canLoopExtend() && c.trimEndSeconds > c.loopRecordedEndSeconds + 1.0e-6
                    && ! materializeLoopExtension (lane, activeDrag.clip))
                {
                    // Could not write the repeats: never leave a region pointing
                    // past its audio. Pull it back to what was performed.
                    auto& back = clips[(size_t) lane][(size_t) activeDrag.clip];
                    back.trimEndSeconds = juce::jmin (back.trimEndSeconds, juce::jmin (back.durationSeconds, back.loopRecordedEndSeconds));
                    status = "Could not extend the loop region (file write failed).";
                }
            }
        }
    }
    pendingEditSnapshot = {};
    dragOrigLane = -1;
    activeDrag = {};
    dragReadout.clear();
    setMouseCursor (cursorForHandle (hitTestAt (e.getPosition()).handle));
    repaint();
}

void MainPluginEditor::ArrangementRecorderView::drawCurve (juce::Graphics& g, juce::Rectangle<int> bounds,
                                                            const AutomationCurve& curve, double timeScale) const
{
    if (curve.points.empty() || timeScale <= 0.0 || bounds.getWidth() <= 4)
        return;

    const float range = juce::jmax (1.0e-6f, curve.maxValue - curve.minValue);
    auto valueToY = [&] (float v) -> float
    {
        const float norm = juce::jlimit (0.0f, 1.0f, (v - curve.minValue) / range);
        return (float) bounds.getBottom() - norm * (float) bounds.getHeight();
    };
    auto timeToX = [&] (double t) -> float
    {
        const float fr = (float) juce::jlimit (0.0, 1.0, t / timeScale);
        return (float) bounds.getX() + fr * (float) bounds.getWidth();
    };

    juce::Path path;
    float prevX = timeToX (curve.points.front().first);
    float prevY = valueToY (curve.points.front().second);
    path.startNewSubPath (prevX, prevY);
    for (size_t i = 1; i < curve.points.size(); ++i)
    {
        const float x = timeToX (curve.points[i].first);
        const float y = valueToY (curve.points[i].second);
        path.lineTo (x, prevY);
        path.lineTo (x, y);
        prevX = x;
        prevY = y;
    }
    path.lineTo ((float) bounds.getRight(), prevY);

    g.setColour (curve.colour.withAlpha (0.85f));
    g.strokePath (path, juce::PathStrokeType (1.3f));
}
