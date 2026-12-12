#pragma once
#include <array>
// Fields: sine, triangle, saw, glide ms, attack ms, decay ms, sustain,
// release ms, cutoff Hz, vibrato Hz, vibrato cents, output dB.
struct FactoryPreset { const char* name; std::array<float,12> values; };
inline constexpr std::array<FactoryPreset,6> factoryPresets {{
    {"Velvet Boulevard", {1.0f, 0.0f, 0.0f, 50.0f, 40.0f, 100.0f, 0.8f, 200.0f, 600.0f, 4.0f, 5.0f, -20.0f}},
    {"Late Shift Sine", {1.0f, 0.0f, 0.0f, 80.0f, 30.0f, 200.0f, 0.9f, 400.0f, 1500.0f, 5.0f, 10.0f, -22.0f}},
    {"Sunset Glide", {0.33f, 0.33f, 0.34f, 250.0f, 60.0f, 300.0f, 0.7f, 500.0f, 3000.0f, 3.0f, 0.0f, -24.0f}},
    {"Lowrider Triangle", {0.0f, 1.0f, 0.0f, 100.0f, 50.0f, 150.0f, 0.6f, 300.0f, 400.0f, 4.0f, 2.0f, -20.0f}},
    {"Warm Asphalt Bass", {0.0f, 0.0f, 1.0f, 50.0f, 40.0f, 250.0f, 0.5f, 200.0f, 600.0f, 3.5f, 8.0f, -19.0f}},
    {"Neon Corner", {0.0f, 1.0f, 0.0f, 120.0f, 45.0f, 180.0f, 0.75f, 500.0f, 2000.0f, 5.5f, 12.0f, -21.0f}},
}};
