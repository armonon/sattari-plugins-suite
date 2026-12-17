// Session clip grid — message-thread half. See SessionClipLauncher.h for the
// real-time half and the timing contract.
//
// Storage: <SESSION_CLIPS> under apvts.state, so the grid saves and restores with
// the project and never touches the audio thread. Every cell records the channel
// ID it was made for; a cell whose channel was removed (and whose slot was later
// reused) reads as empty instead of launching into a stranger's channel.
#include "MainPluginProcessor.h"
#include "PerformanceLogTypes.h"

namespace
{
constexpr const char* kTree  = "SESSION_CLIPS";
constexpr const char* kClip  = "CLIP";
constexpr const char* kScene = "SCENE";
constexpr int kDefaultQuantum = 4;   // one bar of 4/4

// Same lane naming as MainPluginProcessor.cpp's deckNameFor: ArrangementBuilder
// matches events to lanes by this string.
juce::String captureLaneName (int slot)
{
    return "Deck " + juce::String::charToString ((juce_wchar) ('A' + slot));
}

bool validQuantum (int q) noexcept { return q == 0 || q == 1 || q == 2 || q == 4 || q == 8 || q == 16; }
}

juce::ValueTree MainPluginProcessor::sessionClipTree (bool create)
{
    auto tree = apvts.state.getChildWithName (kTree);
    if (! tree.isValid() && create)
    {
        tree = juce::ValueTree (kTree);
        tree.setProperty ("version", 1, nullptr);
        tree.setProperty ("quantum", kDefaultQuantum, nullptr);
        apvts.state.appendChild (tree, nullptr);
    }
    return tree;
}

bool MainPluginProcessor::setSessionClip (int channelSlot, int scene, const SessionClip& clip)
{
    if (! juce::isPositiveAndBelow (channelSlot, kMaxChannels)
        || ! juce::isPositiveAndBelow (scene, numSessionScenes) || ! clip.isValid())
        return false;
    clearSessionClip (channelSlot, scene);
    juce::ValueTree c (kClip);
    c.setProperty ("slot", channelSlot, nullptr);
    c.setProperty ("channelId", (juce::int64) channelIdForSlot (channelSlot), nullptr);
    c.setProperty ("scene", scene, nullptr);
    c.setProperty ("name", clip.name, nullptr);
    c.setProperty ("path", clip.path, nullptr);
    c.setProperty ("startBeat", clip.startBeat, nullptr);
    c.setProperty ("lengthBeats", clip.lengthBeats, nullptr);
    c.setProperty ("loop", clip.loop, nullptr);
    c.setProperty ("colour", clip.colour, nullptr);
    sessionClipTree (true).appendChild (c, nullptr);
    return true;
}

MainPluginProcessor::SessionClip MainPluginProcessor::getSessionClip (int channelSlot, int scene) const
{
    SessionClip out;
    const auto tree = apvts.state.getChildWithName (kTree);
    if (! tree.isValid()) return out;
    const auto liveId = (juce::int64) channelIdForSlot (channelSlot);
    for (const auto& c : tree)
    {
        if (! c.hasType (kClip) || (int) c.getProperty ("slot") != channelSlot
            || (int) c.getProperty ("scene") != scene)
            continue;
        if ((juce::int64) c.getProperty ("channelId", (juce::int64) -1) != liveId)
            return out;   // made for a channel that no longer exists in this slot
        out.name        = c.getProperty ("name").toString();
        out.path        = c.getProperty ("path").toString();
        out.startBeat   = (double) c.getProperty ("startBeat", 0.0);
        out.lengthBeats = (double) c.getProperty ("lengthBeats", 16.0);
        out.loop        = (bool) c.getProperty ("loop", true);
        out.colour      = (int) c.getProperty ("colour", 0);
        return out;
    }
    return out;
}

void MainPluginProcessor::clearSessionClip (int channelSlot, int scene)
{
    auto tree = sessionClipTree (false);
    if (! tree.isValid()) return;
    for (int i = tree.getNumChildren(); --i >= 0;)
    {
        const auto c = tree.getChild (i);
        if (c.hasType (kClip) && (int) c.getProperty ("slot") == channelSlot
            && (int) c.getProperty ("scene") == scene)
            tree.removeChild (i, nullptr);
    }
}

