#pragma once

#include <JuceHeader.h>
#include <array>
#include <cstdint>
#include <functional>
#include <memory>

/** Native Core ML SCNet adapter for the app's serial separation worker.

    Neither preparation nor separation is audio-thread safe. The owner must join
    its worker before destruction. cancelPending() and isAvailable() may be used
    from another thread; Core ML prediction itself stops only after returning.
    Builds without SATTARI_STEMDECK_HAS_COREML report unavailable, without Swift
    symbols or an Apple-framework dependency.
*/
class AppleStemEngine final
{
public:
    struct Region
    {
        int index = 0;
        int64_t startFrame = 0;
        int64_t totalFrames = 0; // Duration hint until EOF; final region is exact.
        int frameCount = 0;
        double sampleRate = 44100.0;
        double elapsedSeconds = 0.0;
        // All four WAVs are closed and immutable when the callback begins.
        // Order: drums, bass, music (model "other"), vocals.
        std::array<juce::File, 4> files;
    };

    using RegionCallback = std::function<bool (const Region&)>;

    enum class StepResult { failed, producedRegion, complete, cancelled };

    // A cooperative file job retains its decode/cache state between worker turns.
    // The engine must outlive all jobs. Step/destruction are worker-only (or after
    // that worker has joined); cancelPending() only sets an atomic flag.
    class Job final
    {
    public:
        ~Job();
        StepResult step (int64_t priorityFrame, const RegionCallback&,
                         const std::function<void (float)>& onProgress, juce::String& message);
        void cancelPending() noexcept;
        bool isComplete() const noexcept;

    private:
        struct State;
        explicit Job (std::unique_ptr<State>);
        std::unique_ptr<State> state;
        friend class AppleStemEngine;
        JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (Job)
    };

    AppleStemEngine();
    ~AppleStemEngine();

    static bool isCompiledIn() noexcept;
    static juce::File defaultModelFile();
    static juce::String backendIdentity();
    bool isConfigured() const;
    bool isAvailable() const noexcept;

    // Worker-only. Reuses an already prepared model at the same path. A fresh
    // model is warmed once before it becomes available to track requests.
    bool prepare (const juce::File& model, juce::String& message, bool warm = true);

    std::unique_ptr<Job> beginJob (const juce::File& source, const juce::File& outputDirectory,
                                   juce::String& message, std::function<bool()> shouldCancel = {});

    // Worker-only, synchronous. outputDirectory MUST NOT EXIST. The provider
    // owns staging/cache promotion. A false callback aborts the job safely.
    // Published region files survive cancellation; unannounced output is removed.
    // currentPlayhead is measured in 44.1 kHz output frames, not source-rate frames.
    bool separate (const juce::File& source, const juce::File& outputDirectory,
                   const RegionCallback& onRegion,
                   const std::function<void (float)>& onProgress,
                   juce::String& message,
                   std::function<bool()> shouldCancel = {},
                   std::function<int64_t()> currentPlayhead = {});

    void cancelPending() noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (AppleStemEngine)
};
