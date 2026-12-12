// MainPluginEditor::ArrangementRecorderView: audio import, overlap resolution, snap, undo/redo, clip launcher, clip operations.
// One class across MainPluginEditor_Arrangement*.cpp; see MainPluginEditor_Arrangement.cpp.
#include "MainPluginEditor.h"
#include "ArrangementComping.h"
#include "MainPluginEditorInternal.h"
#include "GainScale.h"
#include "LoopExtension.h"
#include "ChannelNaming.h"
#include "PerformanceLogTypes.h"

using namespace sdedit;

// ── Free audio import (drag a file onto a lane) ────────────────────────────────
bool MainPluginEditor::ArrangementRecorderView::isInterestedInFileDrag (const juce::StringArray& files)
{
    for (const auto& f : files)
        if (juce::File (f).hasFileExtension ("wav;aif;aiff;mp3;flac;m4a;ogg"))
            return true;
    return false;
}

void MainPluginEditor::ArrangementRecorderView::fileDragEnter (const juce::StringArray&, int, int y)
{
    fileDragLane = laneAtY (y);
    repaint();
}

void MainPluginEditor::ArrangementRecorderView::fileDragMove (const juce::StringArray&, int, int y)
{
    const int lane = laneAtY (y);
    if (lane != fileDragLane) { fileDragLane = lane; repaint(); }
}

void MainPluginEditor::ArrangementRecorderView::fileDragExit (const juce::StringArray&)
{
    fileDragLane = -1;
    repaint();
}

void MainPluginEditor::ArrangementRecorderView::filesDropped (const juce::StringArray& files, int x, int y)
{
    fileDragLane = -1;
    if (formatManager == nullptr || thumbnailCache == nullptr) { repaint(); return; }

    int lane = laneAtY (y);
    if (lane < 0) lane = 0;

    const double dropTime = juce::jmax (
        0.0, snapTime (xToTimeIn (timelineMapRect, x)));
    importAudioFiles (lane, files, dropTime);
}

bool MainPluginEditor::ArrangementRecorderView::importAudioFiles (
    int lane, const juce::StringArray& files, double timelineSeconds)
{
    if (formatManager == nullptr || thumbnailCache == nullptr
        || ! juce::isPositiveAndBelow (lane, numLanes))
        return false;

    double dropTime = juce::jmax (0.0, snapTime (timelineSeconds));
    auto before = captureFullState();
    bool added = false;

    for (const auto& fs : files)
    {
        juce::File file (fs);
        if (! file.existsAsFile() || ! file.hasFileExtension ("wav;aif;aiff;mp3;flac;m4a;ogg"))
            continue;

        double dur = 0.0;
        if (std::unique_ptr<juce::AudioFormatReader> reader { formatManager->createReaderFor (file) })
            if (reader->sampleRate > 0.0)
                dur = (double) reader->lengthInSamples / reader->sampleRate;
        if (dur <= 0.0) continue;

        auto& slot = clipThumbs[file.getFullPathName()];
        if (slot == nullptr)
        {
            slot = std::make_unique<juce::AudioThumbnail> (512, *formatManager, *thumbnailCache);
            slot->addChangeListener (this);
            slot->setSource (new juce::FileInputSource (file));
        }

        LaneClip clip;
        clip.file                 = file;
        clip.durationSeconds      = dur;
        clip.trimStartSeconds     = 0.0;
        clip.trimEndSeconds       = dur;
        clip.timelineStartSeconds = dropTime;
        applyOverlapResolution (lane, clip);
        clips[(size_t) lane].push_back (clip);

        dropTime += dur;   // stack multiple dropped files end-to-end
        added = true;
    }

    if (added)
    {
        if (trackStates[(size_t) lane].type != TrackType::StemLayer)
            trackStates[(size_t) lane].type = TrackType::Audio;
        if (trackStates[(size_t) lane].name.isEmpty())
            setTrackName (lane, defaultTrackName (trackStates[(size_t) lane].type,
                                                  lane + 1));
        mode = Mode::Finished;
        commitEdit (std::move (before));
    }
    repaint();
    return added;
}

