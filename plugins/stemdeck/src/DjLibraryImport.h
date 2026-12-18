#pragma once

// =============================================================================
//  DjLibraryImport — bring a DJ's library over from rekordbox, Traktor or Serato.
// -----------------------------------------------------------------------------
//  Nobody switches if they lose their crates and cues. Each reader returns the
//  same thing: the tracks it found (full path, the other app's tempo and key, hot
//  cues) and the playlists / crates as ordered lists of paths.
//
//    rekordbox  rekordbox.xml (File > Export Collection in xml format)
//    Traktor    collection.nml (or any exported .nml playlist)
//    Serato     the _Serato_ folder: "database V2" for tempo and key,
//               Subcrates/*.crate for crates. Serato keeps cues, loops and the
//               beat grid inside each audio file: "Serato Markers2" and "Serato
//               BeatGrid" as ID3 GEOB frames (MP3, and the ID3 chunk of AIFF and
//               WAV), SERATO_MARKERS_V2 / SERATO_BEATGRID Vorbis comments (FLAC),
//               and ----:com.serato.dj:markersv2 / beatgrid atoms (MP4 / M4A).
//
//  What comes over: hot cues (slot, name, colour), memory cues, loops (hot and
//  stored), and the other app's beat grid (tempo and where a bar starts). The
//  grid is NOT applied by default: our analysis stands unless the user asks for
//  the library's grids for an import (gridSettings() turns one into the channel's
//  Bpm / Downbeat parameters, which are captured events).
//
//  The byte layouts follow the published descriptions (rekordbox's XML format
//  document, Traktor NML as written by Traktor 3, and the community write-ups of
//  Serato's tags, which Mixxx also reads). The fixtures in StemDeckLibraryImport
//  are written here to those layouts, not by the apps.
//
//  Read-only: nothing here writes to the other app's files or to the audio.
//  Pure (no UI, no processor) so StemDeckLibraryImport can check every reader.
// =============================================================================

#include <JuceHeader.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <vector>

