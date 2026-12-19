#pragma once

#include <JuceHeader.h>
#include "TrackAnalysis.h"
#include "TransportSync.h"

class BeatSyncEngine
{
public:
    // How the analysed grid relates to the track's real tempo. A wrong
    // detection is almost always a simple ratio of the truth: 2:1 / 1:2, or
    // 3:2 / 2:3 (drum & bass read at two thirds of its tempo). APPEND ONLY:
    // the value is a captured event and a saved choice index.
    enum class TempoInterpretation
    {
        normal = 0,
        halfTime,
        doubleTime,
        threeHalves,   // real tempo is 1.5x the analysed grid
        twoThirds,     // real tempo is 2/3 of the analysed grid
    };

    // Project beats per analysed beat (and the multiplier on the detected BPM).
    static double interpretationFactor (TempoInterpretation t) noexcept
    {
        switch (t)
        {
            case TempoInterpretation::halfTime:    return 0.5;
            case TempoInterpretation::doubleTime:  return 2.0;
            case TempoInterpretation::threeHalves: return 1.5;
            case TempoInterpretation::twoThirds:   return 2.0 / 3.0;
            case TempoInterpretation::normal:      break;
        }
        return 1.0;
    }

    enum class SyncMode
    {
        strict = 0,
        groove,
        anchor,
        freeDrift
    };

    // Which sync rules a take was heard with (EventStream.h flags). Live: current.
    enum class Rules
    {
        current = 0,
        driftingGroove,   // 2026-12-17 only: lands on the grid; Groove holds the average tempo
        original          // before that: also the beat map spaced by the tempo knob
    };

    struct WarpMarker
    {
        double projectBeat = 0.0;
        double sourceBeat = 0.0;
        double sourceSample = 0.0;
        bool transientAnchor = false;
    };

    struct TrackBeatGrid
    {
        float originalDetectedBpm = 0.0f;
        float userBpm = 120.0f;
        double downbeatPositionBeats = 0.0;
        float manualGridCorrectionBeats = 0.0f;
        TempoInterpretation interpretation = TempoInterpretation::normal;
        SyncMode syncMode = SyncMode::strict;
        std::vector<double> beatGridSamples;
        std::vector<double> transientAnchorSamples;
        std::vector<WarpMarker> warpMarkers;
        // Length of the source in the project's beat coordinate.  This differs
        // from sourceLength / nominalBeatLength when a track genuinely speeds up
        // or slows down, and is therefore the correct modulus for anchor/groove
        // sync.  A zero value means "fall back to the nominal length".
        double projectLengthBeats = 0.0;
        double detectedDownbeatSample = 0.0;   // the analysis' downbeat
        // Strict sync's map, project beat -> source sample: a steady grid plus the
        // music's smoothed drift from it (see makeGrid). Follows a song's slow drift (and a tempo read a
        // fraction of a BPM off) without chasing beat-to-beat jitter or single hits.
        // Empty when there are too few beats, or the user set the tempo by hand:
        // Strict then plays at one fixed speed, as it always did.
        std::vector<double> followBeat, followSample;
        // Groove since kFlagGrooveFollows: plays a line like Strict's, but one that
        // follows the song over about 16 beats instead of 65.
        bool grooveFollows = false;
        bool playsLine() const noexcept { return syncMode == SyncMode::strict || (syncMode == SyncMode::groove && grooveFollows); }

        float effectiveSourceBpm() const noexcept;
        juce::String interpretationLabel() const;
        juce::String syncModeLabel() const;
    };

    struct PlaybackPlan
    {
        bool syncEnabled = false;
        SyncMode syncMode = SyncMode::strict;
        double masterBpm = 120.0;
        double masterBeatPosition = 0.0;
        float sourceBpm = 120.0f;
        float tempoRatio = 1.0f;
        double lockedSourcePositionSamples = 0.0;
        bool hasLockedSourcePosition = false;
        // Set by a live deck (TrackDeckBody): the locked position already includes the
        // deck's beat offset, and the seek to take this block is this one (-1 = none).
        bool seekPlaced = false;
        double placedSeekSamples = -1.0;
        juce::String statusLabel;
    };

    static TrackBeatGrid makeGrid (const TrackAnalysis& analysis,
                                   float userBpm,
                                   float manualGridCorrectionBeats,
                                   float downbeatPositionBeats,
                                   TempoInterpretation interpretation,
                                   SyncMode syncMode,
                                   Rules rules = Rules::current);

