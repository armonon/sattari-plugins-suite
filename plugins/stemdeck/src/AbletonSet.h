#pragma once

// ─────────────────────────────────────────────────────────────────────────────
// AbletonSet — writes an Ableton Live 12 Set (.als: gzipped XML).
//
// Shared by the desktop export (clips at their places in the mix, warped to its
// tempo) and the phone export (one rendered WAV per lane from zero, MobileExport).
// It writes the document only: the caller puts the audio where the paths point.
//
// Units inside a Live Set, read from sets Ableton ships with Live 12: arrangement
// positions, warp beats, fades on a warped clip and automation times are beats. The
// loop fields of an UNwarped clip are seconds.
// ─────────────────────────────────────────────────────────────────────────────

#include <JuceHeader.h>
#include <utility>
#include <vector>

namespace stemdeck::ableton
{
// Live's own warp mode numbers. Beats and Tones pass audio at its own tempo through
// untouched; Complex is better for full mixes once the tempo changes.
enum class WarpMode { beats = 0, tones = 1, complex = 4 };

struct Clip
{
    juce::String name;
    juce::String relativePath;                 // from the folder of the .als, forward slashes
    juce::String absolutePath;                 // empty: the relative path stands in (a ZIP has no fixed place)
    juce::Colour colour { 0xff5cffe8 };
    juce::int64 lengthSamples = 0;
    double sampleRate = 48000.0;
    double start = 0.0, end = 0.0;             // where it sits in the arrangement, beats
    bool warped = false;
    WarpMode warpMode = WarpMode::complex;
    double sourceStart = 0.0, sourceEnd = 0.0; // what it plays: warp beats when warped, else seconds
    double sourceLength = 0.0;                 // the whole file, same unit
    double fadeIn = 0.0, fadeOut = 0.0;        // beats
    float gain = 1.0f;
    std::vector<std::pair<double, double>> warpMarkers;   // seconds into the file, beats
};
struct Track
{
    juce::String name;
    juce::Colour colour { 0xff5cffe8 };
    bool muted = false;
    std::vector<Clip> clips;                   // must not overlap: Live cannot hold that
    std::vector<std::pair<double, float>> volume;   // beats, linear gain; empty = fader at 0 dB
};
struct Locator { double beat = 0.0; juce::String name; };
struct Set
{
    double bpm = 120.0;
    std::vector<std::pair<double, double>> tempoSteps;    // beats, bpm; empty = one tempo throughout
    std::vector<Track> tracks;                 // 1 to 64
    std::vector<Locator> locators;
};

// Worker thread. Writes `file`, replacing it.
juce::Result writeSet (const Set&, const juce::File& file);

// Live's 70 clip colours; the index of the nearest one.
int nearestColour (juce::Colour) noexcept;
inline constexpr float kMaxFader = 1.99526238f;           // a Live volume fader tops out at +6 dB
} // namespace stemdeck::ableton
