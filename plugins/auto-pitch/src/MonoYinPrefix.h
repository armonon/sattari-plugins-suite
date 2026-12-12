#pragma once
#include <algorithm>
#include <cstdint>
#include <cmath>

namespace sattari::mono
{
// Split only the double common loop across adjacent processing quanta.
// The caller supplies the first 1920 samples of the exact future 2048-sample
// frame. Those samples must remain identical when complete() consumes the cache.
// A generation token rejects stale caches after resets/skipped analysis events.
// The mono helper preserves the original Studio scalar rounding: nonfused
// bulk rounded down to four terms, followed by arm64's final0–3 fused terms.
class YinPrefix2048
{
public:
    static constexpr int length = 2048;
    static constexpr int known = 1920;
    static constexpr int width = 64;

    #if defined(__APPLE__) && defined(__clang__) && (defined(__aarch64__) || defined(__x86_64__))
    static constexpr bool supported = true;
    #else
    static constexpr bool supported = false;
    #endif

    // Host preparation only: establish backing pages before any audio callback
    // writes the cache. A seek/mode change only needs cheap invalidation below.
    void prepareStorage() noexcept
    {
        // These writes intentionally touch storage even though prepare() will
        // overwrite the values; do not let dead-store elimination remove them.
        volatile double* convertedStorage = converted;
        volatile double* partialStorage = partial;
        for (int i = 0; i < length; ++i)
        {
            convertedStorage[i] = 0.0;
            partialStorage[i] = 0.0;
        }
        invalidate();
    }

    void invalidate() noexcept { ready = false; }

    bool prepare (const float* knownFrame, int maxLag, std::uint64_t generation) noexcept
    {
        #if defined(__clang__)
        #pragma clang fp contract(off)
        #endif
        invalidate();
        if (! supported || maxLag < width || maxLag > length - 2)
            return false;
        for (int i = 0; i < known; ++i)
            converted[i] = (double) knownFrame[i];
        for (int tau = 1; tau + width - 1 <= maxLag; tau += width)
        {
            double sums[width] {};
            const int prefixLength = std::max (0, (known - tau - (width - 1)) & ~3);
            for (int i = 0; i < prefixLength; ++i)
            {
                const double sample = converted[i];
                for (int lane = 0; lane < width; ++lane)
                {
                    const double difference = sample - converted[i + tau + lane];
                    sums[lane] += difference * difference;
                }
            }
            for (int lane = 0; lane < width; ++lane)
                partial[tau + lane] = sums[lane];
        }
        cachedMaxLag = maxLag;
        cachedGeneration = generation;
        ready = true;
        return true;
    }

    // A miss never writes output. The caller then invokes the current full
    // helper, preserving behavior during parameter changes or discontinuities.
    bool complete (const float* frame, int maxLag, std::uint64_t generation,
                   double* cmndf) noexcept
    {
        #if defined(__clang__)
        #pragma clang fp contract(off)
        #endif
        const bool hit = ready && cachedMaxLag == maxLag && cachedGeneration == generation;
        invalidate();
        if (! hit) return false;
        for (int i = known; i < length; ++i)
            converted[i] = (double) frame[i];
        cmndf[0] = 1.0;
        double runningSum = 0.0;
        int tau = 1;
        for (; tau + width - 1 <= maxLag; tau += width)
        {
            double sums[width];
            for (int lane = 0; lane < width; ++lane)
                sums[lane] = partial[tau + lane];
            const int commonLength = (length - tau - (width - 1)) & ~3;
            const int prefixLength = std::max (0, (known - tau - (width - 1)) & ~3);
            for (int i = prefixLength; i < commonLength; ++i)
            {
                const double sample = converted[i];
                for (int lane = 0; lane < width; ++lane)
                {
                    const double difference = sample - converted[i + tau + lane];
                    sums[lane] += difference * difference;
                }
            }
            for (int lane = 0; lane < width; ++lane)
            {
                const int lag = tau + lane;
                const int plainEnd = (length - lag) & ~3;
                for (int i = commonLength; i < plainEnd; ++i)
                {
                    const double difference = converted[i] - converted[i + lag];
                    sums[lane] += difference * difference;
                }
                for (int i = plainEnd; i < length - lag; ++i)
                {
                    const double difference = converted[i] - converted[i + lag];
                    #if defined(__aarch64__)
                    sums[lane] = std::fma (difference, difference, sums[lane]);
                    #else
                    sums[lane] += difference * difference;
                    #endif
                }
                runningSum += sums[lane];
                cmndf[lag] = runningSum > 0.0 ? sums[lane] * (double) lag / runningSum : 1.0;
            }
        }
        // Remaining lags keep the exact full-helper arithmetic and execute in
        // this final phase. No target/RMS/voicing state is computed early.
        for (; tau <= maxLag; ++tau)
        {
            double sum = 0.0;
            const int plainEnd = (length - tau) & ~3;
            for (int i = 0; i < plainEnd; ++i)
            {
                const double difference = converted[i] - converted[i + tau];
                sum += difference * difference;
            }
            for (int i = plainEnd; i < length - tau; ++i)
            {
                const double difference = converted[i] - converted[i + tau];
                #if defined(__aarch64__)
                sum = std::fma (difference, difference, sum);
                #else
                sum += difference * difference;
                #endif
            }
            runningSum += sum;
            cmndf[tau] = runningSum > 0.0 ? sum * (double) tau / runningSum : 1.0;
        }
        return true;
    }

private:
    alignas (64) double converted[length];
    alignas (64) double partial[length];
    std::uint64_t cachedGeneration = 0;
    int cachedMaxLag = 0;
    bool ready = false;
};
} // namespace sattari::mono
