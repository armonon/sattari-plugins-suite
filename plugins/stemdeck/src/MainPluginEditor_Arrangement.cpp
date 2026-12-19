// MainPluginEditor, part 2 of 2: the ArrangementRecorderView nested class.
// Split out of MainPluginEditor.cpp (which was 6,620 lines) so the arranger and
// the main editor compile as separate translation units. Same class, no
// behaviour change — C++ allows a class's methods to be defined across TUs.
#include "MainPluginEditor.h"
#include "ArrangementComping.h"
#include "MainPluginEditorInternal.h"
#include "GainScale.h"
#include "LoopExtension.h"
#include "ChannelNaming.h"
#include "PerformanceLogTypes.h"

using namespace sdedit;

MainPluginEditor::ArrangementRecorderView::ArrangementRecorderView()
{
    for (int i = 0; i < numLanes; ++i)
    {
        trackStates[(size_t) i].type = i < numPerformanceLanes
                                            ? TrackType::Performance
                                            : TrackType::Audio;
        trackStates[(size_t) i].name = defaultTrackName (
            trackStates[(size_t) i].type, i + 1);
        laneDisplayNames[(size_t) i] = trackStates[(size_t) i].name;
    }
    trackStates[(size_t) masterLane].type = TrackType::MasterReference;
    trackStates[(size_t) masterLane].name = "Live Master Reference";
    trackStates[(size_t) masterLane].outputRoute = "Reference only";
}

juce::String MainPluginEditor::ArrangementRecorderView::trackTypeLabel (TrackType type)
{
    switch (type)
    {
        case TrackType::Performance:     return "PERFORMANCE";
        case TrackType::Audio:           return "AUDIO";
        case TrackType::Midi:            return "MIDI";
        case TrackType::LiveInput:       return "LIVE INPUT";
        case TrackType::StemLayer:       return "STEM";
        case TrackType::Group:           return "GROUP";
        case TrackType::Return:          return "RETURN";
        case TrackType::MasterReference: return "REFERENCE";
    }
    return "TRACK";
}

juce::String MainPluginEditor::ArrangementRecorderView::defaultTrackName (
    TrackType type, int ordinal)
{
    if (type == TrackType::Performance && ordinal <= 26)
        return "CHANNEL " + juce::String::charToString (
            (juce_wchar) ('A' + ordinal - 1));
    return trackTypeLabel (type).toLowerCase().replaceCharacter (' ', '_')
               .replaceCharacter ('_', ' ').toUpperCase()
           + " " + juce::String (ordinal);
}

const MainPluginEditor::ArrangementRecorderView::TrackState&
MainPluginEditor::ArrangementRecorderView::getTrackState (int lane) const noexcept
{
    return trackStates[(size_t) juce::jlimit (0, numEditableLanes - 1, lane)];
}

int MainPluginEditor::ArrangementRecorderView::addTrack (TrackType type,
                                                         juce::String name)
{
    if (visibleLanes >= numLanes || type == TrackType::MasterReference)
        return -1;
    auto before = captureFullState();
    const int lane = visibleLanes++;
    auto& state = trackStates[(size_t) lane];
    state = {};
    state.type = type;
    state.name = name.isNotEmpty() ? std::move (name)
                                   : defaultTrackName (type, lane + 1);
    state.inputRoute = type == TrackType::Midi ? "MIDI All"
                       : type == TrackType::LiveInput ? "Input 1"
                       : type == TrackType::StemLayer ? "Stem source"
                       : type == TrackType::Return ? "Send A"
                       : "None";
    state.outputRoute = type == TrackType::MasterReference ? "Reference only"
                                                           : "Master";
    // Audio-input monitoring is backed by a real processor input channel.
    // MIDI capture is armed here, but the existing live-instrument monitor is
    // global, so do not present a per-track monitor state that cannot be honoured.
    state.monitoring = type == TrackType::LiveInput;
    laneDisplayNames[(size_t) lane] = state.name;
    clips[(size_t) lane].clear();
    midiClips[(size_t) lane].clear();
    editAuto[(size_t) lane] = {};
    capturedDsp[(size_t) lane] = {};
    laneMuted[(size_t) lane] = laneSoloed[(size_t) lane] = false;
    laneGainDb[(size_t) lane] = 0.0f;
    lanePitch[(size_t) lane] = 0;
    mode = Mode::Finished;
    status = "Track ready - drop audio, create a MIDI clip, or choose an input.";
    selectedLane = lane;
    selectedClip = -1;
    commitEdit (std::move (before), "Add track");
    repaint();
    return lane;
}

bool MainPluginEditor::ArrangementRecorderView::removeTrack (int lane)
{
    if (! juce::isPositiveAndBelow (lane, visibleLanes) || visibleLanes <= 1)
        return false;
    auto before = captureFullState();
    for (int i = lane; i + 1 < visibleLanes; ++i)
    {
        clips[(size_t) i] = std::move (clips[(size_t) (i + 1)]);
        midiClips[(size_t) i] = std::move (midiClips[(size_t) (i + 1)]);
        editAuto[(size_t) i] = std::move (editAuto[(size_t) (i + 1)]);
        capturedDsp[(size_t) i] = std::move (capturedDsp[(size_t) (i + 1)]);
        deckAutomation[(size_t) i] = std::move (deckAutomation[(size_t) (i + 1)]);
        deckFiles[(size_t) i] = deckFiles[(size_t) (i + 1)];
        trackStates[(size_t) i] = trackStates[(size_t) (i + 1)];
        laneDisplayNames[(size_t) i] = trackStates[(size_t) i].name;
        laneMuted[(size_t) i] = laneMuted[(size_t) (i + 1)];
        laneSoloed[(size_t) i] = laneSoloed[(size_t) (i + 1)];
        laneGainDb[(size_t) i] = laneGainDb[(size_t) (i + 1)];
        lanePitch[(size_t) i] = lanePitch[(size_t) (i + 1)];
        if (deckThumbs[(size_t) i] != nullptr)
        {
            deckThumbs[(size_t) i]->clear();
            if (deckFiles[(size_t) i].existsAsFile())
                loadThumbnail (*deckThumbs[(size_t) i], deckFiles[(size_t) i]);
        }
    }
    const int last = --visibleLanes;
    clips[(size_t) last].clear();
    midiClips[(size_t) last].clear();
    deckFiles[(size_t) last] = juce::File();
    if (deckThumbs[(size_t) last] != nullptr)
        deckThumbs[(size_t) last]->clear();
    trackStates[(size_t) last] = {};
    trackStates[(size_t) last].name = defaultTrackName (TrackType::Audio, last + 1);
    laneDisplayNames[(size_t) last] = trackStates[(size_t) last].name;
    selectedLane = juce::jmin (lane, visibleLanes - 1);
    selectedClip = -1;
    commitEdit (std::move (before), "Remove track");
    if (onLaneMixChanged) onLaneMixChanged();
    repaint();
    return true;
}

