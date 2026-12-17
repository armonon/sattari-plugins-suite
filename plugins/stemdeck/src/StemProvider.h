#pragma once

#include <set>
#include <JuceHeader.h>
#include <array>
#include <functional>
#include <map>
#include <vector>
#include "DeckPlayer.h"
#include "RoadmapAdapters.h"
#include "NeuralStemEngine.h"
#include "AppleStemEngine.h"
#include "RealTimeStemSeparator.h"
#include <mutex>

// Background AI stem provider. Native Apple jobs publish immutable four-stem
// regions cooperatively; completed, versioned results are persisted on disk.
class StemProvider final : public StemRemovalAdapter
{
public:
    struct StemFile
    {
        int lane = DeckPlayer::fullMixStem;
        juce::File file;
        bool ready = false;
        juce::String status;
        juce::String contentFingerprint;
    };

    struct Result
    {
        juce::File sourceFile;
        juce::File cacheDirectory;
        std::array<StemFile, DeckPlayer::numStemLanes> stems;
        bool allCoreStemsReady = false;
        juce::String message;
        juce::String sourceFingerprint;
        juce::String backendIdentity;
    };

    struct Status
    {
        juce::File sourceFile;
        juce::File cacheDirectory;
        int readyCoreStems = 0;
        int totalCoreStems = 4;
        bool allCoreStemsReady = false;
        bool jobQueued = false;
        bool jobRunning = false;
        bool backendConfigured = false;
        bool hasPlayableRegions = false;
        juce::String headline;
        juce::String detail;
        float progress = 0.0f;
    };

    using Callback = std::function<void(Result)>;

    // Worker-thread, playhead-first publication. Native callbacks for all four
    // lanes share one immutable snapshot; uncovered regions remain explicitly
    // unavailable until the worker fills them. laneIndex is a DeckPlayer lane.
    using ProgressiveStemCallback =
        std::function<void (int laneIndex, std::shared_ptr<const DeckPlayer::LoadedAudio> partial)>;
    // Places a deck is likely to play next (hot cues, loop start), source samples.
    using FocusCallback = std::function<std::vector<int64_t>()>;

    StemProvider();
    ~StemProvider() override;

    // Stop accepting work and join every worker. MainPluginProcessor calls this
    // before draining its audio-analysis pool because a stem completion can enqueue
    // decoded-stem work there.
    void shutdown();
    void cancelPending();
    // Cancel just this deck/consumer; other decks sharing the track keep their job.
    void cancelConsumer (const juce::String& consumerId);
    // Fingerprint of every file in a model folder; empty when one cannot be read.
    static juce::String modelFingerprint (const juce::File& directory);
    bool supportsProgressivePlayback() const;

    juce::String getName() const override { return "StemDeck progressive cached StemProvider"; }
    bool isAvailable() const override { return true; }

    void setCacheRoot (const juce::File& root);
    juce::File getCacheRoot() const;
    void setSeparatorCommand (juce::String command);
    juce::String getSeparatorCommand() const;
    juce::File getCacheDirectoryForSource (const juce::File& sourceFile) const;

    void requestStemsAsync (const juce::File& sourceFile, Callback callback);
    // Restore an existing validated cache without starting separation on a miss.
    void requestCachedStemsAsync (const juce::File& sourceFile, Callback callback,
                                 juce::String consumerId = {});

    // Separates playhead-first and publishes immutable PCM regions as they finish.
    // Consumer IDs share one job per source and permit independent cancellation.
    void requestStemsStreamingAsync (const juce::File& sourceFile,
                                     juce::int64 playheadSample,
                                     ProgressiveStemCallback onProgressiveStem,
                                     Callback onComplete,
                                     std::function<int64_t()> currentPlayhead = {},
                                     juce::String consumerId = {},
                                     FocusCallback focusPoints = {});

