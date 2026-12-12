#include "StemProvider.h"
#include <thread>
#include <atomic>
#include <limits>
#include <algorithm>
#include <cmath>
#include <cstring>
#if JUCE_MAC || JUCE_IOS
 #include <CommonCrypto/CommonDigest.h>
#endif

namespace
{
inline juce::String u8 (const char* s) { return juce::String (juce::CharPointer_UTF8 (s)); }

juce::var objectWith (std::initializer_list<std::pair<juce::Identifier, juce::var>> properties)
{
    auto* object = new juce::DynamicObject();
    for (const auto& [key, value] : properties)
        object->setProperty (key, value);
    return juce::var (object);
}

// Full-content hashing is deliberately confined to the serial worker. UI status
// lookups use a cheap request key and never scan a song or model directory.
class ContentDigest
{
public:
    ContentDigest()
    {
#if JUCE_MAC || JUCE_IOS
        CC_SHA256_Init (&context);
#endif
    }
    void append (const void* data, size_t bytes)
    {
#if JUCE_MAC || JUCE_IOS
        CC_SHA256_Update (&context, data, (CC_LONG) bytes);
#else
        const auto* p = static_cast<const uint8_t*> (data);
        for (size_t i = 0; i < bytes; ++i) { fallback ^= p[i]; fallback *= 1099511628211ULL; }
#endif
    }
    juce::String finish()
    {
#if JUCE_MAC || JUCE_IOS
        unsigned char bytes[CC_SHA256_DIGEST_LENGTH];
        CC_SHA256_Final (bytes, &context);
        return juce::String::toHexString (bytes, sizeof (bytes), 0);
#else
        return juce::String::toHexString ((juce::int64) fallback).paddedLeft ('0', 16);
#endif
    }
private:
#if JUCE_MAC || JUCE_IOS
    CC_SHA256_CTX context {};
#else
    uint64_t fallback = 1469598103934665603ULL;
#endif
};

bool appendFile (ContentDigest& digest, const juce::File& file, const std::function<bool()>& cancelled)
{
    juce::FileInputStream input (file);
    if (input.failedToOpen()) return false;
    std::array<char, 65536> block;
    juce::int64 read = 0;
    while (! input.isExhausted())
    {
        if (cancelled && cancelled()) return false;
        const auto count = input.read (block.data(), (int) block.size());
        if (count <= 0) break;
        digest.append (block.data(), (size_t) count);
        read += count;
    }
    return read == file.getSize();
}

juce::String contentHash (const juce::File& file, const std::function<bool()>& cancelled = {})
{
    ContentDigest digest;
    return appendFile (digest, file, cancelled) ? digest.finish() : juce::String {};
}

juce::String modelContentHash (const juce::File& directory)
{
    juce::Array<juce::File> found;
    directory.findChildFiles (found, juce::File::findFiles, true);
    std::vector<juce::File> files (found.begin(), found.end());
    std::sort (files.begin(), files.end(), [] (const auto& a, const auto& b) { return a.getFullPathName() < b.getFullPathName(); });
    if (files.empty()) return {};
    ContentDigest digest;
    for (const auto& file : files)
    {
        const auto name = file.getRelativePathFrom (directory).toUTF8();
        const auto size = file.getSize();
        const auto nameBytes = (uint64_t) std::strlen (name.getAddress());
        digest.append (&nameBytes, sizeof (nameBytes));
        digest.append (name.getAddress(), (size_t) nameBytes);
        digest.append (&size, sizeof (size));
        if (! appendFile (digest, file, {})) return {};
    }
    return digest.finish();
}

bool validateNativeFiles (const juce::File& source, const juce::File& folder, juce::String& message)
{
    juce::AudioFormatManager formats;
    formats.registerBasicFormats();
    std::unique_ptr<juce::AudioFormatReader> original (formats.createReaderFor (source));
    if (! original || original->sampleRate <= 0 || original->lengthInSamples <= 0)
    { message = "Cannot validate the source duration."; return false; }
    const double duration = original->lengthInSamples / original->sampleRate;
    const auto format = original->getFormatName().toUpperCase();
    const bool exactPCM = format.contains ("WAV") || format.contains ("AIFF") || format.contains ("FLAC");
    // Uncompressed/lossless clocks must agree to rounding precision. Compressed
    // decoders can expose slightly different encoder-delay/padding metadata.
    const auto durationTolerance = exactPCM ? 2.0 / 44100.0 : 0.05;
    juce::int64 length = 0;
    for (const auto* name : { "drums.wav", "bass.wav", "music.wav", "vocals.wav" })
    {
        const auto file = folder.getChildFile (name);
        std::unique_ptr<juce::AudioFormatReader> stem (formats.createReaderFor (file));
        if (! stem || stem->sampleRate != 44100.0 || stem->numChannels != 2
            || stem->bitsPerSample != 32 || ! stem->usesFloatingPointData || stem->lengthInSamples <= 0
            || std::abs (stem->lengthInSamples / stem->sampleRate - duration) > durationTolerance
            || (length != 0 && stem->lengthInSamples != length)
            || file.getSize() < stem->lengthInSamples * 8)
        { message = "Native stem cache invalid: incomplete or mismatched four-stem audio."; return false; }
        length = stem->lengthInSamples;
    }
    return true;
}
}

class StemProvider::StemJob final : public juce::ThreadPoolJob
{
public:
    StemJob (StemProvider& owner, juce::File source,
             std::shared_ptr<JobControl> token,
             juce::int64 playhead = 0, ProgressiveStemCallback progressive = {},
             std::function<int64_t()> position = {}, bool onlyCached = false)
        : ThreadPoolJob ("StemDeck progressive stem cache"), provider (owner), sourceFile (std::move (source)), control (std::move (token)),
          playheadSample (playhead), onProgressiveStem (std::move (progressive)), currentPlayhead (std::move (position)),
          cacheOnly (onlyCached) {}

    ~StemJob() override
    {
        nativeJob.reset();
        // These are provider-owned temporary files. Published audio is copied
        // into immutable PCM windows, so no renderer retains their file paths.
        if (stagingDirectory.isDirectory()) stagingDirectory.deleteRecursively();
    }

    JobStatus runJob() override
    {
        if (cancelled())
            return jobHasFinished;

        if (provider.supportsProgressivePlayback())
            return runNativeStep();

        auto result = provider.inspectCache (sourceFile);
        if (cacheOnly)
        {
            provider.completeRequest (std::move (result), control);
            return jobHasFinished;
        }
        provider.updateStatus (sourceFile, StemProvider::statusFromResult (result, false, true, provider.backendConfigured(), "Preparing AI stems in background; original mix remains playable."));
        if (! result.allCoreStemsReady)
        {
            juce::String message;
            // Prefer in-process on-device neural (ONNX/CoreML) when a model is loaded
            // — faster, no subprocess; else fall back to the demucs CLI. When a
            // progressive callback is set, stream playhead-first so stems near the
            // playhead publish within a segment or two instead of at the very end.
            bool done = false;
            if (provider.neuralAvailable())
                done = onProgressiveStem
                     ? provider.runNeuralSeparationStreaming (sourceFile, result.cacheDirectory, playheadSample,
                                                              onProgressiveStem, message,
                                                              [this] { return cancelled(); }, currentPlayhead)
                     : provider.runNeuralSeparation (sourceFile, result.cacheDirectory, message,
                                                     [this] { return cancelled(); });
            if (! done && ! cancelled())
            {
#if JUCE_IOS
                if (message.isEmpty())
                    message = "On-device stem model unavailable. Original audio and imported or cached stems remain playable.";
#else
                juce::String cliMsg;
                if (StemProvider::runSeparatorCommand (provider.getSeparatorCommand(), sourceFile,
                                                       result.cacheDirectory, cliMsg,
                                                       [this] { return cancelled(); }))
                    done = true;
                message = message.isNotEmpty() ? message + u8 (" \xe2\x80\xa2 ") + cliMsg : cliMsg;
#endif
            }

            // A cancelled job publishes nothing: its cache is half-written and the
            // owning processor is being destroyed, so the completion callback must
            // not fire against it.
            if (cancelled())
                return jobHasFinished;

            if (done)
                result = provider.inspectCache (sourceFile);

            if (message.isNotEmpty())
                result.message = message + u8 (" \xe2\x80\xa2 ") + result.message;
        }
        provider.writeManifest (result);
        provider.completeRequest (std::move (result), control);
        return jobHasFinished;
    }

private:
    bool cancelled() const { return shouldExit() || control->cancelled.load() || ! provider.isCurrentJob (sourceFile, control); }

