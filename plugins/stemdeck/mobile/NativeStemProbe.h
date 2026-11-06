#pragma once

#ifndef SATTARI_STEMDECK_NATIVE_QA
 #define SATTARI_STEMDECK_NATIVE_QA 0
#endif

#if SATTARI_STEMDECK_NATIVE_QA
#include "MainPluginProcessor.h"
#include <array>
#include <atomic>
#include <cmath>
#if JUCE_MAC || JUCE_IOS
 #include <mach/mach.h>
#endif

// Development-only device probe. It wraps the real hardware callback; no
// synthetic render loop, model substitute, or session state is used here.
class NativeStemProbe final : public juce::AudioIODeviceCallback, private juce::Timer
{
public:
    static_assert (std::atomic<double>::is_always_lock_free, "Probe meters must not lock the audio callback");
    static bool requested (const juce::String& commandLine)
    {
        return juce::StringArray::fromTokens (commandLine, true).contains ("--stem-qa");
    }

    NativeStemProbe (MainPluginProcessor& engine, juce::AudioProcessorPlayer& audioPlayer,
                     juce::AudioDeviceManager& manager, juce::String arguments, double launchTime)
        : processor (engine), player (audioPlayer), devices (manager), commandLine (std::move (arguments)),
          launchedMs (launchTime)
    {
        const auto documents = juce::File::getSpecialLocation (juce::File::userDocumentsDirectory);
        report = documents.getChildFile ("stemdeck-native-qa-" + juce::Time::getCurrentTime().formatted ("%Y%m%d-%H%M%S")
                                        + "-" + juce::Uuid().toString().substring (0, 8) + ".json");
        auto argumentsList = juce::StringArray::fromTokens (commandLine, true);
        const auto index = argumentsList.indexOf ("--stem-qa");
        const auto delayIndex = argumentsList.indexOf ("--stem-qa-delay-ms");
        if (delayIndex >= 0 && delayIndex + 1 < argumentsList.size())
            importDelayMs = juce::jlimit (0, 10000, argumentsList[delayIndex + 1].getIntValue());
        if (index >= 0 && index + 1 < argumentsList.size())
        {
            const auto relative = argumentsList[index + 1].unquoted();
            if (! juce::File::isAbsolutePath (relative))
            {
                const auto candidate = documents.getChildFile (relative);
                if (candidate.isAChildOf (documents)) source = candidate;
            }
        }
    }

    ~NativeStemProbe() override { stopTimer(); }

    void begin()
    {
        juce::Logger::writeToLog ("STEMDECK_NATIVE_QA_RESULT " + report.getFullPathName());
        if (! source.existsAsFile()) { finish (false, "Pass --stem-qa followed by an existing Documents-relative audio path."); return; }
        if (! processor.isNeuralStemAvailable()) { finish (false, "Bundled native stem model is unavailable."); return; }
        processor.setPerformanceTransportPlaying (false);
        processor.setDeckOriginalMixPlayback (0, false);
        phaseStartedMs = now();
        importAfterMs = phaseStartedMs + importDelayMs;
        if (importDelayMs == 0) beginImport();
        writeReport ("running");
        startTimerHz (20);
    }

    void stop()
    {
        if (! finished) finish (false, "Application stopped before the probe completed.");
        stopTimer();
    }

