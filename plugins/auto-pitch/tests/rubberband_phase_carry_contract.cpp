// Regression for cumulative time loss when a changing-ratio BQ resampler
// repeatedly returns to unity (a one-phase grid).
#include "src/common/BQResampler.h"
#include "rubberband/RubberBandStretcher.h"
#include <cmath>
#include <cstdio>
#include <vector>

// R3 must advance its duration estimator per analysis frame, not per call.
// Constant pitch and identical input must render identically under partitioning.
static std::vector<float> renderFrames (int block)
{
    using RB = RubberBand::RubberBandStretcher;
    RB stretcher (48000, 1, RB::OptionProcessRealTime | RB::OptionEngineFiner
                            | RB::OptionWindowShort | RB::OptionPitchHighConsistency,
                  1.0, 1.003);
    stretcher.setMaxProcessSize (512);
    std::vector<float> input (block), output (8192), result;
    for (int pos = 0; pos < 262144; pos += block)
    {
        for (int i = 0; i < block; ++i)
            input[i] = float (0.1 * std::sin ((pos+i)*0.031));
        const float* in = input.data();
        stretcher.process (&in, block, false);
        while (stretcher.available() > 0)
        {
            float* out = output.data();
            const auto count = stretcher.retrieve (&out, std::min (8192, stretcher.available()));
            result.insert (result.end(), output.begin(), output.begin()+count);
        }
    }
    return result;
}

int main()
{
    bool pass = true;
    for (int channels : { 1, 2 })
        for (double shifted : { 0.999, 1.001, 1.003 })
        {
            RubberBand::BQResampler::Parameters params;
            params.dynamism = RubberBand::BQResampler::RatioOftenChanging;
            RubberBand::BQResampler resampler (params, channels);
            std::vector<float> input (256 * channels, 0.125f), output (1024 * channels);
            double expected = 0.0, initialDeficit = 0.0;
            long long produced = 0;
            bool finite = true, stereoIdentical = true;
            for (int block = 0; block < 10000; ++block)
            {
                const double ratio = block % 2 ? shifted : 1.0;
                const int count = resampler.resampleInterleaved
                    (output.data(), 1024, input.data(), 256, ratio, false);
                produced += count;
                expected += 256 * resampler.getEffectiveRatio (ratio);
                for (int i = 0; i < count * channels; ++i)
                    finite &= std::isfinite (output[i]);
                if (channels == 2)
                    for (int i = 0; i < count; ++i)
                        stereoIdentical &= output[2*i] == output[2*i+1];
                if (block == 999) initialDeficit = expected - produced;
            }
            const double drift = expected - produced - initialDeficit;
            const bool ok = std::abs (drift) < 2.0 && finite && stereoIdentical;
            std::printf ("%s channels=%d ratio=%.3f drift=%.6f samples\n",
                         ok ? "PASS" : "FAIL", channels, shifted, drift);
            pass &= ok;
        }
    for (auto mode : { RubberBand::BQResampler::RatioMostlyFixed,
                       RubberBand::BQResampler::RatioOftenChanging })
        for (bool returnToUnity : { false, true })
        {
            RubberBand::BQResampler::Parameters params; params.dynamism = mode;
            RubberBand::BQResampler reused (params, 1), fresh (params, 1);
            std::vector<float> input (128, 0.125f), a (1024), b (1024);
            const bool fixed = mode == RubberBand::BQResampler::RatioMostlyFixed;
            for (int i = 0; i < 100; ++i)
                reused.resampleInterleaved (a.data(), 1024, input.data(), 128,
                    fixed ? 48000.0/44100.0 : 1.0 + 0.1*std::sin(i*0.13), false);
            if (returnToUnity)
                reused.resampleInterleaved (a.data(), 1024, input.data(), 128,
                    fixed ? 48000.0/44100.0 : 1.0, false);
            reused.reset();
            bool equal = true;
            for (int i = 0; i < 100; ++i)
            {
                const double ratio = fixed ? 48000.0/44100.0 : 1.0 + 0.05*std::sin(i*0.19);
                const int na = reused.resampleInterleaved(a.data(), 1024, input.data(), 128, ratio, false);
                const int nb = fresh.resampleInterleaved(b.data(), 1024, input.data(), 128, ratio, false);
                equal &= na == nb && std::equal(a.begin(), a.begin()+na, b.begin());
            }
            std::printf ("%s reset matches fresh: fixed=%d unity=%d\n",
                         equal ? "PASS" : "FAIL", fixed, returnToUnity);
            pass &= equal;
        }
    const auto reference = renderFrames (512);
    for (int block : {64, 128, 256})
    {
        const auto candidate = renderFrames (block);
        const bool equal = candidate == reference;
        std::printf ("%s R3 emitted-frame clock: block=%d vs512\n", equal ? "PASS" : "FAIL", block);
        pass &= equal;
    }
    return pass ? 0 : 1;
}
