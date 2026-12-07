#include "MonoYinDifference.h"
#include "MonoYinPrefix.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <new>
#include <vector>

static thread_local bool countAllocations = false;
static thread_local std::size_t allocations = 0;
void* operator new (std::size_t bytes)
{
    if (countAllocations) ++allocations;
    if (auto* memory = std::malloc (bytes == 0 ? 1 : bytes)) return memory;
    throw std::bad_alloc();
}
void* operator new[] (std::size_t bytes) { return ::operator new (bytes); }
void operator delete (void* memory) noexcept { std::free (memory); }
void operator delete[] (void* memory) noexcept { std::free (memory); }
void operator delete (void* memory, std::size_t) noexcept { std::free (memory); }
void operator delete[] (void* memory, std::size_t) noexcept { std::free (memory); }

#if defined(_MSC_VER)
 #define SATTARI_NOINLINE __declspec(noinline)
#else
 #define SATTARI_NOINLINE __attribute__((noinline))
#endif

using Prefix = sattari::mono::YinPrefix2048;
// Keep the phases in separate functions, as they will execute on different
// processing quanta. Do not let whole-contract inlining combine their loops.
SATTARI_NOINLINE static bool prepare (Prefix& p, const float* frame, int lag, std::uint64_t token)
{ return p.prepare (frame, lag, token); }
SATTARI_NOINLINE static bool complete (Prefix& p, const float* frame, int lag, std::uint64_t token, double* out)
{ return p.complete (frame, lag, token, out); }
SATTARI_NOINLINE static void reference (const float* frame, int lag, double* out)
{ sattari::mono::yinDifference (frame, Prefix::length, lag, out); }

static bool equal (const std::vector<double>& a, const std::vector<double>& b, int lag, const char* label, int signal)
{
    if (std::memcmp (a.data(), b.data(), a.size() * sizeof (double)) == 0) return true;
    for (std::size_t i = 0; i < a.size(); ++i)
        if (std::memcmp (&a[i], &b[i], sizeof (double)) != 0)
        {
            std::printf ("FAIL %s maxLag=%d signal=%d index=%zu reference=%.17g actual=%.17g\n",
                         label, lag, signal, i, a[i], b[i]);
            break;
        }
    return false;
}