    JobStatus runNativeStep()
    {
        juce::String message;
        if (! nativeJob)
        {
            if (! (cacheOnly ? provider.resolveAppleModelIdentity (message) : provider.prepareAppleModel (message))
                || ! provider.resolveNativeCache (sourceFile, message, [this] { return cancelled(); }))
                return failNative (message);
            auto result = provider.inspectCache (sourceFile);
            if (result.allCoreStemsReady
                && provider.validateNativeCacheContent (result, message, [this] { return cancelled(); }))
            {
                result.message = "Reused validated native four-stem cache.";
                provider.completeRequest (std::move (result), control);
                return jobHasFinished;
            }
            if (cacheOnly)
            {
                result.message = message.isNotEmpty() ? message : "No complete native stem cache is available; choose Prepare to create it.";
                provider.completeRequest (std::move (result), control);
                return jobHasFinished;
            }
            juce::AudioFormatManager formats;
            formats.registerBasicFormats();
            std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (sourceFile));
            if (! reader || reader->sampleRate <= 0 || reader->lengthInSamples <= 0)
                return failNative ("Cannot decode the source track.");
            sourceSampleRate = reader->sampleRate;
            stagingDirectory = provider.getCacheRoot().getChildFile ("native-staging-" + juce::Uuid().toString());
            nativeJob = provider.appleEngine.beginJob (sourceFile, stagingDirectory, message, [this] { return cancelled(); });
            if (! nativeJob) return failNative (message);
            provider.updateStatus (sourceFile, StemProvider::statusFromResult (result, false, true, true,
                "Preparing four stems near the playhead; other tracks receive a turn between regions."));
        }
        const auto positions = provider.currentPlayheads (sourceFile, playheadSample);
        const auto selected = positions[nextConsumer++ % positions.size()];
        auto priority = (int64_t) std::llround ((double) selected * 44100.0 / sourceSampleRate);
        if (prepared)
        {
            // A cold seek at a region boundary also needs the sinc reader's
            // preceding/following samples. Request missing neighbors explicitly.
            const auto first = juce::jmax<int64_t> (0, priority - (stemdeck::SincKernelTable::halfWidth - 1));
            const auto last = juce::jmin<int64_t> (totalNativeFrames - 1, priority + stemdeck::SincKernelTable::halfWidth);
            if (prepared->find ((double) first) == nullptr) priority = first;
            else if (prepared->find ((double) last) == nullptr) priority = last;
            else
            {
                // Refill already-computed disk regions before the deck reaches
                // them. Otherwise a fast background job can outrun our bounded
                // RAM and force a needless stall at the next retained boundary.
                const auto ahead = juce::jmin<int64_t> (totalNativeFrames - 1, priority + 6 * 44100);
                auto cursor = priority;
                while (cursor <= ahead)
                {
                    const auto* covered = prepared->find ((double) cursor);
                    if (covered == nullptr) { priority = cursor; break; }
                    cursor = covered->start + covered->stems[0].getNumSamples();
                }
            }
        }
        const auto state = nativeJob->step (priority,
            [this] (const AppleStemEngine::Region& region) { return publishNative (region); },
            [this] (float progress)
            {
                if (cancelled()) return;
                const juce::ScopedLock lock (provider.statusLock);
                provider.statusByHash[hashForFile (sourceFile)].progress = progress;
            }, message);
        if (cancelled()) return jobHasFinished;
        if (state == AppleStemEngine::StepResult::cancelled)
            return failNative (nativePublicationFailure.isNotEmpty() ? nativePublicationFailure
                : "Native preparation was interrupted; retry is available.");
        if (state == AppleStemEngine::StepResult::failed) return failNative (message);
        if (state != AppleStemEngine::StepResult::complete)
            return jobNeedsRunningAgain; // JUCE rotates this job to the end of the serial queue.

        nativeJob.reset();
        if (! provider.commitNativeCache (sourceFile, stagingDirectory, message)) return failNative (message);
        auto result = provider.inspectCache (sourceFile);
        result.message = result.allCoreStemsReady ? "Native four-stem preparation complete; cached for reuse." : message;
        provider.completeRequest (std::move (result), control);
        return jobHasFinished;
    }

    JobStatus failNative (const juce::String& message)
    {
        if (! cancelled())
        {
            auto result = provider.inspectCache (sourceFile);
            result.message = message.isNotEmpty() ? message : "Native stem preparation failed; retry is available.";
            provider.completeRequest (std::move (result), control);
        }
        return jobHasFinished;
    }

    bool publishNative (const AppleStemEngine::Region& region)
    {
        if (cancelled()) return false;
        auto invalid = [this]
        { nativePublicationFailure = "The separator returned invalid or unreadable region audio; retry is available."; return false; };
        if (region.sampleRate != 44100.0 || region.frameCount <= 0
            || region.frameCount > 343980 || region.startFrame < 0
            || region.totalFrames < region.frameCount || region.startFrame > region.totalFrames - region.frameCount)
            return invalid();
        if (prepared && region.totalFrames == totalNativeFrames)
            if (const auto* existing = prepared->find ((double) region.startFrame))
                if (existing->start == region.startFrame && existing->stems[0].getNumSamples() == region.frameCount)
                    return true; // Immutable region already resident; no duplicate PCM copy/publication.
        juce::AudioFormatManager formats;
        formats.registerBasicFormats();
        auto window = std::make_shared<ProgressiveStemBuffer::Window>();
        window->start = region.startFrame;
        window->publishedMs = juce::Time::getMillisecondCounterHiRes();
        for (int stem = 0; stem < 4; ++stem)
        {
            std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (region.files[(size_t) stem]));
            if (! reader || reader->sampleRate != 44100.0 || reader->numChannels != 2
                || reader->bitsPerSample != 32 || ! reader->usesFloatingPointData
                || reader->lengthInSamples != region.frameCount) return invalid();
            auto& audio = window->stems[(size_t) stem];
            audio.setSize (2, region.frameCount);
            if (! reader->read (&audio, 0, region.frameCount, 0, true, true)) return invalid();
            for (int channel = 0; channel < 2; ++channel)
                for (int sample = 0; sample < region.frameCount; ++sample)
                    if (! std::isfinite (audio.getSample (channel, sample))) return invalid();
        }
        if (cancelled()) return false;
        auto next = prepared ? std::make_shared<ProgressiveStemBuffer> (*prepared) : std::make_shared<ProgressiveStemBuffer>();
        next->sampleRate = 44100.0;
        next->directStemPlayback = true;
        next->windows.erase (std::remove_if (next->windows.begin(), next->windows.end(),
            [&] (const auto& old) { return old->start == window->start; }), next->windows.end());
        next->windows.push_back (window);
        totalNativeFrames = region.totalFrames;
        const auto positions = provider.currentPlayheads (sourceFile, playheadSample);
        auto retentionPriority = [&] (const auto& item)
        {
            double best = std::numeric_limits<double>::max();
            for (auto position : positions)
            {
                const auto p = (double) position * 44100.0 / sourceSampleRate;
                const auto end = (double) item->start + item->stems[0].getNumSamples();
                // Current sinc footprint wins, then six seconds of future
                // coverage, then one history region, then distant preparation.
                const auto score = item->start <= p + stemdeck::SincKernelTable::halfWidth
                                   && end > p - (stemdeck::SincKernelTable::halfWidth - 1) ? 0.0
                    : item->start > p && item->start <= p + 6 * 44100 ? 1.0 + (item->start - p) / 44100.0
                    : end <= p ? 100.0 + (p - end) / 44100.0
                    : 200.0 + (item->start - p) / 44100.0;
                best = juce::jmin (best, score);
            }
            return best;
        };
        std::stable_sort (next->windows.begin(), next->windows.end(), [&] (const auto& a, const auto& b) { return retentionPriority (a) < retentionPriority (b); });
        // Shared-track decks share PCM, but may need different neighbors. Keep
        // enough for each deck's centre plus adjacent regions, with a fixed cap.
        const auto capacity = juce::jlimit<size_t> (ProgressiveStemBuffer::maxWindows, 12, positions.size() * 3);
        if (next->windows.size() > capacity) next->windows.resize (capacity);
        std::sort (next->windows.begin(), next->windows.end(), [] (const auto& a, const auto& b) { return a->start < b->start; });
        prepared = std::move (next);
        constexpr int lanes[] { DeckPlayer::drumsStem, DeckPlayer::bassStem, DeckPlayer::musicStem, DeckPlayer::vocalsStem };
        for (int stem = 0; stem < 4; ++stem)
        {
            auto audio = std::make_shared<DeckPlayer::LoadedAudio>();
            audio->audio.setSize (2, 1); audio->audio.clear();
            audio->logicalLengthSamples = region.totalFrames;
            audio->sourceSampleRate = 44100.0;
            audio->progressive = prepared; audio->progressiveStem = stem;
            audio->displayName = DeckPlayer::stemLaneLabel (lanes[stem]);
            if (onProgressiveStem) onProgressiveStem (lanes[stem], std::move (audio));
        }
        return true;
    }

    StemProvider& provider;
    juce::File sourceFile;
    std::shared_ptr<JobControl> control;
    juce::int64 playheadSample = 0;
    ProgressiveStemCallback onProgressiveStem;
    std::function<int64_t()> currentPlayhead;
    std::unique_ptr<AppleStemEngine::Job> nativeJob;
    juce::File stagingDirectory;
    double sourceSampleRate = 44100.0;
    std::shared_ptr<ProgressiveStemBuffer> prepared;
    int64_t totalNativeFrames = 0;
    size_t nextConsumer = 0;
    bool cacheOnly = false;
    juce::String nativePublicationFailure;
};