namespace stemdeck::djimport
{
// A cue point. num is the hot cue slot 0-7, or -1 for a memory cue.
struct Cue
{
    int num = 0;
    double seconds = 0.0;
    juce::String name;              // empty if none
    bool hasColour = false;
    juce::uint32 colour = 0;        // 0xRRGGBB when hasColour
};

// A saved loop. num is the hot slot 0-7, or -1 for a stored (memory) loop.
struct Loop
{
    int num = -1;
    double start = 0.0, end = 0.0;  // seconds
    juce::String name;
    bool hasColour = false;
    juce::uint32 colour = 0;
};

// One anchor of the other app's beat grid: a beat at `seconds`, playing at `bpm`
// from there on. beatInBar is 1-4 where the app says (rekordbox), and 1 where the
// app's markers sit on bar starts by convention (Traktor, Serato).
struct GridMarker
{
    double seconds = 0.0;
    double bpm = 0.0;
    int beatInBar = 1;
};

// What a song is called. From the other app's library, or from the tags in the file.
struct Names
{
    juce::String title, artist, album, genre, comment;
    bool isEmpty() const { return title.isEmpty() && artist.isEmpty() && album.isEmpty() && genre.isEmpty() && comment.isEmpty(); }
};

struct Track
{
    juce::String path;              // full local path
    Names names;                    // as the other app shows it; empty fields if it had none
    float bpm = 0.0f;               // the other app's tempo, 0 if none
    int keyPitchClass = -1;         // 0 = C .. 11 = B, -1 if none
    bool keyMinor = false;
    std::vector<Cue> cues;          // hot cues, slot 0-7 (a hot loop's start is here too)
    std::vector<Cue> memoryCues;    // num -1
    std::vector<Loop> loops;
    std::vector<GridMarker> grid;   // sorted by time; empty if the app had none
    juce::String tagRead;           // Serato only: the file tag the markers came from
};

struct Playlist
{
    juce::String name;              // folders joined with " / "
    juce::StringArray paths;        // in the other app's order
};

struct Library
{
    juce::String source;            // "rekordbox", "Traktor", "Serato"
    std::vector<Track> tracks;
    std::vector<Playlist> playlists;
    juce::String problem;           // set when the file could not be read at all
    int cuesFound() const { int n = 0; for (const auto& t : tracks) n += (int) t.cues.size(); return n; }
    int memoryCuesFound() const { int n = 0; for (const auto& t : tracks) n += (int) t.memoryCues.size(); return n; }
    int loopsFound() const { int n = 0; for (const auto& t : tracks) n += (int) t.loops.size(); return n; }
    int gridsFound() const { int n = 0; for (const auto& t : tracks) n += t.grid.empty() ? 0 : 1; return n; }
    int namedCuesFound() const
    {
        int n = 0;
        for (const auto& t : tracks) { for (const auto& c : t.cues) n += c.name.isNotEmpty(); for (const auto& c : t.memoryCues) n += c.name.isNotEmpty(); }
        return n;
    }
    int colouredCuesFound() const { int n = 0; for (const auto& t : tracks) for (const auto& c : t.cues) n += c.hasColour; return n; }
};

// ── Damaged input ───────────────────────────────────────────────────────────
// Every reader ends here, and so does what is read back from disk: whatever a file
// claims, only values a song can have get through. Bad points are dropped one by one;
// a grid with one bad marker is dropped whole (the rest of it would be in the wrong
// place). Times over a day, tempos outside 20-999 and not-a-number are bad.
inline bool timeIsSane (double seconds) noexcept { return std::isfinite (seconds) && seconds >= 0.0 && seconds <= 86400.0; }
inline juce::String cleanText (const juce::String& text, int maxLength = 400)
{
    juce::String out;
    int length = 0;
    for (auto c : text)
    {
        if (length++ >= maxLength) break;
        if (c < 32 || c == 127 || c == 0xFFFD || c > 0x10FFFF || (c >= 0xD800 && c <= 0xDFFF)) c = ' ';
        out << juce::String::charToString (c);
    }
    return out.trim();
}
inline void cleanPoints (std::vector<Cue>& cues, std::vector<Cue>& memoryCues, std::vector<Loop>& loops, std::vector<GridMarker>& grid)
{
    constexpr size_t most = 1000;   // far past what any of the apps allow on one song
    auto tidy = [&] (auto& list, auto&& bad)
    {
        list.erase (std::remove_if (list.begin(), list.end(), bad), list.end());
        if (list.size() > most) list.resize (most);
        for (auto& item : list) { item.name = cleanText (item.name, 200); item.colour &= 0xFFFFFF; }
    };
    tidy (cues, [] (const Cue& c) { return ! timeIsSane (c.seconds) || c.num < 0 || c.num > 7; });
    tidy (memoryCues, [] (const Cue& c) { return ! timeIsSane (c.seconds); });
    for (auto& c : memoryCues) c.num = -1;
    tidy (loops, [] (const Loop& l) { return ! timeIsSane (l.start) || ! timeIsSane (l.end) || l.end <= l.start; });
    for (auto& l : loops) if (l.num < 0 || l.num > 7) l.num = -1;
    bool gridOk = grid.size() <= 50000;
    for (const auto& m : grid) gridOk = gridOk && timeIsSane (m.seconds) && std::isfinite (m.bpm) && m.bpm >= 20.0 && m.bpm <= 999.0;
    if (! gridOk) grid.clear();
    std::stable_sort (grid.begin(), grid.end(), [] (const auto& x, const auto& y) { return x.seconds < y.seconds; });
    for (auto& m : grid) m.beatInBar = juce::jlimit (1, 4, m.beatInBar);
}
inline void cleanNames (Names& n)
{
    for (auto* field : { &n.title, &n.artist, &n.album, &n.genre }) *field = cleanText (*field);
    n.comment = cleanText (n.comment, 2000);
}
inline Library cleaned (Library lib)
{
    lib.tracks.erase (std::remove_if (lib.tracks.begin(), lib.tracks.end(), [] (const Track& t) { return t.path.isEmpty() || t.path.length() > 4096; }), lib.tracks.end());
    for (auto& t : lib.tracks)
    {
        if (! std::isfinite (t.bpm) || t.bpm < 20.0f || t.bpm > 999.0f) t.bpm = 0.0f;
        if (t.keyPitchClass < 0 || t.keyPitchClass > 11) { t.keyPitchClass = -1; t.keyMinor = false; }
        cleanNames (t.names);
        cleanPoints (t.cues, t.memoryCues, t.loops, t.grid);
    }
    for (auto& p : lib.playlists) p.name = cleanText (p.name);
    return lib;
}

// The XML reader recurses once per nesting level and expands entities, so a file
// made to be nested thousands deep or to define entities would take the app down.
// No DJ app writes either. Checked on the raw bytes before parsing.
inline juce::String whyNotXml (const juce::MemoryBlock& data, const juce::String& what)
{
    const auto* d = static_cast<const char*> (data.getData());
    const size_t n = data.getSize();
    if (n == 0) return what + " (the file is empty or could not be read)";
    if (n > (size_t) 1024 * 1024 * 1024) return "the file is too large";
    int depth = 0; char quote = 0; bool inTag = false, closing = false;
    for (size_t i = 0; i < n; ++i)
    {
        const char c = d[i];
        if (c == 0) return what + " (it is damaged)";
        if (! inTag)
        {
            if (c != '<') continue;
            if (i + 3 < n && std::memcmp (d + i, "<!--", 4) == 0)
            {
                i += 4;
                while (i + 2 < n && std::memcmp (d + i, "-->", 3) != 0) ++i;
                i += 2; continue;
            }
            if (i + 8 < n && std::memcmp (d + i, "<!ENTITY", 8) == 0) return what;
            if (i + 1 < n && (d[i + 1] == '?' || d[i + 1] == '!')) continue;
            inTag = true; closing = i + 1 < n && d[i + 1] == '/';
        }
        else if (quote != 0) { if (c == quote) quote = 0; }
        else if (c == '"' || c == '\'') quote = c;
        else if (c == '>')
        {
            inTag = false;
            if (closing) --depth;
            else if (d[i - 1] != '/' && ++depth > 200) return what + " (it is nested too deep)";
        }
    }
    return {};
}
inline std::unique_ptr<juce::XmlElement> parseXmlFile (const juce::File& file, const juce::String& what, juce::String& problem)
{
    juce::MemoryBlock data;
    if (! file.existsAsFile() || ! file.loadFileAsData (data)) { problem = "the file could not be read"; return nullptr; }
    const auto* b = static_cast<const uint8_t*> (data.getData());
    if (data.getSize() >= 2 && ((b[0] == 0xff && b[1] == 0xfe) || (b[0] == 0xfe && b[1] == 0xff)))
    {
        const auto text = data.toString();   // UTF-16: turn it into UTF-8 first
        data = juce::MemoryBlock (text.toRawUTF8(), text.getNumBytesAsUTF8());
    }
    if (problem = whyNotXml (data, what); problem.isNotEmpty()) return nullptr;
    auto xml = juce::XmlDocument::parse (data.toString());
    if (xml == nullptr) problem = what + " (it is damaged)";
    return xml;
}

// ── Beat grids ──────────────────────────────────────────────────────────────
// True when every section of the grid plays at the same tempo (within 0.02 BPM).
inline bool gridIsConstant (const std::vector<GridMarker>& grid)
{
    for (const auto& m : grid)
        if (std::abs (m.bpm - grid.front().bpm) > 0.02) return false;
    return true;
}

// The library's grid as the channel's own grid parameters: the source tempo
// ("Bpm") and where bar 1 starts ("Downbeat", in source beats, negative, the
// convention "Set downbeat at playhead" uses). Both are captured parameters, so
// applying them is recorded in the take. Only a constant-tempo grid is offered:
// a grid with tempo changes cannot be one straight tempo, and our analysis stands
// for it. Bar start is reduced to the first bar (0-4 beats in) to stay inside the
// parameter's range; the grid repeats every bar, so the bar lines are the same.
struct GridSettings
{
    bool valid = false;
    juce::String whyNot;            // set when !valid
    float bpm = 0.0f;
    float downbeatBeats = 0.0f;     // the "Downbeat" parameter's value
    double barStartSeconds = 0.0;   // first bar start at or after 0
};

inline GridSettings gridSettings (const std::vector<GridMarker>& grid, int beatsPerBar = 4)
{
    GridSettings g;
    if (grid.empty()) { g.whyNot = "no beat grid"; return g; }
    if (! gridIsConstant (grid)) { g.whyNot = "the grid changes tempo"; return g; }
    const auto& first = grid.front();
    if (! (first.bpm >= 40.0 && first.bpm <= 240.0) || ! std::isfinite (first.seconds))
    { g.whyNot = "the grid's tempo is out of range"; return g; }
    const double bar = (double) juce::jmax (1, beatsPerBar);
    double beat = first.seconds * first.bpm / 60.0 - (double) (juce::jlimit (1, beatsPerBar, first.beatInBar) - 1);
    beat -= bar * std::floor (beat / bar);
    if (beat >= bar - 1.0e-9) beat = 0.0;
    g.valid = true;
    g.bpm = (float) first.bpm;
    g.downbeatBeats = (float) -beat;
    g.barStartSeconds = beat * 60.0 / first.bpm;
    return g;
}

// Put a library grid on a channel through its own parameters ("deckA" etc.):
// the source tempo, the bar start, no beat-offset nudge, normal tempo reading and
// Strict sync (the mode that plays a straight grid). Each is a captured parameter,
// so the change is an event in the take and replays. Message thread.
inline bool applyGridToParameters (juce::AudioProcessorValueTreeState& apvts, const juce::String& prefix, const GridSettings& g)
{
    if (! g.valid) return false;
    auto set = [&] (const juce::String& id, float value)
    {
        if (auto* p = apvts.getParameter (prefix + id))
        {
            const auto& range = p->getNormalisableRange();
            p->beginChangeGesture();
            p->setValueNotifyingHost (range.convertTo0to1 (range.snapToLegalValue (value)));
            p->endChangeGesture();
        }
    };
    set ("TempoInterpretation", 0.0f);
    set ("SyncMode", 0.0f);
    set ("BeatOffset", 0.0f);
    set ("Bpm", g.bpm);
    set ("Downbeat", g.downbeatBeats);
    return true;
}

// "rekordbox 128.00 BPM, ours 85.33" when the two tempos differ by more than half
// a percent; empty when they agree (or either is unknown).
inline juce::String tempoDisagreement (const juce::String& source, double theirs, double ours)
{
    if (theirs <= 1.0 || ours <= 1.0 || std::abs (theirs - ours) <= 0.005 * ours) return {};
    return source + " " + juce::String (theirs, 2) + " BPM, ours " + juce::String (ours, 2);
}

// ── Keys ────────────────────────────────────────────────────────────────────
// Accepts "Am", "F#", "Bbm", "Ebmin", "C major", Camelot "8A"/"12B" and Open Key
// "1m"/"6d". Returns false if the text is none of those.
inline bool parseKey (juce::String text, int& pitchClass, bool& minor)
{
    text = text.trim();
    if (text.isEmpty()) return false;
    const auto lower = text.toLowerCase();
    // Camelot or Open Key: a number 1-12 then one letter.
    if (juce::CharacterFunctions::isDigit (text[0]))
    {
        const int n = text.getIntValue();
        const auto letter = lower.getLastCharacter();
        if (n < 1 || n > 12 || text.length() > 3) return false;
        int camelot = n; bool isMinor;
        if (letter == 'a' || letter == 'b') isMinor = letter == 'a';
        else if (letter == 'm' || letter == 'd') { isMinor = letter == 'm'; camelot = (n + 6) % 12 + 1; }
        else return false;
        minor = isMinor;
        pitchClass = isMinor ? (8 + 7 * (camelot - 1)) % 12 : (11 + 7 * (camelot - 1)) % 12;
        return true;
    }
    static const std::pair<char, int> letters[] { { 'c', 0 }, { 'd', 2 }, { 'e', 4 }, { 'f', 5 }, { 'g', 7 }, { 'a', 9 }, { 'b', 11 } };
    int pc = -1;
    for (auto [c, v] : letters) if (lower[0] == c) pc = v;
    if (pc < 0) return false;
    int at = 1;
    if (at < lower.length() && (lower[at] == '#' || lower[at] == (juce::juce_wchar) 0x266F)) { ++pc; ++at; }
    else if (at < lower.length() && (lower[at] == 'b' || lower[at] == (juce::juce_wchar) 0x266D)) { --pc; ++at; }
    const auto rest = lower.substring (at).trim();
    if (rest.isEmpty() || rest == "maj" || rest == "major" || rest == "d") minor = false;
    else if (rest == "m" || rest == "min" || rest == "minor" || rest == "mi") minor = true;
    else return false;
    pitchClass = (pc + 12) % 12;
    return true;
}

// ── rekordbox XML ───────────────────────────────────────────────────────────
inline juce::String pathFromFileUrl (juce::String location)
{
    if (location.startsWithIgnoreCase ("file://localhost")) location = location.substring (16);
    else if (location.startsWithIgnoreCase ("file://")) location = location.substring (7);
    location = juce::URL::removeEscapeChars (location);
    // Windows: "/C:/Music/a.mp3"
    if (location.length() > 2 && location[0] == '/' && location[2] == ':') location = location.substring (1).replaceCharacter ('/', '\\');
    return location;
}

inline Library readRekordbox (const juce::File& xmlFile)
{
    Library lib; lib.source = "rekordbox";
    const auto xml = parseXmlFile (xmlFile, "not a rekordbox XML export", lib.problem);
    if (xml == nullptr) return lib;
    if (! xml->hasTagName ("DJ_PLAYLISTS")) { lib.problem = "not a rekordbox XML export"; return lib; }
    std::map<juce::String, juce::String> byId;   // TrackID -> path
    if (auto* collection = xml->getChildByName ("COLLECTION"))
        for (auto* tr : collection->getChildWithTagNameIterator ("TRACK"))
        {
            Track t; t.path = pathFromFileUrl (tr->getStringAttribute ("Location"));
            if (t.path.isEmpty()) continue;
            t.bpm = (float) tr->getDoubleAttribute ("AverageBpm", 0.0);
            parseKey (tr->getStringAttribute ("Tonality"), t.keyPitchClass, t.keyMinor);
            t.names = { tr->getStringAttribute ("Name"), tr->getStringAttribute ("Artist"), tr->getStringAttribute ("Album"),
                        tr->getStringAttribute ("Genre"), tr->getStringAttribute ("Comments") };
            // POSITION_MARK Type: 0 cue, 1 fade-in, 2 fade-out, 3 load, 4 loop.
            // Num 0-7 is a hot cue slot (A-H), -1 a memory cue or stored loop.
            for (auto* pm : tr->getChildWithTagNameIterator ("POSITION_MARK"))
            {
                const int num = pm->getIntAttribute ("Num", -1);
                const int type = pm->getIntAttribute ("Type", 0);
                const double start = pm->getDoubleAttribute ("Start", -1.0);
                if (start < 0.0 || num > 7 || num < -1) continue;
                Cue c; c.num = num; c.seconds = start; c.name = pm->getStringAttribute ("Name");
                if (pm->hasAttribute ("Red") && pm->hasAttribute ("Green") && pm->hasAttribute ("Blue"))
                {
                    c.hasColour = true;
                    c.colour = (juce::uint32) (juce::jlimit (0, 255, pm->getIntAttribute ("Red")) << 16
                                             | juce::jlimit (0, 255, pm->getIntAttribute ("Green")) << 8
                                             | juce::jlimit (0, 255, pm->getIntAttribute ("Blue")));
                }
                const double end = pm->getDoubleAttribute ("End", -1.0);
                if (type == 4 && end > start)
                    t.loops.push_back ({ num, start, end, c.name, c.hasColour, c.colour });
                if (num >= 0) t.cues.push_back (c);                 // a hot loop's start is its pad
                else if (type != 4) t.memoryCues.push_back (c);
            }
            // TEMPO: one per tempo section. Inizio is a beat's time in seconds,
            // Battito its place in the bar (1-4).
            for (auto* tempo : tr->getChildWithTagNameIterator ("TEMPO"))
            {
                const double at = tempo->getDoubleAttribute ("Inizio", -1.0), bpm = tempo->getDoubleAttribute ("Bpm", 0.0);
                if (at >= 0.0 && bpm > 0.0) t.grid.push_back ({ at, bpm, juce::jlimit (1, 4, tempo->getIntAttribute ("Battito", 1)) });
            }
            std::sort (t.grid.begin(), t.grid.end(), [] (const auto& x, const auto& y) { return x.seconds < y.seconds; });
            byId[tr->getStringAttribute ("TrackID")] = t.path;
            lib.tracks.push_back (std::move (t));
        }
    std::function<void (const juce::XmlElement&, const juce::String&)> walk = [&] (const juce::XmlElement& node, const juce::String& prefix)
    {
        for (auto* child : node.getChildWithTagNameIterator ("NODE"))
        {
            const auto name = child->getStringAttribute ("Name");
            const auto full = prefix.isEmpty() ? name : prefix + " / " + name;
            if (child->getIntAttribute ("Type", 0) == 1)
            {
                Playlist p; p.name = full;
                const bool byLocation = child->getIntAttribute ("KeyType", 0) == 1;
                for (auto* entry : child->getChildWithTagNameIterator ("TRACK"))
                {
                    const auto key = entry->getStringAttribute ("Key");
                    const auto path = byLocation ? pathFromFileUrl (key) : (byId.count (key) ? byId[key] : juce::String());
                    if (path.isNotEmpty()) p.paths.add (path);
                }
                lib.playlists.push_back (std::move (p));
            }
            else walk (*child, name == "ROOT" && prefix.isEmpty() ? juce::String() : full);
        }
    };
    if (auto* playlists = xml->getChildByName ("PLAYLISTS")) walk (*playlists, {});
    return cleaned (std::move (lib));
}

// ── Traktor NML ─────────────────────────────────────────────────────────────
// A Traktor location is VOLUME + DIR + FILE, with "/:" as the separator. On a Mac
// the startup disk is named ("Macintosh HD") but mounted at "/".
inline juce::String traktorPath (const juce::String& volume, const juce::String& dir, const juce::String& file)
{
    const auto d = dir.replace ("/:", "/");
    if (volume.endsWithChar (':')) return (volume + d + file).replaceCharacter ('/', '\\');   // Windows "C:"
    const juce::File mounted ("/Volumes/" + volume);
    const bool external = volume.isNotEmpty() && mounted.isDirectory() && ! mounted.isSymbolicLink();
    return (external ? mounted.getFullPathName() : juce::String()) + d + file;
}

inline Library readTraktor (const juce::File& nmlFile)
{
    Library lib; lib.source = "Traktor";
    const auto xml = parseXmlFile (nmlFile, "not a Traktor NML file", lib.problem);
    if (xml == nullptr) return lib;
    if (! xml->hasTagName ("NML")) { lib.problem = "not a Traktor NML file"; return lib; }
    std::map<juce::String, juce::String> byKey;   // "VOLUME/:DIR/:FILE" -> path
    if (auto* collection = xml->getChildByName ("COLLECTION"))
        for (auto* entry : collection->getChildWithTagNameIterator ("ENTRY"))
        {
            auto* loc = entry->getChildByName ("LOCATION");
            if (loc == nullptr) continue;
            const auto volume = loc->getStringAttribute ("VOLUME"), dir = loc->getStringAttribute ("DIR"), file = loc->getStringAttribute ("FILE");
            if (file.isEmpty()) continue;
            Track t; t.path = traktorPath (volume, dir, file);
            t.names.title = entry->getStringAttribute ("TITLE"); t.names.artist = entry->getStringAttribute ("ARTIST");
            if (auto* album = entry->getChildByName ("ALBUM")) t.names.album = album->getStringAttribute ("TITLE");
            if (auto* info = entry->getChildByName ("INFO"))
            { t.names.genre = info->getStringAttribute ("GENRE"); t.names.comment = info->getStringAttribute ("COMMENT"); }
            if (auto* tempo = entry->getChildByName ("TEMPO")) t.bpm = (float) tempo->getDoubleAttribute ("BPM", 0.0);
            if (auto* key = entry->getChildByName ("MUSICAL_KEY"))
            {
                const int v = key->getIntAttribute ("VALUE", -1);   // 0-11 C..B major, 12-23 C..B minor
                if (v >= 0 && v < 24) { t.keyPitchClass = v % 12; t.keyMinor = v >= 12; }
            }
            if (t.keyPitchClass < 0)
                if (auto* info = entry->getChildByName ("INFO")) parseKey (info->getStringAttribute ("KEY"), t.keyPitchClass, t.keyMinor);
            // CUE_V2 TYPE: 0 cue, 1 fade-in, 2 fade-out, 3 load, 4 grid marker,
            // 5 loop. START and LEN are milliseconds. HOTCUE 0-7 is a pad, -1 none.
            // "n.n." is Traktor's name for an unnamed cue. NML holds no cue colour.
            std::vector<double> gridMs;
            for (auto* cue : entry->getChildWithTagNameIterator ("CUE_V2"))
            {
                const int hot = cue->getIntAttribute ("HOTCUE", -1), type = cue->getIntAttribute ("TYPE", 0);
                const double ms = cue->getDoubleAttribute ("START", -1.0);
                if (ms < 0.0) continue;
                if (type == 4) { gridMs.push_back (ms); continue; }
                Cue c; c.num = hot >= 0 && hot < 8 ? hot : -1; c.seconds = ms / 1000.0;
                c.name = cue->getStringAttribute ("NAME");
                if (c.name == "n.n.") c.name = {};
                const double len = cue->getDoubleAttribute ("LEN", 0.0);
                if (type == 5 && len > 0.0) t.loops.push_back ({ c.num, c.seconds, (ms + len) / 1000.0, c.name, false, 0 });
                if (c.num >= 0) t.cues.push_back (c);
                else if (type != 5) t.memoryCues.push_back (c);
            }
            // Traktor has one tempo per track; its grid marker sits on a bar start.
            std::sort (gridMs.begin(), gridMs.end());
            if (! gridMs.empty() && t.bpm > 0.0f) t.grid.push_back ({ gridMs.front() / 1000.0, (double) t.bpm, 1 });
            byKey[volume + dir + file] = t.path;
            lib.tracks.push_back (std::move (t));
        }
    std::function<void (const juce::XmlElement&, const juce::String&)> walk = [&] (const juce::XmlElement& node, const juce::String& prefix)
    {
        for (auto* sub : node.getChildWithTagNameIterator ("SUBNODES"))
            for (auto* child : sub->getChildWithTagNameIterator ("NODE"))
            {
                const auto name = child->getStringAttribute ("NAME");
                const auto full = prefix.isEmpty() ? name : prefix + " / " + name;
                if (child->getStringAttribute ("TYPE") == "PLAYLIST")
                {
                    Playlist p; p.name = full;
                    if (auto* list = child->getChildByName ("PLAYLIST"))
                        for (auto* e : list->getChildWithTagNameIterator ("ENTRY"))
                            if (auto* pk = e->getChildByName ("PRIMARYKEY"))
                            {
                                const auto key = pk->getStringAttribute ("KEY");
                                if (byKey.count (key)) { p.paths.add (byKey[key]); continue; }
                                // A key Traktor wrote for a file outside the collection.
                                const int colon = key.indexOf ("/:");
                                if (colon > 0) p.paths.add (traktorPath (key.substring (0, colon), key.substring (colon, key.lastIndexOf ("/:") + 2), key.fromLastOccurrenceOf ("/:", false, false)));
                            }
                    lib.playlists.push_back (std::move (p));
                }
                else walk (*child, full);
            }
    };
    if (auto* playlists = xml->getChildByName ("PLAYLISTS"))
        for (auto* root : playlists->getChildWithTagNameIterator ("NODE")) walk (*root, {});
    return cleaned (std::move (lib));
}

// ── Serato ──────────────────────────────────────────────────────────────────
namespace serato
{
    // Serato's files are a flat run of [4-byte tag][4-byte big-endian length][data].
    // Tags starting with 'o' hold more tags; 'p' and 't' hold UTF-16BE text.
    struct Field { juce::String tag; const uint8_t* data = nullptr; size_t size = 0; };
    inline uint32_t be32 (const uint8_t* p) { return (uint32_t) p[0] << 24 | (uint32_t) p[1] << 16 | (uint32_t) p[2] << 8 | p[3]; }
    inline std::vector<Field> fields (const uint8_t* data, size_t size)
    {
        std::vector<Field> out;
        for (size_t at = 0; at + 8 <= size;)
        {
            const size_t len = be32 (data + at + 4);
            if (len > size - at - 8) break;   // damaged: stop, keep what was read
            out.push_back ({ juce::String::fromUTF8 ((const char*) data + at, 4), data + at + 8, len });
            at += 8 + len;
        }
        return out;
    }
    inline juce::String text (const Field& f)
    {
        juce::String s;
        for (size_t i = 0; i + 1 < f.size; i += 2)
        {
            auto c = (juce::juce_wchar) (f.data[i] << 8 | f.data[i + 1]);
            if (c == 0) break;
            if (c >= 0xD800 && c <= 0xDFFF)   // a pair makes one character (emoji); half a pair is damage
            {
                const auto low = i + 3 < f.size ? (juce::juce_wchar) (f.data[i + 2] << 8 | f.data[i + 3]) : 0;
                if (c > 0xDBFF || low < 0xDC00 || low > 0xDFFF) continue;
                c = 0x10000 + ((c - 0xD800) << 10) + (low - 0xDC00); i += 2;
            }
            s += juce::String::charToString (c);
        }
        return s;
    }
    // Paths are stored relative to the root of the drive the _Serato_ folder is on.
    inline juce::String driveRoot (const juce::File& seratoFolder)
    {
        const auto p = seratoFolder.getFullPathName();
       #if JUCE_WINDOWS
        if (p.length() > 1 && p[1] == ':') return p.substring (0, 2);   // "D:"
       #endif
        if (p.startsWith ("/Volumes/"))
        {
            const auto name = p.fromFirstOccurrenceOf ("/Volumes/", false, false).upToFirstOccurrenceOf ("/", false, false);
            return "/Volumes/" + name;
        }
        return {};
    }
    inline juce::String fullPath (const juce::String& root, juce::String stored)
    {
       #if JUCE_WINDOWS
        stored = stored.replaceCharacter ('/', '\\');
        if (stored.length() > 1 && stored[1] == ':') return stored;
        return root + "\\" + stored.trimCharactersAtStart ("\\");
       #else
        if (stored.startsWithChar ('/')) return stored;   // some versions store it absolute
        return root + "/" + stored;
       #endif
    }

