#include "NeuralStemEngine.h"
#include "StemPreparationSchedule.h"
#include "StemAudioResampling.h"
#include "ModelLocator.h"
#include "OnnxRuntimeLoader.h"

#if SATTARI_STEMDECK_HAS_ONNX
 #include <onnxruntime_cxx_api.h>
 #include <sattari_audio_core/SattariOnnxPath.h>
 #if JUCE_MAC || JUCE_IOS
  #include <coreml_provider_factory.h>
 #endif
 #include <vector>
 #include <cmath>
 #include <mutex>
 #include <algorithm>
 #include <map>
#endif

// ─────────────────────────────────────────────────────────────────────────────
namespace
{
juce::File configModelFile()
{
    return juce::File::getSpecialLocation (juce::File::userApplicationDataDirectory)
             .getChildFile ("Sattari").getChildFile ("StemDeck")
             .getChildFile ("StemProvider").getChildFile ("neural-model.onnx");
}
}

juce::File NeuralStemEngine::defaultModelFile()
{
    // 1) explicit override, 2) model shipped in the bundle, 3) user ~/Library install.
    const auto env = juce::SystemStats::getEnvironmentVariable ("SATTARI_STEMDECK_NEURAL_MODEL", {}).trim();
    if (env.isNotEmpty())
        return juce::File (env);
    if (const auto bundled = stemdeck::bundledModelFile ("neural-model.onnx"); bundled.existsAsFile())
        return bundled;
    return configModelFile();
}

bool NeuralStemEngine::isCompiledIn() noexcept
{
#if SATTARI_STEMDECK_HAS_ONNX
    return stemdeck::onnxRuntimeReady();
#else
    return false;
#endif
}

// ═════════════════════════════════════════════════════════════════════════════
#if SATTARI_STEMDECK_HAS_ONNX

struct NeuralStemEngine::Impl
{
    Ort::Env env { ORT_LOGGING_LEVEL_WARNING, "SattariStemDeck" };
    std::unique_ptr<Ort::Session> session;
    Ort::AllocatorWithDefaultOptions alloc;
    std::string inputName, outputName;
    int64_t windowSamples = 0;     // fixed model window (0 = flexible)
    int64_t numSources = 4;
    bool ready = false;
    bool usingCpu = true;          // CoreML fp16 overflows the STFT reductions
    std::mutex activeRunsMutex;
    std::vector<std::shared_ptr<Ort::RunOptions>> activeRuns;
    std::atomic<bool> cancellationRequested { false };

    std::shared_ptr<Ort::RunOptions> beginRun()
    {
        auto run = std::make_shared<Ort::RunOptions>();
        const std::lock_guard<std::mutex> lock (activeRunsMutex);
        activeRuns.push_back (run);
        if (cancellationRequested.load (std::memory_order_acquire))
            run->SetTerminate();
        return run;
    }

    void endRun (const std::shared_ptr<Ort::RunOptions>& run)
    {
        const std::lock_guard<std::mutex> lock (activeRunsMutex);
        activeRuns.erase (std::remove (activeRuns.begin(), activeRuns.end(), run), activeRuns.end());
    }

    void cancelPending() noexcept
    {
        cancellationRequested.store (true, std::memory_order_release);
        std::vector<std::shared_ptr<Ort::RunOptions>> runs;
        {
            const std::lock_guard<std::mutex> lock (activeRunsMutex);
            runs = activeRuns;
        }
        for (const auto& run : runs)
            try { run->SetTerminate(); } catch (...) {}
    }

