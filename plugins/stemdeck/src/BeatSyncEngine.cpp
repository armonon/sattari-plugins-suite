#include "BeatSyncEngine.h"

#include <limits>

namespace
{
inline juce::String u8 (const char* s) { return juce::String (juce::CharPointer_UTF8 (s)); }
constexpr float fallbackBpm = 120.0f;

float sanitiseBpm (float bpm) noexcept
{
    return juce::jlimit (40.0f, 240.0f, std::isfinite (bpm) && bpm > 1.0f ? bpm : fallbackBpm);
}

// Strict sync's drift map: how far the music's beat has drifted from a steady grid
// at the song's tempo, smoothed over 65 beats, so Strict bends with a drifting
// performance (or a tempo read a fraction of a BPM off) but ignores the tracker's
// beat-to-beat jitter. A tempo typed in by the user means "play at this speed": the
// map is left empty and Strict stays a straight line.
constexpr int kFollowHalfWindow = 32;   // beats each side; 8 followed the tracker's own +-10 ms jitter
constexpr int kFollowMinBeats = 32;
void buildFollowMap (const TrackAnalysis& analysis, float userBpm, double beatLength,
                     std::vector<double>& followBeat, std::vector<double>& followSample,
                     BeatSyncEngine::FollowReport* report, bool oldMapSpacing = false, bool groove = false)
{
    BeatSyncEngine::FollowReport scratch;
    auto& rep = report != nullptr ? *report : scratch;
    rep = {};
    rep.beats = (int) analysis.beatGridSamples.size();
    auto refuse = [&] (const char* why) { rep.reason = why; followBeat.clear(); followSample.clear(); };
    const bool userSetTempo = analysis.detectedBpm > 1.0f && userBpm > 1.0f
        && std::abs (userBpm - analysis.detectedBpm) > analysis.detectedBpm * 0.001f;
    // Only the neural beats: on 30 real songs the DSP tracker's list had whole
    // sections at the wrong tempo (30+ beats per 8 s where 24 belong), and following
    // it pulled steady songs 190 ms off the grid.
    if (analysis.beatSource != TrackAnalysis::Source::neural) return refuse ("beats are not from the neural model");
    if (userSetTempo) return refuse ("the tempo was set by hand");
    if (! (beatLength > 1.0 && analysis.detectedBpm > 1.0f)) return refuse ("no tempo");
    if (rep.beats < kFollowMinBeats) return refuse ("too few beats");

    // Follow each beat's PHASE against a steady grid at the song's tempo, not the
    // beat count. The model drops to half time in breakdowns and outros and
    // sometimes locks to the off-beats for a stretch; counting beats then slips
    // whole beats (a first version ran 1.5 s off on a real song).
    const double gap = analysis.sampleRate * 60.0 / (double) analysis.detectedBpm;
    // A beat is only used if it sits within 0.15 of a beat of where the music is
    // expected to be; the expectation follows accepted beats slowly. Off-beat
    // stretches of any length are left out, and the true beat is picked up again
    // where it resumes. (Holding each half-beat jump instead leaked a 90-beat
    // off-beat stretch into the map, 130 ms off for the rest of the song.)
    std::vector<double> beats, phase;
    beats.reserve (analysis.beatGridSamples.size());
    phase.reserve (analysis.beatGridSamples.size());
    {
        const auto& all = analysis.beatGridSamples;
        // Start from the commonest phase of the first 32 beats (circular mean).
        double cx = 0.0, cy = 0.0;
        for (size_t i = 0; i < std::min<size_t> (32, all.size()); ++i)
        {
            const double a = juce::MathConstants<double>::twoPi * (all[i] / gap);
            cx += std::cos (a); cy += std::sin (a);
        }
        double expected = std::atan2 (cy, cx) / juce::MathConstants<double>::twoPi;
        // Groove also follows the song's tempo here, not only its phase: a song that
        // goes from 120 to 124 BPM left the expectation 0.15 of a beat behind near its
        // end, so the last beats were left out and the line ran 14 ms off there. Strict
        // keeps the phase-only rule its takes were recorded with.
        double drift = 0.0;
        for (const double b : all)
        {
            expected += drift;
            double off = b / gap - expected;
            off -= std::round (off);
            if (std::abs (off) > 0.15) continue;
            beats.push_back (b);
            phase.push_back (expected + off);
            expected += 0.1 * off;
            if (groove) drift += 0.005 * off;
        }
    }
    int count = (int) beats.size();
    rep.used = count;
    const int flips = rep.beats - count;   // beats left out
    if (count < 2 * kFollowHalfWindow + 17) return refuse ("too few beats on the beat");
    // Running median over 65 beats: ignores the tracker's jitter. Within 32 beats of
    // either end there is no full window: a one-sided median leans inward (60 ms on
    // a 1 BPM drift) and a shrinking one is raw jitter at the last beat (3% speed
    // jumps); see below for what the ends do instead.
    std::vector<double> smooth ((size_t) count), window;
    window.reserve ((size_t) (2 * kFollowHalfWindow + 1));
    const int h = kFollowHalfWindow, firstFull = h, lastFull = count - 1 - h;
    for (int i = firstFull; i <= lastFull; ++i)
    {
        window.assign (phase.begin() + (i - h), phase.begin() + (i + h + 1));
        std::nth_element (window.begin(), window.begin() + (long) window.size() / 2, window.end());
        smooth[(size_t) i] = window[window.size() / 2];
    }
    {
        // Near the ends: a centred MEAN over a shrinking window (at least 17 beats;
        // off-beats are already left out, so the median's robustness is not needed
        // and a centred mean does not lean). The last 8 beats carry that on
        // straight. Extending straight from beat 32 missed the curve of a 2 BPM
        // drift by 17 ms.
        constexpr int edge = 8;
        auto centredMean = [&] (int i)
        {
            const int w = juce::jmin (i, count - 1 - i);
            double sum = 0.0;
            for (int k = i - w; k <= i + w; ++k) sum += phase[(size_t) k];
            return sum / (double) (2 * w + 1);
        };
        for (int i = edge; i < firstFull; ++i)              smooth[(size_t) i] = centredMean (i);
        for (int i = lastFull + 1; i < count - edge; ++i)   smooth[(size_t) i] = centredMean (i);
        const double startSlope = (smooth[(size_t) edge + 8] - smooth[(size_t) edge]) / 8.0;
        const double endSlope   = (smooth[(size_t) (count - 1 - edge)] - smooth[(size_t) (count - 9 - edge)]) / 8.0;
        for (int i = 0; i < edge; ++i)
            smooth[(size_t) i] = smooth[(size_t) edge] + (i - edge) * startSlope;
        for (int i = count - edge; i < count; ++i)
            smooth[(size_t) i] = smooth[(size_t) (count - 1 - edge)] + (i - (count - 1 - edge)) * endSlope;
    }
    {
        std::vector<double> dev ((size_t) count);
        for (int i = 0; i < count; ++i) dev[(size_t) i] = std::abs (phase[(size_t) i] - smooth[(size_t) i]);
        std::nth_element (dev.begin(), dev.begin() + count / 2, dev.end());
        rep.jitterBeats = dev[(size_t) count / 2];
    }
    for (int i = 0; i + 2 * kFollowHalfWindow < count; ++i)
    {
        const int j = i + 2 * kFollowHalfWindow;
        rep.worstSpeed = juce::jmax (rep.worstSpeed, std::abs (smooth[(size_t) j] - smooth[(size_t) i]) * gap
                                                     / juce::jmax (1.0, beats[(size_t) j] - beats[(size_t) i]));
    }
    if (groove)
    {
        // Groove follows the song over about 16 beats: a straight line fitted to the beats
        // around each one, with a bell-shaped weight so the speed changes gently. Single
        // early or late beats are the song's own feel and stay as played. A plain average
        // leaned where the tempo was changing near the song's start and end.
        // 8 beats each side, as fitted. On the 30 FMAK songs (2026-12-17, x128/124) it
        // reads 11.1 ms typical off the grid, 24 of 28 within 20 ms, sharpness 0.982;
        // pulling halfway back to each beat gave 11.7 ms and no other gain.
        constexpr int w = 8;
        for (int i = 0; i < count; ++i)
        {
            double n = 0.0, x = 0.0, y = 0.0, xx = 0.0, xy = 0.0;
            for (int k = juce::jmax (0, i - w); k <= juce::jmin (count - 1, i + w); ++k)
            {
                const double d = k - i, v = phase[(size_t) k];
                const double weight = 0.5 + 0.5 * std::cos (juce::MathConstants<double>::pi * d / (double) (w + 1));
                n += weight; x += weight * d; xx += weight * d * d; y += weight * v; xy += weight * d * v;
            }
            const double line = (y * xx - x * xy) / (n * xx - x * x);
            smooth[(size_t) i] = line;
        }
    }
    int reference = 0;
    if (analysis.downbeatSample > 0.0)
        reference = (int) (std::min_element (beats.begin(), beats.end(), [&] (double a, double b)
            { return std::abs (a - analysis.downbeatSample) < std::abs (b - analysis.downbeatSample); }) - beats.begin());
    // Believable drift only: no stretch of 65 beats may need more than 2% of speed,
    // and a list that leaves out more than 3 beats in 10 is not trusted. On the 30
    // FMAK songs (2026-12-12) letting the 5 refused songs follow anyway (up to 85%
    // left out) moved them only 101->83, 85->77, 155->144 and 20->23 ms, and made
    // their speed jumpier; a jitter ceiling would not have caught the one beatless
    // song that follows (112369), which following helps (28 -> 2 ms).
    rep.uneven = flips > (count + flips) * 0.3 || rep.worstSpeed > 0.02;
    if (flips > (count + flips) * 0.3) return refuse ("too many beats are off the beat");
    if (rep.worstSpeed > 0.02) return refuse ("the drift would need too much speed");
    // One project beat per beat of the song, not per beat of the tempo knob: the knob
    // may be up to 0.1% off here, which ran the map 30 ms a minute off the beats.
    const double mapBeatLength = userBpm > 1.0f && ! oldMapSpacing ? beatLength * (double) userBpm / (double) analysis.detectedBpm : beatLength;
    followBeat.reserve ((size_t) count);
    followSample.reserve ((size_t) count);
    for (int i = 0; i < count; ++i)
    {
        // Straight Strict plays project beat p at p * beatLength. Each beat, moved to
        // its smoothed phase, belongs at the grid point it drifted from; the map
        // takes that grid point to the moved beat.
        const double drift = (smooth[(size_t) i] - smooth[(size_t) reference]) * gap;
        const double moved = beats[(size_t) i] - (phase[(size_t) i] - smooth[(size_t) i]) * gap;
        const double x = (moved - drift) / mapBeatLength;
        // Points left behind by a held flip or a doubled beat would fold back.
        if (! followBeat.empty() && x <= followBeat.back() + 0.25)
            continue;
        if (! followSample.empty() && moved <= followSample.back())
            return refuse ("the map would run backwards");
        followBeat.push_back (x);
        followSample.push_back (moved);
    }
    rep.follows = followBeat.size() >= 2;
    if (! rep.follows) refuse ("map too short");
}
}

