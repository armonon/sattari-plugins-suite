// Track analysis, key, beat sync, beat-grid/warp-marker editing, stem readiness.
#include "MainPluginProcessorInternal.h"
#include "PerformanceLogTypes.h"
#include "ChannelNaming.h"

using namespace stemdeck::processor_detail;

TrackAnalysis MainPluginProcessor::getDeckAnalysis (int deckIndex) const
{
    if (! juce::isPositiveAndBelow (deckIndex, numDecks))
        return {};

    // Same precedence as the renderer (TrackDeckBody::processInto): once the
    // background refinement has published, IT is the analysis. Returning the
    // load-time result here meant the UI, status text and key matching read a
    // different key/grid than the audio thread was playing — and showed "no key"
    // whenever only the refined pass had found one.
    if (auto audio = deckAt (deckIndex).getLoadedAudio())
    {
        if (const auto refined = deckAt (deckIndex).getRefinedAnalysis())
            return *refined;
        return audio->analysis;
    }

    return {};
}

TrackAnalysis MainPluginProcessor::getDeckLiveAnalysisFromAtomics (int deckIndex) const
{
    TrackAnalysis analysis;
    if (! juce::isPositiveAndBelow (deckIndex, numDecks))
        return analysis;

    analysis.keyPitchClass = liveKeyPitchClass[(size_t) deckIndex].load (std::memory_order_relaxed);
    analysis.keyIsMinor = liveKeyIsMinor[(size_t) deckIndex].load (std::memory_order_relaxed) != 0;
    analysis.keyConfidence = liveKeyConfidence[(size_t) deckIndex].load (std::memory_order_relaxed);
    return analysis;
}

TrackAnalysis MainPluginProcessor::getDeckLiveAnalysis (int deckIndex) const
{
    return getDeckLiveAnalysisFromAtomics (deckIndex);
}

TrackAnalysis MainPluginProcessor::getDeckActiveAnalysis (int deckIndex) const
{
    if (! juce::isPositiveAndBelow (deckIndex, numDecks))
        return {};

    const auto deck = deckPrefix (deckIndex);
    auto live = getDeckLiveAnalysisFromAtomics (deckIndex);
    if (getBoolParam (deck + "LiveKey") && live.hasKey())
        return live;

    return getDeckAnalysis (deckIndex);
}

juce::String MainPluginProcessor::getDeckAnalysisStamp (int deckIndex) const
{
    if (! juce::isPositiveAndBelow (deckIndex, numDecks)) return {};
    const auto audio = deckAt (deckIndex).getLoadedAudio();
    if (audio == nullptr) return {};
    // A deck is first published with a blank analysis and then filled in under the
    // same version number, and a freed track's address can be reused, so neither the
    // pointer nor the version is enough on its own.
    const auto refined = deckAt (deckIndex).getRefinedAnalysis();
    const auto& a = refined != nullptr ? *refined : audio->analysis;
    return juce::String::toHexString ((juce::pointer_sized_int) audio.get()) + ":" + juce::String ((int) a.analysisVersion)
         + ":" + juce::String (a.detectedBpm, 3) + ":" + juce::String ((juce::int64) a.beatGridSamples.size())
         + ":" + juce::String (a.downbeatSample, 0) + ":" + juce::String ((int) a.tempoCheck) + ":" + juce::String ((int) a.keyLowConfidence);
}

void MainPluginProcessor::refreshLiveKeyAnalysis()
{
    const auto now = juce::Time::getMillisecondCounterHiRes();

    for (int i = 0; i < numDecks; ++i)
    {
        const auto deck = deckPrefix (i);
        if (! getBoolParam (deck + "LiveKey"))
            continue;

        if (now - (double) lastLiveKeyAnalysisMs[(size_t) i] < 950.0)
            continue;

        // Skip if a previous analysis for this deck is still running.
        bool expected = false;
        if (! liveKeyAnalysisInFlight[(size_t) i].compare_exchange_strong (expected, true))
            continue;

        lastLiveKeyAnalysisMs[(size_t) i] = (int64_t) now;

        // Run the heavy chroma FFT off the UI thread. loadPool is drained in the dtor,
        // so deckAt (i) stays valid for the job's lifetime; aliveFlag is belt-and-braces.
        loadPool->addJob (std::function<juce::ThreadPoolJob::JobStatus()> (
            [this, i, alive = aliveFlag]() -> juce::ThreadPoolJob::JobStatus
        {
            if (alive->load (std::memory_order_acquire))
            {
                const auto analysis = deckAt (i).analyzeFullMixAroundPlayhead (8.0);
                liveKeyPitchClass[(size_t) i].store (analysis.keyPitchClass, std::memory_order_relaxed);
                liveKeyIsMinor[(size_t) i].store (analysis.keyIsMinor ? 1 : 0, std::memory_order_relaxed);
                liveKeyConfidence[(size_t) i].store (analysis.keyConfidence, std::memory_order_relaxed);
            }
            liveKeyAnalysisInFlight[(size_t) i].store (false, std::memory_order_release);
            return juce::ThreadPoolJob::jobHasFinished;
        }));
    }
}