    void audioDeviceAboutToStart (juce::AudioIODevice* device) override
    {
        deviceRate.store (device != nullptr ? device->getCurrentSampleRate() : 0.0);
        deviceBlock.store (device != nullptr ? device->getCurrentBufferSizeSamples() : 0);
        player.audioDeviceAboutToStart (device);
    }
    void audioDeviceStopped() override { player.audioDeviceStopped(); }
    void audioDeviceError (const juce::String& error) override
    {
        deviceErrors.fetch_add (1, std::memory_order_relaxed);
        player.audioDeviceError (error);
    }
    void audioDeviceIOCallbackWithContext (const float* const* input, int inputs, float* const* output,
                                            int outputs, int count, const juce::AudioIODeviceCallbackContext& context) override
    {
        const auto start = juce::Time::getHighResolutionTicks();
        player.audioDeviceIOCallbackWithContext (input, inputs, output, outputs, count, context);
        const auto ticks = juce::Time::getHighResolutionTicks() - start;
        const auto rate = deviceRate.load (std::memory_order_relaxed);
        if (rate > 0 && juce::Time::highResolutionTicksToSeconds (ticks) > count / rate)
            deadlineOverruns.fetch_add (1, std::memory_order_relaxed);
        auto previous = maxCallbackTicks.load (std::memory_order_relaxed);
        while (ticks > previous && ! maxCallbackTicks.compare_exchange_weak (previous, ticks, std::memory_order_relaxed)) {}
        callbackCount.fetch_add (1, std::memory_order_relaxed);
        callbackFrames.fetch_add ((uint64_t) count, std::memory_order_relaxed);
        auto& meter = meters[(size_t) meteringPhase.load (std::memory_order_relaxed)];
        double squares = 0.0;
        float peak = 0.0f;
        uint64_t samples = 0, bad = 0;
        for (int channel = 0; channel < juce::jmin (2, outputs); ++channel)
            if (output[channel] != nullptr)
                for (int sample = 0; sample < count; ++sample)
                {
                    const float value = output[channel][sample];
                    if (! std::isfinite (value)) { ++bad; continue; }
                    peak = juce::jmax (peak, std::abs (value));
                    squares += (double) value * value;
                    ++samples;
                }
        meter.samples.fetch_add (samples, std::memory_order_relaxed);
        meter.squares.fetch_add (squares, std::memory_order_relaxed);
        nonFiniteSamples.fetch_add (bad, std::memory_order_relaxed);
        auto oldPeak = meter.peak.load (std::memory_order_relaxed);
        while (peak > oldPeak && ! meter.peak.compare_exchange_weak (oldPeak, peak, std::memory_order_relaxed)) {}
    }

private:
    struct Meter
    {
        std::atomic<uint64_t> samples { 0 };
        std::atomic<double> squares { 0.0 };
        std::atomic<float> peak { 0.0f };
    };
    enum Phase { waiting, baseline, muteSettle, muted, gainSettle, zeroGain, seekResume, awaitCache, cachedPlayback, done };
    static double now() { return juce::Time::getMillisecondCounterHiRes(); }
    static juce::int64 physicalFootprint()
    {
       #if JUCE_MAC || JUCE_IOS
        task_vm_info_data_t info {};
        mach_msg_type_number_t count = TASK_VM_INFO_COUNT;
        if (task_info (mach_task_self(), TASK_VM_INFO, reinterpret_cast<task_info_t> (&info), &count) == KERN_SUCCESS)
            return (juce::int64) info.phys_footprint;
       #endif
        return -1;
    }
    void beginImport()
    {
        importRequestedMs = now();
        processor.loadDeckFileAsync (0, source, true);
    }