BeatSyncEngine::FollowReport BeatSyncEngine::describeFollow (const TrackAnalysis& analysis, float userBpm)
{
    TrackBeatGrid g;
    g.originalDetectedBpm = analysis.detectedBpm;
    g.userBpm = sanitiseBpm (userBpm);
    const float bpm = g.effectiveSourceBpm();
    const double beatLength = analysis.sampleRate > 1.0 && bpm > 1.0f ? analysis.sampleRate * 60.0 / (double) bpm : 0.0;
    FollowReport r;
    std::vector<double> b, s;
    buildFollowMap (analysis, userBpm, beatLength, b, s, &r);
    return r;
}

float BeatSyncEngine::TrackBeatGrid::effectiveSourceBpm() const noexcept
{
    float bpm = sanitiseBpm (userBpm > 1.0f ? userBpm : originalDetectedBpm);

    bpm = (float) (bpm * interpretationFactor (interpretation));
    return juce::jlimit (40.0f, 240.0f, bpm);
}

juce::String BeatSyncEngine::TrackBeatGrid::interpretationLabel() const
{
    switch (interpretation)
    {
        case TempoInterpretation::halfTime:    return "half-time";
        case TempoInterpretation::doubleTime:  return "double-time";
        case TempoInterpretation::threeHalves: return "x1.5";
        case TempoInterpretation::twoThirds:   return "x2/3";
        case TempoInterpretation::normal:     break;
    }

    return "normal";
}

