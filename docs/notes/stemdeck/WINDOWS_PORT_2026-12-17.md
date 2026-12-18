# StemDeck on Windows: where it stands (2026-12-17)

**Nothing here has been configured, compiled, linked or run on Windows.** There is no
Windows compiler, SDK or runtime on the Mac this was written on. What was checked is under
"Checked on the Mac". Expect the first Windows runs to find compile errors.

Branch `songboard-windows`. Line numbers below are from commit `9e6779b`, before the port.

## The audit

"Fixed" means the Windows code is written, not that it has run.

### Would have stopped the build

| Where | What | Now |
|---|---|---|
| `src/NeuralBeatEngine.cpp:89`, `src/NeuralStemEngine.cpp:180`, core `SattariKeyNet.h:50`, `SattariCrepePitch.h:136`, `SattariStemSeparator.h:82` | ONNX Runtime takes a `wchar_t` path on Windows; these passed UTF-8 `char` | Fixed: `SattariOnnxPath.h` |
| `src/NeuralStemEngine.cpp:8,163-178` | Core ML provider header and call; not in the Windows package | Fixed: Apple only |
| `src/AnalysisCache.cpp:2`, `CMakeLists.txt:282,606` | `sqlite3.h` and a system `sqlite3` library | Fixed: the Windows SDK's `winsqlite3`, checked at configure time |
| `src/EventStream.h:448` | `ssize_t` without the JUCE namespace | Fixed |
| core `SattariHpcpChroma.h:132,155,201`, `SattariPsolaShifter.h:140` | `M_PI` | Fixed: `_USE_MATH_DEFINES` |
| `CMakeLists.txt:33` | Looked only for the macOS ONNX Runtime package | Fixed |
| `CMakeLists.txt:1313-1327` | `TARGET_BUNDLE_CONTENT_DIR` is an error on Windows | Fixed: `Resources` beside the .exe, `Contents/Resources` in the VST3 |
| Source files with non-English characters in their text | MSVC reads files in the machine's code page: warnings, garbled text, sometimes errors | Fixed: `/utf-8` |
| The large editor and processor files | Object file section limit | Fixed: `/bigobj` |
| `tests/stemdeck_rtsafety.cpp:24,242`, `stemdeck_stem_print.cpp:15,860`, `stemdeck_missing_models.cpp:133,137` | `execinfo`, `clock_gettime`, `unistd`, `setenv`, `/private/tmp` | Fixed |

### Would have built and then failed

| Where | What | Now |
|---|---|---|
| Linking ONNX Runtime at all | Windows has its own older `onnxruntime.dll` in System32. A plug-in in a DAW gets that one, and the first call crashes the DAW | Fixed: never linked; `OnnxRuntimeLoader.h` loads our copy by full path and switches AI off if it is missing or too old |
| `app/StemDeckPluginSandbox.cpp` `main()` | JUCE's command line is always empty in a Windows console program with its own `main`, so the sandbox helper would have quit at once, every time. `argv` also loses non-Latin paths | Fixed: the wide command line |
| `src/PluginSandboxClient.cpp:52-69`, `CMakeLists.txt:263` | Helper looked for without `.exe`, and never copied into the app or VST3 | Fixed |
| `src/PluginSandboxClient.cpp` `stop()` | Windows refuses to delete a mapped file, so every stopped sandbox could leave its audio file behind | Fixed: leftovers older than a minute are cleared on the next start |
| `src/HostGraph.cpp:958-961` | Plug-in folders were the Mac's | Fixed |
| `src/ModelLocator.h` | Did not look where a Windows VST3 keeps resources | Fixed |
| `src/StemProvider.cpp:651-690`, `src/NeuralTranscriber.h:38-58` | demucs and basic-pitch: Mac folders, `:` in PATH, `which`, no `.exe`; a folder with a space broke the command | Fixed: `findPythonTool` |
| `src/StemProvider.cpp:27-63` | SHA-256 only on Apple; elsewhere a 64-bit hash | Fixed: Windows CNG |
| `src/DjLibraryImport.h:425-440` | Serato paths on a Windows drive came out without the drive letter | Fixed, not tried on a Serato library from Windows |
| `src/DesignTokens.h:198,206` | "SF Mono" is not on Windows; the fallback is proportional, so changing numbers jitter | Fixed: Consolas, and Segoe UI Black for the big words |
| `src/MainPluginEditor.cpp:129`, `MainPluginEditor_ArrangementInput.cpp:448`, `ModelAvailability.h:25`, `StemProvider.cpp:1497` | Words: ⌘K, Finder, "this Mac" | Fixed |
| `tests/stemdeck_architecture_contract.cpp:509`, `tests/auto_stem_load_contract.h:104` | Fake separator is a `/bin/sh` script | Fixed: on Windows the test program plays the separator |