    Result inspectCache (const juce::File& sourceFile) const;
    Status getStatusForSource (const juce::File& sourceFile) const;
    void reportLoadFailure (const juce::File& sourceFile);
    // `shouldCancel` is polled while waiting on the external separator. When it goes
    // true the child process is KILLED and the call returns false. Without this the
    // wait is bounded only by a 45-minute timeout, so a shutdown that joins the pool
    // would block for as long as the separation takes.
    static bool runSeparatorCommand (const juce::String& command, const juce::File& sourceFile,
                                     const juce::File& cacheDirectory, juce::String& message,
                                     const std::function<bool()>& shouldCancel = {});

    // On-device neural separation (ONNX Runtime). Writes the 4 core-stem WAVs into
    // cacheDirectory. Preferred over the CLI when a model is loaded. Returns false
    // (with message) so callers fall back to the demucs CLI.
    bool runNeuralSeparation (const juce::File& sourceFile, const juce::File& cacheDirectory,
                              juce::String& message, const std::function<bool()>& shouldCancel = {});

    // Streaming variant: separates playhead-first and calls onProgressiveStem with an
    // immutable per-lane snapshot as each segment lands, then writes the WAV cache so
    // the next load is instant. Returns false (with message) to fall back to the CLI.
    bool runNeuralSeparationStreaming (const juce::File& sourceFile, const juce::File& cacheDirectory,
                                       juce::int64 playheadSample,
                                       const ProgressiveStemCallback& onProgressiveStem, juce::String& message,
                                       const std::function<bool()>& shouldCancel = {},
                                       std::function<int64_t()> currentPlayhead = {},
                                       std::function<std::vector<int64_t>()> focusPoints = {});
    // Lazily loads the legacy ONNX model on the separation worker. Native Core ML
    // uses its own resident worker prewarm when the bundled model is configured.
    bool neuralAvailable();

    // Fast DSP tier (2026-12-12). While a track's neural stems are prepared, a
    // SpectralStemSeparator runs over the SOURCE file on its own worker, region
    // by region around each playhead, and its windows are published through the
    // same progressive path as the neural ones (merged into one buffer, neural
    // first). Nothing runs on the audio thread and no latency is added: the deck
    // plays these windows through its normal stem lanes. Off with
    // SATTARI_STEMDECK_FAST_STEMS=0.
    static SpectralStemSeparator::Tuning fastTierTuning();
    static int fastTierRegionFrames (double sampleRate);
    bool fastTierEnabled() const noexcept { return fastTierOn; }
    // While a take is captured, neural windows that arrive are held back (fast
    // windows still publish: they are a pure function of the source, so a replay
    // recomputes them). Released at the take's stop, like the analysis hold.
    void setNeuralHold (bool shouldHold);
    bool isNeuralHeld() const noexcept { return neuralHold.load(); }

private:
    class StemJob;
    class FastTierJob;
    struct FastTier;
    std::map<juce::String, std::shared_ptr<FastTier>> fastTiers;   // under statusLock
    juce::ThreadPool fastPool { 1 };
    bool fastTierOn = true;
    std::atomic<bool> neuralHold { false };

    struct JobControl { std::atomic<bool> cancelled { false }; bool cacheOnly = false; };
    struct Subscriber
    {
        juce::String consumerId;
        Callback complete;
        ProgressiveStemCallback progressive;
        std::function<int64_t()> playhead;
        std::shared_ptr<std::atomic<bool>> active;
        FocusCallback focus;
    };

