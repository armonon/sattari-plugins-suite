# Sattari Songboard 0.5.0: release audit (2026-12-12)

Build audited: `build/stemdeck-release-pkg` (Release, universal, ONNX on, models
bundled, LTO on), from the uncommitted working tree on `codex/iphone-studio`.
Packaged with `scripts/release_stemdeck.sh --dry-run --skip-build --skip-gates`.
Full machine audit of that run: `build/releases/Sattari-Songboard-0.5.0-UNSIGNED-DRYRUN/audit.txt`.

> **Update 2026-12-17.** This describes the 2026-12-12 build, which has since been
> deleted with its `audit.txt`. Changed since: Core ML stems are in the build by
> default (floor still meant to be 13.3), the release script covers them, `ci.yml`
> uses the new name, and the AU can be tested without installing it. Current list:
> [BEFORE-RELEASE.md](BEFORE-RELEASE.md).

> **Checked on 2026-12-17** with a small dry run: Apple silicon only, built for
> macOS 14.0, ONNX models left out, gates skipped. Logs:
> `validation/plugin/release-checks-2026-12-17/`.
> - The script refused that build at the normal 13.3 limit, as it should. With the
>   limit raised to 14.0 the audit passed and the .pkg and .dmg were made.
> - AU taken out of that .pkg: passes `check_au_uninstalled.sh`. The older AU
>   installed on this Mac (2026-12-10) fails it on switches that come back between
>   on and off, the same fault pluginval found on 2026-12-12. So the test can see it.
> - VST3 taken out of that .pkg: pluginval strictness 10, passed.
> - **Not done:** a universal 13.3 build with Core ML, auval on the new AU, any DAW.

**Verdict: the packaging is ready. A notarized release still needs a Developer ID
Installer certificate and a notary profile (only the owner can make them), and
four product decisions listed at the end.**

## 1. Bundles

| | App | AU | VST3 |
|---|---|---|---|
| File name | Sattari Songboard.app | Sattari Songboard.component | Sattari Songboard.vst3 |
| Display name | Sattari Songboard | Sattari Songboard | Sattari Songboard |
| Bundle id | com.Sattari.SattariStemDeck | same | same |
| Version | 0.5.0 (0.5.0) | 0.5.0, AU 0x500 | 0.5.0 |
| AU code | | aumu Sd01 Satr, "Sattari: Sattari Songboard" | |
| CPU | arm64 + x86_64 | arm64 + x86_64 | arm64 + x86_64 |
| macOS floor | 13.3 (all Mach-O files) | 13.3 | 13.3 |
| Size | 557 MB | 556 MB | 556 MB |

Every Mach-O file in each bundle was checked: the main binary, the
`StemDeckPluginSandbox` helper and `libonnxruntime.1.22.0.dylib`. Each one is
universal, has a 13.3 floor and the hardened runtime, and loads nothing outside
the bundle or the OS. None has an absolute rpath. The three models
(neural-model 370 MB, beat-model 88 MB, keynet 0.2 MB) are in each bundle's
`Contents/Resources` and are byte-identical to `models/`.

### Fixed by the release script on the staged copy (the build does not set them)

- **No `NSMicrophoneUsageDescription` in the app.** macOS needs this text to ask
  for the microphone. Without it, a hardened app gets silence from inputs (or
  is killed by TCC). Added: "Sattari Songboard records the audio inputs you add
  as channels (microphone, turntable or line in)."
- **No `LSMinimumSystemVersion`.** Finder would let a macOS 12 user open the app,
  which then fails at launch. Now set from the binary's floor (13.3).
- **Empty `NSHumanReadableCopyright`.** Now set.
- **The helper was signed as "Sattari Songboard"**, with the same identifier as
  the app. It is now `com.Sattari.SattariStemDeck.PluginSandbox`, with its own
  entitlements.
- **Entitlements were one list for everything**, including `allow-jit`, which
  nothing needs. They are split now (`packaging/songboard/`):
  - app: `device.audio-input` (without it, a hardened app records silence even
    after the user says yes) and `cs.disable-library-validation` (the app hosts
    Sattari plug-ins in its own process);
  - helper: `cs.disable-library-validation` only;
  - AU / VST3: none. A plug-in runs with its host's entitlements.