juce::String BeatSyncEngine::TrackBeatGrid::syncModeLabel() const
{
    switch (syncMode)
    {
        case SyncMode::groove:    return "Groove Sync";
        case SyncMode::anchor:    return "Anchor Sync";
        case SyncMode::freeDrift: return "Free Drift";
        case SyncMode::strict:    break;
    }

    return "Strict Sync";
}

BeatSyncEngine::TempoInterpretation BeatSyncEngine::tempoInterpretationFromChoice (int choiceIndex) noexcept
{
    switch (choiceIndex)
    {
        case 1:  return TempoInterpretation::halfTime;
        case 2:  return TempoInterpretation::doubleTime;
        case 3:  return TempoInterpretation::threeHalves;
        case 4:  return TempoInterpretation::twoThirds;
        default: break;
    }

    return TempoInterpretation::normal;
}

BeatSyncEngine::SyncMode BeatSyncEngine::syncModeFromChoice (int choiceIndex) noexcept
{
    switch (choiceIndex)
    {
        case 1:  return SyncMode::groove;
        case 2:  return SyncMode::anchor;
        case 3:  return SyncMode::freeDrift;
        default: break;
    }

    return SyncMode::strict;
}

juce::StringArray BeatSyncEngine::tempoInterpretationChoices()
{
    return { "Normal", "Half-time", "Double-time", "x1.5 (3:2)", "x2/3 (2:3)" };
}

juce::StringArray BeatSyncEngine::syncModeChoices()
{
    return { "Strict", "Groove", "Anchor", "Free Drift" };
}

