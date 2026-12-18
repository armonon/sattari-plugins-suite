#include "LargeAudioBuffer.h"
#include "StemProvider.h"
#include "AppleStemSupport.h"
#include <thread>
#include <atomic>
#include <limits>
#include <algorithm>
#include <cerrno>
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
        // File names are left out, and must stay out: this fingerprint is part of the stem
        // cache key. Until 2026-12-17 the name was read after it was freed. macOS clears freed
        // memory, so it counted as empty, except when another thread had reused it: then the
        // app took the model for changed and switched AI stems off.
        const auto size = file.getSize();
        constexpr uint64_t nameBytes = 0;
        digest.append (&nameBytes, sizeof (nameBytes));
        digest.append (&size, sizeof (size));
        if (! appendFile (digest, file, {})) return {};
    }
    return digest.finish();
}

// A read can fail for a moment on a busy Mac. That is not a changed model.
juce::String steadyModelHash (const juce::File& directory)
{
    for (int attempt = 0; attempt < 5; ++attempt)
    {
        errno = 0;
        if (const auto hash = modelContentHash (directory); hash.isNotEmpty()) return hash;
        const juce::String why (std::strerror (errno));
        juce::Logger::writeToLog ("StemDeck: could not read the native stem model (" + why + "), trying again.");
        juce::Thread::sleep (100 << attempt);
    }
    return {};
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
        if (! started && ! cacheOnly) provider.retryNativeIfAllowed();
        started = true;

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
                                                              [this] { return cancelled(); }, currentPlayhead,
                                                              [this] { return provider.currentFocusPoints (sourceFile); })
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
            {
                {
                    const juce::ScopedLock lock (provider.statusLock);
                    provider.separatedWithoutNative.insert (hashForFile (sourceFile));
                }
                result = provider.inspectCache (sourceFile);
            }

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
            if (! (cacheOnly ? provider.resolveAppleModelIdentity (message) : provider.prepareAppleModel (message)))
                return cacheOnly ? failNative (message) : fallBackToOnnx (message, provider.appleModelCheckFailed);
            if (! provider.resolveNativeCache (sourceFile, message, [this] { return cancelled(); }))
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
            if (! nativeJob) return fallBackToOnnx (message);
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
                // The next 6 s are ready: hot cues and loop starts next, each region
                // computed once (a region already on disk is not asked for again).
                if (cursor > ahead)
                    for (const auto focus : provider.currentFocusPoints (sourceFile))
                    {
                        const auto frame = juce::jlimit<int64_t> (0, totalNativeFrames - 1,
                            (int64_t) std::llround ((double) focus * 44100.0 / sourceSampleRate));
                        if (std::none_of (nativeSeen.begin(), nativeSeen.end(),
                                          [frame] (const auto& r) { return frame >= r.first && frame < r.second; }))
                        { priority = frame; break; }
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
        // Core ML failing before anything was published: separate with ONNX instead.
        // After a publication the deck already plays native regions (direct mode),
        // so a late failure stays a failure, with retry.
        if (state == AppleStemEngine::StepResult::failed)
            return nativeSeen.empty() ? fallBackToOnnx (message) : failNative (message);
        if (state != AppleStemEngine::StepResult::complete)
            return jobNeedsRunningAgain; // JUCE rotates this job to the end of the serial queue.

        nativeJob.reset();
        if (! provider.commitNativeCache (sourceFile, stagingDirectory, message)) return failNative (message);
        auto result = provider.inspectCache (sourceFile);
        result.message = result.allCoreStemsReady ? "Native four-stem preparation complete; cached for reuse." : message;
        provider.completeRequest (std::move (result), control);
        return jobHasFinished;
    }

    JobStatus fallBackToOnnx (const juce::String& message, bool retryNextTime = false)
    {
        if (cancelled()) return jobHasFinished;
        nativeJob.reset();
        if (stagingDirectory.isDirectory()) stagingDirectory.deleteRecursively();
        stagingDirectory = juce::File();
        provider.markNativeUnusable (message, retryNextTime);
        if (! provider.neuralAvailable() && provider.getSeparatorCommand().trim().isEmpty())
            return failNative (message);
        return runJob();   // supportsProgressivePlayback() is false now: the ONNX path runs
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
        if (std::none_of (nativeSeen.begin(), nativeSeen.end(), [&] (const auto& r) { return r.first == region.startFrame; }))
            nativeSeen.emplace_back (region.startFrame, region.startFrame + region.frameCount);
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
            stemdeck::largebuf::allocate (audio, window->stemPages[(size_t) stem], 2, region.frameCount);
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
    std::vector<std::pair<int64_t, int64_t>> nativeSeen;   // [start, end) of regions computed, 44.1 kHz frames
    juce::File stagingDirectory;
    double sourceSampleRate = 44100.0;
    std::shared_ptr<ProgressiveStemBuffer> prepared;
    int64_t totalNativeFrames = 0;
    size_t nextConsumer = 0;
    bool cacheOnly = false, started = false;
    juce::String nativePublicationFailure;
};

