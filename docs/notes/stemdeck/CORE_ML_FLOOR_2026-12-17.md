# Core ML stems with a macOS 13.3 floor (2026-12-17)

**Answer: yes, it can be gated at run time.** The desktop default is now Core ML ON with
the deployment target at 13.3. **No real macOS 13 or Intel Mac has run it.**

## Why it works
- The SCNet model is Core ML specification 7, and its metadata says macOS 13.0. Nothing
  in it needs 14. It is compiled with `--deployment-target 13.0`.
- The Swift engine compiles for arm64 macOS 13.3 unchanged. Every Core ML class it uses is
  older than 13, so there is nothing to weak-link.
- Swift has no `Float16` on Intel Macs, so the engine is in the arm64 half only. The Intel
  half contains no Core ML engine code and uses ONNX.
- The gate is macOS 14 by choice, not need: 13 is untested, so it takes the ONNX path.
  `nativeStemsSupportedHere()` in `AppleStemEngine.cpp` decides.

## Switches
| Setting | Effect |
|---|---|
| `-DSTEMDECK_NATIVE_COREML=OFF` | build without it (no Xcode or model package needed) |
| `SATTARI_STEMDECK_COREML=0` | act as if this Mac cannot run Core ML stems |
| `SATTARI_STEMDECK_SEPARATOR_CMD=none` | no demucs command and no search for one |

Configure stops with a clear error when Xcode or the model package is missing
(`plugins/stemdeck/native/fetch_model.py`, 34.5 MB). Existing build folders keep their
cached values: pass `-DSTEMDECK_NATIVE_COREML=ON -DCMAKE_OSX_DEPLOYMENT_TARGET=13.3`.

## Checked (MUSDB18-HQ track 1, 210 s)
- arm64 build: app and sandbox helper minos 13.3.
- Universal Standalone from one Ninja build with the release flags: both halves minos
  13.3. AU and VST3 were not built universal.
- `StemDeckNativeStems`, arm64 build, load 5-6: Core ML under the playhead 2.4 s, whole song
  34 s. Broken model -> ONNX after 3.9 s. Gate forced shut -> the engine refuses to load,
  ONNX after 4.0 s, no Core ML region.
- Intel half, run under Rosetta on an Apple silicon Mac: ONNX stems after 26 s at load
  20-58. Not a speed figure for an Intel Mac.

## Limits
- A real run on macOS 13, and on Intel hardware, is untested.
- ONNX speed on those Macs is unknown; on a busy Mac it can fall behind a playing deck.

## Found and fixed along the way
- **A separation that ended during a take** stopped the fast stems, while the finished set
  waited for the stop. A channel with a cut stem could pause about 30 s later. The result
  now waits too. The new check in `StemDeckAutoStemLoad` fails without the fix.
- **Cancelled or failed separations** left about 30 s of fast stems and nothing after. The
  deck now goes back to the quick split. A cancel inside a take applies at its stop.
- **A second channel had no fast stems** while the first one's song separated (seen on two
  FMAK songs). The one worker now takes turns between channels.
- **No engine on the Mac:** the fast stems stay for the whole song.
- **ONNX memory**, htdemucs session alone, three windows of MUSDB track 1:

| Setting | peak MB | idle MB | after closing MB |
|---|---|---|---|
| default (2 runs) | 4820 / 5044 | 4820 / 5044 | 2770 / 2946 |
| arena shrink after each run | 5052 | 2425 | 2404 |
| arena off | 3805 | 2998 | 2867 |
| pattern off | 2897 | 2897 | 2857 |
| **both off (used)** | **2724** | **1871** | **1038** |

  Output hash identical in all six runs. Time per window 8.4-10.5 s at load 80-150, no
  slowdown seen, not a fair speed test. Opening the session takes about 0.5 s. The 1038 MB
  left is macOS's cache of freed blocks, not a leak: 15 MB with `MallocLargeCache=0`.
- **Local signing** ran before the plug-in helper was copied into the app, so universal
  relinks failed and the local signature was broken. It now runs last (`NativeStems.cmake`).

## Final universal run (about 10:15, all fixes in)
Both halves minos 13.3, signature valid, a second relink works. MUSDB track 1:
arm64 half, load 9-11: Core ML after 2.2 s, forced off -> ONNX after 5.2 s. Intel half under
Rosetta, load 6: ONNX after 8.8 s.

App memory on the ONNX path (whole app, beat model included, which changed the same day),
FMAK 115680 then 123563: one song peak 7124 -> 4626 MB, two songs 7140 -> 4761 MB, held
after closing 2950 -> 355 MB.