void MainPluginProcessor::setSessionQuantumBeats (int beats)
{
    sessionClipTree (true).setProperty ("quantum", validQuantum (beats) ? beats : kDefaultQuantum, nullptr);
}

int MainPluginProcessor::getSessionQuantumBeats() const
{
    const auto tree = apvts.state.getChildWithName (kTree);
    const int q = tree.isValid() ? (int) tree.getProperty ("quantum", kDefaultQuantum) : kDefaultQuantum;
    return validQuantum (q) ? q : kDefaultQuantum;
}

juce::String MainPluginProcessor::getSessionSceneName (int scene) const
{
    const auto tree = apvts.state.getChildWithName (kTree);
    if (tree.isValid())
        for (const auto& c : tree)
            if (c.hasType (kScene) && (int) c.getProperty ("scene") == scene)
                return c.getProperty ("name").toString();
    return "Scene " + juce::String (scene + 1);
}

void MainPluginProcessor::setSessionSceneName (int scene, const juce::String& name)
{
    if (! juce::isPositiveAndBelow (scene, numSessionScenes)) return;
    auto tree = sessionClipTree (true);
    for (auto c : tree)
        if (c.hasType (kScene) && (int) c.getProperty ("scene") == scene)
        { c.setProperty ("name", name, nullptr); return; }
    juce::ValueTree c (kScene);
    c.setProperty ("scene", scene, nullptr);
    c.setProperty ("name", name, nullptr);
    tree.appendChild (c, nullptr);
}

// Convert a cell (track beats from the downbeat) into deck source samples through
// the SAME grid mapping the audio path warps with, so a user-edited grid or warp
// marker moves the clip boundaries with it.
bool MainPluginProcessor::makeSessionLaunch (int channelSlot, int scene, int quantum,
                                             stemdeck::SessionClipLauncher::Launch& out) const
{
    const auto clip = getSessionClip (channelSlot, scene);
    if (! clip.isValid()) return false;
    const auto& deck = deckAt (channelSlot);
    const auto audio = deck.getLoadedAudio();
    if (audio == nullptr || audio->sourceSampleRate <= 0.0 || audio->numSourceSamples() <= 1
        || deck.getPath() != clip.path)
        return false;

    const auto analysis = getDeckActiveAnalysis (channelSlot);
    const auto grid = deckGridWithUserMarkers (channelSlot, analysis);
    const double sourceBpm = juce::jmax (1.0, (double) grid.effectiveSourceBpm());
    const double length = (double) audio->numSourceSamples();
    const double beatLen = audio->sourceSampleRate * 60.0 / sourceBpm;

    // Beat 0 of the clip coordinate system is the track's first downbeat.
    double origin = 0.0;
    if (std::abs (grid.manualGridCorrectionBeats) > 1.0e-6 || std::abs (grid.downbeatPositionBeats) > 1.0e-6)
        origin = (double) grid.manualGridCorrectionBeats - grid.downbeatPositionBeats;
    else
        origin = BeatSyncEngine::projectBeatForSourceSample (grid, analysis.downbeatSample, beatLen, length);

    const double start = BeatSyncEngine::sourceSampleForProjectBeat (grid, origin + clip.startBeat, beatLen, length);
    double end = BeatSyncEngine::sourceSampleForProjectBeat (grid, origin + clip.startBeat + clip.lengthBeats, beatLen, length);
    if (! (end > start)) end = length;   // the clip runs off the end of the track
    if (! (end - start > 64.0)) return false;

    out = {};
    out.slot = channelSlot;
    out.scene = scene;
    out.startSamples = start;
    out.endSamples = end;
    out.sourceBpm = sourceBpm;
    out.sourceRate = audio->sourceSampleRate;
    out.lengthBeats = clip.lengthBeats;
    out.loop = clip.loop;
    out.synced = getBoolParam ("beatSync") && getBoolParam (deckPrefix (channelSlot) + "Sync");
    out.quantumBeats = quantum;
    return true;
}

