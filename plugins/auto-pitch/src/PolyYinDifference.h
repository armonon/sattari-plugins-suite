#pragma once

namespace sattari::poly
{
namespace detail
{
// Keep the original float tail/remainder expressions: replacing those with
// double loads can change compiler contraction at the vector/scalar boundary.
template <typename Sample>
inline void yinDifferenceBatched (const float* frame, const Sample* commonFrame,
                                  int length, int maxLag, double* cmndf) noexcept
{
    constexpr int width = 16;
    cmndf[0] = 1.0;
    double runningSum = 0.0;
    int tau = 1;
    for (; tau + width - 1 <= maxLag; tau += width)
    {
        double sums[width] {};
        const int commonLength = length - tau - (width - 1);
        for (int i = 0; i < commonLength; ++i)
        {
            const double sample = (double) commonFrame[i];
            for (int lane = 0; lane < width; ++lane)
            {
                const double difference = sample - (double) commonFrame[i + tau + lane];
                sums[lane] += difference * difference;
            }
        }
        for (int lane = 0; lane < width; ++lane)
        {
            const int lag = tau + lane;
            for (int i = commonLength; i < length - lag; ++i)
            {
                const double difference = (double) frame[i] - (double) frame[i + lag];
                sums[lane] += difference * difference;
            }
            runningSum += sums[lane];
            cmndf[lag] = runningSum > 0.0 ? sums[lane] * (double) lag / runningSum : 1.0;
        }
    }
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
}
} // namespace detail

// Evaluate independent lags together without reassociating any lag's sum.
// Convert the normal 2048-sample frame once rather than converting its floats
// again for every lag. The fixed scratch stays on the stack; no audio-thread
// allocation or persistent state is introduced. A larger frame retains the
// original float implementation, so the helper gains no new size precondition.
// Only POLY's companion mono tracker uses this; mono correction is unchanged.
// Frame size, lag range, overlap, CMNDF and analysis timing are all preserved.
inline void yinDifference (const float* frame, int length, int maxLag, double* cmndf) noexcept
{
    constexpr int convertedCapacity = 2048;
    if (length > convertedCapacity || maxLag < 16)
    {
        detail::yinDifferenceBatched (frame, frame, length, maxLag, cmndf);
        return;
    }

    alignas (64) double converted[convertedCapacity];
    for (int i = 0; i < length; ++i)
        converted[i] = (double) frame[i];
    detail::yinDifferenceBatched (frame, converted, length, maxLag, cmndf);
}
} // namespace sattari::poly
