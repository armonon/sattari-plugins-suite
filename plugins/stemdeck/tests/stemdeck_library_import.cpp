// Library import from rekordbox, Traktor and Serato.
//   StemDeckLibraryImport [a real _Serato_ folder, read only]
// Builds a small library in each format (written HERE to the published layouts,
// not by the apps themselves), reads it back and checks every crate, hot cue,
// memory cue, loop, cue name and colour, tempo, key and beat grid. Serato's tags
// are built in all four containers it uses: ID3 in MP3, AIFF and WAV, Vorbis
// comments in FLAC, and iTunes-style atoms in MP4. Then it checks that a library
// grid put on a channel lands the bar where the library says (through the real
// BeatSyncEngine) and goes through captured parameters (through the real
// processor). Given a real _Serato_ folder it also reads that and reports what it
// found.
#include "DjLibraryImport.h"
#include "BeatSyncEngine.h"
#include "MainPluginProcessor.h"
#include <iostream>

namespace
{
int failures = 0;
void check (bool ok, const juce::String& what) { if (! ok) { ++failures; std::cerr << "FAIL: " << what << "\n"; } }
bool near (double a, double b, double tol = 1.0e-3) { return std::abs (a - b) <= tol; }
const stemdeck::djimport::Track* find (const stemdeck::djimport::Library& lib, const juce::String& path)
{
    for (const auto& t : lib.tracks) if (t.path == path) return &t;
    return nullptr;
}

// Serato's tagged binary: [tag][u32 BE length][data].
void putTag (juce::MemoryOutputStream& out, const char* tag, const juce::MemoryBlock& data)
{
    out.write (tag, 4); out.writeIntBigEndian ((int) data.getSize()); out.write (data.getData(), data.getSize());
}
juce::MemoryBlock utf16 (const juce::String& s)
{
    juce::MemoryOutputStream m; for (auto c : s) { m.writeByte ((char) ((c >> 8) & 0xff)); m.writeByte ((char) (c & 0xff)); } return m.getMemoryBlock();
}
juce::MemoryBlock block (const juce::MemoryOutputStream& m) { return m.getMemoryBlock(); }

// ── Serato tag builders, to the published layouts ──────────────────────────
struct FixtureCue { int index; uint32_t ms; uint32_t rgb; const char* name; };
struct FixtureLoop { int index; uint32_t startMs, endMs; uint32_t argb; const char* name; };

// The GEOB payload of "Serato Markers2": 01 01 + line-wrapped base64 without
// padding of [01 01][entries][00].
juce::MemoryBlock markers2Payload (std::initializer_list<FixtureCue> cues, std::initializer_list<FixtureLoop> loops)
{
    juce::MemoryOutputStream markers;
    markers.writeByte (1); markers.writeByte (1);
    auto entry = [&] (const char* name, const juce::MemoryBlock& data) { markers.write (name, strlen (name) + 1); markers.writeIntBigEndian ((int) data.getSize()); markers.write (data.getData(), data.getSize()); };
    { juce::MemoryOutputStream c; c.writeByte (0); c.writeByte ((char) 0xcc); c.writeByte (0); c.writeByte (0); entry ("COLOR", c.getMemoryBlock()); }
    for (const auto& q : cues)
    {
        juce::MemoryOutputStream c; c.writeByte (0); c.writeByte ((char) q.index); c.writeIntBigEndian ((int) q.ms); c.writeByte (0);
        c.writeByte ((char) (q.rgb >> 16)); c.writeByte ((char) (q.rgb >> 8)); c.writeByte ((char) q.rgb); c.writeByte (0); c.writeByte (0);
        c.write (q.name, strlen (q.name) + 1);
        entry ("CUE", c.getMemoryBlock());
    }
    for (const auto& l : loops)
    {
        juce::MemoryOutputStream c; c.writeByte (0); c.writeByte ((char) l.index); c.writeIntBigEndian ((int) l.startMs); c.writeIntBigEndian ((int) l.endMs);
        c.writeIntBigEndian (-1); c.writeIntBigEndian ((int) l.argb); c.writeByte (0); c.writeByte (0);
        c.write (l.name, strlen (l.name) + 1);
        entry ("LOOP", c.getMemoryBlock());
    }
    { juce::MemoryOutputStream c; c.writeByte (0); entry ("BPMLOCK", c.getMemoryBlock()); }
    markers.writeByte (0);
    auto b64 = juce::Base64::toBase64 (markers.getData(), markers.getDataSize()).trimCharactersAtEnd ("=");   // Serato drops padding
    juce::String wrapped; for (int i = 0; i < b64.length(); i += 72) wrapped << b64.substring (i, i + 72) << "\n";
    juce::MemoryOutputStream out; out.writeByte (1); out.writeByte (1); out.write (wrapped.toRawUTF8(), (size_t) wrapped.getNumBytesAsUTF8());
    return out.getMemoryBlock();
}

// The payload of "Serato BeatGrid": 01 00, u32 count, markers, 1 footer byte.
// `markers` are (seconds, beats to next) and the last is (seconds, bpm).
juce::MemoryBlock beatGridPayload (std::initializer_list<std::pair<float, float>> markers)
{
    juce::MemoryOutputStream g; g.writeByte (1); g.writeByte (0); g.writeIntBigEndian ((int) markers.size());
    size_t i = 0;
    for (const auto& [pos, second] : markers)
    {
        auto f = [&] (float v) { uint32_t u; std::memcpy (&u, &v, 4); g.writeIntBigEndian ((int) u); };
        f (pos);
        if (++i < markers.size()) g.writeIntBigEndian ((int) second); else f (second);
    }
    g.writeByte (0);
    return g.getMemoryBlock();
}

void syncsafe (juce::MemoryOutputStream& m, uint32_t v) { for (int s = 21; s >= 0; s -= 7) m.writeByte ((char) ((v >> s) & 0x7f)); }

// A whole ID3v2.4 tag with a title and one GEOB frame per (description, payload).
juce::MemoryBlock id3Tag (std::initializer_list<std::pair<const char*, juce::MemoryBlock>> geobs)
{
    juce::MemoryOutputStream frames;
    frames.write ("TIT2", 4); syncsafe (frames, 6); frames.writeShort (0); frames.writeByte (3); frames.write ("Title", 5);
    for (const auto& [desc, payload] : geobs)
    {
        juce::MemoryOutputStream geob;
        geob.writeByte (0); geob.write ("application/octet-stream", 25); geob.writeByte (0);
        geob.write (desc, strlen (desc) + 1); geob.write (payload.getData(), payload.getSize());
        frames.write ("GEOB", 4); syncsafe (frames, (uint32_t) geob.getDataSize()); frames.writeShort (0); frames.write (geob.getData(), geob.getDataSize());
    }
    for (int i = 0; i < 64; ++i) frames.writeByte (0);   // padding
    juce::MemoryOutputStream tag;
    tag.write ("ID3", 3); tag.writeByte (4); tag.writeByte (0); tag.writeByte (0); syncsafe (tag, (uint32_t) frames.getDataSize());
    tag.write (frames.getData(), frames.getDataSize());
    return tag.getMemoryBlock();
}

// FLAC and MP4 hold the GEOB body (MIME\0, file name\0, description\0, payload)
// as base64 text.
juce::String geobBodyBase64 (const char* desc, const juce::MemoryBlock& payload)
{
    juce::MemoryOutputStream b;
    b.write ("application/octet-stream", 25); b.writeByte (0); b.write (desc, strlen (desc) + 1); b.write (payload.getData(), payload.getSize());
    return juce::Base64::toBase64 (b.getData(), b.getDataSize());
}

void writeMp3 (const juce::File& f, const juce::MemoryBlock& tag)
{
    juce::MemoryOutputStream file; file.write (tag.getData(), tag.getSize());
    for (int i = 0; i < 4096; ++i) file.writeByte ((char) 0xff);   // stands in for the audio
    f.replaceWithData (file.getData(), file.getDataSize());
}

void writeFlac (const juce::File& f, std::initializer_list<std::pair<const char*, juce::String>> comments)
{
    juce::MemoryOutputStream vc;
    const char* vendor = "reference libFLAC 1.4.3 20230623";
    vc.writeInt ((int) strlen (vendor)); vc.write (vendor, strlen (vendor));
    vc.writeInt ((int) comments.size() + 1);
    const juce::String title = "TITLE=Glass"; vc.writeInt ((int) title.length()); vc.write (title.toRawUTF8(), (size_t) title.length());
    for (const auto& [key, value] : comments)
    {
        const auto c = juce::String (key) + "=" + value;
        vc.writeInt ((int) c.getNumBytesAsUTF8()); vc.write (c.toRawUTF8(), c.getNumBytesAsUTF8());
    }
    juce::MemoryOutputStream file;
    file.write ("fLaC", 4);
    file.writeByte (0); file.writeByte (0); file.writeByte (0); file.writeByte (34);   // STREAMINFO
    for (int i = 0; i < 34; ++i) file.writeByte (0);
    file.writeByte ((char) 0x84);                                                         // last block, VORBIS_COMMENT
    file.writeByte ((char) (vc.getDataSize() >> 16)); file.writeByte ((char) (vc.getDataSize() >> 8)); file.writeByte ((char) vc.getDataSize());
    file.write (vc.getData(), vc.getDataSize());
    for (int i = 0; i < 2048; ++i) file.writeByte ((char) 0xf8);
    f.replaceWithData (file.getData(), file.getDataSize());
}

juce::MemoryBlock atom (const char* type, const juce::MemoryBlock& body)
{
    juce::MemoryOutputStream a; a.writeIntBigEndian ((int) body.getSize() + 8); a.write (type, 4); a.write (body.getData(), body.getSize());
    return a.getMemoryBlock();
}
juce::MemoryBlock cat (std::initializer_list<juce::MemoryBlock> parts) { juce::MemoryBlock m; for (const auto& p : parts) m.append (p.getData(), p.getSize()); return m; }
juce::MemoryBlock fullBoxText (const juce::String& text) { juce::MemoryOutputStream m; m.writeInt (0); m.write (text.toRawUTF8(), text.getNumBytesAsUTF8()); return m.getMemoryBlock(); }

// An M4A: ftyp, mdat (audio first, as most encoders write it), then moov > udta >
// meta > ilst > "----" atoms with mean/name/data.
void writeMp4 (const juce::File& f, std::initializer_list<std::pair<const char*, juce::String>> serato)
{
    juce::MemoryBlock ilst;
    for (const auto& [name, value] : serato)
    {
        juce::MemoryOutputStream data; data.writeIntBigEndian (1); data.writeInt (0); data.write (value.toRawUTF8(), value.getNumBytesAsUTF8());
        const auto box = atom ("----", cat ({ atom ("mean", fullBoxText ("com.serato.dj")), atom ("name", fullBoxText (name)), atom ("data", data.getMemoryBlock()) }));
        ilst.append (box.getData(), box.getSize());
    }
    juce::MemoryOutputStream metaHead; metaHead.writeInt (0);
    const auto hdlr = atom ("hdlr", fullBoxText (juce::String ("\0\0\0\0mdirappl", 12) + juce::String::repeatedString (" ", 9)));
    const auto meta = atom ("meta", cat ({ metaHead.getMemoryBlock(), hdlr, atom ("ilst", ilst) }));
    const auto moov = atom ("moov", cat ({ atom ("mvhd", juce::MemoryBlock (100, true)), atom ("udta", meta) }));
    juce::MemoryOutputStream ftyp; ftyp.write ("M4A ", 4); ftyp.writeIntBigEndian (0); ftyp.write ("M4A mp42isom", 12);
    const auto file = cat ({ atom ("ftyp", ftyp.getMemoryBlock()), atom ("mdat", juce::MemoryBlock (8192, true)), moov });
    f.replaceWithData (file.getData(), file.getSize());
}

// AIFF: FORM/AIFF with COMM, an odd-sized chunk (padded), SSND, and "ID3 ".
void writeAiff (const juce::File& f, const juce::MemoryBlock& tag)
{
    juce::MemoryOutputStream body; body.write ("AIFF", 4);
    auto chunk = [&] (const char* id, const juce::MemoryBlock& data) { body.write (id, 4); body.writeIntBigEndian ((int) data.getSize()); body.write (data.getData(), data.getSize()); if (data.getSize() & 1) body.writeByte (0); };
    chunk ("COMM", juce::MemoryBlock (18, true));
    chunk ("ANNO", juce::MemoryBlock ("odd", 3));
    chunk ("SSND", juce::MemoryBlock (4096, true));
    chunk ("ID3 ", tag);
    juce::MemoryOutputStream file; file.write ("FORM", 4); file.writeIntBigEndian ((int) body.getDataSize()); file.write (body.getData(), body.getDataSize());
    f.replaceWithData (file.getData(), file.getDataSize());
}

// WAV: RIFF/WAVE (little-endian sizes) with fmt, data and "id3 ".
void writeWav (const juce::File& f, const juce::MemoryBlock& tag)
{
    juce::MemoryOutputStream body; body.write ("WAVE", 4);
    auto chunk = [&] (const char* id, const juce::MemoryBlock& data) { body.write (id, 4); body.writeInt ((int) data.getSize()); body.write (data.getData(), data.getSize()); if (data.getSize() & 1) body.writeByte (0); };
    chunk ("fmt ", juce::MemoryBlock (16, true));
    chunk ("data", juce::MemoryBlock (4097, true));
    chunk ("id3 ", tag);
    juce::MemoryOutputStream file; file.write ("RIFF", 4); file.writeInt ((int) body.getDataSize()); file.write (body.getData(), body.getDataSize());
    f.replaceWithData (file.getData(), file.getDataSize());
}
}