void MainPluginEditor::ArrangementRecorderView::applyOverlapResolution (int laneIndex, const LaneClip& incoming)
{
    if (! juce::isPositiveAndBelow (laneIndex, numEditableLanes)) return;
    auto& lane = clips[(size_t) laneIndex];
    const double iStart = incoming.timelineStartSeconds;
    const double iEnd   = incoming.timelineEndSeconds();

    if (overlapMode == OverlapMode::Push)
    {
        // Insert time at the drop point. A clip crossing the insertion point must
        // split; only shifting clips that START later left a hidden overlap.
        std::vector<LaneClip> resolved;
        resolved.reserve (lane.size() + 1);
        for (const auto& original : lane)
        {
            if (original.timelineStartSeconds >= iStart)
            {
                auto shifted = original;
                shifted.timelineStartSeconds += incoming.lengthSeconds();
                resolved.push_back (std::move (shifted));
                continue;
            }
            if (original.timelineEndSeconds() <= iStart)
            {
                resolved.push_back (original);
                continue;
            }

            const double sourceCut = original.trimStartSeconds
                                   + (iStart - original.timelineStartSeconds);
            auto left = original;
            left.trimEndSeconds = sourceCut;
            left.fadeOutSeconds = 0.0;
            auto right = original;
            right.trimStartSeconds = sourceCut;
            right.timelineStartSeconds = iStart + incoming.lengthSeconds();
            right.fadeInSeconds = 0.0;
            if (left.lengthSeconds() > 1.0e-4)
                resolved.push_back (std::move (left));
            if (right.lengthSeconds() > 1.0e-4)
                resolved.push_back (std::move (right));
        }
        lane = std::move (resolved);
    }
    else if (overlapMode == OverlapMode::Replace)
    {
        // Replace exactly the incoming range. Preserve every portion outside it,
        // including both halves of a clip that spans the replacement.
        std::vector<LaneClip> resolved;
        resolved.reserve (lane.size() + 1);
        for (const auto& original : lane)
        {
            const double start = original.timelineStartSeconds;
            const double end = original.timelineEndSeconds();
            if (end <= iStart || start >= iEnd)
            {
                resolved.push_back (original);
                continue;
            }

            if (start < iStart)
            {
                auto left = original;
                left.trimEndSeconds = juce::jmin (
                    left.trimEndSeconds,
                    left.trimStartSeconds + (iStart - start));
                left.fadeOutSeconds = 0.0;
                if (left.lengthSeconds() > 1.0e-4)
                    resolved.push_back (std::move (left));
            }
            if (end > iEnd)
            {
                auto right = original;
                right.trimStartSeconds = juce::jmin (
                    right.trimEndSeconds,
                    right.trimStartSeconds + (iEnd - start));
                right.timelineStartSeconds = iEnd;
                right.fadeInSeconds = 0.0;
                if (right.lengthSeconds() > 1.0e-4)
                    resolved.push_back (std::move (right));
            }
        }
        lane = std::move (resolved);
    }
    // OverlapMode::Keep: do nothing — clips stack on top of each other
}

double MainPluginEditor::ArrangementRecorderView::snapTime (double seconds) const
{
    if (! snapEnabled || snapBpm <= 0.0 || snapBeatGrid <= 0.0)
        return seconds;
    const double secondsPerBeat = 60.0 / snapBpm;
    const double gridSeconds = secondsPerBeat * snapBeatGrid;
    return std::round (seconds / gridSeconds) * gridSeconds;
}

