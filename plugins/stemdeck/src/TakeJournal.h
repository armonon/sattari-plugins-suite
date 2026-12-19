#pragma once

// ─────────────────────────────────────────────────────────────────────────────
// TakeJournal — what a take leaves on disk while it runs, so a crash (kill -9, a
// power cut, a hung plug-in) does not lose it (2026-12-17).
//
// A take's audio files are already safe: every recorder rewrites its WAV header once
// a second (MasterRecorder), so a killed take's files read back to within a second of
// the end, and repairWav() takes them to the last whole frame on disk. What used to
// be lost was everything else: the performance log that builds the arrangement and
// the intent stream lived in memory until Stop.
//
// Beside the take, while it runs:
//   <take>-journal.json          paths, channels, sample rate; rewritten each second
//                                with how far the take had got (atomic rename)
//   <take>-journal.sdev          an intent stream whose count is 0: header, then each
//                                event appended once its stamp is final
//   <take>-journal-events.jsonl  the performance log, one event per line, appended
// A clean Stop deletes all three. recover() turns them into the files a Stop writes:
// <take>-intent.sdev and <take>-arrangement.json (via the same PerformanceRecorder
// code), with "recoveredFromCrash" set, then deletes the journal.
//
// Limits: moves made in the last second or so before the crash are lost (the journal
// is written once a second), and so is the audio after the last header checkpoint
// that the file system did not keep. The stem prints, the take's MIDI notes, the
// musical-scene records and the send-return extras a Stop adds are not rebuilt.
// ─────────────────────────────────────────────────────────────────────────────

#include <JuceHeader.h>
#include <array>
#include <vector>
#include "EventStream.h"
#include "PerformanceRecorder.h"