void MainPluginEditor::ArrangementRecorderView::setTrackName (int lane,
                                                              juce::String name)
{
    if (! juce::isPositiveAndBelow (lane, numLanes) || name.trim().isEmpty()) return;
    if (trackStates[(size_t) lane].name == name.trim()) return;
    auto before = captureFullState();
    trackStates[(size_t) lane].name = name.trim();
    laneDisplayNames[(size_t) lane] = trackStates[(size_t) lane].name;
    commitEdit (std::move (before), "Rename track");
    repaint();
}

void MainPluginEditor::ArrangementRecorderView::setTrackInputRoute (int lane,
                                                                    juce::String route)
{
    if (! juce::isPositiveAndBelow (lane, numLanes)) return;
    if (trackStates[(size_t) lane].inputRoute == route) return;
    auto before = captureFullState();
    trackStates[(size_t) lane].inputRoute = std::move (route);
    commitEdit (std::move (before), "Change input");
    if (onTrackStateChanged) onTrackStateChanged (lane);
    repaint();
}

void MainPluginEditor::ArrangementRecorderView::setTrackOutputRoute (int lane,
                                                                     juce::String route)
{
    if (! juce::isPositiveAndBelow (lane, numLanes)) return;
    if (trackStates[(size_t) lane].outputRoute == route) return;
    auto before = captureFullState();
    trackStates[(size_t) lane].outputRoute = std::move (route);
    commitEdit (std::move (before), "Change output");
    if (onTrackStateChanged) onTrackStateChanged (lane);
    repaint();
}

void MainPluginEditor::ArrangementRecorderView::setTrackRecordArmed (int lane,
                                                                     bool armed)
{
    if (! juce::isPositiveAndBelow (lane, numLanes)) return;
    const auto type = trackStates[(size_t) lane].type;
    if (type != TrackType::Midi && type != TrackType::LiveInput) return;
    if (trackStates[(size_t) lane].recordArmed == armed) return;
    auto before = captureFullState();
    trackStates[(size_t) lane].recordArmed = armed;
    commitEdit (std::move (before), "Arm track");
    if (onTrackStateChanged) onTrackStateChanged (lane);
    repaint();
}

void MainPluginEditor::ArrangementRecorderView::setTrackMonitoring (int lane,
                                                                    bool monitoring)
{
    if (! juce::isPositiveAndBelow (lane, numLanes)) return;
    if (trackStates[(size_t) lane].type != TrackType::LiveInput) return;
    if (trackStates[(size_t) lane].monitoring == monitoring) return;
    auto before = captureFullState();
    trackStates[(size_t) lane].monitoring = monitoring;
    commitEdit (std::move (before), "Monitoring");
    if (onTrackStateChanged) onTrackStateChanged (lane);
    repaint();
}

int MainPluginEditor::ArrangementRecorderView::firstArmedMidiTrack() const noexcept
{
    for (int lane = 0; lane < visibleLanes; ++lane)
        if (trackStates[(size_t) lane].type == TrackType::Midi
            && trackStates[(size_t) lane].recordArmed)
            return lane;
    return -1;
}

MainPluginEditor::ArrangementRecorderView::~ArrangementRecorderView()
{
    if (masterThumb != nullptr)
        masterThumb->removeChangeListener (this);
    for (auto& thumb : deckThumbs)
        if (thumb != nullptr)
            thumb->removeChangeListener (this);
}

void MainPluginEditor::ArrangementRecorderView::initialise (juce::AudioFormatManager& fm, juce::AudioThumbnailCache& cache)
{
    formatManager = &fm;
    thumbnailCache = &cache;
    masterThumb = std::make_unique<juce::AudioThumbnail> (512, fm, cache);
    masterThumb->addChangeListener (this);
    for (auto& thumb : deckThumbs)
    {
        thumb = std::make_unique<juce::AudioThumbnail> (512, fm, cache);
        thumb->addChangeListener (this);
    }
}

void MainPluginEditor::ArrangementRecorderView::setIdle (juce::String hint)
{
    if (mode == Mode::Idle && hint == status)
        return;
    mode = Mode::Idle;
    status = std::move (hint);
    repaint();
}

void MainPluginEditor::ArrangementRecorderView::setRecordingProgress (double seconds, juce::String path)
{
    const int newSecond = (int) seconds;
    const bool changed = mode != Mode::Recording
                      || newSecond != (int) elapsedSeconds
                      || path != recordingPath;
    mode = Mode::Recording;
    elapsedSeconds = seconds;
    recordingPath = std::move (path);
    if (changed)
        repaint();
}

