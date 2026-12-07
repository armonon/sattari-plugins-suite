# Windows CI Attempt

Initial attempt checked October 5, 2026, at 23:18 UTC. **Windows qualification is
not approved.** The owner authorized a dedicated source branch and native Windows
CI from the Mac. An account restriction prevented the initial execution.

## Budget Resolved And Windows Started

The owner's billing screenshots showed all 3,000 included Actions minutes used,
$0 current Actions billable spend, and an Actions account budget of $0 with stop
usage enabled. This explains the quota restriction without establishing an unpaid
invoice. The owner subsequently confirmed changing the budget after being advised
to use a $5 Actions budget with stop usage enabled.

At October 6, 2026, 00:00 UTC (October 5 locally), the existing Windows job alone
was submitted for retry via the job-specific API. The new Windows job
`112037797531` started at `00:00:23Z`, completed runner setup, checkout and Python
setup, and began fetching the pinned SDKs. This establishes that the account
restriction was cleared. Native build/contract/plugin validation is still pending;
runner startup is not qualification approval. The macOS result was carried into
the retry without executing steps; no macOS build was requested or started.

## Native Compiler Failure And Repair

The first running Windows job completed at 00:03:53 UTC after successful SDK
setup and production configuration. Its product build failed in the vendored
Rubber Band single compilation unit: `sysutils.cpp` includes `windows.h` before
`StretcherChannelData.cpp` uses `std::max`. The Windows header's `min`/`max` macros
expanded those C++ calls, producing MSVC C2589/C2059 errors throughout the engine.
No contract or pluginval pass is claimed for that failed build.

`cmake/SattariRubberBand.cmake` now defines `NOMINMAX` privately for the Rubber
Band target on Windows. The vendored engine, its capability settings and DSP
remain unchanged; non-Windows compile definitions are unchanged. The workflow
now selects only `windows-2022` for branches prefixed
`codex/release-readiness-windows-`, so source-repair pushes do not start paid Mac
runners. Other release-readiness branches retain both platform jobs.

Both edits are on the isolated branch and in the shared source, without staging
or committing the shared main checkout. Git whitespace/YAML checks and all 32
local Python packaging-tool tests still pass. Actual Windows compilation must
establish the fix, not these local checks.

The repaired source is commit `4e5acbb055d6d82388b134503ae908aaf0c4c6ab`. Its new
Windows-only run is:
https://github.com/armonon/sattari-plugins-suite/actions/runs/37392145459

Original failure evidence is retained in
`build/windows-ci/run-37387650307-attempt2/` and the first run's Windows validation
artifact (`11382040537`, 275,792 bytes). The source-input inventory and failure
report identify the failed candidate; it was not relabeled a passing candidate.

The next Windows-only run confirmed that Rubber Band compiled successfully, then
failed on undeclared `M_PI` in `SattariHpcpChroma.h` and `SattariPsolaShifter.h`.
The Microsoft C runtime requires `_USE_MATH_DEFINES` to expose these existing
constants. `SattariAudioCore` now supplies that definition to its consumers under
MSVC, and the shared plugin target makes it public so linked processor/UI/ARA
contracts receive the same setting. No math expressions, values, parameter
identities or DSP algorithms were changed. Non-MSVC compile settings are
unchanged. The original log explicitly records `sattari_rubberband.lib` built,
so the earlier macro repair is verified independently of this second failure.

The second failure's evidence is retained in
`build/windows-ci/run-37392145459/`. The latest repair is commit
`a340295b75f87a463e37c9571f8d040c2df2862b`, under Windows-only qualification:
https://github.com/armonon/sattari-plugins-suite/actions/runs/37392720666

That run confirmed the math constants compiled, then failed because the file-path
constructor of `Ort::Session` accepts `const wchar_t*` on Windows, not the UTF-8
`const char*` used by the optional neural key-model loader. A shared
`SattariOnnxPath.h` now converts UTF-8 to the native Unicode path representation on
Windows, and preserves UTF-8 bytes on other platforms. All four file-based ONNX
loaders use it; the embedded-memory CREPE loading path is unchanged.

`SattariAudioCoreOnnxPathContract` checks native string type, ASCII/empty paths and
Unicode names including a supplementary-plane character. It is registered with
CTest and the release-contract aggregate, increasing the expected current native
inventory from 143 to 144 without removing any existing test. The pure-std test
compiled and passed locally; the actual Windows test and ONNX-enabled compilation
remain authoritative. Local Key estimator/render smoke passed 2/2 after the
MSVC-only math changes; all 32 Python packaging-tool tests still pass.