void MainPluginEditor::ArrangementRecorderView::setPlaybackPosition (double seconds, bool active)
{
    const double previousSeconds = playbackPositionSeconds;
    const double previousViewStart = viewStartSeconds;
    const bool previousActive = playbackActive;
    const bool changed = active != playbackActive || std::abs (seconds - playbackPositionSeconds) > 0.02;
    playbackPositionSeconds = seconds;
    playbackActive = active;
    if (active && followPlayback)   // page the view so the playhead stays visible when zoomed in
    {
        const double vis = visibleSeconds();
        if (seconds < viewStartSeconds || seconds > viewStartSeconds + vis * 0.98)
        {
            viewStartSeconds = seconds - vis * 0.1;
            clampView();
        }
    }
    if (! changed)
        return;

    // Starting/stopping changes the cursor weight and follow paging changes the
    // complete time transform, so those still need a full repaint. During normal
    // playback only the strip between the old and new playhead positions changes;
    // invalidating every clip, waveform and automation lane at each timer tick
    // made long sessions needlessly expensive.
    if (previousActive != active
        || std::abs (previousViewStart - viewStartSeconds) > 0.00001
        || timelineMapRect.isEmpty() || rulerBounds.isEmpty())
    {
        repaint();
        return;
    }

    const int oldX = timeToXIn (timelineMapRect, previousSeconds);
    const int newX = timeToXIn (timelineMapRect, seconds);
    const int left = juce::jmax (timelineMapRect.getX(), juce::jmin (oldX, newX) - 7);
    const int right = juce::jmin (timelineMapRect.getRight(), juce::jmax (oldX, newX) + 8);
    const int bottom = scrollTrackBounds.isEmpty() ? getHeight()
                                                   : scrollTrackBounds.getY();
    if (right > left && bottom > rulerBounds.getY())
        repaint (left, rulerBounds.getY(), right - left, bottom - rulerBounds.getY());
}

void MainPluginEditor::ArrangementRecorderView::setSnap (bool enabled, double beatGrid, double bpm)
{
    snapEnabled = enabled;
    if (beatGrid > 0.0) snapBeatGrid = beatGrid;
    if (bpm > 0.0) snapBpm = bpm;
}

MainPluginEditor::ArrangementRecorderView::LaneSnapshot
MainPluginEditor::ArrangementRecorderView::captureLaneState (int laneIndex) const
{
    LaneSnapshot s;
    if (! juce::isPositiveAndBelow (laneIndex, numEditableLanes))
        return s;
    s.lane = laneIndex;
    s.state = clips[(size_t) laneIndex];
    return s;
}

MainPluginEditor::ArrangementRecorderView::LaneSnapshot
MainPluginEditor::ArrangementRecorderView::captureFullState() const
{
    LaneSnapshot s;
    s.full = true;
    s.allState = clips;
    s.allCapturedDsp = capturedDsp;
    s.allCapturedMaster = capturedMaster;
    s.allMidi  = midiClips;
    for (int i = 0; i < numLanes; ++i)
    {
        s.allAutoPoints[(size_t) i] = editAuto[(size_t) i].curves;
        s.allAutoVisible[(size_t) i] = editAuto[(size_t) i].visible;
        s.allAutoTarget[(size_t) i] = editAuto[(size_t) i].target;
    }
    s.allMuted = laneMuted;
    s.allSoloed = laneSoloed;
    s.allGainDb = laneGainDb;
    s.allTracks = trackStates;
    s.savedVisibleLanes = visibleLanes;
    s.savedMode = mode;
    s.savedLoopStart = loopStartSeconds;
    s.savedLoopEnd = loopEndSeconds;
    s.savedLoopEnabled = loopEnabled;
    return s;
}

void MainPluginEditor::ArrangementRecorderView::commitEdit (LaneSnapshot before)
{
    if (! before.full && before.lane < 0) return;
    constexpr size_t maxUndoEntries = 256;
    if (undoStack.size() >= maxUndoEntries)
        undoStack.erase (undoStack.begin());
    undoStack.push_back (std::move (before));
    redoStack.clear();
    asCaptured = false;
}