BeatSyncEngine::TrackBeatGrid BeatSyncEngine::makeGrid (const TrackAnalysis& analysis,
                                                        float userBpm,
                                                        float manualGridCorrectionBeats,
                                                        float downbeatPositionBeats,
                                                        TempoInterpretation interpretation,
                                                        SyncMode syncMode,
                                                        Rules rules)
{
    TrackBeatGrid grid;
    grid.originalDetectedBpm = analysis.detectedBpm;
    grid.userBpm = sanitiseBpm (userBpm);
    grid.manualGridCorrectionBeats = juce::jlimit (-16.0f, 16.0f, manualGridCorrectionBeats);
    grid.downbeatPositionBeats = juce::jlimit (-64.0, 64.0, (double) downbeatPositionBeats);
    grid.interpretation = interpretation;
    grid.syncMode = syncMode;
    grid.beatGridSamples = analysis.beatGridSamples;
    grid.transientAnchorSamples = analysis.transientAnchorSamples;
    grid.detectedDownbeatSample = juce::jmax (0.0, analysis.downbeatSample);

    const float effectiveBpm = grid.effectiveSourceBpm();
    const double beatLength = analysis.sampleRate > 1.0 && effectiveBpm > 1.0f
        ? analysis.sampleRate * 60.0 / (double) effectiveBpm
        : 0.0;

    grid.warpMarkers.reserve (grid.beatGridSamples.size() + grid.transientAnchorSamples.size());
    int detectedDownbeatIndex = 0;
    if (! grid.beatGridSamples.empty() && analysis.downbeatSample > 0.0)
    {
        double nearestDistance = std::numeric_limits<double>::infinity();
        for (int i = 0; i < (int) grid.beatGridSamples.size(); ++i)
        {
            const double distance = std::abs (grid.beatGridSamples[(size_t) i]
                                              - analysis.downbeatSample);
            if (distance < nearestDistance)
            {
                nearestDistance = distance;
                detectedDownbeatIndex = i;
            }
        }
    }

    // Preserve the existing Downbeat parameter convention: the detected
    // downbeat's nominal sample/BPM coordinate is the project coordinate that
    // maps to its real source sample.  Adjacent analysed beats advance by exactly
    // one PROJECT beat even when their SOURCE spacing varies.  The old code used
    // sourceSample / nominalBeatLength on both sides of every marker, making the
    // mapping an identity transform and silently discarding tempo drift.
    //
    // A tempo interpretation (x2, /2, x1.5, x2/3) says the analysed grid is a
    // ratio of the real beat, so each analysed beat advances by that many
    // project beats. This step used to be fixed at 1, which made Anchor and
    // Groove sync ignore the interpretation entirely: the grid kept the wrong
    // density and only the downbeat offset and the track's end moved. Strict
    // sync was unaffected because it spaces beats from effectiveSourceBpm.
    // Only the interpretation scales the step, not a fine Bpm nudge: Anchor sync
    // follows the analysed beats, and a 0.3 BPM trim must not drift off them.
    const double analysedBeatStep = interpretationFactor (interpretation);
    const double downbeatProjectBeat = beatLength > 1.0
        ? analysis.downbeatSample / beatLength
        : (double) detectedDownbeatIndex;
    for (size_t i = 0; i < grid.beatGridSamples.size(); ++i)
    {
        const double sourceBeat = beatLength > 1.0 ? grid.beatGridSamples[i] / beatLength : (double) i;
        const double projectBeat = downbeatProjectBeat
                                 + analysedBeatStep * (double) ((int) i - detectedDownbeatIndex);
        grid.warpMarkers.push_back ({ projectBeat, sourceBeat,
                                      grid.beatGridSamples[i], false });
    }

    for (double anchorSample : grid.transientAnchorSamples)
    {
        const double sourceBeat = beatLength > 1.0 ? anchorSample / beatLength : 0.0;
        double projectBeat = sourceBeat;

        // Locate a transient inside the analysed beat grid and give it the same
        // fractional project-beat coordinate as its position between the two
        // surrounding beats.  This retains intentional microtiming without
        // letting a transient create a discontinuity in the warp curve.
        if (grid.beatGridSamples.size() >= 2)
        {
            const auto upper = std::upper_bound (grid.beatGridSamples.begin(),
                                                 grid.beatGridSamples.end(),
                                                 anchorSample);
            if (upper == grid.beatGridSamples.begin())
            {
                const double span = juce::jmax (1.0,
                    grid.beatGridSamples[1] - grid.beatGridSamples[0]);
                projectBeat = grid.warpMarkers[0].projectBeat
                            + analysedBeatStep * (anchorSample - grid.beatGridSamples[0]) / span;
            }
            else if (upper == grid.beatGridSamples.end())
            {
                const size_t last = grid.beatGridSamples.size() - 1;
                const double span = juce::jmax (1.0,
                    grid.beatGridSamples[last] - grid.beatGridSamples[last - 1]);
                projectBeat = grid.warpMarkers[last].projectBeat
                            + analysedBeatStep * (anchorSample - grid.beatGridSamples[last]) / span;
            }
            else
            {
                const size_t right = (size_t) std::distance (grid.beatGridSamples.begin(), upper);
                const size_t left = right - 1;
                const double span = juce::jmax (1.0,
                    grid.beatGridSamples[right] - grid.beatGridSamples[left]);
                const double phase = (anchorSample - grid.beatGridSamples[left]) / span;
                projectBeat = grid.warpMarkers[left].projectBeat + analysedBeatStep * phase;
            }
        }

        grid.warpMarkers.push_back ({ projectBeat, sourceBeat, anchorSample, true });
    }

    std::sort (grid.warpMarkers.begin(), grid.warpMarkers.end(), [] (const WarpMarker& a, const WarpMarker& b)
    {
        if (std::abs (a.projectBeat - b.projectBeat) < 1.0e-6)
            return a.transientAnchor && ! b.transientAnchor;
        return a.projectBeat < b.projectBeat;
    });

    // Strict sync's drift map (see buildFollowMap).
    grid.grooveFollows = rules == Rules::current;
    if (grid.playsLine() && strictFollowsBeats.load (std::memory_order_relaxed))
        buildFollowMap (analysis, userBpm, beatLength, grid.followBeat, grid.followSample, nullptr,
                        rules == Rules::original, syncMode == SyncMode::groove);

    if (grid.warpMarkers.size() >= 2 && analysis.durationSeconds > 0.0
        && analysis.sampleRate > 1.0)
    {
        const double sourceLength = analysis.durationSeconds * analysis.sampleRate;
        const auto& first = grid.warpMarkers.front();
        const auto& last  = grid.warpMarkers.back();
        const double coveredSource = juce::jmax (1.0, last.sourceSample - first.sourceSample);
        const double beatsPerSample = (last.projectBeat - first.projectBeat) / coveredSource;
        grid.projectLengthBeats = juce::jmax (
            1.0,
            last.projectBeat + (sourceLength - last.sourceSample) * beatsPerSample);
    }

    return grid;
}