    // ── Tags inside the audio files ─────────────────────────────────────────
    struct FileMarkers
    {
        std::vector<Cue> cues;
        std::vector<Loop> loops;
        std::vector<GridMarker> grid;
        juce::String container;     // which tag was read: "ID3", "FLAC", "MP4", or empty
        Names names;                // title, artist... from the same tags
    };

    inline void setIfEmpty (juce::String& field, const juce::String& value) { if (field.isEmpty()) field = value.trim(); }

    // ID3's numbered genres (the first 80, the ones in the standard).
    inline juce::String genreByNumber (int n)
    {
        static const char* const names[] = { "Blues", "Classic Rock", "Country", "Dance", "Disco", "Funk", "Grunge", "Hip-Hop", "Jazz", "Metal",
            "New Age", "Oldies", "Other", "Pop", "R&B", "Rap", "Reggae", "Rock", "Techno", "Industrial", "Alternative", "Ska", "Death Metal", "Pranks",
            "Soundtrack", "Euro-Techno", "Ambient", "Trip-Hop", "Vocal", "Jazz+Funk", "Fusion", "Trance", "Classical", "Instrumental", "Acid", "House",
            "Game", "Sound Clip", "Gospel", "Noise", "Alternative Rock", "Bass", "Soul", "Punk", "Space", "Meditative", "Instrumental Pop",
            "Instrumental Rock", "Ethnic", "Gothic", "Darkwave", "Techno-Industrial", "Electronic", "Pop-Folk", "Eurodance", "Dream", "Southern Rock",
            "Comedy", "Cult", "Gangsta", "Top 40", "Christian Rap", "Pop/Funk", "Jungle", "Native US", "Cabaret", "New Wave", "Psychedelic", "Rave",
            "Showtunes", "Trailer", "Lo-Fi", "Tribal", "Acid Punk", "Acid Jazz", "Polka", "Retro", "Musical", "Rock & Roll", "Hard Rock" };
        return juce::isPositiveAndBelow (n, (int) std::size (names)) ? juce::String (names[n]) : juce::String();
    }
    inline juce::String genreText (const juce::String& raw)   // "House", "(35)", "(35)Deep House", "35"
    {
        if (raw.startsWithChar ('(') && raw.containsChar (')'))
        {
            const auto rest = raw.fromFirstOccurrenceOf (")", false, false).trim();
            return rest.isNotEmpty() ? rest : genreByNumber (raw.substring (1).getIntValue());
        }
        return raw.isNotEmpty() && raw.containsOnly ("0123456789") ? genreByNumber (raw.getIntValue()) : raw;
    }