void MainPluginEditor::ArrangementRecorderView::undo()
{
    if (undoStack.empty()) return;
    auto entry = std::move (undoStack.back());
    undoStack.pop_back();
    LaneSnapshot redoEntry;
    if (entry.full)
    {
        redoEntry = captureFullState();
        clips     = entry.allState;
        capturedDsp = entry.allCapturedDsp;
        capturedMaster = entry.allCapturedMaster;
        midiClips = entry.allMidi;
        for (int i = 0; i < numLanes; ++i)
        {
            editAuto[(size_t) i].curves = entry.allAutoPoints[(size_t) i];
            editAuto[(size_t) i].visible = entry.allAutoVisible[(size_t) i];
            editAuto[(size_t) i].target = entry.allAutoTarget[(size_t) i];
        }
        laneMuted = entry.allMuted;
        laneSoloed = entry.allSoloed;
        laneGainDb = entry.allGainDb;
        trackStates = entry.allTracks;
        visibleLanes = juce::jlimit (1, numLanes, entry.savedVisibleLanes);
        mode = entry.savedMode;
        for (int lane = 0; lane < numLanes; ++lane)
            laneDisplayNames[(size_t) lane] = trackStates[(size_t) lane].name;
        loopStartSeconds = entry.savedLoopStart;
        loopEndSeconds = entry.savedLoopEnd;
        loopEnabled = entry.savedLoopEnabled;
    }
    else
    {
        redoEntry.lane = entry.lane;
        redoEntry.state = clips[(size_t) entry.lane];
        clips[(size_t) entry.lane] = entry.state;
    }
    if (! entry.full)
        mode = Mode::Idle;
    selectedLane = -1;
    for (int lane = 0; lane < numEditableLanes; ++lane)
        if (! clips[(size_t) lane].empty() || ! midiClips[(size_t) lane].empty())
        {
            mode = Mode::Finished;
            if (selectedLane < 0) selectedLane = lane;
        }
    if (mode == Mode::Idle)
        status = "Record a performance or drop audio here to begin arranging.";
    redoStack.push_back (std::move (redoEntry));
    selectedClip = -1;
    if (onLaneMixChanged) onLaneMixChanged();
    if (onLoopChanged) onLoopChanged (
        loopStartSeconds, loopEndSeconds, loopEnabled);
    repaint();
}

void MainPluginEditor::ArrangementRecorderView::redo()
{
    if (redoStack.empty()) return;
    auto entry = std::move (redoStack.back());
    redoStack.pop_back();
    LaneSnapshot undoEntry;
    if (entry.full)
    {
        undoEntry = captureFullState();
        clips     = entry.allState;
        capturedDsp = entry.allCapturedDsp;
        capturedMaster = entry.allCapturedMaster;
        midiClips = entry.allMidi;
        for (int i = 0; i < numLanes; ++i)
        {
            editAuto[(size_t) i].curves = entry.allAutoPoints[(size_t) i];
            editAuto[(size_t) i].visible = entry.allAutoVisible[(size_t) i];
            editAuto[(size_t) i].target = entry.allAutoTarget[(size_t) i];
        }
        laneMuted = entry.allMuted;
        laneSoloed = entry.allSoloed;
        laneGainDb = entry.allGainDb;
        trackStates = entry.allTracks;
        visibleLanes = juce::jlimit (1, numLanes, entry.savedVisibleLanes);
        mode = entry.savedMode;
        for (int lane = 0; lane < numLanes; ++lane)
            laneDisplayNames[(size_t) lane] = trackStates[(size_t) lane].name;
        loopStartSeconds = entry.savedLoopStart;
        loopEndSeconds = entry.savedLoopEnd;
        loopEnabled = entry.savedLoopEnabled;
    }
    else
    {
        undoEntry.lane = entry.lane;
        undoEntry.state = clips[(size_t) entry.lane];
        clips[(size_t) entry.lane] = entry.state;
    }
    if (! entry.full)
        mode = Mode::Idle;
    selectedLane = -1;
    for (int lane = 0; lane < numEditableLanes; ++lane)
        if (! clips[(size_t) lane].empty() || ! midiClips[(size_t) lane].empty())
        {
            mode = Mode::Finished;
            if (selectedLane < 0) selectedLane = lane;
        }
    if (mode == Mode::Idle)
        status = "Record a performance or drop audio here to begin arranging.";
    undoStack.push_back (std::move (undoEntry));
    selectedClip = -1;
    if (onLaneMixChanged) onLaneMixChanged();
    if (onLoopChanged) onLoopChanged (
        loopStartSeconds, loopEndSeconds, loopEnabled);
    repaint();
}

