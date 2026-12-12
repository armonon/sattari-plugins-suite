#include "AnalysisCache.h"
#include <sqlite3.h>
#include <cstring>
#include <vector>

namespace
{
constexpr int kSchemaVersion = 1;

// ── Blob (de)serialisation for the analysis vectors ──────────────────────────
juce::MemoryBlock packDoubles (const std::vector<double>& v)
{
    juce::MemoryBlock mb;
    if (! v.empty()) mb.append (v.data(), v.size() * sizeof (double));
    return mb;
}
std::vector<double> unpackDoubles (const void* data, int bytes)
{
    std::vector<double> v;
    if (data != nullptr && bytes >= (int) sizeof (double))
    {
        const int n = bytes / (int) sizeof (double);
        v.resize ((size_t) n);
        std::memcpy (v.data(), data, (size_t) n * sizeof (double));
    }
    return v;
}
juce::MemoryBlock packCurve (const std::vector<std::pair<double, float>>& v)
{
    juce::MemoryBlock mb;
    for (const auto& p : v) { mb.append (&p.first, sizeof (double)); mb.append (&p.second, sizeof (float)); }
    return mb;
}
std::vector<std::pair<double, float>> unpackCurve (const void* data, int bytes)
{
    std::vector<std::pair<double, float>> v;
    constexpr int rec = (int) (sizeof (double) + sizeof (float));   // 12
    if (data != nullptr && bytes >= rec)
    {
        const auto* p = static_cast<const char*> (data);
        for (int i = 0; i + rec <= bytes; i += rec)
        {
            double t; float b;
            std::memcpy (&t, p + i, sizeof (double));
            std::memcpy (&b, p + i + sizeof (double), sizeof (float));
            v.emplace_back (t, b);
        }
    }
    return v;
}

// ── Provenance bitfield ───────────────────────────────────────────────────────
// bit 0  beat grid from the neural model
// bit 1  key from the neural model
// bit 2  key below the trust floor
// bits 3-4  TrackAnalysis::TempoCheck
constexpr int kProvBeatNeural = 1 << 0, kProvKeyNeural = 1 << 1, kProvKeyLow = 1 << 2;
constexpr int kProvTempoShift = 3, kProvTempoMask = 0x3 << kProvTempoShift;

int packProvenance (const TrackAnalysis& a)
{
    return (a.beatSource == TrackAnalysis::Source::neural ? kProvBeatNeural : 0)
         | (a.keySource  == TrackAnalysis::Source::neural ? kProvKeyNeural  : 0)
         | (a.keyLowConfidence ? kProvKeyLow : 0)
         | (((int) a.tempoCheck << kProvTempoShift) & kProvTempoMask);
}

void unpackProvenance (int bits, float alternateBpm, TrackAnalysis& out)
{
    out.beatSource       = (bits & kProvBeatNeural) != 0 ? TrackAnalysis::Source::neural : TrackAnalysis::Source::dsp;
    out.keySource        = (bits & kProvKeyNeural)  != 0 ? TrackAnalysis::Source::neural : TrackAnalysis::Source::dsp;
    out.keyLowConfidence = (bits & kProvKeyLow) != 0;
    const int check = (bits & kProvTempoMask) >> kProvTempoShift;
    out.tempoCheck = check == (int) TrackAnalysis::TempoCheck::agreed   ? TrackAnalysis::TempoCheck::agreed
                   : check == (int) TrackAnalysis::TempoCheck::disputed ? TrackAnalysis::TempoCheck::disputed
                                                                        : TrackAnalysis::TempoCheck::unchecked;
    out.alternateBpm = out.tempoCheck == TrackAnalysis::TempoCheck::disputed ? alternateBpm : 0.0f;
}
} // namespace

struct AnalysisCache::Impl
{
    sqlite3* db = nullptr;
    juce::CriticalSection lock;