    inline juce::String latin1 (const uint8_t* p, size_t n)
    {
        juce::String s;
        for (size_t i = 0; i < n && p[i] != 0 && i < 4000; ++i) s << juce::String::charToString ((juce::juce_wchar) p[i]);
        return s;
    }
    // One ID3 string at p, in the frame's encoding; `used` is how far it reached.
    inline juce::String id3Text (int encoding, const uint8_t* p, size_t n, size_t* used = nullptr)
    {
        juce::String s; size_t at = 0;
        if (encoding == 1 || encoding == 2)
        {
            bool little = false;
            if (n >= 2 && p[0] == 0xff && p[1] == 0xfe) { little = true; at = 2; }
            else if (n >= 2 && p[0] == 0xfe && p[1] == 0xff) at = 2;
            juce::MemoryBlock units;
            for (; at + 1 < n; at += 2)
            {
                const uint8_t pair[2] { little ? p[at + 1] : p[at], little ? p[at] : p[at + 1] };
                if (pair[0] == 0 && pair[1] == 0) { at += 2; break; }
                if (units.getSize() < 8000) units.append (pair, 2);
            }
            s = text ({ {}, static_cast<const uint8_t*> (units.getData()), units.getSize() });
        }
        else
        {
            while (at < n && p[at] != 0) ++at;
            s = encoding == 3 && juce::CharPointer_UTF8::isValidString ((const char*) p, (int) juce::jmin (at, (size_t) 8000))
                  ? juce::String::fromUTF8 ((const char*) p, (int) juce::jmin (at, (size_t) 8000)) : latin1 (p, at);
            if (at < n) ++at;
        }
        if (used != nullptr) *used = juce::jmin (at, n);
        return s;
    }

