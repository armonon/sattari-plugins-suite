#include "MonoYinDifference.h"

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
#if defined(SATTARI_MONO_YIN_EXTERNAL_REFERENCE)
extern "C" void reference (const float*, int, int, double*);
#else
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
#endif

int main()
{
    std::uint32_t random = 173;
    double maximumError = 0.0;
    int cases = 0;
    std::vector<int> requestedLags { 0, 1, 15, 16, 17, 31, 32, 33, 276, 401, 436,
        491, 534, 735, 802, 873, 1103, 1200, 1746, 2046, 2047, 4095 };
    for (int remainder = 0; remainder < 64; ++remainder)
        requestedLags.push_back (1536 + remainder); // Every partial lag-batch size.
    for (int length : {2, 17, 32, 127, 1024, 2048, 2049, 4096})
        for (int requestedLag : requestedLags)
            for (int signal = 0; signal < 10; ++signal)
            {
                const int maxLag = std::min (length - 1, requestedLag);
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
                        case 7: frame[(size_t) i] = noise * 1.0e20f; break;
                        case 8: { const std::uint32_t bits = (random & 0x807fffffU) | (((random >> 23) % 254U + 1U) << 23); std::memcpy (&frame[(size_t) i], &bits, 4); break; }
                        default: { const std::uint32_t bits = (random & 0x807fffffU); std::memcpy (&frame[(size_t) i], &bits, 4); break; }
                    }
                }
                std::vector<double> before ((size_t) maxLag + 2, -123.0);
                auto after = before;
                reference (frame.data(), length, maxLag, before.data());
                countProcessAllocations = true;
                sattari::mono::yinDifference (frame.data(), length, maxLag, after.data());
                countProcessAllocations = false;
                for (int lag = 0; lag <= maxLag; ++lag)
                {
                    const double error = std::abs (before[(size_t) lag] - after[(size_t) lag]);
                    maximumError = std::max (maximumError, error);
                    if (! std::isfinite (after[(size_t) lag])
                        || std::memcmp (&before[(size_t) lag], &after[(size_t) lag], sizeof (double)) != 0)
                    {
                        std::printf ("FAIL length=%d lag=%d signal=%d error=%.17g\n",
                                     length, lag, signal, error);
                        return 1;
                    }
                }
                if (std::memcmp (before.data(), after.data(), after.size() * sizeof (double)) != 0)
                {
                    std::printf ("FAIL mono scalar exact oracle length=%d maxLag=%d signal=%d\n",
                                 length, maxLag, signal);
                    return 1;
                }
                if (after.back() != -123.0) return 1;
                ++cases;
            }
    std::printf ("Mono YIN difference: %d cases PASS; max CMNDF error=%.17g\n",
                 cases, maximumError);
    std::printf ("  mono scalar bit-exact oracle, oversized fallback: PASS\n");
    std::printf ("  callback C++ allocations: %zu\n", processAllocations);
    if (processAllocations != 0) return 1;
    return 0;
}
