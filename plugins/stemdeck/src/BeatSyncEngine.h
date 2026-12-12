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
        // Strict sync's map, project beat -> source sample: a steady grid plus the
        // music's smoothed drift from it (see makeGrid). Follows a song's slow drift (and a tempo read a
        // fraction of a BPM off) without chasing beat-to-beat jitter or single hits.
        // Empty when there are too few beats, or the user set the tempo by hand:
        // Strict then plays at one fixed speed, as it always did.
        std::vector<double> followBeat, followSample;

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
        juce::String statusLabel;
    };

    static TrackBeatGrid makeGrid (const TrackAnalysis& analysis,
                                   float userBpm,
                                   float manualGridCorrectionBeats,
                                   float downbeatPositionBeats,
                                   TempoInterpretation interpretation,
                                   SyncMode syncMode);

    // Merge user corrections into the analysed map. A user marker replaces the
    // analysed marker at the same project beat, so every consumer (audio, UI,
    // phase telemetry and export) can share one authoritative grid.
    static void applyUserWarpMarkers (TrackBeatGrid& grid,
                                      const std::vector<WarpMarker>& userMarkers);

    // Public read-only mapping seam used by waveform/grid editors. This is the
    // exact mapping used by Anchor Sync rather than a parallel UI approximation.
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
                                          bool wantStatus = true);   // false on the audio thread — skip String build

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
    // Beats each side of the one being placed. 8 (17 beats) followed the beat
    // tracker's own +-10 ms jitter on real songs; real drift is slower than this.
    static constexpr int kFollowHalfWindow = 32;
    static constexpr int kFollowMinBeats = 32;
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