bool MainPluginProcessor::captureSessionClipFromDeck (int channelSlot, int scene, double lengthBeats)
{
    if (! juce::isPositiveAndBelow (channelSlot, kMaxChannels)) return false;
    const auto& deck = deckAt (channelSlot);
    const auto audio = deck.getLoadedAudio();
    if (audio == nullptr || audio->sourceSampleRate <= 0.0 || audio->numSourceSamples() <= 1)
        return false;

    const auto analysis = getDeckActiveAnalysis (channelSlot);
    const auto grid = deckGridWithUserMarkers (channelSlot, analysis);
    const double sourceBpm = juce::jmax (1.0, (double) grid.effectiveSourceBpm());
    const double length = (double) audio->numSourceSamples();
    const double beatLen = audio->sourceSampleRate * 60.0 / sourceBpm;
    double origin = 0.0;
    if (std::abs (grid.manualGridCorrectionBeats) > 1.0e-6 || std::abs (grid.downbeatPositionBeats) > 1.0e-6)
        origin = (double) grid.manualGridCorrectionBeats - grid.downbeatPositionBeats;
    else
        origin = BeatSyncEngine::projectBeatForSourceSample (grid, analysis.downbeatSample, beatLen, length);

    const double here = BeatSyncEngine::projectBeatForSourceSample (
        grid, deck.getPlayheadReferenceSamples(), beatLen, length) - origin;

    SessionClip clip;
    clip.path = deck.getPath();
    if (deck.isLoopActive() && deck.getLoopOutSamples() > deck.getLoopInSamples())
    {
        // An active deck loop IS the clip: keep its exact boundaries.
        const double in  = BeatSyncEngine::projectBeatForSourceSample (grid, deck.getLoopInSamples(),  beatLen, length) - origin;
        const double out = BeatSyncEngine::projectBeatForSourceSample (grid, deck.getLoopOutSamples(), beatLen, length) - origin;
        clip.startBeat   = std::round (in * 4.0) / 4.0;
        clip.lengthBeats = juce::jmax (0.25, std::round ((out - in) * 4.0) / 4.0);
    }
    else
    {
        clip.startBeat   = juce::jmax (0.0, std::floor (here / 4.0) * 4.0);   // snap back to the bar
        clip.lengthBeats = juce::jmax (1.0, lengthBeats);
    }
    clip.loop = true;
    clip.colour = channelSlot % 8;
    clip.name = juce::File (clip.path).getFileNameWithoutExtension()
              + juce::String (juce::CharPointer_UTF8 (" \xc2\xb7 bar "))
              + juce::String ((int) std::floor (clip.startBeat / 4.0) + 1);
    return setSessionClip (channelSlot, scene, clip);
}

void MainPluginProcessor::dispatchSessionLaunch (int channelSlot, int scene)
{
    const auto clip = getSessionClip (channelSlot, scene);
    stemdeck::events::Scope scope;
    scope.kind = stemdeck::events::ScopeKind::channel;
    scope.channel = (stemdeck::events::ChannelId) channelIdForSlot (channelSlot);
    eventDispatcher->dispatchParam (scope, stemdeck::events::ParamId::sessionClipLaunch,
                                    getSessionQuantumBeats(), stemdeck::events::GestureFlag::none,
                                    (std::uint32_t) scene, clip.contentHash());
}

bool MainPluginProcessor::launchSessionClip (int channelSlot, int scene)
{
    if (! juce::isPositiveAndBelow (channelSlot, kMaxChannels)
        || ! juce::isPositiveAndBelow (scene, numSessionScenes))
        return false;
    const auto clip = getSessionClip (channelSlot, scene);
    if (! clip.isValid()) return false;

    // The clip lives in another song: load it into this channel first, then launch
    // once it is playable (serviceSessionLaunches). The load itself is captured as
    // a trackLoad, so the stream still reproduces the switch.
    if (deckAt (channelSlot).getPath() != clip.path || deckAt (channelSlot).getLoadedAudio() == nullptr)
    {
        const juce::File file (clip.path);
        if (! file.existsAsFile()) return false;
        if (deckAt (channelSlot).getPath() != clip.path)
            loadDeckFileAsync (channelSlot, file);
        pendingSessionLoads[(size_t) channelSlot] = { scene, juce::Time::getMillisecondCounterHiRes() + 15000.0 };
        return true;
    }

    pendingSessionLoads[(size_t) channelSlot] = {};
    dispatchSessionLaunch (channelSlot, scene);
    return true;
}

