#include "src/common/BQResampler.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <vector>

int main()
{
    const int cycles = std::getenv("VENDOR_CYCLES") ? std::max(200, std::atoi(std::getenv("VENDOR_CYCLES"))) : 5000;
    using BQ = RubberBand::BQResampler;
    const std::vector<std::vector<double>> patterns {
        {1.0, 0.999, 1.0, 1.001, 1.0, 1.003},
        {0.5, 1.0, 2.0, 1.0},
        {1.037, 1.17, 0.883, 1.0},
        {0.97, 0.99, 1.01, 1.03}
    };
    bool all = true;
    for (int channels : {1, 2}) {
        for (int change : {0, 1}) {
            for (size_t pattern = 0; pattern < patterns.size(); ++pattern) {
                BQ::Parameters p;
                p.dynamism = BQ::RatioOftenChanging;
                p.ratioChange = change ? BQ::SuddenRatioChange : BQ::SmoothRatioChange;
                BQ r(p, channels);
                std::vector<float> input(256 * channels, 0.125f), output(2048 * channels);
                long long produced = 0;
                double expected = 0, warmDeficit = 0, maxDCError = 0;
                bool finite = true, stereo = true;
                for (int cycle = 0; cycle < cycles; ++cycle) {
                    for (double ratio : patterns[pattern]) {
                        int count = r.resampleInterleaved(output.data(), 2048,
                                                       input.data(), 256, ratio, false);
                        produced += count;
                        expected += 256 * r.getEffectiveRatio(ratio);
                        for (int n = 0; n < count * channels; ++n) {
                            finite &= std::isfinite(output[n]);
                            if (cycle > 100) maxDCError = std::max(maxDCError, std::abs(double(output[n]) - 0.125));
                        }
                        if (channels == 2) for (int n = 0; n < count; ++n) stereo &= output[2*n] == output[2*n+1];
                    }
                    if (cycle == cycles / 5 - 1) warmDeficit = expected - produced;
                }
                double drift = expected - produced - warmDeficit;
                bool pass = finite && stereo && std::abs(drift) < 2.0 && maxDCError < 0.005;
                std::printf("%s channels=%d change=%s pattern=%zu drift=%.6f maxDCError=%.9f\n",
                            pass ? "PASS" : "FAIL", channels,
                            change ? "sudden" : "smooth", pattern, drift, maxDCError);
                all &= pass;
            }
        }
    }
    return all ? 0 : 1;
}