// ── Fast DSP tier ────────────────────────────────────────────────────────────

struct StemProvider::FastTier
{
    juce::File source;
    std::shared_ptr<JobControl> job;
    juce::int64 playhead = 0;
    double rate = 44100.0;
    juce::int64 total = 0;
    std::atomic<bool> stop { false };

    std::mutex lock;          // the fields below
    std::vector<std::shared_ptr<const ProgressiveStemBuffer::Window>> fast;
    std::shared_ptr<const ProgressiveStemBuffer> neural;   // latest neural publication, if any
    std::shared_ptr<const ProgressiveStemBuffer> heldNeural; // arrived during a take; applied at its stop
    std::array<std::shared_ptr<const DeckPlayer::LoadedAudio>, DeckPlayer::numStemLanes> pendingNeural;
    std::unique_ptr<Result> completed;                       // the job ended during a take; delivered at its stop
    std::mutex deliver;       // one four-lane publication at a time, neural or fast

    // Neural windows at another rate than the file (native 44.1 kHz over a 48 kHz song)
    // leave no room for fast windows under them: see merged().
    bool neuralReplacesFast() const { return neural != nullptr && std::abs (neural->sampleRate - rate) > 0.01; }

    // A buffer holding the latest neural windows and the fast windows under them.
    std::shared_ptr<const ProgressiveStemBuffer> merged()
    {
        auto next = std::make_shared<ProgressiveStemBuffer>();
        next->sampleRate = rate;
        next->fastTier = true;
        if (neural != nullptr)
        {
            next->directStemPlayback = neural->directStemPlayback;
            next->windows = neural->windows;
            if (neuralReplacesFast())   // e.g. native 44.1 kHz over a 48 kHz file
            {
                next->sampleRate = neural->sampleRate;
                next->fastTier = false;
                next->finalise();
                return next;
            }
        }
        next->windows.insert (next->windows.end(), fast.begin(), fast.end());
        next->finalise();
        return next;
    }
};

SpectralStemSeparator::Tuning StemProvider::fastTierTuning()
{
    return {};   // the defaults are the graded setting; DeckPlayer's offline fill uses the same
}

int StemProvider::fastTierRegionFrames (double sampleRate)
{
    return SpectralStemSeparator::tierRegionFrames (sampleRate);
}

class StemProvider::FastTierJob final : public juce::ThreadPoolJob
{
public:
    FastTierJob (StemProvider& owner, std::shared_ptr<FastTier> t)
        : ThreadPoolJob ("StemDeck fast stem tier"), provider (owner), tier (std::move (t)) {}