void MainPluginEditor::ArrangementRecorderView::setArrangement (const juce::File& masterAudio,
                                                                const std::array<juce::File, numPerformanceLanes>& decks,
                                                                juce::String statusLine)
{
    mode = Mode::Finished;
    status = std::move (statusLine);
    masterFile = masterAudio;
    deckFiles.fill ({});
    for (int i = 0; i < numPerformanceLanes; ++i)
        deckFiles[(size_t) i] = decks[(size_t) i];
    clipThumbs.clear();
    for (auto& lane : clips) lane.clear();
    for (auto& midi : midiClips) midi.clear();
    for (auto& curves : deckAutomation) curves.clear();
    for (auto& automation : editAuto) automation = {};
    for (auto& dsp : capturedDsp) dsp = {};
    capturedMaster = {};
    takePerformedBpm = 0.0;
    takeTempoVaried = false;
    laneMuted.fill (false);
    laneSoloed.fill (false);
    laneGainDb.fill (0.0f);
    lanePitch.fill (0);
    slotStates.fill (SlotState::Idle);
    launcherClipPerLane.fill (-1);
    loopStartSeconds = loopEndSeconds = 0.0;
    loopEnabled = false;
    int highestUsedLane = 0;
    for (int i = 0; i < numLanes; ++i)
    {
        trackStates[(size_t) i] = {};
        trackStates[(size_t) i].type = i < numPerformanceLanes
                                            ? TrackType::Performance
                                            : TrackType::Audio;
        trackStates[(size_t) i].name = defaultTrackName (
            trackStates[(size_t) i].type, i + 1);
        laneDisplayNames[(size_t) i] = trackStates[(size_t) i].name;
        if (i < numPerformanceLanes && decks[(size_t) i].existsAsFile())
        {
            clips[(size_t) i].assign (1, LaneClip { decks[(size_t) i], 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, false });
            highestUsedLane = i;
        }
        if (deckThumbs[(size_t) i] != nullptr)
            loadThumbnail (*deckThumbs[(size_t) i], deckFiles[(size_t) i]);
    }
    trackStates[(size_t) masterLane] = {};
    trackStates[(size_t) masterLane].type = TrackType::MasterReference;
    trackStates[(size_t) masterLane].name = "Live Master Reference";
    trackStates[(size_t) masterLane].outputRoute = "Reference only";
    setVisibleLanes (highestUsedLane + 1);
    if (masterAudio.existsAsFile())
        clips[(size_t) masterLane].assign (1, LaneClip { masterAudio, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, false });
    if (masterThumb != nullptr)
        loadThumbnail (*masterThumb, masterFile);
    // Keep the contextual inspector useful as soon as a take opens. The user
    // can still click the canvas to clear the selection afterwards.
    selectedLane = -1;
    for (int lane = 0; lane < numEditableLanes; ++lane)
        if (! clips[(size_t) lane].empty())
        {
            selectedLane = lane;
            break;
        }
    selectedClip = -1;
    activeDrag = {};
    undoStack.clear();
    redoStack.clear();
    if (onHistoryCleared) onHistoryCleared();
    dragReadout.clear();
    repaint();
}