void BeatSyncEngine::applyUserWarpMarkers (
    TrackBeatGrid& grid, const std::vector<WarpMarker>& userMarkers)
{
    for (const auto& marker : userMarkers)
    {
        if (! std::isfinite (marker.projectBeat)
            || ! std::isfinite (marker.sourceSample)
            || marker.sourceSample < 0.0)
            continue;
        grid.warpMarkers.erase (std::remove_if (
            grid.warpMarkers.begin(), grid.warpMarkers.end(),
            [&marker] (const auto& existing)
            { return std::abs (existing.projectBeat - marker.projectBeat) < 0.01; }),
            grid.warpMarkers.end());
        grid.warpMarkers.push_back (marker);
        // A beat placed by hand counts in Groove too: there the line goes through it.
        auto& xb = grid.followBeat; auto& ys = grid.followSample;
        if (grid.syncMode != SyncMode::groove || xb.size() < 2) continue;
        const auto from = std::lower_bound (xb.begin(), xb.end(), marker.projectBeat - 0.5) - xb.begin();
        const auto to = std::upper_bound (xb.begin(), xb.end(), marker.projectBeat + 0.5) - xb.begin();
        if ((from > 0 && ys[(size_t) from - 1] >= marker.sourceSample)
            || (to < (long) ys.size() && ys[(size_t) to] <= marker.sourceSample)) continue;   // would run backwards
        xb.erase (xb.begin() + from, xb.begin() + to);                ys.erase (ys.begin() + from, ys.begin() + to);
        xb.insert (xb.begin() + from, marker.projectBeat);            ys.insert (ys.begin() + from, marker.sourceSample);
    }
    // Played straight, there is no line to bend: hand-placed beats need the marker map.
    if (! userMarkers.empty() && grid.syncMode == SyncMode::groove && grid.followBeat.empty())
        grid.grooveFollows = false;
    std::sort (grid.warpMarkers.begin(), grid.warpMarkers.end(),
               [] (const auto& a, const auto& b)
               {
                   if (std::abs (a.projectBeat - b.projectBeat) < 1.0e-6)
                       return ! a.transientAnchor && b.transientAnchor;
                   return a.projectBeat < b.projectBeat;
               });
}

double BeatSyncEngine::sourceSampleForProjectBeat (
    const TrackBeatGrid& grid, double projectBeat,
    double sourceBeatLengthSamples, double sourceLengthSamples)
{
    return mapBeatThroughWarpMarkers (grid, projectBeat,
                                      sourceBeatLengthSamples,
                                      sourceLengthSamples, false);
}

double BeatSyncEngine::playedSourceSample (const TrackBeatGrid& grid, double projectBeat,
                                           double beatLength, double sourceLength)
{
    if (grid.playsLine()) return strictMapSample (grid, projectBeat, beatLength);
    if (grid.syncMode == SyncMode::freeDrift) return projectBeat * beatLength;
    return mapBeatThroughWarpMarkers (grid, projectBeat, beatLength, sourceLength, grid.syncMode == SyncMode::groove);
}

double BeatSyncEngine::wrapPositive (double value, double length) noexcept
{
    if (length <= 1.0 || ! std::isfinite (value))
        return 0.0;

    double wrapped = std::fmod (value, length);
    if (wrapped < 0.0)
        wrapped += length;
    return wrapped;
}

