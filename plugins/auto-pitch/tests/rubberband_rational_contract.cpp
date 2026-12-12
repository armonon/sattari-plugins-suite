#include "mathmisc.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <new>
#include <vector>

static thread_local bool countAllocations = false;
static thread_local std::size_t allocationCount = 0;
void* operator new(std::size_t bytes)
{
    if (countAllocations) ++allocationCount;
    if (void* p = std::malloc(bytes ? bytes : 1)) return p;
    throw std::bad_alloc();
}
void* operator new[](std::size_t bytes) { return ::operator new(bytes); }
void operator delete(void* p) noexcept { std::free(p); }
void operator delete[](void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }
void operator delete[](void* p, std::size_t) noexcept { std::free(p); }

// Literal pre-optimization Farey arithmetic and exit choices. Counters only
// establish that all exit paths and the formerly linear long runs are covered.
static void original(double ratio, int max_denom, int& num, int& denom,
                     std::uint64_t& iterations, int& exitPath)
{
    double a = 0.0, b = 1.0, c = 1.0, d = 0.0;
    double pa = a, pb = b, pc = c, pd = d;
    double eps = 1e-9;
    while (b <= max_denom && d <= max_denom) {
        ++iterations;
        double mediant = (a + c) / (b + d);
        if (fabs(ratio - mediant) < eps) {
            if (b + d <= max_denom) {
                num = a + c;
                denom = b + d;
                exitPath = 0;
                return;
            } else if (d > b) {
                num = c;
                denom = d;
                exitPath = 1;
                return;
            } else {
                num = a;
                denom = b;
                exitPath = 2;
                return;
            }
        }
        if (ratio > mediant) {
            pa = a; pb = b;
            a += c; b += d;
        } else {
            pc = c; pd = d;
            c += a; d += b;
        }
    }
    if (fabs(ratio - (pc / pd)) < fabs(ratio - (pa / pb))) {
        num = pc;
        denom = pd;
        exitPath = 3;
    } else {
        num = pa;
        denom = pb;
        exitPath = 4;
    }
}