StemProvider::StemProvider()
{
    appleModelFile = AppleStemEngine::defaultModelFile();
    appleConfigured = AppleStemEngine::isCompiledIn() && appleModelFile.isDirectory();
    setCacheRoot (juce::File::getSpecialLocation (juce::File::userApplicationDataDirectory)
                    .getChildFile ("Sattari")
                    .getChildFile ("StemDeck")
                    .getChildFile ("StemCache"));
#if ! JUCE_IOS
    separatorCommand = juce::SystemStats::getEnvironmentVariable ("SATTARI_STEMDECK_SEPARATOR_CMD", {});
    if (separatorCommand.trim().isEmpty())
    {
        auto configFile = juce::File::getSpecialLocation (juce::File::userApplicationDataDirectory)
                            .getChildFile ("Sattari")
                            .getChildFile ("StemDeck")
                            .getChildFile ("StemProvider")
                            .getChildFile ("separator-command.txt");
        if (configFile.existsAsFile())
            separatorCommand = configFile.loadFileAsString().trim();
    }

    // Auto-detect demucs if still not configured. An optional model override
    // (e.g. "htdemucs_ft" — the fine-tuned, higher-quality model) is read from
    // StemProvider/separator-model.txt and passed via demucs' -n flag.
    if (separatorCommand.trim().isEmpty())
    {
        juce::String modelArgs;
        {
            auto modelFile = juce::File::getSpecialLocation (juce::File::userApplicationDataDirectory)
                               .getChildFile ("Sattari").getChildFile ("StemDeck")
                               .getChildFile ("StemProvider").getChildFile ("separator-model.txt");
            if (modelFile.existsAsFile())
            {
                const auto model = modelFile.loadFileAsString().trim();
                if (model.isNotEmpty() && ! model.containsAnyOf (" \t\r\n\"'"))
                    modelArgs = " -n " + model;
            }
        }

        const juce::StringArray candidatePaths {
            "/Users/" + juce::SystemStats::getLogonName() + "/Library/Python/3.9/bin/demucs",
            "/Users/" + juce::SystemStats::getLogonName() + "/Library/Python/3.10/bin/demucs",
            "/Users/" + juce::SystemStats::getLogonName() + "/Library/Python/3.11/bin/demucs",
            "/usr/local/bin/demucs",
            "/opt/homebrew/bin/demucs",
            "/opt/homebrew/opt/demucs/bin/demucs",
        };
        for (const auto& path : candidatePaths)
        {
            if (juce::File (path).existsAsFile())
            {
                separatorCommand = path + modelArgs + " --out {output} {input}";
                break;
            }
        }
        // Also search PATH directly. Spawning `which` from every processor
        // constructor was surprisingly expensive in DAWs restoring several
        // StemDeck instances and could block behind shell/process pressure. PATH is
        // already authoritative here, and direct file probes are deterministic.
        if (separatorCommand.trim().isEmpty())
        {
            const auto pathValue = juce::SystemStats::getEnvironmentVariable ("PATH", {});
            juce::StringArray pathEntries;
            pathEntries.addTokens (pathValue, ":", "");
            for (const auto& entry : pathEntries)
            {
                const auto executable = juce::File (entry.trim()).getChildFile ("demucs");
                if (executable.existsAsFile())
                {
                    separatorCommand = executable.getFullPathName()
                                     + modelArgs + " --out {output} {input}";
                    break;
                }
            }
        }
    }

#endif
    // Resolve now; model construction stays on the serial separation worker.
    if (NeuralStemEngine::isCompiledIn())
        neuralModelFile = NeuralStemEngine::defaultModelFile();
    if (supportsProgressivePlayback())
        pool.addJob (std::function<void()> ([this]
        {
            if (! alive->load()) return;
            juce::String message;
            prepareAppleModel (message); // Model loading and warmup never block the UI.
        }));
}

StemProvider::~StemProvider()
{
    shutdown();
}

bool StemProvider::neuralAvailable()
{
    if (neuralEngine.isAvailable())
        return true;

    const juce::ScopedLock lock (neuralLoadLock);
    if (neuralEngine.isAvailable())
        return true;
    if (neuralLoadAttempted)
        return false;

    neuralLoadAttempted = true;
    if (! NeuralStemEngine::isCompiledIn() || ! neuralModelFile.existsAsFile())
        return false;

    juce::String message;
    return neuralEngine.loadModel (neuralModelFile, message);
}

bool StemProvider::supportsProgressivePlayback() const
{
    return appleConfigured;
}

bool StemProvider::prepareAppleModel (juce::String& message)
{
    if (! resolveAppleModelIdentity (message)) return false;
    if (! alive->load()) { message = "Native preparation cancelled during shutdown."; return false; }
    const bool wasAvailable = appleEngine.isAvailable();
    if (! appleEngine.prepare (appleModelFile, message)) return false;
    if (! wasAvailable)
    {
        const auto afterLoad = modelContentHash (appleModelFile);
        if (afterLoad.isEmpty() || appleModelIdentity != AppleStemEngine::backendIdentity() + ":" + afterLoad)
        {
            appleModelChangedWhileLoading = true;
            message = "The native model changed while it was loading; restart after the model update finishes.";
            return false;
        }
    }
    return true;
}

bool StemProvider::resolveAppleModelIdentity (juce::String& message)
{
    if (appleModelChangedWhileLoading)
    {
        message = "The native model changed while it was loading; restart after the model update finishes.";
        return false;
    }
    if (appleModelIdentity.isEmpty())
    {
        const auto fingerprint = modelContentHash (appleModelFile);
        if (fingerprint.isEmpty()) { message = "Could not fingerprint the native stem model."; return false; }
        appleModelIdentity = AppleStemEngine::backendIdentity() + ":" + fingerprint;
    }
    return true;
}

bool StemProvider::isCurrentJob (const juce::File& source, const std::shared_ptr<JobControl>& token) const
{
    if (! alive->load() || token->cancelled.load()) return false;
    const juce::ScopedLock lock (statusLock);
    const auto it = activeJobs.find (hashForFile (source));
    return it != activeJobs.end() && it->second == token;
}

