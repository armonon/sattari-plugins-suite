# Songboard UX review, phase 2 (branch songboard-uxreview)

Commits on songboard-uxreview: bf22037 (history hang, panels), 4890d4b (stem colours, Session), 7fa82a8 (the rest),
c55ca79 on its own branch songboard-history-hang (hang fix + StemDeckWorkflowPanels guard, mergeable first),
d46faaf and the last merge (codex/iphone-studio, perform-mixer and phone grid), 08f2c1f (Perform, Mixer, source fixes).
Pictures: `build/uxreview/before/` (975cd63) and `build/uxreview/after/` (7fa82a8). Every screen at 1280x800 and 1680x1050. Script: `build/uxreview/render-all.sh <outdir> [filter]`.

## Scores

| Screen | Before | After | What changed | Not 10 yet, and why |
|---|---|---|---|---|
| Earlier versions (history) | hang | 9 | **Hang fixed**: a "•" inside `Time::formatted` made wcsftime fail in the C locale and JUCE grew its buffer forever. The page froze as soon as one saved version existed (pre-existing, 02b30b0). Rows show date, time and the note; buttons Keep a version / Go back to this / Save note / Show file / Delete, with tooltips; the delete dialog says songs and recordings stay | Buttons are JUCE TextButtons, not the Blocks button |
| Export centre | 6 | 9 | A reason shared by four rows is said once in the heading, not four times; disabled buttons say why in a tooltip; loudness wording in plain words; header and bar from tokens | "Other tempo" and the four loudness choices are small; the right column is empty at 1680 |
| Stems export, fifth file | – | 9 | "Rest" renamed "Rest of the mix"; the package note says what it is and when you need it in one read | Not seen by a user yet |
| Command palette | 4 | 9 | White, anchored under Search, plain sentence-case names for every action (no codes, no "deck"), heading "Actions" | – |
| Search in header | 6 | 9 | Always visible (it showed only with Tools open) | – |
| Session grid | 6 | 8.5 | Clips are ink/grey, not the drums colour (stem colour misuse); plain wait labels ("No wait", "1/4 bar"...); each column's stop says "Stop"; tooltips on every cell, scene, stop and wait choice | Two channels leave the right half empty at 1680; scene rename is right-click only |
| Transitions and looper (flow) | 2 | 8 | Retitled; every label and finding in plain words; section headings no longer drawn under the controls | Still a dense panel of combo boxes; best folded into Perform later |
| Quick inspector | 4 | 8 | White, plain metrics (Tempo, Key, Reading the song), buttons in words with tooltips | – |
| Library | 5 | 8 | Sentence case throughout, clear button names (Add music, Tidy up, Suggest a set, Load the set), filter names in words, preview hint says what double-click does, widths fixed so nothing is cut | Search field and filters are still system-styled combos; "Remove" looks enabled with no crate chosen |
| Full timeline | 4 | 7 | Lane names in sentence case at paint time (stored names unchanged: MIDI maps and projects use them), effect moves one colour (`effects`) and plain names, "Take N", "Last 60 s", "Bounce edits", "← Blocks" | M/S/A/R/I lane tags are about 18 px, under hitMin 28. Fixing needs `layoutTimeline` changes in the area the userflow branch is editing; left for after it lands |
| Tools | 7 | 9 | Switches show a state dot (filled on, ring off) so "on" no longer looks like an action; "Microphone level"; header/bar tokens; the header gear is drawn | Half the page is empty at 1680 |
| Master | 7 | 8 | Header/bar tokens; greyed buttons explain why (follow host, audio setup) | Deferred until perform-mixer lands |
| Source page | 7 | 8 | Switch state dots | – |
| Guide (onboarding) | 6 | 8.5 | Progress bar fills by step (it showed full at step 1); "Start" on the last page | Body text is system font; card floats over the dashed drop target |
| Health check | 2 | 8.5 | The report was white on a light well (text set before its colour): now ink, monospaced; title Health check; plain subtitle | The report lines are developer terms (heartbeat, intent coverage); fine for a support report |
| Perform (after perform-mixer) | 7 | 8.5 | Waveform strip, section marks and level now read well. Key clash chip: red ink and outline, not a pale red fill that read as the vocals block | Loop 8 and Echo look enabled with no tracks (bottom bar, waits for userflow); the right column is an empty drop target with two tracks |
| Channel page | 7 | 8 | EQ, filter, pitch fills from the middle; sections row | EQ reads 0-100 with 100 = flat. That is the app-wide gain scale (gainscale, also the parameter text), so it stays; the source page now matches it instead of reading dB. "No sections found" on short songs takes a row |
| Mixer | – | 8 | Meter marks carry their minus sign | At 1680 the strips keep their width and leave a wide gap before Master; the channel Level fill is a very large black block |
| Blocks Arrange, Perform bottom bar | 7 | deferred | Not graded: userflow branch not landed | Design notes already sent |

