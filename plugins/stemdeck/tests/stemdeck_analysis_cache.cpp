// AnalysisCache round-trip: store a populated TrackAnalysis, reopen the DB, look
// it up, and assert every field (incl. the beat-grid / tempo-curve blobs) comes
// back identical. Also checks a miss, a hash is stable, and content changes the
// hash.
#include "AnalysisCache.h"
#include "TrackAnalysis.h"
#include <sqlite3.h>
#include <iostream>
#include <cmath>
#include <string>

namespace
{
int fails = 0;
void check (bool ok, const std::string& what)
{
    std::cout << "  " << (ok ? "OK  " : "FAIL") << "  " << what << "\n";
    if (! ok) ++fails;
}

TrackAnalysis makeAnalysis()
{
    TrackAnalysis a;
    a.sampleRate = 44100.0; a.durationSeconds = 212.5; a.rmsDb = -9.3f;
    a.detectedBpm = 123.98f; a.downbeatSample = 1649.0; a.beatsPerBar = 4;
    a.keyPitchClass = 7; a.keyIsMinor = true; a.keyConfidence = 0.66f;
    for (int i = 0; i < 400; ++i) a.beatGridSamples.push_back (i * 21337.5);
    for (int i = 0; i < 40; ++i)  a.transientAnchorSamples.push_back (i * 100000.0 + 3.0);
    for (int i = 0; i < 24; ++i)  a.tempoCurve.emplace_back (i * 44100.0, 120.0f + (float) i * 0.5f);
    return a;
}
} // namespace