std::vector<int64_t> StemProvider::currentPlayheads (const juce::File& source, int64_t fallback) const
{
    std::vector<std::function<int64_t()>> probes;
    {
        const juce::ScopedLock lock (statusLock);
        const auto it = subscribers.find (hashForFile (source));
        if (it != subscribers.end())
            for (const auto& subscriber : it->second)
                if (subscriber.active->load() && subscriber.playhead) probes.push_back (subscriber.playhead);
    }
    std::vector<int64_t> positions;
    for (auto& probe : probes)
    {
        try { positions.push_back (juce::jmax<int64_t> (0, probe())); }
        catch (...) { positions.push_back (juce::jmax<int64_t> (0, fallback)); }
    }
    if (positions.empty()) positions.push_back (juce::jmax<int64_t> (0, fallback));
    return positions;
}

void StemProvider::shutdown()
{
    {
        const juce::ScopedLock lock (lifecycleLock);
        if (shuttingDown)
            return;
        shuttingDown = true;
        alive->store (false);
    }

    neuralEngine.cancelPending();
    appleEngine.cancelPending();
    callbackEpoch->fetch_add (1);
    // A timeout here used to let the owning processor continue tearing down while
    // a provider callback could still enqueue analysis work. Join fully: separation
    // is off the message thread, and lifetime safety takes priority during shutdown.
    pool.removeAllJobs (true, -1);
}

void StemProvider::cancelPending()
{
    neuralEngine.cancelPending();
    appleEngine.cancelPending();
    callbackEpoch->fetch_add (1);
    // Signal queued/running jobs without making the message thread wait for the
    // separator process to unwind. Jobs observe shouldExit()/the neural cancel
    // token and finish in the background; shutdown() still performs the full join.
    const juce::ScopedLock lock (statusLock);
    for (auto& [key, token] : activeJobs) { juce::ignoreUnused (key); token->cancelled.store (true); }
    for (auto& [key, token] : consumerTokens) { juce::ignoreUnused (key); token->store (false); }
    subscribers.clear();
    latestProgressive.clear();
    for (auto& [hash, status] : statusByHash)
    {
        juce::ignoreUnused (hash);
        if (status.jobQueued || status.jobRunning)
        {
            status.jobQueued = false;
            status.jobRunning = false;
            status.headline = "Stem separation cancelled";
            status.detail = "Existing completed stem cache remains available";
        }
    }
}

void StemProvider::cancelConsumer (const juce::String& consumerId)
{
    if (consumerId.isEmpty()) return;
    const juce::ScopedLock lock (statusLock);
    const auto token = consumerTokens.find (consumerId);
    if (token != consumerTokens.end()) { token->second->store (false); consumerTokens.erase (token); }
    for (auto it = subscribers.begin(); it != subscribers.end();)
    {
        auto& watchers = it->second;
        watchers.erase (std::remove_if (watchers.begin(), watchers.end(), [&] (const auto& item)
        {
            if (item.consumerId != consumerId) return false;
            item.active->store (false); return true;
        }), watchers.end());
        if (watchers.empty())
        {
            const auto job = activeJobs.find (it->first);
            if (job != activeJobs.end()) job->second->cancelled.store (true);
            auto& status = statusByHash[it->first];
            status.jobQueued = false; status.jobRunning = false;
            status.headline = "Stem preparation cancelled";
            status.detail = "No channel is using this preparation job; completed caches are preserved.";
            latestProgressive.erase (it->first);
            it = subscribers.erase (it);
        }
        else ++it;
    }
}

bool StemProvider::runNeuralSeparation (const juce::File& sourceFile, const juce::File& cacheDirectory,
                                        juce::String& message, const std::function<bool()>& shouldCancel)
{
    if (! neuralEngine.isAvailable()) { message = "neural model not loaded"; return false; }

    juce::AudioFormatManager fm;
    fm.registerBasicFormats();
    std::unique_ptr<juce::AudioFormatReader> reader (fm.createReaderFor (sourceFile));
    if (reader == nullptr) { message = "could not read source for neural separation"; return false; }

    if (reader->sampleRate <= 0.0 || reader->lengthInSamples <= 0
        || reader->lengthInSamples > (juce::int64) (reader->sampleRate * 600.0)
        || reader->lengthInSamples > std::numeric_limits<int>::max())
    {
        message = "On-device separation supports songs up to 10 minutes; original mix retained (no truncation).";
        return false;
    }
    const int len = (int) reader->lengthInSamples;
    juce::AudioBuffer<float> input (2, juce::jmax (1, len));
    if (! reader->read (&input, 0, len, 0, true, true))
    {
        message = "Could not decode the complete song; original mix retained.";
        return false;
    }
    const double sr = reader->sampleRate;

    juce::AudioBuffer<float> d, b, m, v;
    if (! neuralEngine.separate (input, sr, d, b, m, v, nullptr, message, shouldCancel))
        return false;

    cacheDirectory.createDirectory();
    auto writeWav = [&] (const juce::AudioBuffer<float>& buf, const juce::String& name) -> bool
    {
        auto outFile = cacheDirectory.getChildFile (name);
        outFile.deleteFile();
        std::unique_ptr<juce::OutputStream> os (outFile.createOutputStream());
        if (os == nullptr) return false;
        juce::WavAudioFormat wav;
        const auto options = juce::AudioFormatWriterOptions{}
                                 .withSampleRate (sr)
                                 .withNumChannels (2)
                                 .withBitsPerSample (24);
        auto writer = wav.createWriterFor (os, options);
        if (writer == nullptr) return false;
        return writer->writeFromAudioSampleBuffer (buf, 0, buf.getNumSamples());
    };

    const bool ok = writeWav (d, "drums.wav") && writeWav (b, "bass.wav")
                 && writeWav (m, "music.wav") && writeWav (v, "vocals.wav");
    message = ok ? "on-device neural separation complete" : "neural stem write failed";
    return ok;
}

