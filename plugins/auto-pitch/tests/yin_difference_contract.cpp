#include <sattari_audio_core/SattariYinDifference.h>
#include <array>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <random>

// Independent scalar reference: preserve the previous difference function and
// compare every supported lag, including tails that are not multiples of four.
static double reference (const float* x, int tau, int count)
{
    double sum = 0.0;
    for (int i = 0; i < count; ++i)
    {
        const double d = double (x[i]) - double (x[i + tau]);
        sum += d * d;
    }
    return sum;
}

int main()
{
    std::array<float, 2048> frame {};
    std::mt19937 random (20261204);
    std::uniform_real_distribution<float> noise (-1.0f, 1.0f);
    double maxRelativeError = 0.0;
    int cases = 0;
    for (int fixture = 0; fixture < 64; ++fixture)
    {
        for (int i = 0; i < int (frame.size()); ++i)
        {
            switch (fixture % 4)
            {
                case 0: frame[size_t (i)] = 0.0f; break;
                case 1: frame[size_t (i)] = float (0.18 * std::sin (i * 0.028)
                    * (1.0 + 0.3 * std::sin (i * 0.002))); break;
                case 2: frame[size_t (i)] = float (0.2 * std::sin (i * 0.1)
                    + 0.1 * std::sin (i * 0.2) + 0.05 * noise (random)); break;
                default: frame[size_t (i)] = noise (random)
                    * std::pow (10.0f, -fixture / 10.0f); break;
            }
        }
        for (int tau = 1; tau < int (frame.size()) - 1; ++tau)
        {
            const int count = int (frame.size()) - tau;
            const double expected = reference (frame.data(), tau, count);
            const double actual = sattari::dsp::yinSquaredDifference (
                frame.data(), frame.data() + tau, count);
            const double error = expected == 0.0 ? std::abs (actual)
                : std::abs (actual - expected) / expected;
            maxRelativeError = std::max (maxRelativeError, error);
            ++cases;
            if (! std::isfinite (actual) || error > 8.0e-14)
            {
                std::printf ("FAIL fixture=%d lag=%d relative_error=%.12g\n",
                             fixture, tau, error);
                return 1;
            }
        }
    }
    if (sattari::dsp::yinSquaredDifference (nullptr, nullptr, 0) != 0.0)
        return 1;
    std::printf ("PASS YIN differences: %d comparisons, max_relative_error=%.12g\n",
                 cases, maxRelativeError);
    return 0;
}
