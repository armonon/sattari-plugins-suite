#pragma once

// ─────────────────────────────────────────────────────────────────────────────
// The share page: a folder anyone can open in a browser to hear a mix.
//
//   index.html   the page (SharePageTemplate.h), with the tracks written into it
//   mix.js       what the page draws: tracks and times, the stem rows, the level
//   mix.m4a      the mix (AAC on Apple systems; mix.flac elsewhere)
//   Read me.txt  how to put it online
//
// The folder works opened from disk and from any plain web host: nothing in it
// calls out to a server. It is a rendering of the arrangement at export time, like
// every other export; the project is still the source of truth.
//
// This header is the pure part (text only), checked by tests/stemdeck_share_page.cpp.
// The job that renders and writes the folder is in ArrangementExportJobs.
// ─────────────────────────────────────────────────────────────────────────────

#include "SharePageTemplate.h"
#include <juce_core/juce_core.h>
#include <functional>
#include <vector>

namespace stemdeck::share
{
struct Track { double seconds = 0.0; juce::String title, artist; };

// One block of a row: when it is heard in the mix, its fades, and whose song it is.
struct Block { double start = 0.0, end = 0.0, fadeIn = 0.0, fadeOut = 0.0; juce::String song; };

struct Row
{
    juce::String name;                 // "Vocals", or a whole channel's name
    juce::String channel;              // "A", "B"...; empty for a row that is not a channel's stem
    int stem = -1;                     // display order 0 vocals, 1 drums, 2 bass, 3 other; -1 = a whole channel
    std::vector<Block> blocks;
};

struct Mix
{
    juce::String title;
    juce::String audio;                // file name beside the page
    double seconds = 0.0;
    double bpm = 0.0;                  // 0 = not known
    bool tempoMoved = false;
    double lufs = -300.0;              // of the audio file; under -70 = not measured
    std::vector<Track> tracks;
    juce::StringArray also;            // heard, but never leading
    std::vector<Row> rows;
    std::vector<juce::uint8> peaks;    // the mix's level across its length, 0-255
    juce::String made;                 // "24 December 2026"
};

inline juce::String escaped (const juce::String& text)
{
    return text.replace ("&", "&amp;").replace ("<", "&lt;").replace (">", "&gt;").replace ("\"", "&quot;").replace ("'", "&#39;");
}

inline juce::String clock (double seconds)      // 04:07, or 1:04:07 past an hour; as the page and the cue sheet write it
{
    const auto t = (juce::int64) std::llround (juce::jmax (0.0, seconds));
    const auto two = [] (juce::int64 v) { return juce::String (v).paddedLeft ('0', 2); };
    return t >= 3600 ? juce::String (t / 3600) + ":" + two (t / 60 % 60) + ":" + two (t % 60) : two (t / 60) + ":" + two (t % 60);
}

inline juce::String facts (const Mix& m)        // "58:12  ·  14 tracks  ·  124 BPM"
{
    const auto dot = juce::String::fromUTF8 ("  \xc2\xb7  ");
    juce::String out = clock (m.seconds);
    if (! m.tracks.empty()) out << dot << (int) m.tracks.size() << (m.tracks.size() == 1 ? " track" : " tracks");
    if (m.bpm > 0.0) out << dot << (m.tempoMoved ? "starts at " : "") << juce::String (std::round (m.bpm * 10.0) / 10.0) << " BPM";
    return out;
}

// mix.js. A script of its own, not text inside the page, so no name in it can end a
// script block; "<" is written as an escape all the same.
inline juce::String dataScript (const Mix& m)
{
    const auto time = [] (double s) { return std::round (s * 1000.0) / 1000.0; };
    juce::StringArray songs;
    juce::Array<juce::var> tracks, rows, peaks, names, also;
    for (const auto& t : m.tracks)
    {
        auto* o = new juce::DynamicObject();
        o->setProperty ("t", time (t.seconds)); o->setProperty ("title", t.title); o->setProperty ("artist", t.artist);
        tracks.add (juce::var (o));
    }
    for (const auto& r : m.rows)
    {
        auto* o = new juce::DynamicObject();
        juce::Array<juce::var> blocks;
        for (const auto& b : r.blocks)
        {
            if (! (b.end > b.start)) continue;
            int song = -1;
            if (b.song.isNotEmpty()) { song = songs.indexOf (b.song); if (song < 0) { song = songs.size(); songs.add (b.song); } }
            blocks.add (juce::Array<juce::var> { time (b.start), time (b.end), time (b.fadeIn), time (b.fadeOut), song });
        }
        if (blocks.isEmpty()) continue;
        o->setProperty ("name", r.name); o->setProperty ("channel", r.channel); o->setProperty ("stem", r.stem); o->setProperty ("blocks", blocks);
        rows.add (juce::var (o));
    }
    for (const auto p : m.peaks) peaks.add ((int) p);
    for (const auto& s : songs) names.add (s);
    for (const auto& s : m.also) also.add (s);
    auto* o = new juce::DynamicObject();
    o->setProperty ("version", 1);
    o->setProperty ("title", m.title); o->setProperty ("audio", m.audio);
    o->setProperty ("seconds", time (m.seconds)); o->setProperty ("bpm", std::round (m.bpm * 100.0) / 100.0);
    o->setProperty ("tempoMoved", m.tempoMoved);
    if (m.lufs > -70.0) o->setProperty ("lufs", std::round (m.lufs * 10.0) / 10.0);
    o->setProperty ("made", m.made);
    o->setProperty ("tracks", tracks); o->setProperty ("also", also); o->setProperty ("names", names);
    o->setProperty ("rows", rows); o->setProperty ("peaks", peaks);
    const juce::var root (o);
    return "window.SONGBOARD_MIX = " + juce::JSON::toString (root, true).replace ("<", "\\u003c") + ";\n";
}

// index.html: the template with this mix's words in it, so the tracks can be read
// with scripts off, by a search engine and in a link preview.
inline juce::String page (const Mix& m)
{
    juce::String html;
    for (const auto* piece : kPagePieces) html << juce::String::fromUTF8 (piece);
    juce::String tracks;
    for (size_t i = 0; i < m.tracks.size(); ++i)
    {
        const auto& t = m.tracks[i];
        tracks << "      <li><div class=\"static\"><span class=\"n\">" << (int) i + 1 << "</span><span class=\"t\">" << clock (t.seconds)
               << "</span><span class=\"who\"><span class=\"title\">" << escaped (t.title) << "</span>";
        if (t.artist.isNotEmpty()) tracks << " <span class=\"artist\">" << escaped (t.artist) << "</span>";
        tracks << "</span></div></li>\n";
    }
    // Placeholders first, then the words: a title that itself says {{TRACKS}} stays as typed.
    const juce::String a ("\x01" "a\x01"), b ("\x01" "b\x01"), c ("\x01" "c\x01");
    return html.replace ("{{TITLE}}", a).replace ("{{DESCRIPTION}}", b).replace ("{{TRACKS}}", c)
               .replace (a, escaped (m.title)).replace (b, escaped (facts (m))).replace (c, tracks.trimEnd());
}

inline juce::String readMe (const Mix& m)
{
    juce::String t;
    t << m.title << ": a share page from Sattari Songboard" << juce::newLine << juce::newLine
      << "Open index.html to hear the mix in a browser." << juce::newLine << juce::newLine
      << "To put it online, upload this whole folder to any web host, with the files kept together:" << juce::newLine
      << "  index.html   the page" << juce::newLine
      << "  mix.js       the tracks, times and stem rows it shows" << juce::newLine
      << "  " << m.audio.paddedRight (' ', 11) << "  the mix" << juce::newLine << juce::newLine
      << "The page needs nothing else and loads nothing from anywhere else." << juce::newLine
      << "A link can start at a moment: add #t=754 (seconds) or #t=12:34 to the address." << juce::newLine << juce::newLine
      << "Anyone with the link can listen, and can save the audio file. Share only music you may share." << juce::newLine;
    return t;
}

// The level of a mix across its length, for the page's waveform: `count` values, each
// the highest sample of its slice, 255 = full scale.
struct PeakFolder
{
    PeakFolder (juce::int64 totalSamples, int count)
        : total (juce::jmax<juce::int64> (1, totalSamples)), peaks ((size_t) juce::jmax (1, count), 0.0f) {}
    void add (const float* const* channels, int numChannels, int numSamples)
    {
        for (int i = 0; i < numSamples; ++i, ++at)
        {
            const auto slot = (size_t) juce::jmin<juce::int64> ((juce::int64) peaks.size() - 1, at * (juce::int64) peaks.size() / total);
            for (int c = 0; c < numChannels; ++c) peaks[slot] = juce::jmax (peaks[slot], std::abs (channels[c][i]));
        }
    }
    std::vector<juce::uint8> bytes() const
    {
        std::vector<juce::uint8> out;
        for (const auto p : peaks) out.push_back ((juce::uint8) juce::jlimit (0, 255, juce::roundToInt (255.0f * std::sqrt (juce::jmin (1.0f, p)))));
        return out;
    }
    static int countFor (double seconds) { return juce::jlimit (400, 2400, juce::roundToInt (seconds * 2.0)); }
private:
    juce::int64 total, at = 0;
    std::vector<float> peaks;
};

// A WAV to the audio the page plays, in ShareAudio.cpp. AAC in an .m4a (256 kbit/s)
// on Apple systems, where the system has the encoder; 16-bit FLAC elsewhere. Both play
// in current Safari, Chrome, Firefox and Edge. Returns the file written (in `folder`,
// named `name` plus its extension), or no file; `progress` is 0 to 1.
juce::File writeShareAudio (const juce::File& wav, const juce::File& folder, const juce::String& name,
                            const std::function<void (float)>& progress, const std::function<bool()>& shouldStop,
                            PeakFolder* peaks = nullptr);
} // namespace stemdeck::share