    // One region per call, then back of the queue: one worker serves every channel, so
    // a song whose separation takes minutes must not keep the others waiting.
    JobStatus runJob() override
    {
        if (reader == nullptr)
        {
            juce::AudioFormatManager formats;
            formats.registerBasicFormats();
            reader.reset (formats.createReaderFor (tier->source));
            if (reader == nullptr || reader->sampleRate <= 0.0 || reader->lengthInSamples <= 0) return jobHasFinished;
            tier->rate = reader->sampleRate;
            tier->total = reader->lengthInSamples;
        }
        const auto tuning = StemProvider::fastTierTuning();
        const int region = StemProvider::fastTierRegionFrames (tier->rate);
        const juce::int64 regions = (tier->total + region - 1) / region;
        auto read = [&] (float* l, float* r, juce::int64 start, int n)
        {
            float* channels[2] { l, r };
            juce::AudioBuffer<float> view (channels, 2, n);
            reader->read (&view, 0, n, start, true, true);
        };
        auto stopped = [this] { return shouldExit() || tier->stop.load() || ! provider.isCurrentJob (tier->source, tier->job); };

        if (stopped()) return jobHasFinished;
        // Next region: the one under each playhead, then up to six ahead, then
        // one behind, taking the playheads in turn.
        const auto positions = provider.currentPlayheads (tier->source, tier->playhead);
        const auto focusPoints = provider.currentFocusPoints (tier->source);
        juce::int64 next = -1;
        {
            std::lock_guard<std::mutex> g (tier->lock);
            auto have = [&] (juce::int64 k)
            {
                for (const auto& w : tier->fast) if (w->start == k * region) return true;
                return false;
            };
            // Under the playhead and the next region, then hot cues and loop
            // starts, then up to six ahead, then one behind.
            auto pick = [&] (int step)
            {
                for (auto p : positions)
                {
                    const auto k = juce::jlimit<juce::int64> (0, regions - 1, p / region) + (step < 7 ? step : -1);
                    if (k >= 0 && k < regions && ! have (k)) { next = k; return; }
                }
            };
            pick (0);
            if (next < 0) pick (1);
            if (next < 0)
                for (const auto focus : focusPoints)
                    if (const auto k = juce::jlimit<juce::int64> (0, regions - 1, focus / region); ! have (k)) { next = k; break; }
            for (int step = 2; step < 8 && next < 0; ++step) pick (step);
        }
        if (next < 0) { juce::Thread::sleep (10); return jobNeedsRunningAgain; }

        const auto start = next * region;
        const int length = (int) juce::jmin<juce::int64> (region, tier->total - start);
        auto window = std::make_shared<ProgressiveStemBuffer::Window>();
        window->start = start;
        window->fast = true;
        if (! SpectralStemSeparator::renderRegion (tuning, tier->rate, read, tier->total, start, length,
                                                  window->stems, stopped))
            return jobHasFinished;
        window->publishedMs = juce::Time::getMillisecondCounterHiRes();
        {
            std::lock_guard<std::mutex> g (tier->lock);
            tier->fast.push_back (window);
            // Keep the regions nearest the playheads (current and ahead first).
            auto score = [&] (const auto& w)
            {
                double best = 1.0e18;
                for (auto p : positions)
                {
                    const double d = (double) (w->start - (p / region) * region) / region;
                    best = juce::jmin (best, d >= 0 ? d : 100.0 - d);
                }
                return best;
            };
            std::stable_sort (tier->fast.begin(), tier->fast.end(), [&] (const auto& a, const auto& b) { return score (a) < score (b); });
            const auto cap = juce::jlimit<size_t> (ProgressiveStemBuffer::maxFastWindows, 32,
                                                   positions.size() * ProgressiveStemBuffer::maxFastWindows);
            if (tier->fast.size() > cap) tier->fast.resize (cap);
        }
        provider.publishFastTier (*tier);
        return jobNeedsRunningAgain;
    }

private:
    StemProvider& provider;
    std::shared_ptr<FastTier> tier;
    std::unique_ptr<juce::AudioFormatReader> reader;
};

