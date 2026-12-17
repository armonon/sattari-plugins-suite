#include "AppleStemEngine.h"
#include "AppleStemSupport.h"
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <limits>
#include <utility>

#ifndef SATTARI_STEMDECK_HAS_COREML
 #define SATTARI_STEMDECK_HAS_COREML 0
#endif
// A universal Mac build defines it for both slices, but Swift has no Float16 on Intel
// Macs, so the engine library is arm64 only.
#if SATTARI_STEMDECK_HAS_COREML && JUCE_MAC && ! defined (__aarch64__)
 #undef SATTARI_STEMDECK_HAS_COREML
 #define SATTARI_STEMDECK_HAS_COREML 0
#endif

#if SATTARI_STEMDECK_HAS_COREML
extern "C"
{
    using AppleStemCancelFn = int32_t (*) (void*);
    using AppleStemProgressFn = void (*) (void*, double);
    using AppleStemPlayheadFn = int64_t (*) (void*);
    using AppleStemRegionFn = int32_t (*) (void*, int32_t, int64_t, int32_t, double, int64_t,
                                         const char*, const char*, const char*, const char*, double);
    int32_t stemdeck_apple_default_model_path (char*, int32_t);
    void* stemdeck_apple_create (const char*, int32_t, char*, int32_t);
    void stemdeck_apple_destroy (void*);
    int32_t stemdeck_apple_separate (void*, const char*, const char*, void*,
                                    AppleStemRegionFn, AppleStemProgressFn,
                                    AppleStemCancelFn, AppleStemPlayheadFn, char*, int32_t);
    void* stemdeck_apple_begin_job (void*, const char*, const char*, void*, AppleStemCancelFn, char*, int32_t);
    int32_t stemdeck_apple_step_job (void*, int64_t, void*, AppleStemRegionFn, AppleStemProgressFn,
                                   AppleStemCancelFn, char*, int32_t);
    void stemdeck_apple_destroy_job (void*);
}
#endif

struct AppleStemEngine::Impl
{
    std::atomic<bool> available { false };
    std::atomic<uint64_t> cancellationGeneration { 0 };
    std::atomic<bool> busy { false };
    juce::File loadedModel;
#if SATTARI_STEMDECK_HAS_COREML
    void* handle = nullptr;
    ~Impl()
    {
        jassert (! busy.load (std::memory_order_acquire));
        if (handle != nullptr) stemdeck_apple_destroy (handle);
    }

    struct Callbacks
    {
        const RegionCallback& region;
        const std::function<void (float)>& progress;
        const std::function<bool()>& cancel;
        const std::function<int64_t()>& playhead;
        juce::String failure;

        static int32_t shouldStop (void* context) noexcept
        {
            auto& self = *static_cast<Callbacks*> (context);
            if (self.failure.isNotEmpty()) return 1;
            try { return self.cancel && self.cancel() ? 1 : 0; }
            catch (...) { self.failure = "The separation cancellation callback failed."; return 1; }
        }

        static void reportProgress (void* context, double progress) noexcept
        {
            auto& self = *static_cast<Callbacks*> (context);
            if (shouldStop (context) != 0) return;
            try
            {
                if (self.progress) self.progress ((float) juce::jlimit (0.0, 1.0, progress));
            }
            catch (...) { self.failure = "The separation progress callback failed."; }
        }

        static int64_t currentPosition (void* context) noexcept
        {
            auto& self = *static_cast<Callbacks*> (context);
            try { return self.playhead ? juce::jmax<int64_t> (0, self.playhead()) : 0; }
            catch (...) { self.failure = "The separation playhead callback failed."; return 0; }
        }

