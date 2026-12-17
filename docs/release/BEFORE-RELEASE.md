# Before release: Sattari Songboard (macOS)

Updated 2026-12-17. Details: [README.md](README.md), [audit](songboard-release-audit-2026-12-12.md).

**Not ready to sell yet.** The packaging works as a dry run. Nothing has been
signed with your certificate, notarized, installed on a clean Mac or opened in a
DAW.

## A. Only you can do these

- [ ] **1. Make a Developer ID Installer certificate.** developer.apple.com >
      Certificates > "+" > Developer ID Installer, then double-click the file. You
      already have the Application one. The "3rd Party" installer certificate on
      this Mac is for the App Store only.
- [ ] **2. Store the notary login.** Make an app-specific password at
      appleid.apple.com, then run this in Terminal and paste it when asked:

      ```bash
      xcrun notarytool store-credentials sattari-notary --apple-id YOUR_APPLE_ID --team-id NJBZDU7XZX
      ```

- [ ] **3. Decide: may we ship the AI models?** Evidence, options and costs:
      [MODEL-LICENCES.md](MODEL-LICENCES.md). In order of risk:
      - `neural-model.onnx` (stems, Demucs): its author says the weights have no
        commercial licence. Plan to leave it out.
      - `scnet_coreml` (stems on Apple silicon): MIT from its author, but trained on
        music limited to non-commercial use. Ask a lawyer.
      - `keynet.onnx` (key): we trained it on music that was not cleared. Retrain it
        or turn it off.
      - `beat-model.onnx` (beats, beat_this): MIT, with a warning about its training
        music. Same lawyer question.

      Whatever you decide is one switch on step 8's command, for example without
      Demucs: `--models scnet,beat,key`. The default is all four. To retrain the key
      model: [keynet-retraining-plan.md](keynet-retraining-plan.md).
- [ ] **4. Decide the permanent names.** The bundle id (now
      `com.Sattari.SattariStemDeck`) and the data folders (now
      `~/Library/Sattari/StemDeck` and `~/Library/Sattari Audio/StemDeck`) are free
      to change today. After the first sale, a change costs users their settings
      and microphone permission.
- [ ] **5. Publish the source.** The app is GPLv3, so every buyer must be able to
      get the exact source of the build they bought. Push a public tag for it.
- [ ] **6. Decide: one shared copy of the models?** Saves about 580 MB of download.
      Not needed for the first release. See [shared-models-design.md](shared-models-design.md).

## B. Make the release

Start from committed source, with about 25 GB free.

- [ ] **7. Set the version** in `plugins/stemdeck/CMakeLists.txt` (`project(... VERSION)`).
- [ ] **8. Run it.** Set `STEMDECK_GATE_SONG` to a real song so the Core ML stems
      are checked too:

      ```bash
      export SATTARI_DEV_APP_ID="Developer ID Application: Armon Nasiri (NJBZDU7XZX)"
      export SATTARI_DEV_INSTALLER_ID="Developer ID Installer: Armon Nasiri (NJBZDU7XZX)"
      export SATTARI_NOTARY_PROFILE=sattari-notary
      export STEMDECK_GATE_SONG=/path/to/a/real/song.wav
      scripts/release_stemdeck.sh
      ```

      The script stops at the first failure: tests, macOS floor above 13.3, a missing
      CPU half, a missing model or licence, the AU check, or Apple saying no.
- [ ] **9. Read `audit.txt`** next to the .dmg. It must say `mode: release`, gates
      passed, and no `(+uncommitted changes)`.
- [ ] **10. Run pluginval on the new VST3** at strictness 10.

## C. Try it like a buyer

Use a second Mac, or a new macOS user account with no Songboard in its own
`~/Library/Audio/Plug-Ins`. The installer writes to /Applications and
/Library/Audio/Plug-Ins, so on this Mac it replaces the app in /Applications.

- [ ] **11.** Download the .dmg in a browser, open it and install. No warning should appear.
- [ ] **12.** Open the app. Load a song. Stems, beat and key appear.
- [ ] **13.** Add an audio input. macOS asks for the microphone. Say yes and see level.
- [ ] **14.** Record a take, edit it in Arrange, export, and listen to the whole file.
- [ ] **15.** Run `auval -strict -v aumu Sd01 Satr` there. This is the real AU check.
- [ ] **16.** Open the AU in Logic (and GarageBand) and the VST3 in Ableton. Save,
      close and reopen the project. Start stems inside each one.
- [ ] **17.** Repeat 11 to 13 on an Intel Mac, and on macOS 13 (the oldest we allow).
      Both use the slower stems, not Core ML.

## Testing the AU without touching your installed copy

macOS opens an AU by its code, not its path, so auval and pluginval always test the
**installed** one. Two ways around that:

- **Done by the release script:** `scripts/check_au_uninstalled.sh <file>` loads the
  AU straight from its file inside one test program. It covers sound, sizes and
  rates, parameters, saved state and the window. It does not replace auval.
- **For auval and pluginval:** use step 15's clean account. To do it in your own
  account instead, exactly one thing must be replaced:
  `~/Library/Audio/Plug-Ins/Components/Sattari Songboard.component`. Nobody has
  touched it.
