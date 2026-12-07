#pragma once
#include <algorithm>
#include <cstdint>

namespace sattari::poly
{
// Split only the double common loop across adjacent processing quanta.
// The caller supplies the first 1920 samples of the exact future 2048-sample
// frame. Those samples must remain identical when complete() consumes the cache.
// A generation token rejects stale caches after resets/skipped analysis events.
class YinPrefix2048
{
public:
    static constexpr int length = 2048;
    static constexpr int known = 1920;
    static constexpr int width = 16;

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
        invalidate();
        if (maxLag < width || maxLag > length - 2)
            return false;
        for (int i = 0; i < known; ++i)
            converted[i] = (double) knownFrame[i];
        for (int tau = 1; tau + width - 1 <= maxLag; tau += width)
        {
            double sums[width] {};
            const int prefixLength = std::max (0, known - tau - (width - 1));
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
            const int commonLength = length - tau - (width - 1);
            const int prefixLength = std::max (0, known - tau - (width - 1));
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
                // Preserve the production float-load tail expression and its
                // original start; moving this to prepare could alter contraction.
                for (int i = commonLength; i < length - lag; ++i)
                {
                    const double difference = (double) frame[i] - (double) frame[i + lag];
                    sums[lane] += difference * difference;
                }
                runningSum += sums[lane];
                cmndf[lag] = runningSum > 0.0 ? sums[lane] * (double) lag / runningSum : 1.0;
            }
        }
        // Scalar remainder lags stay wholly in this final phase, so the
        // compiler sees the same float-loop boundary as the production helper.
        for (; tau <= maxLag; ++tau)
        {
            double sum = 0.0;
            for (int i = 0; i < length - tau; ++i)
            {
                const double difference = (double) frame[i] - (double) frame[i + tau];
                sum += difference * difference;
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
} // namespace sattari::poly
