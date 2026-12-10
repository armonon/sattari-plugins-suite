# Vocal Engine: roadmap

Where the plugin stands (December 2026) and how it should grow. Each stage ends with something
that can be measured, in the same spirit as the render suite.

## Where it stands

- **Solid:**
  - real-time safety: no allocations on the audio thread, proven under automation and MIDI;
  - block-size determinism;
  - latency alignment, proven sample-exact with the Scope;
  - session robustness;
  - 249 checks plus pluginval at strictness 10 on Linux.
- **Missing before anyone pays for it:**
  - listening and DAW testing;
  - green macOS and Windows CI;
  - signing and installers;
  - CPU on real hardware (on the cloud VM, p99 is 23% at 48 kHz / 64 with Layers on Double,
    higher with Harmony or Choir; eight instances are not yet real time).

## Stage 1: v0.4, ready to ship

| Work | Done when |
|---|---|
| macOS and Windows CI (`.github/workflows/vocal-engine.yml`) green | Suite + pluginval 10 pass on all three; auval passes |
| Listening panel: 5 voices (rap, pop, R&B, whisper, choir) through every factory preset, blind A/B against the bypass and two reference chains | A written report with scores per preset; presets under par reworked |
| DAW matrix: Logic, Ableton Live, Reaper, FL Studio, Pro Tools (when AAX exists), Cubase | Load, automate, save, reopen, render offline = realtime, MIDI to Lock, latency compensation null test, in each |
| CPU on Apple Silicon and a desktop x86 | p99 below 25% of real time for one instance at 48 kHz / 64; eight instances in real time |
| First screen: Simple and Detailed views are built (saved per session); next, a usability test | Usability test with 5 people: the main task done without help |
| Signing, notarization, installers (pkg / exe), licence handling | Clean install and uninstall on fresh machines |
| User guide with a 2-minute quick start: written (`docs/USER-GUIDE.md`) | Shipped with the installer |

## Stage 2: v0.5, Lock as a flagship

Lock already does key and scale correction, MIDI Note and Chord, transpose, concert pitch,
Vox (a talkbox-style synth voice) and the pitch view. Next:

1. **Live key detection.** Follow the song's key from the vocal itself (the Assistant already
   estimates key offline) or from Sattari Key over the suite's bus (`BUS-HUB-PROTOCOL.md`),
   with a lock button so it stops moving.
2. **Microtonal scales.** VoxSynth and the suite's maqam work already handle scales in cents.
   Give Lock a cent-based scale (maqamat, 19/24-TET, just intonation), shown on the pitch
   view's grid.
3. **Per-note behaviour.** Different retune speed for short and held notes, scoop and fall
   preservation at note starts and ends, and vibrato added on held notes (the engine's
   `pitchOffsetCents` path, as Auto Pitch's Add Vibrato does).
4. **Pitch to MIDI.** Send the detected notes out as MIDI, so a vocal can drive a synth or
   become a melody line. The planner already knows the target note.
5. **Formant and gender.** A formant shift beside transpose, so +7 doesn't sound like
   a chipmunk. The rack's Face module already has the Rubber Band formant engine.
6. **Edit on the pitch view.** Click a phrase to force its note, or drag it, written into an
   automation lane (the engine's `forcedTargetMidi` is the hook). This is where Lock moves
   from live correction into editing.
7. **Studio quality in Mix mode.** Use the Rubber Band Studio engine at higher latency when
   Quality is Mix, as the known limits already say.

## Stage 3: v0.6, a voice-aware session tool

- **ARA 2** in hosts that support it: Lock and the Assistant see the whole take, not just the
  live stream (offline note detection, phrase-level choices).
- **Assistant:** match a reference by sections (verse, chorus) and suggest automation, not
  just a static setting; learn from the user's undo history as well as A/B choices.
- **Doubles and harmonies from MIDI:** play the harmony line instead of choosing intervals.
- **Stems:** Vocal Engine as the lead chain in Sattari Mix, with the doubles and effect
  returns sent out on separate outputs.

## Stage 4: v1.0 and after

- AAX (Pro Tools) and AUv3 (iPad), using the same engine.
- Preset packs per genre and per singer type, made from the listening panel's results.
- A performance mode for the Standalone: low-latency monitoring, a big pitch view and scene
  buttons for live shows.

## How we decide what comes next

1. Measure first. Each feature gets a check in the render suite before it is called done, the
   way the Scope and Lock MIDI were.
2. Listening and DAW results come before features. A feature nobody can hear or use in a host
   does not raise the product's quality.
3. Keep the audio thread clean: no locks, no allocations, block-size invariant. The suite
   enforces it.