    // Call at the top of every public entry point (separate/separateStreaming).
    //
    // cancellationRequested was write-only outside load(): cancelPending() set it
    // and nothing but reloading the model ever cleared it, so ONE cancellation
    // made every future call on this engine instance terminate immediately and
    // report "Inference failed" — a live model reporting itself broken forever,
    // discovered by StemDeckStemCancelSmoke's "reuse after cancel" case, which
    // failed against the real model until this fix. cancelPending()'s own doc
    // comment promises interruption "during shutdown/cancel" (plural intent, not
    // "shutdown only"), and callers reasonably expect a cancel to mean "stop
    // THIS operation," not "this engine is now permanently unusable."
    //
    // Resetting here instead of relying on load() closes that without reopening
    // the race beginRun()'s sticky check exists to prevent: a run created after
    // cancelPending() has already stored `true` but not yet reached the (mutex-
    // shared) point where beginRun() would otherwise catch it via the activeRuns
    // snapshot. StemProvider's only current caller of cancelPending() is
    // shutdown(), which sets shuttingDown under the same lock requestStemsAsync/
    // requestStemsStreamingAsync check before enqueueing new work — so no new
    // separate() call can start once a real cancellation is underway. If
    // cancelPending() ever gains a second caller for a live, non-shutdown cancel,
    // that guarantee needs re-examining before this reset can be trusted again.
    void beginOperation() noexcept
    {
        cancellationRequested.store (false, std::memory_order_release);
    }

    // The session is open only while a separation runs: it holds about 1.8 GB, and
    // opening it again takes about 0.5 s. Operations normally run one at a time, but
    // the last one out closes it, so overlapping calls are safe too.
    juce::File loadedModel;
    std::mutex sessionMutex;
    int sessionUsers = 0;

    struct Operation
    {
        explicit Operation (Impl& i) : impl (i)
        {
            impl.beginOperation();
            const std::lock_guard<std::mutex> lock (impl.sessionMutex);
            ++impl.sessionUsers;
            if (impl.session != nullptr) return;
            try { impl.openSession(); }
            catch (const std::exception& e) { error = juce::String ("ONNX load failed: ") + e.what(); }
        }
        ~Operation()
        {
            const std::lock_guard<std::mutex> lock (impl.sessionMutex);
            if (--impl.sessionUsers == 0) impl.session.reset();
        }
        Impl& impl;
        juce::String error;   // empty: the session is open
        JUCE_DECLARE_NON_COPYABLE (Operation)
    };

    void openSession()
    {
        Ort::SessionOptions opts;
        // Automatic preparation shares the machine with playback and plugins.
        // Keep inference bounded rather than occupying every available core.
        opts.SetIntraOpNumThreads (juce::jlimit (1, 2, juce::SystemStats::getNumCpus() / 2));
        opts.AddConfigEntry ("session.intra_op.allow_spinning", "0");
        opts.SetGraphOptimizationLevel (GraphOptimizationLevel::ORT_ENABLE_ALL);
        // The arena and the memory plan keep their peak for good: 4.8-5.0 GB with them,
        // 2.7 GB peak without, and the same output bit for bit (2026-12-17).
        opts.DisableCpuMemArena();
        opts.DisableMemPattern();
        // CoreML runs the graph in fp16 on the ANE/GPU, which overflows the
        // wide DFT reductions in the STFT/ISTFT and yields NaNs. Default to the
        // fp32 CPU EP for correctness; CoreML is opt-in once validated per model.
        usingCpu = true;
       #if JUCE_MAC || JUCE_IOS
        const auto coreMLMode = juce::SystemStats::getEnvironmentVariable ("SATTARI_STEMDECK_NEURAL_COREML", {}).trim();
        const bool wantCoreML = coreMLMode == "1" || coreMLMode == "mlprogram";
        if (wantCoreML)
        {
            try
            {
                if (coreMLMode == "mlprogram")
                    opts.AppendExecutionProvider ("CoreML", {
                        { "ModelFormat", "MLProgram" }, { "MLComputeUnits", "ALL" },
                        { "RequireStaticInputShapes", "1" },
                        { "AllowLowPrecisionAccumulationOnGPU", "0" } });
                else
                    Ort::ThrowOnError (OrtSessionOptionsAppendExecutionProvider_CoreML (opts, 0));
                usingCpu = false;
            }
            catch (...) { usingCpu = true; }
        }
       #endif
        session = std::make_unique<Ort::Session> (env, sattari::dsp::onnxPath (loadedModel.getFullPathName().toStdString()).c_str(), opts);
    }