namespace stemdeck::takejournal
{
inline juce::File infoFile (const juce::File& take)   { return take.getSiblingFile (take.getFileNameWithoutExtension() + "-journal.json"); }
inline juce::File streamFile (const juce::File& take) { return take.getSiblingFile (take.getFileNameWithoutExtension() + "-journal.sdev"); }
inline juce::File eventsFile (const juce::File& take) { return take.getSiblingFile (take.getFileNameWithoutExtension() + "-journal-events.jsonl"); }
inline juce::File intentFile (const juce::File& take) { return take.getSiblingFile (take.getFileNameWithoutExtension() + "-intent.sdev"); }

constexpr int kChannels = PerformanceRecorder::numDecks;

struct Info
{
    juce::File master, mic, sendReturn;
    std::array<juce::File, kChannels> source, printed;
    std::array<juce::String, kChannels> names, types;
    std::array<juce::int64, kChannels> ids {};
    double sampleRate = 48000.0;
    int blockSize = 512;
    stemdeck::events::Header streamHeader;
    juce::int64 startedUtc = 0;
    // Updated each second: samples the take had run, and how far its stream is known
    // to be complete (every move stamped before this is in the journal).
    juce::int64 capturedSamples = 0, coveredSamples = 0;
};

inline juce::var toVar (const Info& info)
{
    auto o = std::make_unique<juce::DynamicObject>();
    o->setProperty ("version", 1);
    o->setProperty ("master", info.master.getFullPathName());
    o->setProperty ("mic", info.mic.getFullPathName());
    o->setProperty ("sendReturn", info.sendReturn.getFullPathName());
    juce::Array<juce::var> channels;
    for (int i = 0; i < kChannels; ++i)
    {
        auto c = std::make_unique<juce::DynamicObject>();
        c->setProperty ("source", info.source[(size_t) i].getFullPathName());
        c->setProperty ("printed", info.printed[(size_t) i].getFullPathName());
        c->setProperty ("name", info.names[(size_t) i]);
        c->setProperty ("type", info.types[(size_t) i]);
        c->setProperty ("id", info.ids[(size_t) i]);
        channels.add (juce::var (c.release()));
    }
    o->setProperty ("channels", channels);
    o->setProperty ("sampleRate", info.sampleRate);
    o->setProperty ("blockSize", info.blockSize);
    o->setProperty ("streamFlags", (int) info.streamHeader.reserved);
    o->setProperty ("streamCreatedUtc", info.streamHeader.createdUtc);
    o->setProperty ("startedUtc", info.startedUtc);
    o->setProperty ("capturedSamples", info.capturedSamples);
    o->setProperty ("coveredSamples", info.coveredSamples);
    return juce::var (o.release());
}

inline bool fromVar (const juce::var& v, Info& info)
{
    if (! v.isObject() || (int) v.getProperty ("version", 0) != 1) return false;
    auto file = [] (const juce::var& p) { return p.toString().isNotEmpty() ? juce::File (p.toString()) : juce::File(); };
    info.master = file (v.getProperty ("master", {}));
    info.mic = file (v.getProperty ("mic", {}));
    info.sendReturn = file (v.getProperty ("sendReturn", {}));
    if (const auto* channels = v.getProperty ("channels", {}).getArray())
        for (int i = 0; i < juce::jmin (kChannels, channels->size()); ++i)
        {
            const auto& c = channels->getReference (i);
            info.source[(size_t) i] = file (c.getProperty ("source", {}));
            info.printed[(size_t) i] = file (c.getProperty ("printed", {}));
            info.names[(size_t) i] = c.getProperty ("name", {}).toString();
            info.types[(size_t) i] = c.getProperty ("type", {}).toString();
            info.ids[(size_t) i] = (juce::int64) c.getProperty ("id", -1);
        }
    info.sampleRate = (double) v.getProperty ("sampleRate", 48000.0);
    info.blockSize = (int) v.getProperty ("blockSize", 512);
    info.streamHeader.sampleRate = info.sampleRate;
    info.streamHeader.blockSize = (std::uint32_t) juce::jmax (1, info.blockSize);
    info.streamHeader.reserved = (std::uint16_t) (int) v.getProperty ("streamFlags", 0);
    info.streamHeader.createdUtc = (juce::int64) v.getProperty ("streamCreatedUtc", 0);
    info.startedUtc = (juce::int64) v.getProperty ("startedUtc", 0);
    info.capturedSamples = (juce::int64) v.getProperty ("capturedSamples", 0);
    info.coveredSamples = (juce::int64) v.getProperty ("coveredSamples", 0);
    return info.master.getFullPathName().isNotEmpty();
}

// Written to a temporary file and renamed over the old one, so a crash mid-write
// leaves the previous version, never half a file.
inline bool writeInfo (const juce::File& take, const Info& info)
{
    const auto target = infoFile (take);
    const auto temp = target.getSiblingFile (target.getFileName() + ".tmp");
    if (! temp.replaceWithText (juce::JSON::toString (toVar (info), true), false, false, "\n")) return false;
    return temp.moveFileTo (target);
}

inline bool readInfo (const juce::File& journal, Info& info)
{
    return fromVar (juce::JSON::parse (journal), info);
}

// Starts the stream journal: the header, count 0.
inline bool beginStream (const juce::File& take, const stemdeck::events::Header& header)
{
    const auto f = streamFile (take);
    f.deleteFile();
    juce::FileOutputStream os (f);
    if (! os.openedOk()) return false;
    stemdeck::events::Writer::writeHeader (os, header, 0);
    os.flush();
    return ! os.getStatus().failed();
}

inline bool appendStream (const juce::File& take, const std::vector<stemdeck::events::Event>& events)
{
    if (events.empty()) return true;
    juce::FileOutputStream os (streamFile (take));   // opens at the end
    if (! os.openedOk()) return false;
    for (const auto& e : events) stemdeck::events::Writer::appendEvent (os, e);
    os.flush();
    return ! os.getStatus().failed();
}

inline juce::var toVar (const PerformanceEvent& e)
{
    auto o = std::make_unique<juce::DynamicObject>();
    o->setProperty ("s", e.sample);
    o->setProperty ("t", e.type);
    if (e.deck.isNotEmpty()) o->setProperty ("d", e.deck);
    if (e.parameter.isNotEmpty()) o->setProperty ("p", e.parameter);
    if (e.value.isNotEmpty()) o->setProperty ("v", e.value);
    if (e.path.isNotEmpty()) o->setProperty ("f", e.path);
    if (e.details.isNotEmpty()) o->setProperty ("x", e.details);
    return juce::var (o.release());
}

inline bool appendEvents (const juce::File& take, const std::vector<PerformanceEvent>& events)
{
    if (events.empty()) return true;
    juce::String text;
    for (const auto& e : events) text << juce::JSON::toString (toVar (e), true) << "\n";
    juce::FileOutputStream os (eventsFile (take));
    if (! os.openedOk()) return false;
    os.writeText (text, false, false, "\n");
    os.flush();
    return ! os.getStatus().failed();
}

inline void remove (const juce::File& take)
{
    infoFile (take).deleteFile();
    infoFile (take).getSiblingFile (infoFile (take).getFileName() + ".tmp").deleteFile();
    streamFile (take).deleteFile();
    eventsFile (take).deleteFile();
}

// ── Recovery ─────────────────────────────────────────────────────────────────

// A WAV whose header was last written before the process died: set the RIFF and data
// sizes from what is really on disk, cut to whole frames. Returns the frames it holds
// afterwards, or -1 when it is not a plain RIFF/WAVE file this can read.
inline juce::int64 repairWav (const juce::File& f)
{
    if (! f.existsAsFile()) return -1;
    juce::int64 dataStart = -1, dataSizeAt = -1;
    int blockAlign = 0;
    const auto length = f.getSize();
    {
        juce::FileInputStream in (f);
        if (! in.openedOk() || length < 44) return -1;
        char id[4];
        in.read (id, 4);
        if (std::memcmp (id, "RIFF", 4) != 0) return -1;
        in.readInt();
        in.read (id, 4);
        if (std::memcmp (id, "WAVE", 4) != 0) return -1;
        while (! in.isExhausted() && in.getPosition() + 8 <= length)
        {
            in.read (id, 4);
            const auto size = (juce::int64) (juce::uint32) in.readInt();
            const auto bodyAt = in.getPosition();
            if (std::memcmp (id, "fmt ", 4) == 0 && size >= 16)
            {
                in.readShort(); in.readShort(); in.readInt(); in.readInt();
                blockAlign = (int) (juce::uint16) in.readShort();
            }
            if (std::memcmp (id, "data", 4) == 0) { dataStart = bodyAt; dataSizeAt = bodyAt - 4; break; }
            in.setPosition (bodyAt + size + (size & 1));
        }
    }
    if (dataStart < 0 || blockAlign <= 0) return -1;
    const auto frames = (length - dataStart) / blockAlign;
    const auto dataBytes = frames * blockAlign;
    if (dataStart + dataBytes > (juce::int64) 0xffffffffLL) return -1;   // RF64 territory: leave it
    {
        juce::FileOutputStream out (f);
        if (! out.openedOk()) return -1;
        out.setPosition (4);
        out.writeInt ((int) (juce::uint32) (dataStart + dataBytes - 8));
        out.setPosition (dataSizeAt);
        out.writeInt ((int) (juce::uint32) dataBytes);
        if (dataStart + dataBytes < length) { out.setPosition (dataStart + dataBytes); out.truncate(); }
        out.flush();
    }
    return frames;
}

struct Result
{
    bool ok = false;
    juce::String message;
    juce::File master, arrangement, stream;
    juce::int64 samples = 0;          // the recovered take's length
    juce::int64 coveredSamples = 0;   // moves before this are all in the stream
    int streamEvents = 0, performanceEvents = 0, filesRepaired = 0;
};

// Every interrupted take whose journal is in `folder` (not recursive).
inline juce::Array<juce::File> findJournals (const juce::File& folder)
{
    return folder.findChildFiles (juce::File::findFiles, false, "*-journal.json");
}

inline Result recover (const juce::File& journal)
{
    Result r;
    Info info;
    if (! readInfo (journal, info)) { r.message = "the journal cannot be read"; return r; }
    r.master = info.master;
    const auto take = info.master;

    // 1. The audio files, to the last whole frame on disk.
    r.samples = repairWav (info.master);
    if (r.samples < 0) { r.message = "the take's master file is missing or unreadable"; return r; }
    ++r.filesRepaired;
    auto repaired = [&r] (const juce::File& f) { if (f.existsAsFile() && repairWav (f) >= 0) ++r.filesRepaired; };
    repaired (info.mic);
    repaired (info.sendReturn);
    for (int i = 0; i < kChannels; ++i)
    {
        repaired (info.source[(size_t) i]);
        if (info.printed[(size_t) i] != info.source[(size_t) i]) repaired (info.printed[(size_t) i]);
    }

    // 2. The intent stream: patch the count to the whole records on disk.
    std::vector<stemdeck::events::Event> stream;
    {
        const auto journalStream = streamFile (take);
        juce::MemoryBlock bytes;
        if (journalStream.loadFileAsData (bytes) && (int) bytes.getSize() >= stemdeck::events::Writer::kHeaderBytes)
        {
            const auto records = ((int) bytes.getSize() - stemdeck::events::Writer::kHeaderBytes) / stemdeck::events::Writer::kRecordBytes;
            bytes.setSize ((size_t) (stemdeck::events::Writer::kHeaderBytes + records * stemdeck::events::Writer::kRecordBytes));
            // Written in place: a MemoryOutputStream over the block would trim it to the
            // 32 bytes it wrote and drop every record.
            auto* count = static_cast<juce::uint8*> (bytes.getData()) + stemdeck::events::Writer::kEventCountOffset;
            for (int k = 0; k < 4; ++k) count[k] = (juce::uint8) (((juce::uint32) records >> (8 * k)) & 0xffu);
            const auto patched = journalStream.getSiblingFile (journalStream.getFileName() + ".read");
            patched.replaceWithData (bytes.getData(), bytes.getSize());
            stemdeck::events::Header header;
            if (stemdeck::events::Reader::read (patched, header, stream) != stemdeck::events::LoadResult::ok) stream.clear();
            patched.deleteFile();
        }
        std::stable_sort (stream.begin(), stream.end());
        r.stream = intentFile (take);
        r.streamEvents = (int) stream.size();
        r.coveredSamples = juce::jmin (info.coveredSamples, r.samples);
        if (! stemdeck::events::Writer::write (r.stream, info.streamHeader, stream))
        {
            r.message = "the intent stream could not be written";
            return r;
        }
    }

    // 3. The arrangement, through the code a Stop uses.
    PerformanceRecorder recorder;
    recorder.begin (take, info.sampleRate);
    juce::StringArray lines;
    lines.addLines (eventsFile (take).loadFileAsString());
    for (const auto& line : lines)
    {
        if (line.trim().isEmpty()) continue;
        const auto v = juce::JSON::parse (line);
        if (! v.isObject()) continue;   // a line cut off by the crash
        const auto type = v.getProperty ("t", {}).toString();
        if (type == "record_start") continue;   // begin() logged it again
        recorder.logEvent ((int64_t) (juce::int64) v.getProperty ("s", 0), type, v.getProperty ("d", {}).toString(),
                           v.getProperty ("p", {}).toString(), v.getProperty ("v", {}).toString(),
                           v.getProperty ("f", {}).toString(), v.getProperty ("x", {}).toString());
        ++r.performanceEvents;
    }
    std::array<juce::File, kChannels> sources, prints;
    for (int i = 0; i < kChannels; ++i)
    {
        const bool any = info.printed[(size_t) i].existsAsFile();
        prints[(size_t) i] = any ? info.printed[(size_t) i] : juce::File();
        sources[(size_t) i] = info.source[(size_t) i].existsAsFile() ? info.source[(size_t) i] : prints[(size_t) i];
    }
    r.arrangement = recorder.finishAndWrite (r.samples, info.master, info.mic, sources, prints, info.names, info.types, info.ids);
    auto arrangement = juce::JSON::parse (r.arrangement);
    if (auto* object = arrangement.getDynamicObject())
    {
        object->setProperty ("recoveredFromCrash", true);
        object->setProperty ("recoveredSeconds", (double) r.samples / info.sampleRate);
        object->setProperty ("recoveredStreamCompleteSeconds", (double) r.coveredSamples / info.sampleRate);
        object->setProperty ("intentStream", r.stream.getFullPathName());
        r.arrangement.replaceWithText (juce::JSON::toString (arrangement, false), false, false, "\n");
    }
    else
    {
        r.message = "the arrangement could not be written";
        return r;
    }

    remove (take);
    r.ok = true;
    r.message = "Recovered " + juce::String ((double) r.samples / info.sampleRate, 1) + " s of the interrupted take: "
              + juce::String (r.filesRepaired) + " audio files, " + juce::String (r.streamEvents) + " captured moves";
    return r;
}
} // namespace stemdeck::takejournal
