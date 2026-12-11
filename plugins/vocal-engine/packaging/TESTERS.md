# Vocal Engine by Prem: public test build

Thank you for testing. This is an early test build, not a finished release.

## Status

- Automated tests and pluginval (strictness 10) pass on the build machines.
- It has not yet been tested in every DAW, and nobody has signed off the sound by ear.
- On Mac, the plug-ins and the app are signed with a Developer ID. The installer package itself is not signed, and nothing is notarized by Apple yet, so macOS asks you to confirm it once (see below). The Windows build is not code-signed.
- Expect bugs, and back up your projects before using it in one.

## Install

**macOS (Apple Silicon and Intel, macOS 11 or later): installer**

1. Download `VocalEngine-by-Prem-<version>-macOS.pkg` and double-click it.
2. macOS will say it can't check the package for malicious software, because it isn't notarized yet. Click Done (or OK). Then open System Settings › Privacy & Security, scroll down, and click **Open Anyway** next to the Vocal Engine message. On macOS 14 or earlier you can instead Control-click the package and choose Open.
3. Follow the installer. It installs the AU, the VST3 and the standalone app. Use Customize to leave any of them out.
4. Restart your DAW and rescan plug-ins. Look for **Sattari Vocal Engine** under the manufacturer **Sattari**.

To remove it, delete `Sattari Vocal Engine.component` from `/Library/Audio/Plug-Ins/Components`, `Sattari Vocal Engine.vst3` from `/Library/Audio/Plug-Ins/VST3`, and the app from `/Applications`.

**macOS without the installer (zip)**

Copy the bundles from the zip to `~/Library/Audio/Plug-Ins/Components/` and `~/Library/Audio/Plug-Ins/VST3/`, then run:

```
xattr -dr com.apple.quarantine ~/Library/Audio/Plug-Ins/Components/"Sattari Vocal Engine.component" ~/Library/Audio/Plug-Ins/VST3/"Sattari Vocal Engine.vst3"
```

**Windows (64-bit)**

1. Copy `Sattari Vocal Engine.vst3` to `C:\Program Files\Common Files\VST3\`.
2. Restart your DAW and rescan plug-ins. If SmartScreen warns about the standalone app, choose More info, then Run anyway.

**Linux (x86-64)**

1. Copy `Sattari Vocal Engine.vst3` to `~/.vst3/`.
2. Rescan plug-ins in your DAW (REAPER and Bitwig both work with VST3 on Linux).

Each download also includes a standalone app, so you can try the plug-in without a DAW.

## What to try

- Load a preset, sing or play a vocal, then try Simple and Detailed views.
- Click each knob and try its modes in the MODE row, especially Motion (Chorus, Flanger, Phaser, Tremolo, Filter).
- Switch the screen between Wave, Pitch and Map while you sing. In Pitch, the input and output should match: Vocal Engine does no pitch correction.
- Open a project saved with an earlier test build (with Lock): it should open with Motion off.
- Change the buffer size and sample rate while it plays, and save and reopen a project.

## Report what you find

Include your OS, DAW and version, buffer size and sample rate, the steps that cause the problem, and a screenshot if you can.
