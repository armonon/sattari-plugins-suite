#pragma once

// KeyMatch — the one place that decides how far to transpose a track so it sits
// in key with the project. Pure functions, no state: the audio thread, the
// status text, the editor's chips and the tests all call the same code, so the
// number a user reads is the number the renderer uses.
//
// MODE-AWARE, deliberately. The legacy KeyTarget path compares tonic pitch
// classes only, so it calls A minor and C major three semitones apart and
// shifts one of them — turning a perfect match (same notes, relative keys) into
// a clash. Here a key is compared by its Camelot number: relative major/minor
// share a number and need no shift.
//
//   Mode::sameKey  — move the track onto the target's Camelot number.
//                    Up to 6 semitones.
//   Mode::harmonic — move the track to the CHEAPEST compatible number: the
//                    target's, or one step either side on the wheel (a fifth up
//                    or down). Never more than 2 semitones. This is the DJ
//                    standard for "in key", and small shifts are what keep a
//                    pitch-shifted vocal sounding like a person.
//
// The track keeps its own mode: a minor track matched to a major project key
// lands on that key's relative minor.

#include <juce_core/juce_core.h>
#include <array>
#include <cstdlib>

namespace stemdeck::keymatch
{

enum class Mode { off = 0, sameKey = 1, harmonic = 2 };

inline juce::StringArray modeChoices() { return { "Off", "Same Key", "Harmonic" }; }

struct Key
{
    int  pc = -1;          // tonic pitch class, 0 = C
    bool minor = false;
    bool valid() const noexcept { return pc >= 0 && pc < 12; }
    bool operator== (const Key& o) const noexcept { return pc == o.pc && minor == o.minor; }
};

inline int wrapPc (int pc) noexcept { return ((pc % 12) + 12) % 12; }

// The relative-major tonic: the pitch class that identifies a Camelot number.
inline int relativeMajorPc (Key k) noexcept { return wrapPc (k.minor ? k.pc + 3 : k.pc); }

// Signed semitone step in [-5, +6] ... folded so a tritone resolves DOWN (-6):
// a downward shift reads as a natural voice, an upward one as a chipmunk.
inline int foldShift (int semitones) noexcept
{
    int d = wrapPc (semitones);
    if (d >= 6) d -= 12;   // 6 -> -6
    return d;
}

inline Key transposed (Key k, int semitones) noexcept
{
    return k.valid() ? Key { wrapPc (k.pc + semitones), k.minor } : k;
}

// Camelot number 1..12 (8A = A minor, 8B = C major).
inline int camelotNumber (Key k) noexcept
{
    const int step = (relativeMajorPc (k) * 7) % 12;   // circle-of-fifths index from C
    return ((7 + step) % 12) + 1;                       // C major = 8B
}

inline juce::String camelotLabel (Key k)
{
    return k.valid() ? juce::String (camelotNumber (k)) + (k.minor ? "A" : "B") : juce::String ("--");
}

inline juce::String keyName (Key k)
{
    static const char* names[] = { "C", "C#", "D", "Eb", "E", "F", "F#", "G", "Ab", "A", "Bb", "B" };
    return k.valid() ? juce::String (names[k.pc]) + (k.minor ? "m" : "") : juce::String ("--");
}

// Wheel steps between two keys' Camelot numbers (0..6), mode ignored.
inline int wheelDistance (Key a, Key b) noexcept
{
    const int d = std::abs (camelotNumber (a) - camelotNumber (b)) % 12;
    return d < 12 - d ? d : 12 - d;
}

// Compatible = same number (incl. relative), or one step either side.
inline bool compatible (Key a, Key b) noexcept
{
    return a.valid() && b.valid() && wheelDistance (a, b) <= 1;
}

// THE function. Semitones to add to the track so it matches `target` under
// `mode`. 0 when either key is unknown or matching is off.
inline int shiftFor (Key track, Key target, Mode mode) noexcept
{
    if (mode == Mode::off || ! track.valid() || ! target.valid())
        return 0;

    const int exact = foldShift (relativeMajorPc (target) - relativeMajorPc (track));
    if (mode == Mode::sameKey)
        return exact;

    // A fifth up/down on the wheel is +/-7 semitones of the relative major.
    // Prefer the smallest move; on a tie prefer the exact number, then down.
    const std::array<int, 3> candidates { exact, foldShift (exact + 7), foldShift (exact - 7) };
    int best = candidates[0];
    for (size_t i = 1; i < candidates.size(); ++i)
    {
        const int c = candidates[i];
        if (std::abs (c) < std::abs (best) || (std::abs (c) == std::abs (best) && best != exact && c < best))
            best = c;
    }
    return best;
}

// The shift the renderer applies, given a channel's raw parameter values.
// Choice indices are the APVTS ones: 0 = Off, 1..12 = C..B.
//
// keyMatch on  -> mode-aware match against the PROJECT key (masterKey + its
//                 mode). No project key set = nothing to match = 0.
// keyMatch off -> the LEGACY pitch-class path, unchanged bit for bit
//                 (masterKey overrides the channel's KeyTarget; tonic only). It
//                 stays so sessions captured before this existed replay as they
//                 sounded; new work should use keyMatch.
struct ChannelKeyParams
{
    int  keyMatchMode = 0;      // Mode
    int  masterKeyChoice = 0;   // 0 off, 1..12
    bool masterKeyMinor = false;
    int  keyTargetChoice = 0;   // legacy, 0 off, 1..12
};

inline Key projectKey (int masterKeyChoice, bool masterKeyMinor) noexcept
{
    return masterKeyChoice >= 1 && masterKeyChoice <= 12 ? Key { masterKeyChoice - 1, masterKeyMinor } : Key {};
}

inline int effectiveShift (Key track, const ChannelKeyParams& p) noexcept
{
    if (! track.valid()) return 0;
    const auto mode = (Mode) juce::jlimit (0, 2, p.keyMatchMode);
    if (mode != Mode::off)
        return shiftFor (track, projectKey (p.masterKeyChoice, p.masterKeyMinor), mode);

    const int choice = p.masterKeyChoice > 0 ? p.masterKeyChoice : p.keyTargetChoice;
    if (choice < 1 || choice > 12) return 0;
    int delta = (choice - 1 - track.pc) % 12;          // == TrackAnalyzer::nearestSemitoneDelta
    if (delta > 6)  delta -= 12;
    if (delta < -6) delta += 12;
    return delta;
}

} // namespace stemdeck::keymatch