bool StemProvider::runNeuralSeparationStreaming (const juce::File& sourceFile, const juce::File& cacheDirectory,
                                                 juce::int64 playheadSample,
                                                 const ProgressiveStemCallback& onProgressiveStem, juce::String& message,
                                                 const std::function<bool()>& shouldCancel,
                                                 std::function<int64_t()> currentPlayhead)
{
    if (! neuralEngine.isAvailable()) { message = "neural model not loaded"; return false; }

    juce::AudioFormatManager fm;
    fm.registerBasicFormats();
    std::unique_ptr<juce::AudioFormatReader> reader (fm.createReaderFor (sourceFile));
    if (reader == nullptr) { message = "could not read source for neural separation"; return false; }

    if (reader->sampleRate <= 0.0 || reader->lengthInSamples <= 0
        || reader->lengthInSamples > (juce::int64) (reader->sampleRate * 600.0)
        || reader->lengthInSamples > std::numeric_limits<int>::max())
    {
        message = "On-device separation supports songs up to 10 minutes; original mix retained (no truncation).";
        return false;
    }
    const double sr = reader->sampleRate;
    // 48/96 kHz sources use the full worker path, which converts to the model's
    // 44.1 kHz clock and back. Decide before decoding: retaining a second whole
    // song throughout inference wastes hundreds of MB on long phone imports.
    if (std::abs (sr - 44100.0) > 0.01)
        return runNeuralSeparation (sourceFile, cacheDirectory, message, shouldCancel);
    const int len = (int) reader->lengthInSamples;
    juce::AudioBuffer<float> input (2, juce::jmax (1, len));
    if (! reader->read (&input, 0, len, 0, true, true))
    {
        message = "Could not decode the complete song; original mix retained.";
        return false;
    }
    // Full-length accumulators, silent until each playhead-first segment fills its
    // region. Neural output order drums/bass/music/vocals -> DeckPlayer stem lanes.
    const int laneOf[4] = { DeckPlayer::drumsStem, DeckPlayer::bassStem,
                            DeckPlayer::musicStem, DeckPlayer::vocalsStem };
    std::array<juce::AudioBuffer<float>, 4> acc;
    for (auto& a : acc) { a.setSize (2, juce::jmax (1, len)); a.clear(); }
    auto prepared = std::make_shared<ProgressiveStemBuffer>();
    prepared->sampleRate = sr;

    auto onSegment = [&] (juce::int64 startSample,
                          const juce::AudioBuffer<float>& d,
                          const juce::AudioBuffer<float>& b,
                          const juce::AudioBuffer<float>& m,
                          const juce::AudioBuffer<float>& v)
    {
        const juce::AudioBuffer<float>* segs[4] = { &d, &b, &m, &v };
        const int start = (int) juce::jlimit<juce::int64> (0, len, startSample);
        auto window = std::make_shared<ProgressiveStemBuffer::Window>();
        window->start = start;
        window->publishedMs = juce::Time::getMillisecondCounterHiRes();
        for (int s = 0; s < 4; ++s) window->stems[(size_t) s] = *segs[s];
        auto next = std::make_shared<ProgressiveStemBuffer> (*prepared);
        next->windows.push_back (std::move (window));
        if (next->windows.size() > ProgressiveStemBuffer::maxWindows)
            next->windows.erase (next->windows.begin());
        prepared = std::move (next);
        for (int s = 0; s < 4; ++s)
        {
            const int segLen = juce::jmin (segs[s]->getNumSamples(), len - start);
            if (segLen <= 0)
                continue;
            for (int ch = 0; ch < 2; ++ch)
                acc[(size_t) s].copyFrom (ch, start, *segs[s],
                                          juce::jmin (ch, segs[s]->getNumChannels() - 1), 0, segLen);

            if (onProgressiveStem)
            {
                // Four lanes share one bounded set of immutable windows. Never
                // duplicate full-song accumulators on each inference callback.
                auto snap = std::make_shared<DeckPlayer::LoadedAudio>();
                snap->audio.setSize (2, 1);
                snap->audio.clear();
                snap->logicalLengthSamples = len;
                snap->progressive = prepared;
                snap->progressiveStem = s;
                snap->sourceSampleRate = sr;
                // A live window is not a saved stem file. Do not advertise the
                // original song as a vocal/drum path to thumbnails or exporters.
                snap->displayName = DeckPlayer::stemLaneLabel (laneOf[s]);
                onProgressiveStem (laneOf[s], std::move (snap));
            }
        }
    };

    juce::String sepMsg;
    auto progress = [this, sourceFile] (float value)
    {
        const juce::ScopedLock lock (statusLock);
        statusByHash[hashForFile (sourceFile)].progress = value;
    };
    if (! neuralEngine.separateStreaming (input, sr, playheadSample, onSegment, progress, sepMsg,
                                          shouldCancel, std::move (currentPlayhead)))
    {
        message = sepMsg.isNotEmpty() ? sepMsg : juce::String ("neural streaming separation failed");
        return false;
    }

    // Persist the completed stems to the WAV cache so the next load is instant.
    cacheDirectory.createDirectory();
    auto writeWav = [&] (const juce::AudioBuffer<float>& buf, const juce::String& name) -> bool
    {
        auto outFile = cacheDirectory.getChildFile (name);
        outFile.deleteFile();
        std::unique_ptr<juce::OutputStream> os (outFile.createOutputStream());
        if (os == nullptr) return false;
        juce::WavAudioFormat wav;
        const auto options = juce::AudioFormatWriterOptions{}
                                 .withSampleRate (sr)
                                 .withNumChannels (2)
                                 .withBitsPerSample (24);
        auto writer = wav.createWriterFor (os, options);
        if (writer == nullptr) return false;
        return writer->writeFromAudioSampleBuffer (buf, 0, buf.getNumSamples());
    };

    const bool ok = writeWav (acc[0], "drums.wav") && writeWav (acc[1], "bass.wav")
                 && writeWav (acc[2], "music.wav") && writeWav (acc[3], "vocals.wav");
    message = ok ? "on-device neural streaming separation complete" : "neural stem write failed";
    return ok;
}

void StemProvider::setCacheRoot (const juce::File& root)
{
    cacheRoot = root;
    if (! cacheRoot.exists())
        cacheRoot.createDirectory();
}

juce::File StemProvider::getCacheRoot() const
{
    return cacheRoot;
}

void StemProvider::setSeparatorCommand (juce::String command)
{
#if JUCE_IOS
    juce::ignoreUnused (command);
#else
    separatorCommand = std::move (command);
#endif
}

juce::String StemProvider::getSeparatorCommand() const
{
#if JUCE_IOS
    return {}; // iOS never spawns a shell or desktop separator process.
#else
    return separatorCommand;
#endif
}

juce::String StemProvider::hashForFile (const juce::File& sourceFile)
{
    juce::String key = sourceFile.getFullPathName() + ":" + juce::String (sourceFile.getSize())
                     + ":" + juce::String (sourceFile.getLastModificationTime().toMilliseconds());
    return juce::String::toHexString ((int64) key.hashCode64());
}

juce::File StemProvider::getCacheDirectoryForSource (const juce::File& sourceFile) const
{
    if (supportsProgressivePlayback())
    {
        const juce::ScopedLock lock (statusLock);
        const auto it = nativeCacheKeys.find (hashForFile (sourceFile));
        if (it != nativeCacheKeys.end()) return cacheRoot.getChildFile (it->second);
        return cacheRoot.getChildFile ("native-pending-" + hashForFile (sourceFile));
    }
    return cacheRoot.getChildFile (hashForFile (sourceFile));
}

bool StemProvider::resolveNativeCache (const juce::File& source, juce::String& message,
                                      const std::function<bool()>& shouldCancel)
{
    const auto sourceHash = contentHash (source, shouldCancel);
    if (sourceHash.isEmpty()) { message = "Could not fingerprint the source, or preparation was cancelled."; return false; }
    const auto identity = sourceHash + "\n" + appleModelIdentity + "\ncache-v3";
    ContentDigest key;
    key.append (identity.toRawUTF8(), (size_t) identity.getNumBytesAsUTF8());
    const auto request = hashForFile (source);
    const juce::ScopedLock lock (statusLock);
    nativeCacheKeys[request] = "native-v3-" + key.finish();
    sourceFingerprints[request] = sourceHash;
    nativeBackendIdentities[request] = appleModelIdentity;
    return true;
}

bool StemProvider::commitNativeCache (const juce::File& source, const juce::File& staging, juce::String& message)
{
    juce::String expectedHash, expectedBackend;
    {
        const juce::ScopedLock lock (statusLock);
        expectedHash = sourceFingerprints[hashForFile (source)];
        expectedBackend = nativeBackendIdentities[hashForFile (source)];
    }
    if (expectedHash.isEmpty() || contentHash (source) != expectedHash)
    { message = "The source changed during separation; reload it before retrying."; return false; }
    if (! validateNativeFiles (source, staging, message)) return false;
    std::array<juce::String, 4> stemHashes;
    for (int stem = 0; stem < 4; ++stem)
    {
        stemHashes[(size_t) stem] = contentHash (staging.getChildFile (laneCacheName (stem + 1)));
        if (stemHashes[(size_t) stem].isEmpty())
        { message = "Could not verify the completed stem audio."; return false; }
    }
    const auto destination = getCacheDirectoryForSource (source);
    if (source.isAChildOf (destination)) { message = "Refusing to replace a cache containing the source audio."; return false; }
    // Region callbacks copied their PCM; completed native caches need only four
    // full WAVs and provenance. Avoid retaining duplicate source/chunk audio.
    staging.getChildFile ("input.wav").deleteFile();
    staging.getChildFile ("regions").deleteRecursively();
    const auto backup = destination.getSiblingFile (destination.getFileName() + "-previous-" + juce::Uuid().toString());
    if (destination.exists() && ! destination.moveFileTo (backup))
    { message = "Could not replace the previous invalid stem cache."; return false; }
    if (! staging.moveFileTo (destination))
    {
        if (backup.exists()) backup.moveFileTo (destination);
        message = "Could not commit the completed stem cache."; return false;
    }
    Result result;
    result.sourceFile = source; result.cacheDirectory = destination;
    result.sourceFingerprint = expectedHash; result.backendIdentity = expectedBackend;
    result.allCoreStemsReady = true; result.message = "Native four-stem cache validated.";
    for (int lane = 0; lane < DeckPlayer::numStemLanes; ++lane)
    {
        auto& item = result.stems[(size_t) lane];
        item.lane = lane; item.file = lane == 0 ? source : destination.getChildFile (laneCacheName (lane));
        item.ready = item.file.existsAsFile(); item.status = item.ready ? "ready" : "missing";
        if (lane > 0) item.contentFingerprint = stemHashes[(size_t) lane - 1];
    }
    writeManifest (result);
    const auto committed = juce::JSON::parse (destination.getChildFile ("manifest.json"));
    if (! (bool) committed.getProperty ("allCoreStemsReady", false))
    {
        destination.deleteRecursively();
        if (backup.exists()) backup.moveFileTo (destination);
        message = "Could not write the completed cache manifest; the previous cache was preserved.";
        return false;
    }
    if (backup.exists()) backup.deleteRecursively();
    return true;
}