// value of a clip_* performance event: "<scene>" or, for a clip that loops on
// the project grid, "<scene> <loop period seconds>". ArrangementBuilder reads
// the period so a loop region can be extended by repeating its last cycle.
juce::String MainPluginProcessor::sessionCaptureValue (int scene, double loopPeriodSeconds) const
{
    return loopPeriodSeconds > 0.0 ? juce::String (scene) + " " + juce::String (loopPeriodSeconds, 9)
                                   : juce::String (scene);
}

void MainPluginProcessor::drainSessionCaptureLog()
{
    using Kind = stemdeck::SessionClipLauncher::Fire::Kind;
    auto r = sessionCaptureRead.load (std::memory_order_relaxed);
    const auto w = sessionCaptureWrite.load (std::memory_order_acquire);
    for (; r != w; ++r)
    {
        const auto rec = sessionCaptureLog[r % sessionCaptureLog.size()];
        if (! juce::isPositiveAndBelow (rec.slot, (int) numDecks))
            continue;   // beyond the captured lanes
        const auto kind = (Kind) rec.kind;
        const char* type = kind == Kind::launch ? stemdeck::perflog::clipLaunch
                         : kind == Kind::stop   ? stemdeck::perflog::clipStop : stemdeck::perflog::clipRelease;
        // The clip NAME is resolved here, not on the audio thread. A cell edited
        // in the few ms between fire and drain would mislabel a region; the
        // region's boundaries and audio come from the sample clock and the print,
        // so only the label could ever be stale.
        const auto clipName = kind == Kind::launch ? getSessionClip (rec.slot, rec.scene).name : juce::String();
        logPerformanceEvent (rec.sample, type, captureLaneName (rec.slot), "session_clip",
                             sessionCaptureValue (rec.scene, kind == Kind::launch ? rec.loopPeriodSeconds : 0.0),
                             getDeckPath (rec.slot), clipName);
    }
    sessionCaptureRead.store (r, std::memory_order_release);

    auto c = clockNotesRead.load (std::memory_order_relaxed);
    const auto clockEnd = clockNotesWrite.load (std::memory_order_acquire);
    for (; c != clockEnd; ++c)
    {
        const auto& note = clockNotes[c % clockNotes.size()];
        logPerformanceEvent (note.sample, "parameter_change", {}, "master_clock",
                             juce::String (note.beat, 6) + " " + juce::String (note.bpm, 6));
    }
    clockNotesRead.store (c, std::memory_order_release);
}

void MainPluginProcessor::noteMasterClock (std::int64_t blockStart, const TransportSync::Snapshot& clock) noexcept
{
    if (clockNoted)
    {
        const double expected = lastClockNote.beat + (double) (blockStart - lastClockNote.sample) / currentSampleRate * lastClockNote.bpm / 60.0;
        if (std::abs (expected - clock.ppqPosition) < 0.004 && std::abs (clock.bpm - lastClockNote.bpm) < 0.0005) return;
    }
    const auto w = clockNotesWrite.load (std::memory_order_relaxed);
    if (w - clockNotesRead.load (std::memory_order_acquire) >= clockNotes.size()) return;   // full: the next block tries again
    lastClockNote = { blockStart, clock.ppqPosition, clock.bpm };
    clockNoted = true;
    clockNotes[w % clockNotes.size()] = lastClockNote;
    clockNotesWrite.store (w + 1, std::memory_order_release);
}

void MainPluginProcessor::serviceSessionLaunches()
{
    drainSessionCaptureLog();
    if (recordingSessionActive.load (std::memory_order_relaxed)) driveLog.drain();

    const double now = juce::Time::getMillisecondCounterHiRes();
    for (int slot = 0; slot < kMaxChannels; ++slot)
    {
        auto& p = pendingSessionLoads[(size_t) slot];
        if (p.scene < 0) continue;
        if (now > p.deadlineMs) { p = {}; continue; }
        const auto clip = getSessionClip (slot, p.scene);
        if (! clip.isValid()) { p = {}; continue; }
        if (deckAt (slot).getPath() == clip.path && deckAt (slot).getLoadedAudio() != nullptr)
        {
            const int scene = p.scene;
            p = {};
            dispatchSessionLaunch (slot, scene);
        }
    }
}

