#pragma once
#include <cmath>

namespace sattari::mono
{
namespace detail
{
// Preserve the original portable implementation outside the qualified macOS
// compiler targets. Its contraction choices belong to that platform's compiler.
inline void yinDifferenceOriginal (const float* frame, int length, int maxLag, double* cmndf) noexcept
{
    cmndf[0] = 1.0;
    double runningSum = 0.0;
    for (int tau = 1; tau <= maxLag; ++tau)
    {
        double d = 0.0;
        const int limit = length - tau;
        for (int i = 0; i < limit; ++i)
        {
            const double diff = (double) frame[i] - (double) frame[i + tau];
            d += diff * diff;
        }
        runningSum += d;
        cmndf[tau] = runningSum > 0.0 ? d * (double) tau / runningSum : 1.0;
    }
}
// Explicitly preserve Apple clang's original scalar rounding: on arm64 the
// first floor(overlap/4)*4 squares are rounded before each ordered addition;
// only the final 0–3 terms are fused. The default x86_64 target has no FMA.
inline void yinDifferenceScalar (const float* frame, int length, int maxLag, double* cmndf) noexcept
{
    #if defined(__clang__)
    #pragma clang fp contract(off)
    #endif
    cmndf[0] = 1.0;
    double runningSum = 0.0;
    for (int tau = 1; tau <= maxLag; ++tau)
    {
        double d = 0.0;
        const int limit = length - tau;
        for (int i = 0; i < (limit & ~3); ++i)
        {
            const double diff = (double) frame[i] - (double) frame[i + tau];
            d += diff * diff;
        }
        for (int i = limit & ~3; i < limit; ++i)
        {
            const double diff = (double) frame[i] - (double) frame[i + tau];
            #if defined(__aarch64__)
            d = std::fma (diff, diff, d);
            #else
            d += diff * diff;
            #endif
        }
        runningSum += d;
        cmndf[tau] = runningSum > 0.0 ? d * (double) tau / runningSum : 1.0;
    }
}
} // namespace detail

// Independent lags share converted input loads; no per-lag sum is reassociated.
// The four-sample rounding boundary comes from the original shipping macOS
// scalar loop, and the exact oracle deliberately fails if compiler changes move
// it. Keep this separate from POLY's differently contracted historical helper.
// Preconditions match the original loop: 0 <= maxLag < length. Fixed scratch
// is bounded, stack-only and evaluated on the original analysis callback.
inline void yinDifference (const float* frame, int length, int maxLag, double* cmndf) noexcept
{
    #if defined(__clang__)
    #pragma clang fp contract(off)
    #endif
    #if ! defined(__APPLE__) || ! defined(__clang__) || (! defined(__aarch64__) && ! defined(__x86_64__))
    detail::yinDifferenceOriginal (frame, length, maxLag, cmndf);
    return;
    #endif
    constexpr int capacity = 2048, width = 64;
    if (length > capacity || maxLag < width)
    {
        detail::yinDifferenceScalar (frame, length, maxLag, cmndf);
        return;
    }
    alignas (64) double converted[capacity];
    for (int i = 0; i < length; ++i)
        converted[i] = (double) frame[i];
    cmndf[0] = 1.0;
    double runningSum = 0.0;
    int tau = 1;
    for (; tau + width - 1 <= maxLag; tau += width)
    {
        double sums[width] {};
        const int commonLength = (length - tau - (width - 1)) & ~3;
        for (int i = 0; i < commonLength; ++i)
        {
            const double sample = converted[i];
            for (int lane = 0; lane < width; ++lane)
            {
                const double diff = sample - converted[i + tau + lane];
                sums[lane] += diff * diff;
            }
        }
        for (int lane = 0; lane < width; ++lane)
        {
            const int lag = tau + lane;
            const int plainEnd = (length - lag) & ~3;
            for (int i = commonLength; i < plainEnd; ++i)
            {
                const double diff = converted[i] - converted[i + lag];
                sums[lane] += diff * diff;
            }
            for (int i = plainEnd; i < length - lag; ++i)
            {
                const double diff = converted[i] - converted[i + lag];
                #if defined(__aarch64__)
                sums[lane] = std::fma (diff, diff, sums[lane]);
                #else
                sums[lane] += diff * diff;
                #endif
            }
            runningSum += sums[lane];
            cmndf[lag] = runningSum > 0.0 ? sums[lane] * (double) lag / runningSum : 1.0;
        }
    }
    for (; tau <= maxLag; ++tau)
    {
        double sum = 0.0;
        const int plainEnd = (length - tau) & ~3;
        for (int i = 0; i < plainEnd; ++i)
        {
            const double diff = converted[i] - converted[i + tau];
            sum += diff * diff;
        }
        for (int i = plainEnd; i < length - tau; ++i)
        {
            const double diff = converted[i] - converted[i + tau];
            #if defined(__aarch64__)
            sum = std::fma (diff, diff, sum);
            #else
            sum += diff * diff;
            #endif
        }
        runningSum += sum;
        cmndf[tau] = runningSum > 0.0 ? sum * (double) tau / runningSum : 1.0;
    }
}
} // namespace sattari::mono
