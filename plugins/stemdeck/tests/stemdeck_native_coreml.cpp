// Opt-in integration gate for the MAIN StemProvider and its native Core ML bridge.
// Supply a real local song as argv[1] (or SATTARI_STEMDECK_COREML_TEST_SOURCE).
// Cropped music proves the product path executes; it is not a separation-quality
// benchmark or an iPhone latency certification. No audio device is opened.
#include "StemProvider.h"
#include <atomic>
#include <cmath>
#include <iostream>
#include <map>
#include <mutex>

namespace
{
std::atomic<int> failures { 0 };
std::mutex logMutex;
constexpr double clipSeconds = 20.0;
constexpr juce::int64 nativeFrames = 882000;
constexpr juce::int64 hop = 171990;

void check (bool value, const juce::String& label)
{
    const std::lock_guard<std::mutex> lock (logMutex);
    std::cout << (value ? "PASS " : "FAIL ") << label << std::endl;
    if (! value) ++failures;
}

bool waitUntil (const std::function<bool()>& predicate, int timeoutMs = 180000)
{
    const auto deadline = juce::Time::getMillisecondCounterHiRes() + timeoutMs;
    while (! predicate() && juce::Time::getMillisecondCounterHiRes() < deadline)
        juce::MessageManager::getInstance()->runDispatchLoopUntil (10);
    return predicate();
}

bool writeMusicClip (const juce::File& source, const juce::File& destination, double rate)
{
    juce::AudioFormatManager formats;
    formats.registerBasicFormats();
    std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (source));
    if (! reader || reader->sampleRate <= 0 || reader->numChannels < 1
        || reader->lengthInSamples < (juce::int64) std::ceil ((clipSeconds + 1) * reader->sampleRate)) return false;
    const auto offset = reader->lengthInSamples > (juce::int64) (52 * reader->sampleRate)
        ? (juce::int64) (30 * reader->sampleRate) : 0;
    const auto count = (int) std::ceil (clipSeconds * reader->sampleRate) + 2;
    juce::AudioBuffer<float> input (2, count);
    if (! reader->read (&input, 0, count, offset, true, true)) return false;
    if (input.getMagnitude (0, count) < 0.00001f) return false;
    juce::AudioBuffer<float> output (2, (int) std::llround (clipSeconds * rate));
    for (int channel = 0; channel < 2; ++channel)
        for (int sample = 0; sample < output.getNumSamples(); ++sample)
        {
            const double position = sample * reader->sampleRate / rate;
            const int index = (int) position;
            const float fraction = (float) (position - index);
            const float a = input.getSample (channel, index), b = input.getSample (channel, index + 1);
            output.setSample (channel, sample, a + fraction * (b - a));
        }
    std::unique_ptr<juce::OutputStream> stream = destination.createOutputStream();
    juce::WavAudioFormat wav;
    const auto options = juce::AudioFormatWriterOptions().withSampleRate (rate).withNumChannels (2).withBitsPerSample (24);
    auto writer = wav.createWriterFor (stream, options);
    return writer && writer->writeFromAudioSampleBuffer (output, 0, output.getNumSamples());
}

// Change one PCM payload byte, preserving encoded length and filesystem mtime.
// This deliberately defeats a filename/size/mtime-only cache key.
bool changePayloadPreservingMetadata (const juce::File& file, unsigned char mask = 1)
{
    const auto length = file.getSize();
    const auto modified = file.getLastModificationTime();
    if (length < 256) return false;
    int byte = 0;
    {
        auto input = file.createInputStream();
        if (! input || ! input->setPosition (length - 3)) return false;
        byte = (unsigned char) input->readByte();
    }
    {
        auto output = file.createOutputStream();
        if (! output || ! output->setPosition (length - 3) || ! output->writeByte ((char) (byte ^ mask))) return false;
        output->flush();
        if (output->getStatus().failed()) return false;
    }
    return file.setLastModificationTime (modified) && file.getSize() == length
        && file.getLastModificationTime() == modified;
}

struct Capture
{
    std::atomic<int> groups { 0 };
    std::atomic<int> completions { 0 };
    std::atomic<juce::int64> playhead { 0 };
    std::atomic<double> firstMs { -1.0 };
    double requestedMs = juce::Time::getMillisecondCounterHiRes();
    std::mutex mutex;
    std::array<std::shared_ptr<const DeckPlayer::LoadedAudio>, 4> lanes;
    std::map<juce::int64, std::shared_ptr<const ProgressiveStemBuffer::Window>> regions;
    StemProvider::Result result;
    bool valid = true;
    juce::int64 firstStart = -1;
    std::function<void()> onFirstGroup;

