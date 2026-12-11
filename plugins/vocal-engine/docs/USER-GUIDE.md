# Sattari Vocal Engine: user guide

A vocal chain in one plugin: tuning, tone, punch, doubles and harmonies, and space. You can get
a finished vocal sound with six knobs, and open more detail only when you want it.

## Quick start (2 minutes)

1. **Put it on your vocal track** as the first insert. It works on mono or stereo tracks.
2. **Set the key.** Choose your song's **Key** and **Scale** at the top. If you don't know them,
   open **Assistant → Learn My Voice** or **Match a Reference** and it will find them.
3. **Pick a preset** from the **Preset** menu (18 of them: Melodic Trap, Clean Rap, Clean Pop, Drill, Atmospheric and more).
4. **Sing, and turn the six knobs:**
   - **Impact**: punch and control (compression and transients).
   - **Lock**: pitch correction. Low is natural, high is the hard-tuned sound.
   - **Texture**: warmth and grit.
   - **Presence**: body, clarity, brightness and air.
   - **Layers**: doubles, wide copies, harmonies or a choir.
   - **Space**: room, hall, echo or atmosphere.
5. **Compare.** Click **B**, change something, and switch between **A** and **B**. With
   **Match** on, both sides play at the same loudness, so you hear the difference in sound,
   not in level.

While recording, set **Quality** to **Tracking** for the lowest delay. Switch to **Mix** when
mixing.

## The main screen

The main screen is laid out like a mixing desk: one channel strip for each of the six
controls (Impact, Lock, Texture, Presence, Layers and Space), and a master section on the
right.

- **Fader**: how much of that control you get. The lights beside it show the live amount,
  where Expression and the Performance Map are driving it right now. The top of the fader
  travel is marked red: past it, the effect is deliberately extreme.
- **Mode buttons** (under the name plate) change what the control does. For example, Lock can
  be Natural, Tight, Melodic, Robotic or Vox; Layers can be Off, Double, Wide, Harmony or
  Choir.
- **Sound shaping ▾** (top of the master section) adds four small knobs to each strip. Each
  knob points straight up at the preset's own setting, and the number under it is how far
  you have moved it. When some are moved, the button tells you how many.
- **Master section**: input and output gain with their meters, the Performance Map,
  Expression, Morph and Lock tuning.
- **Header**: preset, quality, key and scale, Undo and Redo, and the Mixer, Studio, Scope and
  Assistant panels. **Bottom bar**: Smart Lock, Scenes and A/B Compare, which stay in reach
  whichever panel is open.
- **Lock tuning** (in the master section):
  - **MIDI: Note**: play a MIDI note and your voice locks to it. Play a melody and the vocal
    follows it. Let go of every note and Lock goes back to the key.
  - **MIDI: Chord**: hold a chord and its notes become the scale, so the tuning follows the
    song's chords.
  - **Transpose**: moves the tuned voice up or down by semitones.
  - **A4 tuning**: for songs not tuned to 440 Hz (432 Hz, for example).

  To send MIDI to Vocal Engine, route a MIDI track to it. In Logic, load it as a MIDI-controlled
  effect. In Ableton and Reaper, set the MIDI track's output to the Vocal Engine track.
- **Performance Map** (right): the dot moves with your delivery. Projected or whispered, rap or
  sung. The knobs follow it as much as **Expression** allows. Set Expression to 0% to turn it
  off.
- **Scenes 1–3** hold three versions of your settings; **Undo/Redo** step back and forth.

## The panels

- **Mixer**: the internal buses (lead, doubles, wide, harmony, choir, reverb, delay,
  atmosphere), each with level, pan, width, mute/solo, filters, drive, compression and sends.
- **Studio**: every setting the knobs drive, with its live value. **Pin** a setting to hold
  it whatever the knobs do. It also holds the rack: eight slots you can reorder, bypass or swap
  for other Sattari modules.
- **Scope**: see what the plugin does to your voice.
  - **Waveform** shows the input (dim) and the output (bright), lined up sample for sample.
  - **Pitch** shows the pitch of both over the last 4 seconds on your key's notes, and how far
    each one is from the nearest note in the key: "IN 23¢, OUT 2¢" means Lock is pulling the
    voice from 23 cents off to 2.
  - **Freeze** holds the picture.
- **Assistant** (everything runs on your computer; nothing is uploaded):
  - **Quick Actions**: twenty one-click changes such as "Warmer", "Brighter", "Tighter Tune" and "Delay Throws", or save your own.
  - **Describe Your Sound**: type "a bit brighter, no reverb, in C minor".
  - **Match a Reference**: load a song you like, and it sets the knobs toward its sound.
  - **Learn My Voice**: sing for 10 seconds; it sets the high-pass, de-esser, mud cut,
    compression, Lock and key for your voice.

  Every suggestion lists the exact changes with a tick box each. Apply them in one undo step,
  or put them on **B** to compare first.

## Tips

- Push the **Lock** fader up until the tuning sounds right, then use **Sound shaping → Speed**
  under Lock to change how quickly it reacts (fast for the hard-tuned sound, slow for natural)
  and **Humanize** to keep more of your natural movement.
- **Smart Lock** (bottom bar) keeps the parts you like, for example your Lock and Key settings,
  when you try another preset.
- **Morph** (bottom left) blends toward a second preset; automate it for a section change.
- The **Bypass** button is loudness-matched too, so "on" never wins just because it is louder.

## Troubleshooting

| What you notice | What to do |
|---|---|
| Tuning goes to the wrong notes | Check Key and Scale; or use MIDI Chord mode |
| Voice sounds delayed while recording | Set Quality to Tracking (lowest delay) |
| MIDI does nothing | Set Lock tuning → MIDI to Note or Chord, and route MIDI to the plugin's track |
| Too much reverb on fast lines | Smart Reverb ducks while you sing; turn the Space fader down or try Room |
| CPU is high | Layers' Harmony and Choir modes cost the most; Double and Off cost the least |