    bool load (const juce::File& modelFile, juce::String& message)
    {
        ready = false;
        cancellationRequested.store (false, std::memory_order_release);
        if (! modelFile.existsAsFile())
        {
            message = "Neural model not found: " + modelFile.getFullPathName();
            return false;
        }
        try
        {
            const std::lock_guard<std::mutex> lock (sessionMutex);
            loadedModel = modelFile;
            openSession();

            {
                auto in  = session->GetInputNameAllocated (0, alloc);
                auto out = session->GetOutputNameAllocated (0, alloc);
                inputName  = in.get();
                outputName = out.get();
            }
            // Introspect the input sample dimension (last dim). A positive value is
            // a fixed window; -1 (dynamic) means we choose our own.
            const auto shape = session->GetInputTypeInfo (0).GetTensorTypeAndShapeInfo().GetShape();
            if (! shape.empty() && shape.back() > 0)
                windowSamples = shape.back();

            ready = true;
            message = "Neural model loaded (" + modelFile.getFileName() + ", "
                    + (usingCpu ? "CPU fp32" : "CoreML") + ")";
            return true;
        }
        catch (const Ort::Exception& e) { message = juce::String ("ONNX load failed: ") + e.what(); }
        catch (const std::exception& e) { message = juce::String ("ONNX load failed: ") + e.what(); }
        return false;
    }

    // Run one window [2, N] through the model; writes 4 stems [2, N] to `outWin`.
    bool runWindow (const float* interleavedLR, int64_t n,
                    std::array<std::vector<float>, 4>& outWin,
                    const std::function<bool()>& shouldCancel)
    {
        if ((shouldCancel && shouldCancel())
            || cancellationRequested.load (std::memory_order_acquire))
            return false;
        // Model input layout: [batch=1, channels=2, samples=n], de-interleaved.
        std::vector<float> input ((size_t) (2 * n), 0.0f);
        for (int64_t i = 0; i < n; ++i)
        {
            input[(size_t) i]       = interleavedLR[(size_t) (2 * i)];       // L
            input[(size_t) (n + i)] = interleavedLR[(size_t) (2 * i + 1)];   // R
        }
        std::array<int64_t, 3> inShape { 1, 2, n };
        auto memInfo = Ort::MemoryInfo::CreateCpu (OrtArenaAllocator, OrtMemTypeDefault);
        auto inTensor = Ort::Value::CreateTensor<float> (memInfo, input.data(), input.size(),
                                                         inShape.data(), inShape.size());
        const char* inNames[]  = { inputName.c_str() };
        const char* outNames[] = { outputName.c_str() };
        auto runOptions = beginRun();
        std::vector<Ort::Value> outputs;
        try
        {
            outputs = session->Run (*runOptions, inNames, &inTensor, 1, outNames, 1);
        }
        catch (...)
        {
            endRun (runOptions);
            throw;
        }
        endRun (runOptions);
        if (outputs.empty()) return false;

        // Output layout: [1, sources, channels, samples].
        const auto os   = outputs[0].GetTensorTypeAndShapeInfo().GetShape();
        if (os.size() != 4 || os[0] != 1 || os[1] != 4 || os[2] != 2 || os[3] != n)
            throw std::runtime_error ("Separator output must be [1,4,2,window]");
        const float* od = outputs[0].GetTensorData<float>();
        const int64_t sources = os.size() >= 4 ? os[1] : numSources;
        const int64_t chans   = os.size() >= 4 ? os[2] : 2;
        const int64_t samps   = os.size() >= 4 ? os[3] : n;
        const int64_t use     = juce::jmin (samps, n);

        for (int s = 0; s < 4; ++s)
        {
            outWin[(size_t) s].assign ((size_t) (2 * n), 0.0f);
            const int64_t srcIdx = juce::jmin<int64_t> (s, sources - 1);
            for (int64_t i = 0; i < use; ++i)
            {
                const float l = od[((srcIdx * chans + 0) * samps) + i];
                const float r = chans > 1 ? od[((srcIdx * chans + 1) * samps) + i] : l;
                if (! std::isfinite (l) || ! std::isfinite (r))
                    throw std::runtime_error ("Separator returned non-finite audio; unsafe result rejected");
                outWin[(size_t) s][(size_t) i]       = l;
                outWin[(size_t) s][(size_t) (n + i)] = r;
            }
        }
        return true;
    }
};