int main()
{
    struct Case { double ratio; int maxDenom; };
    std::vector<Case> cases;
    const auto add = [&](double ratio, int maxDenom) { cases.push_back({ratio, maxDenom}); };
    const double inf = std::numeric_limits<double>::infinity();
    const auto boundary = [&](double centre, int maxDenom) {
        for (double offset : {-2e-9, -1e-9, 0.0, 1e-9, 2e-9}) {
            const double r = centre + offset;
            if (r >= 0.0) {
                add(std::nextafter(r, -inf), maxDenom);
                add(r, maxDenom);
                add(std::nextafter(r, inf), maxDenom);
            }
        }
    };

    // Small-denominator exhaustiveness exercises epsilon returns both below
    // and above the allowed denominator, including d>b and d<=b tie choices.
    for (int numerator = 0; numerator <= 96; ++numerator)
        for (int denominator = 1; denominator <= 48; ++denominator)
            for (int limit : {1, 2, 3, 7, 16, 31, 64, 257})
                add(double(numerator) / denominator, limit);

    // Exact rational and adjacent representable values on each side of epsilon.
    for (int numerator = 0; numerator <= 32; ++numerator)
        for (int denominator = 1; denominator <= 32; ++denominator)
            for (int limit : {denominator > 1 ? denominator - 1 : 1,
                              denominator, denominator + 1, 192000})
                boundary(double(numerator) / denominator, limit);

    // The production failure: a decaying pitch ratio approaching unity while
    // maxDenom is the sample-rate-derived resampler bound. Include both sides
    // of unity, tiny ratios, and other simple rationals with long Farey runs.
    for (double centre : {0.0, 0.5, 1.0, 2.0, 3.0, 4.0})
        for (int exponent = 2; exponent <= 12; ++exponent)
            for (double sign : {-1.0, 1.0})
                for (int limit : {1, 2, 3, 7, 32, 127, 1024, 44100, 48000, 96000, 192000}) {
                    const double r = centre + sign * std::pow(10.0, -exponent);
                    if (r >= 0.0) add(r, limit);
                }
    for (int limit : {192000, 384000, 1000000}) {
        boundary(1.0, limit);
        add(1.0 + 2e-9, limit);
        add(1.0 - 2e-9, limit);
    }

    // Broad deterministic fuzz: logarithmic ratios and resampler-sized bounds.
    std::uint64_t rng = UINT64_C(0x91cb8039a0e51127);
    const auto random = [&]() {
        rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17;
        return rng;
    };
    const std::array<int, 12> limits {1, 2, 3, 7, 31, 128, 1024, 4096,
                                     44100, 48000, 96000, 192000};
    for (int i = 0; i < 20000; ++i) {
        const double u = double(random() >> 11) * 0x1p-53;
        const double ratio = std::exp2(-12.0 + 20.0 * u);
        add(ratio, limits[random() % limits.size()]);
    }

    // Large denominator bounds do not themselves invalidate exact-integer
    // batching. Choose ordinary ratios here so the literal oracle is bounded.
    for (int limit : {1000000, 10000000, std::numeric_limits<int>::max()})
        for (double ratio : {0.0, 0.125, 0.5, 1.0, 1.5, 2.0, 7.25,
                             std::sqrt(2.0), std::sqrt(3.0), 3.141592653589793}) {
            // Zero with a huge denominator would intentionally require about
            // one billion original iterations before its epsilon return.
            if (ratio != 0.0 || limit == 1000000) add(ratio, limit);
        }

    // Unsupported/degenerate domains keep the original one-step behavior.
    // Positive infinity is excluded: the old routine does not terminate there.
    for (int limit : {-3, -1, 0, 1, 2, 17})
        for (double ratio : {-inf, -2.0, -0.0, 0.0, 0.1, 1.0, 2.5,
                             std::numeric_limits<double>::quiet_NaN()})
            add(ratio, limit);
    for (double ratio : {65535.125, 65536.0, 100000.25})
        for (int limit : {1, 3, 17, 127}) add(ratio, limit);

    std::array<std::uint64_t, 5> exits {};
    std::uint64_t maximumIterations = 0, totalIterations = 0;
    std::size_t failures = 0;
    for (const auto& c : cases) {
        int expectedN = -1, expectedD = -1, actualN = -2, actualD = -2, exitPath = -1;
        std::uint64_t iterations = 0;
        original(c.ratio, c.maxDenom, expectedN, expectedD, iterations, exitPath);
        countAllocations = true;
        RubberBand::pickNearestRational(c.ratio, c.maxDenom, actualN, actualD);
        countAllocations = false;
        ++exits[std::size_t(exitPath)];
        maximumIterations = std::max(maximumIterations, iterations);
        totalIterations += iterations;
        if (actualN != expectedN || actualD != expectedD) {
            if (failures < 20)
                std::printf("FAIL ratio=%.17g maxDenom=%d expected=%d/%d actual=%d/%d exit=%d iterations=%llu\n",
                            c.ratio, c.maxDenom, expectedN, expectedD, actualN, actualD,
                            exitPath, (unsigned long long)iterations);
            ++failures;
        }
    }
    bool allExits = true;
    for (const auto count : exits) allExits &= count != 0;
    const bool pass = failures == 0 && allocationCount == 0 && allExits
                   && maximumIterations >= 192000;
    std::printf("%s RubberBand rational exact oracle: cases=%zu failures=%zu allocations=%zu maxOriginalIterations=%llu totalOriginalIterations=%llu exits=%llu/%llu/%llu/%llu/%llu\n",
                pass ? "PASS" : "FAIL", cases.size(), failures, allocationCount,
                (unsigned long long)maximumIterations, (unsigned long long)totalIterations,
                (unsigned long long)exits[0], (unsigned long long)exits[1],
                (unsigned long long)exits[2], (unsigned long long)exits[3],
                (unsigned long long)exits[4]);
    return pass ? 0 : 1;
}