    void region (int lane, std::shared_ptr<const DeckPlayer::LoadedAudio> audio)
    {
        if (lane < 1 || lane > 4) { valid = false; return; }
        bool first = false;
        {
            const std::lock_guard<std::mutex> lock (mutex);
            lanes[(size_t) lane - 1] = std::move (audio);
            if (lane != 4) return;
            const auto& last = lanes[3];
            valid = valid && last && last->progressive && last->progressive->directStemPlayback
                && last->sourceSampleRate == 44100 && std::abs (last->numSourceSamples() - nativeFrames) <= 2;
            if (! last || ! last->progressive) { ++groups; return; }
            for (int stem = 0; stem < 4; ++stem)
                valid = valid && lanes[(size_t) stem] && lanes[(size_t) stem]->progressive == last->progressive
                    && lanes[(size_t) stem]->progressiveStem == stem
                    && lanes[(size_t) stem]->numSourceSamples() == last->numSourceSamples();
            for (const auto& window : last->progressive->windows)
            {
                for (const auto& stem : window->stems)
                {
                    valid = valid && stem.getNumChannels() == 2
                        && stem.getNumSamples() == window->stems[0].getNumSamples();
                    for (int channel = 0; channel < stem.getNumChannels(); ++channel)
                        for (int sample = 0; sample < stem.getNumSamples(); ++sample)
                            valid = valid && std::isfinite (stem.getSample (channel, sample));
                }
                regions[window->start] = window;
            }
            first = groups.load() == 0;
            if (first)
            {
                firstMs.store (juce::Time::getMillisecondCounterHiRes() - requestedMs);
                if (! last->progressive->windows.empty()) firstStart = last->progressive->windows.front()->start;
            }
        }
        if (first && onFirstGroup) onFirstGroup();
        ++groups; // Publish metadata and cancellation before the message thread proceeds.
    }

    void complete (StemProvider::Result value)
    {
        result = std::move (value); // Completion is dispatched on the JUCE message thread.
        ++completions;
    }
};

void request (StemProvider& provider, const juce::File& source, Capture& capture, const juce::String& consumer)
{
    capture.requestedMs = juce::Time::getMillisecondCounterHiRes();
    provider.requestStemsStreamingAsync (source, capture.playhead.load(),
        [&capture] (int lane, std::shared_ptr<const DeckPlayer::LoadedAudio> audio)
        { capture.region (lane, std::move (audio)); },
        [&capture] (StemProvider::Result result) { capture.complete (std::move (result)); },
        [&capture] { return capture.playhead.load(); }, consumer);
}

bool verifyFinalPCM (const Capture& capture)
{
    if (! capture.result.allCoreStemsReady || ! capture.valid || capture.regions.empty()) return false;
    juce::AudioFormatManager formats;
    formats.registerBasicFormats();
    for (int stem = 0; stem < 4; ++stem)
    {
        std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (capture.result.stems[(size_t) stem + 1].file));
        if (! reader || reader->sampleRate != 44100 || reader->numChannels != 2
            || std::abs (reader->lengthInSamples - nativeFrames) > 2 || ! reader->usesFloatingPointData) return false;
        juce::AudioBuffer<float> output (2, (int) reader->lengthInSamples);
        if (! reader->read (&output, 0, output.getNumSamples(), 0, true, true)) return false;
        for (int channel = 0; channel < 2; ++channel)
            for (int sample = 0; sample < output.getNumSamples(); ++sample)
                if (! std::isfinite (output.getSample (channel, sample))) return false;
        // The product intentionally bounds the live snapshot around its current
        // cue. Compare every delivered region; far-ahead cached regions need not
        // remain in that snapshot. Complete-file length/finite checks cover EOF.
        for (const auto& [start, region] : capture.regions)
        {
            const auto& expected = region->stems[(size_t) stem];
            if (start + expected.getNumSamples() > output.getNumSamples()) return false;
            for (int channel = 0; channel < 2; ++channel)
                for (int sample = 0; sample < expected.getNumSamples(); ++sample)
                    if (output.getSample (channel, (int) start + sample) != expected.getSample (channel, sample)) return false;
        }
    }
    return true;
}