// Keep the ONNX environment completely out of the ordinary launch path. Impl owns
// Ort::Env, so constructing it here made every StemDeck processor instance pay the
// runtime initialisation cost (and reserve ONNX resources) even when the performer
// never requested stem separation. A DAW can create several processors while
// probing/restoring a project, which multiplied that cost and made instance reloads
// look hung on busy systems. StemProvider already promises lazy model loading; make
// the engine honour that promise all the way down to Ort::Env construction.
NeuralStemEngine::NeuralStemEngine() = default;
NeuralStemEngine::~NeuralStemEngine() = default;

bool NeuralStemEngine::isAvailable() const noexcept { return impl && impl->ready; }

bool NeuralStemEngine::loadModel (const juce::File& modelFile, juce::String& message)
{
    if (! stemdeck::onnxRuntimeReady())
    {
        message = "ONNX Runtime is missing or too old.";
        return false;
    }
    if (impl == nullptr)
    {
        try
        {
            impl = std::make_unique<Impl>();
        }
        catch (const std::exception& e)
        {
            message = juce::String ("ONNX Runtime initialisation failed: ") + e.what();
            return false;
        }
    }
    return impl->load (modelFile, message);
}

void NeuralStemEngine::cancelPending() noexcept
{
    if (impl != nullptr)
        impl->cancelPending();
}

namespace
{
// Overlap-add weight of sample i in a window of win samples: periodic (DFT-even)
// Hann, non-zero at both ends. separate() and separateStreaming() must use this
// one function so the two give the same result.
float stemWindowWeight (int64_t i, int64_t win) noexcept
{
    const double x = win > 0 ? ((double) i + 0.5) / (double) win : 0.5;
    return (float) (0.5 - 0.5 * std::cos (2.0 * juce::MathConstants<double>::pi * x));
}

// 1 / (sum of weights). It used to fall back to 1 below a 1e-6 sum, but the
// first ~109 samples of a song are covered only by window 0, whose Hann weight
// there is below 1e-6, so they came out multiplied by ~0: every track started
// with 2.5 ms of silence. The weight is never exactly 0, so divide whenever > 0.
float stemOverlapGain (float norm) noexcept
{
    return norm > 0.0f ? 1.0f / norm : 1.0f;
}
}