// ── Clip launcher (beat-quantized slot triggers) ──────────────────────────────

void MainPluginEditor::ArrangementRecorderView::triggerSlot (int lane, int clip) noexcept
{
    if (! juce::isPositiveAndBelow (lane, numLanes)) return;
    slotStates[(size_t) lane]         = SlotState::WaitingToStart;
    launcherClipPerLane[(size_t) lane] = clip;
    repaint();
}

void MainPluginEditor::ArrangementRecorderView::triggerAllSlots() noexcept
{
    for (int lane = 0; lane < numPerformanceLanes; ++lane)
    {
        if (juce::isPositiveAndBelow (lane, (int) clips.size()) && ! clips[(size_t) lane].empty())
            triggerSlot (lane, 0);
    }
}

void MainPluginEditor::ArrangementRecorderView::setSlotState (int lane, SlotState state) noexcept
{
    if (! juce::isPositiveAndBelow (lane, numEditableLanes)) return;
    slotStates[(size_t) lane] = state;
    repaint();
}

MainPluginEditor::ArrangementRecorderView::SlotState
MainPluginEditor::ArrangementRecorderView::getSlotState (int lane) const noexcept
{
    if (! juce::isPositiveAndBelow (lane, numEditableLanes)) return SlotState::Idle;
    return slotStates[(size_t) lane];
}

int MainPluginEditor::ArrangementRecorderView::getLauncherClip (int lane) const noexcept
{
    if (! juce::isPositiveAndBelow (lane, numLanes)) return -1;
    return launcherClipPerLane[(size_t) lane];
}

void MainPluginEditor::ArrangementRecorderView::setRazorMode (bool shouldSplit)
{
    razorMode = shouldSplit;
    setMouseCursor (razorMode ? juce::MouseCursor::CrosshairCursor : juce::MouseCursor::NormalCursor);
}

void MainPluginEditor::ArrangementRecorderView::splitClipAt (int laneIndex, int clipIndex, double timeSeconds)
{
    if (! juce::isPositiveAndBelow (laneIndex, numEditableLanes)) return;
    auto& laneClips = clips[(size_t) laneIndex];
    if (! juce::isPositiveAndBelow (clipIndex, (int) laneClips.size())) return;

    auto& clip = laneClips[(size_t) clipIndex];
    // timeSeconds is a timeline position; map it to a source in-point.
    const double tlStart = clip.timelineStartSeconds;
    const double tlEnd   = clip.timelineEndSeconds();
    const double cutTl   = snapTime (timeSeconds);
    const double minWidth = 0.05;
    if (cutTl <= tlStart + minWidth || cutTl >= tlEnd - minWidth)
        return;   // too close to an edge to split meaningfully

    const double sourceCut = clip.trimStartSeconds + (cutTl - tlStart);

    auto before = captureLaneState (laneIndex);

    // Left half keeps the fade-in; right half keeps the fade-out + its timeline slot.
    LaneClip right = clip;
    clip.trimEndSeconds      = sourceCut;
    clip.fadeOutSeconds      = 0.0;
    right.trimStartSeconds    = sourceCut;
    right.timelineStartSeconds = cutTl;
    right.fadeInSeconds       = 0.0;
    if (clip.performed != nullptr)
    {
        const double wholeEnd = right.trimEndSeconds;
        const auto whole = clip.performed;
        clip.performed = std::make_shared<const stemdeck::stemprint::Region> (
            stemdeck::stemprint::sliced (*whole, clip.trimStartSeconds, wholeEnd, clip.trimStartSeconds, sourceCut));
        right.performed = std::make_shared<const stemdeck::stemprint::Region> (
            stemdeck::stemprint::sliced (*whole, clip.trimStartSeconds, wholeEnd, sourceCut, wholeEnd));
    }
    right.selected = false;
    clip.selected  = false;

    laneClips.insert (laneClips.begin() + clipIndex + 1, right);
    commitEdit (std::move (before));
    repaint();
}