juce::String MainPluginProcessor::getDeckKeyInfo (int deckIndex) const
{
    if (! juce::isPositiveAndBelow (deckIndex, numDecks))
        return {};

    const auto deck = deckPrefix (deckIndex);
    const bool liveKeyEnabled = getBoolParam (deck + "LiveKey");
    const auto liveAnalysis = getDeckLiveAnalysisFromAtomics (deckIndex);
    const auto analysis = getDeckActiveAnalysis (deckIndex);
    const float manualShift = getFloatParam (deck + "Pitch");

    juce::String text = analysis.hasKey()
        ? juce::String (liveKeyEnabled && liveAnalysis.hasKey() ? "Live key: " : "Key: ") + analysis.keyName() + " (" + juce::String ((int) std::round (analysis.keyConfidence * 100.0f)) + "%)"
        : "Key: unknown";

    const auto trackKey = getDeckTrackKey (deckIndex);
    const int matchShift = getDeckKeyMatchShift (deckIndex);
    const bool matching = getDeckKeyMatchMode (deckIndex) != stemdeck::keymatch::Mode::off
                       || (int) std::round (getFloatParam ("masterKey")) > 0
                       || (int) std::round (getFloatParam (deck + "KeyTarget")) > 0;
    if (trackKey.valid() && matching)
    {
        const auto landed = stemdeck::keymatch::transposed (trackKey, matchShift);
        text += u8 (" \xe2\x86\x92 ") + stemdeck::keymatch::keyName (landed)
              + " " + stemdeck::keymatch::camelotLabel (landed)
              + " (" + (matchShift >= 0 ? "+" : "") + juce::String (matchShift) + " st)";
    }

    if (std::abs (manualShift) > 0.01f)
        text += " + manual " + juce::String (manualShift, 1) + " st";

    if (getBoolParam (deck + "KeyLock"))
        text += u8 (" \xe2\x80\xa2 preserve requested");

    if (liveKeyEnabled && ! liveAnalysis.hasKey())
        text += u8 (" \xe2\x80\xa2 live listening\xe2\x80\xa6");

    return text;
}

stemdeck::keymatch::Key MainPluginProcessor::getDeckTrackKey (int deckIndex) const
{
    if (! juce::isPositiveAndBelow (deckIndex, numDecks)) return {};
    const auto deck = deckPrefix (deckIndex);
    if (getBoolParam (deck + "LiveKey"))
    {
        const auto live = getDeckLiveAnalysisFromAtomics (deckIndex);
        if (live.hasKey() && live.keyConfidence > 0.0f)
            return { live.keyPitchClass, live.keyIsMinor };
    }
    if (deckAt (deckIndex).getLoadedAudio() == nullptr) return {};
    const auto analysis = getDeckActiveAnalysis (deckIndex);
    return analysis.hasKey() ? stemdeck::keymatch::Key { analysis.keyPitchClass, analysis.keyIsMinor }
                             : stemdeck::keymatch::Key {};
}

stemdeck::keymatch::Mode MainPluginProcessor::getDeckKeyMatchMode (int deckIndex) const
{
    if (! juce::isPositiveAndBelow (deckIndex, numDecks)) return stemdeck::keymatch::Mode::off;
    return (stemdeck::keymatch::Mode) juce::jlimit (0, 2, (int) std::round (getFloatParam (deckPrefix (deckIndex) + "KeyMatch")));
}

int MainPluginProcessor::getDeckKeyMatchShift (int deckIndex) const
{
    if (! juce::isPositiveAndBelow (deckIndex, numDecks)) return 0;
    const auto deck = deckPrefix (deckIndex);
    return stemdeck::keymatch::effectiveShift (getDeckTrackKey (deckIndex),
        { (int) getDeckKeyMatchMode (deckIndex),
          (int) std::round (getFloatParam ("masterKey")),
          getBoolParam ("masterKeyMinor"),
          (int) std::round (getFloatParam (deck + "KeyTarget")) });
}

stemdeck::keymatch::Key MainPluginProcessor::getProjectKey() const
{
    return stemdeck::keymatch::projectKey ((int) std::round (getFloatParam ("masterKey")),
                                           getBoolParam ("masterKeyMinor"));
}

void MainPluginProcessor::setProjectKey (stemdeck::keymatch::Key key)
{
    auto write = [this] (const juce::String& id, float value)
    {
        if (auto* p = apvts.getParameter (id))
            p->setValueNotifyingHost (p->convertTo0to1 (value));
    };
    // Mode first: a single key change must not render one block in the wrong mode.
    write ("masterKeyMinor", key.valid() && key.minor ? 1.0f : 0.0f);
    write ("masterKey", key.valid() ? (float) (key.pc + 1) : 0.0f);
}

void MainPluginProcessor::setDeckKeyMatchMode (int deckIndex, stemdeck::keymatch::Mode mode)
{
    if (! juce::isPositiveAndBelow (deckIndex, numDecks)) return;
    if (auto* p = apvts.getParameter (deckPrefix (deckIndex) + "KeyMatch"))
        p->setValueNotifyingHost (p->convertTo0to1 ((float) (int) mode));
}