    explicit Impl (const juce::File& dbFile)
    {
        dbFile.getParentDirectory().createDirectory();
        if (sqlite3_open_v2 (dbFile.getFullPathName().toRawUTF8(), &db,
                             SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_FULLMUTEX, nullptr) != SQLITE_OK)
        {
            if (db) { sqlite3_close (db); db = nullptr; }
            return;
        }
        exec ("PRAGMA journal_mode=WAL;");
        exec ("PRAGMA synchronous=NORMAL;");
        // §6.2: keyed on (hash, avers), NOT hash alone. A background refinement
        // publishes a higher analysis version; overwriting would destroy the exact
        // analysis a captured session replays against. The old single-key table is
        // dropped rather than migrated — this is a cache, it rebuilds.
        // CREATE TABLE IF NOT EXISTS cannot upgrade the original `analysis`
        // table, whose primary key was only `hash` and which had no `avers`
        // column. Detect that real on-disk schema before preparing any queries;
        // this is disposable analysis data, so rebuilding is safer than a partial
        // migration that could associate a performance with the wrong grid.
        bool analysisTableExists = false;
        bool hasAnalysisVersionColumn = false;
        bool hasProvenanceColumns = false;
        sqlite3_stmt* columns = nullptr;
        if (sqlite3_prepare_v2 (db, "PRAGMA table_info(analysis);", -1,
                                &columns, nullptr) == SQLITE_OK)
        {
            while (sqlite3_step (columns) == SQLITE_ROW)
            {
                analysisTableExists = true;
                const auto* name = reinterpret_cast<const char*> (
                    sqlite3_column_text (columns, 1));
                hasAnalysisVersionColumn = hasAnalysisVersionColumn
                    || (name != nullptr && std::strcmp (name, "avers") == 0);
                hasProvenanceColumns = hasProvenanceColumns
                    || (name != nullptr && std::strcmp (name, "prov") == 0);
            }
        }
        sqlite3_finalize (columns);
        if (analysisTableExists && ! hasAnalysisVersionColumn)
        {
            exec ("DROP TABLE analysis;");
            analysisTableExists = false;
        }
        exec ("DROP TABLE IF EXISTS analysis_v1_singlekey;");
        exec ("CREATE TABLE IF NOT EXISTS analysis ("
              "hash TEXT, avers INTEGER, version INTEGER, sr REAL, dur REAL, rms REAL, bpm REAL, "
              "downbeat REAL, bpb INTEGER, key_pc INTEGER, key_min INTEGER, key_conf REAL, "
              "grid BLOB, transients BLOB, tempo BLOB, created INTEGER, "
              "prov INTEGER, alt_bpm REAL, "
              "PRIMARY KEY (hash, avers));");

        // Provenance (which engine produced the grid and key, the low-confidence
        // key flag, and the tempo cross-check) was never stored, so every cache
        // hit came back reading DSP / trusted, and most loads are cache hits.
        // Added as nullable columns rather than a schema-version bump: a bump
        // would discard rows that captured sessions replay against (§6.2), and a
        // NULL simply means "recorded before provenance existed".
        if (analysisTableExists && ! hasProvenanceColumns)
        {
            exec ("ALTER TABLE analysis ADD COLUMN prov INTEGER;");
            exec ("ALTER TABLE analysis ADD COLUMN alt_bpm REAL;");
        }
    }
    ~Impl() { if (db) sqlite3_close (db); }

    void exec (const char* sql) { if (db) sqlite3_exec (db, sql, nullptr, nullptr, nullptr); }
};

AnalysisCache::AnalysisCache() : AnalysisCache (defaultDbFile()) {}
AnalysisCache::AnalysisCache (const juce::File& dbFile) : impl (std::make_unique<Impl> (dbFile)) {}
AnalysisCache::~AnalysisCache() = default;

bool AnalysisCache::isOpen() const noexcept { return impl && impl->db != nullptr; }

juce::File AnalysisCache::defaultDbFile()
{
    return juce::File::getSpecialLocation (juce::File::userApplicationDataDirectory)
             .getChildFile ("Sattari").getChildFile ("StemDeck").getChildFile ("analysis-cache.db");
}