StemProvider::StemProvider()
{
    fastTierOn = juce::SystemStats::getEnvironmentVariable ("SATTARI_STEMDECK_FAST_STEMS", "1") != "0";
    appleModelFile = AppleStemEngine::defaultModelFile();
    appleConfigured = AppleStemEngine::isCompiledIn() && appleModelFile.isDirectory();
    if (AppleStemEngine::isCompiledIn() && ! stemdeck::nativeStemsSupportedHere())
        juce::Logger::writeToLog ("StemDeck: native Core ML stems are off on this Mac, falling back.");
    // SATTARI_STEMDECK_STEM_CACHE: tests separate into a sandbox, not the user's cache.
    if (const auto root = juce::SystemStats::getEnvironmentVariable ("SATTARI_STEMDECK_STEM_CACHE", {}).trim();
        root.isNotEmpty() && juce::File::isAbsolutePath (root))
        setCacheRoot (juce::File (root));
    else
        setCacheRoot (juce::File::getSpecialLocation (juce::File::userApplicationDataDirectory)
                        .getChildFile ("Sattari")
                        .getChildFile ("StemDeck")
                        .getChildFile ("StemCache"));
#if ! JUCE_IOS
    separatorCommand = juce::SystemStats::getEnvironmentVariable ("SATTARI_STEMDECK_SEPARATOR_CMD", {});
    // "none": no command and no search for one, as on a Mac without demucs (tests).
    const bool noCommand = separatorCommand.trim().equalsIgnoreCase ("none");
    if (noCommand) separatorCommand.clear();
    if (! noCommand && separatorCommand.trim().isEmpty())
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
    if (! noCommand && separatorCommand.trim().isEmpty())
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
    return appleConfigured && ! nativeUnusable.load();
}

juce::String StemProvider::modelFingerprint (const juce::File& directory) { return modelContentHash (directory); }

bool StemProvider::usesNativeCache (const juce::File& source) const
{
    if (! supportsProgressivePlayback()) return false;
    const juce::ScopedLock lock (statusLock);
    return separatedWithoutNative.count (hashForFile (source)) == 0;
}

bool StemProvider::prepareAppleModel (juce::String& message)
{
    if (! resolveAppleModelIdentity (message)) return false;
    if (! alive->load()) { message = "Native preparation cancelled during shutdown."; return false; }
    if (! appleEngine.prepare (appleModelFile, message)) return false;
    if (! appleModelVerified)
    {
        const auto same = [this] (const juce::String& hash) { return appleModelIdentity == AppleStemEngine::backendIdentity() + ":" + hash; };
        const auto afterLoad = steadyModelHash (appleModelFile);
        const auto again = afterLoad.isEmpty() || same (afterLoad) ? afterLoad : steadyModelHash (appleModelFile);
        // Only a model that reads the same twice, and not as before, has changed. Any other
        // mismatch is a failed check, and the next separation checks again.
        appleModelCheckFailed = again.isEmpty() || (! same (again) && again != afterLoad);
        if (appleModelCheckFailed) { message = "The native stem model could not be read."; return false; }
        if (! same (again))
        {
            appleModelChangedWhileLoading = true;
            message = "The native model changed while it was loading; restart after the model update finishes.";
            return false;
        }
        appleModelVerified = true;
    }
    return true;
}