// Damaged and hostile files, all written here. Whatever a file says, nothing may
// crash or hang, and nothing a song cannot have may come out.
namespace
{
void checkSane (const stemdeck::djimport::Library& lib, const juce::String& what)
{
    auto time = [] (double s) { return std::isfinite (s) && s >= 0.0 && s <= 86400.0; };
    bool ok = true;
    for (const auto& t : lib.tracks)
    {
        ok = ok && t.path.isNotEmpty() && std::isfinite (t.bpm) && (t.bpm == 0.0f || (t.bpm >= 20.0f && t.bpm <= 999.0f)) && t.keyPitchClass >= -1 && t.keyPitchClass < 12;
        for (const auto& c : t.cues) ok = ok && time (c.seconds) && c.num >= 0 && c.num < 8 && c.name.length() <= 200 && c.colour <= 0xffffff;
        for (const auto& c : t.memoryCues) ok = ok && time (c.seconds) && c.num == -1 && c.name.length() <= 200;
        for (const auto& l : t.loops) ok = ok && time (l.start) && time (l.end) && l.end > l.start && l.num >= -1 && l.num < 8;
        for (const auto& g : t.grid) ok = ok && time (g.seconds) && std::isfinite (g.bpm) && g.bpm >= 20.0 && g.bpm <= 999.0 && g.beatInBar >= 1 && g.beatInBar <= 4;
        ok = ok && t.names.title.length() <= 400 && t.names.comment.length() <= 2000 && ! t.names.title.containsChar ('\n');
    }
    check (ok, "damaged: only sane values from " + what);
}

void damagedFiles (const juce::File& dir)
{
    using namespace stemdeck::djimport;
    const auto folder = dir.getChildFile ("damaged"); folder.createDirectory();
    const auto song = folder.getChildFile ("song.mp3");
    const auto xml = folder.getChildFile ("bad.xml");
    auto marks = [] (const char* start, const char* end, const char* num) { return juce::String ("<POSITION_MARK Name=\"x\" Type=\"4\" Start=\"") + start + "\" End=\"" + end + "\" Num=\"" + num + "\"/>"; };
    xml.replaceWithText ("<DJ_PLAYLISTS><COLLECTION><TRACK TrackID=\"1\" Name=\"A&#10;B\" Artist=\"" + juce::String::repeatedString ("long ", 2000) + "\" AverageBpm=\"1e300\" Tonality=\"99Z\" Location=\"file://localhost/a.mp3\">"
        + marks ("nan", "nan", "0") + marks ("inf", "inf", "1") + marks ("1e300", "2e300", "2") + marks ("-5", "4", "3") + marks ("10", "5", "4") + marks ("10", "20", "99999999999") + marks ("10", "20", "-1")
        + "<TEMPO Inizio=\"nan\" Bpm=\"nan\" Battito=\"900\"/></TRACK><TRACK/><TRACK Location=\"\"/></COLLECTION><PLAYLISTS><NODE Type=\"1\" Name=\"loop\"><TRACK Key=\"1\"/><TRACK Key=\"none\"/></NODE></PLAYLISTS></DJ_PLAYLISTS>");
    const auto odd = read (xml);
    checkSane (odd, "impossible numbers");
    check (odd.tracks.size() == 1 && odd.tracks[0].loops.size() == 1 && odd.tracks[0].loops[0].start == 10.0 && odd.tracks[0].grid.empty() && odd.tracks[0].bpm == 0.0f && odd.tracks[0].names.title == "A B",
           "damaged: the one good loop is kept, the impossible ones are not");

    auto refused = [&] (const juce::String& content, const char* name, const juce::String& what)
    {
        const auto f = folder.getChildFile (name); f.replaceWithText (content);
        const auto lib = read (f);
        check (lib.problem.isNotEmpty() && lib.tracks.empty(), "damaged: refused with a reason: " + what);
    };
    refused (juce::String::repeatedString ("<NODE>", 200000), "deep.xml", "200,000 nested nodes");
    refused ("<NML>" + juce::String::repeatedString ("<SUBNODES>", 200000), "deep.nml", "200,000 nested nodes (Traktor)");
    refused ("<!DOCTYPE x [<!ENTITY a \"aaaaaaaaaa\"><!ENTITY b \"&a;&a;&a;&a;&a;&a;&a;&a;\">]><DJ_PLAYLISTS>&b;</DJ_PLAYLISTS>", "entity.xml", "entity expansion");
    refused ("", "empty.xml", "an empty file"); refused ("<DJ_PLAYLISTS><COLLECTION><TRACK Location=", "cut.xml", "a file cut short"); refused ("\x01\x02\x03", "bin.nml", "not text");
    check (read (folder.getChildFile ("not there.xml")).problem.isNotEmpty(), "damaged: a missing file");

    // Every container, cut at every length and with bytes flipped, 60 ways each. The
    // lengths inside then point anywhere at all.
    const auto marker = markers2Payload ({ { 0, 1000, 0xff0000, "One" }, { 7, 2000, 0x00ff00, "Two" } }, { { 1, 5000, 9000, 0x00ffffff, "L" } });
    const auto grid = beatGridPayload ({ { 0.5f, 32.0f }, { 16.5f, 120.0f } });
    const std::initializer_list<std::pair<const char*, juce::MemoryBlock>> frames { { "Serato Markers2", marker }, { "Serato BeatGrid", grid } };
    const auto mp3 = folder.getChildFile ("x.mp3"), flac = folder.getChildFile ("x.flac"), m4a = folder.getChildFile ("x.m4a"), aiff = folder.getChildFile ("x.aiff"), wav = folder.getChildFile ("x.wav");
    writeMp3 (mp3, id3Tag (frames)); writeAiff (aiff, id3Tag (frames)); writeWav (wav, id3Tag (frames));
    writeFlac (flac, { { "TITLE", "T" }, { "SERATO_MARKERS_V2", geobBodyBase64 ("Serato Markers2", marker) }, { "SERATO_BEATGRID", geobBodyBase64 ("Serato BeatGrid", grid) } });
    writeMp4 (m4a, { { "markersv2", geobBodyBase64 ("Serato Markers2", marker) }, { "beatgrid", geobBodyBase64 ("Serato BeatGrid", grid) } });
    juce::Random random (7);
    int reads = 0;
    for (const auto& original : { mp3, flac, m4a, aiff, wav })
    {
        juce::MemoryBlock good; original.loadFileAsData (good);
        check (serato::markersFromFile (original).cues.size() == 2, "damaged: the undamaged " + original.getFileExtension() + " reads");
        const auto bad = folder.getChildFile ("bad" + original.getFileExtension());
        auto tryOne = [&] (const juce::MemoryBlock& data)
        {
            bad.replaceWithData (data.getData(), data.getSize());
            auto m = serato::markersFromFile (bad); Library lib; Track t; t.path = "/x";
            t.cues = m.cues; t.loops = m.loops; t.grid = m.grid; t.names = m.names; lib.tracks.push_back (t);
            checkSane (cleaned (lib), original.getFileExtension()); ++reads;
        };
        const size_t interesting = juce::jmin (good.getSize(), (size_t) 900);
        for (size_t cut = 0; cut < interesting; cut += 7) tryOne (juce::MemoryBlock (good.getData(), cut));
        for (int i = 0; i < 300; ++i)
        {
            auto data = good;
            for (int k = 0; k < 1 + i % 6; ++k) data[(size_t) random.nextInt ((int) interesting)] = (char) (i % 3 == 0 ? 0xff : random.nextInt (256));
            tryOne (data);
        }
    }
    // And Serato's own files.
    const auto seratoDir = folder.getChildFile ("_Serato_"); seratoDir.getChildFile ("Subcrates").createDirectory();
    juce::MemoryOutputStream db, track;
    putTag (track, "pfil", utf16 ("music/a.mp3")); putTag (track, "tbpm", utf16 ("nan")); putTag (track, "tsng", utf16 ("Song"));
    putTag (db, "vrsn", utf16 ("2.0")); for (int i = 0; i < 4; ++i) putTag (db, "otrk", block (track));
    const auto good = block (db);
    for (int i = 0; i < 400; ++i)
    {
        auto data = i < 100 ? juce::MemoryBlock (good.getData(), (size_t) i * good.getSize() / 100) : good;
        if (i >= 100) for (int k = 0; k < 1 + i % 4; ++k) data[(size_t) random.nextInt ((int) data.getSize())] = (char) random.nextInt (256);
        seratoDir.getChildFile ("database V2").replaceWithData (data.getData(), data.getSize());
        seratoDir.getChildFile ("Subcrates/x.crate").replaceWithData (data.getData(), data.getSize());
        checkSane (readSerato (seratoDir), "a Serato database"); ++reads;
    }
    std::cout << "damaged files: " << reads << " read without trouble\n";
}

// Title, artist, album, genre, comment: from the other app's library and from the file.
void songNames (const juce::File& dir)
{
    using namespace stemdeck::djimport;
    const auto folder = dir.getChildFile ("names"); folder.createDirectory();
    auto same = [] (const Names& n, const char* t, const char* a, const char* al, const char* g, const char* c)
    { return n.title == juce::String::fromUTF8 (t) && n.artist == a && n.album == al && n.genre == g && n.comment == c; };
    const auto rb = folder.getChildFile ("r.xml");
    rb.replaceWithText ("<DJ_PLAYLISTS><COLLECTION><TRACK Location=\"file://localhost/a.mp3\" Name=\"T\" Artist=\"A\" Album=\"L\" Genre=\"G\" Comments=\"C\"/></COLLECTION></DJ_PLAYLISTS>");
    const auto r = read (rb); check (r.tracks.size() == 1 && same (r.tracks[0].names, "T", "A", "L", "G", "C"), "names: rekordbox");
    const auto tk = folder.getChildFile ("t.nml");
    tk.replaceWithText ("<NML><COLLECTION><ENTRY TITLE=\"T\" ARTIST=\"A\"><LOCATION VOLUME=\"\" DIR=\"/:m/:\" FILE=\"a.mp3\"/><ALBUM TITLE=\"L\"/><INFO GENRE=\"G\" COMMENT=\"C\"/></ENTRY></COLLECTION></NML>");
    const auto t = read (tk); check (t.tracks.size() == 1 && same (t.tracks[0].names, "T", "A", "L", "G", "C"), "names: Traktor");
    const auto sd = folder.getChildFile ("_Serato_"); sd.createDirectory();
    {
        juce::MemoryOutputStream db, tr;
        putTag (tr, "pfil", utf16 ("a.mp3")); putTag (tr, "tsng", utf16 ("T")); putTag (tr, "tart", utf16 ("A")); putTag (tr, "talb", utf16 ("L")); putTag (tr, "tgen", utf16 ("G")); putTag (tr, "tcom", utf16 ("C"));
        putTag (db, "vrsn", utf16 ("2.0")); putTag (db, "otrk", block (tr)); sd.getChildFile ("database V2").replaceWithData (db.getData(), db.getDataSize());
    }
    const auto s = read (sd); check (s.tracks.size() == 1 && same (s.tracks[0].names, "T", "A", "L", "G", "C"), "names: Serato");

    // ID3v2.3 the way iTunes and Windows write it: UTF-16 with a byte order mark, a
    // numbered genre, and an iTunes-only comment that is not the comment.
    auto tag23 = [] (bool unsynchronised)
    {
        juce::MemoryOutputStream f;
        auto frame = [&] (const char* id, const juce::MemoryBlock& body) { f.write (id, 4); f.writeIntBigEndian ((int) body.getSize()); f.writeShort (0); f.write (body.getData(), body.getSize()); };
        auto wide = [] (const char* text) { juce::MemoryBlock b; b.append ("\x01\xff\xfe", 3); for (auto c : juce::String::fromUTF8 (text)) { const char u[2] { (char) (c & 0xff), (char) (c >> 8) }; b.append (u, 2); } return b; };
        frame ("TIT2", wide ("T\xc3\xa9")); frame ("TPE1", wide ("A")); frame ("TALB", wide ("L")); frame ("TCON", juce::MemoryBlock ("\0(35)", 5));
        frame ("COMM", juce::MemoryBlock ("\0engiTunNORM\0 0001", 18)); frame ("COMM", juce::MemoryBlock ("\0eng\0C", 6));
        auto body = f.getMemoryBlock();
        if (unsynchronised) { juce::MemoryOutputStream u; for (size_t i = 0; i < body.getSize(); ++i) { u.writeByte (body[i]); if (body[i] == (char) 0xff) u.writeByte (0); } body = u.getMemoryBlock(); }
        juce::MemoryOutputStream tag; tag.write ("ID3\x03\0", 5); tag.writeByte ((char) (unsynchronised ? 0x80 : 0)); syncsafe (tag, (uint32_t) body.getSize()); tag.write (body.getData(), body.getSize());
        return tag.getMemoryBlock();
    };
    const auto mp3 = folder.getChildFile ("n.mp3");
    for (const bool u : { false, true })
    { writeMp3 (mp3, tag23 (u)); const auto n = readFileNames (mp3); check (same (n, "T\xc3\xa9", "A", "L", "House", "C"), juce::String ("names: ID3v2.3") + (u ? ", unsynchronised" : "") + ": " + n.title + "|" + n.artist + "|" + n.album + "|" + n.genre + "|" + n.comment); }
    { juce::MemoryBlock b (4000, true); juce::MemoryBlock v1 (128, true); v1.copyFrom ("TAG", 0, 3); v1.copyFrom ("T", 3, 1); v1.copyFrom ("A", 33, 1); v1.copyFrom ("L", 63, 1); v1.copyFrom ("C", 97, 1); v1[127] = 18; b.append (v1.getData(), 128);
      mp3.replaceWithData (b.getData(), b.getSize()); check (same (readFileNames (mp3), "T", "A", "L", "Techno", "C"), "names: ID3v1"); }
    const auto flac = folder.getChildFile ("n.flac");
    writeFlac (flac, { { "title", "Second" }, { "ARTIST", "A" }, { "Album", "L" }, { "GENRE", "G" }, { "DESCRIPTION", "C" } });
    { const auto n = readFileNames (flac); check (same (n, "Glass", "A", "L", "G", "C"), "names: FLAC, the first title, any case: " + n.title + "|" + n.artist + "|" + n.album + "|" + n.genre + "|" + n.comment); }
}
}

