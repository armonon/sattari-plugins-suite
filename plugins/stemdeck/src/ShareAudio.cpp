// The share page's audio file: a rendered WAV to something a browser plays and a
// person can upload. See SharePage.h.

#include <juce_audio_formats/juce_audio_formats.h>
#include "SharePage.h"

#if JUCE_MAC || JUCE_IOS
 #include <AudioToolbox/AudioToolbox.h>
#endif

namespace stemdeck::share
{
namespace
{
constexpr int kBlock = 1 << 14;

#if JUCE_MAC || JUCE_IOS
// AAC through the system's encoder. The reader hands over float blocks; ExtAudioFile
// converts and encodes. False when the system will not make the file.
bool writeAac (juce::AudioFormatReader& reader, const juce::File& out, int bitsPerSecond,
               const std::function<void (float)>& progress, const std::function<bool()>& shouldStop, PeakFolder* peaks)
{
    AudioStreamBasicDescription aac {};
    aac.mFormatID = kAudioFormatMPEG4AAC;
    aac.mSampleRate = reader.sampleRate > 48000.0 ? 48000.0 : reader.sampleRate;     // AAC-LC stops at 48 kHz
    aac.mChannelsPerFrame = 2;

    AudioStreamBasicDescription pcm {};
    pcm.mFormatID = kAudioFormatLinearPCM;
    pcm.mFormatFlags = (AudioFormatFlags) kAudioFormatFlagIsFloat | (AudioFormatFlags) kAudioFormatFlagIsPacked;      // interleaved
    pcm.mSampleRate = reader.sampleRate;
    pcm.mChannelsPerFrame = 2; pcm.mBitsPerChannel = 32;
    pcm.mBytesPerFrame = 8; pcm.mFramesPerPacket = 1; pcm.mBytesPerPacket = 8;

    const auto path = out.getFullPathName().toCFString();
    const auto url = CFURLCreateWithFileSystemPath (kCFAllocatorDefault, path, kCFURLPOSIXPathStyle, false);
    CFRelease (path);
    if (url == nullptr) return false;
    ExtAudioFileRef file = nullptr;
    const auto made = ExtAudioFileCreateWithURL (url, kAudioFileM4AType, &aac, nullptr, (UInt32) kAudioFileFlags_EraseFile, &file);
    CFRelease (url);
    if (made != noErr || file == nullptr) return false;

    bool ok = ExtAudioFileSetProperty (file, kExtAudioFileProperty_ClientDataFormat, sizeof (pcm), &pcm) == noErr;
    if (ok)
    {
        // The bit rate is the converter's to set; a rate it refuses leaves its default.
        AudioConverterRef converter = nullptr; UInt32 size = sizeof (converter);
        if (ExtAudioFileGetProperty (file, kExtAudioFileProperty_AudioConverter, &size, &converter) == noErr && converter != nullptr)
        {
            UInt32 rate = (UInt32) bitsPerSecond;
            if (AudioConverterSetProperty (converter, kAudioConverterEncodeBitRate, sizeof (rate), &rate) == noErr)
            {
                CFArrayRef none = nullptr;       // tells ExtAudioFile the converter changed
                ExtAudioFileSetProperty (file, kExtAudioFileProperty_ConverterConfig, sizeof (none), &none);
            }
        }
    }
    juce::AudioBuffer<float> block (2, kBlock);
    juce::HeapBlock<float> interleaved ((size_t) kBlock * 2);
    for (juce::int64 at = 0; ok && at < reader.lengthInSamples; at += kBlock)
    {
        if (shouldStop && shouldStop()) { ok = false; break; }
        const int n = (int) juce::jmin<juce::int64> (kBlock, reader.lengthInSamples - at);
        if (! reader.read (&block, 0, n, at, true, true)) { ok = false; break; }
        if (peaks != nullptr) peaks->add (block.getArrayOfReadPointers(), 2, n);
        const float* const l = block.getReadPointer (0); const float* const r = block.getReadPointer (1);
        for (int i = 0; i < n; ++i) { interleaved[(size_t) i * 2] = l[i]; interleaved[(size_t) i * 2 + 1] = r[i]; }
        AudioBufferList list {};
        list.mNumberBuffers = 1;
        list.mBuffers[0].mNumberChannels = 2;
        list.mBuffers[0].mDataByteSize = (UInt32) n * 8;
        list.mBuffers[0].mData = interleaved.get();
        ok = ExtAudioFileWrite (file, (UInt32) n, &list) == noErr;
        if (progress) progress ((float) ((double) (at + n) / (double) juce::jmax<juce::int64> (1, reader.lengthInSamples)));
    }
    ok = ExtAudioFileDispose (file) == noErr && ok;       // writes what the encoder still holds
    return ok;
}
#endif

bool writeFlac (juce::AudioFormatReader& reader, const juce::File& out,
                const std::function<void (float)>& progress, const std::function<bool()>& shouldStop, PeakFolder* peaks)
{
    std::unique_ptr<juce::OutputStream> stream (out.createOutputStream());
    if (stream == nullptr) return false;
    juce::FlacAudioFormat flac;
    auto writer = flac.createWriterFor (stream, juce::AudioFormatWriterOptions{}
        .withSampleRate (reader.sampleRate).withNumChannels (2).withBitsPerSample (16).withQualityOptionIndex (5));
    if (writer == nullptr) return false;
    juce::AudioBuffer<float> block (2, kBlock);
    for (juce::int64 at = 0; at < reader.lengthInSamples; at += kBlock)
    {
        if (shouldStop && shouldStop()) return false;
        const int n = (int) juce::jmin<juce::int64> (kBlock, reader.lengthInSamples - at);
        if (! reader.read (&block, 0, n, at, true, true)) return false;
        if (peaks != nullptr) peaks->add (block.getArrayOfReadPointers(), 2, n);
        if (! writer->writeFromAudioSampleBuffer (block, 0, n)) return false;
        if (progress) progress ((float) ((double) (at + n) / (double) juce::jmax<juce::int64> (1, reader.lengthInSamples)));
    }
    writer.reset();       // finishes the file
    return true;
}
}

juce::File writeShareAudio (const juce::File& wav, const juce::File& folder, const juce::String& name,
                            const std::function<void (float)>& progress, const std::function<bool()>& shouldStop, PeakFolder* peaks)
{
    juce::WavAudioFormat format;
    std::unique_ptr<juce::InputStream> in (wav.createInputStream());
    if (in == nullptr) return {};
    std::unique_ptr<juce::AudioFormatReader> reader (format.createReaderFor (in.release(), true));
    if (reader == nullptr || reader->lengthInSamples <= 0) return {};
   #if JUCE_MAC || JUCE_IOS
    {
        const auto m4a = folder.getChildFile (name + ".m4a");
        PeakFolder tried = peaks != nullptr ? *peaks : PeakFolder (1, 1);
        if (writeAac (*reader, m4a, 256000, progress, shouldStop, peaks != nullptr ? &tried : nullptr) && m4a.getSize() > 0)
        {
            if (peaks != nullptr) *peaks = tried;
            return m4a;
        }
        m4a.deleteFile();
        if (shouldStop && shouldStop()) return {};
    }
   #endif
    const auto flac = folder.getChildFile (name + ".flac");
    if (writeFlac (*reader, flac, progress, shouldStop, peaks) && flac.getSize() > 0) return flac;
    flac.deleteFile();
    return {};
}
} // namespace stemdeck::share