int main()
{
    const auto dbFile = juce::File::getSpecialLocation (juce::File::tempDirectory)
                          .getChildFile ("stemdeck_cache_test_" + juce::String (juce::Time::currentTimeMillis()) + ".db");
    dbFile.deleteFile();

    const auto in = makeAnalysis();
    {
        AnalysisCache c (dbFile);
        check (c.isOpen(), "cache DB opens");
        TrackAnalysis miss;
        check (! c.lookup ("deadbeef", miss), "lookup of unknown hash misses");
        c.store ("abc123", in);
        check (c.count() == 1, "one row after store");
    }

    // Reopen to prove persistence across sessions.
    {
        AnalysisCache c (dbFile);
        TrackAnalysis out;
        const bool hit = c.lookup ("abc123", out);
        check (hit, "reopened DB: stored hash hits");
        check (out.sampleRate == in.sampleRate && out.durationSeconds == in.durationSeconds, "scalars: sr/dur");
        check (out.detectedBpm == in.detectedBpm && out.downbeatSample == in.downbeatSample
               && out.beatsPerBar == in.beatsPerBar, "scalars: bpm/downbeat/meter");
        check (out.keyPitchClass == in.keyPitchClass && out.keyIsMinor == in.keyIsMinor
               && out.keyConfidence == in.keyConfidence, "scalars: key");
        check (out.beatGridSamples == in.beatGridSamples, "blob: beat grid (400 doubles) round-trips");
        check (out.transientAnchorSamples == in.transientAnchorSamples, "blob: transients round-trip");
        check (out.tempoCurve == in.tempoCurve, "blob: tempo curve (24 pairs) round-trips");
    }

    // ── Content hashing ────────────────────────────────────────────────────────
    auto tmp = juce::File::getSpecialLocation (juce::File::tempDirectory)
                 .getChildFile ("stemdeck_hash_test.bin");
    tmp.replaceWithData (juce::MemoryBlock ("hello world stemdeck", 20).getData(), 20);
    const auto h1 = AnalysisCache::hashFile (tmp);
    const auto h2 = AnalysisCache::hashFile (tmp);
    check (h1.isNotEmpty() && h1 == h2, "hash is non-empty and stable");
    tmp.replaceWithData (juce::MemoryBlock ("hello world stemdeckX", 21).getData(), 21);
    check (AnalysisCache::hashFile (tmp) != h1, "content change changes the hash");
    tmp.deleteFile();

    dbFile.deleteFile();
    juce::File (dbFile.getFullPathName() + "-wal").deleteFile();
    juce::File (dbFile.getFullPathName() + "-shm").deleteFile();

    // Upgrade gate: early StemDeck builds created `analysis` without the avers
    // column. Opening that file must rebuild the disposable cache instead of
    // leaving every lookup to fail with "no such column: avers".
    {
        sqlite3* legacy = nullptr;
        check (sqlite3_open (dbFile.getFullPathName().toRawUTF8(), &legacy) == SQLITE_OK,
               "legacy cache fixture opens");
        if (legacy != nullptr)
        {
            sqlite3_exec (legacy,
                "CREATE TABLE analysis (hash TEXT PRIMARY KEY, version INTEGER, sr REAL);"
                "INSERT INTO analysis VALUES ('old', 1, 44100.0);",
                nullptr, nullptr, nullptr);
            sqlite3_close (legacy);
        }
        AnalysisCache migrated (dbFile);
        check (migrated.isOpen(), "legacy cache opens through migration");
        check (migrated.count() == 0, "legacy single-version rows are safely rebuilt");
        auto migratedAnalysis = makeAnalysis();
        migratedAnalysis.analysisVersion = 3;
        migrated.store ("new", migratedAnalysis);
        TrackAnalysis migratedOut;
        check (migrated.lookup ("new", migratedOut, 3),
               "migrated cache supports version-pinned lookup");
    }
    dbFile.deleteFile();
    juce::File (dbFile.getFullPathName() + "-wal").deleteFile();
    juce::File (dbFile.getFullPathName() + "-shm").deleteFile();

    // ── §6.2 ANALYSIS PINNING (A1) ───────────────────────────────────────────
    // The property the whole gate rests on: a background refinement publishes a NEWER
    // analysis, and the one the live pass actually used must still be retrievable
    // exactly. Before this, the cache was keyed on hash alone and a refinement
    // overwrote it — a replay would silently get a different beat grid and diverge.
    {
        AnalysisCache pc (dbFile);
        const juce::String hash = "pin-test-hash";

        TrackAnalysis v1;
        v1.analysisVersion = 1;
        v1.sampleRate = 44100.0; v1.detectedBpm = 124.0f; v1.downbeatSample = 1000.0;
        v1.keyPitchClass = 9; v1.keyIsMinor = true; v1.keyConfidence = 0.51f;
        v1.beatGridSamples = { 1000.0, 22225.0, 43450.0 };
        pc.store (hash, v1);

        // Refinement lands later with a DIFFERENT grid and key.
        TrackAnalysis v2 = v1;
        v2.analysisVersion = 2;
        v2.detectedBpm = 124.5f; v2.downbeatSample = 1024.0;
        v2.keyPitchClass = 4; v2.keyConfidence = 0.88f;
        v2.beatGridSamples = { 1024.0, 22300.0, 43600.0 };
        pc.store (hash, v2);

        TrackAnalysis got1, got2, latest;
        const bool hit1 = pc.lookup (hash, got1, 1);
        const bool hit2 = pc.lookup (hash, got2, 2);
        const bool hitL = pc.lookup (hash, latest, 0);

        check (hit1, "pinned v1 still retrievable after v2 was stored");
        check (hit2, "refined v2 retrievable");
        check (hitL, "version 0 resolves to the newest");

        check (got1.analysisVersion == 1 && got2.analysisVersion == 2,
                "each lookup returns the version it asked for");
        check (std::abs (got1.detectedBpm - 124.0f) < 1.0e-4f,
                "v1 keeps its OWN bpm, not the refined one");
        check (got1.keyPitchClass == 9 && got2.keyPitchClass == 4,
                "v1 and v2 keep their own keys");
        check (got1.beatGridSamples.size() == 3
                && std::abs (got1.beatGridSamples[0] - 1000.0) < 1.0e-9,
                "v1 keeps its OWN beat grid - a replay gets the grid it performed to");
        check (latest.analysisVersion == 2, "newest is v2");
        check (pc.latestVersion (hash) == 2, "latestVersion reports 2");
        check (pc.latestVersion ("no-such-hash") == 0, "latestVersion is 0 for unknown material");
    }

    // ── Provenance survives the cache ────────────────────────────────────────
    // beatSource / keySource / keyLowConfidence were never stored, so a cache
    // hit (most loads) came back reading DSP and trusted even when the neural
    // model won or the key sat under the trust floor.
    dbFile.deleteFile();
    juce::File (dbFile.getFullPathName() + "-wal").deleteFile();
    juce::File (dbFile.getFullPathName() + "-shm").deleteFile();
    {
        AnalysisCache pc (dbFile);
        auto disputed = makeAnalysis();
        disputed.beatSource = TrackAnalysis::Source::neural;
        disputed.keySource = TrackAnalysis::Source::dsp;
        disputed.keyLowConfidence = true;
        disputed.recordTempoCrossCheck (116.67f, 175.0f, 175.0f);
        pc.store ("prov-disputed", disputed);

        auto agreed = makeAnalysis();
        agreed.keySource = TrackAnalysis::Source::neural;
        agreed.recordTempoCrossCheck (127.6f, 128.0f, 128.0f);
        pc.store ("prov-agreed", agreed);

        TrackAnalysis d, a;
        check (pc.lookup ("prov-disputed", d) && pc.lookup ("prov-agreed", a), "provenance rows hit");
        check (d.beatSource == TrackAnalysis::Source::neural && d.keySource == TrackAnalysis::Source::dsp,
               "provenance: per-field engine round-trips");
        check (d.keyLowConfidence, "provenance: low-confidence key flag round-trips");
        check (d.tempoCheck == TrackAnalysis::TempoCheck::disputed
                   && std::abs (d.alternateBpm - 116.67f) < 1.0e-3f,
               "provenance: disputed tempo and the losing engine's BPM round-trip");
        check (a.tempoCheck == TrackAnalysis::TempoCheck::agreed && a.alternateBpm == 0.0f
                   && a.keySource == TrackAnalysis::Source::neural && ! a.keyLowConfidence,
               "provenance: agreed tempo round-trips with no alternate");
    }

    // The cross-check rule itself.
    {
        using TC = TrackAnalysis::TempoCheck;
        check (TrackAnalysis::crossCheckTempo (127.0f, 128.0f) == TC::agreed, "cross-check: 0.8% apart agrees");
        check (TrackAnalysis::crossCheckTempo (116.67f, 175.0f) == TC::disputed, "cross-check: 3:2 is disputed");
        check (TrackAnalysis::crossCheckTempo (87.0f, 174.0f) == TC::disputed, "cross-check: half tempo is disputed");
        check (TrackAnalysis::crossCheckTempo (0.0f, 128.0f) == TC::unchecked, "cross-check: one engine is unchecked");
        TrackAnalysis dspWon;
        dspWon.recordTempoCrossCheck (127.4f, 145.5f, 127.4f);
        check (std::abs (dspWon.alternateBpm - 145.5f) < 1.0e-3f, "cross-check: alternate is the loser when DSP stood");
    }

    // Upgrade gate for provenance: a cache written before the prov/alt_bpm
    // columns existed must keep its rows (captured sessions replay against
    // them, §6.2) and report them as unchecked/DSP rather than fail or drop.
    dbFile.deleteFile();
    juce::File (dbFile.getFullPathName() + "-wal").deleteFile();
    juce::File (dbFile.getFullPathName() + "-shm").deleteFile();
    {
        sqlite3* old = nullptr;
        check (sqlite3_open (dbFile.getFullPathName().toRawUTF8(), &old) == SQLITE_OK,
               "pre-provenance fixture opens");
        if (old != nullptr)
        {
            sqlite3_exec (old,
                "CREATE TABLE analysis (hash TEXT, avers INTEGER, version INTEGER, sr REAL, dur REAL, rms REAL, bpm REAL, "
                "downbeat REAL, bpb INTEGER, key_pc INTEGER, key_min INTEGER, key_conf REAL, "
                "grid BLOB, transients BLOB, tempo BLOB, created INTEGER, PRIMARY KEY (hash, avers));"
                "INSERT INTO analysis (hash,avers,version,sr,dur,rms,bpm,downbeat,bpb,key_pc,key_min,key_conf,created) "
                "VALUES ('pinned', 2, 1, 44100.0, 180.0, -12.0, 126.0, 0.0, 4, 5, 1, 0.8, 0);",
                nullptr, nullptr, nullptr);
            sqlite3_close (old);
        }
        AnalysisCache upgraded (dbFile);
        TrackAnalysis pinned;
        check (upgraded.lookup ("pinned", pinned, 2), "pre-provenance row survives the upgrade");
        check (std::abs (pinned.detectedBpm - 126.0f) < 1.0e-4f && pinned.analysisVersion == 2,
               "pre-provenance row keeps its analysis");
        check (pinned.tempoCheck == TrackAnalysis::TempoCheck::unchecked
                   && pinned.beatSource == TrackAnalysis::Source::dsp,
               "pre-provenance row reads as unchecked, not as a fabricated verdict");
        auto fresh = makeAnalysis();
        fresh.recordTempoCrossCheck (128.0f, 128.2f, 128.2f);
        upgraded.store ("fresh", fresh);
        TrackAnalysis freshOut;
        check (upgraded.lookup ("fresh", freshOut)
                   && freshOut.tempoCheck == TrackAnalysis::TempoCheck::agreed,
               "upgraded cache stores provenance for new rows");
    }
    dbFile.deleteFile();
    juce::File (dbFile.getFullPathName() + "-wal").deleteFile();
    juce::File (dbFile.getFullPathName() + "-shm").deleteFile();

    // ── Analysis method ──────────────────────────────────────────────────────
    // A file written before the method column: its rows are method 1. A new load must
    // miss them (the song is analysed again), a pinned take must still get them, and
    // the new result must go beside them.
    {
        sqlite3* old = nullptr;
        sqlite3_open (dbFile.getFullPathName().toRawUTF8(), &old);
        sqlite3_exec (old,
            "CREATE TABLE analysis (hash TEXT, avers INTEGER, version INTEGER, sr REAL, dur REAL, rms REAL, bpm REAL, "
            "downbeat REAL, bpb INTEGER, key_pc INTEGER, key_min INTEGER, key_conf REAL, "
            "grid BLOB, transients BLOB, tempo BLOB, created INTEGER, prov INTEGER, alt_bpm REAL, PRIMARY KEY (hash, avers));"
            "INSERT INTO analysis (hash,avers,version,sr,dur,rms,bpm,downbeat,bpb,key_pc,key_min,key_conf,created,prov,alt_bpm) "
            "VALUES ('song', 1, 1, 44100.0, 180.0, -12.0, 126.0, 77.0, 4, 5, 1, 0.8, 0, 0, 0.0),"
            "       ('song', 2, 1, 44100.0, 180.0, -12.0, 126.5, 78.0, 3, 5, 1, 0.8, 0, 1, 0.0);",
            nullptr, nullptr, nullptr);
        sqlite3_close (old);

        AnalysisCache cache (dbFile);
        TrackAnalysis got;
        check (! cache.lookup ("song", got), "method: a new load does not get an old method's result");
        check (cache.lookup ("song", got, 1) && got.method == 1 && got.downbeatSample == 77.0, "method: a take pinned to old v1 still gets it");
        check (cache.lookup ("song", got, 2) && got.method == 1 && got.beatsPerBar == 3, "method: a take pinned to old v2 still gets it");

        auto fresh = makeAnalysis();
        cache.storeAsNextVersion ("song", fresh);
        check (fresh.analysisVersion == 3, "method: the new result goes beside the old ones, as v3");
        check (cache.lookup ("song", got) && got.analysisVersion == 3 && got.method == TrackAnalysis::kMethod, "method: a new load now gets v3");
        check (cache.lookup ("song", got, 1) && got.downbeatSample == 77.0 && cache.lookup ("song", got, 2) && got.downbeatSample == 78.0,
               "method: the old rows are untouched");
        auto again = makeAnalysis();
        cache.storeAsNextVersion ("song", again);
        check (again.analysisVersion == 3 && cache.count() == 3, "method: the same result again adds no row");
        auto oldCopy = got; oldCopy.method = TrackAnalysis::kMethod;   // same numbers, measured now
        cache.storeAsNextVersion ("song", oldCopy);
        check (oldCopy.analysisVersion == 4 && cache.lookup ("song", got) && got.analysisVersion == 4,
               "method: equal numbers from the old method do not stand in for a new result");
        auto first = makeAnalysis();
        cache.storeAsNextVersion ("other", first);
        check (first.analysisVersion == 1, "method: a song never seen before starts at v1");
    }
    dbFile.deleteFile();
    juce::File (dbFile.getFullPathName() + "-wal").deleteFile();
    juce::File (dbFile.getFullPathName() + "-shm").deleteFile();

    // The 64-bit id used in the event stream must agree with the text key.
    {
        const auto a = AnalysisCache::hashToUint64 ("abc");
        const auto b = AnalysisCache::hashToUint64 ("abc");
        const auto c = AnalysisCache::hashToUint64 ("abd");
        check (a == b, "hashToUint64 is stable");
        check (a != c, "hashToUint64 separates different hashes");
        check (a != 0, "hashToUint64 is non-zero");
    }

    std::cout << (fails == 0 ? "ANALYSIS_CACHE_OK" : "ANALYSIS_CACHE_FAIL (" + std::to_string (fails) + ")") << "\n";
    return fails == 0 ? 0 : 1;
}
