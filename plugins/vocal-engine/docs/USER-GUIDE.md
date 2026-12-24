# Sattari Vocal Engine: user guide

A vocal effects chain in one plugin: punch, tone, saturation, modulation, doubles and
harmonies, and space. You can get a finished vocal sound with six knobs, and open more detail
only when you want it.

Vocal Engine does **no pitch correction** (no auto-tune). If the vocal needs tuning, tune it
before Vocal Engine.

## Quick start (2 minutes)

1. **Put it on your vocal track** as the first insert. It works on mono or stereo tracks.
2. **Set the key** if you will use harmonies. Choose your song's **Key** and **Scale** at the
   top: Layers' Harmony and Choir voices follow them. If you don't know them, open
   **Assistant → Learn My Voice** or **Match a Reference** and it will find them.
3. **Pick a preset** from the **Preset** menu (18 of them: Melodic Trap, Clean Rap, Clean Pop, Drill, Atmospheric and more).
4. **Sing, and turn the six knobs:**
   - **Impact**: punch and control (compression and transients).
   - **Motion**: movement: chorus, flanger, phaser, tremolo or an auto-wah filter.
   - **Texture**: warmth and grit.
   - **Presence**: body, clarity, brightness and air.
   - **Layers**: doubles, wide copies, harmonies or a choir.
   - **Space**: room, hall, echo or atmosphere.
5. **Compare.** Click **B**, change something, and switch between **A** and **B**. With
   **Match** on (under **More ▾**), both sides play at the same loudness, so you hear the
   difference in sound, not in level.

While recording, open **More ▾** and set **Quality** to **Tracking** for the lowest delay.
Switch to **Mix** when mixing.

## The main screen

The main screen is laid out like a lab instrument: a green screen (the CRT) on the left, and
six knob boxes on the right, one for each control (Impact, Motion, Texture, Presence, Layers
and Space). It opens simple: the knobs, the selected knob's modes, the levels, Scenes and A/B.
Everything else is folded away, never removed:

- the selected knob's shaping knobs are behind **Sound shaping ▾**;
- **More ▾** (next to Save) shows Quality, Key and Scale in the header, Expression and Morph
  in the bottom row, and Smart Lock, Copy and Match in the bottom bar. Click **Less ▴** to
  fold them again. Both choices are saved with your session.

- **Knobs**: how much of that control you get. The small green lamp on each scale shows the
  live amount, where Expression and the Performance Map are driving it right now. The top of
  the travel is marked red: past it, the effect is deliberately extreme.
- **Selecting a knob**: click a knob box (or Tab to the knob). The selected box is lit.
- **MODE** (under the knobs): the selected knob's modes as push-buttons; the lit one is
  active. For example, Motion can be Chorus, Flanger, Phaser, Tremolo or Filter; Layers can
  be Off, Double, Wide, Harmony or Choir.
- **Sound shaping ▾** adds the selected knob's four small shaping knobs. Each points straight
  up at the preset's own setting, and the number under it is how far you have moved it. When
  some are moved (on any knob), the button tells you how many.
- **The CRT** has three views, switched by the keys under it:
  - **Wave**: your voice going in (dim) and coming out (bright), lined up sample for sample.
  - **Pitch**: the pitch of both over the last 4 seconds. They should match: Vocal Engine
    does not change the pitch of your lead.
  - **Map**: the Performance Map. The dot moves with your delivery (projected or whispered,
    rap or sung). The knobs follow it as much as **Expression** allows. Set Expression to 0%
    to turn it off.
- **Bottom row**: **IN** and **OUT** gain with their meters; with More, **Expression** and
  **Morph** with the preset to blend toward.
- **Header**: preset, Save, More, Undo and Redo, and the Mixer, Studio, Scope and Assistant
  panels (with More: quality, key and scale). **Bottom bar**: Scenes and A/B Compare (with
  More: Smart Lock, Copy and Match), which stay in reach whichever panel is open.
- **Scenes 1–3** hold three versions of your settings; **Undo/Redo** step back and forth.

## The panels

- **Mixer**: the internal buses (lead, doubles, wide, harmony, choir, reverb, delay,
  atmosphere), each with level, pan, width, mute/solo, filters, drive, compression and sends.
- **Studio**: every setting the knobs drive, with its live value. **Pin** a setting to hold
  it whatever the knobs do. It also holds the rack: eight slots you can reorder, bypass or swap
  for other Sattari modules.
- **Scope**: the full oscilloscope, with the time and level scales, trigger, and which traces
  to show.
  - **Waveform** shows the input (dim) and the output (bright), lined up sample for sample.
  - **Pitch** shows the pitch of both over the last 4 seconds on your key's notes, and how far
    each is from the nearest note in the key ("IN 23¢, OUT 23¢": the plugin leaves the pitch
    where you sang it).
  - **Freeze** holds the picture.
- **Assistant** (everything runs on your computer; nothing is uploaded):
  - **Quick Actions**: twenty one-click changes such as "Warmer", "Brighter", "Chorus",
    "Auto-Wah" and "Delay Throws", or save your own.
  - **Describe Your Sound**: type "a bit brighter, more chorus, no reverb, in C minor".
  - **Match a Reference**: load a song you like, and it sets the knobs and key toward its sound.
  - **Learn My Voice**: sing for 10 seconds; it sets the high-pass, de-esser, mud cut,
    compression and key for your voice.

  Every suggestion lists the exact changes with a tick box each. Apply them in one undo step,
  or put them on **B** to compare first.

## Tips

- Start **Motion** low (10–30%). Chorus thickens, Flanger and Phaser sweep, Tremolo pulses,
  and Filter opens with your voice like a wah. Under **Sound shaping**, **Rate** sets the
  speed, **Depth** the sweep, **Feedback** the intensity and **Mix** the blend.
- **Smart Lock** (bottom bar, under More) keeps the parts you like, for example your Impact and Key
  settings, when you try another preset.
- **Morph** (bottom row, under More) blends toward a second preset; automate it for a section change.
- The **Bypass** button is loudness-matched too, so "on" never wins just because it is louder.
- Sessions saved with an earlier version that had Lock (pitch correction) open with Motion off.

## Troubleshooting

| What you notice | What to do |
|---|---|
| The vocal is out of tune | Vocal Engine does not tune: tune the vocal before it |
| Harmonies land on the wrong notes | Check Key and Scale |
| Voice sounds delayed while recording | Set Quality to Tracking (lowest delay) |
| Too much reverb on fast lines | Smart Reverb ducks while you sing; turn the Space knob down or try Room |
| CPU is high | Layers' Harmony and Choir modes cost the most; Double and Off cost the least |