void MainPluginProcessor::launchSessionScene (int scene)
{
    if (! juce::isPositiveAndBelow (scene, numSessionScenes)) return;
    for (int slot = 0; slot < kMaxChannels; ++slot)
    {
        if (channelIdForSlot (slot) < 0) continue;
        if (getSessionClip (slot, scene).isValid())
            launchSessionClip (slot, scene);
        else if (sessionClips.uiPlayingScene (slot) >= 0 || sessionClips.uiQueuedScene (slot) >= 0)
            stopSessionChannel (slot);   // an empty cell in a launched scene stops its channel
    }
}

void MainPluginProcessor::stopSessionChannel (int channelSlot)
{
    if (! juce::isPositiveAndBelow (channelSlot, kMaxChannels)) return;
    pendingSessionLoads[(size_t) channelSlot] = {};
    stemdeck::events::Scope scope;
    scope.kind = stemdeck::events::ScopeKind::channel;
    scope.channel = (stemdeck::events::ChannelId) channelIdForSlot (channelSlot);
    eventDispatcher->dispatchParam (scope, stemdeck::events::ParamId::sessionClipStop,
                                    getSessionQuantumBeats());
}

void MainPluginProcessor::stopAllSessionClips()
{
    for (auto& p : pendingSessionLoads) p = {};
    stemdeck::events::Scope scope;   // master scope = every channel
    eventDispatcher->dispatchParam (scope, stemdeck::events::ParamId::sessionClipStop,
                                    getSessionQuantumBeats());
}

void MainPluginProcessor::releaseSessionChannel (int channelSlot)
{
    if (! juce::isPositiveAndBelow (channelSlot, kMaxChannels)) return;
    pendingSessionLoads[(size_t) channelSlot] = {};
    stemdeck::events::Scope scope;
    scope.kind = stemdeck::events::ScopeKind::channel;
    scope.channel = (stemdeck::events::ChannelId) channelIdForSlot (channelSlot);
    eventDispatcher->dispatchParam (scope, stemdeck::events::ParamId::sessionClipRelease, 1.0);
}

MainPluginProcessor::SessionChannelState MainPluginProcessor::getSessionChannelState (int channelSlot) const
{
    SessionChannelState s;
    if (! juce::isPositiveAndBelow (channelSlot, kMaxChannels)) return s;
    s.playingScene = sessionClips.uiPlayingScene (channelSlot);
    s.queuedScene  = sessionClips.uiQueuedScene (channelSlot);
    s.stopping     = sessionClips.uiStopping (channelSlot);
    s.inSession    = sessionClips.uiOwned (channelSlot);
    s.progress     = sessionClips.uiProgress (channelSlot);
    s.loadingForLaunch = pendingSessionLoads[(size_t) channelSlot].scene >= 0;
    if (s.loadingForLaunch && s.queuedScene < 0)
        s.queuedScene = pendingSessionLoads[(size_t) channelSlot].scene;
    return s;
}

void MainPluginProcessor::setNonRealtime (bool isNonRealtime) noexcept
{
    juce::AudioProcessor::setNonRealtime (isNonRealtime);
    masterRecorder.setOfflineCapture (isNonRealtime);
    micRecorder.setOfflineCapture (isNonRealtime);
    sendReturnRecorder.setOfflineCapture (isNonRealtime);
    for (auto& r : deckSourceRecorders)  r.setOfflineCapture (isNonRealtime);
    for (auto& r : deckPrintedRecorders) r.setOfflineCapture (isNonRealtime);
    // Playback waits for its disk thread too, or the bounce prints gaps.
    arrangementPlayer.setOfflineReads (isNonRealtime);
    for (int i = 0; i < kMaxChannels; ++i) deckAt (i).setOfflineReads (isNonRealtime);
}
