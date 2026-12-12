# G Funk 0.1.0 internal prototype

A native MIDI monophonic synthesizer inspired by smooth West Coast/1990s lead and bass textures. Original synthesized audio and six original preset names; no recordings, artist endorsement or exact preset-recreation claims.

Current native build: macOS arm64 AU instrument, VST3 instrument and standalone application. Binaries are staged in build/GFunk_artefacts/Release and are NOT installed or approved for public distribution. No Windows, Intel, Rosetta or DAW compatibility claim is established.

Controls: sine/triangle/saw blend, legato glide, amplitude ADSR, tone lowpass, vibrato rate/depth, output, mute and panic. MIDI: velocity, last-note priority, sustain, +/-2-semitone pitch bend, CC1 vibrato, CC120/123. Output is quiet by default and soft bounded below0.45 peak. No chorus/delay in this prototype. Incoming MIDI is consumed. Native keyboard/on-screen keyboard and MIDI learn are not implemented; a MIDI host/controller is required.

UI uses system STIX Two Math blackletter glyphs for branding; system fonts are referenced at runtime and are not bundled. Controls use readable sans typography. Native editor PNG is an actual JUCE component render, not a photographed desktop or a browser mockup. Desktop capture failed because the Mac is locked. Do not use older draft PNGs with text formatting defects; use evidence/native-final/G-Funk-native-editor.png from the parent task directory.

## Build and offline verification

Requires the existing local pinned JUCE checkout29396c22c93392d6738e021b83196283d6e4d850, CMake, Ninja and Apple command line tools; no dependency installed by this task. Set JUCE_PATH if using another path containing that exact source.

    cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_OSX_ARCHITECTURES=arm64 -DJUCE_PATH=/path/to/JUCE
    cmake --build build --target GFunk_All GFunkContract -j4
    ./build/GFunkContract /absolute/path/to/offline-evidence
    python3 tests/test_updates.py
    clang++ -std=c++17 -Isrc tests/presets.cpp -o /tmp/gfunk-presets
    /tmp/gfunk-presets

Do not launch the standalone in the user's audio setup without separate playback authorization. GFunkContract renders synthetic MIDI offline without opening an audio device. Its optional --window mode creates a silent editor preview; close its window to exit. Desktop access must be available. No DAW project was opened or changed.

## Installation status

No installation performed. For future qualified builds, AU normally belongs in ~/Library/Audio/Plug-Ins/Components and VST3 in ~/Library/Audio/Plug-Ins/VST3. Do not copy this candidate into those folders or remove quarantine as part of this prototype handoff. A clean-machine install/removal and named-host save/reopen test remain pending. No installer is provided.

## Updates

The editor explicitly marks updates PLANNED. update_manifest.py is an offline policy prototype: strict size/schema/target/version/HTTPS-origin checks, duplicate-key rejection and a fail-closed injected signature-verifier boundary. Tests use an intentionally fake verifier and example.invalid URLs. No real release public key, signature verifier, network check, download, checksum-of-downloaded-file validation or installation is wired into the instrument. Production assets and end-to-end testing are required. There is no silent replacement, script execution or persistent agent.

## Evidence and limitations

38 grouped native contract cases passed with assertions enabled: sample-rate/block sweeps, quiet silence and note release, six sounding presets, bounded finite output, sustain, all-notes-off/all-sound-off, bypass silence, MIDI expression events, state recall, invalid-state rejection, randomized MIDI and no observed ordinary new/new[] allocations in processBlock. These checks do not prove every MIDI semantic, pitch accuracy, audio quality, lock freedom, aligned allocation absence or complete host acceptance. Five update-policy unit cases cover multiple rejection fixtures. Original preset range test failed once and is preserved in parent evidence; supervisor corrected Sunset Glide release1000ms to500ms and reran successfully.

State XML round-trip failed in initial processor testing; supervisor replaced it with typed ValueTree binary serialization and duplicate/unknown/nonfinite parameter validation. Current native contract passed. Initial build errors and test failures remain in parent evidence logs.

pluginval aborted during macOS application registration before producing a validation report. --help also aborted; crash reports identify _RegisterApplication. No pluginval or auval pass is claimed. AU/VST3 arm64 binary architecture was inspected. Both final bundles pass ad-hoc signature integrity checks; ad-hoc signing does not establish developer identity, notarization, public trust or clean-machine acceptance.

## Source and license boundaries

Reuses user-owned Sattari VoxSynthEngine and NoteEngine, and adapts the suite's JUCE/CMake native-wrapper approach. Supervisor changed triangle reset to clear both triangle integrators. The suite source license is supplied as SATTARI-LICENSE (GPLv3). However its LICENSING.md claims JUCE is GPLv3 while the pinned JUCE LICENSE.md says AGPLv3 or commercial. No commercial entitlement was accessed or assumed. Reconcile these terms with the owner before distributing combined binaries. This is an internal source/prototype handoff, not a public installer or license clearance. JUCE is referenced externally and is not included in this ZIP, so this package is not a complete corresponding-source offer for public binary distribution.

Authorship: local Aider/Ollama drafted six bounded preset rows in one39.111s request. Supervisor reviewed/tested/corrected one out-of-range value and authored integration, MIDI/envelope/state/safety logic, UI, tests and update policy. No cloud coding subagents, paid fallback, model/dependency installs or live publication occurred.