    void setGains (float percent)
    {
        for (int lane = 1; lane < DeckPlayer::numStemLanes; ++lane)
            if (auto* parameter = processor.parameters().getParameter ("deckAStem" + DeckPlayer::stemLaneId (lane) + "Gain"))
                parameter->setValueNotifyingHost (parameter->convertTo0to1 (percent));
    }
    void muteAll (bool mute)
    {
        for (int lane = 1; lane < DeckPlayer::numStemLanes; ++lane)
            processor.setStemMutedDispatched (0, lane - 1, mute); // Dispatcher indexes drums..vocals as0..3.
    }
    void enter (Phase next)
    {
        phase = next;
        phaseStartedMs = now();
        meteringPhase.store ((int) next, std::memory_order_relaxed);
        juce::Logger::writeToLog ("STEMDECK_NATIVE_QA_PHASE " + juce::String ((int) next));
        writeReport ("running");
    }
    bool fourNativeLanes (bool& cached) const
    {
        cached = true;
        std::shared_ptr<const ProgressiveStemBuffer> common;
        for (int lane = 1; lane < DeckPlayer::numStemLanes; ++lane)
        {
            const auto audio = processor.getDeckStemLoadedAudio (0, lane);
            if (! audio) return false;
            if (audio->progressive)
            {
                cached = false;
                if (! audio->progressive->directStemPlayback) return false;
                if (common && audio->progressive != common) return false;
                common = audio->progressive;
            }
            else if (! juce::File (audio->path).getParentDirectory().getFileName().startsWith ("native-v3-"))
                return false;
        }
        return true;
    }
    void timerCallback() override
    {
        if (finished) return;
        const auto time = now();
        const auto elapsed = time - phaseStartedMs;
        if (importRequestedMs < 0 && time >= importAfterMs) beginImport();
        const auto readiness = processor.getDeckStemReadiness (0);
        const auto position = processor.getDeckPlayheadSeconds (0);
        bool cached = false;
        const bool native = fourNativeLanes (cached);
        if (sourceReadyMs < 0 && readiness.sourcePlayable) sourceReadyMs = time - launchedMs;
        if (native && cached && cacheReadyMs < 0) cacheReadyMs = time - launchedMs;
        if (processor.deckAt (0).isStemBuffering())
        {
            ++bufferingPolls;
            if (lastPollMs > 0) bufferingMs += time - lastPollMs;
        }
        lastPollMs = time;
        if (time - lastReportMs >= 1000) { writeReport ("running"); lastReportMs = time; }
        if (time - launchedMs > 180000) { finish (false, "Timed out awaiting native preparation, playback, or cache handoff."); return; }
        switch (phase)
        {
            case waiting:
                if (native && readiness.controlsReady)
                {
                    if (processor.getDeckTotalSeconds (0) < 8.0) { finish (false, "Use a music fixture at least eight seconds long."); break; }
                    firstFourMs = time - launchedMs;
                    firstWasCached = cached;
                    if (const auto* gain = processor.parameters().getRawParameterValue ("deckAStemFullGain"))
                        fullGainAtFirstReady = gain->load();
                    processor.setPerformanceTransportPlaying (true);
                    enter (baseline);
                }
                break;
            case baseline:
                if (elapsed >= 2000 && position > 0.2)
                {
                    baselineAdvanced = true;
                    muteAll (true);
                    enter (muteSettle);
                }
                break;
            case muteSettle: if (elapsed >= 500) enter (muted); break;
            case muted:
                if (elapsed >= 800)
                {
                    muteAll (false);
                    setGains (0.0f);
                    enter (gainSettle);
                }
                break;
            case gainSettle: if (elapsed >= 500) enter (zeroGain); break;
            case zeroGain:
                if (elapsed >= 800)
                {
                    setGains (stemdeck::stemgain::kUnity);
                    seekTarget = juce::jmax (0.0, juce::jmin (processor.getDeckTotalSeconds (0) * 0.75,
                                                            processor.getDeckTotalSeconds (0) - 6.0));
                    processor.seekDeckSeconds (0, seekTarget);
                    enter (seekResume);
                }
                break;
            case seekResume:
                if (! processor.deckAt (0).isStemBuffering() && position > seekTarget + 0.25)
                {
                    if (seekResumeMs < 0) seekResumeMs = elapsed;
                    if (position > seekTarget + 1.25)
                    {
                        processor.setPerformanceTransportPlaying (false);
                        enter (awaitCache);
                    }
                }
                break;
            case awaitCache:
                if (native && cached && readiness.controlsReady)
                {
                    cachedStartPosition = position;
                    processor.setPerformanceTransportPlaying (true);
                    enter (cachedPlayback);
                }
                break;
            case cachedPlayback:
                if (elapsed >= 1500 && position > cachedStartPosition + 0.25)
                {
                    cachedPlaybackAdvanced = true;
                    const bool passed = callbackCount.load() > 0 && nonFiniteSamples.load() == 0
                        && deviceErrors.load() == 0 && fullGainAtFirstReady == 0.0f
                        && meters[baseline].peak.load() > 1.0e-6f && meters[muted].samples.load() > 0
                        && meters[muted].peak.load() < 1.0e-4f && meters[zeroGain].samples.load() > 0
                        && meters[zeroGain].peak.load() < 1.0e-4f && meters[seekResume].peak.load() > 1.0e-6f
                        && meters[cachedPlayback].peak.load() > 1.0e-6f;
                    finish (passed, passed ? "Native four-stem hardware playback, mute, gain, seek and cache handoff passed."
                                          : "A hardware-output assertion failed; inspect phase meters and readiness metrics.");
                }
                break;
            case done: break;
        }
    }

    void finish (bool passed, const juce::String& detail)
    {
        if (finished) return;
        finished = true; success = passed; outcome = detail;
        stopTimer();
        processor.setPerformanceTransportPlaying (false);
        if (! passed) processor.cancelDeckAiStems (0);
        muteAll (false); setGains (stemdeck::stemgain::kUnity);
        phase = done; meteringPhase.store (done, std::memory_order_relaxed);
        writeReport (passed ? "passed" : "failed");
        juce::Logger::writeToLog ("STEMDECK_NATIVE_QA " + juce::String (passed ? "PASS " : "FAIL ") + detail);
    }