void MainPluginEditor::ArrangementRecorderView::deleteClip (int laneIndex, int clipIndex)
{
    if (! juce::isPositiveAndBelow (laneIndex, numEditableLanes)) return;
    auto& laneClips = clips[(size_t) laneIndex];
    if (! juce::isPositiveAndBelow (clipIndex, (int) laneClips.size())) return;
    auto before = captureLaneState (laneIndex);
    laneClips.erase (laneClips.begin() + clipIndex);
    if (selectedLane == laneIndex)
        selectedClip = -1;
    commitEdit (std::move (before));
    repaint();
}

void MainPluginEditor::ArrangementRecorderView::deleteSelectedClip()
{
    if (selectedLane >= 0 && selectedClip >= 0)
        deleteClip (selectedLane, selectedClip);
}

void MainPluginEditor::ArrangementRecorderView::duplicateClip (int laneIndex, int clipIndex)
{
    if (! juce::isPositiveAndBelow (laneIndex, numEditableLanes)) return;
    auto& vec = clips[(size_t) laneIndex];
    if (! juce::isPositiveAndBelow (clipIndex, (int) vec.size())) return;
    auto before = captureLaneState (laneIndex);
    LaneClip copy = vec[(size_t) clipIndex];
    copy.timelineStartSeconds = vec[(size_t) clipIndex].timelineEndSeconds();   // place right after the original
    copy.selected = false;
    vec.push_back (copy);
    commitEdit (std::move (before));
    repaint();
}

void MainPluginEditor::ArrangementRecorderView::duplicateSelectedClip()
{
    if (selectedLane >= 0 && selectedClip >= 0)
        duplicateClip (selectedLane, selectedClip);
}

void MainPluginEditor::ArrangementRecorderView::toggleSelectedClipActive()
{
    if (selectedLane >= 0 && selectedClip >= 0
        && juce::isPositiveAndBelow (selectedClip,
                                     (int) clips[(size_t) selectedLane].size()))
        setClipActive (selectedLane, selectedClip,
                       ! clips[(size_t) selectedLane][(size_t) selectedClip].active);
}

void MainPluginEditor::ArrangementRecorderView::setClipActive (
    int laneIndex, int clipIndex, bool shouldBeActive)
{
    if (! juce::isPositiveAndBelow (laneIndex, numEditableLanes)) return;
    auto& vec = clips[(size_t) laneIndex];
    if (! juce::isPositiveAndBelow (clipIndex, (int) vec.size())) return;
    if (vec[(size_t) clipIndex].active == shouldBeActive) return;
    auto before = captureLaneState (laneIndex);
    vec[(size_t) clipIndex].active = shouldBeActive;
    commitEdit (std::move (before));
    repaint();
}

void MainPluginEditor::ArrangementRecorderView::setClipGainDb (
    int laneIndex, int clipIndex, float gainDb)
{
    if (! juce::isPositiveAndBelow (laneIndex, numEditableLanes)) return;
    auto& vec = clips[(size_t) laneIndex];
    if (! juce::isPositiveAndBelow (clipIndex, (int) vec.size())) return;
    const float clamped = juce::jlimit (-60.0f, 12.0f, gainDb);
    if (std::abs (vec[(size_t) clipIndex].gainDb - clamped) < 1.0e-6f) return;
    auto before = captureLaneState (laneIndex);
    vec[(size_t) clipIndex].gainDb = clamped;
    commitEdit (std::move (before));
    repaint();
}