bool NeuralStemEngine::separate (const juce::AudioBuffer<float>& input, double sampleRate,
                                 juce::AudioBuffer<float>& outDrums,
                                 juce::AudioBuffer<float>& outBass,
                                 juce::AudioBuffer<float>& outMusic,
                                 juce::AudioBuffer<float>& outVocals,
                                 const std::function<void(float)>& onProgress,
                                 juce::String& message,
                                 std::function<bool()> shouldCancel)
{
    if (! isAvailable()) { message = "Neural engine has no model loaded"; return false; }
    if (! std::isfinite (sampleRate) || sampleRate < 8000.0 || sampleRate > 192000.0
        || input.getNumChannels() < 1)
    { message = "Unsupported separator input format"; return false; }
    // The shipped model was trained at 44.1 kHz. Passing 48/96 kHz samples
    // directly changes its frequency interpretation even if WAV headers match.
    if (std::abs (sampleRate - 44100.0) > 0.01)
    {
        const auto count = (int) std::ceil (input.getNumSamples() * 44100.0 / sampleRate);
        const auto normalized = stemdeck::convertStemRate (input, sampleRate, 44100.0, count);
        juce::AudioBuffer<float> d, b, m, v;
        if (! separate (normalized, 44100.0, d, b, m, v, onProgress, message, shouldCancel)) return false;
        if (shouldCancel && shouldCancel()) { message = "Neural separation cancelled"; return false; }
        outDrums = stemdeck::convertStemRate (d, 44100.0, sampleRate, input.getNumSamples());
        outBass = stemdeck::convertStemRate (b, 44100.0, sampleRate, input.getNumSamples());
        outMusic = stemdeck::convertStemRate (m, 44100.0, sampleRate, input.getNumSamples());
        outVocals = stemdeck::convertStemRate (v, 44100.0, sampleRate, input.getNumSamples());
        return true;
    }
    const Impl::Operation operation (*impl);
    if (operation.error.isNotEmpty()) { message = operation.error; return false; }

    const int total = input.getNumSamples();
    if (total < 16) { message = "Input too short"; return false; }

    juce::AudioBuffer<float>* outs[4] = { &outDrums, &outBass, &outMusic, &outVocals };
    for (auto* b : outs) { b->setSize (2, total, false, false, true); b->clear(); }

    // Loading/allocating the first inference window can take tens of seconds on
    // a cold CPU model. Publish activity before Session::Run so the UI never
    // appears frozen and a user can cancel based on an honest running state.
    if (onProgress) onProgress (0.001f);

    // Window/hop with 25% overlap and a Hann cross-fade (constant-power sum).
    const int64_t win = impl->windowSamples > 0 ? impl->windowSamples
                                                : (int64_t) juce::jmin (total, (int) (10.0 * 44100.0));
    const int64_t hop = juce::jmax<int64_t> (1, win - win / 4);
    std::vector<float> norm ((size_t) total, 0.0f);
    std::vector<float> interleaved ((size_t) (2 * win));
    std::array<std::vector<float>, 4> outWin;

    const int ch = input.getNumChannels();
    try
    {
        for (int64_t start = 0; start < total; start += hop)
        {
            if (shouldCancel && shouldCancel()) { message = "Neural separation cancelled"; return false; }
            const int64_t n = juce::jmin<int64_t> (win, total - start);
            for (int64_t i = 0; i < win; ++i)
            {
                const int64_t idx = start + i;
                const float l = idx < total ? input.getSample (0, (int) idx) : 0.0f;
                const float r = (ch > 1 && idx < total) ? input.getSample (1, (int) idx) : l;
                interleaved[(size_t) (2 * i)]     = l;
                interleaved[(size_t) (2 * i + 1)] = r;
            }
            if (! impl->runWindow (interleaved.data(), win, outWin, shouldCancel))
            {
                // runWindow's own early-return (before touching the model) fires on
                // the SAME predicate as cancellation, so a cancelled window used to
                // be reported as "Inference failed" — a live model reporting a
                // fabricated error for doing exactly what it was told to do.
                message = ((shouldCancel && shouldCancel()) || impl->cancellationRequested.load (std::memory_order_acquire))
                        ? "Neural separation cancelled" : "Inference failed";
                return false;
            }

            for (int64_t i = 0; i < n; ++i)
            {
                // Periodic (DFT-even) Hann: non-zero at both endpoints, so global
                // sample 0 (and the final sample) aren't forced to silence, and it
                // sums to a constant under 50% overlap (proper COLA).
                const float w = stemWindowWeight (i, win);
                const int64_t idx = start + i;
                if (idx >= total) break;
                norm[(size_t) idx] += w;
                for (int s = 0; s < 4; ++s)
                {
                    outs[s]->addSample (0, (int) idx, w * outWin[(size_t) s][(size_t) i]);
                    outs[s]->addSample (1, (int) idx, w * outWin[(size_t) s][(size_t) (win + i)]);
                }
            }
            if (onProgress) onProgress (juce::jlimit (0.0f, 1.0f, (float) (start + n) / (float) total));
        }
        // Normalise the overlap-add.
        for (int i = 0; i < total; ++i)
        {
            if ((i & 0x3ffff) == 0 && shouldCancel && shouldCancel())
            { message = "Neural separation cancelled"; return false; }
            const float g = stemOverlapGain (norm[(size_t) i]);
            for (auto* b : outs) { b->setSample (0, i, b->getSample (0, i) * g); b->setSample (1, i, b->getSample (1, i) * g); }
        }
    }
    catch (const Ort::Exception& e)
    {
        // A SetTerminate()'d Session::Run throws an Ort::Exception — indistinguishable
        // from a real inference failure by type, so check whether cancellation was
        // actually in flight rather than report a fabricated model error for a
        // deliberate cancel. This is exactly the message runWindow's own early-return
        // uses above, for the same reason.
        const bool wasCancelled = (shouldCancel && shouldCancel())
                                 || impl->cancellationRequested.load (std::memory_order_acquire);
        message = wasCancelled ? "Neural separation cancelled" : (juce::String ("ONNX run failed: ") + e.what());
        return false;
    }
    catch (const std::exception& e) { message = juce::String ("ONNX run failed: ") + e.what(); return false; }

    message = "Neural separation complete";
    if (onProgress) onProgress (1.0f);
    return true;
}