bool StemProvider::resolveAppleModelIdentity (juce::String& message)
{
    appleModelCheckFailed = false;
    if (appleModelChangedWhileLoading)
    {
        message = "The native model changed while it was loading; restart after the model update finishes.";
        return false;
    }
    if (appleModelIdentity.isEmpty())
    {
        const auto fingerprint = steadyModelHash (appleModelFile);
        appleModelCheckFailed = fingerprint.isEmpty();
        if (appleModelCheckFailed) { message = "Could not fingerprint the native stem model."; return false; }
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

std::vector<int64_t> StemProvider::currentFocusPoints (const juce::File& source) const
{
    std::vector<FocusCallback> probes;
    {
        const juce::ScopedLock lock (statusLock);
        const auto it = subscribers.find (hashForFile (source));
        if (it != subscribers.end())
            for (const auto& subscriber : it->second)
                if (subscriber.active->load() && subscriber.focus) probes.push_back (subscriber.focus);
    }
    std::vector<int64_t> points;
    for (auto& probe : probes)
    {
        try { for (const auto p : probe()) if (p >= 0) points.push_back (p); }
        catch (...) {}
    }
    return points;
}

void StemProvider::retryNativeIfAllowed()
{
    // Worker only, before a separation starts: a job under way never changes engine here.
    if (! nativeRetries.load()) return;
    nativeUnusable.store (false);
    nativeRetries.store (false);
    juce::Logger::writeToLog ("StemDeck: trying the native Core ML stems again.");
}

void StemProvider::markNativeUnusable (const juce::String& why, bool retryNextTime)
{
    nativeRetries.store (retryNextTime);
    if (nativeUnusable.exchange (true)) return;
    DBG ("StemDeck: native Core ML stems unavailable, falling back: " + why);
    juce::Logger::writeToLog ("StemDeck: native Core ML stems unavailable, falling back: " + why);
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
    {
        const juce::ScopedLock lock (statusLock);
        for (auto& [key, tier] : fastTiers) { juce::ignoreUnused (key); tier->stop.store (true); }
        fastTiers.clear();
    }
    fastPool.removeAllJobs (true, -1);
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
    for (auto& [key, tier] : fastTiers) { juce::ignoreUnused (key); tier->stop.store (true); }
    fastTiers.clear();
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
            stopFastTier (it->first);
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
                                                 std::function<int64_t()> currentPlayhead,
                                                 std::function<std::vector<int64_t>()> focusPoints)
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
    std::array<std::shared_ptr<void>, 4> accPages;   // full-length: on pages of their own (zeroed)
    for (size_t s = 0; s < acc.size(); ++s) stemdeck::largebuf::allocate (acc[s], accPages[s], 2, juce::jmax (1, len));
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
        for (int s = 0; s < 4; ++s)
        {
            auto& dst = window->stems[(size_t) s];
            stemdeck::largebuf::allocate (dst, window->stemPages[(size_t) s], segs[s]->getNumChannels(), segs[s]->getNumSamples());
            for (int c = 0; c < segs[s]->getNumChannels(); ++c) dst.copyFrom (c, 0, *segs[s], c, 0, segs[s]->getNumSamples());
        }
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
                                          shouldCancel, std::move (currentPlayhead), std::move (focusPoints)))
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
    if (usesNativeCache (sourceFile))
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
    separatedWithoutNative.erase (request);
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
                                               juce::String consumerId,
                                               FocusCallback focusPoints)
{
    requestStemsInternal (sourceFile, playheadSample, std::move (onProgressiveStem), std::move (onComplete),
                          std::move (currentPlayhead), std::move (consumerId), false, std::move (focusPoints));
}

void StemProvider::requestStemsInternal (const juce::File& sourceFile, juce::int64 playheadSample,
                                        ProgressiveStemCallback onProgressiveStem, Callback onComplete,
                                        std::function<int64_t()> currentPlayhead, juce::String consumerId, bool cacheOnly,
                                        FocusCallback focus)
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
        std::move (onProgressiveStem), currentPlayhead, token, std::move (focus) });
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
    if (! cacheOnly && progressive && fastTierOn)
    {
        stopFastTier (key);
        auto tier = std::make_shared<FastTier>();
        tier->source = sourceFile;
        tier->job = job;
        tier->playhead = playheadSample;
        fastTiers[key] = tier;
        fastPool.addJob (new FastTierJob (*this, std::move (tier)), true);
    }
    ProgressiveStemCallback publish;
    if (progressive || supportsProgressivePlayback())
        publish = [this, sourceFile, job] (int lane, std::shared_ptr<const DeckPlayer::LoadedAudio> audio)
        { publishProgressive (sourceFile, job, lane, std::move (audio)); };
    pool.addJob (new StemJob (*this, sourceFile, job, playheadSample, std::move (publish), std::move (currentPlayhead), cacheOnly), true);
}