The right long-term home for the first three is CMake (`MICROPHONE_PERMISSION_ENABLED`,
`MICROPHONE_PERMISSION_TEXT` and `COMPANY_COPYRIGHT` on `juce_add_plugin`, through
`sattari_add_plugin()`). The script only adds a key when the build left it out,
so moving them there later is safe.

### The rename broke release tooling (fixed)

The product was renamed but these still looked for `Sattari StemDeck.app` and
would have failed or validated nothing: `release_stemdeck.sh` (which also never
shipped the AU), `run_stemdeck_release_gate.sh`, `validate_stemdeck_app_bundle.sh`,
`package_stemdeck_app_alpha.sh` and `uninstall_stemdeck.sh`. All are fixed.
`.github/workflows/ci.yml` was fixed on 2026-12-17 (not run on GitHub yet), and so
were `package_stemdeck_alpha.sh` and `package_alpha_local.sh`.

## 2. Release script

`scripts/release_stemdeck.sh` (usage in [README.md](README.md)). Tested as a dry
run on this build, all the way through:

| Step | Dry run |
|---|---|
| Preflight (tools, assets, identities, notary profile) | ran (no identity checks in a dry run) |
| Build, contract suite, RT soak | build reused; **gates skipped** for this run |
| Stage, embed ONNX Runtime, fix Info.plist, licences | ran |
| Sign inside out, hardened runtime, per-binary entitlements | ran, ad-hoc |
| Audit every Mach-O (CPUs, floor, runtime, team, links, rpaths, models) | **pass** |
| Notarize + staple the three bundles | needs credentials |
| .pkg: app/AU/VST3 as separate choices, not relocatable, 13.3+, both CPUs, licence page | built, 893 MB, inspected |
| Sign + notarize + staple .pkg | needs credentials |
| .dmg with the pkg and a read-me | built, 877 MB, `hdiutil verify` ok |
| Sign + notarize + staple .dmg, Gatekeeper check | needs credentials |

What the dry run cannot show: whether Apple accepts the notarization. The usual
reasons for a rejection are covered by the audit step (hardened runtime
everywhere, secure timestamp, no ad-hoc code left inside, no unsigned helper),
but only a real submission proves it.

Installer behaviour, from the expanded package: app to /Applications, AU to
/Library/Audio/Plug-Ins/Components, VST3 to /Library/Audio/Plug-Ins/VST3. The
preinstall step removes old-named "Sattari StemDeck" bundles from those three
folders, only when their bundle id is ours. The AU postinstall restarts
`AudioComponentRegistrar`. The installer has **not** been run on this Mac: that
would write to /Applications and /Library and replace your installed copies.

## 3. pluginval (strictness 10)

pluginval 1.0.4 was already in /Applications, so nothing was downloaded. Logs of
the second run: `validation/plugin/pluginval-2026-12-12/` (the first run's log was
overwritten; its 13 failures are listed below).

- **VST3, first run: FAILED** "Plugin state restoration", 13 of 339 parameters:
  every one a switch (Key Lock on channels A-D, Project Grid Lock, Crossfader
  Reverse, master stem mute/solo, Live Key Analysis, Project Sync, Play). A host
  can write a value between steps into a switch, e.g. 0.28. JUCE's bool keeps
  that raw value, and APVTS `replaceState()` compares the saved value with the
  snapped one, sees them equal and skips the write. The switch behaved
  correctly, but hosts would display and automate 0.28.
  **Fixed** in `MainPluginProcessor_State.cpp`: after `replaceState()`, every
  discrete parameter is snapped to its nearest step.
- **VST3 after the fix: PASS**, all test groups at strictness 10 (bus layouts,
  automation at 44.1/48/96 kHz with 64-1024 blocks, thread safety, fuzzing,
  state).