int main (int argc, char** argv)
{
    juce::ScopedJuceInitialiser_GUI init;
    using namespace stemdeck::djimport;
    const auto dir = juce::File::getSpecialLocation (juce::File::tempDirectory).getNonexistentChildFile ("songboard-library-import", "", false);
    dir.createDirectory();
    const auto music = dir.getChildFile ("Music Folder"); music.createDirectory();
    const auto a = music.getChildFile ("Night Ferry (Extended Mix).mp3"), b = music.getChildFile (juce::String::fromUTF8 ("Gla\xc3\x9f Harbour & Co.flac"));
    a.replaceWithText ("x"); b.replaceWithText ("x");

    // ── keys ────────────────────────────────────────────────────────────────
    {
        int pc = -1; bool minor = false;
        struct K { const char* text; int pc; bool minor; } keys[] { { "Am", 9, true }, { "F#", 6, false }, { "Bbm", 10, true }, { "Ebmin", 3, true },
            { "C major", 0, false }, { "8A", 9, true }, { "8B", 0, false }, { "1A", 8, true }, { "12B", 4, false }, { "1m", 9, true }, { "6d", 11, false }, { "Db", 1, false } };
        for (auto k : keys) check (parseKey (k.text, pc, minor) && pc == k.pc && minor == k.minor, juce::String ("key ") + k.text + " read as " + juce::String (pc) + (minor ? "m" : ""));
        check (! parseKey ("13A", pc, minor) && ! parseKey ("H", pc, minor) && ! parseKey ("", pc, minor), "nonsense keys are refused");
    }

    Library rekordboxLib;

    // ── rekordbox ───────────────────────────────────────────────────────────
    {
        auto url = [] (const juce::File& f) { return "file://localhost" + juce::URL (f).toString (false).fromFirstOccurrenceOf ("file://", false, false); };
        juce::String xml;
        xml << "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<DJ_PLAYLISTS Version=\"1.0.0\"><PRODUCT Name=\"rekordbox\" Version=\"6.8.0\" Company=\"AlphaTheta\"/>"
            << "<COLLECTION Entries=\"2\">"
            << "<TRACK TrackID=\"11\" Name=\"Night Ferry\" AverageBpm=\"124.00\" Tonality=\"Am\" Location=\"" << url (a) << "\">"
            << "<TEMPO Inizio=\"1.000\" Bpm=\"124.00\" Metro=\"4/4\" Battito=\"3\"/>"
            << "<POSITION_MARK Name=\"\" Type=\"0\" Start=\"0.025\" Num=\"-1\"/>"
            << "<POSITION_MARK Name=\"Break\" Type=\"0\" Start=\"120.5\" Num=\"-1\"/>"
            << "<POSITION_MARK Name=\"Drop\" Type=\"0\" Start=\"62.000\" Num=\"0\" Red=\"40\" Green=\"226\" Blue=\"20\"/>"
            << "<POSITION_MARK Name=\"\" Type=\"4\" Start=\"93.000\" End=\"100.742\" Num=\"2\"/>"
            << "<POSITION_MARK Name=\"Outro loop\" Type=\"4\" Start=\"300.000\" End=\"307.742\" Num=\"-1\"/></TRACK>"
            << "<TRACK TrackID=\"12\" Name=\"Glass\" AverageBpm=\"0.00\" Tonality=\"8B\" Location=\"" << url (b) << "\">"
            << "<TEMPO Inizio=\"0.500\" Bpm=\"120.00\" Metro=\"4/4\" Battito=\"1\"/><TEMPO Inizio=\"60.500\" Bpm=\"122.00\" Metro=\"4/4\" Battito=\"1\"/></TRACK>"
            << "</COLLECTION><PLAYLISTS><NODE Type=\"0\" Name=\"ROOT\" Count=\"2\">"
            << "<NODE Name=\"Gigs\" Type=\"0\" Count=\"1\"><NODE Name=\"Warmup\" Type=\"1\" KeyType=\"0\" Entries=\"2\"><TRACK Key=\"12\"/><TRACK Key=\"11\"/></NODE></NODE>"
            << "<NODE Name=\"By path\" Type=\"1\" KeyType=\"1\" Entries=\"1\"><TRACK Key=\"" << url (a) << "\"/></NODE>"
            << "</NODE></PLAYLISTS></DJ_PLAYLISTS>";
        const auto f = dir.getChildFile ("rekordbox.xml"); f.replaceWithText (xml);
        const auto lib = read (f);
        check (lib.problem.isEmpty() && lib.source == "rekordbox", "rekordbox: read");
        check (lib.tracks.size() == 2, "rekordbox: two tracks");
        const auto* ta = find (lib, a.getFullPathName()); const auto* tb = find (lib, b.getFullPathName());
        check (ta != nullptr && tb != nullptr, "rekordbox: paths with spaces, brackets, & and a non-ASCII letter come back exact");
        if (ta != nullptr) check (near (ta->bpm, 124.0) && ta->keyPitchClass == 9 && ta->keyMinor, "rekordbox: tempo and key");
        if (ta != nullptr) check (ta->cues.size() == 2 && ta->cues[0].num == 0 && near (ta->cues[0].seconds, 62.0) && ta->cues[1].num == 2, "rekordbox: hot cues kept, the memory cue left out");
        if (ta != nullptr)
        {
            check (ta->cues[0].name == "Drop" && ta->cues[0].hasColour && ta->cues[0].colour == 0x28e214 && ! ta->cues[1].hasColour, "rekordbox: hot cue name and colour");
            check (ta->memoryCues.size() == 2 && near (ta->memoryCues[1].seconds, 120.5) && ta->memoryCues[1].name == "Break", "rekordbox: memory cues kept apart, with names");
            check (ta->loops.size() == 2 && ta->loops[0].num == 2 && near (ta->loops[0].end, 100.742) && ta->loops[1].num == -1 && ta->loops[1].name == "Outro loop",
                   "rekordbox: a hot loop and a stored loop");
            const auto g = gridSettings (ta->grid);
            // Beat 3 of a bar at 1.000 s at 124 BPM: the bar started two beats earlier.
            check (ta->grid.size() == 1 && g.valid && near (g.bpm, 124.0) && near (g.barStartSeconds, 1.0 - 2.0 * 60.0 / 124.0, 1.0e-6)
                   && near (g.downbeatBeats, -(1.0 - 2.0 * 60.0 / 124.0) * 124.0 / 60.0, 1.0e-5), "rekordbox: TEMPO with Battito gives the bar start");
        }
        if (tb != nullptr) check (tb->keyPitchClass == 0 && ! tb->keyMinor && tb->bpm == 0.0f, "rekordbox: Camelot key, no tempo");
        if (tb != nullptr) check (tb->grid.size() == 2 && ! gridSettings (tb->grid).valid && gridSettings (tb->grid).whyNot == "the grid changes tempo",
                                  "rekordbox: a grid that changes tempo is read but not offered");
        check (lib.playlists.size() == 2, "rekordbox: two playlists");
        if (lib.playlists.size() == 2)
        {
            check (lib.playlists[0].name == "Gigs / Warmup" && lib.playlists[0].paths == juce::StringArray { b.getFullPathName(), a.getFullPathName() }, "rekordbox: playlist in a folder, in order");
            check (lib.playlists[1].name == "By path" && lib.playlists[1].paths == juce::StringArray { a.getFullPathName() }, "rekordbox: playlist keyed by location");
        }
        std::cout << "rekordbox: " << lib.tracks.size() << " tracks, " << lib.playlists.size() << " playlists, " << lib.cuesFound() << " hot cues, "
                  << lib.memoryCuesFound() << " memory cues, " << lib.loopsFound() << " loops, " << lib.gridsFound() << " grids\n";
        rekordboxLib = lib;
    }

    // ── Traktor ─────────────────────────────────────────────────────────────
    {
        auto loc = [] (const juce::File& f, juce::String& dirOut, juce::String& fileOut)
        {
            dirOut = f.getParentDirectory().getFullPathName().replace ("/", "/:") + "/:"; fileOut = f.getFileName();
        };
        juce::String da, fa, dbb, fb; loc (a, da, fa); loc (b, dbb, fb);
        auto esc = [] (const juce::String& s) { return s.replace ("&", "&amp;"); };
        juce::String nml;
        nml << "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"no\" ?>\n<NML VERSION=\"19\"><HEAD COMPANY=\"www.native-instruments.com\" PROGRAM=\"Traktor\"/>"
            << "<COLLECTION ENTRIES=\"2\">"
            << "<ENTRY TITLE=\"Night Ferry\"><LOCATION DIR=\"" << esc (da) << "\" FILE=\"" << esc (fa) << "\" VOLUME=\"Macintosh HD\" VOLUMEID=\"Macintosh HD\"/>"
            << "<INFO KEY=\"1m\"/><TEMPO BPM=\"123.999756\" BPM_QUALITY=\"100.000000\"/><MUSICAL_KEY VALUE=\"21\"/>"
            << "<CUE_V2 NAME=\"AutoGrid\" DISPL_ORDER=\"0\" TYPE=\"4\" START=\"25.0\" LEN=\"0\" REPEATS=\"-1\" HOTCUE=\"0\"/>"
            << "<CUE_V2 NAME=\"Drop\" DISPL_ORDER=\"0\" TYPE=\"0\" START=\"62000.0\" LEN=\"0\" REPEATS=\"-1\" HOTCUE=\"1\"/>"
            << "<CUE_V2 NAME=\"Loop\" DISPL_ORDER=\"0\" TYPE=\"5\" START=\"93000.0\" LEN=\"7742\" REPEATS=\"-1\" HOTCUE=\"4\"/>"
            << "<CUE_V2 NAME=\"n.n.\" DISPL_ORDER=\"0\" TYPE=\"0\" START=\"1000.0\" LEN=\"0\" REPEATS=\"-1\" HOTCUE=\"-1\"/>"
            << "<CUE_V2 NAME=\"Saved\" DISPL_ORDER=\"0\" TYPE=\"5\" START=\"200000.0\" LEN=\"3871\" REPEATS=\"-1\" HOTCUE=\"-1\"/></ENTRY>"
            << "<ENTRY TITLE=\"Glass\"><LOCATION DIR=\"" << esc (dbb) << "\" FILE=\"" << esc (fb) << "\" VOLUME=\"Macintosh HD\"/><INFO KEY=\"1d\"/></ENTRY>"
            << "</COLLECTION><PLAYLISTS><NODE TYPE=\"FOLDER\" NAME=\"$ROOT\"><SUBNODES COUNT=\"1\">"
            << "<NODE TYPE=\"FOLDER\" NAME=\"Radio\"><SUBNODES COUNT=\"1\"><NODE TYPE=\"PLAYLIST\" NAME=\"Show 12\"><PLAYLIST ENTRIES=\"2\" TYPE=\"LIST\" UUID=\"x\">"
            << "<ENTRY><PRIMARYKEY TYPE=\"TRACK\" KEY=\"Macintosh HD" << esc (da + fa) << "\"/></ENTRY>"
            << "<ENTRY><PRIMARYKEY TYPE=\"TRACK\" KEY=\"Macintosh HD" << esc (dbb + fb) << "\"/></ENTRY>"
            << "</PLAYLIST></NODE></SUBNODES></NODE></SUBNODES></NODE></PLAYLISTS></NML>";
        const auto f = dir.getChildFile ("collection.nml"); f.replaceWithText (nml);
        const auto lib = read (f);
        check (lib.problem.isEmpty() && lib.source == "Traktor", "Traktor: read");
        const auto* ta = find (lib, a.getFullPathName()); const auto* tb = find (lib, b.getFullPathName());
        check (ta != nullptr && tb != nullptr, "Traktor: the startup disk's name maps to / and paths come back exact");
        if (ta != nullptr) check (near (ta->bpm, 124.0, 0.01) && ta->keyPitchClass == 9 && ta->keyMinor, "Traktor: tempo and key");
        if (ta != nullptr) check (ta->cues.size() == 2 && ta->cues[0].num == 1 && near (ta->cues[0].seconds, 62.0) && ta->cues[1].num == 4 && near (ta->cues[1].seconds, 93.0),
                                  "Traktor: hot cues in seconds, the grid marker and unassigned cue left out");
        if (ta != nullptr)
        {
            check (ta->cues[0].name == "Drop" && ! ta->cues[0].hasColour, "Traktor: cue names (NML has no colours)");
            check (ta->memoryCues.size() == 1 && near (ta->memoryCues[0].seconds, 1.0) && ta->memoryCues[0].name.isEmpty(), "Traktor: an unassigned cue is a memory cue; \"n.n.\" is no name");
            check (ta->loops.size() == 2 && ta->loops[0].num == 4 && near (ta->loops[0].end, 100.742) && ta->loops[1].num == -1 && near (ta->loops[1].start, 200.0),
                   "Traktor: a hot loop and a stored loop, LEN in ms");
            const auto g = gridSettings (ta->grid);
            check (ta->grid.size() == 1 && g.valid && near (g.bpm, 123.999756, 1.0e-3) && near (g.barStartSeconds, 0.025, 1.0e-6), "Traktor: the grid marker (TYPE 4) and TEMPO make the grid");
        }
        if (tb != nullptr) check (tb->keyPitchClass == 0 && ! tb->keyMinor, "Traktor: Open Key from INFO when MUSICAL_KEY is missing");
        if (tb != nullptr) check (tb->grid.empty(), "Traktor: no grid marker, no grid");
        check (lib.playlists.size() == 1 && lib.playlists[0].name == "Radio / Show 12"
               && lib.playlists[0].paths == juce::StringArray { a.getFullPathName(), b.getFullPathName() }, "Traktor: playlist in a folder, in order");
        std::cout << "Traktor: " << lib.tracks.size() << " tracks, " << lib.playlists.size() << " playlists, " << lib.cuesFound() << " hot cues, "
                  << lib.memoryCuesFound() << " memory cues, " << lib.loopsFound() << " loops, " << lib.gridsFound() << " grids\n";
    }

    // ── Serato ──────────────────────────────────────────────────────────────
    {
        const auto serato = dir.getChildFile ("_Serato_"); serato.getChildFile ("Subcrates").createDirectory();
        // One file per container Serato writes, each with its own cues, loops and grid.
        const auto mp3 = music.getChildFile ("Serato Track.mp3");
        writeMp3 (mp3, id3Tag ({ { "Serato Markers2", markers2Payload ({ { 0, 32000, 0xcc0000, "Drop" }, { 3, 95250, 0x00cc00, "" } },
                                                                       { { 0, 64000, 71500, 0x0027aae1, "Build" } }) },
                                 { "Serato BeatGrid", beatGridPayload ({ { 0.5f, 64.0f }, { 0.5f + 64.0f * 60.0f / 106.0f, 106.0f } }) } }));
        const auto flac = music.getChildFile ("Serato Flac.flac");
        writeFlac (flac, { { "SERATO_MARKERS_V2", geobBodyBase64 ("Serato Markers2", markers2Payload ({ { 1, 15000, 0x3333ff, "Vocal \xc3\xa9" } }, {})) },
                           { "serato_beatgrid", geobBodyBase64 ("Serato BeatGrid", beatGridPayload ({ { 0.2f, 32.0f }, { 16.2f, 124.0f } })) } });
        const auto m4a = music.getChildFile ("Serato Aac.m4a");
        {
            auto wrap = [] (juce::String b64) { juce::String w; for (int i = 0; i < b64.length(); i += 72) w << b64.substring (i, i + 72) << "\n"; return w; };
            writeMp4 (m4a, { { "markersv2", wrap (geobBodyBase64 ("Serato Markers2", markers2Payload ({ { 7, 181000, 0xffff00, "Last" } }, { { 2, 10000, 12000, 0x0027aae1, "" } }))) },
                             { "beatgrid", geobBodyBase64 ("Serato BeatGrid", beatGridPayload ({ { 0.05f, 128.0f } })) } });
        }
        const auto aiff = music.getChildFile ("Serato Aiff.aiff");
        writeAiff (aiff, id3Tag ({ { "Serato Markers2", markers2Payload ({ { 2, 45500, 0xff00ff, "Hook" } }, {}) },
                                   { "Serato BeatGrid", beatGridPayload ({ { 1.25f, 140.0f } }) } }));
        const auto wav = music.getChildFile ("Serato Wav.wav");
        writeWav (wav, id3Tag ({ { "Serato Markers2", markers2Payload ({ { 5, 5000, 0x00ffff, "Intro" } }, {}) } }));
        auto stored = [] (const juce::File& f) { return f.getFullPathName().substring (1); };   // drive-relative
        juce::MemoryOutputStream db;
        putTag (db, "vrsn", utf16 ("2.0/Serato Scratch LIVE Database"));
        for (auto [f, bpm, key] : { std::make_tuple (mp3, "106.04", "Em"), std::make_tuple (a, "124.00", "8A"), std::make_tuple (flac, "124.00", "Am"),
                                    std::make_tuple (m4a, "128.00", "C"), std::make_tuple (aiff, "140.00", "Dm"), std::make_tuple (wav, "100.00", "G") })
        {
            juce::MemoryOutputStream trk;
            putTag (trk, "ttyp", utf16 ("mp3")); putTag (trk, "pfil", utf16 (stored (f))); putTag (trk, "tbpm", utf16 (bpm)); putTag (trk, "tkey", utf16 (key));
            juce::MemoryBlock flag; flag.append ("\x01", 1); putTag (trk, "bmis", flag);
            putTag (db, "otrk", block (trk));
        }
        serato.getChildFile ("database V2").replaceWithData (db.getData(), db.getDataSize());
        juce::MemoryOutputStream crate;
        putTag (crate, "vrsn", utf16 ("1.0/Serato ScratchLive Crate"));
        { juce::MemoryOutputStream col; putTag (col, "tvcn", utf16 ("song")); putTag (crate, "ovct", block (col)); }
        for (const auto& f : { b, mp3, a }) { juce::MemoryOutputStream t; putTag (t, "ptrk", utf16 (stored (f))); putTag (crate, "otrk", block (t)); }
        serato.getChildFile ("Subcrates").getChildFile ("Sets%%Friday.crate").replaceWithData (crate.getData(), crate.getDataSize());
        // A damaged crate: cut mid-way. What can be read is kept; nothing crashes.
        serato.getChildFile ("Subcrates").getChildFile ("Broken.crate").replaceWithData (crate.getData(), crate.getDataSize() - 7);

        const auto lib = read (dir);   // the folder that holds _Serato_
        check (lib.problem.isEmpty() && lib.source == "Serato", "Serato: read from the folder above _Serato_");
        const auto* tm = find (lib, mp3.getFullPathName()); const auto* ta = find (lib, a.getFullPathName());
        check (tm != nullptr && ta != nullptr && find (lib, b.getFullPathName()) != nullptr, "Serato: paths come back exact");
        if (tm != nullptr) check (near (tm->bpm, 106.04, 0.01) && tm->keyPitchClass == 4 && tm->keyMinor, "Serato: tempo and key from database V2");
        if (tm != nullptr) check (tm->cues.size() == 2 && tm->cues[0].num == 0 && near (tm->cues[0].seconds, 32.0) && tm->cues[1].num == 3 && near (tm->cues[1].seconds, 95.25),
                                  "Serato: hot cues from the MP3's Markers2 tag (got " + juce::String ((int) (tm != nullptr ? tm->cues.size() : 0)) + ")");
        if (ta != nullptr) check (ta->keyPitchClass == 9 && ta->keyMinor && ta->cues.empty(), "Serato: Camelot key; a file that is not a real MP3 tag gives no cues");
        if (tm != nullptr)
        {
            check (tm->tagRead == "ID3" && tm->cues[0].name == "Drop" && tm->cues[0].hasColour && tm->cues[0].colour == 0xcc0000 && tm->cues[1].colour == 0x00cc00,
                   "Serato MP3: cue names and colours");
            check (tm->loops.size() == 1 && tm->loops[0].num == 0 && near (tm->loops[0].start, 64.0) && near (tm->loops[0].end, 71.5) && tm->loops[0].name == "Build"
                   && tm->loops[0].colour == 0x27aae1, "Serato MP3: a saved loop");
            const auto g = gridSettings (tm->grid);
            check (tm->grid.size() == 2 && g.valid && near (g.bpm, 106.0, 0.01) && near (g.barStartSeconds, 0.5, 1.0e-5), "Serato MP3: BeatGrid, two markers at one tempo");
        }
        auto expectFile = [&] (const juce::File& f, const char* container, int slot, double sec, uint32_t colour, const juce::String& name, size_t loops, double gridBpm, double barStart, bool usable)
        {
            const auto* t = find (lib, f.getFullPathName());
            const juce::String what = juce::String ("Serato ") + container + " (" + f.getFileExtension() + "): ";
            check (t != nullptr, what + "track listed");
            if (t == nullptr) return;
            check (t->tagRead == container, what + "tag read (" + t->tagRead + ")");
            check (t->cues.size() == 1 && t->cues[0].num == slot && near (t->cues[0].seconds, sec) && t->cues[0].colour == colour && t->cues[0].name == name,
                   what + "hot cue slot, time, colour and name");
            check (t->loops.size() == loops, what + juce::String ((int) t->loops.size()) + " loops");
            const auto g = gridSettings (t->grid);
            if (gridBpm <= 0.0) check (t->grid.empty(), what + "no grid");
            else if (! usable) check (! t->grid.empty() && ! g.valid, what + "a grid with a tempo change is read, not offered");
            else check (g.valid && near (g.bpm, gridBpm, 0.01) && near (g.barStartSeconds, barStart, 1.0e-5), what + "beat grid");
        };
        expectFile (flac, "FLAC", 1, 15.0, 0x3333ff, juce::String::fromUTF8 ("Vocal \xc3\xa9"), 0, 120.0, 0.0, false);
        expectFile (m4a, "MP4", 7, 181.0, 0xffff00, "Last", 1, 128.0, 0.05, true);
        expectFile (aiff, "ID3", 2, 45.5, 0xff00ff, "Hook", 0, 140.0, 1.25, true);
        expectFile (wav, "ID3", 5, 5.0, 0x00ffff, "Intro", 0, 0.0, 0.0, true);
        check (lib.playlists.size() == 2, "Serato: two crates");
        for (const auto& p : lib.playlists)
        {
            if (p.name == "Sets / Friday") check (p.paths == juce::StringArray { b.getFullPathName(), mp3.getFullPathName(), a.getFullPathName() }, "Serato: subcrate name and order");
            else check (p.name == "Broken" && p.paths.size() == 2, "Serato: a damaged crate keeps what it can (" + juce::String (p.paths.size()) + ")");
        }
        std::cout << "Serato: " << lib.tracks.size() << " tracks, " << lib.playlists.size() << " crates, " << lib.cuesFound() << " hot cues, "
                  << lib.loopsFound() << " loops, " << lib.gridsFound() << " grids, " << lib.namedCuesFound() << " named, " << lib.colouredCuesFound() << " coloured\n";
    }

    // ── grid arithmetic ─────────────────────────────────────────────────────
    {
        // A first beat far into the song is brought back to the first bar, so the
        // Downbeat parameter (-16..16 beats) can hold it; the bar lines are the same.
        const auto far = gridSettings ({ { 30.1, 128.0, 1 } });
        check (far.valid && near (far.barStartSeconds, 0.1, 1.0e-9) && near (far.downbeatBeats, -0.1 * 128.0 / 60.0, 1.0e-6), "grid: a late first beat comes back to bar 1");
        const auto onBar = gridSettings ({ { 30.0, 128.0, 1 } });
        check (onBar.valid && near (onBar.barStartSeconds, 0.0, 1.0e-9), "grid: a bar exactly at 30 s puts bar 1 at the start");
        check (! gridSettings ({ { 0.0, 300.0, 1 } }).valid && ! gridSettings ({}).valid, "grid: out of range or empty is not offered");
        check (tempoDisagreement ("rekordbox", 128.0, 85.33) == "rekordbox 128.00 BPM, ours 85.33" && tempoDisagreement ("Traktor", 123.999756, 124.0).isEmpty(),
               "grid: the two tempos are shown side by side only when they disagree");
    }

    // ── a library grid on a channel plays where the library says ───────────
    // Our analysis read 2/3 of the tempo; the library's grid is put on through the
    // channel's parameters, and the real BeatSyncEngine is asked where each project
    // beat lands in the song.
    {
        const auto g = gridSettings ({ { 1.0, 124.0, 3 } });   // as rekordbox wrote it above
        TrackAnalysis analysis;
        analysis.sampleRate = 44100.0; analysis.detectedBpm = 82.667f; analysis.durationSeconds = 300.0;
        const auto grid = BeatSyncEngine::makeGrid (analysis, g.bpm, 0.0f, g.downbeatBeats,
                                                    BeatSyncEngine::TempoInterpretation::normal, BeatSyncEngine::SyncMode::strict);
        double worst = 0.0;
        for (double beat : { 0.0, 1.0, 2.0, 4.0, 37.0, 256.0 })
        {
            TransportSync::Snapshot t; t.bpm = 128.0; t.hostPlaying = true; t.ppqPosition = beat;
            const auto plan = BeatSyncEngine::makePlaybackPlan (t, grid, 44100.0, 300.0 * 44100.0, true, false);
            const double expected = g.barStartSeconds + beat * 60.0 / 124.0;
            worst = std::max (worst, plan.hasLockedSourcePosition ? std::abs (plan.lockedSourcePositionSamples / 44100.0 - expected) : 1.0);
        }
        check (worst < 1.0e-6, "grid: project beats land on the library's beats (worst " + juce::String (worst * 1000.0, 4) + " ms)");
        std::cout << "library grid through BeatSyncEngine: worst " << worst * 1000.0 << " ms over 6 project beats\n";
    }

    // ── applying it is a captured event ─────────────────────────────────────
    {
        MainPluginProcessor p;
        p.prepareToPlay (48000.0, 256);
        juce::AudioBuffer<float> buffer (p.getTotalNumOutputChannels(), 256); juce::MidiBuffer midi;
        check (p.beginMasterRecording (dir.getChildFile ("take.wav")), "processor: a take starts");
        buffer.clear(); p.processBlock (buffer, midi);
        p.setHotCue (0, 0, 62.0);
        buffer.clear(); p.processBlock (buffer, midi);
        const auto g = gridSettings ({ { 1.0, 124.0, 3 } });
        check (applyGridToParameters (p.parameters(), "deckA", g), "processor: grid applied");
        buffer.clear(); p.processBlock (buffer, midi);
        bool bpmEvent = false, downbeatEvent = false, syncEvent = false;
        for (const auto& e : p.getIntentCaptureSnapshot())
            if (e.type == stemdeck::events::EventType::param)
            {
                if (e.param.id == stemdeck::events::ParamId::bpmSource && near (e.param.value, 124.0, 0.01)) bpmEvent = true;
                if (e.param.id == stemdeck::events::ParamId::downbeat && near (e.param.value, g.downbeatBeats, 1.0e-3)) downbeatEvent = true;
                if (e.param.id == stemdeck::events::ParamId::syncMode) syncEvent = true;
            }
        p.stopMasterRecording();
        check (bpmEvent && downbeatEvent && syncEvent, "processor: tempo, bar start and sync mode are recorded events of the take");
        check (near (p.parameters().getRawParameterValue ("deckABpm")->load(), 124.0, 0.01)
               && near (p.parameters().getRawParameterValue ("deckADownbeat")->load(), g.downbeatBeats, 1.0e-3), "processor: the channel holds the library grid");
        check (near (p.getHotCue (0, 0), 62.0, 1.0e-9), "processor: a hot cue set before the tempo change stays where it was");
        p.releaseResources();
    }

    // ── what the app keeps, and the per-import choice ──────────────────────
    {
        Store store;
        addToStore (store, rekordboxLib);
        check (store.size() == 2 && ! store.begin()->second.useGrid, "store: an import keeps our analysis until asked");
        check (setUseLibraryGrids (store, rekordboxLib, true) == 1, "store: one of two grids can be used (the other changes tempo)");
        const auto file = dir.getChildFile ("dj-library-import.json");
        saveStore (store, file);
        const auto back = loadStore (file);
        const auto it = back.find (a.getFullPathName());
        check (back.size() == 2 && it != back.end() && it->second.useGrid && it->second.source == "rekordbox"
               && it->second.cues.size() == 2 && it->second.cues[0].name == "Drop" && it->second.cues[0].colour == 0x28e214
               && it->second.memoryCues.size() == 2 && it->second.loops.size() == 2 && near (it->second.loops[1].end, 307.742)
               && it->second.grid.size() == 1 && it->second.grid[0].beatInBar == 3, "store: everything comes back after a save");
        addToStore (store, rekordboxLib);
        check (! store[a.getFullPathName()].useGrid, "store: importing again goes back to our analysis");
    }

    damagedFiles (dir);
    songNames (dir);

    {
        const auto junk = dir.getChildFile ("junk.xml"); junk.replaceWithText ("<NML/>");
        check (read (junk).problem.isNotEmpty() && read (dir.getChildFile ("Music Folder")).problem.isNotEmpty(), "the wrong file is refused with a reason");
    }

    // ── a real Serato folder, if given ──────────────────────────────────────
    if (argc > 1)
    {
        const auto lib = readSerato (juce::File (argv[1]));
        check (lib.problem.isEmpty(), "real Serato folder: " + lib.problem);
        int keyed = 0, tempo = 0; for (const auto& t : lib.tracks) { keyed += t.keyPitchClass >= 0; tempo += t.bpm > 0; }
        std::map<juce::String, int> byExt, byTag;
        for (const auto& t : lib.tracks)
        {
            const juce::File f (t.path);
            byExt[f.getFileExtension().toLowerCase() + (f.existsAsFile() ? "" : " (missing)")]++;
            if (t.tagRead.isNotEmpty()) byTag[t.tagRead]++;
        }
        std::cout << "real Serato folder: " << lib.tracks.size() << " tracks (" << tempo << " with tempo, " << keyed << " with key), "
                  << lib.playlists.size() << " crates, " << lib.cuesFound() << " hot cues, " << lib.loopsFound() << " loops, "
                  << lib.gridsFound() << " grids, " << lib.namedCuesFound() << " named, " << lib.colouredCuesFound() << " coloured\n";
        for (const auto& [ext, n] : byExt) std::cout << "  files " << ext << ": " << n << "\n";
        for (const auto& [tag, n] : byTag) std::cout << "  Serato tags read from " << tag << ": " << n << " files\n";
    }

    dir.deleteRecursively();
    std::cout << (failures == 0 ? "all library import checks passed\n" : juce::String (failures) + " library import checks FAILED\n");
    return failures == 0 ? 0 : 1;
}
