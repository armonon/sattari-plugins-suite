#pragma once

// ─────────────────────────────────────────────────────────────────────────────
// DesignTokens — a 1:1 mirror of docs/reference/tokens.css, which is the
// ENFORCEABLE source of truth for the perform screen's visual language.
//
//   "Looks consistent" == "uses these tokens". Do not introduce ad-hoc values.
//   When a built component looks different from its reference, the REFERENCE WINS.
//
// If tokens.css changes, change this file in the same commit. Every colour, radius,
// type size and duration a component uses must come from here — not from a hex
// literal typed at the call site (which is how the old palette drifted: it had
// kPanel = #131316 where the token is #101014, and kPanelDeep = #0B0B0D where the
// token is #0E0E11).
// ─────────────────────────────────────────────────────────────────────────────

// juce_graphics only (Colour / Font), NOT JuceHeader.h — the standalone component
// render targets don't link Tracktion, and pulling the umbrella header in here broke
// them. Tokens must stay cheap enough for any target to include.
#include <juce_graphics/juce_graphics.h>

namespace stemdeck::tokens
{

// BLOCKS (2026-12-10): the surface went light. White ground, black ink, and solid
// stem-coloured blocks. Stem hues keep their fixed identity in two strengths:
// stem* is deep enough to be text or a line on white (AA), block* is the solid
// fill that black ink sits on. Never set text in block*, never fill a block with stem*.

// ── Surfaces (lightest → darkest, by nesting depth) ──────────────────────────
inline constexpr juce::uint32 bgApp          = 0xffFFFFFF;   // white ground
inline constexpr juce::uint32 bgPanel        = 0xffF5F6F7;   // region surface
inline constexpr juce::uint32 bgPanel2       = 0xffECEDEF;   // lifted contextual surface
inline constexpr juce::uint32 bgWell         = 0xffECEDEF;   // waveform / musical content well
inline constexpr juce::uint32 bgWell2        = 0xffDDE0E3;   // deepest meter / timeline recess
inline constexpr juce::uint32 bgControl      = 0xffE4E6E9;   // control face
inline constexpr juce::uint32 bgControlHover = 0xffD6D9DD;
inline constexpr juce::uint32 bgTile         = 0xffE9EBED;   // insert tile / knob face
// Not a named var in tokens.css: the reference's channel components use this inline
// for an IDLE channel panel. Recorded here so it stays a token, not a call-site hex.
inline constexpr juce::uint32 bgIdle         = 0xffF5F6F7;   // idle source surface

// ── Borders ──────────────────────────────────────────────────────────────────
inline constexpr juce::uint32 borderSubtle = 0xffC9CCD1;
inline constexpr juce::uint32 borderFaint  = 0xffDFE1E4;   // stem-lane dividers, grid lines

// ── Foreground (ink ladder; every step but fgFaint is AA on bgControl) ──────────────────────────────────
inline constexpr juce::uint32 fgPrimary   = 0xff111111;   // ink: headline numerics, active
inline constexpr juce::uint32 fgSecondary = 0xff2E3135;   // body copy
inline constexpr juce::uint32 fgTertiary  = 0xff4A4E53;   // labels, inactive
inline constexpr juce::uint32 fgMuted     = 0xff55595E;   // captions, hints
inline constexpr juce::uint32 fgFaint     = 0xff8A8F95;   // disabled, dividers

// ── Warn / meter ─────────────────────────────────────────────────────────────
inline constexpr juce::uint32 signal   = 0xff0B6B47;   // active / signal present
inline constexpr juce::uint32 selected = 0xff111111;   // focus / primary action: ink face, white text
inline constexpr juce::uint32 effects  = 0xff7B2FD0;   // automation / effects
inline constexpr juce::uint32 warn     = 0xff8F5200;   // solo / caution
inline constexpr juce::uint32 warn2    = 0xff8F5200;   // take marker / caution
inline constexpr juce::uint32 meterHot = 0xffD1203C;   // clip / overload / record
inline constexpr juce::uint32 recordFill = 0xffD1203C;   // white-text recording face
// Semantic accents (2026-12-05 token sweep: these replaced ~40 hand-typed hex
// values, including five slightly different reds that all meant "record").
inline constexpr juce::uint32 danger      = 0xffD1203C;   // record / destructive / clip
inline constexpr juce::uint32 neutral     = 0xff5F646A;   // full-mix / unclassified
inline constexpr juce::uint32 neural      = 0xff0B6F62;   // on-device neural result
inline constexpr juce::uint32 autoVolume  = 0xff0B6F62;   // automation curve: volume
inline constexpr juce::uint32 autoPitch   = 0xffB81E55;   // automation curve: pitch
inline constexpr juce::uint32 autoFilter  = 0xff8F5200;   // automation curve: filter
inline constexpr juce::uint32 markerIntro = 0xff0A6A8A;   // intro-end cue marker
inline constexpr juce::uint32 markerOutro = 0xff8F5200;   // outro-start cue marker

// ── Channel accents ─────────────────────────────────────────────────────────
// Ink tones, not hues (2026-12-18 UX review). They were teal, blue, violet and amber,
// and teal and blue ARE the bass and drums stem colours, so channel A's clips in the
// timeline, the session grid and the inspector read as "bass" and B's as "drums".
// A stem colour means that stem only; a channel is named by its letter.
inline constexpr juce::uint32 deckA = 0xff2E3135;
inline constexpr juce::uint32 deckB = 0xff4A4E53;
inline constexpr juce::uint32 deckC = 0xff5F646A;
inline constexpr juce::uint32 deckD = 0xff3B3F44;

// ── Stem colours (FIXED IDENTITY — never remap) ──────────────────────────────
inline constexpr juce::uint32 stemVox      = 0xffB81E55;   // pink, deep: text / lines on light
inline constexpr juce::uint32 stemVoxLight = 0xff9C1747;
inline constexpr juce::uint32 stemDrm      = 0xff1A5FBD;   // blue, deep
inline constexpr juce::uint32 stemDrmLight = 0xff154C98;
inline constexpr juce::uint32 stemBas      = 0xff0B6F62;   // teal, deep
inline constexpr juce::uint32 stemBasLight = 0xff09594F;
inline constexpr juce::uint32 stemOth      = 0xff5F5D55;   // gray, deep
inline constexpr juce::uint32 stemOthLight = 0xff4B4943;

// ── Blocks: solid stem fills. Ink (blockInk) is the only text colour on them. ───
inline constexpr juce::uint32 blockVox = 0xffFF8DB0;
inline constexpr juce::uint32 blockDrm = 0xff7DB8FF;
inline constexpr juce::uint32 blockBas = 0xff5FE0CC;
inline constexpr juce::uint32 blockOth = 0xffC9C7BC;
inline constexpr juce::uint32 blockOff = 0xffECEDEF;      // a stem that is not playing
inline constexpr juce::uint32 blockInk = 0xff111111;
// The action bar: the one dark surface, always at the bottom edge.
inline constexpr juce::uint32 barFace    = 0xff111111;
inline constexpr juce::uint32 barControl = 0xff33363A;
inline constexpr juce::uint32 barText    = 0xffFFFFFF;
inline constexpr juce::uint32 barTextDim = 0xffC4C8CD;
// Meters and warnings. A stem colour means that stem and nothing else, so level
// meters and warnings use these, never blockVox / blockBas.
inline constexpr juce::uint32 barMeter    = 0xffE6E8EB;   // level on the action bar
inline constexpr juce::uint32 barMeterHot = 0xffFF7A8A;   // at the ceiling, on the bar (7.6:1 on barFace)
inline constexpr juce::uint32 barWarn     = 0xffFF7A8A;   // warning words on the bar
inline constexpr juce::uint32 dangerInk   = 0xffA8162F;   // red words on a light red face (6:1, AA)

// ── Radii (flat system — tight and consistent) ──────────────────────────────
// Flat means hierarchy comes from TONE STEPS between surfaces, not from outlines,
// shadows or big rounded cards. Corners are small everywhere so panels read as
// regions of one surface rather than floating cards.
inline constexpr float radiusPanel   = 8.0f;   // source / master region
inline constexpr float radiusWell    = 6.0f;   // musical content well
inline constexpr float radiusControl = 6.0f;   // button, stepper
inline constexpr float radiusInner   = 3.0f;   // chip inside a control
inline constexpr float radiusPill    = 3.0f;   // status capsule

// ── Spacing scale (4px rhythm — do not deviate) ──────────────────────────────
inline constexpr int gap1 = 2, gap2 = 3, gap3 = 4;
inline constexpr int gap4 = 5;    // DEFAULT gap between sibling controls
inline constexpr int gap5 = 6, gap6 = 8;   // gap6 = gap between panels
inline constexpr int gap7 = 9;    // panel inner padding
inline constexpr int gap8 = 11, gap9 = 12, gap10 = 14;
// The smallest thing a pointer may be asked to hit, in both directions.
inline constexpr int hitMin = 28;
inline constexpr int toolIconWidth = 36;      // a header button that is only its icon
inline constexpr int toolButtonTight = 90;    // a header button with icon and two short words, no spare padding
// Header tempo readout: room for "240.0 BPM" at the readout font.
inline constexpr int tempoReadoutWidth = 80;
// Header key box: room for "F# min" and its arrow.
inline constexpr int keyBoxWidth = 84;
// The one primary action in a bar (Export mix).
inline constexpr int exportActionWidth = 120;
// The way back on every page: same place (top left), same size.
inline constexpr int backButtonWidth = 112, backButtonHeight = 36;
// A Blocks page: side margin, and the black action bar along the bottom.
inline constexpr int pageMargin = 24, actionBarHeight = 60;
// A mixer channel strip: narrowest before strips scroll, and widest it grows to.
// Past the max, a wider window leaves its spare width at the far right, after the
// master, never between controls. 460 keeps two EQ columns and a level block a
// hand can sweep without the faders turning into long bars.
inline constexpr int mixerStripMin = 150, mixerStripMax = 460;
// The title row of a page: the back button, the page name and one line about it.
inline constexpr int pageHeaderHeight = 52;

// ── Type sizes (tabular figures required for ALL numerics) ───────────────────
inline constexpr float tCaption   = 10.0f;   // hints
inline constexpr float tLabel     = 11.0f;   // panel headers (uppercase + tracking)
inline constexpr float tSmall     = 12.0f;   // secondary labels, tags
inline constexpr float tBody      = 13.0f;   // control labels
inline constexpr float tControl   = 13.0f;   // button text, values
inline constexpr float tName      = 17.0f;   // track / instrument name
inline constexpr float tReadout   = 18.0f;   // LUFS, gain readouts
inline constexpr float tDisplay   = 26.0f;   // big tempo / key numerics
inline constexpr float tDisplayLg = 30.0f;   // biggest (dual-tempo panel)

inline constexpr float trackLabel = 0.06f;   // uppercase header letter-spacing

// ── Motion (all interruptible) ───────────────────────────────────────────────
inline constexpr int durHover  = 90;
inline constexpr int durPress  = 40;
inline constexpr int durState  = 220;   // loop on, sync lock, segment swap
inline constexpr int durDrawer = 340;   // source focus / contextual reveal

// ── Helpers ──────────────────────────────────────────────────────────────────
inline juce::Colour c (juce::uint32 argb) noexcept { return juce::Colour (argb); }

// A step of emphasis. On a light surface stronger means DARKER; call sites used to
// say brighter(), which was right on graphite and washes out on white.
inline juce::Colour emphasise (juce::Colour colour, float amount = 0.25f) noexcept
{ return colour.darker (amount); }

// Display face for the few big words on a Blocks surface.
inline juce::Font display (float size)
{
   #if JUCE_MAC || JUCE_IOS
    return juce::Font (juce::FontOptions ("Avenir Next", "Heavy", size));
   #elif JUCE_WINDOWS
    return juce::Font (juce::FontOptions ("Segoe UI", "Black", size));
   #else
    return juce::Font (juce::FontOptions (size, juce::Font::bold));
   #endif
}

// Stem display order VOX / DRM / BAS / OTH, shared by Perform and Arrange.
inline juce::Colour blockFill (int displayStem) noexcept
{
    switch (displayStem) { case 0: return c (blockVox); case 1: return c (blockDrm);
                           case 2: return c (blockBas); default: return c (blockOth); }
}

// Active control: a flat accent tint. activeBorder is kept for call sites that
// still stroke, but flat surfaces should prefer the fill alone.
inline juce::Colour activeFill   (juce::Colour accent) noexcept { return accent.withAlpha (0.16f); }
inline juce::Colour activeBorder (juce::Colour accent) noexcept { return accent.withAlpha (0.40f); }

// Flat chip: a status/readout capsule drawn as a tinted fill with no outline.
// `strong` = the state is ON (fill reads as the accent); otherwise a quiet tint.
inline void flatChip (juce::Graphics& g, juce::Rectangle<float> r, juce::Colour accent, bool strong,
                      float corner = radiusPill)
{
    g.setColour (strong ? accent.withAlpha (0.24f) : c (bgControl));
    g.fillRoundedRectangle (r, corner);
}

// The fixed-width face each system ships. Asking for one that is not there falls back
// to a proportional face, and then changing digits jitter.
#if JUCE_WINDOWS
inline constexpr const char* monoFace = "Consolas";
#else
inline constexpr const char* monoFace = "SF Mono";
#endif

// Numerics MUST be tabular so digits don't jitter as values change.
inline juce::Font numeric (float size, bool medium = false)
{
    return juce::Font (juce::FontOptions (monoFace, size,
                                          medium ? juce::Font::bold : juce::Font::plain));
}

// Native technical faces keep the desktop build self-contained. SF Mono is
// bundled with macOS and falls back through JUCE on other hosts.
inline juce::Font technical (float size, bool medium = false)
{
    return juce::Font (juce::FontOptions (monoFace, size,
                                          medium ? juce::Font::bold : juce::Font::plain));
}

// Human-facing controls use the system UI face. Reserve SF Mono for changing
// numbers and compact engineering readouts; putting every action in monospace
// makes ordinary language harder to scan and gives the surface a prototype feel.
inline juce::Font ui (float size, bool medium = false)
{
    return juce::Font (juce::FontOptions (size,
                                          medium ? juce::Font::bold : juce::Font::plain));
}

inline juce::Font section (float size, bool bold = true)
{
    return juce::Font (juce::FontOptions (size,
                                          bold ? juce::Font::bold : juce::Font::plain));
}

inline juce::Colour deckAccent (int index) noexcept
{
    switch (index & 3) { case 0: return c (deckA); case 1: return c (deckB);
                         case 2: return c (deckC); default: return c (deckD); }
}

} // namespace stemdeck::tokens