bool MainPluginEditor::ArrangementRecorderView::setArrangementFromCapture (
    const juce::File& arrangementFile, juce::String statusLine)
{
    if (! arrangementFile.existsAsFile() || formatManager == nullptr)
        return false;

    const auto json = juce::JSON::parse (arrangementFile);
    const auto* root = json.getDynamicObject();
    const auto* lanes = json.getProperty ("lanes", {}).getArray();
    if (root == nullptr || lanes == nullptr)
        return false;
    {
        // Refuse a NEWER major version instead of guessing at its fields — the
        // same rule the binary intent stream applies (EventStream LoadResult).
        const auto schema = json.getProperty ("schema", {}).toString();
        if (! schema.startsWith (stemdeck::perflog::arrangementSchemaPrefix))
            return false;
        const int major = schema.fromFirstOccurrenceOf (stemdeck::perflog::arrangementSchemaPrefix, false, false)
                                .getIntValue();
        if (major > stemdeck::perflog::arrangementSchemaMajor)
        {
            status = "This take was written by a newer version of Songboard (arrangement v"
                   + juce::String (major) + ") - update to open it.";
            repaint();
            return false;
        }
    }

    mode = Mode::Finished;
    asCaptured = true;
    status = std::move (statusLine);
    selectedLane = selectedClip = -1;
    activeDrag = {};
    undoStack.clear();
    redoStack.clear();
    if (onHistoryCleared) onHistoryCleared();
    dragReadout.clear();
    for (auto& lane : clips) lane.clear();
    for (auto& midi : midiClips) midi.clear();
    for (auto& file : deckFiles) file = juce::File();
    clipThumbs.clear();
    if (masterThumb != nullptr) masterThumb->clear();
    for (auto& thumb : deckThumbs)
        if (thumb != nullptr) thumb->clear();
    for (auto& curves : deckAutomation) curves.clear();
    for (auto& a : editAuto) a = {};
    for (auto& dsp : capturedDsp) dsp = {};
    capturedMaster = {};
    takePerformedBpm = (double) json.getProperty ("performedBpm", 0.0);
    if (! (takePerformedBpm >= 20.0 && takePerformedBpm <= 400.0)) takePerformedBpm = 0.0;
    takeTempoVaried = (bool) json.getProperty ("performedTempoVaried", false);
    laneMuted.fill (false);
    laneSoloed.fill (false);
    laneGainDb.fill (0.0f);
    lanePitch.fill (0);
    for (int lane = 0; lane < numPerformanceLanes; ++lane)
    {
        trackStates[(size_t) lane] = {};
        trackStates[(size_t) lane].type = lane < numPerformanceLanes
                                               ? TrackType::Performance
                                               : TrackType::Audio;
        trackStates[(size_t) lane].name = defaultTrackName (
            trackStates[(size_t) lane].type, lane + 1);
        laneDisplayNames[(size_t) lane] = trackStates[(size_t) lane].name;
    }
    trackStates[(size_t) masterLane] = {};
    trackStates[(size_t) masterLane].type = TrackType::MasterReference;
    trackStates[(size_t) masterLane].name = "Live Master Reference";
    trackStates[(size_t) masterLane].outputRoute = "Reference only";
    slotStates.fill (SlotState::Idle);
    launcherClipPerLane.fill (-1);
    loopStartSeconds = loopEndSeconds = 0.0;
    loopEnabled = false;
    for (int i = 0; i < numLanes; ++i)
    {
        trackStates[(size_t) i] = {};
        trackStates[(size_t) i].type = i < numPerformanceLanes
                                            ? TrackType::Performance
                                            : TrackType::Audio;
        trackStates[(size_t) i].name = defaultTrackName (
            trackStates[(size_t) i].type, i + 1);
        laneDisplayNames[(size_t) i] = trackStates[(size_t) i].name;
    }
    trackStates[(size_t) masterLane] = {};
    trackStates[(size_t) masterLane].type = TrackType::MasterReference;
    trackStates[(size_t) masterLane].name = "Live Master Reference";
    trackStates[(size_t) masterLane].outputRoute = "Reference only";

    masterFile = juce::File (
        json.getProperty ("masterAudio", {}).toString());
    if (masterThumb != nullptr)
        loadThumbnail (*masterThumb, masterFile);

    auto durationFor = [this] (const juce::File& file) -> double
    {
        if (! file.existsAsFile()) return 0.0;
        if (std::unique_ptr<juce::AudioFormatReader> reader {
                formatManager->createReaderFor (file) })
            if (reader->sampleRate > 0.0)
                return (double) reader->lengthInSamples / reader->sampleRate;
        return 0.0;
    };

    auto laneNumber = [] (const juce::String& name) -> int
    {
        if (! name.startsWithIgnoreCase ("Deck ") || name.length() < 6)
            return -1;
        const int i = juce::CharacterFunctions::toUpperCase (name[5]) - 'A';
        return juce::isPositiveAndBelow (i, numLanes) ? i : -1;
    };

    int highestUsedLane = -1;
    int nextAuxLane = 0;
    std::array<bool, numLanes> reservedChannelLanes {};
    // Capture JSON order is not a contract. Reserve every explicit deck slot
    // before assigning mic/input lanes so an input listed first cannot collide
    // with a later Deck A/B lane and silently mix two sources into one editor row.
    for (const auto& laneVar : *lanes)
    {
        const auto type = laneVar.getProperty ("type", {}).toString();
        if (type == "master_reference_lane" || type == "mic_lane")
            continue;
        int lane = (int) laneVar.getProperty ("slotIndex", -1);
        if (! juce::isPositiveAndBelow (lane, numLanes))
            lane = laneNumber (laneVar.getProperty ("name", {}).toString());
        if (juce::isPositiveAndBelow (lane, numLanes))
            reservedChannelLanes[(size_t) lane] = true;
    }
    for (const auto& laneVar : *lanes)
    {
        const auto type = laneVar.getProperty ("type", {}).toString();
        const auto name = laneVar.getProperty ("name", {}).toString();
        if (type == "master_reference_lane")
        {
            if (const auto* automation =
                    laneVar.getProperty ("automationLanes", {}).getArray())
                for (const auto& autoVar : *automation)
                    if (const auto* points =
                            autoVar.getProperty ("points", {}).getArray())
                        for (const auto& point : *points)
                        {
                            const double time = point.getProperty (
                                "timeSeconds", 0.0);
                            const auto parameter = point.getProperty (
                                "parameter", {}).toString();
                            const auto text = point.getProperty (
                                "value", {}).toString();
                            const float value = text.equalsIgnoreCase ("on")
                                                    ? 1.0f
                                                    : text.equalsIgnoreCase ("off")
                                                          ? 0.0f
                                                          : (float) text.getDoubleValue();
                            std::vector<std::pair<double, float>>* destination = nullptr;
                            if (parameter == "master_gain") destination = &capturedMaster.gainDb;
                            else if (parameter == "master_fx_x") destination = &capturedMaster.fxX;
                            else if (parameter == "master_fx_y") destination = &capturedMaster.fxY;
                            else if (parameter == "smart_master_amount") destination = &capturedMaster.smartAmount;
                            else if (parameter == "smart_master_mode") destination = &capturedMaster.smartMode;
                            else if (parameter == "smart_master_on") destination = &capturedMaster.smartOn;
                            else if (parameter == "limiter_ceiling") destination = &capturedMaster.limiterCeilingDb;
                            else if (parameter == "master_bpm") destination = &capturedMaster.tempoBpm;
                            if (destination != nullptr)
                                destination->emplace_back (time, value);
                            if (parameter == "master_clock")     // "<beat> <tempo>"
                            {
                                const double beat = text.getDoubleValue();
                                capturedMaster.clockBeat.emplace_back (time, (float) (beat - std::floor (beat / 4.0) * 4.0));
                                capturedMaster.clockBpm.emplace_back (time, (float) text.fromFirstOccurrenceOf (" ", false, false).getDoubleValue());
                            }
                        }
            const double duration = durationFor (masterFile);
            if (duration > 0.0)
                clips[(size_t) masterLane].push_back (
                    LaneClip { masterFile, duration, 0.0, duration, 0.0,
                               0.0, 0.0, false, "Live master reference" });
            continue;
        }

        int lane = (int) laneVar.getProperty ("slotIndex", -1);
        if (! juce::isPositiveAndBelow (lane, numLanes))
            lane = laneNumber (name);
        if (type == "mic_lane")
        {
            while (nextAuxLane < numLanes
                   && (reservedChannelLanes[(size_t) nextAuxLane]
                       || ! clips[(size_t) nextAuxLane].empty()))
                ++nextAuxLane;
            lane = nextAuxLane;
            if (juce::isPositiveAndBelow (lane, numLanes))
                reservedChannelLanes[(size_t) lane] = true;
        }
        if (! juce::isPositiveAndBelow (lane, numLanes))
            continue;

        const juce::File rendered (
            laneVar.getProperty ("renderedAudio", {}).toString());
        const double duration = durationFor (rendered);
        if (! rendered.existsAsFile() || duration <= 0.0
            || rendered.getSize() <= 1024)
            continue;

        deckFiles[(size_t) lane] = rendered;
        laneDisplayNames[(size_t) lane] =
            type == "mic_lane" ? "INPUT RAW" : stemdeck::displayChannelName (name).toUpperCase();
        trackStates[(size_t) lane].type = (type == "mic_lane" || type == "input_lane")
                                              ? TrackType::LiveInput
                                              : type == "instrument_lane" ? TrackType::Midi
                                              : TrackType::Performance;
        trackStates[(size_t) lane].name = laneDisplayNames[(size_t) lane];
        trackStates[(size_t) lane].inputRoute = (type == "mic_lane" || type == "input_lane")
                                                   ? "Captured input"
                                                   : type == "instrument_lane" ? "Captured MIDI"
                                                   : "Performance capture";
        highestUsedLane = juce::jmax (highestUsedLane, lane);

        if (const auto* clipVars =
                laneVar.getProperty ("clips", {}).getArray())
        {
            for (const auto& clipVar : *clipVars)
            {
                const double start = juce::jlimit (
                    0.0, duration,
                    (double) clipVar.getProperty ("startSeconds", 0.0));
                const double end = juce::jlimit (
                    start, duration,
                    (double) clipVar.getProperty ("endSeconds", duration));
                if (end - start <= 0.001)
                    continue;
                LaneClip clip;
                clip.file = rendered;
                clip.durationSeconds = duration;
                clip.trimStartSeconds = start;
                clip.trimEndSeconds = end;
                clip.timelineStartSeconds = start;
                // Session-captured regions carry the clip's own name ("Song · bar 9")
                // so a take reads as the scenes that were launched, not as one
                // filename repeated.
                const auto sessionLabel = clipVar.getProperty ("label", {}).toString();
                clip.label = type == "mic_lane"
                                 ? juce::String ("Raw input")
                                 : sessionLabel.isNotEmpty()
                                     ? sessionLabel
                                     : juce::File (clipVar.getProperty (
                                           "source", {}).toString())
                                           .getFileNameWithoutExtension();
                const double period = (double) clipVar.getProperty ("loopPeriodSeconds", 0.0);
                if (std::isfinite (period) && period > 0.0)
                {
                    clip.loopPeriodSeconds = period;
                    clip.loopRecordedStartSeconds = start;
                    clip.loopRecordedEndSeconds = end;
                    if (! clip.canLoopExtend())   // switched before one whole cycle: nothing exact to repeat
                        clip.loopPeriodSeconds = 0.0;
                }
                clips[(size_t) lane].push_back (std::move (clip));
            }
        }

        // An Input/instrument lane may have no deck transport events. Its rendered
        // capture is still first-class editable audio. A TRACK deck with no
        // regions never played during the take (Play and Session both cut
        // regions), so its print is silence: do not paint a full-length phantom
        // region over it — that made every idle channel look like a recording.
        if (clips[(size_t) lane].empty() && type != "deck_lane")
            clips[(size_t) lane].push_back (
                LaneClip { rendered, duration, 0.0, duration, 0.0,
                           0.0, 0.0, false, name });

        if (deckThumbs[(size_t) lane] != nullptr)
            loadThumbnail (*deckThumbs[(size_t) lane], rendered);

        std::vector<std::pair<double, float>> performedFader, performedSend;
        // Input/instrument source files are aligned post-FX prints, including
        // built-in voice dynamics. Older captures mislabeled these as pre-FX.
        // Never apply their printed processing or an unused deck bank a second
        // time. Their raw mic safety lane remains separately available.
        const bool reconstructCapturedDsp = type != "input_lane" && type != "instrument_lane"
            && laneVar.getProperty("captureStage",{}).toString()=="pre_fader_pre_insert";
        if (reconstructCapturedDsp)
        if (const auto* automation =
                laneVar.getProperty ("automationLanes", {}).getArray())
        {
            for (const auto& autoVar : *automation)
            {
                const auto laneId = autoVar.getProperty ("id", {}).toString();
                if (laneId == "send")
                {
                    // Mute, solo and the crossfader: folded into the volume curve
                    // below, not shown as a curve of its own.
                    if (const auto* points = autoVar.getProperty ("points", {}).getArray())
                        for (const auto& point : *points)
                            performedSend.emplace_back ((double) point.getProperty ("timeSeconds", 0.0),
                                                        (float) point.getProperty ("value", {}).toString().getDoubleValue());
                    continue;
                }
                AutomationCurve curve;
                curve.label = autoVar.getProperty ("name", {}).toString();
                curve.colour = stemdeck::tokens::c (stemdeck::tokens::autoVolume)
                                   .withRotatedHue (
                                       (float) deckAutomation[(size_t) lane].size()
                                       * 0.13f);
                curve.minValue = 0.0f;
                curve.maxValue = 1.0f;
                const auto id = autoVar.getProperty ("id", {}).toString();
                if (id == "volume") { curve.minValue = -60.0f; curve.maxValue = 12.0f; }
                else if (id == "pitch") { curve.minValue = -12.0f; curve.maxValue = 12.0f; }
                else if (id == "tempo") { curve.minValue = 40.0f; curve.maxValue = 240.0f; }
                else if (id == "eq") { curve.minValue = -24.0f; curve.maxValue = 24.0f; }
                else if (id == "filter") { curve.minValue = -1.0f; curve.maxValue = 1.0f; }

                if (const auto* points =
                        autoVar.getProperty ("points", {}).getArray())
                    for (const auto& point : *points)
                    {
                        const double time = point.getProperty (
                            "timeSeconds", 0.0);
                        const float value = (float) point.getProperty (
                            "value", {}).toString().getDoubleValue();
                        curve.points.emplace_back (time, value);
                        if (id == "fader")
                            performedFader.emplace_back (time, value);
                        else if (id == "eq")
                        {
                            const auto parameter = point.getProperty (
                                "parameter", {}).toString();
                            auto& dsp = capturedDsp[(size_t) lane];
                            if (parameter == "eq_low")
                                dsp.lowDb.emplace_back (time, value);
                            else if (parameter == "eq_mid")
                                dsp.midDb.emplace_back (time, value);
                            else if (parameter == "eq_high")
                                dsp.highDb.emplace_back (time, value);
                        }
                        else if (id == "filter")
                            capturedDsp[(size_t) lane].filter.emplace_back (
                                time, value);
                        else if (id == "effects")
                        {
                            const auto parameter = point.getProperty (
                                "parameter", {}).toString();
                            if (parameter == "reverb_mix")
                                capturedDsp[(size_t) lane].reverbMix.emplace_back (
                                    time, value);
                            else if (parameter == "echo_mix")
                                capturedDsp[(size_t) lane].echoMix.emplace_back (
                                    time, value);
                        }
                    }
                if (! curve.points.empty())
                    deckAutomation[(size_t) lane].push_back (
                        std::move (curve));
            }
        }

        // v3 deck lanes point at a clean pre-fader/pre-insert source. Reconstruct the
        // performed channel gain as editable sample-accurate automation so initial
        // arrangement playback matches the take, while every fader move remains
        // changeable. v2 printed captures deliberately skip this to avoid applying
        // their already-baked fader a second time.
        if (reconstructCapturedDsp)
        {
            auto sortPoints = [] (auto& points)
            {
                std::sort (points.begin(), points.end(),
                           [] (const auto& a, const auto& b)
                           { return a.first < b.first; });
            };
            sortPoints (performedFader);
            std::stable_sort (performedSend.begin(), performedSend.end(),
                              [] (const auto& a, const auto& b) { return a.first < b.first; });
            sortPoints (capturedDsp[(size_t) lane].lowDb);
            sortPoints (capturedDsp[(size_t) lane].midDb);
            sortPoints (capturedDsp[(size_t) lane].highDb);
            sortPoints (capturedDsp[(size_t) lane].filter);
            sortPoints (capturedDsp[(size_t) lane].reverbMix);
            sortPoints (capturedDsp[(size_t) lane].echoMix);

            auto valueAt = [] (const auto& points, double time, float fallback)
            {
                if (points.empty()) return fallback;
                if (time <= points.front().first) return points.front().second;
                if (time >= points.back().first) return points.back().second;
                const auto next = std::lower_bound (
                    points.begin(), points.end(), time,
                    [] (const auto& point, double t)
                    { return point.first < t; });
                const auto& b = *next;
                const auto& a = *(next - 1);
                const double alpha = (time - a.first)
                                   / juce::jmax (1.0e-9, b.first - a.first);
                return (float) juce::jmap (
                    alpha, (double) a.second, (double) b.second);
            };

            // The send changes once per audio block and holds in between: a mute is a
            // step, not a ramp from the last change. Hold each value until 1 ms before
            // the next one.
            std::vector<std::pair<double, float>> sendSteps;
            for (size_t k = 0; k < performedSend.size(); ++k)
            {
                if (k > 0 && performedSend[k].first - 1.0e-3 > performedSend[k - 1].first)
                    sendSteps.emplace_back (performedSend[k].first - 1.0e-3, performedSend[k - 1].second);
                sendSteps.push_back (performedSend[k]);
            }
            std::vector<double> times { 0.0 };
            for (const auto& p : performedFader) times.push_back (p.first);
            for (const auto& p : sendSteps) times.push_back (p.first);
            std::sort (times.begin(), times.end());
            times.erase (std::unique (times.begin(), times.end(),
                                     [] (double a, double b)
                                     { return std::abs (a - b) < 1.0e-9; }),
                         times.end());

            auto& editable = editAuto[(size_t) lane];
            auto& volumePoints = editable.pointsForTarget (volumeAuto);
            volumePoints.clear();
            volumePoints.reserve (times.size());
            for (const double time : times)
            {
                const float fader = juce::jlimit (
                    0.0f, 1.0f, valueAt (performedFader, time, 1.0f));
                const float send = juce::jlimit (0.0f, 1.0f, valueAt (sendSteps, time, 1.0f));
                // The fader is linear (1 = unity); the volume curve is in the gain
                // control's units (0.5 = unity, 1 = x3). Storing the raw fader here
                // played every whole-channel lane 9.5 dB hot at full fader, and a
                // half-down fader at unity, until 2026-12-11.
                volumePoints.emplace_back (
                    time, stemdeck::gainscale::linearToControlNorm (fader * send));
            }
            editable.target = 0;
            editable.visible = ! volumePoints.empty();
        }
    }

    // MIDI intent replaces its instrument print only when it is usable. The
    // printed master remains an independent comparison, never a second voice.
    if (const auto* captures=json.getProperty("midiCapture",{}).getArray())
    for (const auto& capture:*captures)
    {
        const int lane=(int)capture.getProperty("slotIndex",-1);
        if(!juce::isPositiveAndBelow(lane,numLanes))continue;
        MidiClipData midi; midi.active=true;
        midi.samplerFile=juce::File(capture.getProperty("samplerFile",{}).toString());
        midi.rootNote=juce::jlimit(0,127,(int)capture.getProperty("rootNote",60));
        midi.oneShot=(bool)capture.getProperty("oneShot",false);
        if(midi.samplerFile!=juce::File{}&&!midi.samplerFile.existsAsFile())continue;
        if(const auto* notes=capture.getProperty("notes",{}).getArray())
        for(const auto& value:*notes)
        {
            MidiNote n;n.pitch=(int)value.getProperty("pitch",60);n.startBeats=(double)value.getProperty("startBeats",0.0);n.lengthBeats=(double)value.getProperty("lengthBeats",0.0);n.velocity=(int)value.getProperty("velocity",100);n.channel=(int)value.getProperty("channel",1);n.releaseVelocity=(int)value.getProperty("releaseVelocity",0);
            if(n.pitch<0||n.pitch>127||n.channel<1||n.channel>16||!std::isfinite(n.startBeats)||!std::isfinite(n.lengthBeats)||n.startBeats<0||n.lengthBeats<=0)continue;
            n.velocity=juce::jlimit(1,127,n.velocity);n.releaseVelocity=juce::jlimit(0,127,n.releaseVelocity);midi.notes.push_back(n);
        }
        if(midi.notes.empty())continue;
        if(const auto* events=capture.getProperty("expression",{}).getArray())
        for(const auto& value:*events){stemdeck::midi::Expression e{(double)value.getProperty("timeBeats",0.0),(int)value.getProperty("status",0),(int)value.getProperty("data1",0),(int)value.getProperty("data2",0)};if(stemdeck::midi::validExpression(e))midi.expression.push_back(e);}
        const bool printedFallback=(bool)capture.getProperty("usePrintedAudio",false)&&!clips[(size_t)lane].empty();
        midi.usePrintedAudio=printedFallback;midi.active=!printedFallback;
        if(printedFallback)midi.printedFile=deckFiles[(size_t)lane];
        if(!printedFallback){clips[(size_t)lane].clear();deckFiles[(size_t)lane]=juce::File{};}
        capturedDsp[(size_t)lane]={};editAuto[(size_t)lane]={};
        auto importCurve=[&](const char* key,auto& out,float initial){out.emplace_back(0.0,initial);if(const auto* array=capture.getProperty(key,{}).getArray()){out.clear();for(const auto& p:*array){double t=(double)p.getProperty("timeSeconds",0.0);float v=(float)p.getProperty("value",initial);if(std::isfinite(t)&&std::isfinite(v)&&t>=0)out.emplace_back(t,v);}if(out.empty())out.emplace_back(0.0,initial);std::stable_sort(out.begin(),out.end(),[](const auto& a,const auto& b){return a.first<b.first;});}};
        auto& dsp=capturedDsp[(size_t)lane];importCurve("lowAutomation",dsp.lowDb,(float)capture.getProperty("lowDb",0.f));importCurve("midAutomation",dsp.midDb,(float)capture.getProperty("midDb",0.f));importCurve("highAutomation",dsp.highDb,(float)capture.getProperty("highDb",0.f));importCurve("filterAutomation",dsp.filter,(.5f-(float)capture.getProperty("filterControl",.5f))*2.f);
        std::vector<std::pair<double,float>> gains;importCurve("gainAutomation",gains,(float)capture.getProperty("gain",1.f));for(const auto& p:gains)editAuto[(size_t)lane].pointsForTarget(volumeAuto).emplace_back(p.first,stemdeck::gainscale::linearToControlNorm(p.second));
        editAuto[(size_t)lane].visible=true;
        midi.capturedAutomation=midiLaneAutomation(lane);midiClips[(size_t)lane].push_back(std::move(midi));
        if(printedFallback){capturedDsp[(size_t)lane]={};editAuto[(size_t)lane]={};}
        trackStates[(size_t)lane].type=TrackType::Midi;trackStates[(size_t)lane].inputRoute="Captured MIDI";
        if(laneDisplayNames[(size_t)lane].isEmpty()||laneDisplayNames[(size_t)lane].startsWith("Track"))laneDisplayNames[(size_t)lane]="Instrument "+juce::String(lane+1);
        trackStates[(size_t)lane].name=laneDisplayNames[(size_t)lane];highestUsedLane=juce::jmax(highestUsedLane,lane);reservedChannelLanes[(size_t)lane]=true;
    }
    const juce::File sendReturn(json.getProperty("sendReturnFile",{}).toString());
    const double sendDuration=durationFor(sendReturn);
    if(sendDuration>0)
    {
        int lane=0;while(lane<numLanes&&(reservedChannelLanes[(size_t)lane]||!clips[(size_t)lane].empty()||!midiClips[(size_t)lane].empty()))++lane;
        if(lane<numLanes){clips[(size_t)lane].push_back(LaneClip{sendReturn,sendDuration,0.0,sendDuration,0.0,0.0,0.0,false,"Recorded send return"});deckFiles[(size_t)lane]=sendReturn;laneDisplayNames[(size_t)lane]="SEND RETURN";trackStates[(size_t)lane].name="Send return";trackStates[(size_t)lane].type=TrackType::Audio;highestUsedLane=juce::jmax(highestUsedLane,lane);if(deckThumbs[(size_t)lane])loadThumbnail(*deckThumbs[(size_t)lane],sendReturn);}
    }

    auto sortMasterPoints = [] (auto& points)
    {
        std::sort (points.begin(), points.end(),
                   [] (const auto& a, const auto& b)
                   { return a.first < b.first; });
    };
    sortMasterPoints (capturedMaster.gainDb);
    sortMasterPoints (capturedMaster.fxX);
    sortMasterPoints (capturedMaster.fxY);
    sortMasterPoints (capturedMaster.smartAmount);
    sortMasterPoints (capturedMaster.smartMode);
    sortMasterPoints (capturedMaster.smartOn);
    sortMasterPoints (capturedMaster.limiterCeilingDb);
    sortMasterPoints (capturedMaster.tempoBpm);

    if (clips[(size_t) masterLane].empty())
    {
        const double duration = durationFor (masterFile);
        if (duration > 0.0)
            clips[(size_t) masterLane].push_back (
                LaneClip { masterFile, duration, 0.0, duration, 0.0,
                           0.0, 0.0, false, "Live master reference" });
    }

    if (highestUsedLane >= 0)
    {
        setVisibleLanes (highestUsedLane + 1);
    }
    for (int lane = 0; lane < numEditableLanes; ++lane)
        if (! clips[(size_t) lane].empty())
        {
            selectedLane = lane;
            break;
        }
    selectedClip = -1;
    repaint();
    return highestUsedLane >= 0 || ! clips[(size_t) masterLane].empty();
}