bool MainPluginProcessor::engageDeckKeyMatch (int deckIndex, int referenceDeck, stemdeck::keymatch::Mode mode)
{
    if (! juce::isPositiveAndBelow (deckIndex, numDecks)) return false;
    if (! getProjectKey().valid())
    {
        auto source = juce::isPositiveAndBelow (referenceDeck, numDecks) && referenceDeck != deckIndex
                    ? getDeckTrackKey (referenceDeck) : stemdeck::keymatch::Key {};
        if (! source.valid())
            for (int other = 0; other < numDecks && ! source.valid(); ++other)
                if (other != deckIndex && getBoolParam (deckPrefix (other) + "Play"))
                    source = getDeckTrackKey (other);
        if (! source.valid())
            source = getDeckTrackKey (deckIndex);   // first in: the project adopts its key
        if (! source.valid())
            return false;
        setProjectKey (source);
    }
    setDeckKeyMatchMode (deckIndex, mode);
    return true;
}

juce::String MainPluginProcessor::getDeckTimePitchStatus (int deckIndex) const
{
    if (! juce::isPositiveAndBelow (deckIndex, numDecks))
        return {};

    const auto deck = deckPrefix (deckIndex);
    const float matchShift = (float) getDeckKeyMatchShift (deckIndex);
    const bool preservePitch = getBoolParam (deck + "KeyLock")
        || (getDeckKeyMatchMode (deckIndex) != stemdeck::keymatch::Mode::off && matchShift != 0.0f);

    const auto audio = deckAt (deckIndex).getLoadedAudio();
    const auto grid = deckGridWithUserMarkers (deckIndex,
                                                getDeckAnalysis (deckIndex));
    const auto plan = warpEngine.makePlan (sync.getSnapshot(), grid,
                                           audio ? audio->sourceSampleRate : currentSampleRate,
                                           audio ? (double) audio->numSourceSamples() : 0.0,
                                           getFloatParam (deck + "Pitch") + matchShift,
                                           preservePitch,
                                           getBoolParam ("beatSync")
                                               && getBoolParam (deck + "Sync"));
    return plan.statusLabel;
}

juce::String MainPluginProcessor::getDeckBeatSyncStatus (int deckIndex) const
{
    if (! juce::isPositiveAndBelow (deckIndex, numDecks))
        return {};

    const auto audio = deckAt (deckIndex).getLoadedAudio();
    const auto analysis = getDeckAnalysis (deckIndex);
    const auto deck = deckPrefix (deckIndex);
    const auto grid = deckGridWithUserMarkers (deckIndex, analysis);
    const auto transport = sync.getSnapshot();
    const auto plan = BeatSyncEngine::makePlaybackPlan (transport, grid,
                                                        audio ? audio->sourceSampleRate : currentSampleRate,
                                                        audio ? (double) audio->numSourceSamples() : 0.0,
                                                        getBoolParam ("beatSync")
                                                            && getBoolParam (deck + "Sync"));

    juce::String text = plan.statusLabel;
    if (analysis.detectedBpm > 1.0f)
        text += u8 (" \xe2\x80\xa2 detected ") + juce::String (analysis.detectedBpm, 1);
    if (! analysis.beatGridSamples.empty())
        text += u8 (" \xe2\x80\xa2 ") + juce::String ((int) analysis.beatGridSamples.size()) + " beats";
    if (! analysis.transientAnchorSamples.empty())
        text += u8 (" \xe2\x80\xa2 ") + juce::String ((int) analysis.transientAnchorSamples.size()) + " anchors";
    return text;
}

MainPluginProcessor::DeckSyncPhase MainPluginProcessor::getDeckSyncPhase (int deckIndex) const
{
    DeckSyncPhase r;
    if (! juce::isPositiveAndBelow (deckIndex, numDecks))
        return r;

    const auto audio = deckAt (deckIndex).getLoadedAudio();
    if (audio == nullptr || audio->sourceSampleRate <= 0.0 || audio->numSourceSamples() <= 1)
        return r;

    // Rebuild the SAME grid + plan the audio path uses so the readout matches reality.
    const auto deck = deckPrefix (deckIndex);
    const auto grid = deckGridWithUserMarkers (deckIndex, getDeckAnalysis (deckIndex));
    const auto transport = sync.getSnapshot();
    const auto plan = BeatSyncEngine::makePlaybackPlan (transport, grid,
                                                        audio->sourceSampleRate,
                                                        (double) audio->numSourceSamples(),
                                                        getBoolParam ("beatSync")
                                                            && getBoolParam (deck + "Sync"),
                                                        true, deckAt (deckIndex).getSyncOffsetBeats());

    r.active = plan.syncEnabled;
    if (! plan.syncEnabled)
        return r;   // armed but host not playing → not phase-locked, no measured offset

    const double sourceBeatLen = audio->sourceSampleRate * 60.0 / juce::jmax (1.0f, plan.sourceBpm);
    if (sourceBeatLen <= 1.0)
        return r;

    // Compare the deck's playhead with the same warped source position used by the
    // audio path.  Anchor/groove corrections must affect the telemetry as well as
    // playback or the UI can report a false phase error after a manual grid edit.
    const double sourceLen = (double) audio->numSourceSamples();
    const double correctedBeat = transport.ppqPosition
                               + (double) grid.manualGridCorrectionBeats
                               - grid.downbeatPositionBeats;
    const double strictSamples = std::fmod (correctedBeat * sourceBeatLen, sourceLen);
    const double idealSamples  = plan.hasLockedSourcePosition
                               ? plan.lockedSourcePositionSamples
                               : strictSamples;
    const double actualSamples = deckAt (deckIndex).getPlayheadReferenceSamples();

    double errBeats = (actualSamples - idealSamples - deckAt (deckIndex).getSyncOffsetSamples()) / sourceBeatLen;
    errBeats -= std::round (errBeats);                        // wrap to [-0.5, +0.5] beat
    r.offset = juce::jlimit (-1.0f, 1.0f, (float) (errBeats * 2.0));   // ±1.0 == ±half beat

    // Measure phase including a deliberate seek/phrase offset. Free-drift is
    // tempo-only and is never presented as phase-locked.
    const bool lockingMode = grid.syncMode != BeatSyncEngine::SyncMode::freeDrift;
    r.locked = lockingMode && std::abs (r.offset) < 0.12f;
    return r;
}

