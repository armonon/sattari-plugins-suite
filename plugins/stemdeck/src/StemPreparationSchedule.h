#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace stemdeck
{
// Background-only scheduling: after a seek, prepare the nearest unprocessed
// segment at/after the new playhead, wrapping only once the forward region is
// covered. A completed current segment must not send work back to an old cue.
inline void prioritizeStemSegment (std::vector<int64_t>& order, std::size_t nextIndex,
                                   int64_t wanted, int64_t totalSegments)
{
    if (nextIndex >= order.size() || totalSegments <= 0) return;
    wanted = std::clamp<int64_t> (wanted, 0, totalSegments - 1);
    const auto first = order.begin() + (std::ptrdiff_t) nextIndex;
    const auto distance = [=] (int64_t segment)
    {
        return (segment - wanted + totalSegments) % totalSegments;
    };
    const auto nearest = std::min_element (first, order.end(), [&] (auto a, auto b)
    {
        return distance (a) < distance (b);
    });
    std::iter_swap (first, nearest);
}
}