## Colour rule fixes (one stem colour = that stem only)
- Channel accents `deckA..D` were teal/blue, the same as the bass and drums stems. Now ink tones
  (`DesignTokens.h`, `docs/reference/tokens.css`). Stem lane colours in the timeline and waveform now name
  the stem tokens directly.
- **Touches other sessions' areas:** `MobileDesignTokens::trackColour` reads `deckAccent`, so the phone's
  track colours become ink tones too; CamelotWheel, TempoPanel and the sync colours in the LookAndFeel follow.
  Tell the phone session.

## Findings for deferred screens
- Perform: "No tracks yet" shows even with an input or MIDI channel on the board. With no tracks the bar still
  offers Loop 8 and Echo, enabled (bottom bar: after userflow lands).
- Header: the key control "Off ▾ maj" does not say what it does.
- Arrange empty: all ten bar buttons are disabled with nothing saying why or what to do first.

## Files of others touched (all wording, drawing or layout; no audio behaviour)
WorkflowPanels.h (history hang fix, guide, flow panel), PerformanceFeatures.h (finding text),
MusicLibraryView.{h,cpp}, MainPluginEditor_ArrangementPaint.cpp (paint-time wording only),
MainPluginEditor_Export.cpp (Rest lane name and note), BlocksPerformView.h (BlockButton gains an
opt-in state dot; default unchanged), MainPluginProcessor.h (default status string only).

## Text for CLAUDE.md (§5), for the coordinator to add
- **Switches show their state.** A `BlockButton` that is an on/off setting calls `setShowsState (true)`:
  a filled dot when on, a ring when off. Black alone means "selected" in a group of choices.
- **Never put non-ASCII in a `Time::formatted` format.** wcsftime fails in the C locale and JUCE loops
  forever. Format in ASCII and join the parts.
- **Channel accents are ink tones.** Stem colours mean that stem and nothing else.

## Checks run (7fa82a8 code)
StemDeckLayout: all checks passed. StemDeckBlocks: BLOCKS_OK. ctest render-based contract tests
(StemDeckBlocks_* for blocks, channel, detail, master-dock, master-output, mixer at 1280 and 1024;
StemDeckSource_* input and MIDI; StemDeckBlocksArrange and Small; StemDeckChannelArrange): 21 of 21.
All 27 screens rendered at both sizes, none failed. Not run: the full contract suite, ReplayHash
(no audio code was changed). Not done: clicking through the standalone app by hand.

## The hang guard
StemDeckWorkflowPanels (contract): the real SessionHistoryPanel lists one saved version and must draw in 5 s;
a 30 s watchdog fails a hang. Passes in 4 ms. Run against the old format it fails: "a panel did not finish
drawing in 30 s (hang)", exit 2.

## Arrange render slowdown (2026-12-18, not a hang)
render-all's blocks-arrange took 36-87 min in two runs; the same scenario as ctest StemDeckBlocksArrange took 86 s.
A sample showed the export job working the whole time (half in TruePeakOversampler::push), results correct; the Mac was at
load 51 with about 70 MB free (swapping). blocks-arrange is out of render-all; its picture comes from the ctest run.