BeatSyncEngine::TrackBeatGrid MainPluginProcessor::deckGridWithUserMarkers (
    int deckIndex, const TrackAnalysis& analysis) const
{
    if (! juce::isPositiveAndBelow (deckIndex, numDecks))
        return {};
    const auto deck = deckPrefix (deckIndex);
    auto grid = BeatSyncEngine::makeGrid (
        analysis, getFloatParam (deck + "Bpm"),
        getFloatParam (deck + "BeatOffset"),
        getFloatParam (deck + "Downbeat"),
        BeatSyncEngine::tempoInterpretationFromChoice ((int) std::round (
            getFloatParam (deck + "TempoInterpretation"))),
        BeatSyncEngine::syncModeFromChoice ((int) std::round (
            getFloatParam (deck + "SyncMode"))), syncRules());
    BeatSyncEngine::applyUserWarpMarkers (grid, warpMarkersForGrid (deckIndex));
    return grid;
}

std::vector<MainPluginProcessor::DeckBeatGridLine>
MainPluginProcessor::getDeckBeatGridLines (int deckIndex) const
{
    if (! juce::isPositiveAndBelow (deckIndex, numDecks))
        return {};

    const auto audio = deckAt (deckIndex).getLoadedAudio();
    if (audio == nullptr || audio->sourceSampleRate <= 0.0)
        return {};

    // The renderer plays from the refined analysis once it lands; drawing from the
    // load-time one showed no beat lines at all, or lines the audio did not follow.
    const auto analysis = getDeckAnalysis (deckIndex);
    const auto grid = deckGridWithUserMarkers (deckIndex, analysis);
    std::vector<DeckBeatGridLine> lines;
    lines.reserve (grid.warpMarkers.size());
    for (const auto& marker : grid.warpMarkers)
        if (! marker.transientAnchor)
            lines.push_back ({ marker.sourceSample / audio->sourceSampleRate,
                               marker.projectBeat, false });
    std::sort (lines.begin(), lines.end(), [] (const auto& a, const auto& b)
               { return a.sourceSeconds < b.sourceSeconds; });

    if (! lines.empty())
    {
        // The same bars Line up and the beat counter use (see DeckBarGrid.h).
        const auto bars = stemdeck::DeckBarGrid::make (grid, analysis.beatsPerBar, audio->sourceSampleRate, (double) audio->numSourceSamples());
        const double shift = grid.manualGridCorrectionBeats * 60.0 / juce::jmax (1.0f, grid.effectiveSourceBpm());
        const double step = BeatSyncEngine::interpretationFactor (grid.interpretation);
        const double near = std::abs (step - std::round (step)) < 1.0e-6 ? 0.5 : 0.26;   // half or 3:2: some lines fall between beats
        for (auto& line : lines)
        {
            const double beat = bars.countAt (line.sourceSeconds + shift), whole = std::round (beat);
            line.downbeat = bars.valid() && std::abs (beat - whole) <= near && std::fmod (whole, (double) bars.meter) == 0.0;
        }
    }
    return lines;
}

stemdeck::DeckBarGrid MainPluginProcessor::getDeckBarGrid (int deckIndex) const
{
    if (! juce::isPositiveAndBelow (deckIndex, numDecks)) return {};
    const auto audio = deckAt (deckIndex).getLoadedAudio();
    if (audio == nullptr) return {};
    const auto analysis = getDeckAnalysis (deckIndex);
    const auto grid = deckGridWithUserMarkers (deckIndex, analysis);
    auto bars = stemdeck::DeckBarGrid::make (grid, analysis.beatsPerBar, audio->sourceSampleRate, (double) audio->numSourceSamples());
    // Strict, or Groove playing a line, that could not follow an uneven song.
    bars.unsteady = grid.playsLine() && grid.followBeat.empty() && isDeckTempoUneven (deckIndex);
    return bars;
}

std::vector<double> MainPluginProcessor::getDeckBeatGridSeconds (int deckIndex) const
{
    std::vector<double> seconds;
    for (const auto& line : getDeckBeatGridLines (deckIndex))
        seconds.push_back (line.sourceSeconds);
    return seconds;
}

