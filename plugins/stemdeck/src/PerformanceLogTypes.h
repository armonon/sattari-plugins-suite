#pragma once

// PerformanceLogTypes — the closed vocabulary of performance-log event types
// that ArrangementBuilder ACTS on (schema "SattariStemDeck.performanceLog.v3").
//
// The log also carries ~90 informational types (parameter_change, sync_change,
// effect_toggle, ...) that the arranger records but does not interpret; those
// stay free-form. The types below cut regions, so a typo on either side used
// to drop regions silently ("clip_lanuch" compiles, logs, and is ignored).
// Emitters and the builder now share these constants, so a misspelling is a
// compile error instead.
//
// One-way door: these strings are written into saved performance logs and
// re-read when a take is rebuilt. Never change a value; add new ones.

namespace stemdeck::perflog
{
inline constexpr const char* trackLoaded  = "track_loaded";
inline constexpr const char* trackCleared = "track_cleared";
inline constexpr const char* playStart    = "play_start";
inline constexpr const char* playStop     = "play_stop";
inline constexpr const char* cueJump      = "cue_jump";
inline constexpr const char* clipLaunch   = "clip_launch";
inline constexpr const char* clipStop     = "clip_stop";
inline constexpr const char* clipRelease  = "clip_release";
inline constexpr const char* micStart     = "mic_start";
inline constexpr const char* micStop      = "mic_stop";
inline constexpr const char* sceneLaunch  = "scene_launch";

// Arrangement JSON produced from a log. The importer refuses a NEWER major
// version rather than guessing at fields it does not know.
inline constexpr const char* arrangementSchemaPrefix = "SattariStemDeck.arrangement.v";
inline constexpr int arrangementSchemaMajor = 3;
} // namespace stemdeck::perflog