    // Base64 that tolerates what Serato writes: line breaks, missing padding, a
    // trailing NUL. Stops at the first '=' or NUL.
    inline juce::MemoryBlock decodeBase64 (const uint8_t* data, size_t size)
    {
        juce::MemoryOutputStream out;
        uint32_t acc = 0; int bits = 0;
        for (size_t i = 0; i < size; ++i)
        {
            const uint8_t c = data[i];
            int v;
            if (c >= 'A' && c <= 'Z') v = c - 'A';
            else if (c >= 'a' && c <= 'z') v = c - 'a' + 26;
            else if (c >= '0' && c <= '9') v = c - '0' + 52;
            else if (c == '+') v = 62;
            else if (c == '/') v = 63;
            else if (c == '=' || c == 0) break;
            else continue;   // line breaks and spaces
            acc = (acc << 6) | (uint32_t) v; bits += 6;
            if (bits >= 8) { bits -= 8; out.writeByte ((char) ((acc >> bits) & 0xff)); }
        }
        return out.getMemoryBlock();
    }

    // FLAC and MP4 carry the GEOB frame's body base64-encoded:
    // "application/octet-stream\0" "\0" (file name) "<description>\0" then the
    // payload. Returns the payload, or nothing if the description is not `want`.
    inline juce::MemoryBlock geobBodyPayload (const juce::MemoryBlock& body, const char* want)
    {
        const auto* d = static_cast<const uint8_t*> (body.getData());
        const size_t n = body.getSize();
        size_t at = 0;
        auto skip = [&] () -> juce::String
        {
            const size_t from = at;
            while (at < n && d[at] != 0) ++at;
            const juce::String s ((const char*) d + from, at - from);
            ++at;
            return s;
        };
        skip(); skip();
        if (at > n || skip() != want || at > n) return {};
        return juce::MemoryBlock (d + at, n - at);
    }

    inline uint32_t rgb (const uint8_t* p) { return (uint32_t) p[0] << 16 | (uint32_t) p[1] << 8 | p[2]; }
    inline juce::String utf8Name (const uint8_t* p, size_t avail)
    {
        size_t len = 0; while (len < avail && p[len] != 0) ++len;
        return juce::String::fromUTF8 ((const char*) p, (int) len);
    }

    // "Serato Markers2" payload: 0x01 0x01, then base64 (line-wrapped, padding
    // sometimes missing) of: 0x01 0x01, entries of [name\0][u32 BE length][data],
    // ending with a NUL. Entries read here:
    //   CUE  00 | index | u32 ms | 00 | RGB | 00 00 | name\0
    //   LOOP 00 | index | u32 start ms | u32 end ms | ff ff ff ff | ARGB | 00 | locked | name\0
    // COLOR, BPMLOCK, FLIP and anything else are skipped by length.
    inline void parseMarkers2 (const juce::MemoryBlock& payload, FileMarkers& out)
    {
        if (payload.getSize() < 3) return;
        const auto decoded = decodeBase64 (static_cast<const uint8_t*> (payload.getData()) + 2, payload.getSize() - 2);
        const auto* d = static_cast<const uint8_t*> (decoded.getData());
        const size_t n = decoded.getSize();
        size_t at = 2;   // version 0x01 0x01
        while (at < n)
        {
            size_t end = at; while (end < n && d[end] != 0) ++end;
            if (end >= n) break;
            const juce::String name ((const char*) d + at, end - at);
            at = end + 1;
            if (name.isEmpty() || at + 4 > n) break;
            const size_t len = be32 (d + at); at += 4;
            if (len > n - at) break;
            const uint8_t* e = d + at;
            if (name == "CUE" && len >= 13 && e[1] < 8)
            {
                Cue c; c.num = e[1]; c.seconds = be32 (e + 2) / 1000.0;
                c.hasColour = true; c.colour = rgb (e + 7);
                c.name = utf8Name (e + 12, len - 12);
                out.cues.push_back (c);
            }
            else if (name == "LOOP" && len >= 21 && e[1] < 8)
            {
                Loop l; l.num = e[1]; l.start = be32 (e + 2) / 1000.0; l.end = be32 (e + 6) / 1000.0;
                l.hasColour = true; l.colour = rgb (e + 15);
                l.name = utf8Name (e + 20, len - 20);
                if (l.end > l.start) out.loops.push_back (l);
            }
            at += len;
        }
    }

    // "Serato BeatGrid" payload: 0x01 0x00, u32 BE marker count, then markers of
    // 8 bytes: float32 BE position in seconds, then for every marker but the last
    // a u32 BE count of beats to the next marker, and for the last a float32 BE
    // tempo. One footer byte follows. Markers sit on bar starts.
    inline std::vector<GridMarker> parseBeatGrid (const juce::MemoryBlock& payload)
    {
        std::vector<GridMarker> grid;
        const auto* d = static_cast<const uint8_t*> (payload.getData());
        const size_t n = payload.getSize();
        if (n < 6 || d[0] != 1 || d[1] != 0) return grid;
        const size_t count = be32 (d + 2);
        if (count == 0 || count > (n - 6) / 8) return grid;
        auto f32 = [] (const uint8_t* p) { const uint32_t u = be32 (p); float f; std::memcpy (&f, &u, 4); return (double) f; };
        for (size_t i = 0; i < count; ++i)
        {
            const uint8_t* m = d + 6 + 8 * i;
            const double pos = f32 (m);
            double bpm = 0.0;
            if (i + 1 < count)
            {
                const double next = f32 (m + 8);
                const uint32_t beats = be32 (m + 4);
                if (next > pos && beats > 0) bpm = beats * 60.0 / (next - pos);
            }
            else bpm = f32 (m + 4);
            if (! std::isfinite (pos) || ! std::isfinite (bpm) || pos < -1.0 || bpm <= 0.0) return {};
            grid.push_back ({ juce::jmax (0.0, pos), bpm, 1 });
        }
        return grid;
    }

    // ID3v2.2, 2.3 or 2.4 (`tag` starts at "ID3"): the song's names, and Serato's
    // GEOB frames. Serato writes ISO-8859-1 text: [0x00][MIME\0][file name\0]
    // [description\0][payload].
    inline void readId3Tag (const uint8_t* t, size_t size, FileMarkers& out)
    {
        if (size < 10 || t[0] != 'I' || t[1] != 'D' || t[2] != '3') return;
        const int version = t[3];
        if (version < 2 || version > 4) return;
        auto sync28 = [] (const uint8_t* p) { return (size_t) (p[0] & 0x7f) << 21 | (size_t) (p[1] & 0x7f) << 14 | (size_t) (p[2] & 0x7f) << 7 | (size_t) (p[3] & 0x7f); };
        size_t limit = juce::jmin (size, sync28 (t + 6) + 10);
        const uint8_t flags = t[5];
        // "Unsynchronised": a 0 was put after every 0xff. 2.2 and 2.3 do it to the
        // whole tag, 2.4 frame by frame.
        auto undoUnsync = [] (const uint8_t* p, size_t n)
        {
            juce::MemoryBlock plain (n, false); auto* o = static_cast<uint8_t*> (plain.getData()); size_t m = 0;
            for (size_t i = 0; i < n; ++i) { o[m++] = p[i]; if (p[i] == 0xff && i + 1 < n && p[i + 1] == 0) ++i; }
            plain.setSize (m);
            return plain;
        };
        juce::MemoryBlock whole;
        if ((flags & 0x80) != 0 && version < 4)
        {
            whole = undoUnsync (t, limit); t = static_cast<const uint8_t*> (whole.getData()); limit = whole.getSize();
        }
        size_t at = 10;
        if (version > 2 && (flags & 0x40) != 0 && at + 4 <= limit)   // extended header: skip it
            at += version == 4 ? sync28 (t + 10) : (size_t) be32 (t + 10) + 4;
        const size_t head = version == 2 ? 6 : 10, idLength = version == 2 ? 3 : 4;
        bool any = false;
        while (at < limit && limit - at > head)
        {
            if (t[at] == 0) break;   // padding
            const juce::String id = latin1 (t + at, idLength);
            size_t frameSize = version == 2 ? ((size_t) t[at + 3] << 16 | (size_t) t[at + 4] << 8 | t[at + 5])
                             : version == 4 ? sync28 (t + at + 4) : (size_t) be32 (t + at + 4);
            const size_t body = at + head;
            if (frameSize > limit - body) break;
            const uint8_t format = version == 2 ? 0 : t[at + 9];
            at = body + frameSize;
            if ((format & (version == 4 ? 0x0c : 0xc0)) != 0) continue;   // compressed or encrypted
            const uint8_t* f = t + body;
            juce::MemoryBlock plain;
            if (version == 4 && (format & 0x01) != 0) { if (frameSize < 4) continue; f += 4; frameSize -= 4; }   // a length comes first
            if (version == 4 && ((format & 0x02) != 0 || (flags & 0x80) != 0))
            { plain = undoUnsync (f, frameSize); f = static_cast<const uint8_t*> (plain.getData()); frameSize = plain.getSize(); }
            if (frameSize < 2) continue;

            auto words = [&] { return id3Text (f[0], f + 1, frameSize - 1); };
            if (id == "TIT2" || id == "TT2") setIfEmpty (out.names.title, words());
            else if (id == "TPE1" || id == "TP1") setIfEmpty (out.names.artist, words());
            else if (id == "TALB" || id == "TAL") setIfEmpty (out.names.album, words());
            else if (id == "TCON" || id == "TCO") setIfEmpty (out.names.genre, genreText (words()));
            else if ((id == "COMM" || id == "COM") && frameSize > 4)   // encoding, language, short description, text
            {
                size_t used = 0;
                const auto about = id3Text (f[0], f + 4, frameSize - 4, &used);
                if (! about.startsWith ("iTun")) setIfEmpty (out.names.comment, id3Text (f[0], f + 4 + used, frameSize - 4 - used));
            }
            else if (id == "GEOB" && f[0] == 0)
            {
                size_t p = 1; const size_t end = frameSize;
                auto skipString = [&] { while (p < end && f[p] != 0) ++p; ++p; };
                skipString();                                 // MIME type
                skipString();                                 // file name
                const size_t descStart = p; skipString();      // description
                if (p <= end)
                {
                    const auto desc = latin1 (f + descStart, p - 1 - descStart);
                    const juce::MemoryBlock payload (f + p, end - p);
                    if (desc == "Serato Markers2") { parseMarkers2 (payload, out); any = true; }
                    else if (desc == "Serato BeatGrid") { out.grid = parseBeatGrid (payload); any = true; }
                }
            }
        }
        if (any) out.container = "ID3";
    }