std::vector<MainPluginProcessor::UserWarpMarker>
MainPluginProcessor::getDeckUserWarpMarkers (int deckIndex) const
{
    std::vector<UserWarpMarker> result;
    if (! juce::isPositiveAndBelow (deckIndex, numDecks)) return result;
    const auto root = apvts.state.getChildWithName ("USER_WARP_MARKERS");
    for (int i = 0; i < root.getNumChildren(); ++i)
    {
        const auto marker = root.getChild (i);
        if (! marker.hasType ("WARP")
            || (int) marker.getProperty ("deck", -1) != deckIndex)
            continue;
        result.push_back ({ (int) marker.getProperty ("id", 0),
                            (double) marker.getProperty ("projectBeat", 0.0),
                            (double) marker.getProperty ("sourceSeconds", 0.0) });
    }
    std::sort (result.begin(), result.end(), [] (const auto& a, const auto& b)
    { return a.projectBeat < b.projectBeat; });
    return result;
}

std::vector<BeatSyncEngine::WarpMarker>
MainPluginProcessor::warpMarkersForGrid (int deckIndex) const
{
    std::vector<BeatSyncEngine::WarpMarker> result;
    const auto audio = juce::isPositiveAndBelow (deckIndex, numDecks)
                         ? deckAt (deckIndex).getLoadedAudio() : nullptr;
    const double sampleRate = audio != nullptr && audio->sourceSampleRate > 0.0
                                ? audio->sourceSampleRate : currentSampleRate;
    const double bpm = juce::isPositiveAndBelow (deckIndex, numDecks)
                         ? juce::jmax (1.0f, getFloatParam (deckPrefix (deckIndex) + "Bpm"))
                         : 120.0;
    for (const auto& marker : getDeckUserWarpMarkers (deckIndex))
        result.push_back ({ marker.projectBeat,
                            marker.sourceSeconds * bpm / 60.0,
                            marker.sourceSeconds * sampleRate, false });
    return result;
}

int MainPluginProcessor::addDeckUserWarpMarker (int deckIndex,
                                                 double sourceSeconds)
{
    if (! juce::isPositiveAndBelow (deckIndex, numDecks)) return -1;
    const auto audio = deckAt (deckIndex).getLoadedAudio();
    if (audio == nullptr || audio->sourceSampleRate <= 0.0) return -1;
    sourceSeconds = juce::jlimit (0.0, getDeckTotalSeconds (deckIndex), sourceSeconds);
    const auto prefix = deckPrefix (deckIndex);
    const auto grid = BeatSyncEngine::makeGrid (
        getDeckAnalysis (deckIndex), getFloatParam (prefix + "Bpm"),
        getFloatParam (prefix + "BeatOffset"), getFloatParam (prefix + "Downbeat"),
        BeatSyncEngine::tempoInterpretationFromChoice ((int) std::round (
            getFloatParam (prefix + "TempoInterpretation"))),
        BeatSyncEngine::syncModeFromChoice ((int) std::round (
            getFloatParam (prefix + "SyncMode"))));
    const double sourceSample = sourceSeconds * audio->sourceSampleRate;
    double projectBeat = sourceSeconds * juce::jmax (1.0f,
        getFloatParam (prefix + "Bpm")) / 60.0;
    double nearest = std::numeric_limits<double>::max();
    for (const auto& marker : grid.warpMarkers)
        if (const double distance = std::abs (marker.sourceSample - sourceSample);
            distance < nearest)
        { nearest = distance; projectBeat = marker.projectBeat; }

    auto root = apvts.state.getChildWithName ("USER_WARP_MARKERS");
    if (! root.isValid())
    {
        root = juce::ValueTree ("USER_WARP_MARKERS");
        apvts.state.appendChild (root, &beatGridUndo);
    }
    int id = 1;
    for (int i = 0; i < root.getNumChildren(); ++i)
        id = juce::jmax (id, (int) root.getChild (i).getProperty ("id", 0) + 1);
    juce::ValueTree marker ("WARP");
    marker.setProperty ("id", id, nullptr);
    marker.setProperty ("deck", deckIndex, nullptr);
    marker.setProperty ("projectBeat", projectBeat, nullptr);
    marker.setProperty ("sourceSeconds", sourceSeconds, nullptr);
    root.appendChild (marker, &beatGridUndo);

    // Editable markers define an anchor map; switch from strict mode so the map is
    // audibly active rather than merely decorative.
    if (auto* syncMode = apvts.getParameter (prefix + "SyncMode"))
        syncMode->setValueNotifyingHost (syncMode->convertTo0to1 (2.0f));
    warpMarkerRevision[(size_t) deckIndex].fetch_add (1, std::memory_order_relaxed);
    gridPublishNeeded[(size_t) deckIndex].store (true, std::memory_order_release);
    triggerAsyncUpdate();
    return id;
}