bool StemProvider::validateNativeCacheContent (Result& result, juce::String& message,
                                              const std::function<bool()>& shouldCancel)
{
    for (auto& stem : result.stems)
        if (isCoreStemLane (stem.lane)
            && (stem.contentFingerprint.isEmpty() || contentHash (stem.file, shouldCancel) != stem.contentFingerprint))
        {
            result.allCoreStemsReady = false;
            for (auto& item : result.stems)
                if (isCoreStemLane (item.lane)) { item.ready = false; item.status = "invalid_cache"; }
            message = "The cached stem audio failed its integrity check; preparation can be retried.";
            return false;
        }
    return result.allCoreStemsReady;
}

juce::String StemProvider::laneCacheName (int lane)
{
    return DeckPlayer::stemLaneId (lane).toLowerCase() + ".wav";
}

bool StemProvider::isCoreStemLane (int lane) noexcept
{
    return lane == DeckPlayer::drumsStem || lane == DeckPlayer::bassStem
        || lane == DeckPlayer::musicStem || lane == DeckPlayer::vocalsStem;
}

void StemProvider::requestStemsAsync (const juce::File& sourceFile, Callback callback)
{
    requestStemsStreamingAsync (sourceFile, 0, {}, std::move (callback));
}

void StemProvider::requestCachedStemsAsync (const juce::File& sourceFile, Callback callback, juce::String consumerId)
{
    requestStemsInternal (sourceFile, 0, {}, std::move (callback), {}, std::move (consumerId), true);
}

void StemProvider::requestStemsStreamingAsync (const juce::File& sourceFile,
                                               juce::int64 playheadSample,
                                               ProgressiveStemCallback onProgressiveStem,
                                               Callback onComplete,
                                               std::function<int64_t()> currentPlayhead,
                                               juce::String consumerId)
{
    requestStemsInternal (sourceFile, playheadSample, std::move (onProgressiveStem), std::move (onComplete),
                          std::move (currentPlayhead), std::move (consumerId), false);
}

void StemProvider::requestStemsInternal (const juce::File& sourceFile, juce::int64 playheadSample,
                                        ProgressiveStemCallback onProgressiveStem, Callback onComplete,
                                        std::function<int64_t()> currentPlayhead, juce::String consumerId, bool cacheOnly)
{
    if (! sourceFile.existsAsFile())
        return;

    const juce::ScopedLock lifecycle (lifecycleLock);
    if (shuttingDown) return;
    if (consumerId.isNotEmpty()) cancelConsumer (consumerId);
    const auto key = hashForFile (sourceFile);
    const juce::ScopedLock lock (statusLock);
    const bool progressive = (bool) onProgressiveStem;
    auto token = std::make_shared<std::atomic<bool>> (true);
    if (consumerId.isNotEmpty()) consumerTokens[consumerId] = token;
    const auto replayCallback = onProgressiveStem;
    subscribers[key].push_back (Subscriber { std::move (consumerId), std::move (onComplete),
        std::move (onProgressiveStem), currentPlayhead, token });
    const auto current = activeJobs.find (key);
    if (! cacheOnly && current != activeJobs.end() && current->second->cacheOnly)
        current->second->cancelled.store (true); // A real preparation upgrades a pending cache-only lookup.
    if (current != activeJobs.end() && ! current->second->cancelled.load())
    {
        // A second deck joins the existing inference and receives its most recent
        // complete four-lane publication on the same serial worker.
        const auto snapshot = latestProgressive.find (key);
        if (replayCallback && snapshot != latestProgressive.end())
        {
            const auto audio = snapshot->second;
            const auto job = current->second;
            pool.addJob (std::function<void()> ([this, sourceFile, replayCallback, audio, job, token]
            {
                if (! token->load() || ! isCurrentJob (sourceFile, job)) return;
                for (int lane = 1; lane < DeckPlayer::numStemLanes; ++lane)
                    if (audio[(size_t) lane]) replayCallback (lane, audio[(size_t) lane]);
            }));
        }
        return;
    }
    auto job = std::make_shared<JobControl>();
    job->cacheOnly = cacheOnly;
    activeJobs[key] = job;
    latestProgressive.erase (key);
    Result result;
    if (supportsProgressivePlayback())
    {
        result.sourceFile = sourceFile;
        result.cacheDirectory = getCacheDirectoryForSource (sourceFile);
    }
    else result = inspectCache (sourceFile);
    statusByHash[key] = statusFromResult (result, true, false, backendConfigured(),
        cacheOnly ? "Checking the saved four-stem cache." : "Automatic four-stem preparation queued.");
    ProgressiveStemCallback publish;
    if (progressive || supportsProgressivePlayback())
        publish = [this, sourceFile, job] (int lane, std::shared_ptr<const DeckPlayer::LoadedAudio> audio)
        { publishProgressive (sourceFile, job, lane, std::move (audio)); };
    pool.addJob (new StemJob (*this, sourceFile, job, playheadSample, std::move (publish), std::move (currentPlayhead), cacheOnly), true);
}

void StemProvider::publishProgressive (const juce::File& file, const std::shared_ptr<JobControl>& job, int lane,
                                      std::shared_ptr<const DeckPlayer::LoadedAudio> audio)
{
    std::vector<Subscriber> callbacks;
    {
        const juce::ScopedLock lock (statusLock);
        if (! isCurrentJob (file, job)) return;
        const auto key = hashForFile (file);
        const auto it = subscribers.find (key);
        if (it != subscribers.end()) callbacks = it->second;
        if (lane == DeckPlayer::vocalsStem && audio && audio->progressive)
        {
            auto& snapshot = latestProgressive[key];
            for (int stem = 1; stem < DeckPlayer::numStemLanes; ++stem)
            {
                auto copy = std::make_shared<DeckPlayer::LoadedAudio> (*audio);
                copy->progressiveStem = stem - 1;
                copy->displayName = DeckPlayer::stemLaneLabel (stem);
                snapshot[(size_t) stem] = std::move (copy);
            }
            auto& status = statusByHash[key];
            status.hasPlayableRegions = true;
            status.readyCoreStems = 4;
            status.headline = "Four stems playable near the playhead";
            status.detail = "Preparing more regions in the background; unprepared seeks show buffering.";
        }
    }
    for (auto& subscriber : callbacks)
        if (subscriber.active->load() && subscriber.progressive) subscriber.progressive (lane, audio);
}

bool StemProvider::backendConfigured() const
{
    return supportsProgressivePlayback() || (NeuralStemEngine::isCompiledIn() && neuralModelFile.existsAsFile())
        || getSeparatorCommand().trim().isNotEmpty();
}

void StemProvider::reportLoadFailure (const juce::File& sourceFile)
{
    const juce::ScopedLock lock (statusLock);
    auto& status = statusByHash[hashForFile (sourceFile)];
    status.allCoreStemsReady = false;
    status.readyCoreStems = 0;
    status.headline = "Stem cache invalid; original mix kept";
    status.detail = "A stem could not be decoded or did not match the song duration.";
}

