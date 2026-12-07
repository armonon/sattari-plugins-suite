#pragma once

#include "SattariSlotRack.h"

// =============================================================================
//  Rack macros: each macro drives up to N assignable targets. A target is a
//  1-based index over (slot * addressableControls + control); 0 means unassigned.
//  Each mapping has a normalised low and high, and low > high is allowed, so a
//  macro can turn a control down as it turns up (a reversed range).
//  Mapped controls take the macro's value instead of their own; the last mapping
//  that names a control wins, exactly as Modular always behaved.
// =============================================================================

namespace sattari::rack
{

struct MacroMapping
{
    std::atomic<float>* target = nullptr;          // 0..legacy range
    std::atomic<float>* extendedTarget = nullptr;  // beyond the legacy range; wins when > 0
    std::atomic<float>* low = nullptr;
    std::atomic<float>* high = nullptr;
};

// The normalised value a mapping produces for a macro position.
inline float macroValue (float low, float high, float macro) noexcept
{
    return juce::jlimit (0.0f, 1.0f, low + macro * (high - low));
}

// The macro position that produces `value` (the inverse of macroValue), or -1 when
// the range is flat and every position gives the same value.
inline float macroPositionFor (float low, float high, float value) noexcept
{
    if (std::abs (high - low) < 1.0e-6f) return -1.0f;
    return juce::jlimit (0.0f, 1.0f, (value - low) / (high - low));
}

// Applies every mapping to a frame's per-slot control values (audio thread).
template <int Macros, int Mappings, int Slots, int Controls>
void applyMacros (std::array<std::array<float, Controls>, Slots>& values,
                  const std::array<std::atomic<float>*, Macros>& macroValues,
                  const std::array<std::array<MacroMapping, Mappings>, Macros>& maps,
                  int addressableControls) noexcept
{
    for (int m = 0; m < Macros; ++m)
        for (auto& map : maps[(size_t) m])
        {
            const float extended = map.extendedTarget->load();
            const int target = juce::jlimit (0, Slots * addressableControls, juce::roundToInt (finiteOr (extended > 0 ? extended : map.target->load()))) - 1;
            if (target < 0) continue;
            const float low = finiteOr (map.low->load()), high = finiteOr (map.high->load());
            values[(size_t) (target / addressableControls)][(size_t) (target % addressableControls)] = juce::jlimit (0.0f, 1.0f,
                low + finiteOr (macroValues[(size_t) m]->load()) * (high - low));
        }
}

} // namespace sattari::rack