bool MainPluginProcessor::moveDeckUserWarpMarker (int deckIndex, int markerId,
                                                   double sourceSeconds)
{
    if (! juce::isPositiveAndBelow (deckIndex, numDecks)) return false;
    auto root = apvts.state.getChildWithName ("USER_WARP_MARKERS");
    for (int i = 0; i < root.getNumChildren(); ++i)
    {
        auto marker = root.getChild (i);
        if ((int) marker.getProperty ("deck", -1) != deckIndex
            || (int) marker.getProperty ("id", -1) != markerId) continue;
        const auto audio = deckAt (deckIndex).getLoadedAudio();
        const auto grid = audio != nullptr
                        ? deckGridWithUserMarkers (deckIndex, getDeckAnalysis (deckIndex))
                        : BeatSyncEngine::TrackBeatGrid {};
        const double projectBeat = marker.getProperty ("projectBeat", 0.0);
        double minimum = 0.0;
        double maximum = getDeckTotalSeconds (deckIndex);
        constexpr double separationSeconds = 0.001;
        for (const auto& candidate : grid.warpMarkers)
        {
            if (candidate.transientAnchor || audio == nullptr
                || audio->sourceSampleRate <= 0.0)
                continue;
            const double seconds = candidate.sourceSample / audio->sourceSampleRate;
            if (candidate.projectBeat < projectBeat - 0.01)
                minimum = juce::jmax (minimum, seconds + separationSeconds);
            else if (candidate.projectBeat > projectBeat + 0.01)
            {
                maximum = juce::jmin (maximum, seconds - separationSeconds);
                break;
            }
        }
        marker.setProperty ("sourceSeconds", juce::jlimit (
            juce::jmin (minimum, maximum), juce::jmax (minimum, maximum),
            sourceSeconds), &beatGridUndo);
        warpMarkerRevision[(size_t) deckIndex].fetch_add (1, std::memory_order_relaxed);
        gridPublishNeeded[(size_t) deckIndex].store (true, std::memory_order_release);
        triggerAsyncUpdate();
        return true;
    }
    return false;
}

bool MainPluginProcessor::removeDeckUserWarpMarker (int deckIndex, int markerId)
{
    auto root = apvts.state.getChildWithName ("USER_WARP_MARKERS");
    for (int i = root.getNumChildren(); --i >= 0;)
    {
        const auto marker = root.getChild (i);
        if ((int) marker.getProperty ("deck", -1) != deckIndex
            || (int) marker.getProperty ("id", -1) != markerId) continue;
        root.removeChild (i, &beatGridUndo);
        warpMarkerRevision[(size_t) deckIndex].fetch_add (1, std::memory_order_relaxed);
        gridPublishNeeded[(size_t) deckIndex].store (true, std::memory_order_release);
        triggerAsyncUpdate();
        return true;
    }
    return false;
}

void MainPluginProcessor::clearDeckUserWarpMarkers (int deckIndex)
{
    auto root = apvts.state.getChildWithName ("USER_WARP_MARKERS");
    bool changed = false;
    for (int i = root.getNumChildren(); --i >= 0;)
        if ((int) root.getChild (i).getProperty ("deck", -1) == deckIndex)
        { root.removeChild (i, &beatGridUndo); changed = true; }
    if (changed)
    {
        warpMarkerRevision[(size_t) deckIndex].fetch_add (1, std::memory_order_relaxed);
        gridPublishNeeded[(size_t) deckIndex].store (true, std::memory_order_release);
        triggerAsyncUpdate();
    }
}

void MainPluginProcessor::beginDeckBeatGridEdit (
    int deckIndex, const juce::String& description)
{
    if (! juce::isPositiveAndBelow (deckIndex, numDecks)) return;
    beatGridUndo.beginNewTransaction (
        deckLabel (deckIndex) + " " + description);
}

void MainPluginProcessor::publishAllBeatGridEdits()
{
    for (int deck = 0; deck < kMaxChannels; ++deck)
    {
        warpMarkerRevision[(size_t) deck].fetch_add (1, std::memory_order_relaxed);
        gridPublishNeeded[(size_t) deck].store (true, std::memory_order_release);
    }
    triggerAsyncUpdate();
}

bool MainPluginProcessor::undoDeckBeatGridEdit()
{
    if (! beatGridUndo.undo()) return false;
    publishAllBeatGridEdits();
    return true;
}

bool MainPluginProcessor::redoDeckBeatGridEdit()
{
    if (! beatGridUndo.redo()) return false;
    publishAllBeatGridEdits();
    return true;
}

juce::String MainPluginProcessor::getWarpEngineStatus() const
{
    return warpEngine.getStatusSummary();
}

juce::StringArray MainPluginProcessor::getSupportedPluginHostFormats() const
{
    return hostGraph.getSupportedPluginFormats();
}

juce::String MainPluginProcessor::getPluginHostStatus() const
{
    return hostGraph.getStatusSummary();
}

juce::String MainPluginProcessor::getStemProviderStatus() const
{
    return stemProvider.getName() + u8 (" \xe2\x80\xa2 cache: ") + stemProvider.getCacheRoot().getFullPathName();
}