void MainPluginEditor::ArrangementRecorderView::updateClipAfterBounce (int laneIndex,
                                                                       const juce::File& newFile,
                                                                       double newDuration)
{
    if (! juce::isPositiveAndBelow (laneIndex, numEditableLanes))
        return;
    // Bounce flattens the lane's clips into one rendered file → collapse to a
    // single clip spanning the whole new file.
    clips[(size_t) laneIndex].assign (1, LaneClip { newFile, newDuration, 0.0, newDuration, 0.0, 0.0, 0.0, false });
    if (laneIndex == masterLane)
    {
        masterFile = newFile;
        if (masterThumb != nullptr)
            loadThumbnail (*masterThumb, newFile);
    }
    else
    {
        deckFiles[(size_t) laneIndex] = newFile;
        if (deckThumbs[(size_t) laneIndex] != nullptr)
            loadThumbnail (*deckThumbs[(size_t) laneIndex], newFile);
    }
    repaint();
}

bool MainPluginEditor::ArrangementRecorderView::materializeLoopExtension (int laneIndex, int clipIndex)
{
    if (formatManager == nullptr || ! juce::isPositiveAndBelow (laneIndex, numEditableLanes)
        || ! juce::isPositiveAndBelow (clipIndex, (int) clips[(size_t) laneIndex].size()))
        return false;
    auto& clip = clips[(size_t) laneIndex][(size_t) clipIndex];
    if (! clip.canLoopExtend() || ! clip.file.existsAsFile())
        return false;

    // The extended region: from the region's in-point through the dragged end.
    // The in-point may have been trimmed later than the performed start; the
    // repeated cycle still comes from the end of what was performed.
    const double regionStart = juce::jlimit (clip.loopRecordedStartSeconds, clip.loopRecordedEndSeconds, clip.trimStartSeconds);
    const double newLength = clip.trimEndSeconds - regionStart;
    if (! stemdeck::loopext::canExtend (clip.loopRecordedStartSeconds, clip.loopRecordedEndSeconds, clip.loopPeriodSeconds)
        || newLength <= 0.0)
        return false;

    const auto dest = clip.file.getParentDirectory().getNonexistentChildFile (
        clip.file.getFileNameWithoutExtension() + "-loop", ".wav", false);
    // The cycle source must be a whole period inside the PERFORMED span, so
    // the writer is given the performed start for its check and the trimmed
    // in-point only for where the copy begins.
    if (! stemdeck::loopext::write (*formatManager, clip.file, regionStart,
                                    clip.loopRecordedEndSeconds, clip.loopPeriodSeconds, newLength, dest))
        return false;

    double written = newLength;
    if (std::unique_ptr<juce::AudioFormatReader> r { formatManager->createReaderFor (dest) })
        if (r->sampleRate > 0.0) written = (double) r->lengthInSamples / r->sampleRate;

    // The region keeps its timeline position; it now plays a file that starts at
    // its in-point and holds every repeat. Further drags repeat the same cycle.
    clip.file = dest;
    clip.durationSeconds = written;
    clip.trimStartSeconds = 0.0;
    clip.trimEndSeconds = written;
    clip.loopRecordedStartSeconds = 0.0;
    clip.loopRecordedEndSeconds = written;
    ensureClipThumb (dest);
    status = "Loop region extended by repeating its last cycle.";
    repaint();
    return true;
}