double BeatSyncEngine::strictMapSample (const TrackBeatGrid& grid, double projectBeat, double beatLength)
{
    const auto& xb = grid.followBeat;
    const auto& ys = grid.followSample;
    if (xb.size() < 2 || xb.size() != ys.size())
        return projectBeat * beatLength;
    // Outside the map, carry on at the song's tempo from its end points. The
    // slope of one end segment is one beat's jitter: it read as 3% fast.
    if (projectBeat <= xb.front()) return ys.front() + (projectBeat - xb.front()) * beatLength;
    if (projectBeat >= xb.back())  return ys.back()  + (projectBeat - xb.back())  * beatLength;
    const size_t hi = (size_t) (std::upper_bound (xb.begin(), xb.end(), projectBeat) - xb.begin());
    const size_t lo = hi - 1;
    return ys[lo] + (projectBeat - xb[lo]) / juce::jmax (1.0e-9, xb[hi] - xb[lo]) * (ys[hi] - ys[lo]);
}

double BeatSyncEngine::strictSourceSample (const TrackBeatGrid& grid, double projectBeat,
                                           double beatLength, double sourceLength)
{
    const double sample = strictMapSample (grid, projectBeat, beatLength);
    // A song whose first beat is at its very start maps a few samples below zero
    // there; wrapping that jumped playback to the song's END. Only a project
    // position that is itself before the song may wrap.
    if (sample < 0.0 && projectBeat >= 0.0)
        return 0.0;
    return wrapPositive (sample, sourceLength);
}

double BeatSyncEngine::projectBeatForSourceSample (const TrackBeatGrid& grid,
    double sample, double beatLength, double sourceLength)
{
    if (beatLength <= 1.0 || sourceLength <= 1.0) return 0;
    sample = wrapPositive (sample, sourceLength);
    if (grid.playsLine() && grid.followBeat.size() >= 2)
    {
        // Invert the smoothed map; it rises, so a bisection finds the beat.
        double lo = grid.followBeat.front() - grid.followSample.front() / beatLength - 4.0;
        double hi = grid.followBeat.back() + (sourceLength - grid.followSample.back()) / beatLength + 4.0;
        for (int i = 0; i < 60; ++i)
        {
            const double mid = 0.5 * (lo + hi);
            (strictMapSample (grid, mid, beatLength) < sample ? lo : hi) = mid;
        }
        return 0.5 * (lo + hi);
    }
    if (grid.playsLine() || grid.syncMode == SyncMode::freeDrift)
        return sample / beatLength;
    double lo = 0, hi = grid.projectLengthBeats > 1.0
        ? grid.projectLengthBeats : sourceLength / beatLength;
    for (int i = 0; i < 48; ++i)
    {
        const double mid = (lo + hi) * 0.5;
        if (mapBeatThroughWarpMarkers (grid, mid, beatLength, sourceLength,
                                      grid.syncMode == SyncMode::groove) < sample) lo = mid;
        else hi = mid;
    }
    return (lo + hi) * 0.5;
}

double BeatSyncEngine::mapBeatThroughWarpMarkers (const TrackBeatGrid& grid,
                                                  double projectBeat,
                                                  double sourceBeatLengthSamples,
                                                  double sourceLengthSamples,
                                                  bool localGroove)
{
    if (sourceBeatLengthSamples <= 1.0 || sourceLengthSamples <= 1.0)
        return 0.0;

    if (grid.warpMarkers.size() < 2)
        return wrapPositive (projectBeat * sourceBeatLengthSamples, sourceLengthSamples);

    const double nominalLengthBeats = sourceLengthSamples / sourceBeatLengthSamples;
    const double projectLength = grid.projectLengthBeats > 1.0
                               ? grid.projectLengthBeats : nominalLengthBeats;
    const auto wrappedBeat = wrapPositive (projectBeat, projectLength);
    const WarpMarker* previous = nullptr;
    const WarpMarker* next = nullptr;

    const auto upper = std::upper_bound (grid.warpMarkers.begin(), grid.warpMarkers.end(), wrappedBeat,
        [] (double beat, const WarpMarker& marker) { return beat < marker.projectBeat; });
    if (upper != grid.warpMarkers.end()) next = &*upper;
    if (upper != grid.warpMarkers.begin()) previous = &*std::prev (upper);

    // The analysed grid normally begins near the first audible beat and ends
    // before a trailing tail.  Treat the track edges as virtual markers so intro
    // and outro playback remain continuous instead of pinning to the nearest beat.
    WarpMarker startEdge { 0.0, 0.0, 0.0, false };
    WarpMarker endEdge { projectLength, nominalLengthBeats,
                         sourceLengthSamples, false };
    if (previous == nullptr)
        previous = &startEdge;
    if (next == nullptr)
        next = &endEdge;

    const double span = juce::jmax (0.0001,
                                    next->projectBeat - previous->projectBeat);
    const double phase = juce::jlimit (0.0, 1.0,
        (wrappedBeat - previous->projectBeat) / span);
    const double strictSample = wrappedBeat * sourceBeatLengthSamples;
    const double warpedSample = previous->sourceSample
                              + phase * (next->sourceSample - previous->sourceSample);

    if (localGroove)
    {
        // Groove Sync keeps transient-derived microtiming but limits correction so
        // the track never drifts far away from the master grid.
        const double maxGroovePush = sourceBeatLengthSamples * 0.20;
        const double grooveDelta = juce::jlimit (-maxGroovePush, maxGroovePush, warpedSample - strictSample);
        return wrapPositive (strictSample + grooveDelta, sourceLengthSamples);
    }

    return wrapPositive (warpedSample, sourceLengthSamples);
}

