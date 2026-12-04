// R3 phase locking must be equivariant to input polarity. Two independent
// engines see exactly opposite waveforms; no linked output or stereo projection
// can make this gate pass. It includes shifted startup, ratio automation,
// harmonics, broadband attacks, silence and reset rather than only warm tones.
#include "rubberband/RubberBandStretcher.h"
#include "src/finer/R3Stretcher.h"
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

// A spectral peak can emerge from a previously empty bin while its neighbours
// remain audible. Their locking must not inherit the undefined zero-bin phase.
bool emergingPeak()
{
    using namespace RubberBand;
    Log log([](const char*) {}, [](const char*, double) {}, [](const char*, double, double) {});
    constexpr int size = 2048, bins = size / 2 + 1;
    Guide guide({48000., true}, log);
    Guide::Guidance guidance {};
    guidance.fftBandCount = 1;
    guidance.fftBands[0] = {size, 0., 24000.};
    guidance.phaseLockBandCount = 1;
    guidance.phaseLockBands[0] = {1, .98, 0., 24000.};
    const Guide::Guidance* gp = &guidance;
    double worst = 0.;
    for (int hop : {255, 256, 516}) {
        GuidedPhaseAdvance left({size, 48000., 1, true}, log), right({size, 48000., 1, true}, log);
        std::vector<process_t> mag(bins), prev(bins), pa(bins), pb(bins), oa(bins), ob(bins);
        process_t* ap = oa.data(); process_t* bp = ob.data();
        const process_t* mp = mag.data(); const process_t* pp = prev.data();
        const process_t* ia = pa.data(); const process_t* ib = pb.data();
        for (int frame = 0; frame < 6; ++frame) {
            prev = mag;
            std::fill(mag.begin(), mag.end(), 0.);
            mag[20] = 1.; mag[21] = .2; mag[22] = frame % 2 ? 2. : 0.; mag[23] = .2;
            // Real-FFT endpoints exercise exact +/-pi ties for odd and even
            // input hops. Adjacent bins expose any wrong peak advance too.
            mag[0] = .6; mag[1] = .1; mag[bins - 1] = .7; mag[bins - 2] = .1;
            for (int i = 0; i < bins; ++i) {
                pa[i] = mag[i] > 0 ? princarg(.11 * i + .2 * frame) : 0.;
                if (i == 0 || i == bins - 1) pa[i] = frame % 2 ? pi : 0.;
                pb[i] = mag[i] > 0 ? princarg(pa[i] + pi) : 0.;
            }
            left.advance(&ap, &mp, &ia, &pp, guide.getConfiguration(), &gp, false, hop, hop - 19);
            right.advance(&bp, &mp, &ib, &pp, guide.getConfiguration(), &gp, false, hop, hop - 19);
            for (int i = 0; i < bins; ++i)
                if (mag[i] > 0) worst = std::max(worst, std::abs(princarg(oa[i] - ob[i] - pi)));
        }
    }
    const bool pass = worst <= 1.e-10;
    std::printf("%s emerging spectral peak polarity radians=%.9g\n", pass ? "PASS" : "FAIL", worst);
    return pass;
}

}

int main()
{
    bool all = emergingPeak();
    for (int rate : {44100, 48000, 96000})
        for (bool shortWindow : {false, true})
            for (bool dynamic : {false, true})
                for (int fixture : {0, 1, 2})
                    all = check(rate, shortWindow, dynamic, fixture, false) && all;
    for (bool shortWindow : {false, true})
        all = check(48000, shortWindow, false, 1, true) && all;
    return all ? 0 : 1;
}