    // ID3v1: the last 128 bytes of an MP3. Fixed fields, only used for what 2.x left empty.
    inline void readId3v1 (juce::FileInputStream& in, Names& names)
    {
        uint8_t t[128];
        if (in.getTotalLength() < 128 || ! in.setPosition (in.getTotalLength() - 128) || in.read (t, 128) != 128 || std::memcmp (t, "TAG", 3) != 0) return;
        setIfEmpty (names.title, latin1 (t + 3, 30)); setIfEmpty (names.artist, latin1 (t + 33, 30));
        setIfEmpty (names.album, latin1 (t + 63, 30)); setIfEmpty (names.comment, latin1 (t + 97, 28));
        setIfEmpty (names.genre, genreByNumber (t[127]));
    }

    inline FileMarkers markersFromMp3 (const juce::File& file)
    {
        FileMarkers out;
        juce::FileInputStream in (file);
        uint8_t header[10];
        if (! in.openedOk() || in.read (header, 10) != 10) return out;
        if (header[0] != 'I' || header[1] != 'D' || header[2] != '3') { readId3v1 (in, out.names); return out; }
        const size_t tagSize = (size_t) (header[6] & 0x7f) << 21 | (size_t) (header[7] & 0x7f) << 14 | (size_t) (header[8] & 0x7f) << 7 | (header[9] & 0x7f);
        if (tagSize > 64u * 1024u * 1024u) return out;
        juce::MemoryBlock tag (header, 10);
        in.readIntoMemoryBlock (tag, (ssize_t) tagSize);
        readId3Tag (static_cast<const uint8_t*> (tag.getData()), tag.getSize(), out);
        readId3v1 (in, out.names);
        return out;
    }

    // AIFF (big-endian "FORM") and WAV (little-endian "RIFF") keep an ID3v2 tag in
    // a chunk named "ID3 " or "id3 ".
    inline FileMarkers markersFromChunkedFile (const juce::File& file)
    {
        FileMarkers out;
        juce::FileInputStream in (file);
        uint8_t head[12];
        if (! in.openedOk() || in.read (head, 12) != 12) return out;
        const bool aiff = std::memcmp (head, "FORM", 4) == 0, riff = std::memcmp (head, "RIFF", 4) == 0;
        if (! aiff && ! riff) return out;
        Names info;
        while (! in.isExhausted())
        {
            uint8_t ch[8];
            if (in.read (ch, 8) != 8) break;
            const uint32_t size = aiff ? be32 (ch + 4) : ((uint32_t) ch[7] << 24 | (uint32_t) ch[6] << 16 | (uint32_t) ch[5] << 8 | ch[4]);
            const auto next = in.getPosition() + (juce::int64) size + (size & 1);
            if ((std::memcmp (ch, "ID3 ", 4) == 0 || std::memcmp (ch, "id3 ", 4) == 0) && size <= 64u * 1024u * 1024u)
            {
                juce::MemoryBlock tag;
                in.readIntoMemoryBlock (tag, (ssize_t) size);
                readId3Tag (static_cast<const uint8_t*> (tag.getData()), tag.getSize(), out);
            }
            else if (riff && std::memcmp (ch, "LIST", 4) == 0 && size >= 4 && size <= 1024 * 1024)   // WAV's own names
            {
                juce::MemoryBlock list;
                in.readIntoMemoryBlock (list, (ssize_t) size);
                const auto* l = static_cast<const uint8_t*> (list.getData()); const size_t n = list.getSize();
                if (n >= 4 && std::memcmp (l, "INFO", 4) == 0)
                    for (size_t at = 4; at + 8 <= n;)
                    {
                        const size_t len = (size_t) l[at + 7] << 24 | (size_t) l[at + 6] << 16 | (size_t) l[at + 5] << 8 | l[at + 4];
                        if (len > n - at - 8) break;
                        const auto value = id3Text (3, l + at + 8, len);
                        if (std::memcmp (l + at, "INAM", 4) == 0) setIfEmpty (info.title, value);
                        else if (std::memcmp (l + at, "IART", 4) == 0) setIfEmpty (info.artist, value);
                        else if (std::memcmp (l + at, "IPRD", 4) == 0) setIfEmpty (info.album, value);
                        else if (std::memcmp (l + at, "IGNR", 4) == 0) setIfEmpty (info.genre, value);
                        else if (std::memcmp (l + at, "ICMT", 4) == 0) setIfEmpty (info.comment, value);
                        at += 8 + len + (len & 1);
                    }
            }
            if (next > in.getTotalLength() || ! in.setPosition (next)) break;
        }
        setIfEmpty (out.names.title, info.title); setIfEmpty (out.names.artist, info.artist); setIfEmpty (out.names.album, info.album);
        setIfEmpty (out.names.genre, info.genre); setIfEmpty (out.names.comment, info.comment);
        return out;
    }

    // A Vorbis comment block: little-endian lengths, "KEY=value" strings. Serato's
    // values are base64 of the GEOB body (see geobBodyPayload).
    inline void readVorbisComments (const uint8_t* b, size_t len, FileMarkers& out)
    {
        auto le32 = [b] (size_t p) { return (size_t) b[p] | (size_t) b[p + 1] << 8 | (size_t) b[p + 2] << 16 | (size_t) b[p + 3] << 24; };
        if (len < 8) return;
        const size_t vendor = le32 (0);
        if (vendor > len - 8) return;
        size_t at = 4 + vendor;
        const size_t count = le32 (at); at += 4;
        for (size_t i = 0; i < count && len - at >= 4; ++i)
        {
            const size_t clen = le32 (at); at += 4;
            if (clen > len - at) break;
            const auto* c = b + at;
            at += clen;
            size_t eq = 0; while (eq < clen && c[eq] != '=') ++eq;
            if (eq >= clen) continue;
            const auto key = latin1 (c, eq).toUpperCase();
            auto value = [&] { return id3Text (3, c + eq + 1, clen - eq - 1); };
            if (key == "TITLE") setIfEmpty (out.names.title, value());
            else if (key == "ARTIST") setIfEmpty (out.names.artist, value());
            else if (key == "ALBUM") setIfEmpty (out.names.album, value());
            else if (key == "GENRE") setIfEmpty (out.names.genre, value());
            else if (key == "COMMENT" || key == "DESCRIPTION") setIfEmpty (out.names.comment, value());
            else if (key == "SERATO_MARKERS_V2") { parseMarkers2 (geobBodyPayload (decodeBase64 (c + eq + 1, clen - eq - 1), "Serato Markers2"), out); out.container = "FLAC"; }
            else if (key == "SERATO_BEATGRID") { out.grid = parseBeatGrid (geobBodyPayload (decodeBase64 (c + eq + 1, clen - eq - 1), "Serato BeatGrid")); out.container = "FLAC"; }
        }
    }