double BeatSyncEngine::beatOffsetForSample (const TransportSync::Snapshot& transport, const TrackBeatGrid& grid,
    double referenceSampleRate, double sourceLengthSamples, double sourceSample)
{
    const double beatLength = referenceSampleRate * 60.0 / (double) juce::jmax (1.0f, grid.effectiveSourceBpm());
    return projectBeatForSourceSample (grid, sourceSample, beatLength, sourceLengthSamples)
         - (transport.ppqPosition + (double) grid.manualGridCorrectionBeats - grid.downbeatPositionBeats);
}

double BeatSyncEngine::landingPhase (const TrackBeatGrid& grid, double referenceSampleRate,
                                     double sourceLengthSamples, double deckBeatOffset, double nearSample)
{
    // With a downbeat set by hand (or imported) the song's beats are whole project
    // beats from it, so a whole offset lands. A grid nudge moves it by its own amount.
    if (std::abs (grid.downbeatPositionBeats) > 1.0e-6) return std::remainder (deckBeatOffset, 1.0);
    // Every point of the beat-following map is a beat, all at one phase.
    if (grid.playsLine() && ! grid.followBeat.empty())
        return std::remainder (deckBeatOffset - grid.followBeat.front(), 1.0);

    const double beatLength = referenceSampleRate * 60.0 / (double) juce::jmax (1.0f, grid.effectiveSourceBpm());
    const auto phaseAt = [&] (double sample)
    { return projectBeatForSourceSample (grid, sample, beatLength, sourceLengthSamples); };
    double origin = phaseAt (grid.detectedDownbeatSample);
    // Groove, and Strict at a steady speed, let the song drift: by the middle, its beats
    // can be far from where the first downbeat would put them (188 ms on a song going
    // from 120 to 122 BPM). So the 16 beats around the starting place decide; one beat
    // alone can sit 68 ms off its neighbours. Anchor passes through every beat, where
    // this gives the same answer. Not with a half or 3:2 tempo reading, whose beats do
    // not share a phase.
    const float factor = interpretationFactor (grid.interpretation);
    const auto& beats = grid.beatGridSamples;
    if (beats.size() >= 8 && std::abs (factor - std::round (factor)) < 1.0e-6f)
    {
        const int at = (int) (std::lower_bound (beats.begin(), beats.end(), nearSample) - beats.begin());
        const int from = juce::jlimit (0, juce::jmax (0, (int) beats.size() - 16), at - 8);
        double x = 0.0, y = 0.0;
        for (int i = from; i < juce::jmin (from + 16, (int) beats.size()); ++i)
        {
            const double a = juce::MathConstants<double>::twoPi * phaseAt (beats[(size_t) i]);
            x += std::cos (a); y += std::sin (a);
        }
        if (x * x + y * y > 16.0)   // they agree; otherwise keep the downbeat
            origin = std::atan2 (y, x) / juce::MathConstants<double>::twoPi;
    }
    return std::remainder (deckBeatOffset - origin, 1.0);
}

double BeatSyncEngine::snapBeatOffset (const TransportSync::Snapshot& transport, const TrackBeatGrid& grid,
    double referenceSampleRate, double sourceLengthSamples, double deckBeatOffset, double phase, bool cued, double nearSample)
{
    double snapped = deckBeatOffset - std::remainder (
        landingPhase (grid, referenceSampleRate, sourceLengthSamples, deckBeatOffset, nearSample) - phase, 1.0);
    if (cued)
    {
        const double first = beatOffsetForSample (transport, grid, referenceSampleRate, sourceLengthSamples, 0.0);
        if (snapped < first) snapped += std::ceil (first - snapped);
    }
    return snapped;
}

