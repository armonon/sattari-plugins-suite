#pragma once
#include <JuceHeader.h>
#include <array>
#include <limits>
#include <vector>

namespace stemdeck::mobile
{
struct ZipSource { juce::File file; juce::String path; };

// Stored ZIP32 entries use a fixed copy buffer. JUCE's general ZIP builder
// buffers an entire entry, which is unsuitable for a long mobile recording.
inline juce::int64 streamingZipSize (const std::vector<ZipSource>& sources)
{
    if (sources.empty() || sources.size() > 65535) return -1;
    juce::int64 total = 22;
    for (const auto& source : sources)
    {
        const auto bytes = source.file.getSize();
        const auto nameBytes = source.path.getNumBytesAsUTF8();
        if (! source.file.existsAsFile() || bytes < 0 || bytes > 0xffffffffLL
            || nameBytes == 0 || nameBytes > 65535 || source.path.startsWithChar ('/')
            || source.path.containsChar ('\\') || source.path.containsChar (':')) return -1;
        for (const auto& part : juce::StringArray::fromTokens (source.path, "/", ""))
            if (part == ".." || part == ".") return -1;
        total += bytes + 30 + 16 + 46 + 2 * (juce::int64) nameBytes;
        if (total > 0xffffffffLL) return -1;
    }
    return total;
}

inline juce::Result writeStreamingZip (const std::vector<ZipSource>& sources, const juce::File& destination)
{
    const auto expected = streamingZipSize (sources);
    if (expected < 0) return juce::Result::fail ("This archive exceeds the ZIP32 format limit or contains unavailable audio.");
    if (destination.getParentDirectory().createDirectory().failed()) return juce::Result::fail ("Could not create the export folder.");
    if (destination.getParentDirectory().getBytesFreeOnVolume() < expected)
        return juce::Result::fail ("Free " + juce::File::descriptionOfSizeInBytes (expected) + " to package this export.");
    juce::TemporaryFile temporary (destination);
    auto output = temporary.getFile().createOutputStream();
    if (! output) return juce::Result::fail ("Could not create the export archive.");
    struct Entry { juce::String name; juce::uint32 size = 0, crc = 0, offset = 0; };
    std::vector<Entry> entries;
    std::array<juce::uint8, 64 * 1024> buffer;
    const auto table = [] { std::array<juce::uint32, 256> t {}; for (juce::uint32 i=0;i<256;++i) { auto c=i; for(int bit=0;bit<8;++bit)c=(c>>1)^((c&1)?0xedb88320u:0u); t[i]=c; } return t; }();
    const auto word = [&] (juce::uint16 v) { return output->writeShort ((short)v); };
    const auto dword = [&] (juce::uint32 v) { return output->writeInt ((int)v); };
    const auto name = [&] (const juce::String& text) { return output->write (text.toRawUTF8(), text.getNumBytesAsUTF8()); };
    const auto failed = [] { return juce::Result::fail ("Could not finish the export archive. Check available storage."); };
    for (const auto& source : sources)
    {
        auto input = source.file.createInputStream();
        if (! input || input->getTotalLength() > 0xffffffffLL) return failed();
        Entry entry { source.path, (juce::uint32)input->getTotalLength(), 0, (juce::uint32)output->getPosition() };
        const auto n = (juce::uint16)entry.name.getNumBytesAsUTF8();
        // UTF-8 + trailing data descriptor, stored compression, DOS epoch.
        if (!(dword(0x04034b50)&&word(20)&&word(0x808)&&word(0)&&word(0)&&word(33)
              &&dword(0)&&dword(0)&&dword(0)&&word(n)&&word(0)&&name(entry.name))) return failed();
        juce::uint32 crc = 0xffffffffu; juce::int64 copied = 0;
        while (copied < entry.size)
        {
            if (auto* job=juce::ThreadPoolJob::getCurrentThreadPoolJob();job!=nullptr&&job->shouldExit())
                return juce::Result::fail ("Export cancelled.");
            const auto count = input->read (buffer.data(), (int)juce::jmin<juce::int64> ((juce::int64)buffer.size(), entry.size-copied));
            if (count <= 0 || ! output->write (buffer.data(), (size_t)count)) return failed();
            for (int i=0;i<count;++i) crc=table[(crc^buffer[(size_t)i])&0xff]^(crc>>8);
            copied += count;
        }
        if (input->getTotalLength() != entry.size || source.file.getSize() != entry.size) return failed();
        entry.crc = crc ^ 0xffffffffu;
        if (!(dword(0x08074b50)&&dword(entry.crc)&&dword(entry.size)&&dword(entry.size))) return failed();
        entries.push_back (std::move(entry));
    }
    const auto directoryStart=(juce::uint32)output->getPosition();
    for (const auto& entry : entries)
    {
        const auto n=(juce::uint16)entry.name.getNumBytesAsUTF8();
        if (!(dword(0x02014b50)&&word(20)&&word(20)&&word(0x808)&&word(0)&&word(0)&&word(33)
              &&dword(entry.crc)&&dword(entry.size)&&dword(entry.size)&&word(n)&&word(0)&&word(0)
              &&word(0)&&word(0)&&dword(0)&&dword(entry.offset)&&name(entry.name))) return failed();
    }
    const auto directorySize=(juce::uint32)output->getPosition()-directoryStart;
    if (!(dword(0x06054b50)&&word(0)&&word(0)&&word((juce::uint16)entries.size())
          &&word((juce::uint16)entries.size())&&dword(directorySize)&&dword(directoryStart)&&word(0))) return failed();
    output->flush();
    if (output->getStatus().failed() || output->getPosition()!=expected) return failed();
    output.reset();
    if (! temporary.overwriteTargetFileWithTemporary()) return failed();
    return juce::Result::ok();
}
}
