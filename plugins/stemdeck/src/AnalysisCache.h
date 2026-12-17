#pragma once

// =============================================================================
//  AnalysisCache — persistent SQLite cache of TrackAnalysis, keyed by a content
//  hash of the audio file.
// -----------------------------------------------------------------------------
//  ORIGINAL motivation, now historical: loading a deck used to run three full-
//  track analyses in series (DSP TrackAnalyzer + neural beat sweep + neural
//  key) before the deck was playable, ~10 s for a 5-minute track. That load
//  path no longer exists — a deck is now playable on the DSP result alone and
//  neural analysis refines it in the background (MainPluginProcessor::
//  refineAnalysisAsync; root CLAUDE.md §7 item 1; StemDeckLoadLatency measures
//  a 300 s track playable in ~32 ms, refined at ~617 ms, on synthetic material).
//  This cache is still worth exactly what it always was, for a different
//  reason: in a studio workflow most loads are RE-loads, so a cache hit turns
//  even that fast first pass into a sub-millisecond DB read and skips
//  redundant neural inference entirely. Build-order item #1: fully reversible
//  (delete the DB to reset).
//
//  Thread-safe: the audio loader runs up to 4 concurrent jobs; every DB access is
//  serialised by a lock and the connection opens in full-mutex mode.
// =============================================================================

#include <JuceHeader.h>
#include <memory>
#include "TrackAnalysis.h"

class AnalysisCache
{
public:
    AnalysisCache();                                   // opens the default DB
    explicit AnalysisCache (const juce::File& dbFile); // for tests
    ~AnalysisCache();

    bool isOpen() const noexcept;
    static juce::File defaultDbFile();

    // Path-independent content hash: file size + sampled byte windows (start /
    // middle / end). Fast even for large files; robust to moves/renames.
    static juce::String hashFile (const juce::File& audioFile);

    // The same content hash as a 64-bit value, for the event stream's trackLoad
    // payload. Derived from the string form so the two can never disagree.
    static uint64_t hashFile64 (const juce::File& audioFile);
    static uint64_t hashToUint64 (const juce::String& contentHash);

    // Returns true and fills `out` on a hit. analysisVersion 0 is a new load: the
    // highest version measured by the CURRENT method (TrackAnalysis::kMethod), so a
    // song last analysed by older code misses and is analysed again. Any other value
    // asks for that EXACT analysis, whatever method made it, which is what a replay
    // does — it must not silently get a newer, different one (§6.2).
    bool lookup (const juce::String& contentHash, TrackAnalysis& out,
                 uint32_t analysisVersion = 0) const;

    // Store this analysis under (hash, analysis.analysisVersion). Storing a refined
    // result does NOT destroy the earlier one a captured session may depend on.
    void store (const juce::String& contentHash, const TrackAnalysis& analysis);

    // Store `analysis` beside whatever is there, never over it, and set its
    // analysisVersion: the version that already holds this exact result, else the next
    // free one (at least `atLeast`). One transaction, so two loads of one song cannot
    // both take the same number.
    void storeAsNextVersion (const juce::String& contentHash, TrackAnalysis& analysis,
                             uint32_t atLeast = 1);

    // Highest analysisVersion stored for this hash by any method, or 0 if none.
    uint32_t latestVersion (const juce::String& contentHash) const;

    // The stored version whose content equals `analysis` in every field the cache
    // keeps (its own analysisVersion ignored), newest first; 0 if none. The neural
    // pass reruns on every load and used to store each identical answer as a new
    // version, one row per load. Reusing the matching version stops that without
    // touching any row a captured take may be pinned to.
    uint32_t findMatchingVersion (const juce::String& contentHash,
                                  const TrackAnalysis& analysis) const;
    // True when the cache would store `a` and `b` as the same row content.
    static bool sameStoredContent (const TrackAnalysis& a, const TrackAnalysis& b);

    int64_t count() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (AnalysisCache)
};
