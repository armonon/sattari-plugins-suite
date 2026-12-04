#pragma once

namespace sattari::dsp
{
// Four independent double-precision accumulators remove the serial dependency
// in YIN's dominant inner loop. This leaves the difference function, frame,
// lag range and analysis cadence intact; no fast-math approximation is used.
inline double yinSquaredDifference (const float* first, const float* second,
                                    int count) noexcept
{
    double a = 0.0, b = 0.0, c = 0.0, d = 0.0;
    int i = 0;
    for (; i + 3 < count; i += 4)
    {
        const double x0 = double (first[i]) - double (second[i]);
        const double x1 = double (first[i + 1]) - double (second[i + 1]);
        const double x2 = double (first[i + 2]) - double (second[i + 2]);
        const double x3 = double (first[i + 3]) - double (second[i + 3]);
        a += x0 * x0;
        b += x1 * x1;
        c += x2 * x2;
        d += x3 * x3;
    }
    double sum = (a + b) + (c + d);
    for (; i < count; ++i)
    {
        const double x = double (first[i]) - double (second[i]);
        sum += x * x;
    }
    return sum;
}
}
