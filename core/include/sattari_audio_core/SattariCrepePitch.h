#pragma once

// =============================================================================
//  Sattari Audio Suite — CREPE-class neural pitch tracker (optional ONNX)
// -----------------------------------------------------------------------------
//  CREPE (Kim et al., ICASSP 2018) is a CNN that maps a 1024-sample frame at
//  16 kHz to a 360-bin pitch "salience" vector (20-cent resolution, C1..B7). It
//  is the current accuracy leader for monophonic pitch — it tracks breathy /
//  noisy vocals without the octave jumps that trip up autocorrelation and even
//  YIN, which is exactly the failure mode that makes correction feel "off".
//
//  This wrapper drives a CREPE-format ONNX model behind the same seam as the
//  stem separator (cmake/SattariOnnx.cmake -> SATTARI_HAS_ONNX). Auto Pitch's
//  neural build embeds the pinned MIT CREPE-tiny model; the wrapper also accepts
//  a file or memory model with input [N,1024] float32 and output [N,360]. When
//  ONNX is absent, or no model loads, isAvailable() is false and the caller keeps
//  using the built-in YIN detector — zero hard dependency for other products.
//
//  The salience->frequency DECODE (the bug-prone part) is a pure-std free
//  function, compiled and unit-tested regardless of the ONNX backend
//  (core/tests/crepe_pitch_contract.cpp).
// =============================================================================

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#if SATTARI_HAS_ONNX
 #include <sattari_audio_core/SattariOnnxPath.h>
 #include <onnxruntime_cxx_api.h>
#endif

namespace sattari::dsp
{

// CREPE bin -> cents. The 360 bins are the reference CREPE mapping:
//   cents(i) = 1997.3794084376191 + 20 * i         (20-cent spacing from ~C1)
// and frequency = 10 * 2^(cents / 1200).
inline double crepeBinToCents (int bin) noexcept
{
    return 1997.3794084376191 + 20.0 * (double) bin;
}
inline double crepeCentsToHz (double cents) noexcept
{
    return 10.0 * std::pow (2.0, cents / 1200.0);
}

struct CrepePitch
{
    float frequencyHz = 0.0f;
    float confidence  = 0.0f;   // max salience in [0,1]
    bool  voiced      = false;
};

// Single-producer/single-consumer ownership exchange. The producer writes only
// its back frame and the consumer reads only its front frame. The atomic middle
// slot transfers ownership; neither thread can overwrite a frame being copied.
// prepare requires both threads to be stopped. Stream resets are represented
// by a new generation in an ordinary published frame instead.
class CrepeFrameExchange
{
public:
    static_assert (std::atomic<int>::is_always_lock_free,
                   "CREPE frame ownership requires lock-free index exchange");
    static constexpr int frameSize = 1024;
    struct Frame
    {
        std::array<float, frameSize> samples {};
        std::uint64_t generation = 0;
        std::uint64_t endSample = 0;
    };

    void prepare() noexcept
    {
        frames = {};
        back = 0;
        front = 2;
        middle.store (1, std::memory_order_relaxed);
        haveFront = false;
    }

    Frame& producerFrame() noexcept { return frames[(std::size_t) back]; }

    void publish() noexcept
    {
        back = middle.exchange (back | fresh, std::memory_order_acq_rel) & indexMask;
    }