void MainPluginEditor::ArrangementRecorderView::setDeckAutomation (
    std::array<DeckAutomation, numPerformanceLanes> automation)
{
    for (int lane = 0; lane < numPerformanceLanes; ++lane)
        deckAutomation[(size_t) lane] = std::move (automation[(size_t) lane]);
    repaint();
}

void MainPluginEditor::ArrangementRecorderView::clearArrangement()
{
    mode = Mode::Idle;
    status = "Record a performance or drop audio here to begin arranging.";
    elapsedSeconds = 0.0;
    recordingPath.clear();
    cursorSeconds = 0.0;
    playbackPositionSeconds = -1.0;
    playbackActive = false;
    masterFile = juce::File();
    for (auto& f : deckFiles)
        f = juce::File();
    for (auto& lane : clips)
        lane.clear();
    for (auto& midi : midiClips)
        midi.clear();
    clipThumbs.clear();
    for (auto& curves : deckAutomation)
        curves.clear();
    for (auto& automation : editAuto)
        automation = {};
    for (auto& dsp : capturedDsp)
        dsp = {};
    capturedMaster = {};
    takePerformedBpm = 0.0;
    takeTempoVaried = false;
    laneMuted.fill (false);
    laneSoloed.fill (false);
    laneGainDb.fill (0.0f);
    lanePitch.fill (0);
    for (int lane = 0; lane < numLanes; ++lane)
    {
        trackStates[(size_t) lane] = {};
        trackStates[(size_t) lane].type = lane < numPerformanceLanes
                                               ? TrackType::Performance
                                               : TrackType::Audio;
        trackStates[(size_t) lane].name = defaultTrackName (
            trackStates[(size_t) lane].type, lane + 1);
        laneDisplayNames[(size_t) lane] = trackStates[(size_t) lane].name;
    }
    trackStates[(size_t) masterLane] = {};
    trackStates[(size_t) masterLane].type = TrackType::MasterReference;
    trackStates[(size_t) masterLane].name = "Live Master Reference";
    trackStates[(size_t) masterLane].outputRoute = "Reference only";
    slotStates.fill (SlotState::Idle);
    launcherClipPerLane.fill (-1);
    loopStartSeconds = loopEndSeconds = 0.0;
    loopEnabled = false;
    selectedLane = selectedClip = -1;
    activeDrag = {};
    activeMidiDrag = {};
    pendingEditSnapshot = {};
    undoStack.clear();
    redoStack.clear();
    if (onHistoryCleared) onHistoryCleared();
    dragReadout.clear();
    if (masterThumb != nullptr)
        masterThumb->clear();
    for (auto& thumb : deckThumbs)
        if (thumb != nullptr)
            thumb->clear();
    if (onLaneMixChanged) onLaneMixChanged();
    if (onLoopChanged) onLoopChanged (0.0, 0.0, false);
    repaint();
}