bool NeuralStemEngine::separateStreaming (const juce::AudioBuffer<float>& input, double sampleRate,
                                          int64_t playheadSample,
                                          const SegmentCallback& onSegment,
                                          const std::function<void(float)>& onProgress,
                                          juce::String& message,
                                          std::function<bool()> shouldCancel,
                                          std::function<int64_t()> currentPlayhead,
                                          std::function<std::vector<int64_t>()> focusPoints)
{
    if (! isAvailable()) { message = "Neural engine has no model loaded"; return false; }
    if (std::abs (sampleRate - 44100.0) > 0.01 || ! std::isfinite (sampleRate))
    { message = "Progressive preview requires 44.1 kHz; use resampled full preparation"; return false; }
    const Impl::Operation operation (*impl);
    if (operation.error.isNotEmpty()) { message = operation.error; return false; }

    const int64_t total = input.getNumSamples();
    if (total < 16) { message = "Input too short"; return false; }
    if (onProgress) onProgress (0.001f);

    // Windows sit on separate()'s grid (start k*hop, hop = win - win/4) and are
    // blended with the same periodic-Hann weights, in the same float operations
    // and order, so the finished result equals separate() sample for sample.
    // These used to be independent, non-overlapping windows: every 7.8 s the
    // stems restarted with no left context, and runNeuralSeparationStreaming
    // wrote that seamed preview into the WAV cache that prints and exports read.
    //
    // Tile k = [k*hop, (k+1)*hop) (the last runs to the end). Only its first
    // win/4 samples are covered by two windows (k-1 and k); the rest belongs to
    // window k alone. When window k-1 is not done yet (the first window after the
    // playhead, or after a seek), the head is published from window k alone and
    // published again, blended, once k-1 lands. A caller that copies segments by
    // start position therefore ends with the final result.
    const int64_t win = impl->windowSamples > 0 ? impl->windowSamples
                                                : (int64_t) juce::jmin ((int) total, (int) (10.0 * 44100.0));
    const int64_t hop = juce::jmax<int64_t> (1, win - win / 4);
    const int64_t overlap = win - hop;
    const int64_t numSegs = (total + hop - 1) / hop;
    auto tileEnd = [&] (int64_t k) { return k == numSegs - 1 ? total : juce::jmin (total, (k + 1) * hop); };
    auto headLength = [&] (int64_t k) { return k > 0 ? juce::jmin (overlap, tileEnd (k) - k * hop) : (int64_t) 0; };

    // Playhead-first segment order: the segment containing the playhead, forward to
    // the end, then wrap to cover everything before it.
    const int64_t startSeg = juce::jlimit<int64_t> (0, numSegs - 1, playheadSample / hop);
    std::vector<int64_t> order;
    order.reserve ((size_t) numSegs);
    for (int64_t s = startSeg; s < numSegs; ++s) order.push_back (s);
    for (int64_t s = 0; s < startSeg; ++s)       order.push_back (s);

    // Planar [L | R] slices of `overlap` samples per stem.
    using Slice = std::array<std::vector<float>, 4>;
    std::map<int64_t, Slice> tails;   // window k over tile k+1's head, until k+1 has used it
    std::map<int64_t, Slice> heads;   // window k over its own head, while window k-1 is pending
    std::vector<char> done ((size_t) numSegs, 0);
    double secondsPerWindow = 0.0;   // running estimate; 0 until the first window is timed
    double playheadSpeed = 0.0, lastPlayheadMs = 0.0;   // source samples per wall sample
    int64_t lastPlayhead = 0;

    std::vector<float> interleaved ((size_t) (2 * win));
    std::array<std::vector<float>, 4> outWin;
    juce::AudioBuffer<float> segBuf[4];
    const int ch = input.getNumChannels();

    auto slice = [&] (int64_t from, int64_t n)
    {
        Slice out;
        for (int s = 0; s < 4; ++s)
        {
            out[(size_t) s].resize ((size_t) (2 * overlap));
            for (int c = 0; c < 2; ++c)
                for (int64_t i = 0; i < n; ++i)
                    out[(size_t) s][(size_t) (c * overlap + i)] = outWin[(size_t) s][(size_t) (c * win + from + i)];
        }
        return out;
    };
    // Same arithmetic as separate(): acc = 0; acc += w_{k-1} x_{k-1}; acc += w_k x_k; out = acc * (1 / norm).
    auto blendHead = [&] (const Slice& previousTail, const Slice& ownHead, int64_t n)
    {
        for (int64_t i = 0; i < n; ++i)
        {
            const float wa = stemWindowWeight (hop + i, win), wb = stemWindowWeight (i, win);
            float norm = 0.0f; norm += wa; norm += wb;
            const float g = stemOverlapGain (norm);
            for (int s = 0; s < 4; ++s)
                for (int c = 0; c < 2; ++c)
                {
                    // Products in their own statements: no FMA contraction, so the
                    // rounding matches separate()'s addSample (w * x) exactly.
                    const float pa = wa * previousTail[(size_t) s][(size_t) (c * overlap + i)];
                    const float pb = wb * ownHead[(size_t) s][(size_t) (c * overlap + i)];
                    float acc = 0.0f;
                    acc += pa;
                    acc += pb;
                    segBuf[s].setSample (c, (int) i, acc * g);
                }
        }
    };

    try
    {
        for (size_t k = 0; k < order.size(); ++k)
        {
            if (shouldCancel && shouldCancel()) { message = "Neural streaming separation cancelled"; return false; }
            // A cue jump changes the next job, not only the initial ordering.
            // Already completed segments are not recomputed by this pass.
            // Aim at where the playhead will be when this window lands, not where it
            // is now: when a window takes longer than the audio it covers (a busy
            // machine), aiming at "now" never lands under the playhead at all.
            // The playhead's speed is read from successive positions: a paused deck
            // gets no lead (its own segment next), one that jumped counts as playing.
            if (currentPlayhead)
            {
                const auto position = currentPlayhead();
                const double wallNow = juce::Time::getMillisecondCounterHiRes();
                if (lastPlayheadMs > 0.0)
                {
                    const double elapsed = 0.001 * (wallNow - lastPlayheadMs) * sampleRate;
                    const double moved = (double) (position - lastPlayhead);
                    playheadSpeed = elapsed <= 0.0 ? playheadSpeed
                                  : (moved < 0.0 || moved > 2.0 * elapsed) ? 1.0
                                  : juce::jlimit (0.0, 1.5, moved / elapsed);
                }
                lastPlayhead = position; lastPlayheadMs = wallNow;
                const auto lead = (int64_t) (playheadSpeed * secondsPerWindow * sampleRate);
                auto wanted = juce::jlimit<int64_t> (0, numSegs - 1, (position + lead) / hop);
                // The playhead's window and the one after it done: hot cues and loop
                // starts come next, before the rest of the song.
                if (focusPoints && done[(size_t) wanted] && done[(size_t) juce::jmin (numSegs - 1, wanted + 1)])
                    for (const auto point : focusPoints())
                        if (const auto seg = juce::jlimit<int64_t> (0, numSegs - 1, point / hop); ! done[(size_t) seg])
                        { wanted = seg; break; }
                stemdeck::prioritizeStemSegment (order, k, wanted, numSegs);
            }
            const double windowStartMs = juce::Time::getMillisecondCounterHiRes();
            const int64_t seg = order[k];
            const int64_t segStart = seg * hop;
            const int64_t n = tileEnd (seg) - segStart;
            for (int64_t i = 0; i < win; ++i)
            {
                const int64_t idx = segStart + i;
                const float l = idx < total ? input.getSample (0, (int) idx) : 0.0f;
                const float r = (ch > 1 && idx < total) ? input.getSample (1, (int) idx) : l;
                interleaved[(size_t) (2 * i)]     = l;
                interleaved[(size_t) (2 * i + 1)] = r;
            }
            if (! impl->runWindow (interleaved.data(), win, outWin, shouldCancel))
            {
                message = ((shouldCancel && shouldCancel()) || impl->cancellationRequested.load (std::memory_order_acquire))
                        ? "Neural separation cancelled" : "Inference failed";
                return false;
            }
            {
                const double took = 0.001 * (juce::Time::getMillisecondCounterHiRes() - windowStartMs);
                secondsPerWindow = secondsPerWindow <= 0.0 ? took : 0.5 * secondsPerWindow + 0.5 * took;
            }

            // The tile: window k alone, in separate()'s single-window form (w x) * (1 / w).
            for (int s = 0; s < 4; ++s) segBuf[s].setSize (2, (int) n, false, false, true);
            for (int64_t i = 0; i < n; ++i)
            {
                const float w = stemWindowWeight (i, win);
                float norm = 0.0f; norm += w;
                const float g = stemOverlapGain (norm);
                for (int s = 0; s < 4; ++s)
                    for (int c = 0; c < 2; ++c)
                    {
                        const float p = w * outWin[(size_t) s][(size_t) (c * win + i)];
                        float acc = 0.0f;
                        acc += p;
                        segBuf[s].setSample (c, (int) i, acc * g);
                    }
            }
            const int64_t head = headLength (seg);
            if (head > 0)
            {
                auto own = slice (0, head);
                if (done[(size_t) (seg - 1)])
                {
                    blendHead (tails[seg - 1], own, head);
                    tails.erase (seg - 1);
                }
                else
                {
                    heads[seg] = std::move (own);   // provisional head published below
                }
            }
            if (seg + 1 < numSegs)
                tails[seg] = slice (hop, headLength (seg + 1));
            done[(size_t) seg] = 1;
            if (onSegment) onSegment (segStart, segBuf[0], segBuf[1], segBuf[2], segBuf[3]);

            // The next tile was published before this window existed: finish its head.
            if (seg + 1 < numSegs && done[(size_t) (seg + 1)])
            {
                const int64_t nextHead = headLength (seg + 1);
                for (int s = 0; s < 4; ++s) segBuf[s].setSize (2, (int) nextHead, false, false, true);
                blendHead (tails[seg], heads[seg + 1], nextHead);
                tails.erase (seg);
                heads.erase (seg + 1);
                if (onSegment) onSegment ((seg + 1) * hop, segBuf[0], segBuf[1], segBuf[2], segBuf[3]);
            }
            if (onProgress) onProgress (juce::jlimit (0.0f, 1.0f, (float) (k + 1) / (float) order.size()));
        }
    }
    catch (const Ort::Exception& e)
    {
        // A SetTerminate()'d Session::Run throws an Ort::Exception — indistinguishable
        // from a real inference failure by type, so check whether cancellation was
        // actually in flight rather than report a fabricated model error for a
        // deliberate cancel. This is exactly the message runWindow's own early-return
        // uses above, for the same reason.
        const bool wasCancelled = (shouldCancel && shouldCancel())
                                 || impl->cancellationRequested.load (std::memory_order_acquire);
        message = wasCancelled ? "Neural separation cancelled" : (juce::String ("ONNX run failed: ") + e.what());
        return false;
    }
    catch (const std::exception& e) { message = juce::String ("ONNX run failed: ") + e.what(); return false; }

    message = "Streaming separation complete";
    if (onProgress) onProgress (1.0f);
    return true;
}

