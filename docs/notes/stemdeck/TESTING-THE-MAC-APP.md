# Testing the Mac app (Sattari Songboard)

Installed: `/Applications/Sattari Songboard.app`, built 2026-12-17 from
`codex/iphone-studio` (the commit named "sync, replay and old takes proven"). Ad-hoc signed, not notarized. If macOS
refuses to open it, right-click it and choose Open once.

The old `/Applications/Sattari StemDeck.app` is untouched. Both use the same
bundle id, so run only one of them at a time.

## First five minutes

1. Open the app. Click **Options > Audio/MIDI Settings** and pick your
   interface. The yellow "Audio input is muted" bar is normal until you turn
   input on.
2. **Perform:** drag two songs onto the board. Each becomes a channel row.
   Stems arrive over the next minute; you can play straight away.
3. Press play on both, set the crossfader ends to the two channels, and blend.
   Tap a stem block to switch that stem off and on.
4. Press **Record**, do a rough transition, press **Record** again.
5. **Arrange:** the take is shown as stem rows. Try "8 bars longer" on the
   outgoing vocal, then "Fade the end". Undo works.
6. Set the export loudness on the master page (**Master**, bottom right):
   -14 LUFS suits streaming. Then export from the small menu button at the
   top right, **Export Center...**. The status line reports the file's LUFS
   and true peak.

Songs are analysed again the first time you load them: the beat positions are
more accurate than in the 12 December build. Fast AI stems need Apple silicon
and macOS 14; other Macs use the slower engine.

## What to listen for (no test can do this part)

- **Limiter:** push two loud songs together. Does the master pump or crunch?
- **Sync:** two songs at different tempos, Sync on. Do the kicks stay
  together over a few minutes? Strict mode follows the song's own drift.
- **Key lock:** pitch a song a few BPM. Do vocals stay natural?
- **Stems:** solo the vocal. How much drum bleed do you hear?
- **Export vs performance:** is the exported file cleaner than what you
  heard live?

## Known gaps

- Not notarized. Plug-in scanning only lists Sattari plug-ins, by design.
- DJ library import (Tools > Import a DJ library) has only been tested on
  files the test wrote, never on a real rekordbox or Traktor export.
- Nothing here has been listened to on good speakers yet.

## Telling me what broke

Say what you did, what you expected, and what happened. Then open the small
menu button at the top right, **Diagnostics...**, save the report, and give me
the file.