bool requestCacheOnly (StemProvider& provider, const juce::File& source, StemProvider::Result& result)
{
    bool done = false;
    provider.requestCachedStemsAsync (source, [&] (StemProvider::Result value) { result = std::move (value); done = true; }, "cache-only-contract");
    const bool completed = waitUntil ([&] { return done; });
    if (! completed) provider.cancelConsumer ("cache-only-contract");
    return completed;
}
}

int main (int argc, char** argv)
{
    juce::ScopedJuceInitialiser_GUI juce;
    const juce::String sourcePath = argc > 1 ? juce::String::fromUTF8 (argv[1])
        : juce::SystemStats::getEnvironmentVariable ("SATTARI_STEMDECK_COREML_TEST_SOURCE", {});
    if (! AppleStemEngine::isCompiledIn() || sourcePath.isEmpty() || ! juce::File (sourcePath).existsAsFile())
    {
        std::cerr << "Native CoreML integration requires a CoreML-enabled build and a real music path (at least 21 seconds).\n";
        return 2;
    }
    const auto sandbox = juce::File::getSpecialLocation (juce::File::tempDirectory)
        .getChildFile ("stemdeck-native-coreml-contract-" + juce::Uuid().toString());
    if (! sandbox.createDirectory()) return 2;
    const auto source48 = sandbox.getChildFile ("music-48k.wav");
    const auto source96 = sandbox.getChildFile ("music-96k.wav");
    const auto retrySource = sandbox.getChildFile ("music-retry.wav");
    check (writeMusicClip (juce::File (sourcePath), source48, 48000)
               && writeMusicClip (juce::File (sourcePath), source96, 96000), "crop real music into exact 48/96 kHz fixtures");
    if (failures.load() != 0) { sandbox.deleteRecursively(); return 1; }

    // Captures outlive the provider: shutdown must join before callback state dies.
    Capture primary48, survivor48, priority96, retryCancelled, retry, reuse, repaired;
    {
        StemProvider provider;
        provider.setCacheRoot (sandbox.getChildFile ("Cache"));
        provider.setSeparatorCommand ("/usr/bin/false");
        check (provider.supportsProgressivePlayback(), "main provider discovers the bundled/overridden native model");
        if (! provider.supportsProgressivePlayback()) { provider.shutdown(); sandbox.deleteRecursively(); return 1; }
        priority96.playhead.store ((juce::int64) (12.1 * 96000));
        request (provider, source48, primary48, "deck-a");
        request (provider, source48, survivor48, "deck-a-shared");
        request (provider, source96, priority96, "deck-b");
        const bool receivedBoth = waitUntil ([&] { return (primary48.groups.load() > 0 && survivor48.groups.load() > 0
                                      && priority96.groups.load() > 0) || primary48.completions.load() > 0
                                      || priority96.completions.load() > 0; })
            && primary48.groups.load() > 0 && survivor48.groups.load() > 0 && priority96.groups.load() > 0;
        check (receivedBoth, "both distinct tracks receive native four-stem regions");
        if (! receivedBoth)
        {
            provider.shutdown();
            std::cerr << "Provider failure: " << primary48.result.message << " / " << priority96.result.message
                      << "\nArtifacts: " << sandbox.getFullPathName() << '\n';
            return 1;
        }
        check (primary48.completions.load() == 0 && priority96.completions.load() == 0,
               "serial worker yields between tracks before either entire song finishes");
        check (priority96.firstStart == 3 * hop, "96 kHz cue is converted to the correct 44.1 kHz priority region");
        check (provider.getStatusForSource (source96).hasPlayableRegions,
               "main provider reports all four playable while preparation continues");
        provider.cancelConsumer ("deck-a");
        priority96.playhead.store (0); // Backward seek must decode from the source spool.
        const bool bothCompleted = waitUntil ([&] { return survivor48.completions.load() == 1 && priority96.completions.load() == 1; });
        check (bothCompleted, "remaining shared consumer and other track complete after one deck cancels");
        if (! bothCompleted) { provider.shutdown(); std::cerr << "Artifacts: " << sandbox.getFullPathName() << '\n'; return 1; }
        check (primary48.completions.load() == 0, "cancelled consumer receives no stale completion");
        check (verifyFinalPCM (survivor48) && verifyFinalPCM (priority96),
               "48/96 kHz input produces exact-duration four stems; out-of-order regions equal final float WAVs bit for bit");
        std::cout << "FIRST_FOUR_STEMS_MS 48k=" << survivor48.firstMs.load()
                  << " 96k_priority=" << priority96.firstMs.load() << " (cold model/shared worker; not an iPhone claim)\n";

        const auto duplicate = sandbox.getChildFile ("same-music-different-path.wav");
        check (source96.copyFileTo (duplicate), "copy encoded source without changing content");
        request (provider, duplicate, reuse, "reuse");
        const bool reuseCompleted = waitUntil ([&] { return reuse.completions.load() == 1; });
        check (reuseCompleted, "copied track cache lookup completes");
        if (! reuseCompleted) { provider.shutdown(); return 1; }
        check (reuse.groups.load() == 0 && reuse.result.allCoreStemsReady
                   && reuse.result.cacheDirectory == priority96.result.cacheDirectory
                   && reuse.result.sourceFingerprint == priority96.result.sourceFingerprint,
               "same content at another path reuses validated cache without model region inference");

        check (source48.copyFileTo (retrySource) && changePayloadPreservingMetadata (retrySource),
               "create distinct real-music input for cancellation and retry");
        retryCancelled.onFirstGroup = [&] { provider.cancelConsumer ("cancel-all"); };
        request (provider, retrySource, retryCancelled, "cancel-all");
        const bool cancelledPublished = waitUntil ([&] { return retryCancelled.groups.load() > 0 || retryCancelled.completions.load() > 0; })
            && retryCancelled.groups.load() > 0;
        check (cancelledPublished, "cancelled track reaches real model publication");
        if (! cancelledPublished) { provider.shutdown(); return 1; }
        request (provider, retrySource, retry, "retry");
        const bool retryCompleted = waitUntil ([&] { return retry.completions.load() == 1; });
        check (retryCompleted, "same provider completes fresh retry after cancellation");
        if (! retryCompleted) { provider.shutdown(); return 1; }
        check (retryCancelled.completions.load() == 0 && verifyFinalPCM (retry),
               "cancellation cannot publish stale success or poison subsequent native jobs");
        std::cout << "WARM_FIRST_FOUR_STEMS_MS retry=" << retry.firstMs.load()
                  << " (single fresh staging job after cancellation; includes old-job cleanup)\n";

        // A different mutation from retrySource is essential: equal encoded
        // content at a new path is intentionally eligible for that finished cache.
        check (changePayloadPreservingMetadata (source48, 2), "rewrite source bytes while retaining path, size and mtime");
        StemProvider::Result changed;
        check (requestCacheOnly (provider, source48, changed) && ! changed.allCoreStemsReady
                   && changed.cacheDirectory != survivor48.result.cacheDirectory,
               "source fingerprint rejects stale cache despite unchanged filesystem metadata");

        check (changePayloadPreservingMetadata (priority96.result.stems[1].file),
               "corrupt one cached stem payload while retaining its valid WAV header and metadata");
        StemProvider::Result corrupt;
        check (requestCacheOnly (provider, source96, corrupt) && ! corrupt.allCoreStemsReady,
               "four-file integrity validation rejects an altered cache without trusting WAV length");
        request (provider, source96, repaired, "repair");
        const bool repairCompleted = waitUntil ([&] { return repaired.completions.load() == 1; });
        check (repairCompleted, "invalid cache regenerates through the real native provider");
        if (! repairCompleted) { provider.shutdown(); return 1; }
        check (repaired.groups.load() > 0 && verifyFinalPCM (repaired), "regenerated four-stem cache contains complete matching PCM");
        provider.shutdown();
    }
    const bool keep = juce::SystemStats::getEnvironmentVariable ("SATTARI_STEMDECK_KEEP_COREML_TEST", {}) == "1";
    if (keep) std::cout << "Retained test artifacts: " << sandbox.getFullPathName() << '\n';
    else check (sandbox.deleteRecursively(), "remove only this test's owned temporary files");
    std::cout << "NATIVE_COREML_PROVIDER_" << (failures.load() == 0 ? "PASS" : "FAIL") << '\n';
    return failures.load() == 0 ? 0 : 1;
}