        static int32_t publish (void* context, int32_t index, int64_t start, int32_t count,
                                double rate, int64_t total, const char* drums, const char* bass,
                                const char* music, const char* vocals, double elapsed) noexcept
        {
            auto& self = *static_cast<Callbacks*> (context);
            if (shouldStop (context) != 0) return 0;
            try
            {
                if (index < 0 || start < 0 || count <= 0 || count > 343980
                    || start > std::numeric_limits<int64_t>::max() - count || total < start + count
                    || rate != 44100.0 || ! std::isfinite (elapsed) || elapsed < 0
                    || drums == nullptr || bass == nullptr || music == nullptr || vocals == nullptr)
                {
                    self.failure = "Native separation returned an invalid four-stem region.";
                    return 0;
                }
                Region region;
                region.index = index; region.startFrame = start; region.frameCount = count;
                region.sampleRate = rate; region.totalFrames = total; region.elapsedSeconds = elapsed;
                region.files = { juce::File (juce::String::fromUTF8 (drums)), juce::File (juce::String::fromUTF8 (bass)),
                                 juce::File (juce::String::fromUTF8 (music)), juce::File (juce::String::fromUTF8 (vocals)) };
                if (self.region && ! self.region (region))
                {
                    self.failure = "The four-stem region consumer stopped preparation.";
                    return 0;
                }
                return 1;
            }
            catch (const std::exception& error) { self.failure = "Four-stem delivery failed: " + juce::String (error.what()); }
            catch (...) { self.failure = "Four-stem delivery failed."; }
            return 0;
        }
    };
#endif
};

struct AppleStemEngine::Job::State
{
    explicit State (AppleStemEngine::Impl& engine, std::function<bool()> cancellation)
        : owner (engine), shouldCancel (std::move (cancellation)),
          generation (engine.cancellationGeneration.load (std::memory_order_acquire)) {}
    AppleStemEngine::Impl& owner;
    std::function<bool()> shouldCancel;
    const uint64_t generation;
    std::atomic<bool> cancelled { false };
    std::atomic<bool> complete { false };
    juce::String failure;
#if SATTARI_STEMDECK_HAS_COREML
    void* handle = nullptr;
    ~State() { if (handle != nullptr) stemdeck_apple_destroy_job (handle); }
    static int32_t shouldStop (void* context) noexcept
    {
        auto& self = *static_cast<State*> (context);
        if (self.cancelled.load (std::memory_order_acquire)
            || self.owner.cancellationGeneration.load (std::memory_order_acquire) != self.generation
            || self.failure.isNotEmpty()) return 1;
        try { return self.shouldCancel && self.shouldCancel() ? 1 : 0; }
        catch (...) { self.failure = "The separation cancellation callback failed."; return 1; }
    }
#endif
};

namespace
{
struct WorkerOperation
{
    explicit WorkerOperation (std::atomic<bool>& flag) : busy (flag), acquired (! busy.exchange (true)) {}
    ~WorkerOperation() { if (acquired) busy.store (false, std::memory_order_release); }
    std::atomic<bool>& busy;
    const bool acquired;
};
}

AppleStemEngine::AppleStemEngine() : impl (std::make_unique<Impl>()) {}
AppleStemEngine::~AppleStemEngine() = default;
AppleStemEngine::Job::Job (std::unique_ptr<State> value) : state (std::move (value)) {}
AppleStemEngine::Job::~Job() = default;

void AppleStemEngine::Job::cancelPending() noexcept
{
    state->cancelled.store (true, std::memory_order_release);
}

bool AppleStemEngine::Job::isComplete() const noexcept
{
    return state->complete.load (std::memory_order_acquire);
}