juce::String AnalysisCache::hashFile (const juce::File& f)
{
    if (! f.existsAsFile()) return {};
    const juce::int64 size = f.getSize();
    juce::MemoryBlock mb;
    mb.append (&size, sizeof (size));

    juce::FileInputStream in (f);
    if (in.openedOk())
    {
        constexpr int chunk = 256 * 1024;
        auto readChunk = [&] (juce::int64 pos, int len)
        {
            if (len <= 0) return;
            in.setPosition (pos);
            juce::HeapBlock<char> buf ((size_t) len);
            const int got = in.read (buf, len);
            if (got > 0) mb.append (buf, (size_t) got);
        };
        readChunk (0, (int) juce::jmin<juce::int64> (chunk, size));
        if (size > (juce::int64) chunk * 2) readChunk (size / 2, chunk);
        if (size > chunk) readChunk (juce::jmax<juce::int64> (0, size - chunk), chunk);
    }

    // FNV-1a 64-bit over (size + sampled bytes). Self-contained — avoids pulling
    // in juce_cryptography just for a cache key. Collisions are astronomically
    // unlikely given the size prefix + content windows.
    uint64_t h = 1469598103934665603ULL;
    const auto* p = static_cast<const uint8_t*> (mb.getData());
    for (size_t i = 0; i < mb.getSize(); ++i) { h ^= p[i]; h *= 1099511628211ULL; }
    return juce::String::toHexString ((juce::int64) h).paddedLeft ('0', 16);
}