// ═════════════════════════════════════════════════════════════════════════════
#else   // ONNX not compiled in — stub that always reports unavailable.

struct NeuralStemEngine::Impl {};
NeuralStemEngine::NeuralStemEngine() = default;
NeuralStemEngine::~NeuralStemEngine() = default;
bool NeuralStemEngine::isAvailable() const noexcept { return false; }
bool NeuralStemEngine::loadModel (const juce::File&, juce::String& message)
{ message = "Built without ONNX Runtime"; return false; }
bool NeuralStemEngine::separate (const juce::AudioBuffer<float>&, double,
                                 juce::AudioBuffer<float>&, juce::AudioBuffer<float>&,
                                 juce::AudioBuffer<float>&, juce::AudioBuffer<float>&,
                                 const std::function<void(float)>&, juce::String& message,
                                 std::function<bool()>)
{ message = "Built without ONNX Runtime"; return false; }
bool NeuralStemEngine::separateStreaming (const juce::AudioBuffer<float>&, double, int64_t,
                                          const SegmentCallback&,
                                          const std::function<void(float)>&, juce::String& message,
                                          std::function<bool()>, std::function<int64_t()>,
                                          std::function<std::vector<int64_t>()>)
{ message = "Built without ONNX Runtime"; return false; }
void NeuralStemEngine::cancelPending() noexcept {}

#endif