AppleStemEngine::StepResult AppleStemEngine::Job::step (
    int64_t priorityFrame, const RegionCallback& onRegion,
    const std::function<void (float)>& onProgress, juce::String& message)
{
#if SATTARI_STEMDECK_HAS_COREML
    WorkerOperation operation (state->owner.busy);
    if (! operation.acquired) { message = "The native separator is already processing a region."; return StepResult::failed; }
    if (isComplete()) { message = "Four stems prepared locally with native Core ML."; return StepResult::complete; }
    if (state->handle == nullptr) { message = "Native separation job is unavailable."; return StepResult::failed; }
    const std::function<bool()> cancel = [this] { return State::shouldStop (state.get()) != 0; };
    const std::function<int64_t()> unusedPosition;
    Impl::Callbacks callbacks { onRegion, onProgress, cancel, unusedPosition, {} };
    std::array<char, 2048> error {};
    const auto result = stemdeck_apple_step_job (state->handle, priorityFrame, &callbacks,
        onRegion ? &Impl::Callbacks::publish : nullptr, onProgress ? &Impl::Callbacks::reportProgress : nullptr,
        &Impl::Callbacks::shouldStop, error.data(), (int32_t) error.size());
    if (state->failure.isNotEmpty()) { message = state->failure; return StepResult::failed; }
    if (callbacks.failure.isNotEmpty()) { message = callbacks.failure; return StepResult::failed; }
    if (result == 2)
    {
        state->complete.store (true, std::memory_order_release);
        message = "Four stems prepared locally with native Core ML.";
        return StepResult::complete;
    }
    if (result == 1) { message = "Preparing four stems ahead of playback."; return StepResult::producedRegion; }
    message = error[0] != '\0' ? juce::String::fromUTF8 (error.data()) : "Native region preparation failed.";
    return result == -1 ? StepResult::cancelled : StepResult::failed;
#else
    juce::ignoreUnused (priorityFrame, onRegion, onProgress);
    message = "Native Core ML separation is not included in this build.";
    return StepResult::failed;
#endif
}

std::unique_ptr<AppleStemEngine::Job> AppleStemEngine::beginJob (
    const juce::File& source, const juce::File& outputDirectory,
    juce::String& message, std::function<bool()> shouldCancel)
{
#if SATTARI_STEMDECK_HAS_COREML
    WorkerOperation operation (impl->busy);
    if (! operation.acquired) { message = "The native separator is already processing a region."; return {}; }
    if (! isAvailable() || impl->handle == nullptr) { message = "Native stem model has not been prepared."; return {}; }
    if (! source.existsAsFile()) { message = "The source track is unavailable."; return {}; }
    if (outputDirectory.exists()) { message = "Native separation requires a new staging directory."; return {}; }
    auto state = std::make_unique<Job::State> (*impl, std::move (shouldCancel));
    if (Job::State::shouldStop (state.get()) != 0) { message = "Native separation cancelled."; return {}; }
    std::array<char, 2048> error {};
    state->handle = stemdeck_apple_begin_job (impl->handle, source.getFullPathName().toRawUTF8(),
        outputDirectory.getFullPathName().toRawUTF8(), state.get(), &Job::State::shouldStop,
        error.data(), (int32_t) error.size());
    if (state->handle == nullptr)
    {
        message = error[0] != '\0' ? juce::String::fromUTF8 (error.data()) : "Could not create the native separation job.";
        return {};
    }
    message = "Native four-stem preparation queued.";
    return std::unique_ptr<Job> (new Job (std::move (state)));
#else
    juce::ignoreUnused (source, outputDirectory, shouldCancel);
    message = "Native Core ML separation is not included in this build.";
    return {};
#endif
}

bool AppleStemEngine::isCompiledIn() noexcept
{
    return SATTARI_STEMDECK_HAS_COREML != 0;
}

bool stemdeck::nativeStemsSupportedHere() noexcept
{
#if SATTARI_STEMDECK_HAS_COREML
 #if JUCE_IOS
    return true;
 #else
    if (const auto* setting = std::getenv ("SATTARI_STEMDECK_COREML"); setting != nullptr && std::strcmp (setting, "0") == 0)
        return false;
    if (__builtin_available (macOS 14.0, *)) return true;
    return false;
 #endif
#else
    return false;
#endif
}

juce::String AppleStemEngine::backendIdentity()
{
    // Changes to model weights, spectral normalization or region synthesis must
    // change this identity. An overridden model also needs its own cache key.
    return "scnet-coreml-v0.1.2-regions-v3";
}

