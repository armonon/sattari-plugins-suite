// MainPluginEditor, part 2 of 2: the ArrangementRecorderView nested class.
// Split out of MainPluginEditor.cpp (which was 6,620 lines) so the arranger and
// the main editor compile as separate translation units. Same class, no
// behaviour change — C++ allows a class's methods to be defined across TUs.
#include "MainPluginEditor.h"
#include "ArrangementComping.h"
#include "MainPluginEditorInternal.h"
#include "GainScale.h"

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
        return "CH " + juce::String::charToString (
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
    mode = Mode::Finished;
    status = "Track ready - drop audio, create a MIDI clip, or choose an input.";
    selectedLane = lane;
    selectedClip = -1;
    commitEdit (std::move (before));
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
    commitEdit (std::move (before));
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
    commitEdit (std::move (before));
    repaint();
}

void MainPluginEditor::ArrangementRecorderView::setTrackInputRoute (int lane,
                                                                    juce::String route)
{
    if (! juce::isPositiveAndBelow (lane, numLanes)) return;
    if (trackStates[(size_t) lane].inputRoute == route) return;
    auto before = captureFullState();
    trackStates[(size_t) lane].inputRoute = std::move (route);
    commitEdit (std::move (before));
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
    commitEdit (std::move (before));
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
    commitEdit (std::move (before));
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
    commitEdit (std::move (before));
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
    laneMuted.fill (false);
    laneSoloed.fill (false);
    laneGainDb.fill (0.0f);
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
    if (root == nullptr || lanes == nullptr
        || ! json.getProperty ("schema", {}).toString().startsWith (
                "SattariStemDeck.arrangement."))
        return false;

    mode = Mode::Finished;
    status = std::move (statusLine);
    selectedLane = selectedClip = -1;
    activeDrag = {};
    undoStack.clear();
    redoStack.clear();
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
    laneMuted.fill (false);
    laneSoloed.fill (false);
    laneGainDb.fill (0.0f);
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
                            if (destination != nullptr)
                                destination->emplace_back (time, value);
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
            type == "mic_lane" ? "INPUT RAW" : name.toUpperCase();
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
                clip.label = type == "mic_lane"
                                 ? "Raw input"
                                 : juce::File (clipVar.getProperty (
                                       "source", {}).toString())
                                       .getFileNameWithoutExtension();
                clips[(size_t) lane].push_back (std::move (clip));
            }
        }

        // An Input/instrument lane may have no deck transport events. Its rendered
        // capture is still first-class editable audio.
        if (clips[(size_t) lane].empty())
            clips[(size_t) lane].push_back (
                LaneClip { rendered, duration, 0.0, duration, 0.0,
                           0.0, 0.0, false, name });

        if (deckThumbs[(size_t) lane] != nullptr)
            loadThumbnail (*deckThumbs[(size_t) lane], rendered);

        std::vector<std::pair<double, float>> performedFader;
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
                AutomationCurve curve;
                curve.label = autoVar.getProperty ("name", {}).toString();
                curve.colour = juce::Colour (0xff67f6d2)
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

            std::vector<double> times { 0.0 };
            for (const auto& p : performedFader) times.push_back (p.first);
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
                volumePoints.emplace_back (
                    time, fader);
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
    laneMuted.fill (false);
    laneSoloed.fill (false);
    laneGainDb.fill (0.0f);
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
    const int headerLane = laneAtY (e.getPosition().y);
    if (e.mods.isPopupMenu()
        && juce::isPositiveAndBelow (headerLane, visibleLanes)
        && e.getPosition().x < laneRects[(size_t) headerLane].getX()
                                      + trackHeaderWidth)
    {
        juce::PopupMenu menu;
        menu.addSectionHeader (trackStates[(size_t) headerLane].name);
        menu.addItem (1, "Remove Track", visibleLanes > 1);
        menu.showMenuAsync (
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
                    commitEdit (captureFullState());   // point delete is undoable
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
            commitEdit (captureFullState());   // snapshot before delete (undoable)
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
                                      : "Deck " + juce::String::charToString ((juce_wchar) ('A' + lane)));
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
            menu.addItem (2, "Reveal source in Finder", sourceFile.existsAsFile());
            if (lane != masterLane)
            {
                menu.addItem (3, "Clear this deck", onClearDeckRequest != nullptr);
                menu.addSeparator();
                juce::PopupMenu copyTo;
                for (int i = 0; i < numLanes; ++i)
                {
                    if (i == lane) continue;
                    copyTo.addItem (100 + i, "Deck " + juce::String::charToString ((juce_wchar) ('A' + i)));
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
                menu.addItem (12, isLocked ? u8 ("\xf0\x9f\x94\x93 Unlock clip") : u8 ("\xf0\x9f\x94\x92 Lock clip"));
                menu.addItem (13, "Follow action...");
            }
            if (lane != masterLane)
            {
                menu.addSeparator();
                menu.addItem (10, u8 ("Launch at next beat  \xe2\x96\xb6"), hasClip);
                menu.addItem (11, "Stop deck && launcher", slotStates[(size_t) lane] != SlotState::Idle);
            }
            menu.addSeparator();
            menu.addItem (4, "Undo", canUndo());
            menu.addItem (5, "Redo", canRedo());

            const juce::Component::SafePointer<ArrangementRecorderView> safeThis (this);
            const double splitTime = timeAtX (lane, e.getPosition().x);
            menu.showMenuAsync (juce::PopupMenu::Options(),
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
                        case 4: self.undo(); break;
                        case 5: self.redo(); break;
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
                                                  : laneDisplayNames[(size_t) selectedLane])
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
                                                   : laneDisplayNames[(size_t) dragGainLane])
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
            clip.trimEndSeconds = juce::jlimit (clip.trimStartSeconds + minClipWidth, total, snapTime (dragStartValue + delta));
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
            commitEdit (std::move (pendingEditSnapshot));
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
            commitEdit (std::move (pendingEditSnapshot));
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
            commitEdit (std::move (pendingEditSnapshot));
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
            commitEdit (std::move (pendingEditSnapshot));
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
            commitEdit (std::move (pendingEditSnapshot));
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
            commitEdit (std::move (pendingEditSnapshot));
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
            commitEdit (std::move (pendingEditSnapshot));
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

void MainPluginEditor::ArrangementRecorderView::loadThumbnail (juce::AudioThumbnail& thumb, const juce::File& file)
{
    thumb.clear();
    if (formatManager == nullptr || ! file.existsAsFile())
        return;
    thumb.setSource (new juce::FileInputSource (file));
}

void MainPluginEditor::ArrangementRecorderView::changeListenerCallback (juce::ChangeBroadcaster*)
{
    auto updateFromThumb = [this] (int laneIndex, juce::AudioThumbnail* thumb)
    {
        if (thumb == nullptr) return;
        const double len = thumb->getTotalLength();
        if (len <= 0.0) return;
        // Only the freshly-loaded single clip (duration still unknown) gets sized;
        // once the user has split/edited, clip durations are already established.
        for (auto& clip : clips[(size_t) laneIndex])
        {
            if (clip.durationSeconds <= 0.0)
            {
                clip.durationSeconds = len;
                if (clip.trimEndSeconds <= 0.0)
                    clip.trimEndSeconds = len;
            }
        }
    };
    for (int i = 0; i < numLanes; ++i)
        updateFromThumb (i, deckThumbs[(size_t) i].get());
    updateFromThumb (masterLane, masterThumb.get());
    repaint();
}

juce::AudioThumbnail* MainPluginEditor::ArrangementRecorderView::thumbForLane (int laneIndex) const
{
    if (laneIndex == masterLane) return masterThumb.get();
    if (juce::isPositiveAndBelow (laneIndex, numLanes)) return deckThumbs[(size_t) laneIndex].get();
    return nullptr;
}

juce::AudioThumbnail* MainPluginEditor::ArrangementRecorderView::thumbForClip (int laneIndex, const LaneClip& clip) const
{
    const auto it = clipThumbs.find (clip.file.getFullPathName());
    if (it != clipThumbs.end())
        return it->second.get();
    return thumbForLane (laneIndex);   // recorded / split clips share the lane thumbnail
}

void MainPluginEditor::ArrangementRecorderView::ensureClipThumb (const juce::File& file)
{
    if (! file.existsAsFile() || formatManager == nullptr || thumbnailCache == nullptr) return;
    const auto key = file.getFullPathName();
    if (clipThumbs.find (key) != clipThumbs.end()) return;
    auto t = std::make_unique<juce::AudioThumbnail> (512, *formatManager, *thumbnailCache);
    t->addChangeListener (this);
    t->setSource (new juce::FileInputSource (file));
    clipThumbs[key] = std::move (t);
}

juce::ValueTree MainPluginEditor::ArrangementRecorderView::toState() const
{
    juce::ValueTree root ("ARRANGEMENT");
    root.setProperty ("schemaVersion", 4, nullptr);
    root.setProperty ("mode", (int) mode, nullptr);
    root.setProperty ("visibleLanes", visibleLanes, nullptr);
    root.setProperty ("overlapMode", (int) overlapMode, nullptr);
    root.setProperty ("snapEnabled", snapEnabled, nullptr);
    root.setProperty ("snapBeatGrid", snapBeatGrid, nullptr);
    root.setProperty ("snapBpm", snapBpm, nullptr);
    root.setProperty ("followPlayback", followPlayback, nullptr);
    root.setProperty ("cursorSeconds", cursorSeconds, nullptr);
    root.setProperty ("loopStart",   loopStartSeconds, nullptr);
    root.setProperty ("loopEnd",     loopEndSeconds,   nullptr);
    root.setProperty ("loopEnabled", loopEnabled,      nullptr);
    for (int lane = 0; lane < numEditableLanes; ++lane)
    {
        juce::ValueTree lt ("LANE");
        lt.setProperty ("index",  lane,                   nullptr);
        lt.setProperty ("role", lane == masterLane ? "master_reference" : "track", nullptr);
        lt.setProperty ("trackType", (int) trackStates[(size_t) lane].type, nullptr);
        lt.setProperty ("name", trackStates[(size_t) lane].name, nullptr);
        lt.setProperty ("inputRoute", trackStates[(size_t) lane].inputRoute, nullptr);
        lt.setProperty ("outputRoute", trackStates[(size_t) lane].outputRoute, nullptr);
        lt.setProperty ("recordArmed", trackStates[(size_t) lane].recordArmed, nullptr);
        lt.setProperty ("monitoring", trackStates[(size_t) lane].monitoring, nullptr);
        lt.setProperty ("muted",  laneMuted[(size_t) lane],  nullptr);
        lt.setProperty ("soloed", laneSoloed[(size_t) lane], nullptr);
        lt.setProperty ("gainDb", (double) laneGainDb[(size_t) lane], nullptr);
        for (const auto& c : clips[(size_t) lane])
        {
            juce::ValueTree ct ("CLIP");
            ct.setProperty ("file",      c.file.getFullPathName(), nullptr);
            ct.setProperty ("dur",       c.durationSeconds,        nullptr);
            ct.setProperty ("trimStart", c.trimStartSeconds,       nullptr);
            ct.setProperty ("trimEnd",   c.trimEndSeconds,         nullptr);
            ct.setProperty ("tlStart",   c.timelineStartSeconds,   nullptr);
            ct.setProperty ("fadeIn",    c.fadeInSeconds,          nullptr);
            ct.setProperty ("fadeOut",   c.fadeOutSeconds,         nullptr);
            ct.setProperty ("label",     c.label,                  nullptr);
            ct.setProperty ("colour",    (int) c.colourArgb,       nullptr);
            if (! c.active)    ct.setProperty ("active", false, nullptr);
            if (std::abs (c.gainDb) > 1.0e-6f)
                               ct.setProperty ("gainDb", (double) c.gainDb, nullptr);
            if (c.locked)      ct.setProperty ("locked",    true,               nullptr);
            if (c.sourceTake >= 0)
                               ct.setProperty ("sourceTake", c.sourceTake,       nullptr);
            if (c.followAction != FollowAction::None)
                               ct.setProperty ("followAct", (int) c.followAction, nullptr);
            if (c.followProbability < 0.999f)
                               ct.setProperty ("followProb", c.followProbability, nullptr);
            lt.appendChild (ct, nullptr);
        }
        for (const auto& mc : midiClips[(size_t) lane])
        {
            juce::ValueTree mt ("MIDICLIP");
            mt.setProperty ("tlStart", mc.timelineStartSeconds, nullptr);
            mt.setProperty ("active", mc.active, nullptr);
            mt.setProperty ("usePrintedAudio", mc.usePrintedAudio, nullptr);
            mt.setProperty ("printedFile", mc.printedFile.getFullPathName(), nullptr);
            juce::ValueTree replay("MIDIREPLAY");
            const auto& replayCurves=mc.capturedAutomation;
            auto saveReplay=[&](const char* name,const auto& points){for(const auto& p:points){juce::ValueTree point(name);point.setProperty("t",p.first,nullptr);point.setProperty("v",p.second,nullptr);replay.appendChild(point,nullptr);}};
            saveReplay("GAIN",replayCurves.gainAutomation);saveReplay("LOW",replayCurves.lowAutomation);saveReplay("MID",replayCurves.midAutomation);saveReplay("HIGH",replayCurves.highAutomation);saveReplay("FILTER",replayCurves.filterAutomation);saveReplay("REVERB",replayCurves.reverbAutomation);saveReplay("ECHO",replayCurves.echoAutomation);mt.appendChild(replay,nullptr);
            mt.setProperty ("samplerFile", mc.samplerFile.getFullPathName(), nullptr);
            mt.setProperty ("rootNote", mc.rootNote, nullptr);
            mt.setProperty ("oneShot", mc.oneShot, nullptr);
            for (const auto& e : mc.expression) mt.appendChild (stemdeck::midi::expressionState(e), nullptr);
            for (const auto& nn : mc.notes)
            {
                juce::ValueTree nt ("MNOTE");
                nt.setProperty ("pitch", nn.pitch,       nullptr);
                nt.setProperty ("start", nn.startBeats,  nullptr);
                nt.setProperty ("len",   nn.lengthBeats, nullptr);
                nt.setProperty ("vel",   nn.velocity,    nullptr);
                nt.setProperty ("channel", nn.channel, nullptr);
                nt.setProperty ("releaseVelocity", nn.releaseVelocity, nullptr);
                mt.appendChild (nt, nullptr);
            }
            lt.appendChild (mt, nullptr);
        }
        if (lane < numLanes
            && (! editAuto[(size_t) lane].empty()
                || editAuto[(size_t) lane].visible
                || editAuto[(size_t) lane].target != 0))
        {
            juce::ValueTree at ("EDITAUTO");
            at.setProperty ("target",  editAuto[(size_t) lane].target,  nullptr);
            at.setProperty ("visible", editAuto[(size_t) lane].visible, nullptr);
            for (int target = 0; target < numAutoTargets; ++target)
                for (const auto& [t, v] : editAuto[(size_t) lane].pointsForTarget (target))
                {
                    juce::ValueTree pt ("AP");
                    pt.setProperty ("target", target, nullptr);
                    pt.setProperty ("t", t, nullptr);
                    pt.setProperty ("v", (double) v, nullptr);
                    at.appendChild (pt, nullptr);
                }
            lt.appendChild (at, nullptr);
        }
        if (lane < numLanes)
        {
            const auto& dsp = capturedDsp[(size_t) lane];
            auto appendDsp = [&lt] (
                juce::StringRef parameter,
                const std::vector<std::pair<double, float>>& points)
            {
                if (points.empty()) return;
                juce::ValueTree automation ("DSPAUTO");
                automation.setProperty (
                    "parameter", juce::String (parameter), nullptr);
                for (const auto& [time, value] : points)
                {
                    juce::ValueTree point ("AP");
                    point.setProperty ("t", time, nullptr);
                    point.setProperty ("v", (double) value, nullptr);
                    automation.appendChild (point, nullptr);
                }
                lt.appendChild (automation, nullptr);
            };
            appendDsp ("eq_low", dsp.lowDb);
            appendDsp ("eq_mid", dsp.midDb);
            appendDsp ("eq_high", dsp.highDb);
            appendDsp ("filter", dsp.filter);
            appendDsp ("reverb_mix", dsp.reverbMix);
            appendDsp ("echo_mix", dsp.echoMix);
        }
        root.appendChild (lt, nullptr);
    }
    if (! capturedMaster.empty())
    {
        juce::ValueTree masterAutomation ("MASTERAUTO");
        auto append = [&masterAutomation] (
            juce::StringRef parameter,
            const std::vector<std::pair<double, float>>& points)
        {
            if (points.empty()) return;
            juce::ValueTree lane ("PARAM");
            lane.setProperty ("id", juce::String (parameter), nullptr);
            for (const auto& [time, value] : points)
            {
                juce::ValueTree point ("AP");
                point.setProperty ("t", time, nullptr);
                point.setProperty ("v", (double) value, nullptr);
                lane.appendChild (point, nullptr);
            }
            masterAutomation.appendChild (lane, nullptr);
        };
        append ("gain", capturedMaster.gainDb);
        append ("fx_x", capturedMaster.fxX);
        append ("fx_y", capturedMaster.fxY);
        append ("smart_amount", capturedMaster.smartAmount);
        append ("smart_mode", capturedMaster.smartMode);
        append ("smart_on", capturedMaster.smartOn);
        append ("limiter", capturedMaster.limiterCeilingDb);
        root.appendChild (masterAutomation, nullptr);
    }
    return root;
}

void MainPluginEditor::ArrangementRecorderView::fromState (const juce::ValueTree& root)
{
    if (! root.hasType ("ARRANGEMENT")) return;
    for (auto& v : clips) v.clear();
    for (auto& m : midiClips) m = {};
    for (auto& file : deckFiles) file = juce::File();
    masterFile = juce::File();
    clipThumbs.clear();
    if (masterThumb != nullptr) masterThumb->clear();
    for (auto& thumb : deckThumbs)
        if (thumb != nullptr) thumb->clear();
    laneMuted.fill (false);
    laneSoloed.fill (false);
    laneGainDb.fill (0.0f);
    slotStates.fill (SlotState::Idle);
    launcherClipPerLane.fill (-1);
    for (auto& automation : editAuto) automation = {};
    for (auto& dsp : capturedDsp) dsp = {};
    capturedMaster = {};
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

    const auto finiteOr = [] (double value, double fallback)
    {
        return std::isfinite (value) ? value : fallback;
    };
    setVisibleLanes (juce::jlimit (
        1, numLanes, (int) root.getProperty ("visibleLanes", numLanes)));
    overlapMode = (OverlapMode) juce::jlimit (
        0, (int) OverlapMode::Replace,
        (int) root.getProperty ("overlapMode", (int) OverlapMode::Keep));
    snapEnabled = (bool) root.getProperty ("snapEnabled", false);
    snapBeatGrid = juce::jlimit (
        1.0 / 64.0, 64.0,
        finiteOr ((double) root.getProperty ("snapBeatGrid", 0.25), 0.25));
    snapBpm = juce::jlimit (
        20.0, 400.0,
        finiteOr ((double) root.getProperty ("snapBpm", 120.0), 120.0));
    followPlayback = (bool) root.getProperty ("followPlayback", true);
    cursorSeconds = juce::jmax (
        0.0, finiteOr ((double) root.getProperty ("cursorSeconds", 0.0), 0.0));
    loopStartSeconds = juce::jmax (
        0.0, finiteOr ((double) root.getProperty ("loopStart", 0.0), 0.0));
    loopEndSeconds = juce::jmax (
        loopStartSeconds,
        finiteOr ((double) root.getProperty ("loopEnd", 0.0), 0.0));
    loopEnabled = (bool) root.getProperty ("loopEnabled", false)
               && loopEndSeconds - loopStartSeconds > 1.0e-4;

    if (const auto masterAutomation = root.getChildWithName ("MASTERAUTO");
        masterAutomation.isValid())
        for (int parameter = 0; parameter < masterAutomation.getNumChildren(); ++parameter)
        {
            const auto lane = masterAutomation.getChild (parameter);
            if (! lane.hasType ("PARAM")) continue;
            const auto id = lane.getProperty ("id").toString();
            std::vector<std::pair<double, float>>* destination = nullptr;
            if (id == "gain") destination = &capturedMaster.gainDb;
            else if (id == "fx_x") destination = &capturedMaster.fxX;
            else if (id == "fx_y") destination = &capturedMaster.fxY;
            else if (id == "smart_amount") destination = &capturedMaster.smartAmount;
            else if (id == "smart_mode") destination = &capturedMaster.smartMode;
            else if (id == "smart_on") destination = &capturedMaster.smartOn;
            else if (id == "limiter") destination = &capturedMaster.limiterCeilingDb;
            if (destination == nullptr) continue;
            for (int point = 0; point < lane.getNumChildren(); ++point)
            {
                const auto value = lane.getChild (point);
                if (value.hasType ("AP"))
                    destination->emplace_back (
                        (double) value.getProperty ("t", 0.0),
                        (float) (double) value.getProperty ("v", 0.0));
            }
        }

    const auto sanitisePoints = [] (
        std::vector<std::pair<double, float>>& points,
        float minimum, float maximum)
    {
        std::erase_if (points, [] (const auto& point)
        {
            return ! std::isfinite (point.first)
                || ! std::isfinite ((double) point.second);
        });
        for (auto& point : points)
        {
            point.first = juce::jmax (0.0, point.first);
            point.second = juce::jlimit (minimum, maximum, point.second);
        }
        std::stable_sort (
            points.begin(), points.end(),
            [] (const auto& left, const auto& right)
            { return left.first < right.first; });
    };
    sanitisePoints (capturedMaster.gainDb, -60.0f, 12.0f);
    sanitisePoints (capturedMaster.fxX, 0.0f, 1.0f);
    sanitisePoints (capturedMaster.fxY, 0.0f, 1.0f);
    sanitisePoints (capturedMaster.smartAmount, 0.0f, 1.0f);
    sanitisePoints (capturedMaster.smartMode, 0.0f, 8.0f);
    sanitisePoints (capturedMaster.smartOn, 0.0f, 1.0f);
    sanitisePoints (capturedMaster.limiterCeilingDb, -24.0f, 0.0f);

    const int schemaVersion = juce::jmax (
        1, (int) root.getProperty ("schemaVersion", 3));
    bool anyClip = false;
    for (int i = 0; i < root.getNumChildren(); ++i)
    {
        const auto lt = root.getChild (i);
        if (! lt.hasType ("LANE")) continue;
        const int savedLane = (int) lt.getProperty ("index", -1);
        const bool legacyMaster = schemaVersion < 4
                               && savedLane == numPerformanceLanes;
        const int lane = legacyMaster ? masterLane : savedLane;
        if (! juce::isPositiveAndBelow (lane, numEditableLanes)) continue;
        auto& track = trackStates[(size_t) lane];
        const int defaultType = lane == masterLane ? (int) TrackType::MasterReference
                              : lane < numPerformanceLanes ? (int) TrackType::Performance
                              : (int) TrackType::Audio;
        track.type = (TrackType) juce::jlimit (
            0, (int) TrackType::MasterReference,
            (int) lt.getProperty ("trackType", defaultType));
        track.name = lt.getProperty (
            "name", lane == masterLane ? juce::String ("Live Master Reference")
                                        : defaultTrackName (track.type, lane + 1)).toString();
        track.inputRoute = lt.getProperty ("inputRoute", "None").toString();
        track.outputRoute = lt.getProperty (
            "outputRoute", lane == masterLane ? "Reference only" : "Master").toString();
        track.recordArmed = (bool) lt.getProperty ("recordArmed", false);
        track.monitoring = (bool) lt.getProperty ("monitoring", false);
        if (lane < numLanes)
            laneDisplayNames[(size_t) lane] = track.name;
        laneMuted[(size_t) lane]  = lt.getProperty ("muted",  false);
        laneSoloed[(size_t) lane] = lt.getProperty ("soloed", false);
        laneGainDb[(size_t) lane] = juce::jlimit (
            stemdeck::gainscale::kMinDb, stemdeck::gainscale::kMaxDb,
            (float) finiteOr ((double) lt.getProperty ("gainDb", 0.0), 0.0));
        for (int j = 0; j < lt.getNumChildren(); ++j)
        {
            const auto ct = lt.getChild (j);
            if (! ct.hasType ("CLIP")) continue;
            LaneClip c;
            c.file                 = juce::File (ct.getProperty ("file").toString());
            c.durationSeconds = juce::jmax (
                0.0, finiteOr ((double) ct.getProperty ("dur", 0.0), 0.0));
            if (c.durationSeconds <= 0.0)
                continue;
            c.trimStartSeconds = juce::jlimit (
                0.0, c.durationSeconds,
                finiteOr ((double) ct.getProperty ("trimStart", 0.0), 0.0));
            c.trimEndSeconds = juce::jlimit (
                c.trimStartSeconds, c.durationSeconds,
                finiteOr ((double) ct.getProperty (
                    "trimEnd", c.durationSeconds), c.durationSeconds));
            if (c.trimEndSeconds - c.trimStartSeconds <= 1.0e-4)
                continue;
            c.timelineStartSeconds = juce::jmax (
                0.0, finiteOr ((double) ct.getProperty ("tlStart", 0.0), 0.0));
            const double clipLength = c.lengthSeconds();
            c.fadeInSeconds = juce::jlimit (
                0.0, clipLength,
                finiteOr ((double) ct.getProperty ("fadeIn", 0.0), 0.0));
            c.fadeOutSeconds = juce::jlimit (
                0.0, juce::jmax (0.0, clipLength - c.fadeInSeconds),
                finiteOr ((double) ct.getProperty ("fadeOut", 0.0), 0.0));
            c.label                = ct.getProperty ("label").toString();
            c.colourArgb           = (juce::uint32) (int) ct.getProperty ("colour", 0);
            c.locked               = (bool) ct.getProperty ("locked", false);
            c.sourceTake = juce::jmax (-1, (int) ct.getProperty ("sourceTake", -1));
            c.followAction = (FollowAction) juce::jlimit (
                0, (int) FollowAction::Stop,
                (int) ct.getProperty ("followAct", 0));
            c.followProbability = juce::jlimit (
                0.0f, 1.0f,
                (float) finiteOr (
                    (double) ct.getProperty ("followProb", 1.0f), 1.0));
            c.active = (bool) ct.getProperty ("active", true);
            c.gainDb = juce::jlimit (-60.0f, 12.0f,
                (float) finiteOr ((double) ct.getProperty ("gainDb", 0.0), 0.0));
            ensureClipThumb (c.file);
            clips[(size_t) lane].push_back (c);
            if (lane < numLanes && deckFiles[(size_t) lane] == juce::File())
                deckFiles[(size_t) lane] = c.file;
            if (lane == masterLane && masterFile == juce::File())
                masterFile = c.file;
            anyClip = true;
        }
        for (int kc = 0; kc < lt.getNumChildren(); ++kc)
        {
            const auto mt = lt.getChild (kc);
            if (! mt.hasType ("MIDICLIP")) continue;
            MidiClipData mc;
            mc.active = (bool)mt.getProperty("active",true);
            mc.usePrintedAudio=(bool)mt.getProperty("usePrintedAudio",false);
            mc.printedFile=juce::File(mt.getProperty("printedFile",{}).toString());
            auto& replay=mc.capturedAutomation;replay.lane=lane;
            for(const auto point:mt.getChildWithName("MIDIREPLAY"))
            {double t=(double)point.getProperty("t",0.0);float v=(float)point.getProperty("v",0.f);if(!std::isfinite(t)||!std::isfinite(v)||t<0)continue;
             auto* dest=point.hasType("GAIN")?&replay.gainAutomation:point.hasType("LOW")?&replay.lowAutomation:point.hasType("MID")?&replay.midAutomation:point.hasType("HIGH")?&replay.highAutomation:point.hasType("FILTER")?&replay.filterAutomation:point.hasType("REVERB")?&replay.reverbAutomation:point.hasType("ECHO")?&replay.echoAutomation:nullptr;if(dest)dest->emplace_back(t,v);}
            mc.timelineStartSeconds = juce::jmax (
                0.0, finiteOr ((double) mt.getProperty ("tlStart", 0.0), 0.0));
            mc.samplerFile = juce::File(mt.getProperty("samplerFile", {}).toString());
            mc.rootNote = juce::jlimit(0,127,(int)mt.getProperty("rootNote",60));
            mc.oneShot = (bool)mt.getProperty("oneShot",false);
            for (int k = 0; k < mt.getNumChildren(); ++k)
            {
                const auto nt = mt.getChild (k);
                if (nt.hasType("EXPRESSION"))
                {auto e=stemdeck::midi::expressionFromState(nt);if(stemdeck::midi::validExpression(e))mc.expression.push_back(e);continue;}
                if (! nt.hasType ("MNOTE")) continue;
                MidiNote nn;
                nn.pitch = juce::jlimit (
                    0, 127, (int) nt.getProperty ("pitch", 60));
                nn.startBeats = juce::jmax (
                    0.0, finiteOr ((double) nt.getProperty ("start", 0.0), 0.0));
                nn.lengthBeats = juce::jmax (
                    1.0 / 960.0,
                    finiteOr ((double) nt.getProperty ("len", 1.0), 1.0));
                nn.velocity = juce::jlimit (
                    1, 127, (int) nt.getProperty ("vel", 100));
                nn.channel = juce::jlimit(1,16,(int)nt.getProperty("channel",1));
                nn.releaseVelocity = juce::jlimit(0,127,(int)nt.getProperty("releaseVelocity",0));
                mc.notes.push_back (nn);
            }
            midiClips[(size_t) lane].push_back (std::move (mc));
            anyClip = true;
        }
        if (lane < numLanes)
        {
            const auto at = lt.getChildWithName ("EDITAUTO");
            auto& a = editAuto[(size_t) lane];
            a.curves = {};
            if (at.isValid())
            {
                a.target  = juce::jlimit (0, numAutoTargets - 1, (int) at.getProperty ("target", 0));
                a.visible = (bool) at.getProperty ("visible", false);
                for (int kp = 0; kp < at.getNumChildren(); ++kp)
                {
                    const auto pt = at.getChild (kp);
                    if (pt.hasType ("AP"))
                    {
                        // Schema v2 AP nodes had no target and belonged to the
                        // selected curve. Preserve those sessions losslessly.
                        const int pointTarget = juce::jlimit (
                            0, numAutoTargets - 1,
                            (int) pt.getProperty ("target", a.target));
                        a.pointsForTarget (pointTarget).emplace_back (
                            (double) pt.getProperty ("t", 0.0),
                            (float) (double) pt.getProperty ("v", 0.0));
                    }
                }
                for (auto& curve : a.curves)
                    sanitisePoints (curve, 0.0f, 1.0f);
            }
            else
            {
                a.visible = false;
            }

            auto& dsp = capturedDsp[(size_t) lane];
            for (int child = 0; child < lt.getNumChildren(); ++child)
            {
                const auto automation = lt.getChild (child);
                if (! automation.hasType ("DSPAUTO")) continue;
                const auto parameter =
                    automation.getProperty ("parameter").toString();
                std::vector<std::pair<double, float>>* destination = nullptr;
                if (parameter == "eq_low") destination = &dsp.lowDb;
                else if (parameter == "eq_mid") destination = &dsp.midDb;
                else if (parameter == "eq_high") destination = &dsp.highDb;
                else if (parameter == "filter") destination = &dsp.filter;
                else if (parameter == "reverb_mix") destination = &dsp.reverbMix;
                else if (parameter == "echo_mix") destination = &dsp.echoMix;
                if (destination == nullptr) continue;
                for (int point = 0;
                     point < automation.getNumChildren(); ++point)
                {
                    const auto value = automation.getChild (point);
                    if (value.hasType ("AP"))
                        destination->emplace_back (
                            (double) value.getProperty ("t", 0.0),
                            (float) (double) value.getProperty ("v", 0.0));
                }
                std::sort (
                    destination->begin(), destination->end(),
                    [] (const auto& left, const auto& right)
                    { return left.first < right.first; });
            }
            sanitisePoints (dsp.lowDb, -24.0f, 24.0f);
            sanitisePoints (dsp.midDb, -24.0f, 24.0f);
            sanitisePoints (dsp.highDb, -24.0f, 24.0f);
            sanitisePoints (dsp.filter, -1.0f, 1.0f);
            sanitisePoints (dsp.reverbMix, 0.0f, 1.0f);
            sanitisePoints (dsp.echoMix, 0.0f, 1.0f);
        }
    }
    const bool hasCreatedTracks = schemaVersion >= 4
                               && (int) root.getProperty ("visibleLanes", 1) > 0;
    if (root.hasProperty ("mode"))
    {
        const auto savedMode = (Mode) juce::jlimit (
            (int) Mode::Idle, (int) Mode::Finished,
            (int) root.getProperty ("mode", (int) Mode::Idle));
        // A persisted recording can never be resumed safely after relaunch.
        mode = savedMode == Mode::Idle && ! anyClip ? Mode::Idle
                                                    : Mode::Finished;
    }
    else
    {
        mode = (anyClip || hasCreatedTracks) ? Mode::Finished : Mode::Idle;
    }
    undoStack.clear();
    redoStack.clear();
    selectedLane = -1;
    if (mode == Mode::Finished)
        for (int lane = 0; lane < numEditableLanes; ++lane)
            if (! clips[(size_t) lane].empty()
                || ! midiClips[(size_t) lane].empty())
            {
                selectedLane = lane;
                break;
            }
    if (selectedLane < 0 && mode == Mode::Finished)
        selectedLane = 0;
    selectedClip = -1;
    if (onLaneMixChanged) onLaneMixChanged();
    if (onLoopChanged) onLoopChanged (
        loopStartSeconds, loopEndSeconds, loopEnabled);
    repaint();
}

int MainPluginEditor::ArrangementRecorderView::laneAtY (int y) const
{
    for (int i = 0; i < numEditableLanes; ++i)
        if (y >= laneRects[(size_t) i].getY() && y < laneRects[(size_t) i].getBottom())
            return i;
    return -1;
}

// ── Per-lane MIDI clips (multiple per lane, draggable) ─────────────────────────
double MainPluginEditor::ArrangementRecorderView::midiClipStart (int lane, int idx) const noexcept
{
    if (! juce::isPositiveAndBelow (lane, numEditableLanes)) return 0.0;
    if (! juce::isPositiveAndBelow (idx, (int) midiClips[(size_t) lane].size())) return 0.0;
    return midiClips[(size_t) lane][(size_t) idx].timelineStartSeconds;
}

const std::vector<MainPluginEditor::ArrangementRecorderView::MidiNote>&
MainPluginEditor::ArrangementRecorderView::midiClipNotes (int lane, int idx) const
{
    static const std::vector<MidiNote> empty;
    if (! juce::isPositiveAndBelow (lane, numEditableLanes)) return empty;
    if (! juce::isPositiveAndBelow (idx, (int) midiClips[(size_t) lane].size())) return empty;
    return midiClips[(size_t) lane][(size_t) idx].notes;
}

int MainPluginEditor::ArrangementRecorderView::addMidiClip (int lane, double timeSec)
{
    if (! juce::isPositiveAndBelow (lane, numEditableLanes)) return -1;
    auto before = captureFullState();
    MidiClipData mc;
    mc.active = true;
    mc.timelineStartSeconds = juce::jmax (0.0, snapTime (timeSec));
    midiClips[(size_t) lane].push_back (std::move (mc));
    mode = Mode::Finished;
    commitEdit (std::move (before));
    repaint();
    return (int) midiClips[(size_t) lane].size() - 1;
}

void MainPluginEditor::ArrangementRecorderView::setMidiClipNotes (int lane, int idx, std::vector<MidiNote> notes)
{
    if (! juce::isPositiveAndBelow (lane, numEditableLanes)) return;
    if (! juce::isPositiveAndBelow (idx, (int) midiClips[(size_t) lane].size())) return;
    const auto& existing = midiClips[(size_t) lane][(size_t) idx].notes;
    const bool unchanged = existing.size() == notes.size()
        && std::equal (existing.begin(), existing.end(), notes.begin(),
            [] (const MidiNote& left, const MidiNote& right)
            {
                return left.pitch == right.pitch
                    && std::abs (left.startBeats - right.startBeats) < 1.0e-9
                    && std::abs (left.lengthBeats - right.lengthBeats) < 1.0e-9
                    && left.velocity == right.velocity && left.channel == right.channel
                    && left.releaseVelocity == right.releaseVelocity;
            });
    if (unchanged) return;
    auto before = captureFullState();
    activateMidiClip(lane,idx);
    midiClips[(size_t) lane][(size_t) idx].notes = std::move (notes);
    commitEdit (std::move (before));
    repaint();
}

void MainPluginEditor::ArrangementRecorderView::setMidiClipData(int lane,int index,MidiClipData data)
{
    if(!midiClipData(lane,index))return;auto before=captureFullState();midiClips[(size_t)lane][(size_t)index]=std::move(data);commitEdit(std::move(before));repaint();
}

bool MainPluginEditor::ArrangementRecorderView::activateMidiClip(int lane,int index)
{
    if(!midiClipData(lane,index))return false;auto& clip=midiClips[(size_t)lane][(size_t)index];const bool changed=!clip.active||clip.usePrintedAudio;clip.active=true;
    if(clip.usePrintedAudio)
    {for(auto& audio:clips[(size_t)lane])if(clip.printedFile==juce::File{}||audio.file==clip.printedFile)audio.active=false;const auto& a=clip.capturedAutomation;auto& d=capturedDsp[(size_t)lane];d.lowDb=a.lowAutomation;d.midDb=a.midAutomation;d.highDb=a.highAutomation;d.filter=a.filterAutomation;d.reverbMix=a.reverbAutomation;d.echoMix=a.echoAutomation;
     auto& points=editAuto[(size_t)lane].pointsForTarget(volumeAuto);points.clear();for(const auto& p:a.gainAutomation)points.emplace_back(p.first,stemdeck::gainscale::linearToControlNorm(p.second));clip.usePrintedAudio=false;}
    return changed;
}

MidiClipPlayer::LaneAutomation MainPluginEditor::ArrangementRecorderView::midiLaneAutomation(int lane) const
{
    MidiClipPlayer::LaneAutomation result;result.lane=lane;
    if(!juce::isPositiveAndBelow(lane,numLanes))return result;
    const auto& dsp=capturedDsp[(size_t)lane];result.lowAutomation=dsp.lowDb;result.midAutomation=dsp.midDb;result.highAutomation=dsp.highDb;result.filterAutomation=dsp.filter;result.reverbAutomation=dsp.reverbMix;result.echoAutomation=dsp.echoMix;
    const auto& curves=editAuto[(size_t)lane].curves;
    auto convert=[&](int target,auto& destination,auto map){if(curves[(size_t)target].empty())return;destination.clear();for(const auto& p:curves[(size_t)target])destination.emplace_back(p.first,map(p.second));};
    auto eq=[](float value){return stemdeck::gainscale::normToBipolarDb(value,-24.f,24.f);};auto identity=[](float value){return juce::jlimit(0.f,1.f,value);};
    convert(volumeAuto,result.gainAutomation,stemdeck::gainscale::controlNormToLinear);convert(lowAuto,result.lowAutomation,eq);convert(midAuto,result.midAutomation,eq);convert(highAuto,result.highAutomation,eq);convert(filterAuto,result.filterAutomation,[](float value){return juce::jmap(value,-1.f,1.f);});convert(reverbAuto,result.reverbAutomation,identity);convert(echoAuto,result.echoAutomation,identity);return result;
}

MainPluginEditor::ArrangementRecorderView::MidiRef
MainPluginEditor::ArrangementRecorderView::midiClipAt (juce::Point<int> p) const
{
    const int lane = laneAtY (p.y);
    if (! juce::isPositiveAndBelow (lane, numEditableLanes)) return {};
    const double bpm = juce::jlimit (40.0, 240.0, snapBpm > 0.0 ? snapBpm : 120.0);
    const double spb = 60.0 / bpm;
    const int labelWidth = trackHeaderWidth;
    const auto track = laneRects[(size_t) lane].withTrimmedLeft (labelWidth).reduced (4, 3);
    const auto& vec = midiClips[(size_t) lane];
    for (int ci = (int) vec.size() - 1; ci >= 0; --ci)   // topmost (last drawn) first
    {
        const auto& mc = vec[(size_t) ci];
        double lenBeats = 4.0;
        for (const auto& nn : mc.notes) lenBeats = juce::jmax (lenBeats, nn.startBeats + nn.lengthBeats);
        const int x0 = timeToXIn (track, mc.timelineStartSeconds);
        const int x1 = juce::jmax (x0 + 8, timeToXIn (track, mc.timelineStartSeconds + lenBeats * spb));
        if (p.x >= x0 && p.x <= x1) return { lane, ci };
    }
    return {};
}

void MainPluginEditor::ArrangementRecorderView::mouseDoubleClick (const juce::MouseEvent& e)
{
    if (inspectorGainTrackRect.expanded (14, 5).contains (e.getPosition())
        && juce::isPositiveAndBelow (selectedLane, numEditableLanes))
    {
        setLaneGainDb (selectedLane, 0.0f);
        return;
    }

    for (int lane = 0; lane < numEditableLanes; ++lane)
        if (gainSliderRects[(size_t) lane].contains (e.getPosition()))
        {
            setLaneGainDb (lane, 0.0f);
            return;
        }

    const auto ref = midiClipAt (e.getPosition());
    if (ref.valid()) { if (onEditMidiClip) onEditMidiClip (ref.lane, ref.clip); return; }

    const int lane = laneAtY (e.getPosition().y);
    if (lane < 0) return;
    const int labelWidth = trackHeaderWidth;
    const auto hit = hitTestAt (e.getPosition());
    if (hit.clip < 0
        && trackStates[(size_t) lane].type == TrackType::Midi
        && e.getPosition().x > laneRects[(size_t) lane].getX() + labelWidth)
    {
        const double t = juce::jlimit (0.0, timelineContentSeconds(), xToTimeIn (timelineMapRect, e.getPosition().x));
        const int idx = addMidiClip (lane, t);
        if (idx >= 0 && onEditMidiClip) onEditMidiClip (lane, idx);
    }
}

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
    else if (! e.mods.isShiftDown() && visibleLanes > lanesPerPage)
    {
        const int direction = wheel.deltaY > 0.0f ? -1 : 1;
        firstVisibleLane = juce::jlimit (
            0, juce::jmax (0, visibleLanes - lanesPerPage),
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

void MainPluginEditor::ArrangementRecorderView::paint (juce::Graphics& g)
{
    namespace T = stemdeck::tokens;
    // The live recorder/editor is a separate surface from ArrangementView.
    // Both must use the same palette; changing only the latter leaves Replay
    // looking like a different application.
    constexpr auto kAccent = T::selected, kAccentViolet = T::effects;
    constexpr auto kDanger = T::meterHot, kHairline = T::borderFaint;
    constexpr auto kPanelDeep = T::bgWell, kTextPrimary = T::fgPrimary;
    constexpr auto kTextMuted = T::fgTertiary, kTextFaint = T::fgMuted;
    const auto bounds = getLocalBounds().toFloat();

    // Neutral, low-glare DAW canvas: dense enough for long sessions while the
    // clips and performance state carry the colour.
    const auto panelBase = T::c (T::bgPanel);
    g.setColour (panelBase);
    g.fillRoundedRectangle (bounds, 7.0f);

    juce::Colour accent;
    juce::String modeLabel;
    switch (mode)
    {
        case Mode::Recording: accent = juce::Colour (kDanger);     modeLabel = "RECORDING";  break;
        case Mode::Finished:  accent = juce::Colour (kAccent);     modeLabel = "ARRANGEMENT"; break;
        case Mode::Idle:      accent = juce::Colour (kTextMuted);  modeLabel = "READY";       break;
    }
    g.setColour (accent.withAlpha (0.55f));
    g.drawRoundedRectangle (bounds.reduced (0.75f), 7.0f, 1.0f);

    auto area = getLocalBounds().reduced (8, 7);

    // Pulsebox's most useful structural idea is a stable tool rail plus a
    // contextual inspector around one continuous timeline. Keep both adaptive:
    // the timeline gets the full component on compact windows.
    const bool showToolRail = getWidth() >= 760;
    const bool showInspector = getWidth() >= 1320 && getHeight() >= 500;
    toolRailBounds = showToolRail ? area.removeFromLeft (42) : juce::Rectangle<int>();
    if (showToolRail) area.removeFromLeft (5);
    inspectorBounds = showInspector ? area.removeFromRight (244) : juce::Rectangle<int>();
    if (showInspector) area.removeFromRight (5);

    if (! toolRailBounds.isEmpty())
    {
        g.setColour (T::c (T::bgWell));
        g.fillRoundedRectangle (toolRailBounds.toFloat(), 6.0f);
        g.setColour (juce::Colour (kHairline).withAlpha (0.72f));
        g.drawRoundedRectangle (toolRailBounds.toFloat().reduced (0.5f), 6.0f, 1.0f);

        bool anyAutomation = false;
        for (int i = 0; i < visibleLanes; ++i)
            anyAutomation = anyAutomation || editAuto[(size_t) i].visible;
        const std::array<bool, 5> active {{ ! razorMode && ! anyAutomation,
                                            razorMode, anyAutomation, false, false }};
        int y = toolRailBounds.getY() + 10;
        for (int i = 0; i < 5; ++i)
        {
            if (i == 3) y += 10;
            auto button = juce::Rectangle<int> (toolRailBounds.getX() + 4, y,
                                                 toolRailBounds.getWidth() - 8, 34);
            toolRailButtonRects[(size_t) i] = button;
            if (active[(size_t) i])
            {
                g.setColour (T::c (T::bgControl));
                g.fillRoundedRectangle (button.toFloat(), 6.0f);
                g.setColour (juce::Colour (kAccent));
                g.fillRoundedRectangle ((float) button.getX(), (float) button.getY() + 4.0f,
                                        2.0f, (float) button.getHeight() - 8.0f, 1.0f);
            }

            const auto icon = button.toFloat().reduced (9.0f);
            g.setColour ((active[(size_t) i] ? juce::Colours::white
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
            y += 40;
        }
    }
    else
        toolRailButtonRects.fill ({});

    if (! inspectorBounds.isEmpty())
    {
        g.setColour (juce::Colour (stemdeck::tokens::bgPanel2));
        g.fillRoundedRectangle (inspectorBounds.toFloat(), 6.0f);
        g.setColour (juce::Colour (kHairline).withAlpha (0.78f));
        g.drawRoundedRectangle (inspectorBounds.toFloat().reduced (0.5f), 6.0f, 1.0f);
    }

    // Project/context row. The transport lives above this component; this row
    // answers the editing questions: where am I, how long is the take, and what
    // state is the capture in?
    auto header = area.removeFromTop (28);
    auto titleBox = header.removeFromLeft (trackHeaderWidth);
    g.setFont (T::section (17.0f));
    g.setColour (juce::Colour (kTextPrimary));
    g.drawText ("Arrangement", titleBox.reduced (10, 0), juce::Justification::centredLeft);

    const double maxLen = computeMaxLengthSeconds();
    const double projectBpm = juce::jlimit (40.0, 240.0, snapBpm > 0.0 ? snapBpm : 120.0);
    const double projectBars = maxLen * projectBpm / 60.0 / 4.0;
    auto metrics = header.removeFromRight (270);
    g.setFont (stemdeck::tokens::numeric (9.5f, true));
    g.setColour (juce::Colour (kTextMuted));
    g.drawText (juce::String (projectBpm, 1) + " BPM    4/4    "
                    + juce::String (juce::jmax (1, (int) std::ceil (projectBars))) + " BARS",
                metrics, juce::Justification::centredRight);

    g.setFont (stemdeck::tokens::technical (10.5f, true));
    g.setColour (accent.withAlpha (0.95f));
    if (mode == Mode::Recording)
    {
        const int total = (int) std::floor (elapsedSeconds);
        const auto blink = ((juce::Time::currentTimeMillis() / 500) % 2) == 0;
        const juce::String dot = blink ? juce::String (juce::CharPointer_UTF8 ("\xe2\x97\x8f ")) : juce::String ("  ");
        g.drawText (dot + modeLabel + "  " + juce::String::formatted ("%02d:%02d", total / 60, total % 60),
                    header.reduced (8, 0), juce::Justification::centredLeft);
    }
    else
    {
        g.drawText (modeLabel, header.reduced (8, 0), juce::Justification::centredLeft);
    }
    area.removeFromTop (3);

    const int labelWidth = trackHeaderWidth;
    const int rulerHeight = 26;
    const int statusHeight = 20;

    auto statusArea = area.removeFromBottom (statusHeight);
    area.removeFromBottom (3);

    // The wide contextual inspector owns clip/channel detail. Compact layouts
    // retain the original bottom detail strip instead of squeezing the tracks.
    const bool showDetailPanel = inspectorBounds.isEmpty() && getHeight() >= 430;
    detailPanelBounds = showDetailPanel ? area.removeFromBottom (68) : juce::Rectangle<int>();
    if (showDetailPanel)
        area.removeFromBottom (4);

    const int scrollBarH = 10;                       // horizontal scrollbar strip
    auto scrollStrip = area.removeFromBottom (scrollBarH);
    area.removeFromBottom (3);

    // Bar/beat math driven by snap BPM (default 120). Empty arrangement shows 8 empty bars.
    const double bpm = juce::jlimit (40.0, 240.0, snapBpm > 0.0 ? snapBpm : 120.0);
    const double secsPerBeat = 60.0 / bpm;
    const double secsPerBar  = 4.0 * secsPerBeat;
    const double rulerLen    = timelineContentSeconds();   // honors zoom via timeToXIn below

    // X-range shared by the ruler, grid, clips, playhead and scrollbar (zoom/scroll aware).
    const int gridLeftX  = area.getX() + labelWidth + 4;
    const int gridRightX = area.getRight() - 4;
    auto mapRect = juce::Rectangle<int> (gridLeftX, area.getY(), juce::jmax (1, gridRightX - gridLeftX), 1);
    timelineMapRect = mapRect;   // remembered for click-to-seek hit-testing

    // Resolve vertical paging before painting its ruler label. Previously this
    // used the previous frame's lanesPerPage value, so compact layouts claimed
    // all tracks were visible even while one was off-screen.
    const int laneGap = 2;
    const int minLaneHeight = 62;
    const int pagingHeight = juce::jmax (1, area.getHeight() - rulerHeight);
    lanesPerPage = juce::jlimit (1, visibleLanes,
        juce::jmax (1, (pagingHeight - minLaneHeight - laneGap)
                          / (minLaneHeight + laneGap)));
    firstVisibleLane = juce::jlimit (
        0, juce::jmax (0, visibleLanes - lanesPerPage), firstVisibleLane);

    auto ruler = area.removeFromTop (rulerHeight);
    g.setColour (T::c (T::bgPanel2));
    g.fillRect (ruler);
    auto rulerLabel = ruler.removeFromLeft (labelWidth);
    rulerBounds = ruler;   // timeline portion of the ruler — click here to seek
    g.setFont (juce::FontOptions (10.0f, juce::Font::bold));
    g.setColour (juce::Colour (kTextMuted));
    const auto trackRange = visibleLanes > lanesPerPage
        ? "TRACKS  " + juce::String (firstVisibleLane + 1) + "-"
            + juce::String (juce::jmin (visibleLanes,
                                        firstVisibleLane + lanesPerPage))
            + " / " + juce::String (visibleLanes)
        : "TRACKS  " + juce::String (visibleLanes);
    g.drawText (trackRange, rulerLabel.reduced (10, 0),
                juce::Justification::centredLeft);

    auto rulerTimeToX = [&] (double t) -> int { return timeToXIn (mapRect, t); };

    const int totalBars = juce::jmax (1, (int) std::ceil (rulerLen / secsPerBar));
    // Only visit bars in the viewport. Long live recordings used to redraw the
    // entire song grid once per track, even when the editor showed a tiny window.
    const int firstVisibleBar = juce::jlimit (0, totalBars,
        (int) std::floor (viewStartSeconds / secsPerBar) - 1);
    const int lastVisibleBar = juce::jlimit (firstVisibleBar, totalBars,
        (int) std::ceil ((viewStartSeconds + visibleSeconds()) / secsPerBar) + 1);
    const int visibleBarCount = juce::jmax (1, lastVisibleBar - firstVisibleBar);
    int labelStep = 1;
    if      (visibleBarCount > 96) labelStep = 16;
    else if (visibleBarCount > 48) labelStep = 8;
    else if (visibleBarCount > 24) labelStep = 4;
    else if (visibleBarCount > 12) labelStep = 2;

    g.setColour (juce::Colour (kHairline));
    g.drawHorizontalLine (ruler.getBottom() - 1, (float) ruler.getX(), (float) ruler.getRight());
    g.setFont (juce::FontOptions (10.0f, juce::Font::bold));
    g.saveState();
    g.reduceClipRegion (ruler);
    for (int bar = firstVisibleBar; bar <= lastVisibleBar; ++bar)
    {
        const double t = (double) bar * secsPerBar;
        if (t > rulerLen) break;
        const int x = rulerTimeToX (t);
        const bool labeled = (bar % labelStep) == 0;
        g.setColour (T::c (T::borderSubtle).withAlpha (labeled ? 0.85f : 0.45f));
        g.drawVerticalLine (x, (float) ruler.getY() + (labeled ? 3.0f : 8.0f), (float) ruler.getBottom());
        if (labeled)
        {
            const bool major = (bar % 4) == 0;   // emphasise 4-bar groups like FL
            g.setColour (major ? juce::Colour (kTextPrimary).withAlpha (0.9f) : juce::Colour (kTextMuted));
            g.drawText (juce::String (bar + 1), x + 3, ruler.getY() - 1, 30, rulerHeight, juce::Justification::centredLeft);
        }
    }
    g.restoreState();

    // Keep track controls finger-sized as projects grow. The master reference is
    // pinned; source tracks scroll vertically instead of collapsing into unusable
    // 16-pixel rows.
    const int laneAreaHeight = area.getHeight();
    const int shownTracks = juce::jmin (lanesPerPage,
                                       visibleLanes - firstVisibleLane);
    const int lanesTotal = shownTracks + 1;
    const int laneHeight = juce::jmax (
        minLaneHeight,
        (laneAreaHeight - laneGap * (lanesTotal - 1)) / lanesTotal);

    // Vertical grid lines extending through the entire stack of lanes (drawn before clips so clips overlay).
    const int gridLeft  = area.getX() + labelWidth + 4;   // matches clip rect math below
    const int gridRight = area.getRight() - 4;
    const int gridTop   = area.getY();
    const int gridBottom = area.getY() + lanesTotal * laneHeight + (lanesTotal - 1) * laneGap;

    auto gridTimeToX = [&] (double t) -> int { return timeToXIn (mapRect, t); };

    g.setColour (juce::Colour (kPanelDeep).withAlpha (0.65f));
    g.fillRect (gridLeft, gridTop, gridRight - gridLeft, gridBottom - gridTop);

    // Bar/beat grid is drawn per-lane (inside drawLane, over each lane's banding) so
    // it stays crisp instead of being washed out by the translucent lane fills.

    auto drawLane = [&] (juce::Rectangle<int> lane, const juce::String& laneTitle, juce::Colour colour,
                         juce::AudioThumbnail* thumb, const juce::File& file, int deckIndex)
    {
        juce::ignoreUnused (thumb, file);   // clips now resolve their own per-clip thumbnail
        if (deckIndex >= 0 && deckIndex < numEditableLanes)
            laneRects[(size_t) deckIndex] = lane;

        const bool isSelected = (deckIndex >= 0 && deckIndex == selectedLane);

        // Fixed track controls, visually separated from the scrolling timeline.
        auto headerCell = lane.removeFromLeft (labelWidth);
        g.setColour (T::c (isSelected ? T::bgControl : T::bgPanel2));
        g.fillRect (headerCell);
        g.setColour (colour.withAlpha (isSelected ? 1.0f : 0.78f));
        g.fillRect (headerCell.getX(), headerCell.getY(), 5, headerCell.getHeight());
        g.setColour (juce::Colours::black.withAlpha (0.45f));
        g.drawHorizontalLine (headerCell.getBottom() - 1, (float) headerCell.getX(), (float) headerCell.getRight());

        auto hc = headerCell.reduced (10, 4);
        auto topLine = hc.removeFromTop (juce::jmin (22, hc.getHeight()));
        auto numberBox = topLine.removeFromLeft (24);
        g.setColour (colour.withAlpha (0.18f));
        g.fillRoundedRectangle (numberBox.toFloat().reduced (1.0f), 3.0f);
        g.setColour (colour.withAlpha (0.95f));
        g.setFont (juce::FontOptions (9.5f, juce::Font::bold));
        g.drawText (deckIndex == masterLane ? "M" : juce::String (deckIndex + 1),
                    numberBox, juce::Justification::centred);

        auto laneTitleBox = topLine.reduced (6, 0);
        auto typeBox = laneTitleBox.removeFromRight (58);
        g.setColour (juce::Colour (kTextPrimary).withAlpha (laneAudible (deckIndex) ? 0.96f : 0.42f));
        g.setFont (T::ui (13.0f, true));
        g.drawText (laneTitle, laneTitleBox, juce::Justification::centredLeft, true);
        g.setColour (colour.withAlpha (0.16f));
        g.fillRoundedRectangle (typeBox.toFloat().reduced (1.0f, 3.0f), 3.0f);
        g.setColour (colour.withAlpha (0.88f));
        g.setFont (juce::FontOptions (7.6f, juce::Font::bold));
        g.drawFittedText (trackTypeLabel (trackStates[(size_t) deckIndex].type),
                          typeBox.reduced (3, 1), juce::Justification::centred, 1);

        auto drawTag = [&] (juce::Rectangle<int> r, const char* tag, bool on, juce::Colour onCol)
        {
            g.setColour (on ? onCol.withAlpha (0.92f) : T::c (T::bgWell));
            g.fillRoundedRectangle (r.toFloat(), 3.0f);
            g.setColour (on ? juce::Colours::black.withAlpha (0.88f) : juce::Colour (kTextMuted));
            g.setFont (juce::FontOptions (9.5f, juce::Font::bold));
            g.drawText (tag, r, juce::Justification::centred);
        };

        auto controls = hc.removeFromTop (juce::jmin (18, hc.getHeight()));
        if (deckIndex >= 0 && deckIndex != masterLane && deckIndex < numEditableLanes)
        {
            auto mRect = controls.removeFromLeft (22).reduced (1, 1);
            auto sRect = controls.removeFromLeft (22).reduced (1, 1);
            auto aRect = controls.removeFromLeft (22).reduced (1, 1);
            auto rRect = controls.removeFromLeft (22).reduced (1, 1);
            auto iRect = controls.removeFromLeft (22).reduced (1, 1);
            muteBtnRects[(size_t) deckIndex] = mRect;
            soloBtnRects[(size_t) deckIndex] = sRect;
            autoBtnRects[(size_t) deckIndex] = aRect;
            const auto type = trackStates[(size_t) deckIndex].type;
            const bool recordable = type == TrackType::Midi
                                 || type == TrackType::LiveInput;
            const bool monitorable = type == TrackType::LiveInput;
            armBtnRects[(size_t) deckIndex] = recordable ? rRect
                                                          : juce::Rectangle<int>();
            monitorBtnRects[(size_t) deckIndex] = monitorable ? iRect
                                                               : juce::Rectangle<int>();
            drawTag (mRect, "M", laneMuted[(size_t) deckIndex], juce::Colour (kDanger));
            drawTag (sRect, "S", laneSoloed[(size_t) deckIndex], juce::Colour (kAccent));
            drawTag (aRect, "A", editAuto[(size_t) deckIndex].visible, juce::Colour (kAccentViolet));
            drawTag (rRect, recordable ? "R" : "-",
                     recordable && trackStates[(size_t) deckIndex].recordArmed,
                     juce::Colour (kDanger));
            drawTag (iRect, monitorable ? "I" : "-",
                     monitorable && trackStates[(size_t) deckIndex].monitoring,
                     juce::Colour (kAccent));

            routeBtnRects[(size_t) deckIndex] = controls.reduced (2, 1);
            g.setColour (T::c (T::bgWell));
            g.fillRoundedRectangle (routeBtnRects[(size_t) deckIndex].toFloat(), 3.0f);
            g.setColour (juce::Colour (kTextMuted));
            g.setFont (juce::FontOptions (8.0f, juce::Font::bold));
            const auto route = trackStates[(size_t) deckIndex].inputRoute == "None"
                                 ? trackStates[(size_t) deckIndex].outputRoute
                                 : trackStates[(size_t) deckIndex].inputRoute;
            g.drawFittedText (route, routeBtnRects[(size_t) deckIndex].reduced (3, 0),
                              juce::Justification::centred, 1);
        }
        else if (deckIndex == masterLane)
        {
            muteBtnRects[(size_t) deckIndex] = soloBtnRects[(size_t) deckIndex] = {};
            armBtnRects[(size_t) deckIndex] = monitorBtnRects[(size_t) deckIndex]
                                              = routeBtnRects[(size_t) deckIndex] = {};
            g.setColour (juce::Colour (kTextFaint));
            g.setFont (juce::FontOptions (8.5f, juce::Font::bold));
            g.drawText ("REFERENCE ONLY  /  printed safety mix",
                        controls, juce::Justification::centredLeft);
        }

        // Compact but real track gain: drag horizontally; double-click returns to 0 dB.
        auto gainRow = hc.getHeight() > 5 ? hc.withTrimmedTop (juce::jmax (0, hc.getHeight() - 13)) : controls;
        auto gainValue = gainRow.removeFromRight (42);
        auto gainTrack = gainRow.reduced (1, 5);
        gainSliderRects[(size_t) deckIndex] = gainTrack.expanded (0, 4);
        g.setColour (T::c (T::bgWell2));
        g.fillRoundedRectangle (gainTrack.toFloat(), 2.0f);
        const float gainNorm = stemdeck::gainscale::bipolarDbToNorm (
            laneGainDb[(size_t) deckIndex]);
        const float gainX = (float) gainTrack.getX() + gainNorm * (float) gainTrack.getWidth();
        g.setColour (colour.withAlpha (0.82f));
        g.fillRoundedRectangle (gainTrack.toFloat().withWidth (juce::jmax (1.0f, gainX - (float) gainTrack.getX())), 2.0f);
        g.setColour (juce::Colours::white.withAlpha (0.9f));
        g.fillEllipse (gainX - 2.5f, (float) gainTrack.getCentreY() - 2.5f, 5.0f, 5.0f);
        g.setColour (juce::Colour (kTextMuted));
        g.setFont (juce::FontOptions (8.5f, juce::Font::bold));
        g.drawText (stemdeck::gainscale::percentTextFromDb (
                        laneGainDb[(size_t) deckIndex]) + "%",
                    gainValue, juce::Justification::centredRight);

        // Track timeline area — must match hitTestAt: lane.withTrimmedLeft (labelWidth).reduced (4, 3)
        auto track = lane.reduced (4, 3);

        // Clip everything in this lane to the track so zoomed/scrolled content never
        // bleeds into the header column or past the right edge.
        g.saveState();
        g.reduceClipRegion (track);

        // Sunken "well": the track lane is distinctly darker than the panel around
        // it, with a top inner-shadow so it reads as recessed below the mixer.
        g.setColour (T::c (isSelected ? T::bgPanel : T::bgWell));
        g.fillRect (track);
        g.setColour (juce::Colours::black.withAlpha (0.55f));
        g.drawLine ((float) track.getX(), (float) track.getY() + 0.5f, (float) track.getRight(), (float) track.getY() + 0.5f, 1.0f);
        g.setColour (juce::Colours::white.withAlpha (0.03f));   // faint bottom lip
        g.drawLine ((float) track.getX(), (float) track.getBottom() - 0.5f, (float) track.getRight(), (float) track.getBottom() - 0.5f, 1.0f);

        // Adaptive bar/beat grid over only the visible time window.
        {
            auto gx = [&] (double t) { return timeToXIn (track, t); };
            const float top = (float) track.getY(), bot = (float) track.getBottom();
            for (int bar = firstVisibleBar; bar < lastVisibleBar; ++bar)
            {
                const double t = (double) bar * secsPerBar;
                if (t > rulerLen) break;
                const int x  = gx (t);
                const int xN = gx (juce::jmin (rulerLen, (double) (bar + 1) * secsPerBar));
                if ((bar % 2) == 1)   // alternating bar shading
                {
                    g.setColour (juce::Colours::white.withAlpha (0.025f));
                    g.fillRect (x, track.getY(), xN - x, track.getHeight());
                }
                const bool wideBar = (xN - x) > 120;
                for (int beat = 1; beat < 4; ++beat)
                {
                    const double bt = t + beat * secsPerBeat;
                    if (bt > rulerLen) break;
                    g.setColour (juce::Colour (kHairline).withAlpha (0.28f));
                    g.drawVerticalLine (gx (bt), top, bot);
                    if (wideBar)   // half-beat ticks only when there's room
                    {
                        g.setColour (juce::Colour (kHairline).withAlpha (0.12f));
                        g.drawVerticalLine (gx (bt - 0.5 * secsPerBeat), top, bot);
                    }
                }
            }
            for (int bar = firstVisibleBar; bar <= lastVisibleBar; ++bar)   // bar lines on top; every 4th brighter
            {
                const double t = (double) bar * secsPerBar;
                if (t > rulerLen) break;
                const bool major = (bar % 4) == 0;
                g.setColour (juce::Colour (major ? kTextFaint : kHairline).withAlpha (major ? 0.55f : 0.4f));
                g.drawVerticalLine (gx (t), top, bot);
            }
        }

        // Showcase demo clip block on empty deck lanes (replaced by real clips once
        // anything is recorded/imported). Matches the mockup's colored blocks.
        if (showDemoBlocks && deckIndex >= 0 && deckIndex < numLanes
            && clips[(size_t) deckIndex].empty() && midiClips[(size_t) deckIndex].empty())
        {
            static const std::array<float, 4> demoEnd { 0.56f, 0.38f, 0.47f, 0.60f };
            auto blk = track.toFloat().reduced (0.0f, 3.0f).translated (track.getWidth() * 0.006f, 0.0f);
            blk = blk.withWidth (track.getWidth() * demoEnd[(size_t) deckIndex]);
            g.setColour (colour.withAlpha (0.30f));
            g.fillRoundedRectangle (blk, 3.0f);
            g.setColour (colour.withAlpha (0.9f));
            g.drawRoundedRectangle (blk.reduced (0.5f), 3.0f, 1.0f);
            g.setColour (colour.withAlpha (0.45f));
            for (float bx = blk.getX() + 6.0f; bx < blk.getRight() - 4.0f; bx += 5.0f)
                g.drawVerticalLine ((int) bx, blk.getY() + 4.0f, blk.getBottom() - 4.0f);
        }

        if (mode == Mode::Finished && maxLen > 0.0
            && deckIndex >= 0 && deckIndex < numEditableLanes && ! clips[(size_t) deckIndex].empty())
        {
            auto timeToX = [&] (double t) -> int { return timeToXIn (track, t); };

            const auto& laneClips = clips[(size_t) deckIndex];
            juce::Rectangle<int> firstBody;   // for automation overlay

            for (int ci = 0; ci < (int) laneClips.size(); ++ci)
            {
                const auto& clip = laneClips[(size_t) ci];
                if (clip.durationSeconds <= 0.0) continue;

                // Each clip draws from its own source thumbnail (free-imported clips) or
                // the lane's recording thumbnail (recorded / razor-split clips).
                auto* clipThumb = thumbForClip (deckIndex, clip);
                const double laneLen = (clipThumb != nullptr && clipThumb->getTotalLength() > 0.0)
                                           ? clipThumb->getTotalLength() : clip.durationSeconds;
                const juce::Colour clipColour = clip.colourArgb != 0 ? juce::Colour (clip.colourArgb) : colour;

                const double clipStart = juce::jlimit (0.0, laneLen, clip.trimStartSeconds);                          // source in-point
                const double clipEnd   = juce::jlimit (clipStart, laneLen, clip.trimEndSeconds > 0.0 ? clip.trimEndSeconds : laneLen);  // source out-point
                const double fadeIn    = juce::jlimit (0.0, clipEnd - clipStart, clip.fadeInSeconds);
                const double fadeOut   = juce::jlimit (0.0, clipEnd - clipStart - fadeIn, clip.fadeOutSeconds);
                const bool clipSelected = isSelected && ci == selectedClip;

                // Rect comes from the timeline position; the waveform is drawn from the source region.
                const double tlStart = clip.timelineStartSeconds;
                const double tlEnd   = tlStart + (clipEnd - clipStart);
                const int clipX0 = timeToX (tlStart);
                const int clipX1 = juce::jmax (clipX0 + 6, timeToX (tlEnd));
                auto clipRect = juce::Rectangle<int> (clipX0, track.getY(), clipX1 - clipX0, track.getHeight());

                const int headerBand = juce::jlimit (10, 14, clipRect.getHeight() / 3);
                auto patternHeader = clipRect.withHeight (headerBand);
                auto patternBody   = clipRect.withTrimmedTop (headerBand);
                if (ci == 0) firstBody = patternBody;

                // FL clip block: rounded tinted body (soft gradient) + solid rounded-top title strip.
                auto clipF = clipRect.toFloat().reduced (0.5f);
                const float radius = 3.0f;
                g.setGradientFill (juce::ColourGradient (
                    clipColour.withAlpha (clipSelected ? 0.38f : 0.26f), clipF.getX(), clipF.getY(),
                    clipColour.withAlpha (clipSelected ? 0.20f : 0.12f), clipF.getX(), clipF.getBottom(), false));
                g.fillRoundedRectangle (clipF, radius);

                juce::Path titlePath;
                titlePath.addRoundedRectangle (clipF.getX(), clipF.getY(), clipF.getWidth(), (float) headerBand,
                                               radius, radius, true, true, false, false);
                g.setColour (clipColour.withAlpha (clipSelected ? 0.98f : 0.82f));
                g.fillPath (titlePath);

                g.setColour (juce::Colours::white.withAlpha (clipSelected ? 0.22f : 0.12f));   // top highlight
                g.drawLine (clipF.getX() + radius, clipF.getY() + 0.75f, clipF.getRight() - radius, clipF.getY() + 0.75f, 1.0f);

                g.setColour (clipSelected ? juce::Colours::white.withAlpha (0.9f) : clipColour.withAlpha (0.7f));
                g.drawRoundedRectangle (clipF, radius, clipSelected ? 1.8f : 1.0f);

                // Every region carries its own identity; split/duplicated clips remain
                // understandable once they are moved away from the first region.
                if (clipRect.getWidth() > 24)
                {
                    g.setColour (juce::Colours::black.withAlpha (0.78f));
                    g.setFont (juce::FontOptions (10.0f, juce::Font::bold));
                    const auto chevron = clipSelected ? juce::String (juce::CharPointer_UTF8 ("\xe2\x96\xb6 "))
                                                      : juce::String (juce::CharPointer_UTF8 ("\xe2\x96\xbe "));
                    const auto labelText = clip.label.isNotEmpty() ? clip.label : clip.file.getFileName();
                    g.drawText (chevron + labelText, patternHeader.reduced (5, 0),
                                juce::Justification::centredLeft, true);
                }

                // Lock badge — amber "L" chip on the top-right corner
                if (clip.locked)
                {
                    auto lr = patternHeader.removeFromRight (15).withSizeKeepingCentre (13, 11);
                    g.setColour (stemdeck::tokens::c (stemdeck::tokens::warn).withAlpha (0.92f));
                    g.fillRoundedRectangle (lr.toFloat(), 2.0f);
                    g.setColour (juce::Colours::black.withAlpha (0.9f));
                    g.setFont (juce::FontOptions (8.5f, juce::Font::bold));
                    g.drawText ("L", lr, juce::Justification::centred);
                }
                if (clip.sourceTake >= 0 && clipRect.getWidth() > 48)
                {
                    auto tr = patternHeader.removeFromRight (25)
                                  .withSizeKeepingCentre (23, 11);
                    g.setColour (juce::Colour (0xff62f5c8).withAlpha (0.94f));
                    g.fillRoundedRectangle (tr.toFloat(), 3.0f);
                    g.setColour (juce::Colour (0xff07100e));
                    g.setFont (juce::FontOptions (8.0f, juce::Font::bold));
                    g.drawText ("T" + juce::String (clip.sourceTake + 1), tr,
                                juce::Justification::centred);
                }
                if (std::abs (clip.gainDb) > 0.05f && clipRect.getWidth() > 66)
                {
                    auto gr = patternHeader.removeFromRight (34)
                                  .withSizeKeepingCentre (32, 11);
                    g.setColour (juce::Colours::black.withAlpha (0.55f));
                    g.fillRoundedRectangle (gr.toFloat(), 3.0f);
                    g.setColour (juce::Colours::white.withAlpha (0.85f));
                    g.setFont (juce::FontOptions (7.8f, juce::Font::bold));
                    g.drawText ((clip.gainDb > 0.0f ? "+" : "")
                                    + juce::String (clip.gainDb, 1) + "dB",
                                gr, juce::Justification::centred);
                }

                if (patternBody.getHeight() > 4 && clipThumb != nullptr && clipThumb->getTotalLength() > 0.0)
                {
                    g.setColour (clipColour.withAlpha (0.92f));
                    clipThumb->drawChannels (g, patternBody.reduced (2, 1), clipStart, clipEnd, 0.95f);
                }

                if (! clip.active)
                {
                    g.setColour (juce::Colour (kPanelDeep).withAlpha (0.72f));
                    g.fillRoundedRectangle (clipF, radius);
                    g.setColour (juce::Colours::white.withAlpha (0.28f));
                    for (int x = clipRect.getX() - clipRect.getHeight();
                         x < clipRect.getRight(); x += 10)
                        g.drawLine ((float) x, (float) clipRect.getBottom(),
                                    (float) (x + clipRect.getHeight()),
                                    (float) clipRect.getY(), 1.0f);
                    g.setColour (juce::Colours::white.withAlpha (0.7f));
                    g.setFont (juce::FontOptions (9.0f, juce::Font::bold));
                    g.drawText ("OFF", clipRect.reduced (5, 2),
                                juce::Justification::bottomRight);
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
                g.setColour (juce::Colours::white.withAlpha (clipSelected ? 0.7f : 0.18f));
                g.fillRect (juce::Rectangle<float> ((float) clipRect.getX(),
                                                    (float) clipRect.getY(), handleW, (float) clipRect.getHeight()));
                g.fillRect (juce::Rectangle<float> ((float) clipRect.getRight() - handleW,
                                                    (float) clipRect.getY(), handleW, (float) clipRect.getHeight()));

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
            }

            // Automation curves span the whole lane (drawn once, over the track).
            if (deckIndex >= 0 && deckIndex < numLanes && ! firstBody.isEmpty())
                for (const auto& curve : deckAutomation[(size_t) deckIndex])
                    drawCurve (g, track.withTrimmedTop (firstBody.getY() - track.getY()).reduced (2), curve, maxLen);
        }
        else if (mode == Mode::Recording)
        {
            g.setColour (colour.withAlpha (0.22f));
            const auto rect = track.toFloat().withHeight ((float) track.getHeight() * 0.55f)
                                              .withY ((float) track.getCentreY() - (float) track.getHeight() * 0.275f);
            g.fillRect (rect);
            g.setColour (colour.withAlpha (0.85f));
            g.setFont (juce::FontOptions (10.0f, juce::Font::bold));
            g.drawText (u8 ("capturing\xe2\x80\xa6"), track.reduced (8, 0), juce::Justification::centredLeft);
        }
        else if (! (deckIndex >= 0 && deckIndex < numEditableLanes && ! midiClips[(size_t) deckIndex].empty()))
        {
            g.setColour (T::c (T::fgMuted));
            g.setFont (T::ui (11.0f));
            juce::String invitation;
            switch (trackStates[(size_t) deckIndex].type)
            {
                case TrackType::Performance:
                case TrackType::Audio:
                    invitation = "Drop audio here or choose + Track"; break;
                case TrackType::Midi:
                    invitation = "Double-click to create a MIDI clip"; break;
                case TrackType::LiveInput:
                    invitation = trackStates[(size_t) deckIndex].recordArmed
                                   ? "Armed - Record captures this input into the next take"
                                   : "Choose an input, then arm R to record"; break;
                case TrackType::StemLayer:
                    invitation = "Drop a stem or separated audio layer here"; break;
                case TrackType::Group:
                    invitation = "Route tracks here from their output selector"; break;
                case TrackType::Return:
                    invitation = "Return bus - route sends here"; break;
                case TrackType::MasterReference:
                    invitation = "Printed safety mix appears here after recording"; break;
            }
            g.drawText (invitation, track.reduced (10, 0),
                        juce::Justification::centredLeft);
        }

        // ---- Per-lane MIDI clip blocks (each a mini piano-roll preview) ----
        if (deckIndex >= 0 && deckIndex < numEditableLanes)
        {
            for (const auto& mc : midiClips[(size_t) deckIndex])
            {
                double lenBeats = 4.0;
                for (const auto& nn : mc.notes) lenBeats = juce::jmax (lenBeats, nn.startBeats + nn.lengthBeats);
                const double endSec = mc.timelineStartSeconds + lenBeats * secsPerBeat;
                const int mx0 = timeToXIn (track, mc.timelineStartSeconds);
                const int mx1 = juce::jmax (mx0 + 8, timeToXIn (track, endSec));
                auto mr = juce::Rectangle<int> (mx0, track.getY(), mx1 - mx0, track.getHeight());

                auto mf = mr.toFloat().reduced (0.5f);
                g.setColour (colour.withAlpha (0.20f));
                g.fillRoundedRectangle (mf, 3.0f);
                g.setColour (colour.withAlpha (0.85f));
                g.drawRoundedRectangle (mf, 3.0f, 1.0f);

                const double pps = (double) (mx1 - mx0) / juce::jmax (1.0e-6, lenBeats);
                const int lo = 36, rng = 84 - 36;
                for (const auto& nn : mc.notes)
                {
                    const int nx0 = mx0 + (int) std::round (nn.startBeats * pps);
                    const int nx1 = mx0 + (int) std::round ((nn.startBeats + nn.lengthBeats) * pps);
                    const float fy = 1.0f - juce::jlimit (0.0f, 1.0f, (float) (nn.pitch - lo) / (float) rng);
                    const int ny  = mr.getY() + 2 + (int) (fy * (float) juce::jmax (1, mr.getHeight() - 4));
                    g.setColour (juce::Colours::white.withAlpha (0.7f));
                    g.fillRect (nx0, ny, juce::jmax (2, nx1 - nx0), 2);
                }
                g.setColour (juce::Colours::black.withAlpha (0.7f));
                g.setFont (juce::FontOptions (8.5f, juce::Font::bold));
                g.drawText ("MIDI", mr.withHeight (10).reduced (4, 0), juce::Justification::centredLeft);
            }
        }

        // ---- Editable automation overlay (draggable breakpoints) ----
        if (deckIndex >= 0 && deckIndex < numLanes && editAuto[(size_t) deckIndex].visible)
        {
            const auto& a = editAuto[(size_t) deckIndex];
            static const char* targetNames[numAutoTargets] = {
                "VOL", "LOW", "MID", "HIGH", "FILTER", "VERB", "ECHO"
            };
            const auto& points = a.pointsForTarget (a.target);

            // Dim the lane so the curve reads as the active editing layer.
            g.setColour (juce::Colours::black.withAlpha (0.38f));
            g.fillRect (track);

            static const juce::Colour targetColours[numAutoTargets] = {
                juce::Colour (0xffb873ff), juce::Colour (0xff56d6c5),
                juce::Colour (0xffffc857), juce::Colour (0xffff7b72),
                juce::Colour (0xff65a7ff), juce::Colour (0xffd88cff),
                juce::Colour (0xff63d5ff)
            };
            const auto curveCol = targetColours[juce::jlimit (0, numAutoTargets - 1, a.target)];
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
                    g.setColour (juce::Colours::white);
                    g.fillEllipse (pp.x - 2.0f, pp.y - 2.0f, 4.0f, 4.0f);
                }
            }
            else
            {
                g.setColour (curveCol.withAlpha (0.6f));
                g.setFont (juce::FontOptions (10.0f));
                g.drawText ("click to add automation points",
                            track, juce::Justification::centred);
            }

            // Target chip cycles every editable lane processor without opening a
            // modal, keeping automation viable during a live-to-arrange workflow.
            auto chipR = juce::Rectangle<int> (track.getRight() - 62, track.getY() + 2, 60, 15);
            autoTargetRects[(size_t) deckIndex] = chipR;
            g.setColour (curveCol.withAlpha (0.85f));
            g.fillRoundedRectangle (chipR.toFloat(), 3.0f);
            g.setColour (juce::Colours::black.withAlpha (0.85f));
            g.setFont (juce::FontOptions (8.5f, juce::Font::bold));
            g.drawText (targetNames[juce::jlimit (0, numAutoTargets - 1, a.target)], chipR, juce::Justification::centred);
        }
        else if (deckIndex >= 0 && deckIndex < numLanes)
        {
            autoTargetRects[(size_t) deckIndex] = {};
        }

        g.restoreState();   // end track clip region
    };

    // Arrangement convention: source tracks top-to-bottom, master bus anchored
    // at the bottom of the stack.
    laneRects.fill ({});
    for (int page = 0; page < shownTracks; ++page)
    {
        const int i = firstVisibleLane + page;
        auto laneRect = area.removeFromTop (laneHeight);
        drawLane (laneRect, laneDisplayNames[(size_t) i],
                  deckAccent (i), deckThumbs[(size_t) i].get(), deckFiles[(size_t) i], i);
        area.removeFromTop (laneGap);
    }
    auto masterLaneRect = area.removeFromTop (laneHeight);
    drawLane (masterLaneRect, "LIVE MASTER REFERENCE", juce::Colour (kAccent),
              masterThumb.get(), masterFile, masterLane);

    // Clip detail view: a persistent, glanceable equivalent of a DAW's lower
    // inspector. The existing context menu remains the editing surface, while
    // this panel makes the selected region's timing and fades immediately clear.
    if (! detailPanelBounds.isEmpty())
    {
        g.setColour (T::c (T::bgPanel2));
        g.fillRoundedRectangle (detailPanelBounds.toFloat(), 5.0f);
        g.setColour (juce::Colours::white.withAlpha (0.07f));
        g.drawRoundedRectangle (detailPanelBounds.toFloat().reduced (0.5f), 5.0f, 1.0f);

        auto detail = detailPanelBounds.reduced (10, 7);
        auto identity = detail.removeFromLeft (juce::jmin (260, detail.getWidth() / 3));
        const bool validSelection = juce::isPositiveAndBelow (selectedLane, numEditableLanes)
            && juce::isPositiveAndBelow (selectedClip, (int) clips[(size_t) selectedLane].size());

        if (validSelection)
        {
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
            g.drawText (clipName.isNotEmpty() ? clipName : "Recorded Clip",
                        identity.removeFromTop (22), juce::Justification::centredLeft, true);
            g.setColour (juce::Colour (kTextMuted));
            g.setFont (juce::FontOptions (9.5f));
            g.drawText ((selectedLane == masterLane ? juce::String ("REFERENCE") : laneDisplayNames[(size_t) selectedLane])
                            + "  /  AUDIO CLIP" + (clip.sourceTake >= 0
                                ? "  /  COMP T" + juce::String (clip.sourceTake + 1) : "")
                            + (clip.locked ? "  /  LOCKED" : ""),
                        identity.removeFromTop (18), juce::Justification::centredLeft, true);

            auto field = [&] (juce::String label, juce::String value)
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
                const double beat = seconds / secsPerBeat;
                const int bar = (int) std::floor (beat / 4.0) + 1;
                const int inBar = (int) std::floor (std::fmod (juce::jmax (0.0, beat), 4.0)) + 1;
                const int sixteenth = (int) std::floor (std::fmod (juce::jmax (0.0, beat), 1.0) * 4.0) + 1;
                return juce::String (bar) + "." + juce::String (inBar) + "." + juce::String (sixteenth);
            };
            field ("POSITION", beatPosition (clip.timelineStartSeconds));
            field ("LENGTH", juce::String (clip.lengthSeconds(), 2) + " s");
            field ("SOURCE IN", juce::String (clip.trimStartSeconds, 2) + " s");
            field ("FADE IN / OUT", juce::String (clip.fadeInSeconds, 2) + " / "
                                      + juce::String (clip.fadeOutSeconds, 2) + " s");
        }
        else
        {
            g.setColour (juce::Colour (kTextPrimary));
            g.setFont (juce::FontOptions (11.5f, juce::Font::bold));
            g.drawText ("CLIP DETAIL", identity.removeFromTop (22), juce::Justification::centredLeft);
            g.setColour (juce::Colour (kTextMuted));
            g.setFont (juce::FontOptions (10.0f));
            g.drawText ("Select a region to inspect timing, source trims and fades.",
                        detail, juce::Justification::centredLeft, true);
            g.setColour (juce::Colour (kAccent).withAlpha (0.75f));
            g.setFont (juce::FontOptions (9.5f, juce::Font::bold));
            g.drawText ("DRAG AUDIO TO A TRACK   /   DOUBLE-CLICK EMPTY SPACE FOR MIDI",
                        detail, juce::Justification::centredRight, true);
        }
    }

    // Contextual channel inspector. This is the Pulsebox pattern translated to
    // StemDeck's real arranger state: channel mix changes update playback/export,
    // and the FX page reports captured editable automation instead of dummy knobs.
    if (! inspectorBounds.isEmpty())
    {
        auto panel = inspectorBounds.reduced (8, 7);
        auto tabs = panel.removeFromTop (30);
        inspectorMixTabRect = tabs.removeFromLeft ((tabs.getWidth() - 4) / 2);
        tabs.removeFromLeft (4);
        inspectorFxTabRect = tabs;

        auto drawInspectorTab = [&] (juce::Rectangle<int> r, const char* label, bool activeTab)
        {
            g.setColour (T::c (activeTab ? T::bgControl : T::bgWell));
            g.fillRoundedRectangle (r.toFloat(), 5.0f);
            if (activeTab)
            {
                g.setColour (juce::Colour (kAccent));
                g.fillRoundedRectangle ((float) r.getX() + 7.0f, (float) r.getBottom() - 2.0f,
                                        (float) r.getWidth() - 14.0f, 2.0f, 1.0f);
            }
            g.setColour ((activeTab ? juce::Colour (kTextPrimary)
                                    : juce::Colour (kTextMuted)).withAlpha (0.94f));
            g.setFont (juce::FontOptions (9.5f, juce::Font::bold));
            g.drawText (label, r, juce::Justification::centred);
        };
        drawInspectorTab (inspectorMixTabRect, "MIX", ! inspectorShowsFx);
        drawInspectorTab (inspectorFxTabRect,  "EFFECTS", inspectorShowsFx);
        panel.removeFromTop (10);

        const bool validLane = juce::isPositiveAndBelow (selectedLane, numEditableLanes);
        if (! validLane)
        {
            inspectorMuteRect = inspectorSoloRect = inspectorAutomationRect = inspectorGainTrackRect = {};
            g.setColour (juce::Colour (kTextPrimary));
            g.setFont (T::ui (14.0f, true));
            g.drawText ("Select a track", panel.removeFromTop (24), juce::Justification::centredLeft);
            g.setColour (juce::Colour (kTextMuted));
            g.setFont (T::ui (12.0f));
            g.drawFittedText ("Choose a track or clip to edit its mix, automation and captured effects.",
                              panel.removeFromTop (58), juce::Justification::topLeft, 3);
        }
        else
        {
            const auto channelColour = selectedLane == masterLane ? juce::Colour (kAccent)
                                                                   : deckAccent (selectedLane);
            auto channelHead = panel.removeFromTop (54);
            g.setColour (channelColour);
            g.fillRoundedRectangle (channelHead.removeFromLeft (5).toFloat(), 2.0f);
            channelHead.removeFromLeft (9);
            g.setColour (juce::Colour (kTextFaint));
            g.setFont (juce::FontOptions (8.5f, juce::Font::bold));
            g.drawText (selectedLane == masterLane ? "PRINTED REFERENCE" : "SELECTED CHANNEL",
                        channelHead.removeFromTop (16), juce::Justification::centredLeft);
            g.setColour (juce::Colour (kTextPrimary));
            g.setFont (juce::FontOptions (12.0f, juce::Font::bold));
            const auto laneName = selectedLane == masterLane ? juce::String ("LIVE MASTER REFERENCE")
                                                              : laneDisplayNames[(size_t) selectedLane];
            g.drawText (laneName, channelHead.removeFromTop (24), juce::Justification::centredLeft, true);
            panel.removeFromTop (6);

            if (! inspectorShowsFx)
            {
                auto actions = panel.removeFromTop (28);
                const int gap = 5;
                const int bw = (actions.getWidth() - gap * 2) / 3;
                inspectorMuteRect = actions.removeFromLeft (bw);
                actions.removeFromLeft (gap);
                inspectorSoloRect = actions.removeFromLeft (bw);
                actions.removeFromLeft (gap);
                inspectorAutomationRect = actions;

                auto drawInspectorButton = [&] (juce::Rectangle<int> r, const char* text,
                                                 bool on, juce::Colour onColour)
                {
                    g.setColour (on ? onColour.withAlpha (0.88f) : juce::Colour (0xff10161d));
                    g.fillRoundedRectangle (r.toFloat(), 4.0f);
                    g.setColour (on ? juce::Colours::black.withAlpha (0.9f)
                                    : juce::Colour (kTextMuted));
                    g.setFont (juce::FontOptions (9.0f, juce::Font::bold));
                    g.drawText (text, r, juce::Justification::centred);
                };
                drawInspectorButton (inspectorMuteRect, "MUTE", laneMuted[(size_t) selectedLane], juce::Colour (kDanger));
                drawInspectorButton (inspectorSoloRect, "SOLO", laneSoloed[(size_t) selectedLane], juce::Colour (0xffffc342));
                drawInspectorButton (inspectorAutomationRect, "AUTO",
                                     selectedLane < numLanes && editAuto[(size_t) selectedLane].visible,
                                     juce::Colour (kAccentViolet));

                panel.removeFromTop (14);
                auto mixArea = panel.removeFromTop (210);
                g.setColour (juce::Colour (kTextFaint));
                g.setFont (juce::FontOptions (8.5f, juce::Font::bold));
                g.drawText ("CHANNEL LEVEL", mixArea.removeFromTop (17), juce::Justification::centred);

                auto faderArea = mixArea.removeFromLeft (80).withSizeKeepingCentre (72, 172);
                inspectorGainTrackRect = juce::Rectangle<int> (faderArea.getCentreX() - 4,
                                                               faderArea.getY() + 12, 8,
                                                               faderArea.getHeight() - 36);
                g.setColour (juce::Colour (0xff0d1116));
                g.fillRoundedRectangle (inspectorGainTrackRect.toFloat(), 3.0f);
                const float gainNorm = stemdeck::gainscale::bipolarDbToNorm (
                    laneGainDb[(size_t) selectedLane]);
                const float gainY = (float) inspectorGainTrackRect.getBottom()
                                  - gainNorm * (float) inspectorGainTrackRect.getHeight();
                g.setColour (channelColour.withAlpha (0.8f));
                g.fillRoundedRectangle (juce::Rectangle<float> ((float) inspectorGainTrackRect.getX(), gainY,
                                                                 (float) inspectorGainTrackRect.getWidth(),
                                                                 (float) inspectorGainTrackRect.getBottom() - gainY), 3.0f);
                auto cap = juce::Rectangle<float> ((float) inspectorGainTrackRect.getCentreX() - 12.0f,
                                                    gainY - 4.0f, 24.0f, 8.0f);
                g.setColour (juce::Colour (kTextPrimary));
                g.fillRoundedRectangle (cap, 3.0f);
                g.setColour (juce::Colour (kTextFaint));
                g.setFont (juce::FontOptions (8.0f));
                g.drawText ("300", faderArea.withHeight (12), juce::Justification::centredRight);
                g.drawText ("100", faderArea.withHeight (12).withCentre ({ faderArea.getCentreX(),
                                                                           inspectorGainTrackRect.getCentreY() }),
                            juce::Justification::centredRight);
                g.drawText ("0", faderArea.withHeight (12).withBottomY (faderArea.getBottom()),
                            juce::Justification::centredRight);

                auto readout = mixArea.reduced (8, 14);
                g.setColour (channelColour.withAlpha (0.12f));
                g.fillRoundedRectangle (readout.toFloat(), 6.0f);
                g.setColour (juce::Colour (kTextFaint));
                g.setFont (juce::FontOptions (8.5f, juce::Font::bold));
                g.drawText ("GAIN", readout.removeFromTop (20), juce::Justification::centred);
                g.setColour (juce::Colour (kTextPrimary));
                g.setFont (juce::FontOptions (16.0f, juce::Font::bold));
                g.drawText (stemdeck::gainscale::percentTextFromDb (
                                laneGainDb[(size_t) selectedLane]),
                            readout.removeFromTop (34), juce::Justification::centred);
                g.setColour (juce::Colour (kTextMuted));
                g.setFont (juce::FontOptions (9.0f));
                g.drawText ("%", readout.removeFromTop (16), juce::Justification::centred);

                panel.removeFromTop (8);
                g.setColour (juce::Colour (kHairline));
                g.fillRect (panel.removeFromTop (1));
                panel.removeFromTop (9);
                const bool validClip = juce::isPositiveAndBelow (
                    selectedClip, (int) clips[(size_t) selectedLane].size());
                g.setColour (juce::Colour (kTextFaint));
                g.setFont (juce::FontOptions (8.5f, juce::Font::bold));
                g.drawText (validClip ? "SELECTED CLIP" : "TRACK DETAIL",
                            panel.removeFromTop (18), juce::Justification::centredLeft);
                if (validClip)
                {
                    const auto& clip = clips[(size_t) selectedLane][(size_t) selectedClip];
                    const auto name = clip.label.isNotEmpty() ? clip.label
                                                              : clip.file.getFileNameWithoutExtension();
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
                else
                {
                    g.setColour (juce::Colour (kTextMuted));
                    g.setFont (juce::FontOptions (9.0f));
                    g.drawFittedText ("Drop audio onto this lane or double-click empty space for MIDI.",
                                      panel.removeFromTop (44), juce::Justification::topLeft, 3);
                }
            }
            else
            {
                inspectorMuteRect = inspectorSoloRect = inspectorAutomationRect = inspectorGainTrackRect = {};
                g.setColour (juce::Colour (kTextFaint));
                g.setFont (juce::FontOptions (8.5f, juce::Font::bold));
                g.drawText ("CAPTURED EFFECT AUTOMATION", panel.removeFromTop (20),
                            juce::Justification::centredLeft);
                panel.removeFromTop (5);

                auto effectRow = [&] (const char* name, bool editable)
                {
                    auto row = panel.removeFromTop (38);
                    g.setColour (juce::Colour (editable ? 0xff1c2730 : 0xff10161d));
                    g.fillRoundedRectangle (row.toFloat(), 5.0f);
                    auto state = row.removeFromRight (62);
                    g.setColour (editable ? channelColour : juce::Colour (kTextFaint));
                    g.setFont (juce::FontOptions (8.0f, juce::Font::bold));
                    g.drawText (editable ? "EDITABLE" : "PRINTED", state, juce::Justification::centred);
                    g.setColour (juce::Colour (kTextPrimary).withAlpha (editable ? 0.94f : 0.62f));
                    g.setFont (juce::FontOptions (9.5f, juce::Font::bold));
                    g.drawText (name, row.reduced (10, 0), juce::Justification::centredLeft);
                    panel.removeFromTop (5);
                };

                if (selectedLane < numLanes)
                {
                    const auto& dsp = capturedDsp[(size_t) selectedLane];
                    effectRow ("LOW EQ",       ! dsp.lowDb.empty());
                    effectRow ("MID EQ",       ! dsp.midDb.empty());
                    effectRow ("HIGH EQ",      ! dsp.highDb.empty());
                    effectRow ("FILTER",       ! dsp.filter.empty());
                    effectRow ("REVERB SEND",  ! dsp.reverbMix.empty());
                    effectRow ("ECHO SEND",    ! dsp.echoMix.empty());
                }
                else
                {
                    effectRow ("MASTER GAIN",  ! capturedMaster.gainDb.empty());
                    effectRow ("MASTER FX X",  ! capturedMaster.fxX.empty());
                    effectRow ("MASTER FX Y",  ! capturedMaster.fxY.empty());
                    effectRow ("SMART MASTER", ! capturedMaster.smartAmount.empty());
                    effectRow ("LIMITER",      ! capturedMaster.limiterCeilingDb.empty());
                }

                if (! panel.isEmpty())
                {
                    g.setColour (juce::Colour (kTextMuted));
                    g.setFont (juce::FontOptions (8.8f));
                    g.drawFittedText ("Editable lanes replay performance intent. Printed lanes preserve audio when a processor cannot be reconstructed safely.",
                                      panel.reduced (2, 8), juce::Justification::topLeft, 4);
                }
            }
        }
    }
    else
    {
        inspectorMixTabRect = inspectorFxTabRect = {};
        inspectorMuteRect = inspectorSoloRect = inspectorAutomationRect = inspectorGainTrackRect = {};
    }

    // Clip launcher slot-state overlay: WaitingToStart = pulsing amber, Running = solid green.
    {
        const bool blink = ((juce::Time::currentTimeMillis() / 220) % 2) == 0;
        for (int i = 0; i < visibleLanes; ++i)
        {
            const auto st = slotStates[(size_t) i];
            if (st == SlotState::Idle) continue;
            const auto lr = laneRects[(size_t) i];
            const auto trackR = lr.withTrimmedLeft (labelWidth).reduced (2, 1);
            const juce::Colour col = (st == SlotState::WaitingToStart)
                ? stemdeck::tokens::c (stemdeck::tokens::warn).withAlpha (blink ? 0.95f : 0.35f)
                : stemdeck::tokens::c (stemdeck::tokens::signal).withAlpha (0.9f);
            g.setColour (col);
            g.drawRect (trackR, 2);
            // Launch-arrow glyph on the left edge of the track area
            const float cy = (float) lr.getCentreY();
            const float ax = (float) (lr.getX() + labelWidth + 5);
            juce::Path arrow;
            arrow.addTriangle (ax, cy - 5.0f, ax + 8.0f, cy, ax, cy + 5.0f);
            g.fillPath (arrow);
            // Small status label
            g.setFont (juce::FontOptions (8.5f, juce::Font::bold));
            const auto stLabel = (st == SlotState::WaitingToStart) ? juce::String ("QUEUED") : juce::String ("LIVE");
            g.drawText (stLabel, trackR.withTrimmedLeft (14).withHeight (12).withY (lr.getY() + 2),
                        juce::Justification::centredLeft);
        }
    }

    // Highlight the lane under an in-progress file drag.
    if (fileDragLane >= 0 && fileDragLane < numEditableLanes)
    {
        auto hl = laneRects[(size_t) fileDragLane].withTrimmedLeft (labelWidth).reduced (4, 3);
        g.setColour (juce::Colour (kAccent).withAlpha (0.12f));
        g.fillRect (hl);
        g.setColour (juce::Colour (kAccent).withAlpha (0.8f));
        g.drawRect (hl, 2);
    }

    // Loop region overlay (shaded band across the lanes + a bracket on the ruler).
    if (loopEnabled && loopEndSeconds > loopStartSeconds && rulerLen > 0.0)
    {
        const int lx0 = juce::jlimit (gridLeft, gridRight, gridTimeToX (loopStartSeconds));
        const int lx1 = juce::jlimit (gridLeft, gridRight, gridTimeToX (loopEndSeconds));
        if (lx1 > lx0)
        {
            g.setColour (juce::Colour (kAccent).withAlpha (0.10f));
            g.fillRect (lx0, gridTop, lx1 - lx0, gridBottom - gridTop);
            g.setColour (juce::Colour (kAccent).withAlpha (0.85f));
            g.drawVerticalLine (lx0, (float) gridTop, (float) gridBottom);
            g.drawVerticalLine (lx1, (float) gridTop, (float) gridBottom);
            g.fillRect (lx0, rulerBounds.getY(), lx1 - lx0, 3);
        }
    }

    // Play cursor / playhead — bright while playing, dim play-start cursor when stopped.
    {
        const double markT = playbackActive ? playbackPositionSeconds : cursorSeconds;
        if (rulerLen > 0.0 && markT >= 0.0)
        {
            const int px = gridTimeToX (markT);
            if (px >= gridLeft && px <= gridRight)
            {
                g.setColour (juce::Colours::white.withAlpha (playbackActive ? 0.92f : 0.5f));
                g.fillRect (px - 1, rulerBounds.getY(), playbackActive ? 2 : 1,
                            gridBottom - rulerBounds.getY());
                juce::Path head;
                head.addTriangle ((float) px - 6.0f, (float) rulerBounds.getY(),
                                  (float) px + 6.0f, (float) rulerBounds.getY(),
                                  (float) px,        (float) rulerBounds.getY() + 8.0f);
                g.setColour (juce::Colour (kAccent).withAlpha (playbackActive ? 1.0f : 0.7f));
                g.fillPath (head);
            }
        }
    }

    // Horizontal scrollbar: the visible window over the whole arrangement (drag to scroll).
    {
        const double content = timelineContentSeconds();
        scrollTrackBounds = juce::Rectangle<int> (gridLeftX, scrollStrip.getY(),
                                                  juce::jmax (1, gridRightX - gridLeftX), scrollStrip.getHeight());
        g.setColour (juce::Colour (kPanelDeep).withAlpha (0.85f));
        g.fillRoundedRectangle (scrollTrackBounds.toFloat(), 3.0f);
        if (content > 0.0)
        {
            const double f0 = juce::jlimit (0.0, 1.0, viewStartSeconds / content);
            const double f1 = juce::jlimit (0.0, 1.0, (viewStartSeconds + visibleSeconds()) / content);
            const int tx = scrollTrackBounds.getX() + (int) std::round (f0 * scrollTrackBounds.getWidth());
            const int tw = juce::jmax (18, (int) std::round ((f1 - f0) * scrollTrackBounds.getWidth()));
            scrollThumbBounds = juce::Rectangle<int> (tx, scrollTrackBounds.getY(), tw, scrollTrackBounds.getHeight());
            g.setColour (juce::Colour (kAccent).withAlpha (zoom > 1.0001 ? 0.85f : 0.4f));
            g.fillRoundedRectangle (scrollThumbBounds.toFloat(), 3.0f);
        }
        else
            scrollThumbBounds = {};
    }

    g.setFont (juce::FontOptions (10.0f));
    const auto displayStatus = dragReadout.isNotEmpty()
                                   ? dragReadout
                                   : (mode == Mode::Recording && recordingPath.isNotEmpty()
                                       ? juce::String ("Writing: ") + recordingPath
                                       : status);
    g.setColour (dragReadout.isNotEmpty() ? juce::Colour (kAccent).withAlpha (0.92f)
                                          : juce::Colour (kTextMuted));
    g.drawText (displayStatus, statusArea, juce::Justification::centredLeft);

    if (snapEnabled)
    {
        juce::String gridName;
        if      (snapBeatGrid >= 3.999) gridName = "1 BAR";
        else if (snapBeatGrid >= 1.999) gridName = "1/2";
        else if (snapBeatGrid >= 0.999) gridName = "1/4";
        else if (snapBeatGrid >= 0.499) gridName = "1/8";
        else if (snapBeatGrid >= 0.249) gridName = "1/16";
        else                            gridName = "1/32";
        g.setFont (juce::FontOptions (10.0f, juce::Font::bold));
        g.setColour (juce::Colour (kAccent).withAlpha (0.8f));
        g.drawText (u8 ("SNAP \xe2\x97\x86 ") + gridName + "    "
                        + (followPlayback ? "FOLLOW ON" : "FOLLOW OFF") + "    "
                        + juce::String (snapBpm, 1) + " BPM",
                    statusArea, juce::Justification::centredRight);
    }
}