    void writeReport (const juce::String& state)
    {
        auto* data = new juce::DynamicObject();
        juce::var document (data);
        data->setProperty ("schema", "StemDeck.native-device-probe.v1");
        data->setProperty ("timing_origin", "application_initialise");
        data->setProperty ("readiness_poll_interval_ms", 50);
        data->setProperty ("state", state); data->setProperty ("success", success);
        data->setProperty ("detail", outcome); data->setProperty ("phase", (int) phase);
        data->setProperty ("source", source.getFullPathName());
        data->setProperty ("elapsed_ms", now() - launchedMs);
        data->setProperty ("source_playable_ms", sourceReadyMs);
        data->setProperty ("first_four_stems_ms", firstFourMs);
        data->setProperty ("launch_to_first_four_ms", firstFourMs);
        data->setProperty ("import_delay_ms", importDelayMs);
        data->setProperty ("source_import_started_ms", importRequestedMs < 0 ? -1.0 : importRequestedMs - launchedMs);
        data->setProperty ("import_to_first_four_ms", firstFourMs < 0 || importRequestedMs < 0 ? -1.0
            : launchedMs + firstFourMs - importRequestedMs);
        data->setProperty ("first_four_from_cache", firstWasCached);
        data->setProperty ("full_gain_at_first_ready_percent", fullGainAtFirstReady);
        data->setProperty ("completed_cache_published_ms", cacheReadyMs);
        data->setProperty ("seek_target_seconds", seekTarget);
        data->setProperty ("seek_resume_ms", seekResumeMs);
        data->setProperty ("playhead_seconds", processor.getDeckPlayheadSeconds (0));
        data->setProperty ("baseline_advanced", baselineAdvanced);
        data->setProperty ("cached_playback_advanced", cachedPlaybackAdvanced);
        data->setProperty ("buffering_polls", bufferingPolls);
        data->setProperty ("buffering_ms_approx", bufferingMs);
        data->setProperty ("hardware_sample_rate", deviceRate.load());
        data->setProperty ("hardware_block_frames", deviceBlock.load());
        data->setProperty ("audio_callbacks", (juce::int64) callbackCount.load());
        data->setProperty ("rendered_hardware_frames", (juce::int64) callbackFrames.load());
        data->setProperty ("non_finite_output_samples", (juce::int64) nonFiniteSamples.load());
        data->setProperty ("device_errors", deviceErrors.load());
        const auto footprint = physicalFootprint();
        maxPhysicalFootprint = juce::jmax (maxPhysicalFootprint, footprint);
        data->setProperty ("physical_footprint_bytes", footprint);
        data->setProperty ("max_sampled_physical_footprint_bytes", maxPhysicalFootprint);
        data->setProperty ("max_callback_ms", juce::Time::highResolutionTicksToSeconds (maxCallbackTicks.load()) * 1000.0);
        data->setProperty ("callback_deadline_overruns", (juce::int64) deadlineOverruns.load());
        data->setProperty ("audio_cpu_usage", devices.getCpuUsage());
        data->setProperty ("device_xruns", devices.getCurrentAudioDevice() != nullptr ? devices.getCurrentAudioDevice()->getXRunCount() : -1);
        data->setProperty ("provider_status", processor.getDeckStemProviderStatus (0));
        juce::Array<juce::var> values;
        for (int i = 0; i < (int) meters.size(); ++i)
        {
            auto* item = new juce::DynamicObject();
            item->setProperty ("phase", i);
            const auto samples = meters[(size_t) i].samples.load();
            item->setProperty ("samples", (juce::int64) samples);
            item->setProperty ("peak", meters[(size_t) i].peak.load());
            item->setProperty ("rms", samples > 0 ? std::sqrt (meters[(size_t) i].squares.load() / samples) : 0.0);
            values.add (juce::var (item));
        }
        data->setProperty ("phase_meters", values);
        report.replaceWithText (juce::JSON::toString (document, true));
    }

    MainPluginProcessor& processor;
    juce::AudioProcessorPlayer& player;
    juce::AudioDeviceManager& devices;
    juce::String commandLine, outcome;
    juce::File source, report;
    const double launchedMs;
    double phaseStartedMs = 0, lastReportMs = 0, lastPollMs = 0, bufferingMs = 0;
    double importAfterMs = 0, importRequestedMs = -1;
    int importDelayMs = 0;
    juce::int64 maxPhysicalFootprint = 0;
    double sourceReadyMs = -1, firstFourMs = -1, cacheReadyMs = -1, seekResumeMs = -1;
    double seekTarget = 0, cachedStartPosition = 0;
    float fullGainAtFirstReady = -1;
    int bufferingPolls = 0;
    bool finished = false, success = false, firstWasCached = false, baselineAdvanced = false, cachedPlaybackAdvanced = false;
    Phase phase = waiting;
    std::atomic<int> meteringPhase { waiting }, deviceBlock { 0 }, deviceErrors { 0 };
    std::atomic<double> deviceRate { 0 };
    std::atomic<uint64_t> callbackCount { 0 }, callbackFrames { 0 }, nonFiniteSamples { 0 };
    std::atomic<uint64_t> deadlineOverruns { 0 };
    std::atomic<juce::int64> maxCallbackTicks { 0 };
    std::array<Meter, 10> meters;
};
#endif
