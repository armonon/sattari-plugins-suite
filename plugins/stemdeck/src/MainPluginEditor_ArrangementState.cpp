// MainPluginEditor::ArrangementRecorderView: thumbnails, save/restore, per-lane MIDI clips.
// One class across MainPluginEditor_Arrangement*.cpp; see MainPluginEditor_Arrangement.cpp.
#include "MainPluginEditor.h"
#include "ArrangementComping.h"
#include "MainPluginEditorInternal.h"
#include "GainScale.h"
#include "LoopExtension.h"
#include "ChannelNaming.h"
#include "PerformanceLogTypes.h"

using namespace sdedit;

void MainPluginEditor::ArrangementRecorderView::loadThumbnail (juce::AudioThumbnail& thumb, const juce::File& file)
{
    thumb.clear();
    if (formatManager == nullptr || ! file.existsAsFile())
        return;
    thumb.setSource (new juce::FileInputSource (file));
}

void MainPluginEditor::ArrangementRecorderView::changeListenerCallback (juce::ChangeBroadcaster*)
{
    if (onThumbnailsChanged) onThumbnailsChanged();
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

void MainPluginEditor::ArrangementRecorderView::reloadClipThumbs()
{
    for (const auto& lane : clips) for (const auto& c : lane) ensureClipThumb (c.file);
}

juce::ValueTree MainPluginEditor::ArrangementRecorderView::toState() const
{
    juce::ValueTree root ("ARRANGEMENT");
    // 5 (2026-12-17): a row may carry a pitch ("pitchSt"), and its stem blocks name the
    // pitched render as "file" and the print as "printFile". Written only then, so an
    // arrangement without a pitched row stays byte for byte what 4 wrote. A version-4
    // build reads 5: it plays the pitched renders, and does not know the row's pitch.
    const bool pitched = std::any_of (lanePitch.begin(), lanePitch.end(), [] (int st) { return st != 0; });
    root.setProperty ("schemaVersion", pitched ? 5 : 4, nullptr);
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
    root.setProperty ("performedBpm", takePerformedBpm, nullptr);
    root.setProperty ("performedTempoVaried", takeTempoVaried, nullptr);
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
        // Added 2026-12-17, written only when set: older builds ignore it and play the row
        // at the pitch it was performed in.
        if (lanePitch[(size_t) lane] != 0) lt.setProperty ("pitchSt", lanePitch[(size_t) lane], nullptr);
        for (const auto& c : clips[(size_t) lane])
        {
            juce::ValueTree ct ("CLIP");
            const auto played = playedFile (lane, c);
            ct.setProperty ("file",      played.getFullPathName(), nullptr);
            if (played != c.file) ct.setProperty ("printFile", c.file.getFullPathName(), nullptr);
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
            if (c.performed != nullptr)
            {
                ct.setProperty ("stemBlock", stemdeck::stemprint::toText (*c.performed), nullptr);
                ct.setProperty ("stemChannel", c.sourceChannel, nullptr);
                juce::StringArray shifts;
                for (const auto& s : c.toneShifts)
                    shifts.add (juce::String (s.at, 6) + " " + juce::String (s.by, 9) + (s.after ? " after" : " before") + (s.movedEnd ? " end" : ""));
                if (! shifts.isEmpty()) ct.setProperty ("handoverMoves", shifts.joinIntoString ("|"), nullptr);
            }
            if (c.loopPeriodSeconds > 0.0)
            {
                ct.setProperty ("loopPeriod",   c.loopPeriodSeconds,        nullptr);
                ct.setProperty ("loopRecStart", c.loopRecordedStartSeconds, nullptr);
                ct.setProperty ("loopRecEnd",   c.loopRecordedEndSeconds,   nullptr);
            }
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
        append ("tempo", capturedMaster.tempoBpm);
        append ("clock_beat", capturedMaster.clockBeat);
        append ("clock_bpm", capturedMaster.clockBpm);
        root.appendChild (masterAutomation, nullptr);
    }
    return root;
}

void MainPluginEditor::ArrangementRecorderView::fromState (const juce::ValueTree& root)
{
    if (! root.hasType ("ARRANGEMENT")) return;
    asCaptured = false;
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
    lanePitch.fill (0);
    slotStates.fill (SlotState::Idle);
    launcherClipPerLane.fill (-1);
    for (auto& automation : editAuto) automation = {};
    for (auto& dsp : capturedDsp) dsp = {};
    capturedMaster = {};
    takePerformedBpm = (double) root.getProperty ("performedBpm", 0.0);
    if (! (takePerformedBpm >= 20.0 && takePerformedBpm <= 400.0)) takePerformedBpm = 0.0;
    takeTempoVaried = (bool) root.getProperty ("performedTempoVaried", false);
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
            else if (id == "tempo") destination = &capturedMaster.tempoBpm;
            else if (id == "clock_beat") destination = &capturedMaster.clockBeat;
            else if (id == "clock_bpm") destination = &capturedMaster.clockBpm;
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
    sanitisePoints (capturedMaster.tempoBpm, 20.0f, 400.0f);
    sanitisePoints (capturedMaster.clockBeat, 0.0f, 4.0f);
    sanitisePoints (capturedMaster.clockBpm, 20.0f, 400.0f);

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
        lanePitch[(size_t) lane] = juce::jlimit (-12, 12, (int) lt.getProperty ("pitchSt", 0));
        for (int j = 0; j < lt.getNumChildren(); ++j)
        {
            const auto ct = lt.getChild (j);
            if (! ct.hasType ("CLIP")) continue;
            LaneClip c;
            c.file                 = juce::File (ct.getProperty (ct.hasProperty ("printFile") ? "printFile" : "file").toString());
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
            c.loopPeriodSeconds = juce::jmax (0.0, finiteOr ((double) ct.getProperty ("loopPeriod", 0.0), 0.0));
            c.loopRecordedStartSeconds = juce::jlimit (0.0, c.durationSeconds,
                finiteOr ((double) ct.getProperty ("loopRecStart", 0.0), 0.0));
            c.loopRecordedEndSeconds = juce::jlimit (c.loopRecordedStartSeconds, c.durationSeconds,
                finiteOr ((double) ct.getProperty ("loopRecEnd", 0.0), 0.0));
            if (! c.canLoopExtend()) c.loopPeriodSeconds = 0.0;
            c.performed = stemdeck::stemprint::fromText (ct.getProperty ("stemBlock").toString());
            c.sourceChannel = juce::jlimit (-1, numPerformanceLanes - 1, (int) ct.getProperty ("stemChannel", -1));
            if (c.performed != nullptr)
                for (const auto& move : juce::StringArray::fromTokens (ct.getProperty ("handoverMoves").toString(), "|", {}))
                {
                    const auto parts = juce::StringArray::fromTokens (move, " ", {});
                    if (parts.size() < 3) continue;
                    const double at = parts[0].getDoubleValue(), by = parts[1].getDoubleValue();
                    if (std::isfinite (at) && std::isfinite (by)) c.toneShifts.push_back ({ at, by, parts[2] == "after", parts.contains ("end") });
                }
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
    if (onHistoryCleared) onHistoryCleared();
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
    commitEdit (std::move (before), "Add MIDI clip");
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
    commitEdit (std::move (before), "Edit notes");
    repaint();
}

void MainPluginEditor::ArrangementRecorderView::setMidiClipData(int lane,int index,MidiClipData data)
{
    if(!midiClipData(lane,index))return;auto before=captureFullState();midiClips[(size_t)lane][(size_t)index]=std::move(data);commitEdit(std::move(before),"Edit MIDI clip");repaint();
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