    // Ogg Vorbis: the comments are the second packet, right after the first page.
    // Read from the first 64 KB; a comment block that runs past that is cut short.
    inline FileMarkers markersFromOgg (const juce::File& file)
    {
        FileMarkers out;
        juce::FileInputStream in (file);
        juce::MemoryBlock start;
        if (! in.openedOk()) return out;
        in.readIntoMemoryBlock (start, 65536);
        const auto* d = static_cast<const uint8_t*> (start.getData()); const size_t n = start.getSize();
        if (n < 4 || std::memcmp (d, "OggS", 4) != 0) return out;
        for (size_t i = 0; i + 7 < n; ++i)
            if (std::memcmp (d + i, "\x03vorbis", 7) == 0) { readVorbisComments (d + i + 7, n - i - 7, out); break; }
        return out;
    }

    // FLAC: "fLaC", then metadata blocks [last|type][u24 BE length]. Block 4 is the
    // Vorbis comment: little-endian lengths, "KEY=value" strings. Serato's values
    // are base64 of the GEOB body (see geobBodyPayload).
    inline FileMarkers markersFromFlac (const juce::File& file)
    {
        FileMarkers out;
        juce::FileInputStream in (file);
        uint8_t magic[4];
        if (! in.openedOk() || in.read (magic, 4) != 4 || std::memcmp (magic, "fLaC", 4) != 0) return out;
        for (bool last = false; ! last;)
        {
            uint8_t h[4];
            if (in.read (h, 4) != 4) break;
            last = (h[0] & 0x80) != 0;
            const size_t len = (size_t) h[1] << 16 | (size_t) h[2] << 8 | h[3];
            if ((h[0] & 0x7f) != 4) { if (! in.setPosition (in.getPosition() + (juce::int64) len)) break; continue; }
            juce::MemoryBlock block;
            if (in.readIntoMemoryBlock (block, (ssize_t) len) != len) break;
            const auto* b = static_cast<const uint8_t*> (block.getData());
            readVorbisComments (b, len, out);
            break;   // one Vorbis comment block per file
        }
        return out;
    }

    // MP4 / M4A: moov > udta > meta (4 bytes of version/flags first) > ilst > "----"
    // atoms, each holding mean ("com.serato.dj"), name ("markersv2", "beatgrid")
    // and data ([u32 type][u32 locale][value]). The value is base64 of the GEOB body.
    inline void walkMp4 (const uint8_t* d, size_t n, FileMarkers& out, int depth)
    {
        for (size_t at = 0; at + 8 <= n && depth < 8;)
        {
            size_t size = be32 (d + at), head = 8;
            if (size == 1 && at + 16 <= n) { if (be32 (d + at + 8) != 0) return; size = be32 (d + at + 12); head = 16; }
            else if (size == 0) size = n - at;
            if (size < head || size > n - at) return;
            const auto type = latin1 (d + at + 4, 4);
            const uint8_t* body = d + at + head; const size_t bodySize = size - head;
            if (type == "moov" || type == "udta" || type == "ilst") walkMp4 (body, bodySize, out, depth + 1);
            else if (type == "meta" && bodySize >= 4) walkMp4 (body + 4, bodySize - 4, out, depth + 1);
            else if (depth > 2 && bodySize >= 16 && std::memcmp (body + 4, "data", 4) == 0
                     && (d[at + 4] == 0xa9 || type == "gnre"))   // iTunes names: one "data" atom, UTF-8 after 16 bytes
            {
                const size_t inner = juce::jmin ((size_t) be32 (body), bodySize);
                if (inner >= 16)
                {
                    const auto* tag = d + at + 5;
                    const auto value = id3Text (3, body + 16, inner - 16);
                    if (std::memcmp (tag, "nam", 3) == 0) setIfEmpty (out.names.title, value);
                    else if (std::memcmp (tag, "ART", 3) == 0) setIfEmpty (out.names.artist, value);
                    else if (std::memcmp (tag, "alb", 3) == 0) setIfEmpty (out.names.album, value);
                    else if (std::memcmp (tag, "gen", 3) == 0) setIfEmpty (out.names.genre, value);
                    else if (std::memcmp (tag, "cmt", 3) == 0) setIfEmpty (out.names.comment, value);
                    else if (type == "gnre" && inner >= 18) setIfEmpty (out.names.genre, genreByNumber ((body[16] << 8 | body[17]) - 1));
                }
            }
            else if (std::memcmp (d + at + 4, "----", 4) == 0)
            {
                juce::String mean, name; juce::MemoryBlock value;
                for (size_t p = 0; p + 12 <= bodySize;)
                {
                    const size_t s = be32 (body + p);
                    if (s < 12 || s > bodySize - p) break;
                    const juce::String t ((const char*) body + p + 4, 4);
                    if (t == "mean") mean = juce::String ((const char*) body + p + 12, s - 12);
                    else if (t == "name") name = juce::String ((const char*) body + p + 12, s - 12);
                    else if (t == "data" && s >= 16) value = juce::MemoryBlock (body + p + 16, s - 16);
                    p += s;
                }
                if (mean == "com.serato.dj")
                {
                    const auto decoded = decodeBase64 (static_cast<const uint8_t*> (value.getData()), value.getSize());
                    if (name == "markersv2") { parseMarkers2 (geobBodyPayload (decoded, "Serato Markers2"), out); out.container = "MP4"; }
                    else if (name == "beatgrid") { out.grid = parseBeatGrid (geobBodyPayload (decoded, "Serato BeatGrid")); out.container = "MP4"; }
                }
            }
            at += size;
        }
    }

    inline FileMarkers markersFromMp4 (const juce::File& file)
    {
        FileMarkers out;
        juce::FileInputStream in (file);
        if (! in.openedOk()) return out;
        // Walk the top level with seeks: the audio ("mdat") can be large and come
        // before "moov". Only moov is read into memory.
        while (! in.isExhausted())
        {
            uint8_t h[8];
            if (in.read (h, 8) != 8) break;
            juce::int64 size = be32 (h), head = 8;
            if (size == 1)
            {
                uint8_t big[8];
                if (in.read (big, 8) != 8) break;
                size = (juce::int64) ((uint64_t) be32 (big) << 32 | be32 (big + 4)); head = 16;
            }
            else if (size == 0) size = in.getTotalLength() - in.getPosition() + 8;
            if (size < head || size > in.getTotalLength()) break;
            if (std::memcmp (h + 4, "moov", 4) == 0)
            {
                if (size > 64 * 1024 * 1024) break;
                juce::MemoryBlock moov;
                in.readIntoMemoryBlock (moov, (ssize_t) (size - head));
                walkMp4 (static_cast<const uint8_t*> (moov.getData()), moov.getSize(), out, 1);
                break;
            }
            if (! in.setPosition (in.getPosition() + size - head)) break;
        }
        return out;
    }

    inline FileMarkers markersFromFile (const juce::File& file)
    {
        if (! file.existsAsFile()) return {};
        if (file.hasFileExtension ("mp3")) return markersFromMp3 (file);
        if (file.hasFileExtension ("flac")) return markersFromFlac (file);
        if (file.hasFileExtension ("ogg")) return markersFromOgg (file);
        if (file.hasFileExtension ("m4a;mp4;aac;alac")) return markersFromMp4 (file);
        if (file.hasFileExtension ("aif;aiff;aifc;wav")) return markersFromChunkedFile (file);
        return {};
    }