int main()
{
    constexpr int length = Prefix::length;
    std::uint32_t random = 173;
    int cases = 0;
    Prefix prefix;
    prefix.prepareStorage();
    std::vector<int> lags { 1, 15, 16, 17, 31, 32, 33, 63, 64, 65, 127, 128, 129,
        490, 534, 802, 873, 1067, 1103, 1200, 1372, 1746, 1856, 1904, 1919, 1920,
        1921, 1936, 1984, 2031, 2032, 2046, 2047 };
    for (int remainder = 0; remainder < 64; ++remainder) lags.push_back (1536 + remainder);
    for (int lag : lags)
    for (int signal = 0; signal < 15; ++signal)
    {
        std::array<float, length> frame;
        for (int i = 0; i < length; ++i)
        {
            random = random * 1664525U + 1013904223U;
            const float noise = float (double (random) / 2147483648.0 - 1.0);
            switch (signal)
            {
                case 0: frame[i] = 0; break;
                case 1: frame[i] = 0.4f; break;
                case 2: frame[i] = i == 0 ? 1.0f : 0.0f; break;
                case 3: frame[i] = i == 1919 ? 1.0f : 0.0f; break;
                case 4: frame[i] = i == 1920 ? 1.0f : 0.0f; break;
                case 5: frame[i] = i == 2047 ? 1.0f : 0.0f; break;
                case 6: frame[i] = noise; break;
                case 7: frame[i] = float (0.3 * std::sin (i * 0.013)); break;
                case 8: frame[i] = float (std::sin (i * 0.051) + 0.4 * std::sin (i * 0.102) + 0.02 * noise); break;
                case 9: frame[i] = noise * 1.0e-38f; break;
                case 10: frame[i] = noise * 1.0e20f; break;
                case 11: frame[i] = noise * std::numeric_limits<float>::max(); break;
                case 12: frame[i] = i % 2 ? -0.0f : 0.0f; break;
                case 13: frame[i] = i == 1919 ? std::numeric_limits<float>::quiet_NaN() : noise; break;
                default: frame[i] = i == 1920 ? std::numeric_limits<float>::infinity() : noise; break;
            }
        }
        std::vector<double> before (std::size_t (lag + 2), -123.0), after = before;
        reference (frame.data(), lag, before.data());
        countAllocations = true;
        const bool prepared = prepare (prefix, frame.data(), lag, 17);
        const bool consumed = complete (prefix, frame.data(), lag, 17, after.data());
        if (! consumed) reference (frame.data(), lag, after.data());
        countAllocations = false;
        if (prepared != (Prefix::supported && lag >= Prefix::width && lag <= Prefix::length - 2) || consumed != prepared
            || ! equal (before, after, lag, "exact current helper", signal)) return 1;
        // Consume once, including unsupported-range fallback. No write on miss.
        std::fill (after.begin(), after.end(), -123.0);
        if (complete (prefix, frame.data(), lag, 17, after.data())
            || ! std::all_of (after.begin(), after.end(), [] (double d) { return d == -123.0; })) return 2;
        ++cases;
    }

    std::array<float, length> ring {}, frame {};
    int write = 0, untilAnalysis = 256;
    std::uint64_t generation = 0;
    int streamCases = 0;
    // Reconstruct the future frame from a real circular buffer, including the
    // first partially-filled analysis frame, wraparound and reset at midstream.
    for (int lag : { 534, 802, 1067, 1746, 2046 })
    {
        ring.fill (0); write = 0; untilAnalysis = 256; prefix.invalidate();
        for (int pos = 0; pos < 8192; pos += 128)
        {
            if (pos == 4096)
            { ring.fill (0); write = 0; untilAnalysis = 256; ++generation; prefix.invalidate(); }
            for (int i = 0; i < 128; ++i)
            {
                ring[write] = float (0.3 * std::sin ((pos + i) * 0.031) + 0.04 * std::cos ((pos + i) * 0.067));
                write = (write + 1) % length;
            }
            untilAnalysis -= 128;
            if (untilAnalysis == 128)
            {
                for (int i = 0; i < Prefix::known; ++i) frame[i] = ring[(write + 128 + i) % length];
                if (! prepare (prefix, frame.data(), lag, generation)) return 3;
            }
            else if (untilAnalysis == 0)
            {
                for (int i = 0; i < length; ++i) frame[i] = ring[(write + i) % length];
                std::vector<double> before (std::size_t (lag + 2), -123.0), after = before;
                reference (frame.data(), lag, before.data());
                if (! complete (prefix, frame.data(), lag, generation, after.data())
                    || ! equal (before, after, lag, "ring scheduling", pos)) return 4;
                untilAnalysis = 256; ++generation; ++streamCases;
            }
        }
    }
    int invalidationCases = 0;
    for (int action = 0; action < 5; ++action)
    {
        std::vector<double> output (2048, -123.0);
        prepare (prefix, frame.data(), 1067, 50);
        if (action == 0) prefix.invalidate();
        if (action == 3) prepare (prefix, frame.data(), 63, 50);
        if (action == 4) prefix.prepareStorage();
        if (complete (prefix, frame.data(), action == 1 ? 2046 : 1067,
                      action == 2 ? 51 : 50, output.data())
            || ! std::all_of (output.begin(), output.end(), [] (double v) { return v == -123.0; })) return 5;
        // A failed consume must invalidate even if a later request matches.
        if (complete (prefix, frame.data(), 1067, 50, output.data())) return 6;
        ++invalidationCases;
    }
    std::printf ("PASS Mono prefix exact full helper %d cases; circular-frame scheduling %d; invalidation %d; C++ allocations %zu; cache bytes %zu\n",
                 cases, streamCases, invalidationCases, allocations, sizeof (Prefix));
    return allocations == 0 ? 0 : 7;
}