std::shared_ptr<StemProvider::FastTier> StemProvider::fastTierFor (const juce::File& file) const
{
    const juce::ScopedLock lock (statusLock);
    const auto it = fastTiers.find (hashForFile (file));
    return it != fastTiers.end() ? it->second : nullptr;
}

void StemProvider::stopFastTier (const juce::String& key)
{
    const auto it = fastTiers.find (key);
    if (it == fastTiers.end()) return;
    it->second->stop.store (true);
    fastTiers.erase (it);
}

void StemProvider::publishFastTier (FastTier& tier)
{
    std::lock_guard<std::mutex> d (tier.deliver);
    std::shared_ptr<const ProgressiveStemBuffer> buffer;
    {
        std::lock_guard<std::mutex> g (tier.lock);
        buffer = tier.merged();
    }
    constexpr int lanes[] { DeckPlayer::drumsStem, DeckPlayer::bassStem, DeckPlayer::musicStem, DeckPlayer::vocalsStem };
    for (int stem = 0; stem < 4; ++stem)
    {
        auto audio = std::make_shared<DeckPlayer::LoadedAudio>();
        audio->audio.setSize (2, 1); audio->audio.clear();
        audio->logicalLengthSamples = buffer->directStemPlayback && std::abs (buffer->sampleRate - tier.rate) > 0.01
            ? (juce::int64) std::llround ((double) tier.total * buffer->sampleRate / tier.rate) : tier.total;
        audio->sourceSampleRate = buffer->sampleRate;
        audio->progressive = buffer;
        audio->progressiveStem = stem;
        audio->displayName = DeckPlayer::stemLaneLabel (lanes[stem]);
        deliverProgressive (tier.source, tier.job, lanes[stem], std::move (audio));
    }
}

void StemProvider::publishProgressive (const juce::File& file, const std::shared_ptr<JobControl>& job, int lane,
                                      std::shared_ptr<const DeckPlayer::LoadedAudio> audio)
{
    const auto tier = fastTierFor (file);
    if (tier == nullptr || audio == nullptr || audio->progressive == nullptr
        || lane < DeckPlayer::drumsStem || lane > DeckPlayer::vocalsStem)
    {
        deliverProgressive (file, job, lane, std::move (audio));
        return;
    }
    // Neural paths publish drums, bass, music, vocals in turn. Collect them and
    // deliver the four merged lanes together, so a fast publication on the other
    // worker can never interleave with them.
    {
        std::lock_guard<std::mutex> g (tier->lock);
        tier->pendingNeural[(size_t) lane] = std::move (audio);
        if (lane != DeckPlayer::vocalsStem) return;
    }
    // The hold is read under the deliver lock: setNeuralHold (true) takes that lock
    // too, so once it returns no neural delivery is still under way.
    std::lock_guard<std::mutex> d (tier->deliver);
    const auto onlyNeural = [&] { std::lock_guard<std::mutex> g (tier->lock); return tier->neuralReplacesFast(); };
    if (neuralHold.load() && ! onlyNeural())   // with nothing under them, holding the next ones would silence the deck
    {
        std::lock_guard<std::mutex> g (tier->lock);
        tier->heldNeural = tier->pendingNeural[(size_t) DeckPlayer::vocalsStem]->progressive;
        tier->pendingNeural = {};
        return;
    }
    std::array<std::shared_ptr<const DeckPlayer::LoadedAudio>, DeckPlayer::numStemLanes> lanes;
    std::shared_ptr<const ProgressiveStemBuffer> buffer;
    {
        std::lock_guard<std::mutex> g (tier->lock);
        lanes = tier->pendingNeural;
        tier->pendingNeural = {};
        tier->neural = lanes[(size_t) DeckPlayer::vocalsStem]->progressive;
        buffer = tier->merged();
    }
    for (int l = DeckPlayer::drumsStem; l <= DeckPlayer::vocalsStem; ++l)
    {
        if (lanes[(size_t) l] == nullptr) continue;
        auto copy = std::make_shared<DeckPlayer::LoadedAudio> (*lanes[(size_t) l]);
        copy->progressive = buffer;
        deliverProgressive (file, job, l, std::move (copy));
    }
}