    bool copyLatest (Frame& destination) noexcept
    {
        if ((middle.load (std::memory_order_acquire) & fresh) != 0)
        {
            front = middle.exchange (front, std::memory_order_acq_rel) & indexMask;
            haveFront = true;
        }
        if (! haveFront)
            return false;
        destination = frames[(std::size_t) front];
        return true;
    }

private:
    static constexpr int fresh = 4, indexMask = 3;
    std::array<Frame, 3> frames {};
    std::atomic<int> middle { 1 };
    int back = 0, front = 2;
    bool haveFront = false;
};

// Decode a 360-bin CREPE salience vector to a frequency, using the reference
// local-weighted-average of cents around the argmax (±4 bins). Pure std — this
// is what the contract test locks down. `voicedThreshold` gates on the peak
// salience so unvoiced frames return voiced=false.
inline CrepePitch decodeCrepeSalience (const float* salience, int num = 360,
                                       float voicedThreshold = 0.5f) noexcept
{
    CrepePitch r;
    if (salience == nullptr || num <= 0)
        return r;

    int center = 0;
    float peak = salience[0];
    for (int i = 1; i < num; ++i)
        if (salience[i] > peak) { peak = salience[i]; center = i; }

    r.confidence = std::clamp (peak, 0.0f, 1.0f);

    const int start = std::max (0, center - 4);
    const int end   = std::min (num - 1, center + 4);
    double productSum = 0.0, weightSum = 0.0;
    for (int i = start; i <= end; ++i)
    {
        const double w = std::max (0.0f, salience[i]);
        productSum += w * crepeBinToCents (i);
        weightSum  += w;
    }
    if (weightSum <= 1.0e-9)
        return r;

    const double cents = productSum / weightSum;
    r.frequencyHz = (float) crepeCentsToHz (cents);
    r.voiced      = r.confidence >= voicedThreshold;
    return r;
}

// Full neural tracker. Realtime-ish: keeps a native-rate ring, resamples the
// most recent ~64 ms to 16 kHz (1024 samples), runs the model, decodes. Heavy
// relative to YIN — gate analyse() on a hop counter, and prefer running it on a
// worker for offline analysis. isAvailable() is false unless a model loaded.
class CrepePitchTracker
{
public:
    static constexpr int kFrame    = 1024;   // CREPE input length
    static constexpr int kModelSr  = 16000;  // CREPE input rate

    void prepare (double sampleRate)
    {
        sr = sampleRate > 0.0 ? sampleRate : 44100.0;
        // Native samples spanning one 16 kHz model frame, plus a little slack.
        const int nativeSpan = (int) std::ceil ((double) kFrame * sr / (double) kModelSr) + 8;
        ringLen = 1; while (ringLen < nativeSpan) ringLen <<= 1;
        ring.assign ((size_t) ringLen, 0.0f);
        frame.assign ((size_t) kFrame, 0.0f);
        pos = 0;
        inputGeneration = 1;
        inputSamples = 0;
        analysedGeneration = 0;
        exchange.prepare();
        publishInputFrame();
        clearPitchHistory();
    }

    void reset()
    {
        // Producer-side reset: the worker may still be analysing its exclusively
        // owned snapshot. It clears median history when adopting this generation.
        std::fill (ring.begin(), ring.end(), 0.0f);
        pos = 0;
        inputSamples = 0;
        ++inputGeneration;
        publishInputFrame();
    }

    bool isAvailable() const noexcept
    {
       #if SATTARI_HAS_ONNX
        return session != nullptr;
       #else
        return false;
       #endif
    }

    bool loadModel (const std::string& onnxModelPath)
    {
       #if SATTARI_HAS_ONNX
        // A host may call prepareToPlay repeatedly. Tear down the old session
        // before replacing its environment; ONNX Runtime requires the Env to
        // outlive every Session created from it.
        clearModel();
        try
        {
            env = std::make_unique<Ort::Env> (ORT_LOGGING_LEVEL_WARNING, "sattari-crepe");
            Ort::SessionOptions opts;
            opts.SetIntraOpNumThreads (1);
            opts.SetGraphOptimizationLevel (GraphOptimizationLevel::ORT_ENABLE_ALL);
            const auto nativePath = sattari::onnx::nativeModelPath (onnxModelPath);
            session = std::make_unique<Ort::Session> (*env, nativePath.c_str(), opts);
            return finishModelLoad();
        }
        catch (...) { clearModel(); return false; }
       #else
        (void) onnxModelPath; return false;
       #endif
    }