bool AnalysisCache::lookup (const juce::String& hash, TrackAnalysis& out, uint32_t wantVersion) const
{
    if (! isOpen() || hash.isEmpty()) return false;
    const juce::ScopedLock sl (impl->lock);

    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2 (impl->db,
            // wantVersion 0 = newest; otherwise the EXACT analysis asked for. A replay
            // must never be silently handed a newer, different one.
            "SELECT version,sr,dur,rms,bpm,downbeat,bpb,key_pc,key_min,key_conf,grid,transients,tempo,avers,prov,alt_bpm "
            "FROM analysis WHERE hash=? AND (?2=0 OR avers=?2) "
            "ORDER BY avers DESC LIMIT 1;", -1, &st, nullptr) != SQLITE_OK)
        return false;

    sqlite3_bind_text (st, 1, hash.toRawUTF8(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int  (st, 2, (int) wantVersion);
    bool hit = false;
    if (sqlite3_step (st) == SQLITE_ROW && sqlite3_column_int (st, 0) == kSchemaVersion)
    {
        out.sampleRate       = sqlite3_column_double (st, 1);
        out.durationSeconds  = sqlite3_column_double (st, 2);
        out.rmsDb            = (float) sqlite3_column_double (st, 3);
        out.detectedBpm      = (float) sqlite3_column_double (st, 4);
        out.downbeatSample   = sqlite3_column_double (st, 5);
        out.beatsPerBar      = sqlite3_column_int (st, 6);
        out.keyPitchClass    = sqlite3_column_int (st, 7);
        out.keyIsMinor       = sqlite3_column_int (st, 8) != 0;
        out.keyConfidence    = (float) sqlite3_column_double (st, 9);
        out.beatGridSamples        = unpackDoubles (sqlite3_column_blob (st, 10), sqlite3_column_bytes (st, 10));
        out.transientAnchorSamples = unpackDoubles (sqlite3_column_blob (st, 11), sqlite3_column_bytes (st, 11));
        out.tempoCurve             = unpackCurve   (sqlite3_column_blob (st, 12), sqlite3_column_bytes (st, 12));
        out.analysisVersion = (uint32_t) sqlite3_column_int (st, 13);
        if (sqlite3_column_type (st, 14) != SQLITE_NULL)
            unpackProvenance (sqlite3_column_int (st, 14), (float) sqlite3_column_double (st, 15), out);
        hit = true;
    }
    sqlite3_finalize (st);
    return hit;
}

void AnalysisCache::store (const juce::String& hash, const TrackAnalysis& a)
{
    if (! isOpen() || hash.isEmpty()) return;
    const juce::ScopedLock sl (impl->lock);

    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2 (impl->db,
            "INSERT OR REPLACE INTO analysis "
            "(hash,avers,version,sr,dur,rms,bpm,downbeat,bpb,key_pc,key_min,key_conf,grid,transients,tempo,created,prov,alt_bpm) "
            "VALUES (?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?);", -1, &st, nullptr) != SQLITE_OK)
        return;

    const auto grid  = packDoubles (a.beatGridSamples);
    const auto trans = packDoubles (a.transientAnchorSamples);
    const auto curve = packCurve  (a.tempoCurve);

    sqlite3_bind_text   (st, 1,  hash.toRawUTF8(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int    (st, 2,  (int) juce::jmax (1u, a.analysisVersion));
    sqlite3_bind_int    (st, 3,  kSchemaVersion);
    sqlite3_bind_double (st, 4,  a.sampleRate);
    sqlite3_bind_double (st, 5,  a.durationSeconds);
    sqlite3_bind_double (st, 6,  a.rmsDb);
    sqlite3_bind_double (st, 7,  a.detectedBpm);
    sqlite3_bind_double (st, 8,  a.downbeatSample);
    sqlite3_bind_int    (st, 9,  a.beatsPerBar);
    sqlite3_bind_int    (st, 10, a.keyPitchClass);
    sqlite3_bind_int    (st, 11, a.keyIsMinor ? 1 : 0);
    sqlite3_bind_double (st, 12, a.keyConfidence);
    sqlite3_bind_blob   (st, 13, grid.getData(),  (int) grid.getSize(),  SQLITE_TRANSIENT);
    sqlite3_bind_blob   (st, 14, trans.getData(), (int) trans.getSize(), SQLITE_TRANSIENT);
    sqlite3_bind_blob   (st, 15, curve.getData(), (int) curve.getSize(), SQLITE_TRANSIENT);
    sqlite3_bind_int64  (st, 16, (sqlite3_int64) juce::Time::currentTimeMillis());
    sqlite3_bind_int    (st, 17, packProvenance (a));
    sqlite3_bind_double (st, 18, a.alternateBpm);

    sqlite3_step (st);
    sqlite3_finalize (st);
}

uint64_t AnalysisCache::hashToUint64 (const juce::String& contentHash)
{
    // FNV-1a over the string form, so the 64-bit id in the event stream and the text
    // key in the cache can never disagree about which material they mean.
    uint64_t h = 1469598103934665603ULL;
    for (auto* p = contentHash.toRawUTF8(); p != nullptr && *p != 0; ++p)
    {
        h ^= (uint64_t) (unsigned char) *p;
        h *= 1099511628211ULL;
    }
    return h;
}

uint64_t AnalysisCache::hashFile64 (const juce::File& audioFile)
{
    return hashToUint64 (hashFile (audioFile));
}

uint32_t AnalysisCache::latestVersion (const juce::String& hash) const
{
    if (! isOpen()) return 0;
    const juce::ScopedLock sl (impl->lock);
    sqlite3_stmt* st = nullptr;
    if (sqlite3_prepare_v2 (impl->db, "SELECT MAX(avers) FROM analysis WHERE hash=?;",
                            -1, &st, nullptr) != SQLITE_OK)
        return 0;
    sqlite3_bind_text (st, 1, hash.toRawUTF8(), -1, SQLITE_TRANSIENT);
    uint32_t v = 0;
    if (sqlite3_step (st) == SQLITE_ROW)
        v = (uint32_t) sqlite3_column_int (st, 0);
    sqlite3_finalize (st);
    return v;
}

int64_t AnalysisCache::count() const
{
    if (! isOpen()) return 0;
    const juce::ScopedLock sl (impl->lock);
    sqlite3_stmt* st = nullptr;
    int64_t n = 0;
    if (sqlite3_prepare_v2 (impl->db, "SELECT COUNT(*) FROM analysis;", -1, &st, nullptr) == SQLITE_OK)
    {
        if (sqlite3_step (st) == SQLITE_ROW) n = sqlite3_column_int64 (st, 0);
        sqlite3_finalize (st);
    }
    return n;
}