Third compiler-failure evidence is retained in
`build/windows-ci/run-37392720666/`. The current repair commit is
`b577118980eca338d408d0465672d92269e27013`, under Windows-only qualification:
https://github.com/armonon/sattari-plugins-suite/actions/runs/37394438788

All four ONNX-enabled model headers also pass Clang C++17 syntax checks against
the pinned Mac SDK for both `arm64-apple-macos13.3` and
`x86_64-apple-macos13.3`, with the required JUCE includes/settings. These checks
protect the Mac API boundary but do not replace a fresh full Mac qualification of
the changed source. The signed RC3 snapshot is preserved, not rewritten.

## Royal Chain Capture And Windows Performance Clock

Run `37394438788` completed with failure at October 5, 2026, 6:02 PM Pacific
(`2026-10-06T01:02:47Z`). The ONNX-enabled products compiled past the repaired
path boundary. Product compilation then failed in Royal Chain's `CymaticPlate`
visual animation: MSVC C3493 rejected a local grid constant used by a lambda with
no captures. The subsequent C2064 call errors were consequences of that failure.
Evidence is retained in `build/windows-ci/run-37394438788/` and artifact
`11383760624` (277,761 bytes). Contracts and pluginval did not run.

The locator now explicitly captures `gridSize = kGrid`, preserving all coordinate
calculations and leaving audio processing unchanged. Both arm64 and x86_64 Mac
C++17 syntax checks pass with `-Wall -Wextra -Werror`. Commit
`6f6f3f6ec0ea93c21b6878c817bc1001b5571f12` initially started Windows-only run
`37398163007`; that run was superseded by the additional repair below, not counted
as a qualification pass.

A scan of the complete test sources found another definite Windows compile
blocker before the expensive contract build: the live-pitch performance contract
unconditionally called POSIX `clock_gettime(CLOCK_THREAD_CPUTIME_ID)`. Windows now
uses `GetThreadTimes` for actual thread CPU accounting. Its accounting can be
coarser than one audio callback, so percentile gates use explicitly labeled,
conservative wall-time upper bounds rather than zero-valued CPU samples or a
cycle-to-time conversion. The same mean/p95/p99 limits (0.25/0.25/0.75 ms) remain;
Windows must meet those limits with the stricter wall-time measurements. API
failure remains a hard test failure. Non-Windows timing and thresholds are
unchanged. This edits test portability, not the DSP engine.

Reference: https://learn.microsoft.com/en-us/windows/win32/api/processthreadsapi/nf-processthreadsapi-getthreadtimes

The live-pitch contract was freshly compiled with Clang and passed locally,
including its original CPU percentile gate. All 32 Python packaging-tool tests
also pass. Native Windows compilation and execution remain authoritative.

Current repair commit: `a44a8f7075de12a10df31aec9080f2b0fb0a8ecf`.
Current Windows-only run:
https://github.com/armonon/sattari-plugins-suite/actions/runs/37398397057

That run completed with failure at October 5, 2026, 7:37 PM Pacific
(`2026-10-06T02:37:01Z`). Twelve current products built their native Windows VST3
wrappers, and the eleven with standalone formats also built those executables.
The log explicitly confirms Royal Chain's VST3 and standalone linked, verifying
the grid-capture repair. Scope then failed with MSVC C3493/C2064: its spectrum
coordinate lambda likewise referenced a local constant without capture.
Contracts and pluginval still did not execute. Evidence is retained in
`build/windows-ci/run-37398397057/`; artifact `11386269936` is 279,804 bytes.

Scope now explicitly captures `bandCount = count`; spectrum calculations and
processor behavior are unchanged. Its editor passes C++17 syntax checks for both
Mac architectures with the real JUCE/generated includes. A scan of remaining
current product/test lambdas found no further definite instance of this failure.
This is not a substitute for native Windows compilation.

## Latest Retry Blocked Before Runner Startup

Scope repair commit: `a00f712b89c7b887bb8bb008c551dd633facdfd9`.
Windows-only run:
https://github.com/armonon/sattari-plugins-suite/actions/runs/37409459211

Job `112094381254` failed with zero steps at October 5, 2026, 8:32 PM Pacific
(`2026-10-06T03:32:33Z`). Its check annotation again reports an account payment
or spending-limit restriction. No runner executed, no artifact was created, and
Scope's repair is not yet Windows-verified. The current billable amount and exact
account restriction are not accessible with the existing token; do not infer an
overdue invoice or an exact exhausted budget from the generic annotation.