## Perform, channel page, Mixer toward 10 (2e5eb0e)
| Screen | Was | Now | Changed | Still not 10, and why |
|---|---|---|---|---|
| Perform | 8.5 | 9 | Header major/minor greyed until a key is chosen, plain key tooltips; key clash chip outlined (08f2c1f) | The bottom bar: Loop 8 and Echo enabled with no tracks, "No tracks yet" with only an input. Waits for userflow (agreed split) |
| Channel page | 8 | 9.5 | Sync and Key lock show on/off dots; "End loop" | EQ reads 0-100 with 100 = flat: the app-wide gain scale (parameter text too). Changing it is a product call, not a polish |
| Mixer | 8 | 9.5 | Master next to the strips; Gain label passes AA; Mute/Solo dots; meter marks with minus signs | Level is a large black block by design (Blocks look); with two channels the right third is empty at 1680 |
Checks: Layout, Blocks, WorkflowPanels, PerformSurface pass; ctest StemDeckBlocks_* and StemDeckSource_* 18 of 18; 26 renders
(perform, channel, all tools, master, source, mixer) at both sizes in build/uxreview/after6.

## Merge of codex/iphone-studio 5745fba (48b7e99)
Clean merge (WaveformDisplay, MobilePerformance). Checked on 48b7e99:
build with no errors; StemDeckLayout passed, BLOCKS_OK, WORKFLOW_PANELS_OK, PERFORM_SURFACE_OK;
ctest StemDeckBlocks_*/StemDeckSource_* 18/18; 26 renders ok in after9/ (replaces after6/).
The overview wave strip on Perform shows bar numbers on both channels, from getDeckBarGrid.
Generated audio only.

## 9f41826: EQ in dB, mixer strip width from tokens
- EQ readout is dB on the channel page, the Mixer and the source page, through one
  formatter, `gainscale::eqTextFromDb`. It reads "0 dB" at the centre, one decimal under
  10 dB ("-6.8 dB"), whole dB above, and "Kill" at kMinDb. The EQ floor is -24 dB, a
  cut rather than a kill, so the bottom reads "-24 dB". Tooltips give the range.
  Parameters and stored values are unchanged.
- Not changed: the host-facing parameter text (percentGainParam, shared with Volume) still
  reads 0-300 % in a DAW's generic editor and automation lanes. Changing that is a
  display-only follow-up, but it is shared with the channel Volume.
- Mixer: strips already grew to 460 px with the master right after them (2e5eb0e). The
  limits are now DesignTokens `mixerStripMin` / `mixerStripMax` (150 / 460).
- Checks: build clean; Layout, BLOCKS_OK, WORKFLOW_PANELS_OK, PERFORM_SURFACE_OK; ctest 18/18;
  26 renders in after9/ (after7/ deleted). Generated audio only.
- Grades: channel page 10, Mixer 9.5 (with two channels at 1680 the spare width at the
  far right is by design). Perform 9 until the bottom bar is redone after the userflow merge.

### Text for CLAUDE.md (§5)
EQ is read in dB everywhere (channel page, mixer, source page) through
`gainscale::eqTextFromDb`; levels and gains stay on the 0-300 scale (100 = as it
arrives). Mixer strip limits are `tokens::mixerStripMin` / `mixerStripMax`.

## a2cdec1 + 028468b: EQ parameter text in dB; 8ecf0a5: merge of codex/iphone-studio f258172
- New `eqDbParam` (MainPluginProcessorInternal.h) for every channel's Low/Mid/High. It keeps
  the ID, version hint, range, skew and default of `percentGainParam`. It changes only the
  label ("dB") and the text, which is `gainscale::eqTextFromDb`, the same as the app's
  readouts; it reads its own text back. Volume and the other gains keep 0-300 %.
  Display only: no ID, range or saved value changes; takes and projects are unaffected.
- StemDeckPluginCheck now loads the built VST3 and checks all 24 EQ bands: "0 dB" at the
  default, text ends in dB, text reads back within 0.01 of the value. It passes, and
  "a second copy restores every parameter (0 wrong)" still passes.