### The plug-in sandbox had never worked, on the Mac either

The new platform test found this. Third-party plug-ins on a stem run in the
`Songboard Plugin Sandbox` helper. Four faults, each enough to stop it:

1. Its command line was read with `JUCEApplicationBase::getCommandLineParameters()`, which
   is empty in a program with its own `main()` on the Mac as well as on Windows, so the
   helper quit at once. The version from before this branch, built and run here: "Could
   not configure the plugin sandbox helper", every time.
2. Its message loop was `runDispatchLoop()`, which on the Mac is `[NSApp run]`. A
   command-line program has no `NSApp`, so the loop returned at once and the helper quit.
3. Every message both ways was built as `JSON::toString (...).toUTF8()`, a pointer into a
   string that is freed before the message is sent. The helper received one zero byte.
4. When a plug-in would not open, the helper wrote through a null pointer and crashed; and
   a helper that died before answering left the caller waiting for ever.

All four are fixed. With them, the installed Morph EQ VST3 opened in the helper and 199 of
200 test blocks came back processed (generated tone, one run, at load ~10). Users would have seen a third-party plug-in on a stem play dry, with
"Plugin sandbox connection failed". **Once this branch is merged, third-party plug-ins on
stems will actually run, in a separate process.** That is new behaviour on the Mac: it needs
listening and a look at CPU use. Sattari plug-ins do not use the sandbox and are not affected.
Saved sessions do not change.

### Looked at and fine

Objective-C++ (none in the desktop app; `mobile/MobileInsets.mm` is the phone), `dlfcn`,
`fork`/`posix_spawn` (none), file locking (none of our own), shared memory and the helper's
pipe (JUCE's, with Windows code), the process check in `HostGraph.cpp:17-41` (already had
Windows code; moved to `PlatformSupport.cpp` so `windows.h` stays out of the rest), Core ML
(`AppleStemEngine.cpp`, guarded), warning flags (already off for MSVC), paths handed to
SQLite (UTF-8 is right there), file names with a time in them (no colons), string literals
over 16 KB (only `MobileAbletonTemplates.h`, phone only: 92 KB there would not compile).

### Not fixed, to look at on a real Windows machine

- **Files that are still open cannot be replaced, renamed or deleted.** On the Mac they can.
  Places that replace files: `StemProvider.cpp:1104-1127` (a finished stem set over an old
  one whose stems a channel may be playing; it rolls back and reports), `StemPrint.cpp:468`,
  `RetrospectiveRecorder.cpp:206`.
- **Paths over 260 characters** (the stem cache, take folders).
- **Audio:** Windows Audio (WASAPI) and DirectSound only. ASIO is there behind
  `-DSTEMDECK_WINDOWS_ASIO=ON` and off: it means accepting Steinberg's terms or the GPLv3.
- **Real-time thread priority**, the limiter/meter CPU cost, high-DPI screens, fonts and
  layout: not looked at. Check the header and Blocks at 1280x800.
- **`onnxruntime.dll` needs the Visual C++ 2015-2022 redistributable.** Without it the app
  runs with its basic analysis. An installer must bring it.
- AI stems on Windows use the processor only. No DirectML. On the Mac the same path ran at
  about 0.9x the song's length on a quiet machine.