    // Load an embedded ONNX model without writing it to a temporary file. This
    // is the shipping path: every neural Auto Pitch bundle carries the exact,
    // hash-locked CREPE model that was validated with the binary.
    bool loadModel (const void* onnxModelData, std::size_t onnxModelBytes)
    {
       #if SATTARI_HAS_ONNX
        clearModel();
        if (onnxModelData == nullptr || onnxModelBytes == 0)
            return false;
        try
        {
            env = std::make_unique<Ort::Env> (ORT_LOGGING_LEVEL_WARNING, "sattari-crepe");
            Ort::SessionOptions opts;
            opts.SetIntraOpNumThreads (1);
            opts.SetGraphOptimizationLevel (GraphOptimizationLevel::ORT_ENABLE_ALL);
            session = std::make_unique<Ort::Session> (*env, onnxModelData, onnxModelBytes, opts);
            return finishModelLoad();
        }
        catch (...) { clearModel(); return false; }
       #else
        (void) onnxModelData; (void) onnxModelBytes; return false;
       #endif
    }

    // Producer only. Native history never crosses threads; publishing a complete
    // fixed-size analysis frame is bounded and does not allocate or wait.
    void pushBlock (const float* mono, int numSamples)
    {
        if (ringLen <= 0 || mono == nullptr || numSamples <= 0) return;
        int p = pos;
        for (int i = 0; i < numSamples; ++i)
        {
            ring[(size_t) p] = mono[i];
            p = (p + 1) & (ringLen - 1);
        }
        pos = p;
        inputSamples += (std::uint64_t) numSamples;
        publishInputFrame();
    }

    // Resample the newest frame to 16 kHz, normalise, run the model, decode.
    // Returns voiced=false (and does no work) when no model is available.
    CrepePitch analyse (float voicedThreshold = 0.5f)
    {
        CrepePitch r;
       #if SATTARI_HAS_ONNX
        if (! isAvailable() || ringLen <= 0) return r;

        CrepeFrameExchange::Frame input;
        if (! exchange.copyLatest (input)) return r;
        if (analysedGeneration != input.generation)
        {
            clearPitchHistory();
            analysedGeneration = input.generation;
        }
        double mean = 0.0;
        for (int i = 0; i < kFrame; ++i)
        {
            const float v = input.samples[(size_t) i];
            frame[(size_t) i] = v;
            mean += v;
        }
        // CREPE normalises each frame to zero mean, unit std.
        mean /= (double) kFrame;
        double var = 0.0;
        for (int i = 0; i < kFrame; ++i) { const double d = frame[(size_t) i] - mean; var += d * d; }
        const double stdv = std::sqrt (std::max (1.0e-8, var / (double) kFrame));
        const float inv = (float) (1.0 / stdv);
        for (int i = 0; i < kFrame; ++i)
            frame[(size_t) i] = (float) ((frame[(size_t) i] - mean) * inv);

        try
        {
            const char* inNames[]  = { inputName.c_str() };
            const char* outNames[] = { outputName.c_str() };
            auto memInfo = Ort::MemoryInfo::CreateCpu (OrtArenaAllocator, OrtMemTypeDefault);
            const std::array<int64_t, 2> shape { 1, (int64_t) kFrame };
            auto inTensor = Ort::Value::CreateTensor<float> (memInfo, frame.data(), frame.size(),
                                                             shape.data(), shape.size());
            auto out = session->Run (Ort::RunOptions { nullptr }, inNames, &inTensor, 1, outNames, 1);
            const float* sal = out[0].GetTensorMutableData<float>();
            r = smoothDecodedPitch (decodeCrepeSalience (sal, 360, voicedThreshold));
        }
        catch (...) { /* leave r unvoiced on any inference error */ }
       #else
        (void) voicedThreshold;
       #endif
        return r;
    }

private:
    void publishInputFrame() noexcept
    {
        if (ringLen <= 0) return;
        auto& output = exchange.producerFrame();
        const double step = sr / (double) kModelSr;
        const double start = (double) pos - (double) kFrame * step;
        const int mask = ringLen - 1;
        for (int i = 0; i < kFrame; ++i)
        {
            const double sample = start + (double) i * step;
            const int index = (int) std::floor (sample);
            const double fraction = sample - index;
            output.samples[(size_t) i] = (float) ((1.0 - fraction) * ring[(size_t) (index & mask)]
                                                      + fraction * ring[(size_t) ((index + 1) & mask)]);
        }
        output.generation = inputGeneration;
        output.endSample = inputSamples;
        exchange.publish();
    }