- Merged codex/iphone-studio f258172 (includes songboard-stability) as 8ecf0a5, no conflicts.
- Checks on 028468b: build clean; Layout, BLOCKS_OK, WORKFLOW_PANELS_OK, PERFORM_SURFACE_OK;
  ctest Blocks/Source 18/18; ctest StemDeckPluginCheck + StemDeckArchitectureContract 2/2;
  26 renders in after9/ (after8/ deleted). Generated audio only; not tried in a real DAW.

### Text for CLAUDE.md (§5, after the EQ sentence)
The channel EQ parameters (`eqDbParam`) show the same dB text to a host, so a DAW's
automation lane and the app agree. StemDeckPluginCheck guards it.

---

## 51b17bd — seven screens (Master, Tools, Track tools, Source, Library + empty states, Export, Earlier versions)

Checks on this commit: build 0 errors; StemDeckLayout passes; BLOCKS_OK, WORKFLOW_PANELS_OK, PERFORM_SURFACE_OK; ctest `StemDeckBlocks_|StemDeckSource_` 18/18 (master-dock included, so the new auto-master click path is exercised). Renders at 1280x800 and 1680x1050 in `build/uxreview/after10/` (master, master-output = Tools page, tracktools, source-input, source-midi, library, export-empty, history, perform-empty). Before pictures: `after9/` and `after/`.

| Screen | Before | After | What changed | Still not 10, and why |
|---|---|---|---|---|
| Master (loudness, export loudness) | 8.5 | 9.5 | Targets turn auto master on directly; "Off" is a fourth choice, not an On/Off toggle next to greyed-out targets. State dots on mute/solo/mono/quieter/silent. Em dash for no reading. | State dot sits tight to the text on the narrowest buttons at 1280. |
| Tools (project, timing, mic, MIDI, effects rack) | 9 | 9.5 | "Export mix", "Send settings to controllers". | Effects rack still a dense list; regrouping it would move controls (behaviour-adjacent), left alone. |
| Track tools (All tools) | 9 | 9.5 | "Hold to repeat, in beats"; "Own file" for a stem's source. | Many small rows; the page is a power page and reads as one. |
| Source page | 9 | 9.5–10 | "Audio setup" button, and the status line points to it by that name. | — |
| Library / file browser + drop states | 8 | 9 | Up next always shows its list and A–D load buttons at 1280x800 (was an empty grey column with "Show"). Perform empty/drop state checked: 9.5. | JUCE-style combo boxes and the detail row (visible but disabled with no song) are still the old look. Perform empty state's only flaw is the bottom bar, deferred until userflow lands. |
| Export dialog + finished/report | 9 | 9.5 | A blocked reason shared by every row is said once; finished message reads dBTP, not dB. | Finished/report state checked in code only: the export-take render is too slow on a loaded Mac. |
| Earlier versions (History) | 9 | 9.5–10 | Date-only rows (no "No note" line), Delete set apart on the right, gap above the buttons, grey scrollbar (was JUCE blue). | Delete text is not red at rest. |

**Render artefact, not a bug:** some buttons look darker grey in renders. That is the pressed face flashed by `triggerClick` in the render harness, not a real state.

**Files owned by others that I edited:** `MusicLibraryView.cpp` (one layout threshold), `MainPluginEditor_Export.cpp` (one word in the finished message), `WorkflowPanels.h` (SessionHistoryPanel layout and colours), `BlocksExportView.h`, `tests/stemdeck_editor_render.cpp` (auto master is turned on through a target button now). No audio behaviour changed.

**Text for CLAUDE.md (§5):** "Auto master on the master page has no On/Off toggle: Streaming, Club and Warm turn it on with that target, and Off turns it off. A blocked reason shared by every export row is said once. History list rows show the date alone when a version has no note."

Deferred, waiting on the coordinator: Perform bottom bar and BlocksArrangeView (until userflow is merged); checking the sync chat's "unsteady beat" state in `describeBeatMatch` when it lands.

---

## 67a80d2 — after the userflow merge (b9f0e06 merges codex/iphone-studio 8eb4a1e): Blocks Arrange, Perform bottom bar, "beat isn't steady"

