/* -*- c-basic-offset: 4 indent-tabs-mode: nil -*-  vi:set ts=8 sts=4 sw=4: */

/*
    Rubber Band Library
    An audio time-stretching and pitch-shifting library.
    Copyright 2007-2023 Particular Programs Ltd.

    This program is free software; you can redistribute it and/or
    modify it under the terms of the GNU General Public License as
    published by the Free Software Foundation; either version 2 of the
    License, or (at your option) any later version.  See the file
    COPYING included with this distribution for more information.

    Alternatively, if you have a valid commercial licence for the
    Rubber Band Library obtained by agreement with the copyright
    holders, you may redistribute and/or modify it under the terms
    described in that licence.

    If you wish to distribute code using the Rubber Band Library
    under terms other than those of the GNU General Public License,
    you must obtain a valid commercial licence before doing so.
*/

#include "mathmisc.h"

#include <algorithm>
#include <cstdint>

namespace RubberBand {

namespace {

// Collapse a run of identical Farey updates. Each endpoint is an integer-valued
// double: staying at or below 2^53 makes the multiplication/addition below
// exactly equivalent to repeated additions. The mediants in one run are
// monotone, so testing the original epsilon/branch predicate at its last step
// also proves that no intervening step would have returned or changed branch.
std::uint64_t fareyRunLength(double ratio, int maxDenom, bool lower,
                            double n, double d, double stepN, double stepD)
{
    const double exactLimit = 9007199254740992.0; // 2^53
    if (!std::isfinite(ratio) || ratio < 0.0 || maxDenom <= 0 ||
        n < 0.0 || n > exactLimit || d < 0.0 || d > exactLimit ||
        stepN < 0.0 || stepN > exactLimit ||
        stepD < 0.0 || stepD > exactLimit) {
        return 1; // Preserve the original one-step path outside the proof domain.
    }

    const auto ni = std::uint64_t(n), di = std::uint64_t(d);
    const auto sn = std::uint64_t(stepN), sd = std::uint64_t(stepD);
    const auto limit = std::uint64_t(exactLimit);
    std::uint64_t last = limit;
    if (sn != 0) last = std::min(last, (limit - ni) / sn);
    if (sd != 0) {
        // The original loop permits the final update to exceed maxDenom;
        // its previous endpoint must still be at or below maxDenom.
        last = std::min(last, (std::uint64_t(maxDenom) - di) / sd + 1);
        last = std::min(last, (limit - di) / sd);
    }
    if (last < 2) return 1;

    const auto sameBranch = [=](std::uint64_t count) {
        const double mediant = (n + double(count) * stepN) /
                               (d + double(count) * stepD);
        return !(fabs(ratio - mediant) < 1e-9) &&
               (lower ? ratio > mediant : ratio <= mediant);
    };

    std::uint64_t good = 1, probe = 2;
    for (;;) {
        if (!sameBranch(probe)) break;
        good = probe;
        if (good == last) return good;
        probe = good > last / 2 ? last : good * 2;
    }
    // good is known to take this branch; probe is the first tested point that
    // does not. Find the exact boundary, without approximating the ratio.
    while (probe - good > 1) {
        const auto middle = good + (probe - good) / 2;
        if (sameBranch(middle)) good = middle;
        else probe = middle;
    }
    return good;
}

}

void pickNearestRational(double ratio, int max_denom, int &num, int &denom)
{
    // Farey algorithm, see
    // https://www.johndcook.com/blog/2010/10/20/best-rational-approximation/
    double a = 0.0, b = 1.0, c = 1.0, d = 0.0;
    double pa = a, pb = b, pc = c, pd = d;
    double eps = 1e-9;
    while (b <= max_denom && d <= max_denom) {
        double mediant = (a + c) / (b + d);
        if (fabs(ratio - mediant) < eps) {
            if (b + d <= max_denom) {
                num = a + c;
                denom = b + d;
                return;
            } else if (d > b) {
                num = c;
                denom = d;
                return;
            } else {
                num = a;
                denom = b;
                return;
            }
        }
        if (ratio > mediant) {
            const auto count = fareyRunLength(ratio, max_denom, true, a, b, c, d);
            if (count == 1) {
                pa = a; pb = b;
                a += c; b += d;
            } else {
                pa = a + double(count - 1) * c;
                pb = b + double(count - 1) * d;
                a += double(count) * c; b += double(count) * d;
            }
        } else {
            const auto count = fareyRunLength(ratio, max_denom, false, c, d, a, b);
            if (count == 1) {
                pc = c; pd = d;
                c += a; d += b;
            } else {
                pc = c + double(count - 1) * a;
                pd = d + double(count - 1) * b;
                c += double(count) * a; d += double(count) * b;
            }
        }
    }
    if (fabs(ratio - (pc / pd)) < fabs(ratio - (pa / pb))) {
        num = pc;
        denom = pd;
    } else {
        num = pa;
        denom = pb;
    }
}

size_t roundUp(size_t value)
{
    if (!(value & (value - 1))) return value;
    size_t bits = 0;
    while (value) { ++bits; value >>= 1; }
    value = size_t(1) << bits;
    return value;
}

size_t roundUpDiv(double divisionOf, size_t divisor)
{
    if (divisionOf < 0.0) return 0;
    return roundUp(size_t(ceil(divisionOf / double(divisor))));
}

}
