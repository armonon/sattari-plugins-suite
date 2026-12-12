#include "PolyYinDifference.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>
#include <vector>

static thread_local bool countProcessAllocations = false;
static thread_local std::size_t processAllocations = 0;
void* operator new (std::size_t bytes)
{
    if (countProcessAllocations) ++processAllocations;
    if (auto* memory = std::malloc (bytes == 0 ? 1 : bytes)) return memory;
    throw std::bad_alloc();
}
void* operator new[] (std::size_t bytes) { return ::operator new (bytes); }
void operator delete (void* memory) noexcept { std::free (memory); }
void operator delete[] (void* memory) noexcept { std::free (memory); }
void operator delete (void* memory, std::size_t) noexcept { std::free (memory); }
void operator delete[] (void* memory, std::size_t) noexcept { std::free (memory); }

// Independent pre-optimization formula, including each lag's shorter overlap.
static void reference (const float* frame, int length, int maxLag, double* output)
{
    output[0] = 1.0;
    double runningSum = 0.0;
    for (int lag = 1; lag <= maxLag; ++lag)
    {
        double sum = 0.0;
        for (int i = 0; i < length - lag; ++i)
        {
            const double difference = (double) frame[i] - (double) frame[i + lag];
            sum += difference * difference;
        }
        runningSum += sum;
        output[lag] = runningSum > 0.0 ? sum * (double) lag / runningSum : 1.0;
    }
}

// Frozen preconversion implementation: all input loads were floats. This oracle
// checks exact arithmetic preservation independently of the scalar formula's
// tolerance for its different compiler multiply/add contraction boundaries.
static void referenceBatched (const float* frame, int length, int maxLag, double* output)
{
    constexpr int width = 16;
    output[0] = 1.0;
    double runningSum = 0.0;
    int tau = 1;
    for (; tau + width - 1 <= maxLag; tau += width)
    {
        double sums[width] {};
        const int commonLength = length - tau - (width - 1);
        for (int i = 0; i < commonLength; ++i)
        {
            const double sample = (double) frame[i];
            for (int lane = 0; lane < width; ++lane)
            {
                const double difference = sample - (double) frame[i + tau + lane];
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
            output[lag] = runningSum > 0.0 ? sums[lane] * (double) lag / runningSum : 1.0;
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
        output[tau] = runningSum > 0.0 ? sum * (double) tau / runningSum : 1.0;
    }
}

int main()
{
    std::uint32_t random = 173;
    double maximumError = 0.0;
    int cases = 0;
    for (int length : {32, 127, 1024, 2048, 2049, 4096})
        for (int requestedLag : {1, 15, 16, 17, 31, 32, 33, 686, 1372, 2046, 4094})
            for (int signal = 0; signal < 8; ++signal)
            {
                const int maxLag = std::min (length - 2, requestedLag);
                std::vector<float> frame ((size_t) length);
                for (int i = 0; i < length; ++i)
                {
                    random = random * 1664525U + 1013904223U;
                    const float noise = (float) ((double) random / 2147483648.0 - 1.0);
                    switch (signal)
                    {
                        case 0: frame[(size_t) i] = 0; break;
                        case 1: frame[(size_t) i] = 0.4f; break;
                        case 2: frame[(size_t) i] = i == length / 2 ? 1.0f : 0.0f; break;
                        case 3: frame[(size_t) i] = noise; break;
                        case 4: frame[(size_t) i] = (float) (0.3 * std::sin (i * 0.013)); break;
                        case 5: frame[(size_t) i] = (float) (std::sin (i * 0.051)
                            + 0.4 * std::sin (i * 0.102) + 0.02 * noise); break;
                        case 6: frame[(size_t) i] = noise * 1.0e-38f; break;
                        default: frame[(size_t) i] = noise * 1.0e20f; break;
                    }
                }
                std::vector<double> before ((size_t) maxLag + 2, -123.0);
                auto after = before;
                auto batched = before;
                reference (frame.data(), length, maxLag, before.data());
                referenceBatched (frame.data(), length, maxLag, batched.data());
                countProcessAllocations = true;
                sattari::poly::yinDifference (frame.data(), length, maxLag, after.data());
                countProcessAllocations = false;
                for (int lag = 0; lag <= maxLag; ++lag)
                {
                    const double error = std::abs (before[(size_t) lag] - after[(size_t) lag]);
                    maximumError = std::max (maximumError, error);
                    if (! std::isfinite (after[(size_t) lag]) || error > 1.0e-12)
                    {
                        std::printf ("FAIL length=%d lag=%d signal=%d error=%.17g\n",
                                     length, lag, signal, error);
                        return 1;
                    }
                }
                if (std::memcmp (batched.data(), after.data(), after.size() * sizeof (double)) != 0)
                {
                    std::printf ("FAIL preconversion exact oracle length=%d maxLag=%d signal=%d\n",
                                 length, maxLag, signal);
                    return 1;
                }
                if (after.back() != -123.0) return 1;
                ++cases;
            }
    std::printf ("Poly YIN difference: %d cases PASS; max CMNDF error=%.17g\n",
                 cases, maximumError);
    std::printf ("  preconversion bit-exact oracle, oversized fallback: PASS\n");
    std::printf ("  callback C++ allocations: %zu\n", processAllocations);
    if (processAllocations != 0) return 1;
    return 0;
}
