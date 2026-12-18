#pragma once

// =============================================================================
//  SessionExport — write a rendered session to deliverables: a mastered WAV, a
//  DJ tracklist, and a .cue sheet (brief §6 export targets).
// -----------------------------------------------------------------------------
//  Renders via SessionRenderer, then serialises. The tracklist/cue timestamps
//  come straight from the deckLoad events converted to wall-clock via the master
//  tempo, so they re-time with the session like everything else. The app passes
//  the arrangement's own handovers instead (MixTracklist.h).
// =============================================================================

#include "MixTracklist.h"
#include "SessionRenderer.h"
#include <juce_audio_formats/juce_audio_formats.h>
#include <memory>

namespace stemdeck::session
{

class SessionExport
{
public:
    // Render the session and write it as an N-bit WAV (24 by default — effectively
    // transparent). Returns false on any failure.
    static bool renderToWav (const SessionModel& s, const SessionRenderer::AudioProvider& provider,
                             const juce::File& out, int bitDepth = 24)
    {
        const auto buf = SessionRenderer::render (s, provider);
        return writeWav (buf, s.sampleRate, out, bitDepth);
    }

    // Tempo re-export: render with explicit options (e.g. TempoMode::keyLockedStretch
    // after SessionModel::setMasterTempo) and get back what the render actually did.
    static bool renderToWav (const SessionModel& s, const SessionRenderer::AudioProvider& provider,
                             const juce::File& out, const SessionRenderer::Options& options,
                             SessionRenderer::Report& report, int bitDepth = 24)
    {
        const auto buf = SessionRenderer::render (s, provider, options, report);
        return writeWav (buf, s.sampleRate, out, bitDepth);
    }

    static bool writeWav (const juce::AudioBuffer<float>& buf, double sr, const juce::File& out, int bitDepth = 24)
    {
        out.getParentDirectory().createDirectory();
        out.deleteFile();
        juce::WavAudioFormat wav;
        std::unique_ptr<juce::FileOutputStream> os (out.createOutputStream());
        if (os == nullptr) return false;
        std::unique_ptr<juce::AudioFormatWriter> w (
            wav.createWriterFor (os.get(), sr, (unsigned) juce::jmax (1, buf.getNumChannels()),
                                 bitDepth, {}, 0));
        if (w == nullptr) return false;
        os.release();   // writer owns the stream now
        return w->writeFromAudioSampleBuffer (buf, 0, buf.getNumSamples());
    }

    // "mm:ss  Track name" per deckLoad, in mix order.
    static juce::String tracklist (const SessionModel& s) { return tracklist (loads (s)); }

    // Standard .cue sheet referencing wavName (MM:SS:FF frames).
    static juce::String cueSheet (const SessionModel& s, const juce::String& wavName) { return cueSheet (loads (s), wavName); }

    static juce::String tracklist (const std::vector<TrackEntry>& entries, const juce::StringArray& alsoHeard = {})
    {
        juce::String out;
        for (const auto& e : entries)
            out << timeText (e.seconds) << "  " << (e.artist.isEmpty() ? e.title : e.artist + " - " + e.title) << juce::newLine;
        if (! alsoHeard.isEmpty()) out << juce::newLine << "Also in the mix: " << alsoHeard.joinIntoString ("; ") << juce::newLine;
        return out;
    }

    // A player treats track 1 as starting with the file, so its index is always zero.
    // Two handovers may not share an index: a later one is moved on by a frame.
    // At most 99 tracks, the most a cue sheet can hold.
    static juce::String cueSheet (const std::vector<TrackEntry>& entries, const juce::String& wavName, const juce::String& mixTitle = {})
    {
        juce::String out;
        if (mixTitle.isNotEmpty()) out << "TITLE \"" << quoted (mixTitle) << "\"" << juce::newLine;
        out << "FILE \"" << quoted (wavName) << "\" WAVE" << juce::newLine;
        juce::int64 last = -1;
        for (int i = 0; i < juce::jmin (99, (int) entries.size()); ++i)
        {
            const auto& e = entries[(size_t) i];
            const auto frames = i == 0 ? (juce::int64) 0 : juce::jmax (last + 1, (juce::int64) std::llround (e.seconds * 75.0));
            last = frames;
            out << "  TRACK " << juce::String (i + 1).paddedLeft ('0', 2) << " AUDIO" << juce::newLine
                << "    TITLE \"" << quoted (e.title) << "\"" << juce::newLine;
            if (e.artist.isNotEmpty()) out << "    PERFORMER \"" << quoted (e.artist) << "\"" << juce::newLine;
            out << "    INDEX 01 " << two (frames / 4500) << ":" << two (frames / 75 % 60) << ":" << two (frames % 75) << juce::newLine;
        }
        return out;
    }

    static juce::String timeText (double seconds)      // 04:07, or 1:04:07 past an hour
    {
        const auto t = (juce::int64) std::llround (juce::jmax (0.0, seconds));      // as the cue sheet rounds
        return t >= 3600 ? juce::String (t / 3600) + ":" + two (t / 60 % 60) + ":" + two (t % 60) : two (t / 60) + ":" + two (t % 60);
    }

private:
    static double secondsAt (const SessionModel& s, double beat)
    {
        return s.sampleRate > 0.0 ? s.sampleTimeForBeat (beat) / s.sampleRate : 0.0;
    }
    static juce::String trackName (const SessionModel& s, const juce::String& id)
    {
        for (const auto& t : s.tracks)
            if (t.id == id)
            {
                const auto name = juce::File (t.path).getFileName();
                return name.isNotEmpty() ? name : id;
            }
        return id;
    }
    static std::vector<TrackEntry> loads (const SessionModel& s)
    {
        std::vector<TrackEntry> out;
        for (const auto& e : s.events)
            if (e.type == EventType::deckLoad)
            {
                TrackEntry t;
                t.seconds = t.heardFrom = secondsAt (s, e.atBeat);
                t.title = trackName (s, e.trackId);
                out.push_back (std::move (t));
            }
        return out;
    }
    static juce::String two (juce::int64 v) { return juce::String (v).paddedLeft ('0', 2); }
    // A cue sheet has no way to write a quote inside a quoted field.
    static juce::String quoted (const juce::String& text) { return text.replaceCharacter ('"', '\'').removeCharacters ("\r\n"); }
};

} // namespace stemdeck::session