void StemProvider::completeRequest (Result result, const std::shared_ptr<JobControl>& job)
{
    std::vector<Subscriber> callbacks;
    {
        const juce::ScopedLock lock (statusLock);
        if (! isCurrentJob (result.sourceFile, job)) return;
        const auto key = hashForFile (result.sourceFile);
        activeJobs.erase (key);
        latestProgressive.erase (key);
        statusByHash[key] = statusFromResult (result, false, false, backendConfigured());
        const auto it = subscribers.find (key);
        if (it != subscribers.end())
        {
            callbacks = std::move (it->second);
            subscribers.erase (it);
        }
    }
    const auto expectedEpoch = callbackEpoch->load();
    juce::MessageManager::callAsync ([completedResult = std::move (result), waiters = std::move (callbacks),
                                    alive = alive, epoch = callbackEpoch, expectedEpoch]() mutable
    {
        if (! alive->load() || epoch->load() != expectedEpoch) return;
        for (auto& subscriber : waiters)
            if (subscriber.active->load() && subscriber.complete) subscriber.complete (completedResult);
    });
}

StemProvider::Result StemProvider::inspectCache (const juce::File& sourceFile) const
{
    Result result;
    result.sourceFile = sourceFile;
    result.cacheDirectory = getCacheDirectoryForSource (sourceFile);
    result.cacheDirectory.createDirectory();

    const bool native = supportsProgressivePlayback();
    bool nativeValid = false;
    juce::var manifest;
    juce::String validationMessage;
    if (native)
    {
        const auto key = hashForFile (sourceFile);
        {
            const juce::ScopedLock lock (statusLock);
            const auto source = sourceFingerprints.find (key);
            const auto backend = nativeBackendIdentities.find (key);
            if (source != sourceFingerprints.end()) result.sourceFingerprint = source->second;
            if (backend != nativeBackendIdentities.end()) result.backendIdentity = backend->second;
        }
        manifest = juce::JSON::parse (result.cacheDirectory.getChildFile ("manifest.json"));
        nativeValid = result.sourceFingerprint.isNotEmpty() && result.backendIdentity.isNotEmpty()
            && manifest.getProperty ("schema", {}).toString() == "SattariStemDeck.stemCache.v2"
            && manifest.getProperty ("sourceFingerprint", {}).toString() == result.sourceFingerprint
            && manifest.getProperty ("backendIdentity", {}).toString() == result.backendIdentity
            && (bool) manifest.getProperty ("allCoreStemsReady", false)
            && validateNativeFiles (sourceFile, result.cacheDirectory, validationMessage);
    }

    for (int lane = 0; lane < DeckPlayer::numStemLanes; ++lane)
    {
        auto& stem = result.stems[(size_t) lane];
        stem.lane = lane;
        stem.file = lane == DeckPlayer::fullMixStem ? sourceFile : result.cacheDirectory.getChildFile (laneCacheName (lane));
        stem.ready = stem.file.existsAsFile();
        if (native && isCoreStemLane (lane))
        {
            bool metadataMatches = false;
            const auto recordsValue = manifest.getProperty ("stems", {});
            if (const auto* records = recordsValue.getArray())
                for (const auto& record : *records)
                    if ((int) record.getProperty ("lane", -1) == lane)
                    {
                        metadataMatches = (juce::int64) record.getProperty ("size", -1) == stem.file.getSize()
                            && (juce::int64) record.getProperty ("modified", -1) == stem.file.getLastModificationTime().toMilliseconds();
                        stem.contentFingerprint = record.getProperty ("contentFingerprint", {}).toString();
                    }
            stem.ready = stem.ready && nativeValid && metadataMatches && stem.contentFingerprint.isNotEmpty();
        }
        stem.status = stem.ready ? "ready" : (isCoreStemLane (lane) ? "missing_cached_offline_stem" : "source_full_mix");
    }

    result.allCoreStemsReady = true;
    for (int lane = 0; lane < DeckPlayer::numStemLanes; ++lane)
        if (isCoreStemLane (lane))
            result.allCoreStemsReady = result.allCoreStemsReady && result.stems[(size_t) lane].ready;

    result.message = result.allCoreStemsReady
        ? "Cached offline stems ready."
        : "Offline stem cache inspected; separation backend not run yet, so only existing cached WAVs will be loaded.";
    if (native)
        result.message = result.allCoreStemsReady ? "Validated native four-stem cache ready."
            : (validationMessage.isNotEmpty() ? validationMessage : "Native cache is not ready; source and model identity are verified on the worker.");
    return result;
}

int StemProvider::readyCoreStemCount (const Result& result) noexcept
{
    int ready = 0;
    for (int lane = 0; lane < DeckPlayer::numStemLanes; ++lane)
        if (isCoreStemLane (lane) && result.stems[(size_t) lane].ready)
            ++ready;
    return ready;
}

StemProvider::Status StemProvider::statusFromResult (const Result& result,
                                                     bool queued,
                                                     bool running,
                                                     bool backendConfigured,
                                                     const juce::String& detailOverride)
{
    Status status;
    status.sourceFile = result.sourceFile;
    status.cacheDirectory = result.cacheDirectory;
    status.readyCoreStems = readyCoreStemCount (result);
    status.allCoreStemsReady = result.allCoreStemsReady;
    status.jobQueued = queued;
    status.jobRunning = running;
    status.backendConfigured = backendConfigured;
    status.hasPlayableRegions = result.allCoreStemsReady;
    status.progress = result.allCoreStemsReady ? 1.0f : 0.0f;

    if (status.allCoreStemsReady)
        status.headline = u8 ("AI stems ready \xe2\x80\x94 vocals, drums, bass, music");
    else if (running)
        status.headline = backendConfigured ? u8 ("Preparing four AI stems\xe2\x80\xa6") : juce::String ("Waiting for AI stem backend");
    else if (queued)
        status.headline = "AI stem split queued";
    else if (status.readyCoreStems > 0)
        status.headline = "Partial AI stem cache: " + juce::String (status.readyCoreStems) + "/" + juce::String (status.totalCoreStems);
    else
        status.headline = backendConfigured ? "AI stems not cached yet" : "AI stem backend not configured";

    status.detail = detailOverride.isNotEmpty() ? detailOverride : result.message;
    return status;
}

StemProvider::Status StemProvider::getStatusForSource (const juce::File& sourceFile) const
{
    if (! sourceFile.existsAsFile())
    {
        Status status;
        status.backendConfigured = backendConfigured();
        status.headline = "Load a full mix to enable AI stems";
        status.detail = status.backendConfigured ? "Offline separator configured." : "No offline separator configured.";
        return status;
    }

    const auto key = hashForFile (sourceFile);
    {
        const juce::ScopedLock lock (statusLock);
        auto found = statusByHash.find (key);
        if (found != statusByHash.end())
            return found->second;
    }

    if (supportsProgressivePlayback())
    {
        Result pending;
        pending.sourceFile = sourceFile;
        pending.cacheDirectory = getCacheDirectoryForSource (sourceFile);
        return statusFromResult (pending, false, false, true,
            "Native four-stem preparation is available; cached audio is verified on the worker.");
    }
    return statusFromResult (inspectCache (sourceFile), false, false, backendConfigured());
}

juce::var StemProvider::statusToManifest (const Status& status)
{
    return objectWith ({
        { "headline", status.headline },
        { "detail", status.detail },
        { "readyCoreStems", status.readyCoreStems },
        { "totalCoreStems", status.totalCoreStems },
        { "allCoreStemsReady", status.allCoreStemsReady },
        { "jobQueued", status.jobQueued },
        { "jobRunning", status.jobRunning },
        { "backendConfigured", status.backendConfigured },
        { "hasPlayableRegions", status.hasPlayableRegions }
    });
}

void StemProvider::updateStatus (const juce::File& sourceFile, const Status& status)
{
    const juce::ScopedLock lock (statusLock);
    statusByHash[hashForFile (sourceFile)] = status;
}