A separate main-branch `Sattari Audio CI` run `37398054446`, source
`5cc7c2e121e7c7c11520a494eb9b508660d7ac4f`, was found active. At the check, its
`Build complete non-StemDeck suite` job `112058930735` was still compiling on
`macos-14`, started at `01:14:33Z`. That workflow had 16 jobs. This run and those
main-branch pushes were not initiated by this Windows qualification work. Remote
main has consequently moved from the historical revision recorded below. The
shared local main still has that original HEAD and remains unstaged.

The owner was asked for permission to cancel only that separate ongoing run to
avoid additional usage. No cancellation or budget change was performed without
approval, and no more Windows retries were submitted after the renewed account
restriction. Once the owner resolves it, rerun only job `112094381254` through
the job-specific API; do not restart the unrelated all-Mac workflow.

## Concurrent Website Data Check

Newer local website edits use JSON-quoted `"id"` keys for Auto Pitch, Key, Mix and
Royal Chain. The existing catalog checker incorrectly treated those four entries
as missing. The shared source checker now accepts both existing JavaScript keys
and JSON-quoted keys, with two regression tests. Updated product prose and visuals
were preserved. The local catalog check passes (`catalog=51 hub=50 web=16 ci=12`),
and all 34 local Python tooling tests pass. These two checker/test files were not
added to the frozen Windows branch; that candidate retains its own 32-test tooling
inventory and original website source snapshot.

Windows qualification remains **not approved**. Public releases, signed Mac RC3,
installation paths, and billing settings were not changed by this work.

## Source And Run

- Repository: `armonon/sattari-plugins-suite` (private; Actions enabled).
- Branch: `codex/release-readiness-windows-2026-10-05`.
- Commit: `c134d0d090eabc70db987e0d7dc50197ff0077be`.
- Workflow: `Consolidated Suite Qualification`.
- Run: https://github.com/armonon/sattari-plugins-suite/actions/runs/37387650307
- Windows job: `112024889439` (`windows-2022`, x64).
- macOS job: `112024889340` (`macos-14`, universal).

The isolated managed worktree contains the 135 pending release-source files,
including the 16-product catalog, actual native changes, production ONNX/ARA
configuration, boolean-state regression contracts, and qualification tooling.
Unrelated dirty StemDeck changes and local qualification/listening evidence were
excluded. No private recordings, local build outputs, signing credentials, or
blind-listening keys were added. The shared checkout remains on `main`, its index
was not staged, and remote `main` remains
`204396586ea633fcf4973ff7a807f5e3e79506f8`.

Before pushing, workflow YAML, Git whitespace checks, the 51-product catalog sync,
the 16-product qualification plan, and all 32 Python packaging-tool tests passed.
Use the bundled current Python for local tooling; the system Python 3.9 does not
support the contract runner's union annotations. CI pins Python 3.12.

## Authoritative Failure

Both jobs completed with failure before any steps ran. GitHub's Windows check-run
annotation reports:

> The job was not started because recent account payments have failed or your
> spending limit needs to be increased. Please check the 'Billing & plans' section
> in your settings

There are no Windows build/test logs or candidate artifacts because no runner
started. This is an account restriction, not evidence of a compilation failure or
pass. The repository has zero registered self-hosted runners. The billing usage
API is unavailable with the current token scope; the annotation does not identify
which of the two billing conditions applies. No financial setting was changed.

## Resume From The Mac

The initial restriction was resolved as recorded above. No Windows installation
or virtual machine on this Mac is required for GitHub-hosted CI. The following
full-run command is historical guidance, **not the retry selected**; it also
requests another macOS job and should not be used for Windows-only work:

```sh
/opt/homebrew/bin/gh run rerun 37387650307 \
  --repo armonon/sattari-plugins-suite --failed
```

To rerun only Windows and avoid another macOS job:

```sh
/opt/homebrew/bin/gh api --method POST \
  repos/armonon/sattari-plugins-suite/actions/jobs/112024889439/rerun
```

After the runner starts, inspect native build/contract failures and retain the
Windows candidate and validation artifacts. Approval requires fresh complete
native contracts, strictness-10 validation of all 16 VST3s, the 31 Windows format
payloads, PE x64/runtime checks, and matching source/artifact hashes. Even a green
CI result does not approve Windows signing, clean installation, or DAW acceptance.
No public release, Hub feed update, website deployment, or main-branch merge was
performed.