BeatSyncEngine::PlaybackPlan BeatSyncEngine::makePlaybackPlan (const TransportSync::Snapshot& transport,
                                                               const TrackBeatGrid& grid,
                                                               double referenceSampleRate,
                                                               double sourceLengthSamples,
                                                               bool globalBeatSyncEnabled,
                                                               bool wantStatus,
                                                               double deckBeatOffset)
{
    PlaybackPlan plan;
    plan.syncMode = grid.syncMode;
    plan.masterBpm = transport.bpm > 1.0 ? transport.bpm : 120.0;
    plan.masterBeatPosition = transport.ppqPosition;
    plan.sourceBpm = grid.effectiveSourceBpm();
    plan.tempoRatio = globalBeatSyncEnabled
        ? juce::jlimit (0.25f, 4.0f, (float) plan.masterBpm / plan.sourceBpm) : 1.0f;
    plan.syncEnabled = globalBeatSyncEnabled && transport.hostPlaying && std::isfinite (transport.ppqPosition);

    const double sourceBeatLength = referenceSampleRate > 1.0 && plan.sourceBpm > 1.0f
        ? referenceSampleRate * 60.0 / (double) plan.sourceBpm
        : 0.0;

    double correctedProjectBeat = transport.ppqPosition
                                + (double) grid.manualGridCorrectionBeats
                                - grid.downbeatPositionBeats
                                + deckBeatOffset;
    // A deck cued on the song's first sample sits a rounding error before it;
    // wrapping that would play the song's end.
    if (deckBeatOffset != 0.0 && correctedProjectBeat < 0.0 && correctedProjectBeat > -1.0e-6)
        correctedProjectBeat = 0.0;

    if (plan.syncEnabled && sourceBeatLength > 1.0 && sourceLengthSamples > 1.0)
    {
        switch (grid.syncMode)
        {
            case SyncMode::freeDrift:
                plan.hasLockedSourcePosition = false;
                break;

            case SyncMode::groove:
                plan.lockedSourcePositionSamples = grid.playsLine()
                    ? strictSourceSample (grid, correctedProjectBeat, sourceBeatLength, sourceLengthSamples)
                    : mapBeatThroughWarpMarkers (grid, correctedProjectBeat, sourceBeatLength, sourceLengthSamples, true);
                plan.hasLockedSourcePosition = true;
                break;

            case SyncMode::anchor:
                plan.lockedSourcePositionSamples = mapBeatThroughWarpMarkers (grid, correctedProjectBeat, sourceBeatLength, sourceLengthSamples, false);
                plan.hasLockedSourcePosition = true;
                break;

            case SyncMode::strict:
                plan.lockedSourcePositionSamples = strictSourceSample (grid, correctedProjectBeat, sourceBeatLength, sourceLengthSamples);
                plan.hasLockedSourcePosition = true;
                break;
        }
        if (grid.playsLine() && grid.followBeat.size() >= 2)
        {
            // Play at the smoothed map's local speed, so the playhead stays on it
            // instead of being pulled back by phase correction.
            // Taken from the map itself, unwrapped and unclamped: at the song's
            // start the clamped position does not move, which read as 0.47x.
            constexpr double step = 0.01;
            const double delta = strictMapSample (grid, correctedProjectBeat + step, sourceBeatLength)
                               - strictMapSample (grid, correctedProjectBeat, sourceBeatLength);
            if (delta > 0)
                plan.tempoRatio = juce::jlimit (0.25f, 4.0f,
                    (float) (delta / step * plan.masterBpm / (60.0 * referenceSampleRate)));
        }
        if (grid.syncMode == SyncMode::anchor || (grid.syncMode == SyncMode::groove && ! grid.playsLine()))
        {
            // The stretcher must follow the local warp slope, not just the
            // song-wide median BPM. Otherwise variable-tempo tracks accumulate
            // phase error until the discontinuity recovery fires.
            constexpr double step = 0.001;
            const double ahead = mapBeatThroughWarpMarkers (grid, correctedProjectBeat + step,
                sourceBeatLength, sourceLengthSamples, grid.syncMode == SyncMode::groove);
            double delta = ahead - plan.lockedSourcePositionSamples;
            if (delta < -sourceLengthSamples * 0.5) delta += sourceLengthSamples;
            if (delta > 0)
                plan.tempoRatio = juce::jlimit (0.25f, 4.0f,
                    (float) (delta / step * plan.masterBpm / (60.0 * referenceSampleRate)));
        }
    }

    // The status label is UI-only and allocates several juce::Strings; the audio
    // thread passes wantStatus=false so processBlock stays allocation-free.
    if (wantStatus)
    {
        juce::String mode;
        switch (grid.syncMode)
        {
            case SyncMode::groove:    mode = "Groove Sync"; break;
            case SyncMode::anchor:    mode = "Anchor Sync"; break;
            case SyncMode::freeDrift: mode = "Free Drift"; break;
            case SyncMode::strict:    mode = "Strict Sync"; break;
        }

        plan.statusLabel = mode + u8 (" \xe2\x80\xa2 ") + juce::String (plan.sourceBpm, 1) + u8 ("\xe2\x86\x92") + juce::String (plan.masterBpm, 1) + u8 (" BPM \xe2\x80\xa2 ") + grid.interpretationLabel();
        if (! globalBeatSyncEnabled)
            plan.statusLabel = "Independent playback";
        else if (! plan.syncEnabled)
            plan.statusLabel += u8 (" \xe2\x80\xa2 armed");
        else if (plan.hasLockedSourcePosition)
            plan.statusLabel += u8 (" \xe2\x80\xa2 grid-locked");
        else
            plan.statusLabel += u8 (" \xe2\x80\xa2 tempo drift");
    }

    return plan;
}