juce::File AppleStemEngine::defaultModelFile()
{
    if (! stemdeck::nativeStemsSupportedHere()) return {};
#if SATTARI_STEMDECK_HAS_COREML
 #if ! JUCE_IOS
    const auto override = juce::SystemStats::getEnvironmentVariable ("SATTARI_STEMDECK_COREML_MODEL", {}).trim();
    if (override.isNotEmpty()) return juce::File (override);
 #endif
    std::array<char, 4096> path {};
    if (stemdeck_apple_default_model_path (path.data(), (int32_t) path.size()) != 0)
        return juce::File (juce::String::fromUTF8 (path.data()));
#endif
    return {};
}

bool AppleStemEngine::isConfigured() const
{
    return isCompiledIn() && defaultModelFile().isDirectory();
}

bool AppleStemEngine::isAvailable() const noexcept
{
    return impl->available.load (std::memory_order_acquire);
}

bool AppleStemEngine::prepare (const juce::File& model, juce::String& message, bool warm)
{
#if SATTARI_STEMDECK_HAS_COREML
    WorkerOperation operation (impl->busy);
    if (! operation.acquired) { message = "The native separator is already processing a request."; return false; }
    if (isAvailable() && impl->loadedModel == model) { message = "Native four-stem separator ready."; return true; }
    if (! stemdeck::nativeStemsSupportedHere()) { message = "Native Core ML stems need macOS 14 or later."; return false; }
    if (! model.isDirectory()) { message = "The bundled native four-stem model is unavailable."; return false; }
    const auto generation = impl->cancellationGeneration.load (std::memory_order_acquire);
    impl->available.store (false, std::memory_order_release);
    if (impl->handle != nullptr) { stemdeck_apple_destroy (impl->handle); impl->handle = nullptr; }
    std::array<char, 2048> error {};
    impl->handle = stemdeck_apple_create (model.getFullPathName().toRawUTF8(), warm ? 1 : 0,
                                         error.data(), (int32_t) error.size());
    if (impl->handle == nullptr)
    {
        message = error[0] != '\0' ? juce::String::fromUTF8 (error.data()) : "Could not prepare the native stem model.";
        return false;
    }
    if (impl->cancellationGeneration.load (std::memory_order_acquire) != generation)
    {
        stemdeck_apple_destroy (impl->handle); impl->handle = nullptr;
        message = "Native stem preparation cancelled.";
        return false;
    }
    impl->loadedModel = model;
    impl->available.store (true, std::memory_order_release);
    message = "Native four-stem separator ready.";
    return true;
#else
    juce::ignoreUnused (model, warm);
    message = "Native Core ML separation is not included in this build.";
    return false;
#endif
}

bool AppleStemEngine::separate (const juce::File& source, const juce::File& outputDirectory,
                                const RegionCallback& onRegion, const std::function<void (float)>& onProgress,
                                juce::String& message, std::function<bool()> shouldCancel,
                                std::function<int64_t()> currentPlayhead)
{
#if SATTARI_STEMDECK_HAS_COREML
    auto job = beginJob (source, outputDirectory, message, std::move (shouldCancel));
    if (! job) return false;
    for (;;)
    {
        int64_t priority = -1;
        try { if (currentPlayhead) priority = juce::jmax<int64_t> (0, currentPlayhead()); }
        catch (...) { message = "The separation playhead callback failed."; return false; }
        const auto result = job->step (priority, onRegion, onProgress, message);
        if (result == StepResult::complete) return true;
        if (result != StepResult::producedRegion) return false;
    }
#else
    juce::ignoreUnused (source, outputDirectory, onRegion, onProgress, shouldCancel, currentPlayhead);
    message = "Native Core ML separation is not included in this build.";
    return false;
#endif
}

void AppleStemEngine::cancelPending() noexcept
{
    impl->cancellationGeneration.fetch_add (1, std::memory_order_acq_rel);
}