    void clearPitchHistory() noexcept
    {
        pitchHistory.fill (0.0f);
        pitchHistoryCount = 0;
        pitchHistoryWrite = 0;
        consecutiveUnvoiced = 0;
    }

    // A causal 3-frame median removes isolated CNN-bin/octave spikes. A real
    // note transition wins after its second frame, so the price is only one
    // neural hop while sustained vibrato and slides remain intact.
    CrepePitch smoothDecodedPitch (CrepePitch result) noexcept
    {
        if (! result.voiced || result.frequencyHz <= 0.0f)
        {
            if (++consecutiveUnvoiced >= 3)
                clearPitchHistory();
            return result;
        }

        consecutiveUnvoiced = 0;
        const float cents = 1200.0f * std::log2 (result.frequencyHz);
        pitchHistory[(size_t) pitchHistoryWrite] = cents;
        pitchHistoryWrite = (pitchHistoryWrite + 1) % (int) pitchHistory.size();
        pitchHistoryCount = std::min ((int) pitchHistory.size(), pitchHistoryCount + 1);
        if (pitchHistoryCount == (int) pitchHistory.size())
        {
            auto sorted = pitchHistory;
            std::sort (sorted.begin(), sorted.end());
            result.frequencyHz = std::pow (2.0f, sorted[1] / 1200.0f);
        }
        return result;
    }

    double sr = 44100.0;
    int    ringLen = 0;
    int pos = 0;                         // producer-owned native history
    std::uint64_t inputGeneration = 1, inputSamples = 0;
    std::uint64_t analysedGeneration = 0; // consumer-owned median generation
    CrepeFrameExchange exchange;
    std::vector<float> ring, frame;
    std::array<float, 3> pitchHistory {};
    int pitchHistoryCount = 0, pitchHistoryWrite = 0, consecutiveUnvoiced = 0;
   #if SATTARI_HAS_ONNX
    void clearModel() noexcept
    {
        session.reset();
        env.reset();
        inputName.clear();
        outputName.clear();
    }

    bool finishModelLoad()
    {
        if (session == nullptr || session->GetInputCount() != 1 || session->GetOutputCount() != 1)
        {
            clearModel();
            return false;
        }

        // TensorTypeAndShapeInfo is an unowned view into TypeInfo in ORT 1.22;
        // keep the owning wrappers alive until all shape reads are complete.
        const auto inputType = session->GetInputTypeInfo (0);
        const auto outputType = session->GetOutputTypeInfo (0);
        const auto inputInfo = inputType.GetTensorTypeAndShapeInfo();
        const auto outputInfo = outputType.GetTensorTypeAndShapeInfo();
        const auto inputShape = inputInfo.GetShape();
        const auto outputShape = outputInfo.GetShape();
        if (inputInfo.GetElementType() != ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT
            || outputInfo.GetElementType() != ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT
            || inputShape.size() != 2 || inputShape.back() != kFrame
            || outputShape.size() != 2 || outputShape.back() != 360)
        {
            clearModel();
            return false;
        }

        Ort::AllocatorWithDefaultOptions allocator;
        const auto input = session->GetInputNameAllocated (0, allocator);
        const auto output = session->GetOutputNameAllocated (0, allocator);
        inputName = input.get();
        outputName = output.get();
        if (inputName.empty() || outputName.empty())
        {
            clearModel();
            return false;
        }
        return true;
    }

    std::unique_ptr<Ort::Env>     env;
    std::unique_ptr<Ort::Session> session;
    std::string inputName, outputName;
   #endif
};

} // namespace sattari::dsp