void StemProvider::setNeuralHold (bool shouldHold)
{
    // Called at 30 Hz with the current answer: act only when it changes.
    const bool wasHeld = neuralHold.exchange (shouldHold);
    if (wasHeld == shouldHold) return;
    std::vector<std::shared_ptr<FastTier>> tiers;
    {
        const juce::ScopedLock lock (statusLock);
        for (auto& [key, tier] : fastTiers) { juce::ignoreUnused (key); tiers.push_back (tier); }
    }
    if (shouldHold)
    {
        // Wait out any neural delivery that read the hold before it was set.
        for (auto& tier : tiers) std::lock_guard<std::mutex> d (tier->deliver);
        return;
    }
    // Republish every tier: held neural windows join now, and so does anything the
    // processor turned away during the take.
    for (auto& tier : tiers)
    {
        {
            std::lock_guard<std::mutex> g (tier->lock);
            if (tier->heldNeural != nullptr) tier->neural = std::move (tier->heldNeural);
        }
        publishFastTier (*tier);
        std::unique_ptr<Result> completed;
        {
            std::lock_guard<std::mutex> g (tier->lock);
            completed = std::move (tier->completed);
        }
        if (completed != nullptr) completeRequest (std::move (*completed), tier->job);
    }
}

void StemProvider::deliverProgressive (const juce::File& file, const std::shared_ptr<JobControl>& job, int lane,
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
    return supportsProgressivePlayback() || nativeRetries.load() || (NeuralStemEngine::isCompiledIn() && neuralModelFile.existsAsFile())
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
    // No separator on this Mac at all (an ONNX-less build on Intel, no models): the fast
    // stems are the stems. Keep the request open so they follow the playhead until the
    // song is replaced or cancelled; nothing better is coming.
    if (const auto tier = fastTierFor (result.sourceFile); tier != nullptr && tier->job == job
        && ! result.allCoreStemsReady && ! backendConfigured())
    {
        const juce::ScopedLock lock (statusLock);
        if (isCurrentJob (result.sourceFile, job))
            statusByHash[hashForFile (result.sourceFile)] = statusFromResult (result, false, false, false,
                "Quick stems. AI stems are not available on this Mac.");
        return;
    }
    // Finishing (or failing) stops the fast tier, but a take keeps playing it: the new
    // stems only land at its stop. So during a take the result waits too, or the deck
    // would run out of stems and go silent wherever a stem is cut.
    if (const auto tier = fastTierFor (result.sourceFile); tier != nullptr && tier->job == job)
    {
        std::lock_guard<std::mutex> g (tier->lock);   // setNeuralHold (false) looks under this lock
        if (neuralHold.load() && ! tier->stop.load())
        {
            tier->completed = std::make_unique<Result> (std::move (result));
            return;
        }
    }
    std::vector<Subscriber> callbacks;
    {
        const juce::ScopedLock lock (statusLock);
        if (! isCurrentJob (result.sourceFile, job)) return;
        const auto key = hashForFile (result.sourceFile);
        activeJobs.erase (key);
        latestProgressive.erase (key);
        stopFastTier (key);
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

    const bool native = usesNativeCache (sourceFile);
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
        {
            auto status = found->second;
            status.backendConfigured = backendConfigured();   // may have changed since: markNativeUnusable
            return status;
        }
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
