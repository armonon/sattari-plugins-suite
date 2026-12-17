# One shared copy of the models (design, 2026-12-17)

**Status: proposal. Nothing is built.** It needs a go-ahead, because it changes
app code outside the release folder and where files live on users' Macs.

## What it saves

Each bundle (app, AU, VST3) carries its own copy of four models:

| Model | On disk | Compressed (gzip -6, measured) |
|---|---|---|
| neural-model.onnx (stems) | 370.2 MB | 177.3 MB |
| beat-model.onnx | 87.6 MB | 79.2 MB |
| keynet.onnx | 0.2 MB | 0.2 MB |
| scnet_coreml.mlmodelc (stems, Apple silicon) | 38.7 MB | 34.5 MB |
| **One copy** | **496.7 MB** | **291.3 MB** |

| | Three copies (now) | One shared copy | Saved |
|---|---|---|---|
| Models on disk | 1,490 MB | 497 MB | **about 990 MB** |
| Models in the download | about 874 MB | about 291 MB | **about 580 MB** |

The installer built on 2026-12-12 was 893 MB, before Core ML added about 104 MB.
So the download goes from roughly 1 GB to roughly 420 MB. Those two totals are
worked out from the table, not from a built package.

## Design

1. **Where:** `/Library/Application Support/Sattari Audio/Songboard/Models-1/`.
   It is a signed bundle with no code (`SongboardModels.bundle`, models in
   `Contents/Resources`). The folder name changes only if the models change, so an
   older plug-in and a newer app can sit side by side.
2. **Installer:** a fourth package, hidden from the Customize list and switched on
   whenever the app, AU or VST3 is chosen. The three bundles ship without models.
3. **Lookup order in the app:** environment override (tests) -> inside the bundle
   -> shared folder -> the user's `~/Library` copy. Because the bundle comes first,
   an app that was dragged in with its models inside still works on its own.
4. **Two kinds of app build:** the .pkg ships light bundles. If you ever offer a
   drag-install app, build it with `STEMDECK_BUNDLE_MODELS=ON` as today. A light
   app must never be offered as a drag install: it would have no models.

### Changes needed

| File | Change | Owner |
|---|---|---|
| `src/ModelLocator.h` | one more folder in `bundledModelFile()`; covers all three ONNX models | app code |
| `src/AppleStemEngine.cpp` `defaultModelFile()` | same fallback for `scnet_coreml.mlmodelc`, which is found by separate Swift code | app code |
| `native/NativeStems.cmake` | a switch to leave the Core ML model out of the bundles | app code |
| `scripts/release_stemdeck.sh`, `packaging/songboard/` | the fourth package, signing it, checking it | release |
| `scripts/uninstall_stemdeck.sh` | remove the shared folder | release |

## Can plug-ins read that folder inside a sandboxed DAW?

From Apple's sandbox rules on this Mac (macOS 26), by reading, not by a test:

- Sandboxed apps may read `/Library` except a few folders, and ours is not one
  of them (`application.sb`).
- The service that hosts AUs out of process may read
  `/Library/Application Support` (`com.apple.audio.AUHostingService.sb`).

Older macOS versions may differ. Check in Logic and GarageBand before shipping.

## Risks

1. **The shared folder is deleted or not installed.** Stems, beat and key fall back
   to the simple built-in analysis, with much worse stems. The app must say so
   plainly and not fail in silence. Today a missing model is quiet.
2. **Someone copies only the plug-in to another Mac.** It loses its models. Today
   that works.
3. **Models are outside the app's signature.** Only an admin can change that folder,
   and the bundle's own signature can be checked, but macOS does not check it for us.
4. **Version mismatch** if a model changes and the folder name does not. Rule: new
   model, new folder number.
5. **Uninstall by dragging to the Bin** leaves 497 MB behind. The read-me and the
   uninstall script must name the folder.

## A smaller alternative

Keep the models inside the app and let the plug-ins read them from
`/Applications/Sattari Songboard.app`. Same saving, no new folder, and the models
stay under the app's signature. But the plug-ins lose their stems when the app is
moved, deleted or not installed, which is easy to do by accident.

**Recommendation:** the shared folder, after the bundle id and data-folder names
are settled, because its path uses the same names. Work: a small change in three
app files, a new package, then a full install test on a clean account. It is not
needed for the first release to work: it makes the download smaller.