    // Merge user corrections into the analysed map. A user marker replaces the
    // analysed marker at the same project beat, so every consumer (audio, UI,
    // phase telemetry and export) can share one authoritative grid.
    static void applyUserWarpMarkers (TrackBeatGrid& grid,
                                      const std::vector<WarpMarker>& userMarkers);

    // Public read-only mapping seam used by waveform/grid editors. This is the
    // exact mapping used by Anchor Sync rather than a parallel UI approximation.
    // Where the SOUND is at a project beat: the inverse of projectBeatForSourceSample, so
    // Strict's line (straight or following), Groove's and Anchor's warp. Not wrapped.
    // sourceSampleForProjectBeat always goes through the analysed beats, which a Strict
    // channel playing at one speed does not play.
    static double playedSourceSample (const TrackBeatGrid& grid, double projectBeat,
                                      double sourceBeatLengthSamples, double sourceLengthSamples);
    static double sourceSampleForProjectBeat (const TrackBeatGrid& grid,
                                              double projectBeat,
                                              double sourceBeatLengthSamples,
                                              double sourceLengthSamples);
    static double projectBeatForSourceSample (const TrackBeatGrid& grid, double sample,
                                              double beatLength, double sourceLength);

    static PlaybackPlan makePlaybackPlan (const TransportSync::Snapshot& transport,
                                          const TrackBeatGrid& grid,
                                          double referenceSampleRate,
                                          double sourceLengthSamples,
                                          bool globalBeatSyncEnabled,
                                          bool wantStatus = true,    // false on the audio thread — skip String build
                                          double deckBeatOffset = 0.0);

    // ── Where a deck sits against the project grid ──────────────────────────
    // A deck cued anywhere in its song plays a whole number of beats away from
    // the project's own position (plus the song's first-beat phase). That
    // distance is kept in BEATS and goes through the map above. Kept in samples,
    // the map was read at the wrong place in the song, so a deck drifted off the
    // grid whenever the song's tempo moved. All three are audio-thread safe.
    static double beatOffsetForSample (const TransportSync::Snapshot& transport, const TrackBeatGrid& grid,
                                       double referenceSampleRate, double sourceLengthSamples, double sourceSample);
    // How far (-0.5..0.5 beat) a deck at `deckBeatOffset` is from having its beats
    // on the project's beats. Where the mode does not follow every beat (Groove, and
    // Strict on a song it plays straight), the beats around `nearSample` decide.
    static double landingPhase (const TrackBeatGrid& grid, double referenceSampleRate,
                                double sourceLengthSamples, double deckBeatOffset,
                                double nearSample);
    // The nearest offset whose beats land `phase` beats from the project's beats.
    // `cued`: never start before the song's first sample.
    static double snapBeatOffset (const TransportSync::Snapshot& transport, const TrackBeatGrid& grid,
                                  double referenceSampleRate, double sourceLengthSamples,
                                  double deckBeatOffset, double phase, bool cued, double nearSample);

    static TempoInterpretation tempoInterpretationFromChoice (int choiceIndex) noexcept;
    static SyncMode syncModeFromChoice (int choiceIndex) noexcept;
    static juce::StringArray tempoInterpretationChoices();
    static juce::StringArray syncModeChoices();

private:
    static double wrapPositive (double value, double length) noexcept;
    // Strict sync: through the smoothed beat map when there is one, else straight.
    static double strictMapSample (const TrackBeatGrid& grid, double projectBeat, double sourceBeatLengthSamples);
    static double strictSourceSample (const TrackBeatGrid& grid, double projectBeat,
                                      double sourceBeatLengthSamples, double sourceLengthSamples);
    // On by default. Off only so StemDeckStretchCheck can measure against plain
    // Strict in the same build; nothing in the app clears it.
public:
    static inline std::atomic<bool> strictFollowsBeats { true };

    // Why Strict sync does or does not follow a song's beats: the same decision
    // makeGrid takes, with its numbers. For measuring tools and tests.
    struct FollowReport
    {
        bool follows = false;
        int beats = 0;            // analysed beats
        int used = 0;             // on the beat (within 0.15 of a beat of the expected phase)
        double jitterBeats = 0;   // median distance of used beats from the smoothed phase
        double worstSpeed = 0;    // largest speed change the smoothed map needs over 65 beats
        bool uneven = false;      // not followed because its beats wander too much: it may drift
        juce::String reason;      // why not, in plain words; empty when it follows
    };
    static FollowReport describeFollow (const TrackAnalysis& analysis, float userBpm);
private:
    static double mapBeatThroughWarpMarkers (const TrackBeatGrid& grid,
                                             double projectBeat,
                                             double sourceBeatLengthSamples,
                                             double sourceLengthSamples,
                                             bool localGroove);
};