    // Kept for callers that only want the hot cues of an MP3.
    inline std::vector<Cue> cuesFromMp3 (const juce::File& file) { return markersFromMp3 (file).cues; }
}

// Title, artist, album, genre and comment from a song's own tags. Not on the
// message thread: it reads the file.
inline Names readFileNames (const juce::File& file)
{
    auto names = serato::markersFromFile (file).names;
    cleanNames (names);
    return names;
}

inline Library readSerato (const juce::File& seratoFolder, bool readCuesFromFiles = true)
{
    Library lib; lib.source = "Serato";
    const auto root = serato::driveRoot (seratoFolder);
    std::map<juce::String, size_t> index;
    auto trackFor = [&] (const juce::String& path) -> Track&
    {
        if (auto found = index.find (path); found != index.end()) return lib.tracks[found->second];
        index[path] = lib.tracks.size(); lib.tracks.push_back ({}); lib.tracks.back().path = path; return lib.tracks.back();
    };
    bool any = false;
    juce::MemoryBlock db;
    if (seratoFolder.getChildFile ("database V2").loadFileAsData (db) && db.getSize() > 8)
    {
        any = true;
        for (const auto& f : serato::fields (static_cast<const uint8_t*> (db.getData()), db.getSize()))
            if (f.tag == "otrk")
            {
                juce::String path; float bpm = 0; juce::String key; Names names;
                for (const auto& g : serato::fields (f.data, f.size))
                {
                    if (g.tag == "pfil") path = serato::fullPath (root, serato::text (g));
                    else if (g.tag == "tbpm") bpm = serato::text (g).getFloatValue();
                    else if (g.tag == "tkey") key = serato::text (g);
                    else if (g.tag == "tsng") names.title = serato::text (g);
                    else if (g.tag == "tart") names.artist = serato::text (g);
                    else if (g.tag == "talb") names.album = serato::text (g);
                    else if (g.tag == "tgen") names.genre = serato::text (g);
                    else if (g.tag == "tcom") names.comment = serato::text (g);
                }
                if (path.isEmpty()) continue;
                auto& t = trackFor (path); t.bpm = bpm; t.names = std::move (names); parseKey (key, t.keyPitchClass, t.keyMinor);
            }
    }
    auto crates = seratoFolder.getChildFile ("Subcrates").findChildFiles (juce::File::findFiles, false, "*.crate");
    crates.sort();
    for (const auto& crate : crates)
    {
        juce::MemoryBlock data;
        if (! crate.loadFileAsData (data)) continue;
        any = true;
        Playlist p; p.name = crate.getFileNameWithoutExtension().replace ("%%", " / ");
        for (const auto& f : serato::fields (static_cast<const uint8_t*> (data.getData()), data.getSize()))
            if (f.tag == "otrk")
                for (const auto& g : serato::fields (f.data, f.size))
                    if (g.tag == "ptrk") { const auto path = serato::fullPath (root, serato::text (g)); p.paths.add (path); trackFor (path); }
        lib.playlists.push_back (std::move (p));
    }
    if (! any) { lib.problem = "no Serato library in this folder"; return lib; }
    if (readCuesFromFiles)
        for (auto& t : lib.tracks)
            if (juce::File::isAbsolutePath (t.path))
            {
                auto m = serato::markersFromFile (juce::File (t.path));
                t.cues = std::move (m.cues); t.loops = std::move (m.loops); t.grid = std::move (m.grid);
                t.tagRead = m.container;
                if (t.names.isEmpty()) t.names = std::move (m.names);
            }
    return cleaned (std::move (lib));
}

// Pick the reader from what was chosen: a .xml, a .nml, or a _Serato_ folder (or the
// folder that holds one, e.g. ~/Music).
inline Library read (const juce::File& chosen)
{
    if (chosen.isDirectory())
    {
        const auto folder = chosen.getFileName() == "_Serato_" ? chosen : chosen.getChildFile ("_Serato_");
        if (folder.isDirectory()) return readSerato (folder);
        Library lib; lib.problem = "no _Serato_ folder here"; return lib;
    }
    if (chosen.hasFileExtension ("nml")) return readTraktor (chosen);
    if (chosen.hasFileExtension ("xml")) return readRekordbox (chosen);
    Library lib; lib.problem = "choose a rekordbox .xml, a Traktor .nml or a _Serato_ folder"; return lib;
}

// ── What the app keeps from an import ───────────────────────────────────────
// Hot cue positions go to the existing cue store (RekordboxIO), which loads them
// onto a channel. Everything else an import brought is kept here, by path: the
// cue names and colours, memory cues, loops, the library's beat grid, and whether
// the user chose that import's grids over our analysis (off unless they did).
struct Stored
{
    juce::String source;
    std::vector<Cue> cues;          // hot cues, with names and colours
    std::vector<Cue> memoryCues;
    std::vector<Loop> loops;
    std::vector<GridMarker> grid;
    bool useGrid = false;
    bool isEmpty() const { return cues.empty() && memoryCues.empty() && loops.empty() && grid.empty(); }
};
using Store = std::map<juce::String, Stored>;

namespace detail
{
    inline juce::var cueVar (const Cue& c)
    {
        auto* o = new juce::DynamicObject();
        o->setProperty ("num", c.num); o->setProperty ("sec", c.seconds);
        if (c.name.isNotEmpty()) o->setProperty ("name", c.name);
        if (c.hasColour) o->setProperty ("rgb", (int) c.colour);
        return juce::var (o);
    }
    inline Cue cueFrom (const juce::var& v)
    {
        Cue c; c.num = (int) v.getProperty ("num", -1); c.seconds = (double) v.getProperty ("sec", 0.0);
        c.name = v.getProperty ("name", {}).toString();
        if (v.hasProperty ("rgb")) { c.hasColour = true; c.colour = (juce::uint32) (int) v.getProperty ("rgb", 0); }
        return c;
    }
}

inline juce::var storedToVar (const Stored& s)
{
    auto* o = new juce::DynamicObject();
    o->setProperty ("source", s.source);
    o->setProperty ("useGrid", s.useGrid);
    juce::Array<juce::var> cues, memory, loops, grid;
    for (const auto& c : s.cues) cues.add (detail::cueVar (c));
    for (const auto& c : s.memoryCues) memory.add (detail::cueVar (c));
    for (const auto& l : s.loops)
    {
        auto* lo = new juce::DynamicObject();
        lo->setProperty ("num", l.num); lo->setProperty ("start", l.start); lo->setProperty ("end", l.end);
        if (l.name.isNotEmpty()) lo->setProperty ("name", l.name);
        if (l.hasColour) lo->setProperty ("rgb", (int) l.colour);
        loops.add (juce::var (lo));
    }
    for (const auto& g : s.grid)
    {
        auto* go = new juce::DynamicObject();
        go->setProperty ("sec", g.seconds); go->setProperty ("bpm", g.bpm); go->setProperty ("beat", g.beatInBar);
        grid.add (juce::var (go));
    }
    o->setProperty ("cues", cues); o->setProperty ("memoryCues", memory);
    o->setProperty ("loops", loops); o->setProperty ("grid", grid);
    return juce::var (o);
}

inline Stored storedFromVar (const juce::var& v)
{
    Stored s;
    s.source = v.getProperty ("source", {}).toString();
    s.useGrid = (bool) v.getProperty ("useGrid", false);
    if (const auto* a = v.getProperty ("cues", {}).getArray()) for (const auto& c : *a) s.cues.push_back (detail::cueFrom (c));
    if (const auto* a = v.getProperty ("memoryCues", {}).getArray()) for (const auto& c : *a) s.memoryCues.push_back (detail::cueFrom (c));
    if (const auto* a = v.getProperty ("loops", {}).getArray())
        for (const auto& l : *a)
        {
            Loop lp; lp.num = (int) l.getProperty ("num", -1);
            lp.start = (double) l.getProperty ("start", 0.0); lp.end = (double) l.getProperty ("end", 0.0);
            lp.name = l.getProperty ("name", {}).toString();
            if (l.hasProperty ("rgb")) { lp.hasColour = true; lp.colour = (juce::uint32) (int) l.getProperty ("rgb", 0); }
            s.loops.push_back (lp);
        }
    if (const auto* a = v.getProperty ("grid", {}).getArray())
        for (const auto& g : *a)
            s.grid.push_back ({ (double) g.getProperty ("sec", 0.0), (double) g.getProperty ("bpm", 0.0), (int) g.getProperty ("beat", 1) });
    cleanPoints (s.cues, s.memoryCues, s.loops, s.grid);
    return s;
}

// dj-library-import.json, where imports were kept until 2026-12-17. The library
// database (LibraryStore) reads it once and keeps them from then on; saveStore is
// only for tests of that step.
inline void saveStore (const Store& store, const juce::File& file)
{
    auto* root = new juce::DynamicObject();
    const juce::var wrapped (root);
    for (const auto& [path, s] : store) root->setProperty (path, storedToVar (s));
    file.getParentDirectory().createDirectory();
    file.replaceWithText (juce::JSON::toString (wrapped, true));
}

inline Store loadStore (const juce::File& file)
{
    Store store;
    const auto parsed = juce::JSON::parse (file);
    if (const auto* root = parsed.getDynamicObject())
        for (const auto& prop : root->getProperties()) store[prop.name.toString()] = storedFromVar (prop.value);
    return store;
}

// Record an import. A track brought in again takes the new import's data, and its
// grid choice goes back to "ours" until the user chooses otherwise for this import.
inline void addToStore (Store& store, const Library& lib)
{
    for (const auto& t : lib.tracks)
    {
        if (t.cues.empty() && t.memoryCues.empty() && t.loops.empty() && t.grid.empty()) { store.erase (t.path); continue; }
        Stored s; s.source = lib.source; s.cues = t.cues; s.memoryCues = t.memoryCues; s.loops = t.loops; s.grid = t.grid;
        store[t.path] = std::move (s);
    }
}

// The user's per-import choice. Returns how many of the import's grids can be
// applied (constant tempo, in range); the others keep our analysis either way.
inline int setUseLibraryGrids (Store& store, const Library& lib, bool use)
{
    int usable = 0;
    for (const auto& t : lib.tracks)
        if (auto found = store.find (t.path); found != store.end() && ! found->second.grid.empty())
        {
            found->second.useGrid = use;
            usable += gridSettings (found->second.grid).valid ? 1 : 0;
        }
    return usable;
}
}