## Checked on the Mac

- Windows halves of `PlatformSupport`, `TestPlatform`, `ModelLocator` and
  `OnnxRuntimeLoader`: type-checked with clang against small hand-written stand-ins for the
  Win32 headers. That finds typing mistakes, not wrong behaviour.
- The load-by-path route for ONNX Runtime was run on the Mac (built with
  `ORT_API_MANUAL_INIT`, not linked to the library): with the library beside the program the
  beat and key models give the same answers as before (generated audio, confidence 0.9965
  and 0.9017); without it the engines report that AI is not there, and nothing crashes.
- 111 source files scanned with clang's GNU and C99 extension warnings: no hits. MSVC
  rejects other things too, so this is weak evidence.
- The fetch script, with a made-up package: no checksum, a malformed one and a wrong one all
  stop it before unpacking; the right one installs; a second run does nothing.
- The workflow file parses, and every test it names exists.
- Mac build after the port (Standalone, VST3, helper, about 20 test programs): builds. Run
  through the shared queue at load 10-30, generated audio: ArchitectureContract,
  AnalysisCacheTest, ReplayHash, SessionClips, RtSafety, LoadLatency, StemPrint, StemFx,
  StemKnobs, TrackDeckBody, NeuralBeatSmoke, NeuralKeySmoke, StemCancelSmoke, AutoStemLoad,
  BlocksArrange, LibraryImport, PluginCheck, MissingModels (all, stems, nothing) and the new
  PlatformSupport all pass. ArchitectureContract and AutoStemLoad also pass with the test
  program standing in for the separator, as it will on Windows
  (`STEMDECK_TEST_EXE_SEPARATOR=1`). The full contract suite was not run.
- Not looked at: renders. On the Mac only the sandbox and the shortcut wording paths changed,
  and the Mac wording is unchanged; Windows fonts and wording need a look there.

## What the owner must do, in order

1. Look at the branch and push `songboard-windows`. The push starts the workflow. It uses
   Windows minutes on GitHub (billed at a higher rate if the repository is private).
2. Send back the `logs` artifact. Expect compile errors at first; fix and push until the
   Standalone, the VST3 and the tests pass.
3. Confirm the ONNX Runtime checksum (steps at the top of
   `scripts/fetch_onnxruntime_windows.cmake`) and set it as the repository variable
   `ORT_WINDOWS_SHA256`. The next run includes AI support.
4. On a real Windows 10 or 11 PC with the Visual C++ redistributable, run the app and the
   VST3 in a DAW. Put the model files in `%APPDATA%\Sattari\StemDeck\StemProvider`
   (`keynet.onnx` in `%APPDATA%\Sattari Audio\models`). Load real songs, split stems, record
   a take, open Arrange, export, and add one plug-in to a stem.
5. Decide on ASIO.
6. Before any release: a code-signing certificate and an installer. Neither exists, and the
   model licences question (`docs/release/MODEL-LICENCES.md`) is the same as on the Mac.

## New pieces

- `src/PlatformSupport.{h,cpp}`: processes, command line, plug-in folders, Python tools,
  SHA-256. The only product file that includes `windows.h`.
- `src/OnnxRuntimeLoader.h`: `onnxRuntimeReady()`. On the Mac it is simply true.
- `cmake/WindowsSupport.cmake`: compiler settings, SQLite, the ONNX Runtime DLL, ASIO.
- `scripts/fetch_onnxruntime_windows.cmake`: gets ONNX Runtime 1.22.0 for Windows and
  refuses to unpack it without a matching SHA-256. **The checksum is not filled in**: nothing
  was downloaded, and no published value could be found to copy.
- `.github/workflows/stemdeck-windows.yml`: builds Standalone and VST3, 25 test programs,
  uploads logs and the unsigned build. AI is on only when `ORT_WINDOWS_SHA256` is set.
- `tests/stemdeck_platform_support.cpp`: the first test to read on a new system.

No file format or saved state changes. On Windows the stem cache is keyed by SHA-256 from
the start, the same as on the Mac.