Checks: build 0 errors; StemDeckLayout passes; BLOCKS_OK, WORKFLOW_PANELS_OK, PERFORM_SURFACE_OK, ARRANGEMENT_EDITING_OK; ctest `StemDeckBlocks|StemDeckSource_|StemDeckChannelArrange` 22/22, including StemDeckBlocksArrange (1280x800) and StemDeckBlocksArrangeSmall (1024x630), which press the real Arrange buttons, undo, redo, save and reopen. Renders at 1280x800 and 1680x1050: `build/uxreview/before11/` and `after11/` (perform-empty, perform-input = mic and instrument only, perform-typed, perform-blocks, arrange-empty, arrange-take).

| Screen | Before | After | What changed | Still not 10, and why |
|---|---|---|---|---|
| Blocks Arrange, with a take | 8.5 | 9.5 | The action bar is grouped: top row is what happens to the picked block (8 bars longer, 8 bars shorter, Fade the end, Give to B now, Split here, Delete); bottom row is play, record, All tracks, Undo, Redo, Tempo, Export mix. Before, Delete sat beside Undo and Split here between All tracks and Tempo. Row heads keep the name and its level and pitch together at the top in tall rows. The popover level tooltip now names the arrow keys, like the row's own. | The row menu and the level/pitch popover are checked in code only (a popup menu cannot be rendered offline). "0 st" is DAW shorthand; its tooltip spells out semitones. |
| Blocks Arrange, empty | 8.5 | 9.5 | The instructions wrap to a 560 px measure in secondary ink (two lines at 1280) instead of one 1030 px line. | The empty board has no primary button of its own; "Record a take" in the bar is the action. |
| Handover bar / pills | 9.5 | 9.5 | No change needed: pills, arrows and the handle read well at both sizes. | — |
| Perform bottom bar, two tracks | 9 | 9.5 | "Keys match" reads in full ink like "Beats line up"; a Match key that cannot act is outlined like every other bar button that is off. | At 1280 Line up shows "Line up B" without the reason (the cell is about 120 px); the reason is in its tooltip and accessible name, and shows in full at 1680. |
| Perform bottom bar, no track | 8.5 | 9.5 | Filter and Match key, when off, are outlined with muted words like Swap, Loop and Echo; before, Filter was a dark filled box and Match key bare text that read as a label for the crossfader's end. | — |
| Perform bottom bar, input only | 8 | 9.5 | Its sentence says "Drop a track on the board to mix it with your live channels" when only mic or instrument channels exist. | The crossfader ends still read A and B when no channel A exists (choosing them is behaviour; left). |
| "B's beat isn't steady" state | 8 | 9.5 | When the sentence does not fit the cell, the button draws its first clause whole ("B's beat isn't steady") instead of an ellipsis; its tooltip says "...so sync holds it at one tempo. Line up cannot fix that." It stays dim with no button face, as the sync chat designed. The model text is unchanged (`StemDeckAnalysisHold` pins it). | Not rendered: no render scenario has a song whose beat is unsteady; checked by reading the code and measuring the text against the cell. |

**Bug found by the gate, fixed before commit:** my first regrouping put seven buttons on the bottom row with minimums that, plus gaps, overflowed the 1024 px window; the solver shed Redo and StemDeckBlocksArrangeSmall failed ("Redo stopped after 0 steps"). Minimums now sum to 604 px against about 632 available.

**Files owned by others that I edited:** `BlocksArrangeView.h` (userflow's: action bar layout, row head layout, empty-state paint, one tooltip), `BlocksPerformView.h` (bottom bar paint and the Line up tooltip), `BlocksModel.h` (one sentence in `describeMix` for input-only; shared with the phone, which will show it too). No behaviour changed: every control keeps its callback, enabled rule and hit target.

**Text for CLAUDE.md (§5, Surfaces):** "Blocks Arrange's bar has two rows: the picked block's edits on top (longer, shorter, fade, give, split, delete), play, record, history and export below. Its minimum widths must fit 1024 px; `StemDeckBlocksArrangeSmall` fails when a button is shed. Bar buttons that cannot act are outlined with muted words, never filled or bare text."
