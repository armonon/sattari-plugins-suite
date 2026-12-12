#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <vector>
#include "Allocators.h"
#include "VectorOps.h"
#define private public
#include "BQResampler.h"
#undef private

int main()
{
    using RubberBand::BQResampler;
    int tested = 0;
    for (auto quality : { BQResampler::Fastest, BQResampler::FastestTolerable, BQResampler::Best }) {
        BQResampler::Parameters p;
        p.quality = quality;
        p.dynamism = BQResampler::RatioOftenChanging;
        p.referenceSampleRate = 44100.;
        BQResampler b(p, 1);
        const int m = b.m_qparams.rational_max;
        std::vector<double> ratios { .5, 1., 2., std::nextafter(.5, 1.), std::nextafter(2., 1.) };
        for (int i = 1; i <= 1000; ++i) {
            const double near = (double(m) + i) / m;
            ratios.push_back(near);
            ratios.push_back(1. / near);
            ratios.push_back(std::nextafter(near, 2.));
            ratios.push_back(std::nextafter(near, 1.));
        }
        std::uint32_t state = 0xb0367d81u;
        for (int i = 0; i < 20000; ++i) {
            state = state * 1664525u + 1013904223u;
            ratios.push_back(.5 + 1.5 * double(state) / 4294967295.);
        }
        int maximum = 0;
        for (double r : ratios) {
            const auto chosen = b.pick_params(r);
            maximum = std::max(maximum, chosen.numerator);
            const int d = r > 1. ? int(std::ceil(m / r)) : m;
            if (chosen.numerator > m + 2 || chosen.denominator > d || chosen.numerator < 1 || chosen.denominator < 1) {
                std::printf("FAIL M=%d ratio=%.17g numerator=%d denominator=%d bound=%d\n", m, r, chosen.numerator, chosen.denominator, d);
                return 1;
            }
            ++tested;
        }
        std::printf("PASS M=%d tested=%zu largest_numerator=%d reserve_bound=%d\n", m, ratios.size(), maximum, m + 2);
    }
    std::printf("PASS total=%d\n", tested);
}