    juce::File cacheRoot;
    juce::String separatorCommand;
    NeuralStemEngine neuralEngine;
    AppleStemEngine appleEngine;
    juce::File appleModelFile;
    bool appleConfigured = false; // resolved once at construction; safe for UI status polling
    // Set when Core ML could not run (model will not load, or a job failed before it
    // published anything). From then on this provider separates with ONNX. When only the
    // check of the model files failed, the next separation tries Core ML again.
    std::atomic<bool> nativeUnusable { false }, nativeRetries { false };
    juce::String appleModelIdentity; // worker-owned identity of the retained model
    bool appleModelVerified = false, appleModelCheckFailed = false; // worker-owned
    bool appleModelChangedWhileLoading = false;
    // Songs ONNX or the CLI separated meanwhile: their stems stay in that cache. statusLock.
    std::set<juce::String> separatedWithoutNative;
    juce::File neuralModelFile;
    juce::CriticalSection neuralLoadLock;
    bool neuralLoadAttempted = false;
    // Separation is deliberately serial. Two concurrent full-song neural/CLI jobs
    // multiply model RAM and CPU exactly while the user is trying to perform; the
    // playhead-first streaming path already provides the useful latency win.
    juce::ThreadPool pool { 1 };
    juce::CriticalSection lifecycleLock;
    bool shuttingDown = false;
    mutable juce::CriticalSection statusLock;
    std::map<juce::String, Status> statusByHash;
    std::map<juce::String, std::vector<Subscriber>> subscribers;
    std::map<juce::String, std::shared_ptr<JobControl>> activeJobs;
    std::map<juce::String, std::shared_ptr<std::atomic<bool>>> consumerTokens;
    mutable std::map<juce::String, juce::String> nativeCacheKeys;
    mutable std::map<juce::String, juce::String> sourceFingerprints;
    mutable std::map<juce::String, juce::String> nativeBackendIdentities;
    std::map<juce::String, std::array<std::shared_ptr<const DeckPlayer::LoadedAudio>, DeckPlayer::numStemLanes>> latestProgressive;
    std::shared_ptr<std::atomic<bool>> alive = std::make_shared<std::atomic<bool>> (true);
    std::shared_ptr<std::atomic<uint64_t>> callbackEpoch = std::make_shared<std::atomic<uint64_t>> (0);
    void publishProgressive (const juce::File&, const std::shared_ptr<JobControl>&, int, std::shared_ptr<const DeckPlayer::LoadedAudio>);
    std::shared_ptr<FastTier> fastTierFor (const juce::File&) const;
    void stopFastTier (const juce::String& key);                      // caller holds statusLock
    void deliverProgressive (const juce::File&, const std::shared_ptr<JobControl>&, int, std::shared_ptr<const DeckPlayer::LoadedAudio>);
    void publishFastTier (FastTier&);
    void completeRequest (Result result, const std::shared_ptr<JobControl>&);
    bool isCurrentJob (const juce::File&, const std::shared_ptr<JobControl>&) const;
    bool prepareAppleModel (juce::String&);
    bool resolveAppleModelIdentity (juce::String&);
    bool resolveNativeCache (const juce::File&, juce::String&, const std::function<bool()>&);
    bool validateNativeCacheContent (Result&, juce::String&, const std::function<bool()>&);
    bool commitNativeCache (const juce::File&, const juce::File&, juce::String&);
    void requestStemsInternal (const juce::File&, juce::int64, ProgressiveStemCallback, Callback,
                               std::function<int64_t()>, juce::String consumerId, bool cacheOnly,
                               FocusCallback focus = {});
    std::vector<int64_t> currentPlayheads (const juce::File&, int64_t fallback) const;
    // Hot cues and loop starts of every deck on this source, in source samples.
    std::vector<int64_t> currentFocusPoints (const juce::File&) const;
    void markNativeUnusable (const juce::String& why, bool retryNextTime);
    void retryNativeIfAllowed();
    bool usesNativeCache (const juce::File&) const;
    bool backendConfigured() const;

    static juce::String hashForFile (const juce::File& sourceFile);
    static juce::String laneCacheName (int lane);
    static bool isCoreStemLane (int lane) noexcept;
    static int readyCoreStemCount (const Result& result) noexcept;
    static Status statusFromResult (const Result& result, bool queued, bool running, bool backendConfigured, const juce::String& detailOverride = {});
    static juce::var resultToManifest (const Result& result);
    static juce::var statusToManifest (const Status& status);
    void updateStatus (const juce::File& sourceFile, const Status& status);
    void writeManifest (const Result& result) const;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (StemProvider)
};
