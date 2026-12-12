// R3 phase locking must be equivariant to input polarity. Two independent
// engines see exactly opposite waveforms; no linked output or stereo projection
// can make this gate pass. It includes shifted startup, ratio automation,
// harmonics, broadband attacks, silence and reset rather than only warm tones.
#include "rubberband/RubberBandStretcher.h"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <vector>

namespace {
using RB = RubberBand::RubberBandStretcher;
constexpr double pi = 3.1415926535897932384626433832795;

float sample(int index, int rate, int fixture)
{
    const double t = double(index) / rate;
    if (fixture == 0) return float(.18 * std::sin(2 * pi * 440 * t));
    if (fixture == 1) {
        const double carrier = 2 * pi * (174.61 * t + 1.7 * std::sin(t * 3.1));
        return float(.12 * (std::sin(carrier + .37) + .43 * std::sin(2 * carrier - .21)
                               + .21 * std::cos(3 * carrier + .65))
                     * (.6 + .4 * std::sin(t * 7.3)));
    }
    // Deterministic broad-band attacks followed by voiced material and a gap.
    uint32_t bits = uint32_t(index) * 747796405u + 2891336453u;
    bits = ((bits >> ((bits >> 28u) + 4u)) ^ bits) * 277803737u;
    bits = (bits >> 22u) ^ bits;
    const double noise = double(bits) / 2147483648.0 - 1.0;
    const double envelope = std::exp(-std::fmod(t, .19) * 90.0);
    if (t > .63 && t < .84) return 0.f;
    return float(.11 * envelope * noise + .09 * std::sin(2 * pi * 247.0 * t));
}

bool check(int rate, bool shortWindow, bool dynamic, int fixture, bool reset)
{
    const int options = RB::OptionProcessRealTime | RB::OptionEngineFiner
        | RB::OptionPitchHighConsistency
        | (shortWindow ? RB::OptionWindowShort : RB::OptionWindowRateConsistent);
    const double startRatio = dynamic ? 1.0 : std::pow(2.0, 3.0 / 12.0);
    RB left(rate, 1, options, 1., startRatio), right(rate, 1, options, 1., startRatio);
    left.setMaxProcessSize(512); right.setMaxProcessSize(512);
    std::vector<float> a(128), b(128), la(8192), ra(8192);
    const int total = int(1.8 * rate);
    double peak = 0., signal = 0.;
    size_t frames = 0, worst = 0;
    bool lengthsMatch = true, finite = true;
    for (int pos = 0; pos < total; pos += 128) {
        const int n = std::min(128, total - pos);
        if (reset && pos < total / 2 && pos + n >= total / 2) { left.reset(); right.reset(); }
        const double t = double(pos) / rate;
        const double ratio = !dynamic ? startRatio : t < .06 ? 1.0
            : t < .6 ? std::pow(2., -40./1200.) : t < 1.2 ? .5 : 2.;
        left.setPitchScale(ratio); right.setPitchScale(ratio);
        for (int i = 0; i < n; ++i) { a[i] = sample(pos + i, rate, fixture); b[i] = -a[i]; }
        const float* ap = a.data(); const float* bp = b.data();
        left.process(&ap, n, false); right.process(&bp, n, false);
        lengthsMatch &= left.available() == right.available();
        while (left.available() > 0 && right.available() > 0) {
            float* lp = la.data(); float* rp = ra.data();
            const int count = std::min({8192, left.available(), right.available()});
            const auto na = left.retrieve(&lp, count), nb = right.retrieve(&rp, count);
            lengthsMatch &= na == nb;
            for (size_t i = 0; i < std::min(na, nb); ++i) {
                finite &= std::isfinite(la[i]) && std::isfinite(ra[i]);
                if (std::abs(double(la[i]) + ra[i]) > peak) { peak = std::abs(double(la[i]) + ra[i]); worst = frames + i; }
                signal = std::max(signal, std::abs(double(la[i])));
            }
            frames += na;
        }
    }
    const bool pass = finite && lengthsMatch && frames > size_t(rate) && signal > .01 && peak <= 1.e-5;
    std::printf("%s rate=%d short=%d dynamic=%d fixture=%d reset=%d frames=%zu signal=%.9g residual=%.9g worst=%.9g\n",
                pass ? "PASS" : "FAIL", rate, shortWindow, dynamic, fixture, reset, frames, signal, peak, double(worst) / rate);
    return pass;
}
}

int main() { return check(48000, true, true, 2, false) ? 0 : 1; }