void MainPluginEditor::ArrangementRecorderView::setClipLabel (int laneIndex, int clipIndex, const juce::String& label)
{
    if (! juce::isPositiveAndBelow (laneIndex, numEditableLanes)) return;
    auto& vec = clips[(size_t) laneIndex];
    if (! juce::isPositiveAndBelow (clipIndex, (int) vec.size())) return;
    auto before = captureLaneState (laneIndex);
    vec[(size_t) clipIndex].label = label;
    commitEdit (std::move (before));
    repaint();
}

void MainPluginEditor::ArrangementRecorderView::setClipColour (int laneIndex, int clipIndex, juce::uint32 argb)
{
    if (! juce::isPositiveAndBelow (laneIndex, numEditableLanes)) return;
    auto& vec = clips[(size_t) laneIndex];
    if (! juce::isPositiveAndBelow (clipIndex, (int) vec.size())) return;
    auto before = captureLaneState (laneIndex);
    vec[(size_t) clipIndex].colourArgb = argb;
    commitEdit (std::move (before));
    repaint();
}

void MainPluginEditor::ArrangementRecorderView::setClipLocked (int laneIndex, int clipIndex, bool shouldLock)
{
    if (! juce::isPositiveAndBelow (laneIndex, numEditableLanes)) return;
    auto& vec = clips[(size_t) laneIndex];
    if (! juce::isPositiveAndBelow (clipIndex, (int) vec.size())) return;
    auto before = captureLaneState (laneIndex);
    vec[(size_t) clipIndex].locked = shouldLock;
    commitEdit (std::move (before));
    repaint();
}

bool MainPluginEditor::ArrangementRecorderView::relinkClip (
    int laneIndex, int clipIndex, const juce::File& replacement)
{
    if (! juce::isPositiveAndBelow (laneIndex, numEditableLanes)
        || ! juce::isPositiveAndBelow (
            clipIndex, (int) clips[(size_t) laneIndex].size())
        || ! replacement.existsAsFile() || formatManager == nullptr)
        return false;

    std::unique_ptr<juce::AudioFormatReader> reader (
        formatManager->createReaderFor (replacement));
    if (reader == nullptr || reader->sampleRate <= 0.0
        || reader->lengthInSamples <= 0)
        return false;

    auto before = captureLaneState (laneIndex);
    auto& clip = clips[(size_t) laneIndex][(size_t) clipIndex];
    const double duration =
        (double) reader->lengthInSamples / reader->sampleRate;
    clip.file = replacement;
    clip.durationSeconds = duration;
    clip.trimStartSeconds = juce::jlimit (
        0.0, duration, clip.trimStartSeconds);
    clip.trimEndSeconds = juce::jlimit (
        clip.trimStartSeconds, duration,
        clip.trimEndSeconds > 0.0 ? clip.trimEndSeconds : duration);
    if (clip.trimEndSeconds - clip.trimStartSeconds <= 1.0e-4)
    {
        clip.trimStartSeconds = 0.0;
        clip.trimEndSeconds = duration;
    }
    const double length = clip.lengthSeconds();
    clip.fadeInSeconds = juce::jlimit (0.0, length, clip.fadeInSeconds);
    clip.fadeOutSeconds = juce::jlimit (
        0.0, juce::jmax (0.0, length - clip.fadeInSeconds),
        clip.fadeOutSeconds);
    ensureClipThumb (replacement);
    if (laneIndex == masterLane)
        masterFile = replacement;
    else
        deckFiles[(size_t) laneIndex] = replacement;
    commitEdit (std::move (before));
    repaint();
    return true;
}