juce::var StemProvider::resultToManifest (const Result& result)
{
    juce::Array<juce::var> stemVars;
    for (const auto& stem : result.stems)
    {
        stemVars.add (objectWith ({
            { "lane", stem.lane },
            { "id", DeckPlayer::stemLaneId (stem.lane) },
            { "label", DeckPlayer::stemLaneLabel (stem.lane) },
            { "path", stem.file.getFullPathName() },
            { "ready", stem.ready },
            { "size", stem.file.getSize() },
            { "modified", stem.file.getLastModificationTime().toMilliseconds() },
            { "contentFingerprint", stem.contentFingerprint },
            { "status", stem.status }
        }));
    }

    return objectWith ({
        { "schema", "SattariStemDeck.stemCache.v2" },
        { "sourceFingerprint", result.sourceFingerprint },
        { "backendIdentity", result.backendIdentity },
        { "source", result.sourceFile.getFullPathName() },
        { "cacheDirectory", result.cacheDirectory.getFullPathName() },
        { "allCoreStemsReady", result.allCoreStemsReady },
        { "message", result.message },
        { "premiumStatus", statusToManifest (statusFromResult (result, false, false, result.allCoreStemsReady)) },
        { "stems", stemVars }
    });
}

void StemProvider::writeManifest (const Result& result) const
{
    auto manifest = result.cacheDirectory.getChildFile ("manifest.json");
    manifest.replaceWithText (juce::JSON::toString (resultToManifest (result), true), false, false, "\n");
}

bool StemProvider::runSeparatorCommand (const juce::String& command,
                                        const juce::File& sourceFile,
                                        const juce::File& cacheDirectory,
                                        juce::String& message,
                                        const std::function<bool()>& shouldCancel)
{
#if JUCE_IOS
    juce::ignoreUnused (command, sourceFile, cacheDirectory, shouldCancel);
    message = "External separators are unavailable on iPhone. Use on-device preparation or import stems.";
    return false;
#else
    if (command.trim().isEmpty())
    {
        message = "No offline separator command configured. Set SATTARI_STEMDECK_SEPARATOR_CMD.";
        return false;
    }

    auto tempDirectory = cacheDirectory.getSiblingFile (cacheDirectory.getFileName() + "-separating");
    if (tempDirectory.exists())
        tempDirectory.deleteRecursively();
    tempDirectory.createDirectory();

    auto expanded = command;
    expanded = expanded.replace ("{input}", sourceFile.getFullPathName().quoted());
    expanded = expanded.replace ("{output}", tempDirectory.getFullPathName().quoted());
    expanded = expanded.replace ("{cache}", cacheDirectory.getFullPathName().quoted());

    auto arguments = juce::StringArray::fromTokens (expanded, " \n\r\t", "\"'");
    for (auto& arg : arguments)
    {
        arg = arg.trim().unquoted();
        if (arg.startsWithChar ('\'') && arg.endsWithChar ('\'') && arg.length() >= 2)
            arg = arg.substring (1, arg.length() - 1);
    }

    if (! arguments.contains (sourceFile.getFullPathName()))
    {
        arguments.add ("--input");
        arguments.add (sourceFile.getFullPathName());
    }

    if (! arguments.contains (tempDirectory.getFullPathName()))
    {
        arguments.add ("--output-dir");
        arguments.add (tempDirectory.getFullPathName());
    }

    // The child and its captured output are shared with a reader thread, so a
    // reader that outlives this function (see stopChild) never touches a dead
    // stack frame.
    struct ChildRun
    {
        juce::ChildProcess process;
        juce::String output;
        std::atomic<bool> readerDone { false };
    };
    auto run = std::make_shared<ChildRun>();
    auto& process = run->process;
    if (arguments.isEmpty() || ! process.start (arguments))
    {
        message = "Could not start offline separator command.";
        tempDirectory.deleteRecursively();
        return false;
    }

    // Drain the child's output on its own thread. readAllProcessOutput() blocks
    // in fread() until the pipe closes — i.e. until the child EXITS — so calling
    // it from the loop below (as this code used to) meant the cancel and timeout
    // checks were never reached while demucs ran, and teardown waited out the
    // whole separation. StemDeckLoadLatency hung on exactly this whenever the
    // on-device model was absent and the CLI fallback ran.
    std::thread outputReader ([run]
    {
        run->output = run->process.readAllProcessOutput();
        run->readerDone.store (true);
    });

    // Kill, then give the reader a bounded moment to see EOF. A configured
    // command that forks (a wrapper without `exec`) can leave a grandchild
    // holding the pipe open after the direct child dies; then the reader is
    // detached — it owns `run` — rather than joined, so shutdown stays bounded.
    auto stopChild = [&run, &outputReader]
    {
        run->process.kill();
        for (int waited = 0; waited < 2000 && ! run->readerDone.load(); waited += 10)
            juce::Thread::sleep (10);
        if (run->readerDone.load()) outputReader.join();
        else                        outputReader.detach();
    };

    const uint32 startMs = juce::Time::getMillisecondCounter();
    constexpr uint32 timeoutMs = 45u * 60u * 1000u;
    while (process.isRunning())
    {
        // Shutdown must not wait on a separation: a plugin being removed from a
        // host would otherwise block its message thread for as long as demucs runs.
        if (shouldCancel && shouldCancel())
        {
            stopChild();
            message = "Offline separator cancelled.";
            tempDirectory.deleteRecursively();
            return false;
        }
        if (juce::Time::getMillisecondCounter() - startMs > timeoutMs)
        {
            stopChild();
            message = "Offline separator timed out.";
            tempDirectory.deleteRecursively();
            return false;
        }
        juce::Thread::sleep (50);
    }
    // The direct child exited. Its pipe normally hits EOF at once; a lingering
    // grandchild is bounded the same way as a cancel.
    for (int waited = 0; waited < 2000 && ! run->readerDone.load(); waited += 10)
        juce::Thread::sleep (10);
    if (run->readerDone.load()) outputReader.join();
    else                        outputReader.detach();
    const juce::String output = run->readerDone.load() ? run->output : juce::String();

    const auto exitCode = process.getExitCode();
    if (exitCode != 0)
    {
        message = "Offline separator failed with exit " + juce::String ((int64) exitCode) + ": " + output.trim().substring (0, 240);
        tempDirectory.deleteRecursively();
        return false;
    }

    const std::array<juce::String, 4> expected { "drums.wav", "bass.wav", "music.wav", "vocals.wav" };

    // Demucs writes to a subdirectory: {output}/{model}/{trackname}/stem.wav
    // Flatten any such subdirectory structure up to tempDirectory root.
    {
        juce::Array<juce::File> topDirs;
        tempDirectory.findChildFiles (topDirs, juce::File::findDirectories, false);
        for (auto& modelDir : topDirs)
        {
            juce::Array<juce::File> trackDirs;
            modelDir.findChildFiles (trackDirs, juce::File::findDirectories, false);
            // Also handle the case where stems are directly inside modelDir (not nested)
            if (trackDirs.isEmpty())
                trackDirs.add (modelDir);
            for (auto& trackDir : trackDirs)
            {
                for (const auto& name : expected)
                {
                    auto src = trackDir.getChildFile (name);
                    if (src.existsAsFile() && ! tempDirectory.getChildFile (name).existsAsFile())
                        src.copyFileTo (tempDirectory.getChildFile (name));
                }
                // demucs 4-stem model uses "other.wav" instead of "music.wav"
                auto other = trackDir.getChildFile ("other.wav");
                if (other.existsAsFile() && ! tempDirectory.getChildFile ("music.wav").existsAsFile())
                    other.copyFileTo (tempDirectory.getChildFile ("music.wav"));
            }
        }
    }

    // Also handle other.wav at root level
    if (! tempDirectory.getChildFile ("music.wav").existsAsFile()
        && tempDirectory.getChildFile ("other.wav").existsAsFile())
        tempDirectory.getChildFile ("other.wav").copyFileTo (tempDirectory.getChildFile ("music.wav"));

    bool allReady = true;
    for (const auto& name : expected)
        allReady = allReady && tempDirectory.getChildFile (name).existsAsFile();

    if (! allReady)
    {
        message = "Offline separator finished but did not produce drums/bass/music/vocals WAVs.";
        tempDirectory.deleteRecursively();
        return false;
    }

    cacheDirectory.createDirectory();
    for (const auto& name : expected)
    {
        auto finalFile = cacheDirectory.getChildFile (name);
        finalFile.deleteFile();
        tempDirectory.getChildFile (name).moveFileTo (finalFile);
    }

    tempDirectory.deleteRecursively();
    message = "Offline separator generated cached stems.";
    return true;
#endif
}