// Is a neural stem model actually available (compiled in + a model file present)?
// This is what decides whether an AI split runs on the neural net vs the DSP/CLI path.
bool MainPluginProcessor::isNeuralStemAvailable() const
{
    if (stemProvider.supportsProgressivePlayback()) return true;
    std::call_once (neuralStemAvailabilityOnce, [this]
    {
        neuralStemModelAvailable = NeuralStemEngine::isCompiledIn()
                                && NeuralStemEngine::defaultModelFile().existsAsFile();
    });
    return neuralStemModelAvailable;
}

juce::String MainPluginProcessor::getDeckStemProviderStatus (int deckIndex) const
{
    if (! juce::isPositiveAndBelow (deckIndex, numDecks))
        return {};

    const auto path = getDeckPath (deckIndex);
    if (path.isEmpty())
        return "Drop audio to enable stems";
    const auto status = stemProvider.getStatusForSource (juce::File (path));
    juce::String text = status.headline;
    if (status.sourceFile.existsAsFile())
        text += u8 (" \xe2\x80\xa2 ") + juce::String (status.readyCoreStems) + "/" + juce::String (status.totalCoreStems) + " stems";
    if (status.jobQueued && ! status.jobRunning)
        text += u8 (" \xe2\x80\xa2 queued");
    if (status.jobRunning)
        text += u8 (" \xe2\x80\xa2 processing");
    if (status.detail.isNotEmpty())
        text += u8 (" \xe2\x80\xa2 ") + status.detail;
    text += " / " + getDeckStemReadiness (deckIndex).detail;
    // Surface which engine an AI split will use — neural net (model present) vs the
    // always-available DSP/CLI fallback.
    text += stemProvider.supportsProgressivePlayback() ? " / Native progressive"
            : isNeuralStemAvailable() ? u8 (" \xe2\x80\xa2 Neural")
                                   : status.backendConfigured ? " / external separator" : " / original mix";
    return text;
}

MainPluginProcessor::StemReadiness MainPluginProcessor::getDeckStemReadiness (int deckIndex) const
{
    StemReadiness readiness;
    if (! juce::isPositiveAndBelow (deckIndex, numDecks))
        return readiness;

    const auto original = deckAt (deckIndex).getLoadedAudio();
    readiness.sourcePlayable = original != nullptr && original->numSourceSamples() > 0;
    readiness.originalMixPlayback = deckAt (deckIndex).isOriginalMixPlayback();
    const auto path = getDeckPath (deckIndex);
    if (path.isEmpty())
    {
        readiness.detail = "Choose a song to prepare stems";
        return readiness;
    }

    const auto status = stemProvider.getStatusForSource (juce::File (path));
    readiness.canPrepare = status.backendConfigured;
    readiness.working = status.jobQueued || status.jobRunning;
    readiness.detail = status.detail.isNotEmpty() ? status.detail : status.headline;
    readiness.progress = std::isfinite (status.progress)
        ? juce::jlimit (0.0f, 0.99f, status.progress) : 0.0f;

    int full = 0, previews = 0, availableHere = 0;
    const auto position = deckAt (deckIndex).getPlayheadReferenceSamples();
    const auto referenceRate = original && original->sourceSampleRate > 0.0 ? original->sourceSampleRate : 44100.0;
    double commonAhead = std::numeric_limits<double>::max();
    for (int lane = DeckPlayer::drumsStem; lane <= DeckPlayer::vocalsStem; ++lane)
        if (const auto audio = deckAt (deckIndex).getStemAudio (lane))
        {
            if (audio->progressive != nullptr)
            {
                if (! audio->progressive->windows.empty()) ++previews;
                const auto lanePosition = position * audio->sourceSampleRate / referenceRate;
                const auto* window = audio->progressive->find (lanePosition);
                if (window && (! audio->progressive->directStemPlayback
                    || audio->progressive->hasReadCoverage (lanePosition, audio->numSourceSamples())))
                {
                    ++availableHere;
                    auto end = window->start + window->stems[0].getNumSamples();
                    while (const auto* next = audio->progressive->find ((double) end))
                        end = next->start + next->stems[0].getNumSamples();
                    commonAhead = juce::jmin (commonAhead, (end - lanePosition) / audio->sourceSampleRate);
                }
            }
            else if (audio->numSourceSamples() > 0)
            {
                ++full;
                const auto lanePosition = position * audio->sourceSampleRate / referenceRate;
                if (audio->streamed)
                {
                    // The renderer may be loading an EOF wrap/read-ahead region
                    // beyond its held audible cursor. Do not override that I/O
                    // priority from this message-thread readiness snapshot.
                    if (deckAt (deckIndex).isStemBuffering()) continue;
                    const auto view = audio->streamed->acquireReadView (lanePosition);
                    const auto first = juce::jmax<juce::int64> (0, (juce::int64) std::floor (lanePosition) - 7);
                    const auto last = juce::jmin<juce::int64> (audio->numSourceSamples() - 1,
                                                             (juce::int64) std::floor (lanePosition) + 8);
                    if (view.audio && first >= view.start && last < view.start + view.audio->getNumSamples())
                    {
                        ++availableHere;
                        commonAhead = juce::jmin (commonAhead,
                            (view.start + view.audio->getNumSamples() - lanePosition) / audio->sourceSampleRate);
                    }
                }
                else
                {
                    ++availableHere;
                    commonAhead = juce::jmin (commonAhead, (audio->numSourceSamples() - lanePosition) / audio->sourceSampleRate);
                }
            }
        }

    readiness.controlsReady = availableHere == 4;
    readiness.hasStemAudio = full > 0 || previews > 0;
    readiness.readyAheadSeconds = readiness.controlsReady ? juce::jmax (0.0, commonAhead) : 0.0;
    if (full == 4)
    {
        readiness.state = readiness.controlsReady ? StemReadinessState::ready : StemReadinessState::buffering;
        readiness.progress = 1.0f;
        readiness.detail = readiness.controlsReady ? "All four stems ready" : "Loading four stems at this position";
    }
    else if (full > 0 || previews > 0)
    {
        readiness.state = StemReadinessState::partial;
        readiness.detail = readiness.controlsReady
            ? "Four stems playable; preparing ahead"
            : (status.jobQueued || status.jobRunning)
                ? "Preparing four stems at this position"
                : "Stems unavailable here. Choose Original or retry preparation";
    }
    else if (status.jobQueued || status.jobRunning)
        readiness.state = StemReadinessState::preparing;
    else
        readiness.state = readiness.canPrepare ? StemReadinessState::original
                                               : StemReadinessState::unavailable;
    if (deckAt (deckIndex).isStemBuffering())
    {
        readiness.state = StemReadinessState::buffering;
        readiness.detail = readiness.originalMixPlayback || ! readiness.hasStemAudio ? "Buffering original audio"
            : full == 4 ? "Loading four stems at this position"
            : (status.jobQueued || status.jobRunning)
            ? "Buffering four stems; playback will resume here"
            : "Stem playback paused here. Choose Original or retry preparation";
    }
    if (readiness.originalMixPlayback && ! deckAt (deckIndex).isStemBuffering())
        readiness.detail = readiness.controlsReady ? "Original mix playing; four stems available"
            : (status.jobQueued || status.jobRunning) ? "Original mix mode; stems preparing separately"
                                                      : "Original mix mode; stems are not ready here";
    return readiness;
}