bool MainPluginEditor::ArrangementRecorderView::compClipFromTakeState (
    int laneIndex, int clipIndex, int takeIndex, const juce::ValueTree& takeState)
{
    if (! juce::isPositiveAndBelow (laneIndex, numEditableLanes)
        || ! juce::isPositiveAndBelow (clipIndex,
                                       (int) clips[(size_t) laneIndex].size())
        || ! takeState.hasType ("ARRANGEMENT"))
        return false;

    const auto target = clips[(size_t) laneIndex][(size_t) clipIndex];
    const double targetStart = target.timelineStartSeconds;
    const double targetEnd = target.timelineEndSeconds();
    if (targetEnd - targetStart < 0.01) return false;

    const auto source = stemdeck::comping::findCoveringSource (
        takeState, laneIndex, targetStart, targetEnd);
    if (! source.isValid()) return false;

    auto before = captureLaneState (laneIndex);
    auto& replacement = clips[(size_t) laneIndex][(size_t) clipIndex];
    replacement.file = source.file;
    replacement.durationSeconds = source.sourceDuration;
    replacement.trimStartSeconds = source.trimStart;
    replacement.trimEndSeconds = source.trimEnd;
    replacement.timelineStartSeconds = targetStart;
    replacement.fadeInSeconds = juce::jmax (replacement.fadeInSeconds, 0.01);
    replacement.fadeOutSeconds = juce::jmax (replacement.fadeOutSeconds, 0.01);
    replacement.sourceTake = takeIndex;
    replacement.label = "T" + juce::String (takeIndex + 1) + " Comp";
    ensureClipThumb (source.file);
    commitEdit (std::move (before));
    repaint();
    return true;
}

void MainPluginEditor::ArrangementRecorderView::resetClipEdits (int laneIndex)
{
    if (! juce::isPositiveAndBelow (laneIndex, numEditableLanes)) return;
    auto& laneClips = clips[(size_t) laneIndex];
    if (laneClips.empty()) return;
    const double dur = laneClips.front().durationSeconds;
    const juce::File file = laneClips.front().file;
    if (dur <= 0.0) return;

    auto before = captureLaneState (laneIndex);
    // Collapse splits and edits back to a single full-length clip.
    laneClips.assign (1, LaneClip { file, dur, 0.0, dur, 0.0, 0.0, 0.0, false });
    selectedClip = -1;
    commitEdit (std::move (before));
    repaint();
}

void MainPluginEditor::ArrangementRecorderView::resetSelectedClipEdits()
{
    if (selectedLane >= 0)
        resetClipEdits (selectedLane);
}

bool MainPluginEditor::ArrangementRecorderView::copyClip (int sourceLane, int destLane)
{
    if (! juce::isPositiveAndBelow (sourceLane, numEditableLanes)) return false;
    if (! juce::isPositiveAndBelow (destLane, numEditableLanes)) return false;
    if (sourceLane == destLane) return false;
    auto& src = clips[(size_t) sourceLane];
    if (src.empty() || src.front().file == juce::File() || src.front().durationSeconds <= 0.0) return false;

    auto before = captureLaneState (destLane);
    clips[(size_t) destLane] = src;                 // copy the whole lane (all clips)
    for (auto& c : clips[(size_t) destLane])
        c.selected = false;
    if (destLane != masterLane)
        deckFiles[(size_t) destLane] = src.front().file;
    if (auto* thumb = thumbForLane (destLane))
        loadThumbnail (*thumb, src.front().file);
    commitEdit (std::move (before));
    repaint();
    return true;
}

double MainPluginEditor::ArrangementRecorderView::computeMaxLengthSeconds() const
{
    double maxLen = 0.0;
    if (masterThumb != nullptr)
        maxLen = juce::jmax (maxLen, masterThumb->getTotalLength());
    for (const auto& thumb : deckThumbs)
        if (thumb != nullptr)
            maxLen = juce::jmax (maxLen, thumb->getTotalLength());
    // Include moved clips so a clip dragged past the source length stays on-screen.
    for (const auto& laneClips : clips)
        for (const auto& clip : laneClips)
            maxLen = juce::jmax (maxLen, clip.timelineEndSeconds());
    return maxLen;
}
