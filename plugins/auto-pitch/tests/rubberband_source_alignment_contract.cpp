// Source-time alignment regression, independent of transient-shape quality.
// A smooth AM envelope remains well-defined through octave shifts. The sharp
// noise/musical attack gates remain in AutoPitchNoHarm check11.
#include "rubberband/RubberBandStretcher.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <vector>

namespace {
constexpr double twoPi = 6.283185307179586476925286766559;

std::pair<double, double> lag(const std::vector<float>& x,
                              const std::vector<float>& y, int sr,
                              double start = 0.5, double length = 2.0)
{
    const int stride = std::max(1, sr / 4000);
    auto envelope = [=](const std::vector<float>& samples) {
        std::vector<double> result;
        double state = 0.0;
        const double a = std::exp(-1.0 / (0.005 * sr));
        for (size_t i = 0; i < samples.size(); ++i) {
            state = a * state + (1.0 - a) * samples[i] * samples[i];
            if (i % stride == 0) result.push_back(std::sqrt(state));
        }
        return result;
    };
    const auto a = envelope(x), b = envelope(y);
    const int first = int(start * sr / stride), len = int(length * sr / stride);
    const int range = int(0.05 * sr / stride);
    int bestLag = 0;
    double best = -1.0;
    for (int d = -range; d <= range; ++d) {
        const int offset = first + d;
        if (offset < 0 || offset + len >= int(b.size())) continue;
        double mx = 0.0, my = 0.0, xx = 0.0, yy = 0.0, xy = 0.0;
        for (int j = 0; j < len; ++j) {
            const double vx = a[first + j], vy = b[offset + j];
            mx += vx; my += vy;
            xx += vx * vx; yy += vy * vy; xy += vx * vy;
        }
        const double r = (xy - mx * my / len)
            / std::sqrt(std::max(1e-30, (xx - mx * mx / len) * (yy - my * my / len)));
        if (r > best) { best = r; bestLag = d; }
    }
    return {bestLag * stride * 1000.0 / sr, best};
}

std::vector<float> fixture(int sr, double seconds)
{
    std::vector<float> input(int(sr * seconds));
    for (size_t i = 0; i < input.size(); ++i) {
        const double t = double(i) / sr;
        const double distance = std::remainder(t - 0.2, 0.4);
        const double amplitude = 0.02 + 0.18 * std::exp(-0.5 * distance * distance / (0.035 * 0.035));
        input[i] = float(amplitude * std::sin(twoPi * 440.0 * t));
    }
    return input;
}

std::vector<float> render(const std::vector<float>& input, int sr, double initial,
                          bool dynamic, bool align, int block)
{
    using RB = RubberBand::RubberBandStretcher;
    double scale = initial;
    RB stretcher(sr, 1, RB::OptionProcessRealTime | RB::OptionEngineFiner
        | RB::OptionPitchHighConsistency | RB::OptionWindowRateConsistent, 1.0, initial);
    stretcher.setMaxProcessSize(512);
    stretcher.setSourceFrameAlignment(align);
    std::vector<float> zeros(block), chunk(8192), output;
    size_t trim = stretcher.getStartDelay();
    auto drain = [&]() {
        while (stretcher.available() > 0) {
            float* p = chunk.data();
            const int n = stretcher.retrieve(&p, std::min(stretcher.available(), 8192));
            const int skip = int(std::min(size_t(n), trim));
            trim -= skip;
            output.insert(output.end(), chunk.begin() + skip, chunk.begin() + n);
        }
    };
    for (size_t i = 0, pad = stretcher.getPreferredStartPad(); i < pad;) {
        const int n = int(std::min(size_t(block), pad - i));
        const float* p = zeros.data();
        stretcher.process(&p, n, false);
        drain();
        i += n;
    }
    for (size_t pos = 0; pos < input.size(); pos += block) {
        const int n = int(std::min(size_t(block), input.size() - pos));
        const double time = double(pos) / sr;
        const double target = dynamic ? (time < 5.0 ? 1.0 : time < 10.0 ? 0.5 : time < 15.0 ? 2.0 : 0.5) : initial;
        scale += (1.0 - std::exp(-n / (0.06 * sr))) * (target - scale);
        stretcher.setPitchScale(scale);
        const float* p = input.data() + pos;
        stretcher.process(&p, n, false);
        drain();
    }
    return output;
}
} // namespace

int main()
{
    constexpr int sr = 48000;
    const auto input = fixture(sr, 20);
    bool all = true;
    std::vector<float> delayed(input.size(), 0.f);
    std::copy(input.begin(), input.end() - 960, delayed.begin() + 960);
    const auto identity = lag(input, input, sr);
    const auto shifted = lag(input, delayed, sr);
    const bool calibrated = std::abs(identity.first) <= 0.25 && identity.second >= .999
        && std::abs(shifted.first - 20.0) <= 0.25 && shifted.second >= .999;
    std::printf("%s estimator identity=%.3fms/r%.5f injected20ms=%.3fms/r%.5f\n",
                calibrated ? "PASS" : "FAIL", identity.first, identity.second, shifted.first, shifted.second);
    all &= calibrated;
    for (int block : {64, 256, 512}) {
        const auto down = render(input, sr, .5, false, true, block);
        const auto up = render(input, sr, 2., false, true, block);
        const auto changing = render(input, sr, 1., true, true, block);
        for (double start : {6., 11., 16.}) {
            const auto steady = lag(input, start == 11. ? up : down, sr, start, 2.);
            const auto dynamic = lag(input, changing, sr, start, 2.);
            const bool pass = steady.second >= .995 && dynamic.second >= .995
                && std::abs(steady.first) <= 1.0 && std::abs(dynamic.first) <= 1.0
                && std::abs(dynamic.first - steady.first) <= 1.0;
            std::printf("%s block=%d section=%.0fs steady=%.3fms/r%.5f dynamic=%.3fms/r%.5f\n",
                        pass ? "PASS" : "FAIL", block, start, steady.first, steady.second, dynamic.first, dynamic.second);
            all &= pass;
        }
    }
    return all ? 0 : 1;
}