- **AU: not tested that day** (see the 2026-12-17 note at the top). pluginval was pointed at the new build's component,
  but macOS opens an AU by its code (`aumu Sd01 Satr`). It loaded the copy
  installed in `~/Library/Audio/Plug-Ins/Components` instead: a 2026-12-10
  arm64-only build without the fix. That copy failed the same test on 4
  switches. The same problem applies to `validation/plugin/auval-strict-2026-12-11.txt`:
  it certifies whatever AU was installed that day, not a particular build.
  Testing the new AU means replacing the installed one, which needs the owner's OK.

## 4. First run (empty preferences)

The app taken from the dry-run .pkg was launched directly with an empty fake
home folder (`HOME` pointed at a scratch folder), left running 17 minutes, then
quit with SIGTERM.

- Started and stayed up; quit cleanly on SIGTERM within 5 s.
- `libonnxruntime.1.22.0.dylib` loaded from `Contents/Frameworks` inside the
  app, not from the build tree.
- **No microphone prompt at launch.** That is correct: it should come when an
  input channel opens. The usage text is now in the plist. **The prompt itself
  was not seen**: that needs someone at the screen (my request to view the app
  window got no answer).
- **Models: present in the bundle, not exercised.** They load lazily on the
  first track, and no track was loaded in this run. `ModelLocator.h` looks in
  `Contents/Resources` first, where they are.
- Written, all inside the fake home:
  - `~/Library/Sattari/StemDeck/analysis-cache.db` (+ `-wal`, `-shm`)
  - `~/Library/Sattari Audio/StemDeck/Recovery/last-session.stemdeck`

  Every file the process had open was under the fake home. Nothing went to the
  real home's Preferences or Saved Application State. Files did change in the
  real `~/Library/Sattari/StemDeck/` during the same window. Other sessions run
  tests that write there, so this check cannot tell whose they were.

## 5. Decisions for the owner (one-way doors once a public release ships)

1. **Bundle id is still `com.Sattari.SattariStemDeck`, on all three formats.**
   Preferences, macOS microphone permission, AU caches and installer receipts
   all key on it. Changing it after release means users lose their microphone
   permission and settings, and the installer can no longer see the old copy.
   It is free to change now. Suggestion: `com.sattari.songboard` (app),
   `.au`, `.vst3`. One id shared by three formats works, but separate ids are
   the norm. (Set in CMake via `BUNDLE_ID`; not my file.)
2. **Data folders use the old name, in two different roots, outside Application
   Support:** `~/Library/Sattari/StemDeck/` (cache, stems, rekordbox cues) and
   `~/Library/Sattari Audio/StemDeck/` (onboarding flag, recovery). Apple's
   place is `~/Library/Application Support/<name>/`. Moving them after release
   needs migration code.
3. **The models ship three times** (app, AU and VST3, about 460 MB each), so
   about 1.4 GB on disk and an 880 MB download. One shared copy in
   `/Library/Application Support/Sattari/Songboard/Models`, with each bundle
   falling back to it, would save about 920 MB. That needs a `ModelLocator.h`
   change plus an installer change.
4. **AU inside sandboxed hosts.** The AU declares a
   `temporary-exception.files.all.read-write` resource, and its helper process
   may not be allowed to start inside GarageBand's or Logic's AU sandbox. Not
   tested: it needs a host.

## 6. What only the owner can do

1. Create a **Developer ID Installer** certificate (this Mac has only the
   Application one, plus an App Store installer certificate that cannot be used
   here).
2. Create the **notary keychain profile**:
   `xcrun notarytool store-credentials sattari-notary --apple-id <id> --team-id NJBZDU7XZX`
   (you type the app-specific password; it never passes through a script).
3. Run `scripts/release_stemdeck.sh` with the three variables in README.md, and
   answer the keychain prompt the first time codesign uses the key.
4. Allow (or do) replacing the installed AU at
   `~/Library/Audio/Plug-Ins/Components/Sattari Songboard.component` with this
   build, so pluginval and auval test the right AU.
5. Watch one real first run: add an input channel, see the microphone prompt
   and its wording, load a track, and confirm the AI stems start.
6. Install the signed .pkg once on a clean Mac or a test account, then open the
   AU and VST3 in Logic and Ableton.
7. Decide items 1-3 of section 5 before the first public download.