void MainPluginProcessor::setDeckOriginalMixPlayback (int deckIndex, bool enabled)
{
    if (! juce::isPositiveAndBelow (deckIndex, numDecks)) return;
    const auto channel = channelIdForSlot (deckIndex);
    if (channel < 0) return;
    {
        const juce::ScopedLock audioLock (getCallbackLock());
        eventDispatcher->dispatchParam (channelScope (channel),
            stemdeck::events::ParamId::originalMixPlayback, enabled ? 1.0 : 0.0);
    }
    logPerformanceEvent (recordingSampleCounter.load (std::memory_order_relaxed),
                         "parameter_change", deckNameFor (deckIndex), "original_mix_playback",
                         enabled ? "1" : "0");
}

float MainPluginProcessor::getDeckStemSeparationProgress (int deckIndex) const
{
    // Only a published complete stem set reports completion. An idle/failed job
    // must never look ready just because it is no longer in the work queue.
    return getDeckStemReadiness (deckIndex).progress;
}

bool MainPluginProcessor::isDeckTempoUneven (int deckIndex) const
{
    if (! juce::isPositiveAndBelow (deckIndex, numDecks)) return false;
    const auto refined = deckAt (deckIndex).getRefinedAnalysis();
    if (refined == nullptr) return false;
    // Asked on every page refresh: worked out once per analysis and tempo.
    const float bpm = getFloatParam (deckPrefix (deckIndex) + "Bpm");
    auto& known = unevenTempo[(size_t) deckIndex];
    if (known.analysis != refined || ! juce::exactlyEqual (known.bpm, bpm))
        known = { refined, bpm, BeatSyncEngine::describeFollow (*refined, bpm).uneven };
    return known.uneven;
}

std::uint16_t MainPluginProcessor::syncRuleFlags() const noexcept
{
    using namespace stemdeck::events;
    return (std::uint16_t) ((landsOnGrid() ? kFlagLandsOnGrid : 0)
                          | (syncRules() == BeatSyncEngine::Rules::current ? kFlagGrooveFollows : 0)
                          | (coherentStemPitchNow.load (std::memory_order_acquire) ? kFlagCoherentStemPitch : 0));
}

// How a synced track starts and how Groove follows (EventStream.h flags). Message thread.
void MainPluginProcessor::adoptStreamRules (const stemdeck::events::Header& header)
{
    using Rules = BeatSyncEngine::Rules;
    const auto has = [&] (std::uint16_t flag) { return (header.reserved & flag) != 0; };
    const int rules = (int) (! has (stemdeck::events::kFlagLandsOnGrid) ? Rules::original
                             : has (stemdeck::events::kFlagGrooveFollows) ? Rules::current : Rules::driftingGroove);
    coherentStemPitchNow.store (has (stemdeck::events::kFlagCoherentStemPitch), std::memory_order_release);
    if (syncRulesNow.exchange (rules, std::memory_order_acq_rel) == rules) return;
    for (auto& needed : gridPublishNeeded) needed.store (true, std::memory_order_release);
    triggerAsyncUpdate();
    handleUpdateNowIfNeeded();   // the beat grids must be ready before the next block
}
