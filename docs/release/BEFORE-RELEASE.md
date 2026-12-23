# Before release: Sattari Songboard (macOS)

Updated 2026-12-23. Details: [README.md](README.md), [audit](songboard-release-audit-2026-12-12.md).

**The build is ready; the release is not.** What is left needs you (section A). On
2026-12-23 the universal dry run (choice a, commit b6bb3fe) passed from start to end:

| Check | Result |
|---|---|
| Contract suite, in the release build | 103 of 103 |
| Real-time audio soak; Core ML stems on a real song | passed |
| Bundle audit: arm64 + x86_64, macOS 13.3 floor, four models, licences | passed |
| AU loaded from its file, arm64 and x86_64 (Rosetta) | passed |
| pluginval strictness 10 on the VST3 out of the .pkg, arm64 and x86_64 (Rosetta) | passed |
| Intel half of the app out of the .pkg, under Rosetta | starts, ran 45 s |

**Not done:** signing with your certificate, notarization, an install on a clean Mac, a
real Intel or macOS 13 Mac, auval on the installed AU, any DAW, and any listening test.

## A. Only you can do these, in this order

About **1 hour of your time** before the release run, plus about **1.5 hours** of
trying it afterwards. Minutes are estimates of your time, not waiting time.

| # | What | Why | Min |
|---|---|---|---|
| 1 | **Pick which AI models ship: a, b, c or d.** See [the four choices](MODEL-LICENCES.md#the-four-release-choices) | Their licences or training music are in doubt. The app works with any choice. It is one option on one command | 15 |
| 2 | **Pick the permanent names**: bundle id (now `com.Sattari.SattariStemDeck`) and data folders (now `~/Library/Sattari/StemDeck` and `~/Library/Sattari Audio/StemDeck`) | Free to change today. After the first sale, a change costs users their settings and microphone permission | 5 |
| 3 | **Make a Developer ID Installer certificate**: developer.apple.com > Certificates > "+" > Developer ID Installer, then double-click the file | Without it macOS blocks the installer. You already have the Application one. The "3rd Party" one on this Mac is for the App Store only | 10 |
| 4 | **Store the notary login** (command below) | Apple must check the app, or buyers see a warning. Only you may type the password | 10 |
| 5 | **Put the source online**: say yes to a public tag of the exact release code | The app is GPLv3, so every buyer may ask for its source | 5 |
| 6 | **Start the release** (section B), then read `audit.txt` | It signs with your name | 10 |
| 7 | **Try it like a buyer** (section C) and listen to a whole exported mix | No DAW or listening test has been done yet | 90 |

Not needed for a first release:

- **Yes to a 2.23 GB download**, to [retrain the key model](keynet-retraining-plan.md) on
  cleared songs (2 min).
- **One question to a lawyer**, if you pick a, b or c: may a paid app ship models their
  authors licensed as MIT, when part of the training music was not cleared? (30 min to
  write and send; I can draft it.)
- **One shared copy of the models**, about 580 MB less to download with choice a. See
  [shared-models-design.md](shared-models-design.md).

For step 4, make an app-specific password at appleid.apple.com, run this in Terminal, and
paste the password when asked:

```bash
xcrun notarytool store-credentials sattari-notary --apple-id YOUR_APPLE_ID --team-id NJBZDU7XZX
```

## B. Make the release

Start from committed source, with **8 GB free** (the script checks). It builds and packs
one format at a time and cleans up in between; [README.md](README.md#disk-space) has the
figures.

- [ ] **0. Plan the time.** The dry run took 1 h 22 min on this Mac when it was quiet
      (2026-12-23). A real run adds five notarizations (2 to 15 minutes each). It needs
      only the keychain prompt from you.
- [ ] **1. Set the version** in `plugins/stemdeck/CMakeLists.txt` (`project(... VERSION)`).
- [ ] **2. Run it.** Set `STEMDECK_GATE_SONG` to a real song so the Core ML stems
      are checked too:

      ```bash
      export SATTARI_DEV_APP_ID="Developer ID Application: Armon Nasiri (NJBZDU7XZX)"
      export SATTARI_DEV_INSTALLER_ID="Developer ID Installer: Armon Nasiri (NJBZDU7XZX)"
      export SATTARI_NOTARY_PROFILE=sattari-notary
      export STEMDECK_GATE_SONG=/path/to/a/real/song.wav
      scripts/release_stemdeck.sh --choice b      # a, b, c or d: your pick from step 1
      ```

      The script stops at the first failure: tests, macOS floor above 13.3, a missing
      CPU half, a missing model or licence, the AU check, or Apple saying no.
- [ ] **3. Read `audit.txt`** next to the .dmg. It must say `mode: release`, gates
      passed, and no `(+uncommitted changes)`.

## C. Try it like a buyer

Use a second Mac, or a new macOS user account with no Songboard in its own
`~/Library/Audio/Plug-Ins`. The installer writes to /Applications and
/Library/Audio/Plug-Ins, so on this Mac it replaces the app in /Applications.

- [ ] **1.** Download the .dmg in a browser, open it and install. No warning should appear.
- [ ] **2.** Open the app. Load a song. Tempo, key and stems appear. With a model left
      out, Tools (bottom line) and a channel's All tools page say so.
- [ ] **3.** Add an audio input. macOS asks for the microphone. Say yes and see level.
- [ ] **4.** Record a take, edit it in Arrange, export, and listen to the whole file.
- [ ] **5.** Run `auval -strict -v aumu Sd01 Satr` there. This is the real AU check.
      Then run pluginval (already in /Applications) on the installed VST3:
      `/Applications/pluginval.app/Contents/MacOS/pluginval --strictness-level 10 --validate "/Library/Audio/Plug-Ins/VST3/Sattari Songboard.vst3"`
- [ ] **6.** Open the AU in Logic (and GarageBand) and the VST3 in Ableton. Save,
      close and reopen the project. Start stems inside each one.
- [ ] **7.** Repeat 1 to 3 on an Intel Mac, and on macOS 13 (the oldest we allow). With
      choice a they get AI stems, slower. With b, c or d they get the quick stems.

## Testing the AU without touching your installed copy

macOS opens an AU by its code, not its path, so auval and pluginval always test the
**installed** one. Two ways around that:

- **Done by the release script:** `scripts/check_au_uninstalled.sh <file>` loads the
  AU straight from its file inside one test program. It covers sound, sizes and
  rates, parameters, saved state and the window. It does not replace auval.
- **For auval and pluginval:** use step C5's clean account. To do it in your own
  account instead, exactly one thing must be replaced:
  `~/Library/Audio/Plug-Ins/Components/Sattari Songboard.component`. Nobody has
  touched it.
