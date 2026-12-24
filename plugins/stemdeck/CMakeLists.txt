cmake_minimum_required(VERSION 3.22)

# ONNX is an explicit shipping choice.  In particular, merely having Homebrew's
# onnxruntime installed must not silently make a supposedly portable StemDeck
# depend on /opt/homebrew (or inherit that dylib's deployment floor).
include(${CMAKE_CURRENT_LIST_DIR}/../../cmake/SattariOnnx.cmake)

# ── Native Core ML stems (SCNet) ──────────────────────────────────────────────
# ON by default in a neural (ONNX) macOS build, whose floor is already 13.3. It does
# NOT raise that floor: the engine is used at run time on macOS 14+ Apple Silicon
# (stemdeck::nativeStemsSupportedHere) and StemProvider uses ONNX everywhere else.
# A build without ONNX keeps its 10.13 floor, so it stays OFF there.
# Needs Xcode and the model package; NativeStems.cmake says so when one is missing.
set(_sd_native_default OFF)
if(APPLE AND SATTARI_USE_ONNX)
    set(_sd_native_default ON)
endif()
option(STEMDECK_NATIVE_COREML "Use native progressive Core ML stems on Apple platforms" ${_sd_native_default})
if(STEMDECK_NATIVE_COREML AND APPLE AND NOT SATTARI_USE_ONNX AND NOT CMAKE_OSX_DEPLOYMENT_TARGET)
    set(CMAKE_OSX_DEPLOYMENT_TARGET "13.3" CACHE STRING "Minimum macOS version" FORCE)
endif()

# ── Vendored ONNX Runtime ─────────────────────────────────────────────────────
# Prefer the vendored universal2 release over whatever Homebrew has. Homebrew's
# build is arm64-only AND carries a macOS 26.0 deployment floor, so it can neither
# produce a universal binary nor be shipped — which is why SATTARI_USE_ONNX was
# OFF and the entire neural stack was compiled out of the product.
#
# scripts/fetch_onnxruntime.sh downloads the official universal2 build into
# third_party/ (gitignored — a 68 MB dylib does not belong in git).
#
# On Windows it is the official CPU package, third_party/onnxruntime-win-x64-<version>
# (include/, lib/onnxruntime.lib, lib/onnxruntime.dll), fetched by
#     cmake -P scripts/fetch_onnxruntime_windows.cmake
if(NOT ONNXRUNTIME_ROOT AND NOT DEFINED ENV{ONNXRUNTIME_ROOT})
    if(WIN32 AND (CMAKE_GENERATOR_PLATFORM MATCHES "ARM64" OR CMAKE_VS_PLATFORM_NAME MATCHES "ARM64"))
        set(_sd_ort_package "onnxruntime-win-arm64-*")
    elseif(WIN32)
        set(_sd_ort_package "onnxruntime-win-x64-*")
    else()
        set(_sd_ort_package "onnxruntime-osx-universal2-*")
    endif()
    file(GLOB _sd_vendored_ort LIST_DIRECTORIES true
         "${CMAKE_CURRENT_LIST_DIR}/../../third_party/${_sd_ort_package}")
    if(_sd_vendored_ort)
        list(SORT _sd_vendored_ort)
        list(GET _sd_vendored_ort -1 ONNXRUNTIME_ROOT)   # highest version present
        message(STATUS "StemDeck: using vendored ONNX Runtime at ${ONNXRUNTIME_ROOT}")
    endif()
endif()

# StemDeck links ONNX Runtime for on-device neural separation. If the available
# runtime is NOT universal, fall back to host-arch-only for THIS plugin — the
# rest of the suite still ships universal, and an explicit
# -DCMAKE_OSX_ARCHITECTURES=... always wins.
# Must run before SattariDeploymentTarget.cmake (which sets the universal pair)
# and before project() so the compiler checks use the right arch.
if(APPLE AND SATTARI_USE_ONNX AND NOT CMAKE_OSX_ARCHITECTURES)
    execute_process(COMMAND uname -m
                    OUTPUT_VARIABLE _sd_host_arch OUTPUT_STRIP_TRAILING_WHITESPACE)
    foreach(_sd_ort "${ONNXRUNTIME_ROOT}/lib/libonnxruntime.dylib"
                    "$ENV{ONNXRUNTIME_ROOT}/lib/libonnxruntime.dylib"
                    "/opt/homebrew/lib/libonnxruntime.dylib"
                    "/usr/local/lib/libonnxruntime.dylib")
        if(EXISTS "${_sd_ort}" AND NOT _sd_ort_archs)
            execute_process(COMMAND lipo -archs "${_sd_ort}"
                            OUTPUT_VARIABLE _sd_ort_archs OUTPUT_STRIP_TRAILING_WHITESPACE
                            ERROR_QUIET)
            set(_sd_ort_lib "${_sd_ort}")
        endif()
    endforeach()
    if(_sd_ort_archs AND NOT (_sd_ort_archs MATCHES "x86_64" AND _sd_ort_archs MATCHES "arm64"))
        set(CMAKE_OSX_ARCHITECTURES "${_sd_host_arch}" CACHE STRING
            "macOS build architectures" FORCE)
        message(STATUS "StemDeck: ONNX Runtime is '${_sd_ort_archs}'-only -> building "
                       "${_sd_host_arch} only (a universal build could not link).")
    endif()

    # ── Deployment floor follows the dependency ──────────────────────────────
    # The suite floors at 10.13, but no shippable onnxruntime targets anything
    # that old — arm64 macOS itself starts at 11.0. Rather than force the whole
    # suite up, or keep neural features switched off, StemDeck adopts the
    # runtime's own floor ONLY in an ONNX-enabled build. A StemDeck built without
    # ONNX keeps the 10.13 floor.
    #
    # This IS a product decision: an ONNX-enabled StemDeck will not run below the
    # reported floor. It is stated loudly at configure time rather than being
    # discovered by a user whose plugin fails to load.
    if(_sd_ort_lib AND NOT CMAKE_OSX_DEPLOYMENT_TARGET)
        execute_process(COMMAND otool -l "${_sd_ort_lib}"
                        OUTPUT_VARIABLE _sd_ort_otool ERROR_QUIET)
        string(REGEX MATCH "minos[ \t]+([0-9]+(\\.[0-9]+)*)" _sd_m "${_sd_ort_otool}")
        if(_sd_m)
            set(CMAKE_OSX_DEPLOYMENT_TARGET "${CMAKE_MATCH_1}" CACHE STRING
                "Minimum macOS version" FORCE)
            message(STATUS
                "StemDeck: SATTARI_USE_ONNX=ON -> deployment floor raised to "
                "${CMAKE_MATCH_1} to match the ONNX Runtime. A neural-enabled build "
                "will NOT load below macOS ${CMAKE_MATCH_1}. Build with "
                "-DSATTARI_USE_ONNX=OFF to keep the 10.13 floor.")
        endif()
    endif()
endif()

include(${CMAKE_CURRENT_LIST_DIR}/../../cmake/SattariDeploymentTarget.cmake)
project(SATTARI_STEMDECK_PLUGIN VERSION 0.5.0)
include(CTest)

# Shared core headers (HpcpChromagram + key profiles). TrackAnalysis.cpp uses them
# for key detection, and the EXCLUDE_FROM_ALL test targets compile that file
# standalone, so put them on the include path for every target in this directory.
include_directories(${CMAKE_CURRENT_LIST_DIR}/../../core/include)

# StemDeck uses C++20 for bit_cast and the lock-free graph/scheduler utilities.
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Windows build settings, for every target here. Nothing in this file has been built on
# Windows yet: docs/notes/stemdeck/WINDOWS_PORT_2026-12-17.md.
include(${CMAKE_CURRENT_LIST_DIR}/cmake/WindowsSupport.cmake)

# Product binaries retain JUCE's release LTO. The contract executables do not:
# each one already links a large JUCE surface, and optimizing that same framework
# dozens of times made the 37-contract gate take far longer than the product build.
# Enable explicitly when profiling a contract executable itself.
option(STEMDECK_TEST_LTO "Enable link-time optimisation for contract executables" OFF)
set(STEMDECK_TEST_LTO_FLAGS)
if(STEMDECK_TEST_LTO)
    list(APPEND STEMDECK_TEST_LTO_FLAGS juce::juce_recommended_lto_flags)
endif()

# Validation builds must not overwrite the user's installed AU/VST3. Installation
# is an explicit packaging step; developers can opt back into JUCE's copy action.
option(SATTARI_COPY_PLUGIN_AFTER_BUILD "Install plugin bundles into this user's hosts after building" OFF)
include(${CMAKE_CURRENT_LIST_DIR}/../../cmake/SattariPlugin.cmake)
include(${CMAKE_CURRENT_LIST_DIR}/../../cmake/SattariRubberBand.cmake)

# Keep whole-program LTO for tagged shipping builds, but allow the every-change
# release gate to validate the exact O3 product without re-optimising the same
# large SharedCode archive independently for AU, VST3, and Standalone.
option(STEMDECK_PRODUCT_LTO "Enable whole-program LTO for StemDeck products" ON)

sattari_add_plugin(
    TARGET SattariStemDeck
    SLUG stemdeck
    PRODUCT_NAME "Sattari Songboard"
    PLUGIN_CODE Sd01
    ICON_BIG "${CMAKE_CURRENT_LIST_DIR}/assets/StemDeckIcon.png"
    ICON_SMALL "${CMAKE_CURRENT_LIST_DIR}/assets/StemDeckIcon.png"
    FORMATS AU VST3 Standalone
    IS_SYNTH
    NEEDS_MIDI_INPUT
    EDITOR_WANTS_KEYBOARD_FOCUS
    SOURCES
        src/AbletonSet.cpp
        src/AnalysisCache.cpp
        src/ArrangementBuilder.cpp
        src/ArrangementExportJobs.cpp
        src/ShareAudio.cpp
        src/ArrangementView.cpp
        src/BeatSyncEngine.cpp
        src/ChunkedAudioFile.cpp
        src/DeckPlayer.cpp
        src/DeckStrip.cpp
        src/EQProcessor.cpp
        src/FilterProcessor.cpp
        src/HostGraph.cpp
        src/MainPluginEditor.cpp
        src/MainPluginEditor_Arrangement.cpp
        src/MainPluginEditor_ArrangementInput.cpp
        src/MainPluginEditor_ArrangementState.cpp
        src/MainPluginEditor_ArrangementEditing.cpp
        src/MainPluginEditor_ArrangementPaint.cpp
        src/MainPluginEditor_DragDrop.cpp
        src/MainPluginEditor_Surfaces.cpp
        src/MainPluginEditor_Session.cpp
        src/MainPluginEditor_Blocks.cpp
        src/MainPluginEditor_BlocksArrange.cpp
        src/MainPluginEditor_MasterPages.cpp
        src/MainPluginEditor_TrackTools.cpp
        src/MainPluginEditor_SourcePage.cpp
        src/MainPluginEditor_ArrangementStems.cpp
        src/MainPluginEditor_Workflows.cpp
        src/MainPluginEditor_Redrive.cpp
        src/MainPluginEditor_RowPitch.cpp
        src/MainPluginEditor_Export.cpp
        src/MainPluginEditor_Undo.cpp
        src/MainPluginEditor_Channels.cpp
        src/MainPluginEditor_Recording.cpp
        src/MainPluginEditor_Project.cpp
        src/MainPluginEditor_Plugins.cpp
        src/MainPluginEditor_Browser.cpp
        src/MainPluginEditor_Commands.cpp
        src/MainPluginEditor_Paint.cpp
        src/MainPluginEditor_Decks.cpp
        src/MainPluginEditor_Layout.cpp
        src/MainPluginEditor_Timer.cpp
        src/MainPluginEditor_DeckTools.cpp
        src/MainPluginEditor_Midi.cpp
        src/MainPluginProcessor.cpp
        src/MainPluginProcessor_Session.cpp
        src/MainPluginProcessor_Events.cpp
        src/MainPluginProcessor_Loading.cpp
        src/MainPluginProcessor_Transport.cpp
        src/MainPluginProcessor_Recording.cpp
        src/MainPluginProcessor_Rolling.cpp
        src/MainPluginProcessor_Analysis.cpp
        src/MainPluginProcessor_GridState.cpp
        src/MainPluginProcessor_State.cpp
        src/MasterRecorder.cpp
        src/MixerSection.cpp
        src/MusicLibraryView.cpp
        src/MusicLibraryView_Data.cpp
        src/LibraryStore.cpp
        src/PerformanceRecorder.cpp
        src/PlatformSupport.cpp
        src/PluginSandboxClient.cpp
        src/RetrospectiveRecorder.cpp
        src/PadBank.cpp
        src/RoadmapAdapters.h
        src/SamplePad.cpp
        src/SessionModel.cpp
        src/SessionCapture.cpp
        src/RealTimeStemSeparator.cpp
        src/StemPrint.cpp
        src/NeuralBeatEngine.cpp
        src/NeuralStemEngine.cpp
        src/AppleStemEngine.cpp
        src/StemProvider.cpp
        src/TimePitchEngine.cpp
        src/TrackAnalysis.cpp
        src/TransportSync.cpp
        src/TempoLink.cpp
        src/MainPluginProcessor_TempoLink.cpp
        src/WarpEngine.cpp
        src/WaveformDisplay.cpp)

# ── Tempo link (Ableton Link, GPL-2.0-or-later) ───────────────────────────────
# scripts/fetch_ableton_link.sh puts it in third_party/link (gitignored, headers only).
# Only TempoLink.cpp sees it. Without it the app builds and the switch says why it is off.
set(_sd_link "${CMAKE_CURRENT_LIST_DIR}/../../third_party/link")
if(EXISTS "${_sd_link}/include/ableton/Link.hpp" AND EXISTS "${_sd_link}/modules/asio-standalone/asio/include/asio.hpp")
    option(STEMDECK_TEMPO_LINK "Share tempo and beat with other apps through Ableton Link" ON)
else()
    set(STEMDECK_TEMPO_LINK OFF)
    message(STATUS "StemDeck: tempo link left out (run scripts/fetch_ableton_link.sh)")
endif()
if(STEMDECK_TEMPO_LINK)
    # Link's file sets CMAKE_CXX_STANDARD to 17 for everything after it. Keep ours.
    set(_sd_cxx_standard "${CMAKE_CXX_STANDARD}")
    include("${_sd_link}/AbletonLinkConfig.cmake")
    set(CMAKE_CXX_STANDARD "${_sd_cxx_standard}")
    target_link_libraries(SattariStemDeck PRIVATE Ableton::Link)
    target_compile_definitions(SattariStemDeck PRIVATE STEMDECK_HAS_LINK=1)
endif()

if(STEMDECK_NATIVE_COREML)
    include(${CMAKE_CURRENT_LIST_DIR}/native/NativeStems.cmake)
    stemdeck_enable_native_stems(SattariStemDeck SattariStemDeck_Standalone SattariStemDeck_AU SattariStemDeck_VST3)
else()
    target_compile_definitions(SattariStemDeck PUBLIC SATTARI_STEMDECK_HAS_COREML=0)
endif()

if(NOT STEMDECK_PRODUCT_LTO)
    foreach(_sd_link_property LINK_LIBRARIES INTERFACE_LINK_LIBRARIES)
        get_target_property(_sd_links SattariStemDeck ${_sd_link_property})
        if(_sd_links)
            list(REMOVE_ITEM _sd_links juce::juce_recommended_lto_flags)
            set_property(TARGET SattariStemDeck PROPERTY ${_sd_link_property} "${_sd_links}")
        endif()
    endforeach()
endif()

# StemDeck additionally hosts plugins, so it needs the JUCE plugin-host flags
# on top of the shared packaging defaults.
target_compile_definitions(SattariStemDeck
    PUBLIC
        JUCE_PLUGINHOST_AU=1
        JUCE_PLUGINHOST_VST3=1
        JUCE_PLUGINHOST_LV2=0
        JUCE_PLUGINHOST_VST=0
        # Headless reliability contracts pump the message loop while async loads
        # complete. This used to arrive accidentally through Tracktion.
        JUCE_MODAL_LOOPS_PERMITTED=1)

# Untrusted plug-ins never load into StemDeck's process. This companion executable
# owns scanning, construction, and audio processing, communicating through a bounded
# memory-mapped ring. A plugin crash therefore drops only the helper and the parent
# immediately continues with its dry block.
juce_add_console_app(StemDeckPluginSandbox
    PRODUCT_NAME "Songboard Plugin Sandbox")
juce_generate_juce_header(StemDeckPluginSandbox)
target_sources(StemDeckPluginSandbox PRIVATE
    app/StemDeckPluginSandbox.cpp
    src/PlatformSupport.cpp)
target_include_directories(StemDeckPluginSandbox PRIVATE
    src)
target_compile_definitions(StemDeckPluginSandbox PRIVATE
    JUCE_MODAL_LOOPS_PERMITTED=1
    JUCE_WEB_BROWSER=0
    JUCE_USE_CURL=0
    JUCE_PLUGINHOST_AU=1
    JUCE_PLUGINHOST_VST3=1
    JUCE_PLUGINHOST_LV2=0
    JUCE_PLUGINHOST_VST=0
    JUCE_VST3_CAN_REPLACE_VST2=0)
target_link_libraries(StemDeckPluginSandbox PRIVATE
    juce::juce_audio_utils
    juce::juce_recommended_config_flags
    juce::juce_recommended_warning_flags)
foreach(format Standalone AU VST3)
  if(TARGET SattariStemDeck_${format})
    add_dependencies(SattariStemDeck_${format} StemDeckPluginSandbox)
    if(APPLE)
        add_custom_command(TARGET SattariStemDeck_${format} POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    $<TARGET_FILE:StemDeckPluginSandbox>
                    $<TARGET_BUNDLE_DIR:SattariStemDeck_${format}>/Contents/MacOS/StemDeckPluginSandbox
            VERBATIM)
    elseif(WIN32)
        # Beside the .exe, or beside the DLL in the VST3's Contents/x86_64-win.
        add_custom_command(TARGET SattariStemDeck_${format} POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    $<TARGET_FILE:StemDeckPluginSandbox>
                    $<TARGET_FILE_DIR:SattariStemDeck_${format}>/StemDeckPluginSandbox.exe
            VERBATIM)
    endif()
  endif()
endforeach()

sattari_enable_rubberband(SattariStemDeck SATTARI_STEMDECK_HAS_RUBBERBAND)
# Arrangement playback, MIDI and clip editing now use StemDeck's internal
# deterministic scheduler. The previous Tracktion Edit was never populated and
# contributed exactly zero samples, yet pulled a large engine into every product
# binary and made multi-instance lifecycle fragile.

# Persistent analysis cache (AnalysisCache.cpp). SQLite ships with the OS on
# macOS; on other platforms find or vendor it.
if(NOT STEMDECK_USE_WINSQLITE)
    find_library(SQLITE3_LIB sqlite3)
endif()
if(STEMDECK_USE_WINSQLITE)
    target_link_libraries(SattariStemDeck PRIVATE winsqlite3)
elseif(SQLITE3_LIB)
    target_link_libraries(SattariStemDeck PRIVATE ${SQLITE3_LIB})
else()
    target_link_libraries(SattariStemDeck PRIVATE sqlite3)
endif()

# Kept as a compatibility shim for the contract declarations below. StemDeck's
# generated JuceHeader and sources no longer expose Tracktion types, so these tests
# deliberately require no Tracktion modules either.
function(stemdeck_link_tracktion TARGET)
    set_property(TARGET ${TARGET} PROPERTY CXX_STANDARD 20)
    set_property(TARGET ${TARGET} PROPERTY CXX_STANDARD_REQUIRED ON)
    # JuceHeader.h includes juce_audio_plugin_client directly. Tracktion used to
    # expose JUCE's module root transitively; keep the contracts self-contained
    # now that the unused engine is gone.
    target_include_directories(${TARGET} PRIVATE
        ${CMAKE_CURRENT_LIST_DIR}/../../third_party/JUCE/modules)
    # JuceHeader.h also exposes GUI colours/initialisation used by a few compact
    # smoke tests. Link the smallest existing umbrella target that supplies those
    # symbols; CMake de-duplicates it for contracts already using audio_utils.
    target_link_libraries(${TARGET} PRIVATE juce::juce_audio_utils juce::juce_dsp)
endfunction()

# ── Optional: on-device neural stem separation via ONNX Runtime ───────────────
# Off by default. Enabling it routes through the suite-wide helper, which checks
# the dylib's real LC_BUILD_VERSION floor and refuses a lying shipping binary.
# ── Correctness warnings, enforced ────────────────────────────────────────────
# StemDeck previously compiled with no warning flags at all, so an entire class
# of compiler-provable defects (uninitialised reads, missing returns, switch
# fallthrough, out-of-bounds indexing) could never surface. A full scan of all
# 111 StemDeck translation units showed every warning below at ZERO occurrences,
# so promoting them to errors is a pure ratchet: it cannot break today's build,
# and it stops this class of bug from ever landing.
#
# Deliberately NOT enforced: -Wall/-Wextra as a whole. Those currently produce
# ~60 hits that are style, not defects (shadowing, sign conversion, JUCE
# deprecations), and turning them on wholesale would bury real findings in noise.
# Fix those separately if desired, then extend this list.
#
# PRIVATE so third-party/JUCE headers are unaffected.
set(STEMDECK_CORRECTNESS_WARNINGS
    -Werror=return-type            # falling off a non-void function is UB
    -Werror=uninitialized
    -Werror=conditional-uninitialized
    -Werror=sometimes-uninitialized
    -Werror=implicit-fallthrough    # a missing break in a switch
    -Werror=unreachable-code
    -Werror=self-assign
    -Werror=self-move
    -Werror=array-bounds
    -Werror=shift-overflow
    -Werror=tautological-compare    # a condition that is always true/false
    -Werror=unused-result           # discarding a [[nodiscard]] return
    -Werror=dangling-gsl            # reference outliving its temporary
    -Werror=delete-non-virtual-dtor)
if(NOT MSVC)
    target_compile_options(SattariStemDeck PRIVATE ${STEMDECK_CORRECTNESS_WARNINGS})
endif()

sattari_enable_onnx(SattariStemDeck SATTARI_STEMDECK_HAS_ONNX)
if(SATTARI_USE_ONNX AND ONNXRUNTIME_INCLUDE_DIR AND ONNXRUNTIME_LIB)
    set(STEMDECK_ONNX_ENABLED ON)
    # SATTARI_HAS_ONNX is the guard used by shared neural-key headers.
    target_compile_definitions(SattariStemDeck PRIVATE SATTARI_HAS_ONNX=1)
    stemdeck_ship_onnxruntime_dll()   # Windows only
    message(STATUS "StemDeck: on-device neural separation ENABLED (${ONNXRUNTIME_LIB})")
else()
    set(STEMDECK_ONNX_ENABLED OFF)
    target_compile_definitions(SattariStemDeck PRIVATE SATTARI_HAS_ONNX=0)
    message(STATUS "StemDeck: neural runtime disabled — using Demucs CLI + RTSS/DSP fallbacks")
endif()

# Test executables link SharedCode but compile their own translation unit with
# the same feature guards. Keep that wiring in one place so a target cannot
# accidentally re-enable a Homebrew runtime just because it was discovered.
function(stemdeck_enable_onnx TARGET)
    if(STEMDECK_ONNX_ENABLED)
        target_include_directories(${TARGET} SYSTEM PRIVATE ${ONNXRUNTIME_INCLUDE_DIR})
        target_link_libraries(${TARGET} PRIVATE ${ONNXRUNTIME_LIB})
        target_compile_definitions(${TARGET} PRIVATE
            SATTARI_STEMDECK_HAS_ONNX=1 SATTARI_HAS_ONNX=1)
    else()
        target_compile_definitions(${TARGET} PRIVATE
            SATTARI_STEMDECK_HAS_ONNX=0 SATTARI_HAS_ONNX=0)
    endif()
endfunction()

add_executable(StemDeckGranularRenderContract
    EXCLUDE_FROM_ALL
        tests/stemdeck_granular_render_contract.cpp
        src/RealTimeStemSeparator.cpp
        src/BeatSyncEngine.cpp
        src/ChunkedAudioFile.cpp
        src/DeckPlayer.cpp
        src/EQProcessor.cpp
        src/FilterProcessor.cpp
        src/TimePitchEngine.cpp
        src/TrackAnalysis.cpp)

add_dependencies(StemDeckGranularRenderContract SattariStemDeck)
stemdeck_link_tracktion(StemDeckGranularRenderContract)

target_include_directories(StemDeckGranularRenderContract
    PRIVATE
        src
        ${CMAKE_CURRENT_BINARY_DIR}/SattariStemDeck_artefacts/JuceLibraryCode)

target_compile_definitions(StemDeckGranularRenderContract
    PUBLIC
        JUCE_WEB_BROWSER=0
        JUCE_USE_CURL=0
        JUCE_PLUGINHOST_AU=1
        JUCE_PLUGINHOST_VST3=1
        JUCE_PLUGINHOST_LV2=0
        JUCE_PLUGINHOST_VST=0
        JUCE_VST3_CAN_REPLACE_VST2=0)

target_link_libraries(StemDeckGranularRenderContract
    PRIVATE
        juce::juce_audio_utils
    PUBLIC
        juce::juce_recommended_config_flags
        ${STEMDECK_TEST_LTO_FLAGS}
        juce::juce_recommended_warning_flags)

# A stem rendered alone (print, row-pitch re-drive) plays at its own pitch through
# Rubber Band (DeckPlayer::setStemAloneRender). Generated tones.
add_executable(StemDeckStemPitch
    EXCLUDE_FROM_ALL
        tests/stemdeck_stem_pitch_contract.cpp
        src/RealTimeStemSeparator.cpp
        src/BeatSyncEngine.cpp
        src/ChunkedAudioFile.cpp
        src/DeckPlayer.cpp
        src/EQProcessor.cpp
        src/FilterProcessor.cpp
        src/TimePitchEngine.cpp
        src/TrackAnalysis.cpp)
add_dependencies(StemDeckStemPitch SattariStemDeck)
stemdeck_link_tracktion(StemDeckStemPitch)
target_include_directories(StemDeckStemPitch PRIVATE src ${CMAKE_CURRENT_BINARY_DIR}/SattariStemDeck_artefacts/JuceLibraryCode)
target_compile_definitions(StemDeckStemPitch PUBLIC JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_PLUGINHOST_AU=1 JUCE_PLUGINHOST_VST3=1
    JUCE_PLUGINHOST_LV2=0 JUCE_PLUGINHOST_VST=0 JUCE_VST3_CAN_REPLACE_VST2=0)
target_link_libraries(StemDeckStemPitch PRIVATE juce::juce_audio_utils juce::juce_dsp
    PUBLIC juce::juce_recommended_config_flags ${STEMDECK_TEST_LTO_FLAGS} juce::juce_recommended_warning_flags)
sattari_enable_rubberband(StemDeckStemPitch SATTARI_STEMDECK_HAS_RUBBERBAND)

add_executable(StemDeckTimePitchBenchmark
    EXCLUDE_FROM_ALL
        tests/stemdeck_timepitch_benchmark.cpp
        src/ChunkedAudioFile.cpp
        src/DeckPlayer.cpp
        src/EQProcessor.cpp
        src/FilterProcessor.cpp
        src/TimePitchEngine.cpp
        src/TrackAnalysis.cpp)

add_dependencies(StemDeckTimePitchBenchmark SattariStemDeck)
stemdeck_link_tracktion(StemDeckTimePitchBenchmark)

target_include_directories(StemDeckTimePitchBenchmark
    PRIVATE
        src
        ${CMAKE_CURRENT_BINARY_DIR}/SattariStemDeck_artefacts/JuceLibraryCode)

target_compile_definitions(StemDeckTimePitchBenchmark
    PUBLIC
        JUCE_WEB_BROWSER=0
        JUCE_USE_CURL=0
        JUCE_PLUGINHOST_AU=1
        JUCE_PLUGINHOST_VST3=1
        JUCE_PLUGINHOST_LV2=0
        JUCE_PLUGINHOST_VST=0
        JUCE_VST3_CAN_REPLACE_VST2=0)

target_link_libraries(StemDeckTimePitchBenchmark
    PRIVATE
        juce::juce_audio_utils
    PUBLIC
        juce::juce_recommended_config_flags
        ${STEMDECK_TEST_LTO_FLAGS}
        juce::juce_recommended_warning_flags)

sattari_enable_rubberband(StemDeckTimePitchBenchmark SATTARI_STEMDECK_HAS_RUBBERBAND)

add_executable(StemDeckArchitectureContract
    EXCLUDE_FROM_ALL
        tests/stemdeck_architecture_contract.cpp
        src/ArrangementBuilder.cpp
        src/BeatSyncEngine.cpp
        src/ChunkedAudioFile.cpp
        src/DeckPlayer.cpp
        src/EQProcessor.cpp
        src/FilterProcessor.cpp
        src/HostGraph.cpp
        src/PlatformSupport.cpp
        src/PluginSandboxClient.cpp
        src/PerformanceRecorder.cpp
        src/RealTimeStemSeparator.cpp
        src/StemPrint.cpp
        src/NeuralBeatEngine.cpp
        src/NeuralStemEngine.cpp
        src/AppleStemEngine.cpp
        src/StemProvider.cpp
        src/TimePitchEngine.cpp
        src/TrackAnalysis.cpp
        src/WarpEngine.cpp)

add_dependencies(StemDeckArchitectureContract SattariStemDeck)
stemdeck_link_tracktion(StemDeckArchitectureContract)

target_include_directories(StemDeckArchitectureContract
    PRIVATE
        src
        ${CMAKE_CURRENT_BINARY_DIR}/SattariStemDeck_artefacts/JuceLibraryCode)

target_compile_definitions(StemDeckArchitectureContract
    PUBLIC
        JUCE_WEB_BROWSER=0
        JUCE_USE_CURL=0
        JUCE_PLUGINHOST_AU=1
        JUCE_PLUGINHOST_VST3=1
        JUCE_PLUGINHOST_LV2=0
        JUCE_PLUGINHOST_VST=0
        JUCE_VST3_CAN_REPLACE_VST2=0
        JUCE_MODAL_LOOPS_PERMITTED=1)

target_link_libraries(StemDeckArchitectureContract
    PRIVATE
        juce::juce_audio_utils
    PUBLIC
        juce::juce_recommended_config_flags
        ${STEMDECK_TEST_LTO_FLAGS}
        juce::juce_recommended_warning_flags)

sattari_enable_rubberband(StemDeckArchitectureContract SATTARI_STEMDECK_HAS_RUBBERBAND)

add_executable(StemDeckBeatDetectTest
    EXCLUDE_FROM_ALL
        tests/stemdeck_beat_detect.cpp
        src/TrackAnalysis.cpp)
add_dependencies(StemDeckBeatDetectTest SattariStemDeck)
target_include_directories(StemDeckBeatDetectTest PRIVATE
    src ${CMAKE_CURRENT_BINARY_DIR}/SattariStemDeck_artefacts/JuceLibraryCode)
target_compile_definitions(StemDeckBeatDetectTest PUBLIC
    JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_PLUGINHOST_AU=1 JUCE_PLUGINHOST_VST3=1
    JUCE_PLUGINHOST_LV2=0 JUCE_PLUGINHOST_VST=0 JUCE_VST3_CAN_REPLACE_VST2=0)
target_link_libraries(StemDeckBeatDetectTest
    PRIVATE juce::juce_audio_utils
    PUBLIC  juce::juce_recommended_config_flags ${STEMDECK_TEST_LTO_FLAGS}
            juce::juce_recommended_warning_flags)
stemdeck_link_tracktion(StemDeckBeatDetectTest)

# Pure decoder contract: no JUCE or ONNX dependency, so the difficult continuity
# cases remain cheap to run in every build configuration.
add_executable(StemDeckBeatGridDecoderTest
    EXCLUDE_FROM_ALL tests/stemdeck_beat_grid_decoder.cpp)
target_include_directories(StemDeckBeatGridDecoderTest PRIVATE src)
target_compile_features(StemDeckBeatGridDecoderTest PRIVATE cxx_std_17)
target_link_libraries(StemDeckBeatGridDecoderTest
    PRIVATE juce::juce_recommended_config_flags juce::juce_recommended_warning_flags)

# Rolling intent window (always-on capture, slice 1): the last minutes of moves with
# keyframes, cut into the shape of a take. Pure C++, no JUCE.
add_executable(StemDeckRollingIntent
    EXCLUDE_FROM_ALL tests/stemdeck_rolling_intent.cpp)
target_include_directories(StemDeckRollingIntent PRIVATE src)
target_compile_features(StemDeckRollingIntent PRIVATE cxx_std_17)
target_link_libraries(StemDeckRollingIntent
    PRIVATE juce::juce_recommended_config_flags juce::juce_recommended_warning_flags)

# ── Real full-length music accuracy gate (manifest + private/licensed audio) ──
# Links the NEURAL engines as well as the DSP analyser: the app's answer is the
# confidence-gated combination of both, so grading TrackAnalysis alone certified
# the half of the stack that was never in doubt. When ONNX is absent the gate
# still runs and reports the DSP path, and says out loud that the neural path was
# not certified.
set(STEMDECK_CORPUS_SOURCES tests/stemdeck_corpus.cpp src/TrackAnalysis.cpp)
if(STEMDECK_ONNX_ENABLED)
    list(APPEND STEMDECK_CORPUS_SOURCES src/NeuralBeatEngine.cpp)
endif()
add_executable(StemDeckCorpusGate EXCLUDE_FROM_ALL ${STEMDECK_CORPUS_SOURCES})
add_dependencies(StemDeckCorpusGate SattariStemDeck)
target_include_directories(StemDeckCorpusGate PRIVATE
    src ${CMAKE_CURRENT_BINARY_DIR}/SattariStemDeck_artefacts/JuceLibraryCode
    ${CMAKE_CURRENT_LIST_DIR}/../../core/include)
target_compile_definitions(StemDeckCorpusGate PUBLIC
    JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0)
target_link_libraries(StemDeckCorpusGate
    PRIVATE juce::juce_audio_formats juce::juce_dsp
    PUBLIC  juce::juce_recommended_config_flags ${STEMDECK_TEST_LTO_FLAGS}
            juce::juce_recommended_warning_flags)
# Use the shared helper rather than hand-rolling the ONNX wiring — it also sets
# SATTARI_HAS_ONNX, which the shared KeyNet header behind NeuralKeyEngine needs,
# and it is the one place that decides whether a target may use the runtime.
stemdeck_enable_onnx(StemDeckCorpusGate)
stemdeck_link_tracktion(StemDeckCorpusGate)

# ── Key-detection accuracy check (chroma + tuning comp. + profile correlation) ─
add_executable(StemDeckKeyDetectTest
    EXCLUDE_FROM_ALL
        tests/stemdeck_key_detect.cpp
        src/TrackAnalysis.cpp)
add_dependencies(StemDeckKeyDetectTest SattariStemDeck)
target_include_directories(StemDeckKeyDetectTest PRIVATE
    src ${CMAKE_CURRENT_BINARY_DIR}/SattariStemDeck_artefacts/JuceLibraryCode)
target_compile_definitions(StemDeckKeyDetectTest PUBLIC
    JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_PLUGINHOST_AU=1 JUCE_PLUGINHOST_VST3=1
    JUCE_PLUGINHOST_LV2=0 JUCE_PLUGINHOST_VST=0 JUCE_VST3_CAN_REPLACE_VST2=0)
target_link_libraries(StemDeckKeyDetectTest
    PRIVATE juce::juce_audio_utils
    PUBLIC  juce::juce_recommended_config_flags ${STEMDECK_TEST_LTO_FLAGS}
            juce::juce_recommended_warning_flags)
stemdeck_link_tracktion(StemDeckKeyDetectTest)

# ── Automix planner check (Camelot + phrase mix points + tempo fold) ──────────
add_executable(StemDeckAutomixTest
    EXCLUDE_FROM_ALL
        tests/stemdeck_automix.cpp
        src/TrackAnalysis.cpp)
add_dependencies(StemDeckAutomixTest SattariStemDeck)
target_include_directories(StemDeckAutomixTest PRIVATE
    src ${CMAKE_CURRENT_BINARY_DIR}/SattariStemDeck_artefacts/JuceLibraryCode)
target_compile_definitions(StemDeckAutomixTest PUBLIC
    JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_PLUGINHOST_AU=1 JUCE_PLUGINHOST_VST3=1
    JUCE_PLUGINHOST_LV2=0 JUCE_PLUGINHOST_VST=0 JUCE_VST3_CAN_REPLACE_VST2=0)
target_link_libraries(StemDeckAutomixTest
    PRIVATE juce::juce_audio_utils
    PUBLIC  juce::juce_recommended_config_flags ${STEMDECK_TEST_LTO_FLAGS}
            juce::juce_recommended_warning_flags)
stemdeck_link_tracktion(StemDeckAutomixTest)

# ── Performance Flow (stem recipes, adaptive macros, coach, looper, continuity) ─
add_executable(StemDeckPerformanceFeatures EXCLUDE_FROM_ALL
    tests/stemdeck_performance_features.cpp)
add_dependencies(StemDeckPerformanceFeatures SattariStemDeck)
target_include_directories(StemDeckPerformanceFeatures PRIVATE
    src ${CMAKE_CURRENT_BINARY_DIR}/SattariStemDeck_artefacts/JuceLibraryCode)
target_compile_definitions(StemDeckPerformanceFeatures PUBLIC
    JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_PLUGINHOST_AU=1 JUCE_PLUGINHOST_VST3=1
    JUCE_PLUGINHOST_LV2=0 JUCE_PLUGINHOST_VST=0 JUCE_VST3_CAN_REPLACE_VST2=0)
target_link_libraries(StemDeckPerformanceFeatures
    PRIVATE juce::juce_audio_utils
    PUBLIC juce::juce_recommended_config_flags ${STEMDECK_TEST_LTO_FLAGS}
           juce::juce_recommended_warning_flags)

# ── Workflow panels draw without hanging (Earlier versions froze on a time format) ──
add_executable(StemDeckWorkflowPanels EXCLUDE_FROM_ALL
    tests/stemdeck_workflow_panels.cpp)
add_dependencies(StemDeckWorkflowPanels SattariStemDeck)
target_include_directories(StemDeckWorkflowPanels PRIVATE
    src ${CMAKE_CURRENT_BINARY_DIR}/SattariStemDeck_artefacts/JuceLibraryCode)
target_compile_definitions(StemDeckWorkflowPanels PUBLIC
    JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_PLUGINHOST_AU=1 JUCE_PLUGINHOST_VST3=1
    JUCE_PLUGINHOST_LV2=0 JUCE_PLUGINHOST_VST=0 JUCE_VST3_CAN_REPLACE_VST2=0)
target_link_libraries(StemDeckWorkflowPanels
    PRIVATE juce::juce_audio_utils
    PUBLIC juce::juce_recommended_config_flags ${STEMDECK_TEST_LTO_FLAGS}
           juce::juce_recommended_warning_flags)

# ── Analysis cache round-trip (SQLite persistence of TrackAnalysis) ────────────
add_executable(StemDeckAnalysisCacheTest
    EXCLUDE_FROM_ALL
        tests/stemdeck_analysis_cache.cpp
        src/AnalysisCache.cpp)
add_dependencies(StemDeckAnalysisCacheTest SattariStemDeck)
target_include_directories(StemDeckAnalysisCacheTest PRIVATE
    src ${CMAKE_CURRENT_BINARY_DIR}/SattariStemDeck_artefacts/JuceLibraryCode)
target_compile_definitions(StemDeckAnalysisCacheTest PUBLIC
    JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_PLUGINHOST_AU=1 JUCE_PLUGINHOST_VST3=1
    JUCE_PLUGINHOST_LV2=0 JUCE_PLUGINHOST_VST=0 JUCE_VST3_CAN_REPLACE_VST2=0)
if(STEMDECK_USE_WINSQLITE)
    set(SQLITE3_LIB_TEST winsqlite3)
else()
    find_library(SQLITE3_LIB_TEST sqlite3)
endif()
target_link_libraries(StemDeckAnalysisCacheTest
    PRIVATE juce::juce_audio_utils ${SQLITE3_LIB_TEST}
    PUBLIC  juce::juce_recommended_config_flags ${STEMDECK_TEST_LTO_FLAGS}
            juce::juce_recommended_warning_flags)
stemdeck_link_tracktion(StemDeckAnalysisCacheTest)

# ── Long-file bounded cache (background I/O, immutable RT snapshots) ──────────
add_executable(StemDeckLongAudioTest
    EXCLUDE_FROM_ALL
        tests/stemdeck_long_audio.cpp
        src/ChunkedAudioFile.cpp)
target_include_directories(StemDeckLongAudioTest PRIVATE
    src ${CMAKE_CURRENT_BINARY_DIR}/SattariStemDeck_artefacts/JuceLibraryCode)
target_compile_definitions(StemDeckLongAudioTest PUBLIC JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0)
target_link_libraries(StemDeckLongAudioTest
    PRIVATE juce::juce_audio_formats
    PUBLIC juce::juce_recommended_config_flags ${STEMDECK_TEST_LTO_FLAGS}
           juce::juce_recommended_warning_flags)

# ── Session schema round-trip (capture format: regions, tempo re-time, JSON) ───
add_executable(StemDeckSessionTest
    EXCLUDE_FROM_ALL
        tests/stemdeck_session.cpp
        src/SessionModel.cpp)
add_dependencies(StemDeckSessionTest SattariStemDeck)
target_include_directories(StemDeckSessionTest PRIVATE
    src ${CMAKE_CURRENT_BINARY_DIR}/SattariStemDeck_artefacts/JuceLibraryCode)
target_compile_definitions(StemDeckSessionTest PUBLIC
    JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_PLUGINHOST_AU=1 JUCE_PLUGINHOST_VST3=1
    JUCE_PLUGINHOST_LV2=0 JUCE_PLUGINHOST_VST=0 JUCE_VST3_CAN_REPLACE_VST2=0)
target_link_libraries(StemDeckSessionTest
    PRIVATE juce::juce_audio_utils
    PUBLIC  juce::juce_recommended_config_flags ${STEMDECK_TEST_LTO_FLAGS}
            juce::juce_recommended_warning_flags)
stemdeck_link_tracktion(StemDeckSessionTest)

# ── Session capture round-trip (live-performance -> event stream) ──────────────
add_executable(StemDeckCaptureTest
    EXCLUDE_FROM_ALL
        tests/stemdeck_capture.cpp
        src/SessionCapture.cpp
        src/SessionModel.cpp)
add_dependencies(StemDeckCaptureTest SattariStemDeck)
target_include_directories(StemDeckCaptureTest PRIVATE
    src ${CMAKE_CURRENT_BINARY_DIR}/SattariStemDeck_artefacts/JuceLibraryCode)
target_compile_definitions(StemDeckCaptureTest PUBLIC
    JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_PLUGINHOST_AU=1 JUCE_PLUGINHOST_VST3=1
    JUCE_PLUGINHOST_LV2=0 JUCE_PLUGINHOST_VST=0 JUCE_VST3_CAN_REPLACE_VST2=0)
target_link_libraries(StemDeckCaptureTest
    PRIVATE juce::juce_audio_utils
    PUBLIC  juce::juce_recommended_config_flags ${STEMDECK_TEST_LTO_FLAGS}
            juce::juce_recommended_warning_flags)
stemdeck_link_tracktion(StemDeckCaptureTest)

# ── Session render/replay (event stream -> deterministic sample-timed plan) ────
add_executable(StemDeckRenderTest
    EXCLUDE_FROM_ALL
        tests/stemdeck_render.cpp
        src/SessionCapture.cpp
        src/SessionModel.cpp)
add_dependencies(StemDeckRenderTest SattariStemDeck)
target_include_directories(StemDeckRenderTest PRIVATE
    src ${CMAKE_CURRENT_BINARY_DIR}/SattariStemDeck_artefacts/JuceLibraryCode)
target_compile_definitions(StemDeckRenderTest PUBLIC
    JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_PLUGINHOST_AU=1 JUCE_PLUGINHOST_VST3=1
    JUCE_PLUGINHOST_LV2=0 JUCE_PLUGINHOST_VST=0 JUCE_VST3_CAN_REPLACE_VST2=0)
target_link_libraries(StemDeckRenderTest
    PRIVATE juce::juce_audio_utils
    PUBLIC  juce::juce_recommended_config_flags ${STEMDECK_TEST_LTO_FLAGS}
            juce::juce_recommended_warning_flags)
stemdeck_link_tracktion(StemDeckRenderTest)

# ── Session renderer (event plan -> deterministic stereo mixdown) ──────────────
add_executable(StemDeckRendererTest
    EXCLUDE_FROM_ALL
        tests/stemdeck_renderer.cpp
        src/SessionCapture.cpp
        src/SessionModel.cpp)
add_dependencies(StemDeckRendererTest SattariStemDeck)
target_include_directories(StemDeckRendererTest PRIVATE
    src ${CMAKE_CURRENT_BINARY_DIR}/SattariStemDeck_artefacts/JuceLibraryCode)
target_compile_definitions(StemDeckRendererTest PUBLIC
    JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_PLUGINHOST_AU=1 JUCE_PLUGINHOST_VST3=1
    JUCE_PLUGINHOST_LV2=0 JUCE_PLUGINHOST_VST=0 JUCE_VST3_CAN_REPLACE_VST2=0)
target_link_libraries(StemDeckRendererTest
    PRIVATE juce::juce_audio_utils
    PUBLIC  juce::juce_recommended_config_flags ${STEMDECK_TEST_LTO_FLAGS}
            juce::juce_recommended_warning_flags)
stemdeck_link_tracktion(StemDeckRendererTest)

# ── Tempo re-export (perform at 124, export at 128, key-locked offline stretch) ─
add_executable(StemDeckTempoReexport
    EXCLUDE_FROM_ALL
        tests/stemdeck_tempo_reexport.cpp
        src/SessionCapture.cpp
        src/SessionModel.cpp)
add_dependencies(StemDeckTempoReexport SattariStemDeck)
target_include_directories(StemDeckTempoReexport PRIVATE
    src ${CMAKE_CURRENT_BINARY_DIR}/SattariStemDeck_artefacts/JuceLibraryCode)
target_compile_definitions(StemDeckTempoReexport PUBLIC
    JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_PLUGINHOST_AU=1 JUCE_PLUGINHOST_VST3=1
    JUCE_PLUGINHOST_LV2=0 JUCE_PLUGINHOST_VST=0 JUCE_VST3_CAN_REPLACE_VST2=0)
target_link_libraries(StemDeckTempoReexport
    PRIVATE juce::juce_audio_utils
    PUBLIC  juce::juce_recommended_config_flags ${STEMDECK_TEST_LTO_FLAGS}
            juce::juce_recommended_warning_flags)
stemdeck_link_tracktion(StemDeckTempoReexport)
sattari_enable_rubberband(StemDeckTempoReexport SATTARI_STEMDECK_HAS_RUBBERBAND)

# ── Tempo re-export through the app's export job (ArrangementMixdownJob) ───────
add_executable(StemDeckTempoExportJob
    EXCLUDE_FROM_ALL
        tests/stemdeck_tempo_export_job.cpp
        src/EQProcessor.cpp
        src/FilterProcessor.cpp)
add_dependencies(StemDeckTempoExportJob SattariStemDeck)
target_include_directories(StemDeckTempoExportJob PRIVATE
    src ${CMAKE_CURRENT_BINARY_DIR}/SattariStemDeck_artefacts/JuceLibraryCode)
target_compile_definitions(StemDeckTempoExportJob PUBLIC
    JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_PLUGINHOST_AU=1 JUCE_PLUGINHOST_VST3=1
    JUCE_PLUGINHOST_LV2=0 JUCE_PLUGINHOST_VST=0 JUCE_VST3_CAN_REPLACE_VST2=0)
target_link_libraries(StemDeckTempoExportJob
    PRIVATE juce::juce_audio_utils juce::juce_dsp
    PUBLIC  juce::juce_recommended_config_flags ${STEMDECK_TEST_LTO_FLAGS}
            juce::juce_recommended_warning_flags)
stemdeck_link_tracktion(StemDeckTempoExportJob)
sattari_enable_rubberband(StemDeckTempoExportJob SATTARI_STEMDECK_HAS_RUBBERBAND)

# A clip in take time (a recording, a stem print) plays sample for sample wherever it
# starts: the mixdown used to read a clip starting between samples half a sample off.
add_executable(StemDeckMixdownAlignment
    EXCLUDE_FROM_ALL
        tests/stemdeck_mixdown_alignment.cpp
        src/EQProcessor.cpp
        src/FilterProcessor.cpp)
add_dependencies(StemDeckMixdownAlignment SattariStemDeck)
target_include_directories(StemDeckMixdownAlignment PRIVATE
    src ${CMAKE_CURRENT_BINARY_DIR}/SattariStemDeck_artefacts/JuceLibraryCode)
target_compile_definitions(StemDeckMixdownAlignment PUBLIC
    JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_PLUGINHOST_AU=1 JUCE_PLUGINHOST_VST3=1
    JUCE_PLUGINHOST_LV2=0 JUCE_PLUGINHOST_VST=0 JUCE_VST3_CAN_REPLACE_VST2=0)
target_link_libraries(StemDeckMixdownAlignment
    PRIVATE juce::juce_audio_utils juce::juce_dsp
    PUBLIC  juce::juce_recommended_config_flags ${STEMDECK_TEST_LTO_FLAGS}
            juce::juce_recommended_warning_flags)
stemdeck_link_tracktion(StemDeckMixdownAlignment)
sattari_enable_rubberband(StemDeckMixdownAlignment SATTARI_STEMDECK_HAS_RUBBERBAND)

# A channel's own take files keep peaks over 0 dBFS (float WAV), so the export from
# intent plays what the channel played (2026-12-19).
add_executable(StemDeckHotChannelTake EXCLUDE_FROM_ALL tests/stemdeck_hot_channel_take.cpp)
target_include_directories(StemDeckHotChannelTake PRIVATE
    src ${CMAKE_CURRENT_BINARY_DIR}/SattariStemDeck_artefacts/JuceLibraryCode)
target_compile_definitions(StemDeckHotChannelTake PUBLIC
    JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_MODAL_LOOPS_PERMITTED=1)
target_link_libraries(StemDeckHotChannelTake
    PRIVATE SattariStemDeck
    PUBLIC  juce::juce_recommended_config_flags juce::juce_recommended_warning_flags)
stemdeck_link_tracktion(StemDeckHotChannelTake)
sattari_enable_rubberband(StemDeckHotChannelTake SATTARI_STEMDECK_HAS_RUBBERBAND)
stemdeck_enable_onnx(StemDeckHotChannelTake)

# ── Session export (render -> WAV + tracklist + cue sheet) ─────────────────────
add_executable(StemDeckExportTest
    EXCLUDE_FROM_ALL
        tests/stemdeck_export.cpp
        src/SessionCapture.cpp
        src/SessionModel.cpp)
add_dependencies(StemDeckExportTest SattariStemDeck)
target_include_directories(StemDeckExportTest PRIVATE
    src ${CMAKE_CURRENT_BINARY_DIR}/SattariStemDeck_artefacts/JuceLibraryCode)
target_compile_definitions(StemDeckExportTest PUBLIC
    JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_PLUGINHOST_AU=1 JUCE_PLUGINHOST_VST3=1
    JUCE_PLUGINHOST_LV2=0 JUCE_PLUGINHOST_VST=0 JUCE_VST3_CAN_REPLACE_VST2=0)
target_link_libraries(StemDeckExportTest
    PRIVATE juce::juce_audio_utils
    PUBLIC  juce::juce_recommended_config_flags ${STEMDECK_TEST_LTO_FLAGS}
            juce::juce_recommended_warning_flags)
stemdeck_link_tracktion(StemDeckExportTest)

# ── Loudness meter (BS.1770 integrated LUFS + true-peak) ───────────────────────
add_executable(StemDeckLoudnessTest
    EXCLUDE_FROM_ALL
        tests/stemdeck_loudness.cpp)
add_dependencies(StemDeckLoudnessTest SattariStemDeck)
target_include_directories(StemDeckLoudnessTest PRIVATE
    src ${CMAKE_CURRENT_BINARY_DIR}/SattariStemDeck_artefacts/JuceLibraryCode)
target_compile_definitions(StemDeckLoudnessTest PUBLIC JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0)
target_link_libraries(StemDeckLoudnessTest
    PRIVATE juce::juce_audio_basics
    PUBLIC  juce::juce_recommended_config_flags ${STEMDECK_TEST_LTO_FLAGS}
            juce::juce_recommended_warning_flags)

# ── Session demo (capture -> render -> export, writes playable files) ──────────
add_executable(StemDeckSessionDemo
    EXCLUDE_FROM_ALL
        tests/stemdeck_session_demo.cpp
        src/SessionCapture.cpp
        src/SessionModel.cpp)
add_dependencies(StemDeckSessionDemo SattariStemDeck)
target_include_directories(StemDeckSessionDemo PRIVATE
    src ${CMAKE_CURRENT_BINARY_DIR}/SattariStemDeck_artefacts/JuceLibraryCode)
target_compile_definitions(StemDeckSessionDemo PUBLIC
    JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_PLUGINHOST_AU=1 JUCE_PLUGINHOST_VST3=1
    JUCE_PLUGINHOST_LV2=0 JUCE_PLUGINHOST_VST=0 JUCE_VST3_CAN_REPLACE_VST2=0)
target_link_libraries(StemDeckSessionDemo
    PRIVATE juce::juce_audio_utils
    PUBLIC  juce::juce_recommended_config_flags ${STEMDECK_TEST_LTO_FLAGS}
            juce::juce_recommended_warning_flags)
stemdeck_link_tracktion(StemDeckSessionDemo)

# ── Arrangement view render (draws a session to a PNG, offline) ────────────────
add_executable(StemDeckArrangeRender
    EXCLUDE_FROM_ALL
        tests/stemdeck_arrange_render.cpp
        src/ArrangementView.cpp
        src/SessionCapture.cpp
        src/SessionModel.cpp)
add_dependencies(StemDeckArrangeRender SattariStemDeck)
target_include_directories(StemDeckArrangeRender PRIVATE
    src ${CMAKE_CURRENT_BINARY_DIR}/SattariStemDeck_artefacts/JuceLibraryCode)
target_compile_definitions(StemDeckArrangeRender PUBLIC
    JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_PLUGINHOST_AU=1 JUCE_PLUGINHOST_VST3=1
    JUCE_PLUGINHOST_LV2=0 JUCE_PLUGINHOST_VST=0 JUCE_VST3_CAN_REPLACE_VST2=0)
target_link_libraries(StemDeckArrangeRender
    PRIVATE juce::juce_audio_utils juce::juce_gui_basics juce::juce_graphics
    PUBLIC  juce::juce_recommended_config_flags ${STEMDECK_TEST_LTO_FLAGS}
            juce::juce_recommended_warning_flags)
stemdeck_link_tracktion(StemDeckArrangeRender)

# ── Structure segmentation (intro/build/drop/breakdown from energy) ────────────
add_executable(StemDeckStructureTest
    EXCLUDE_FROM_ALL tests/stemdeck_structure.cpp)
add_dependencies(StemDeckStructureTest SattariStemDeck)
target_include_directories(StemDeckStructureTest PRIVATE
    src ${CMAKE_CURRENT_BINARY_DIR}/SattariStemDeck_artefacts/JuceLibraryCode)
target_compile_definitions(StemDeckStructureTest PUBLIC JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0)
target_link_libraries(StemDeckStructureTest
    PRIVATE juce::juce_audio_basics
    PUBLIC  juce::juce_recommended_config_flags ${STEMDECK_TEST_LTO_FLAGS}
            juce::juce_recommended_warning_flags)

# ── StemDeck Arrange — standalone app to TRY the arrangement view on real tracks ─
juce_add_gui_app(StemDeckArrangeApp
    PRODUCT_NAME "Songboard Arrange")
juce_generate_juce_header(StemDeckArrangeApp)
target_sources(StemDeckArrangeApp PRIVATE
    app/StemDeckArrangeApp.cpp
    src/ArrangementView.cpp
    src/SessionModel.cpp
    src/SessionCapture.cpp
    src/TrackAnalysis.cpp)
target_include_directories(StemDeckArrangeApp PRIVATE src ${CMAKE_CURRENT_LIST_DIR}/../../core/include)
target_compile_definitions(StemDeckArrangeApp PRIVATE
    JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0
    JUCE_APPLICATION_NAME_STRING="Songboard Arrange"
    JUCE_APPLICATION_VERSION_STRING="0.1")
target_link_libraries(StemDeckArrangeApp PRIVATE
    juce::juce_audio_utils juce::juce_audio_formats juce::juce_dsp
    juce::juce_gui_extra juce::juce_graphics
    juce::juce_recommended_config_flags ${STEMDECK_TEST_LTO_FLAGS} juce::juce_recommended_warning_flags)

# ── Toolbar icon render (verify PLAY/REC/AUTO button styling via PNG) ──────────
add_executable(StemDeckToolbarRender EXCLUDE_FROM_ALL tests/stemdeck_toolbar_render.cpp)
add_dependencies(StemDeckToolbarRender SattariStemDeck)
target_include_directories(StemDeckToolbarRender PRIVATE
    src ${CMAKE_CURRENT_BINARY_DIR}/SattariStemDeck_artefacts/JuceLibraryCode)
target_compile_definitions(StemDeckToolbarRender PUBLIC JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0)
target_link_libraries(StemDeckToolbarRender
    PRIVATE juce::juce_gui_basics juce::juce_graphics
    PUBLIC  juce::juce_recommended_config_flags ${STEMDECK_TEST_LTO_FLAGS} juce::juce_recommended_warning_flags)

# ── Neural beat engine smoke test (does the model path RUN; not accuracy) ─────
# Skips cleanly when ONNX is off or no model is installed, so it is safe in the
# ordinary contract suite. Exists because the confidence computation was #if'd
# out of every build until ONNX was enabled — it had never been compiled, and
# enabling it immediately exposed two defects in one line.
add_executable(StemDeckNeuralBeatSmoke EXCLUDE_FROM_ALL
    tests/stemdeck_neural_beat_smoke.cpp
    src/NeuralBeatEngine.cpp)
add_dependencies(StemDeckNeuralBeatSmoke SattariStemDeck)
target_include_directories(StemDeckNeuralBeatSmoke PRIVATE
    src ${CMAKE_CURRENT_BINARY_DIR}/SattariStemDeck_artefacts/JuceLibraryCode
    ${CMAKE_CURRENT_LIST_DIR}/../../core/include)
target_compile_definitions(StemDeckNeuralBeatSmoke PUBLIC JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0)
target_link_libraries(StemDeckNeuralBeatSmoke
    PRIVATE juce::juce_audio_formats juce::juce_dsp
    PUBLIC  juce::juce_recommended_config_flags ${STEMDECK_TEST_LTO_FLAGS}
            juce::juce_recommended_warning_flags)
stemdeck_enable_onnx(StemDeckNeuralBeatSmoke)
stemdeck_link_tracktion(StemDeckNeuralBeatSmoke)

# ── Neural key engine smoke test (does the model path RUN; not accuracy) ──────
# Same purpose as StemDeckNeuralBeatSmoke, for the key model. NeuralKeyEngine and
# its SattariKeyNet/SattariHpcpChroma dependencies are header-only, so this target
# only needs the test file itself.
add_executable(StemDeckNeuralKeySmoke EXCLUDE_FROM_ALL tests/stemdeck_neural_key_smoke.cpp)
add_dependencies(StemDeckNeuralKeySmoke SattariStemDeck)
target_include_directories(StemDeckNeuralKeySmoke PRIVATE
    src ${CMAKE_CURRENT_BINARY_DIR}/SattariStemDeck_artefacts/JuceLibraryCode
    ${CMAKE_CURRENT_LIST_DIR}/../../core/include)
target_compile_definitions(StemDeckNeuralKeySmoke PUBLIC JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0)
target_link_libraries(StemDeckNeuralKeySmoke
    PRIVATE juce::juce_audio_formats juce::juce_dsp
    PUBLIC  juce::juce_recommended_config_flags ${STEMDECK_TEST_LTO_FLAGS}
            juce::juce_recommended_warning_flags)
stemdeck_enable_onnx(StemDeckNeuralKeySmoke)
stemdeck_link_tracktion(StemDeckNeuralKeySmoke)

# ── Layout constraint solver (pure geometry — no editor, no audio, fast) ───────
# Guards the two regressions LayoutStack was written to kill: header items
# overlapping at narrow widths, and the stem waveform being starved by chrome.
add_executable(StemDeckLayout EXCLUDE_FROM_ALL tests/stemdeck_layout.cpp)
add_dependencies(StemDeckLayout SattariStemDeck)
target_include_directories(StemDeckLayout PRIVATE
    src ${CMAKE_CURRENT_BINARY_DIR}/SattariStemDeck_artefacts/JuceLibraryCode)
target_compile_definitions(StemDeckLayout PUBLIC JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0)
target_link_libraries(StemDeckLayout
    PRIVATE juce::juce_gui_basics juce::juce_graphics
    PUBLIC  juce::juce_recommended_config_flags ${STEMDECK_TEST_LTO_FLAGS} juce::juce_recommended_warning_flags)

# ── Blocks wording and rules (pure logic) ─────────────────────────────────────
add_executable(StemDeckBlocks EXCLUDE_FROM_ALL tests/stemdeck_blocks.cpp)
add_dependencies(StemDeckBlocks SattariStemDeck)
target_include_directories(StemDeckBlocks PRIVATE
    src ${CMAKE_CURRENT_BINARY_DIR}/SattariStemDeck_artefacts/JuceLibraryCode)
target_compile_definitions(StemDeckBlocks PUBLIC JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0)
target_link_libraries(StemDeckBlocks
    PRIVATE juce::juce_core juce::juce_audio_basics
    PUBLIC  juce::juce_recommended_config_flags ${STEMDECK_TEST_LTO_FLAGS} juce::juce_recommended_warning_flags)

# ── Stem gain knob render (verify the 0/100/200 arc knob via PNG) ───────────────
add_executable(StemDeckStemKnobRender EXCLUDE_FROM_ALL tests/stemdeck_stemknob_render.cpp)
add_dependencies(StemDeckStemKnobRender SattariStemDeck)
target_include_directories(StemDeckStemKnobRender PRIVATE
    src ${CMAKE_CURRENT_BINARY_DIR}/SattariStemDeck_artefacts/JuceLibraryCode)
target_compile_definitions(StemDeckStemKnobRender PUBLIC JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0)
target_link_libraries(StemDeckStemKnobRender
    PRIVATE juce::juce_gui_basics juce::juce_graphics
    PUBLIC  juce::juce_recommended_config_flags ${STEMDECK_TEST_LTO_FLAGS} juce::juce_recommended_warning_flags)

# ── Stem-scoped FX: per-stem plugin chains must re-sum phase-aligned ───────────
add_executable(StemDeckStemFx EXCLUDE_FROM_ALL
    tests/stemdeck_stemfx.cpp
    src/BeatSyncEngine.cpp
    src/ChunkedAudioFile.cpp
    src/DeckPlayer.cpp
    src/EQProcessor.cpp
    src/FilterProcessor.cpp
    src/HostGraph.cpp
    src/PlatformSupport.cpp
    src/PluginSandboxClient.cpp
    src/RealTimeStemSeparator.cpp
    src/StemPrint.cpp
    src/TimePitchEngine.cpp
    src/TrackAnalysis.cpp
    src/WarpEngine.cpp)
add_dependencies(StemDeckStemFx SattariStemDeck)
target_include_directories(StemDeckStemFx PRIVATE
    src ${CMAKE_CURRENT_BINARY_DIR}/SattariStemDeck_artefacts/JuceLibraryCode)
target_compile_definitions(StemDeckStemFx PUBLIC JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0
    # StemPrint renders hosted stem inserts through HostGraph (2026-12-12).
    JUCE_PLUGINHOST_AU=1 JUCE_PLUGINHOST_VST3=1 JUCE_PLUGINHOST_LV2=0 JUCE_PLUGINHOST_VST=0
    JUCE_VST3_CAN_REPLACE_VST2=0)
target_link_libraries(StemDeckStemFx
    PRIVATE juce::juce_audio_utils
    PUBLIC  juce::juce_recommended_config_flags ${STEMDECK_TEST_LTO_FLAGS}
            juce::juce_recommended_warning_flags)
stemdeck_link_tracktion(StemDeckStemFx)
sattari_enable_rubberband(StemDeckStemFx SATTARI_STEMDECK_HAS_RUBBERBAND)

# ── Camelot wheel render (verify wheel geometry + Camelot math via PNG) ─────────
add_executable(StemDeckCamelotRender EXCLUDE_FROM_ALL tests/stemdeck_camelot_render.cpp)
add_dependencies(StemDeckCamelotRender SattariStemDeck)
target_include_directories(StemDeckCamelotRender PRIVATE
    src ${CMAKE_CURRENT_BINARY_DIR}/SattariStemDeck_artefacts/JuceLibraryCode)
target_compile_definitions(StemDeckCamelotRender PUBLIC JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0)
target_link_libraries(StemDeckCamelotRender
    PRIVATE juce::juce_gui_basics juce::juce_graphics
    PUBLIC  juce::juce_recommended_config_flags ${STEMDECK_TEST_LTO_FLAGS} juce::juce_recommended_warning_flags)

# ── Energy-arc arranger render (ScenePilot-style §arranger) ────────────────────
add_executable(StemDeckEnergyArcRender EXCLUDE_FROM_ALL tests/stemdeck_energyarc_render.cpp)
add_dependencies(StemDeckEnergyArcRender SattariStemDeck)
target_include_directories(StemDeckEnergyArcRender PRIVATE
    src ${CMAKE_CURRENT_BINARY_DIR}/SattariStemDeck_artefacts/JuceLibraryCode)
target_compile_definitions(StemDeckEnergyArcRender PUBLIC JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0)
target_link_libraries(StemDeckEnergyArcRender
    PRIVATE juce::juce_gui_basics juce::juce_graphics
    PUBLIC  juce::juce_recommended_config_flags ${STEMDECK_TEST_LTO_FLAGS} juce::juce_recommended_warning_flags)

# ── Key-lock cores (§6.2 key curve + correction plan) ──────────────────────────
add_executable(StemDeckKeyLockTest EXCLUDE_FROM_ALL tests/stemdeck_keylock.cpp)
add_dependencies(StemDeckKeyLockTest SattariStemDeck)
target_include_directories(StemDeckKeyLockTest PRIVATE
    src ${CMAKE_CURRENT_BINARY_DIR}/SattariStemDeck_artefacts/JuceLibraryCode)
target_compile_definitions(StemDeckKeyLockTest PUBLIC JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0)
target_link_libraries(StemDeckKeyLockTest
    PRIVATE juce::juce_core juce::juce_audio_basics
    PUBLIC  juce::juce_recommended_config_flags ${STEMDECK_TEST_LTO_FLAGS} juce::juce_recommended_warning_flags)

# ── Tempo panel render (verify §5 tempo map + retroactive lane via PNG) ─────────
add_executable(StemDeckTempoRender EXCLUDE_FROM_ALL tests/stemdeck_tempo_render.cpp)
add_dependencies(StemDeckTempoRender SattariStemDeck)
target_include_directories(StemDeckTempoRender PRIVATE
    src ${CMAKE_CURRENT_BINARY_DIR}/SattariStemDeck_artefacts/JuceLibraryCode)
target_compile_definitions(StemDeckTempoRender PUBLIC JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0)
target_link_libraries(StemDeckTempoRender
    PRIVATE juce::juce_gui_basics juce::juce_graphics
    PUBLIC  juce::juce_recommended_config_flags ${STEMDECK_TEST_LTO_FLAGS} juce::juce_recommended_warning_flags)

# ── Waveform region render (verify the two-zone §2 layout via PNG) ──────────────
add_executable(StemDeckWaveformRender EXCLUDE_FROM_ALL tests/stemdeck_waveform_render.cpp)
add_dependencies(StemDeckWaveformRender SattariStemDeck)
target_include_directories(StemDeckWaveformRender PRIVATE
    src ${CMAKE_CURRENT_BINARY_DIR}/SattariStemDeck_artefacts/JuceLibraryCode)
target_compile_definitions(StemDeckWaveformRender PUBLIC JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0)
target_link_libraries(StemDeckWaveformRender
    PRIVATE juce::juce_gui_basics juce::juce_graphics
    PUBLIC  juce::juce_recommended_config_flags ${STEMDECK_TEST_LTO_FLAGS} juce::juce_recommended_warning_flags)

# ── Whole-editor render (the only PNG gate that shows the UI IN CONTEXT) ───────
# Links the plugin's SharedCode so it instantiates the real processor + editor.
add_executable(StemDeckEditorRender EXCLUDE_FROM_ALL tests/stemdeck_editor_render.cpp)
target_include_directories(StemDeckEditorRender PRIVATE
    src ${CMAKE_CURRENT_BINARY_DIR}/SattariStemDeck_artefacts/JuceLibraryCode)
target_compile_definitions(StemDeckEditorRender PUBLIC
    JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0
    JUCE_MODAL_LOOPS_PERMITTED=1)   # runDispatchLoopUntil, to settle async layout
target_link_libraries(StemDeckEditorRender
    PRIVATE SattariStemDeck
    PUBLIC  juce::juce_recommended_config_flags ${STEMDECK_TEST_LTO_FLAGS}
            juce::juce_recommended_warning_flags)
stemdeck_link_tracktion(StemDeckEditorRender)
sattari_enable_rubberband(StemDeckEditorRender SATTARI_STEMDECK_HAS_RUBBERBAND)
stemdeck_enable_onnx(StemDeckEditorRender)

# ── Arranger edit/state contract: persistence, undo, overlap and clear ────────
add_executable(StemDeckArrangementEditing EXCLUDE_FROM_ALL
    tests/stemdeck_arrangement_editing.cpp)
target_include_directories(StemDeckArrangementEditing PRIVATE
    src ${CMAKE_CURRENT_BINARY_DIR}/SattariStemDeck_artefacts/JuceLibraryCode)
target_compile_definitions(StemDeckArrangementEditing PUBLIC
    JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0)
target_link_libraries(StemDeckArrangementEditing
    PRIVATE SattariStemDeck
    PUBLIC juce::juce_recommended_config_flags juce::juce_recommended_warning_flags)
stemdeck_link_tracktion(StemDeckArrangementEditing)
sattari_enable_rubberband(StemDeckArrangementEditing SATTARI_STEMDECK_HAS_RUBBERBAND)
stemdeck_enable_onnx(StemDeckArrangementEditing)

# ── Stem prints: clean per-stem files from a performed take ───────────────────
add_executable(StemDeckStemPrint EXCLUDE_FROM_ALL
    tests/stemdeck_stem_print.cpp)
target_include_directories(StemDeckStemPrint PRIVATE
    src ${CMAKE_CURRENT_BINARY_DIR}/SattariStemDeck_artefacts/JuceLibraryCode)
target_compile_definitions(StemDeckStemPrint PUBLIC
    JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0)
target_link_libraries(StemDeckStemPrint
    PRIVATE SattariStemDeck
    PUBLIC juce::juce_recommended_config_flags juce::juce_recommended_warning_flags)
stemdeck_link_tracktion(StemDeckStemPrint)
sattari_enable_rubberband(StemDeckStemPrint SATTARI_STEMDECK_HAS_RUBBERBAND)
stemdeck_enable_onnx(StemDeckStemPrint)

# ── Sound check on real songs (needs a folder of them, so not a contract) ─────
add_executable(StemDeckSoundCheck EXCLUDE_FROM_ALL
    tests/stemdeck_sound_check.cpp)
target_include_directories(StemDeckSoundCheck PRIVATE
    src ${CMAKE_CURRENT_BINARY_DIR}/SattariStemDeck_artefacts/JuceLibraryCode)
target_compile_definitions(StemDeckSoundCheck PUBLIC
    JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0)
target_link_libraries(StemDeckSoundCheck
    PRIVATE SattariStemDeck
    PUBLIC juce::juce_recommended_config_flags juce::juce_recommended_warning_flags)
stemdeck_link_tracktion(StemDeckSoundCheck)
sattari_enable_rubberband(StemDeckSoundCheck SATTARI_STEMDECK_HAS_RUBBERBAND)
stemdeck_enable_onnx(StemDeckSoundCheck)

# rekordbox / Traktor / Serato import: every format built to its published layout.
add_executable(StemDeckLibraryImport EXCLUDE_FROM_ALL
    tests/stemdeck_library_import.cpp)
target_include_directories(StemDeckLibraryImport PRIVATE
    src ${CMAKE_CURRENT_BINARY_DIR}/SattariStemDeck_artefacts/JuceLibraryCode)
target_compile_definitions(StemDeckLibraryImport PUBLIC
    JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0)
target_link_libraries(StemDeckLibraryImport
    PRIVATE SattariStemDeck
    PUBLIC juce::juce_recommended_config_flags juce::juce_recommended_warning_flags)
stemdeck_link_tracktion(StemDeckLibraryImport)
sattari_enable_rubberband(StemDeckLibraryImport SATTARI_STEMDECK_HAS_RUBBERBAND)
stemdeck_enable_onnx(StemDeckLibraryImport)
add_test(NAME StemDeckLibraryImport COMMAND StemDeckLibraryImport)
set_tests_properties(StemDeckLibraryImport PROPERTIES LABELS "stemdeck;contract" TIMEOUT 60)

# The library database and screen: old files brought over, search, smart crates,
# copies, saved cues and loops, background order, and 50,000 made-up songs.
add_executable(StemDeckLibraryStore EXCLUDE_FROM_ALL
    tests/stemdeck_library_store.cpp)
target_include_directories(StemDeckLibraryStore PRIVATE
    src ${CMAKE_CURRENT_BINARY_DIR}/SattariStemDeck_artefacts/JuceLibraryCode)
target_compile_definitions(StemDeckLibraryStore PUBLIC
    JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_MODAL_LOOPS_PERMITTED=1)
target_link_libraries(StemDeckLibraryStore
    PRIVATE SattariStemDeck ${SQLITE3_LIB_TEST}
    PUBLIC juce::juce_recommended_config_flags juce::juce_recommended_warning_flags)
stemdeck_link_tracktion(StemDeckLibraryStore)
sattari_enable_rubberband(StemDeckLibraryStore SATTARI_STEMDECK_HAS_RUBBERBAND)
stemdeck_enable_onnx(StemDeckLibraryStore)
add_test(NAME StemDeckLibraryStore COMMAND StemDeckLibraryStore)
set_tests_properties(StemDeckLibraryStore PROPERTIES LABELS "stemdeck;contract" TIMEOUT 600)

add_executable(StemDeckStretchCheck EXCLUDE_FROM_ALL
    tests/stemdeck_stretch_check.cpp)
target_include_directories(StemDeckStretchCheck PRIVATE
    src ${CMAKE_CURRENT_BINARY_DIR}/SattariStemDeck_artefacts/JuceLibraryCode)
target_compile_definitions(StemDeckStretchCheck PUBLIC
    JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0)
target_link_libraries(StemDeckStretchCheck
    PRIVATE SattariStemDeck
    PUBLIC juce::juce_recommended_config_flags juce::juce_recommended_warning_flags)
stemdeck_link_tracktion(StemDeckStretchCheck)
sattari_enable_rubberband(StemDeckStretchCheck SATTARI_STEMDECK_HAS_RUBBERBAND)
stemdeck_enable_onnx(StemDeckStretchCheck)

# ── The built VST3, loaded from its file the way a host loads it ──────────────
# Links no StemDeck code, so it can only see what a DAW would see.
add_executable(StemDeckPluginCheck EXCLUDE_FROM_ALL tests/stemdeck_plugin_check.cpp)
target_compile_definitions(StemDeckPluginCheck PRIVATE
    JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_PLUGINHOST_VST3=1 JUCE_PLUGINHOST_AU=0
    JUCE_VST3_CAN_REPLACE_VST2=0 JUCE_MODAL_LOOPS_PERMITTED=1)
target_link_libraries(StemDeckPluginCheck PRIVATE
    juce::juce_audio_processors juce::juce_gui_basics
    juce::juce_recommended_config_flags juce::juce_recommended_warning_flags)

# ── A1 phase 5: THE GATE — replay must be sample-identical to the live pass ────
add_executable(StemDeckReplayHash EXCLUDE_FROM_ALL tests/stemdeck_replayhash.cpp)
target_include_directories(StemDeckReplayHash PRIVATE
    src ${CMAKE_CURRENT_BINARY_DIR}/SattariStemDeck_artefacts/JuceLibraryCode)
target_compile_definitions(StemDeckReplayHash PUBLIC
    JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0
    JUCE_MODAL_LOOPS_PERMITTED=1)
target_link_libraries(StemDeckReplayHash
    PRIVATE SattariStemDeck
    PUBLIC  juce::juce_recommended_config_flags juce::juce_recommended_warning_flags)
stemdeck_link_tracktion(StemDeckReplayHash)
sattari_enable_rubberband(StemDeckReplayHash SATTARI_STEMDECK_HAS_RUBBERBAND)
stemdeck_enable_onnx(StemDeckReplayHash)

# Session clip grid: quantized launch timing, real-deck playback inside the clip,
# phase lock to the project grid, and sample-identical capture/replay of launches.
add_executable(StemDeckSessionClips EXCLUDE_FROM_ALL tests/stemdeck_session_clips.cpp)
target_include_directories(StemDeckSessionClips PRIVATE
    src ${CMAKE_CURRENT_BINARY_DIR}/SattariStemDeck_artefacts/JuceLibraryCode)
target_compile_definitions(StemDeckSessionClips PUBLIC
    JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0
    JUCE_MODAL_LOOPS_PERMITTED=1)
target_link_libraries(StemDeckSessionClips
    PRIVATE SattariStemDeck
    PUBLIC  juce::juce_recommended_config_flags juce::juce_recommended_warning_flags)
stemdeck_link_tracktion(StemDeckSessionClips)
sattari_enable_rubberband(StemDeckSessionClips SATTARI_STEMDECK_HAS_RUBBERBAND)
stemdeck_enable_onnx(StemDeckSessionClips)

# Mode-aware key matching: exhaustive maths, the render path, one-tap match +
# capture on the real processor.
add_executable(StemDeckKeyMatch EXCLUDE_FROM_ALL tests/stemdeck_key_match.cpp)
target_include_directories(StemDeckKeyMatch PRIVATE
    src ${CMAKE_CURRENT_BINARY_DIR}/SattariStemDeck_artefacts/JuceLibraryCode)
target_compile_definitions(StemDeckKeyMatch PUBLIC
    JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0
    JUCE_MODAL_LOOPS_PERMITTED=1)
target_link_libraries(StemDeckKeyMatch
    PRIVATE SattariStemDeck
    PUBLIC  juce::juce_recommended_config_flags juce::juce_recommended_warning_flags)
stemdeck_link_tracktion(StemDeckKeyMatch)
sattari_enable_rubberband(StemDeckKeyMatch SATTARI_STEMDECK_HAS_RUBBERBAND)
stemdeck_enable_onnx(StemDeckKeyMatch)

# The processor must publish its master clock into the dispatcher, so captured events
# carry TIME and not just order. Drives the production record path only — deliberately
# never calls setClockSamples itself, which is how the original bug hid behind
# StemDeckReplayHash (the only caller driving that clock was the test).
add_executable(StemDeckIntentClock EXCLUDE_FROM_ALL tests/stemdeck_intent_clock.cpp)
target_include_directories(StemDeckIntentClock PRIVATE
    src ${CMAKE_CURRENT_BINARY_DIR}/SattariStemDeck_artefacts/JuceLibraryCode)
target_compile_definitions(StemDeckIntentClock PUBLIC
    JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0
    JUCE_MODAL_LOOPS_PERMITTED=1)
target_link_libraries(StemDeckIntentClock
    PRIVATE SattariStemDeck
    PUBLIC  juce::juce_recommended_config_flags juce::juce_recommended_warning_flags)
stemdeck_link_tracktion(StemDeckIntentClock)
sattari_enable_rubberband(StemDeckIntentClock SATTARI_STEMDECK_HAS_RUBBERBAND)
stemdeck_enable_onnx(StemDeckIntentClock)

# Recording button -> deterministic intent stream + health telemetry contract.
add_executable(StemDeckSyncAudio EXCLUDE_FROM_ALL tests/stemdeck_sync_audio.cpp)
target_include_directories(StemDeckSyncAudio PRIVATE
    src ${CMAKE_CURRENT_BINARY_DIR}/SattariStemDeck_artefacts/JuceLibraryCode)
target_compile_definitions(StemDeckSyncAudio PUBLIC JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_MODAL_LOOPS_PERMITTED=1)
target_link_libraries(StemDeckSyncAudio PRIVATE SattariStemDeck)
stemdeck_link_tracktion(StemDeckSyncAudio)
sattari_enable_rubberband(StemDeckSyncAudio SATTARI_STEMDECK_HAS_RUBBERBAND)
stemdeck_enable_onnx(StemDeckSyncAudio)

add_executable(StemDeckRecordingHealth EXCLUDE_FROM_ALL tests/stemdeck_recording_health.cpp)
target_include_directories(StemDeckRecordingHealth PRIVATE
    src ${CMAKE_CURRENT_BINARY_DIR}/SattariStemDeck_artefacts/JuceLibraryCode)
target_compile_definitions(StemDeckRecordingHealth PUBLIC
    JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0
    JUCE_MODAL_LOOPS_PERMITTED=1)
target_link_libraries(StemDeckRecordingHealth
    PRIVATE SattariStemDeck
    PUBLIC juce::juce_recommended_config_flags juce::juce_recommended_warning_flags)
stemdeck_link_tracktion(StemDeckRecordingHealth)
sattari_enable_rubberband(StemDeckRecordingHealth SATTARI_STEMDECK_HAS_RUBBERBAND)
stemdeck_enable_onnx(StemDeckRecordingHealth)

# Permanent channel identity and single-path live-input monitoring regression gate.
add_executable(StemDeckChannelIdentity EXCLUDE_FROM_ALL tests/stemdeck_channel_identity.cpp)
target_include_directories(StemDeckChannelIdentity PRIVATE
    src ${CMAKE_CURRENT_BINARY_DIR}/SattariStemDeck_artefacts/JuceLibraryCode)
target_compile_definitions(StemDeckChannelIdentity PUBLIC
    JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0
    JUCE_MODAL_LOOPS_PERMITTED=1)
target_link_libraries(StemDeckChannelIdentity
    PRIVATE SattariStemDeck
    PUBLIC juce::juce_recommended_config_flags juce::juce_recommended_warning_flags)
stemdeck_link_tracktion(StemDeckChannelIdentity)
sattari_enable_rubberband(StemDeckChannelIdentity SATTARI_STEMDECK_HAS_RUBBERBAND)
stemdeck_enable_onnx(StemDeckChannelIdentity)

# ── A1 phase 3: dispatch and replay are the same code path ────────────────────
add_executable(StemDeckDispatch EXCLUDE_FROM_ALL tests/stemdeck_dispatch.cpp)
add_dependencies(StemDeckDispatch SattariStemDeck)
target_include_directories(StemDeckDispatch PRIVATE
    src ${CMAKE_CURRENT_BINARY_DIR}/SattariStemDeck_artefacts/JuceLibraryCode)
target_compile_definitions(StemDeckDispatch PUBLIC JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0)
target_link_libraries(StemDeckDispatch
    PRIVATE juce::juce_core
    PUBLIC  juce::juce_recommended_config_flags juce::juce_recommended_warning_flags)

# Always-on capture, slice 2: the dispatcher keeps moves made while no take runs.
add_executable(StemDeckRollingDispatch EXCLUDE_FROM_ALL tests/stemdeck_rolling_dispatch.cpp)
add_dependencies(StemDeckRollingDispatch SattariStemDeck)
target_include_directories(StemDeckRollingDispatch PRIVATE
    src ${CMAKE_CURRENT_BINARY_DIR}/SattariStemDeck_artefacts/JuceLibraryCode)
target_compile_definitions(StemDeckRollingDispatch PUBLIC JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0)
target_link_libraries(StemDeckRollingDispatch
    PRIVATE juce::juce_core
    PUBLIC  juce::juce_recommended_config_flags juce::juce_recommended_warning_flags)

# ── A4: live input/output through a REAL audio device (loopback) ──────────────
add_executable(StemDeckLiveIO EXCLUDE_FROM_ALL tests/stemdeck_liveio.cpp)
target_include_directories(StemDeckLiveIO PRIVATE
    src ${CMAKE_CURRENT_BINARY_DIR}/SattariStemDeck_artefacts/JuceLibraryCode)
target_compile_definitions(StemDeckLiveIO PUBLIC
    JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0
    JUCE_MODAL_LOOPS_PERMITTED=1)
target_link_libraries(StemDeckLiveIO
    PRIVATE SattariStemDeck
    PUBLIC  juce::juce_recommended_config_flags juce::juce_recommended_warning_flags)
stemdeck_link_tracktion(StemDeckLiveIO)
sattari_enable_rubberband(StemDeckLiveIO SATTARI_STEMDECK_HAS_RUBBERBAND)
stemdeck_enable_onnx(StemDeckLiveIO)

# ── A1 phase 1: event stream round-trips exactly and refuses what it must ──────
add_executable(StemDeckEventStream EXCLUDE_FROM_ALL tests/stemdeck_eventstream.cpp)
add_dependencies(StemDeckEventStream SattariStemDeck)
target_include_directories(StemDeckEventStream PRIVATE
    src ${CMAKE_CURRENT_BINARY_DIR}/SattariStemDeck_artefacts/JuceLibraryCode)
target_compile_definitions(StemDeckEventStream PUBLIC JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0)
target_link_libraries(StemDeckEventStream
    PRIVATE juce::juce_core
    PUBLIC  juce::juce_recommended_config_flags juce::juce_recommended_warning_flags)

# ── A2: the audio thread must not allocate (enforced by an operator new hook) ──
add_executable(StemDeckRtSafety EXCLUDE_FROM_ALL tests/stemdeck_rtsafety.cpp)
target_include_directories(StemDeckRtSafety PRIVATE
    src ${CMAKE_CURRENT_BINARY_DIR}/SattariStemDeck_artefacts/JuceLibraryCode)
target_compile_definitions(StemDeckRtSafety PUBLIC
    JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0
    JUCE_MODAL_LOOPS_PERMITTED=1)
target_link_libraries(StemDeckRtSafety
    PRIVATE SattariStemDeck
    PUBLIC  juce::juce_recommended_config_flags juce::juce_recommended_warning_flags)
stemdeck_link_tracktion(StemDeckRtSafety)
sattari_enable_rubberband(StemDeckRtSafety SATTARI_STEMDECK_HAS_RUBBERBAND)
stemdeck_enable_onnx(StemDeckRtSafety)

# ── Multi-instance: a DAW can host two StemDecks in one process ────────────────
add_executable(StemDeckMultiInstance EXCLUDE_FROM_ALL tests/stemdeck_multiinstance.cpp)
target_include_directories(StemDeckMultiInstance PRIVATE
    src ${CMAKE_CURRENT_BINARY_DIR}/SattariStemDeck_artefacts/JuceLibraryCode)
target_compile_definitions(StemDeckMultiInstance PUBLIC
    JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0
    JUCE_MODAL_LOOPS_PERMITTED=1)
target_link_libraries(StemDeckMultiInstance
    PRIVATE SattariStemDeck
    PUBLIC  juce::juce_recommended_config_flags ${STEMDECK_TEST_LTO_FLAGS}
            juce::juce_recommended_warning_flags)
stemdeck_link_tracktion(StemDeckMultiInstance)
sattari_enable_rubberband(StemDeckMultiInstance SATTARI_STEMDECK_HAS_RUBBERBAND)
stemdeck_enable_onnx(StemDeckMultiInstance)

# ── A3: measure time-to-playable at real track lengths ─────────────────────────
add_executable(StemDeckLoadLatency EXCLUDE_FROM_ALL tests/stemdeck_loadlatency.cpp)
target_include_directories(StemDeckLoadLatency PRIVATE
    src ${CMAKE_CURRENT_BINARY_DIR}/SattariStemDeck_artefacts/JuceLibraryCode)
target_compile_definitions(StemDeckLoadLatency PUBLIC
    JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0
    JUCE_MODAL_LOOPS_PERMITTED=1)
target_link_libraries(StemDeckLoadLatency
    PRIVATE SattariStemDeck
    PUBLIC  juce::juce_recommended_config_flags ${STEMDECK_TEST_LTO_FLAGS}
            juce::juce_recommended_warning_flags)
stemdeck_link_tracktion(StemDeckLoadLatency)
sattari_enable_rubberband(StemDeckLoadLatency SATTARI_STEMDECK_HAS_RUBBERBAND)
stemdeck_enable_onnx(StemDeckLoadLatency)

# ── Deck strip render (verify the per-deck control strip styling via PNG) ───────
add_executable(StemDeckDeckStripRender EXCLUDE_FROM_ALL
    tests/stemdeck_deckstrip_render.cpp
    src/DeckStrip.cpp)
add_dependencies(StemDeckDeckStripRender SattariStemDeck)
target_include_directories(StemDeckDeckStripRender PRIVATE
    src ${CMAKE_CURRENT_BINARY_DIR}/SattariStemDeck_artefacts/JuceLibraryCode)
target_compile_definitions(StemDeckDeckStripRender PUBLIC JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0)
target_link_libraries(StemDeckDeckStripRender
    PRIVATE juce::juce_gui_basics juce::juce_graphics
    PUBLIC  juce::juce_recommended_config_flags ${STEMDECK_TEST_LTO_FLAGS} juce::juce_recommended_warning_flags)

# ── Resampler quality check (linear vs windowed-sinc interpolation) ────────────
# Header-only (Interpolation.h) + juce_audio_basics; no engine deps.
# ── Bundle the ONNX models into the .app / .vst3 Resources ────────────────────
# ModelLocator.h searches: env override -> bundle Resources -> ~/Library install.
# Copying the models in makes a packaged StemDeck self-contained (no manual install),
# but they are large (neural ~353MB + beat ~84MB), so this is OPT-IN and off by
# default to keep dev builds fast:
#     cmake -S plugins/stemdeck -B build/stemdeck -DSTEMDECK_BUNDLE_MODELS=ON
option(STEMDECK_BUNDLE_MODELS "Copy the ONNX models into the app/plugin bundle Resources" OFF)
# Which of them (scripts/release_stemdeck.sh --models). The app runs without any:
# it uses its own signal analysis, or the other stem engine, instead.
set(STEMDECK_BUNDLE_MODEL_FILES "neural-model.onnx;beat-model.onnx;keynet.onnx" CACHE STRING
    "The ONNX models STEMDECK_BUNDLE_MODELS copies")

if(STEMDECK_BUNDLE_MODELS)
    set(_sd_model_dir "${CMAKE_CURRENT_LIST_DIR}/../../models")
    set(_sd_models "")
    set(_sd_models_out neural-model.onnx beat-model.onnx keynet.onnx)   # removed if an earlier build copied them
    foreach(_m IN LISTS STEMDECK_BUNDLE_MODEL_FILES)
        if(NOT _m IN_LIST _sd_models_out)
            message(FATAL_ERROR "StemDeck: unknown or repeated model in STEMDECK_BUNDLE_MODEL_FILES: ${_m}")
        endif()
        list(REMOVE_ITEM _sd_models_out "${_m}")
        if(EXISTS "${_sd_model_dir}/${_m}")
            list(APPEND _sd_models "${_sd_model_dir}/${_m}")
        else()
            message(FATAL_ERROR "StemDeck: model bundling requested but ${_m} is missing from ${_sd_model_dir}. Do not ship an incomplete model bundle.")
        endif()
    endforeach()

    string(REPLACE ";" "," _sd_models_out_arg "${_sd_models_out}")
    if(_sd_models)
        # Standalone .app — Contents/Resources (what ModelLocator checks first). On
        # Windows: Resources beside the .exe, and Contents/Resources in the VST3.
        if(WIN32)
            set(_sd_app_resources "$<TARGET_FILE_DIR:SattariStemDeck_Standalone>/Resources")
        else()
            set(_sd_app_resources "$<TARGET_BUNDLE_CONTENT_DIR:SattariStemDeck_Standalone>/Resources")
        endif()
        add_custom_command(TARGET SattariStemDeck_Standalone POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E make_directory
                    "${_sd_app_resources}"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different ${_sd_models}
                    "${_sd_app_resources}"
            COMMAND ${CMAKE_COMMAND} -DDIR=${_sd_app_resources}
                    "-DFILES=${_sd_models_out_arg}" -P ${CMAKE_CURRENT_LIST_DIR}/cmake/RemoveModels.cmake
            COMMENT "StemDeck: bundling ONNX models into the standalone app")

        foreach(format VST3 AU)
          if(TARGET SattariStemDeck_${format})
            if(WIN32)
                set(_sd_plugin_resources "$<TARGET_FILE_DIR:SattariStemDeck_${format}>/../Resources")
            else()
                set(_sd_plugin_resources "$<TARGET_BUNDLE_CONTENT_DIR:SattariStemDeck_${format}>/Resources")
            endif()
            add_custom_command(TARGET SattariStemDeck_${format} POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E make_directory
                        "${_sd_plugin_resources}"
                COMMAND ${CMAKE_COMMAND} -E copy_if_different ${_sd_models}
                        "${_sd_plugin_resources}"
                COMMAND ${CMAKE_COMMAND} -DDIR=${_sd_plugin_resources}
                        "-DFILES=${_sd_models_out_arg}" -P ${CMAKE_CURRENT_LIST_DIR}/cmake/RemoveModels.cmake
                COMMENT "StemDeck: bundling ONNX models into ${format}")
          endif()
        endforeach()
        message(STATUS "StemDeck: model bundling ENABLED (${_sd_models})")
    endif()
endif()

# ── Mute / solo arbitration contract ───────────────────────────────────────────
add_executable(StemDeckSolo EXCLUDE_FROM_ALL tests/stemdeck_solo.cpp)
add_dependencies(StemDeckSolo SattariStemDeck)
target_include_directories(StemDeckSolo PRIVATE
    src ${CMAKE_CURRENT_BINARY_DIR}/SattariStemDeck_artefacts/JuceLibraryCode)
target_compile_definitions(StemDeckSolo PUBLIC JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0)
target_link_libraries(StemDeckSolo
    PRIVATE juce::juce_audio_basics juce::juce_graphics
    PUBLIC  juce::juce_recommended_config_flags ${STEMDECK_TEST_LTO_FLAGS}
            juce::juce_recommended_warning_flags)
stemdeck_link_tracktion(StemDeckSolo)

# ── MIDI capture contract (what you played -> piano roll) ──────────────────────
add_executable(StemDeckMidiCapture EXCLUDE_FROM_ALL tests/stemdeck_midicapture.cpp)
add_dependencies(StemDeckMidiCapture SattariStemDeck)
target_include_directories(StemDeckMidiCapture PRIVATE
    src ${CMAKE_CURRENT_BINARY_DIR}/SattariStemDeck_artefacts/JuceLibraryCode)
target_compile_definitions(StemDeckMidiCapture PUBLIC JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0)
target_link_libraries(StemDeckMidiCapture
    PRIVATE juce::juce_audio_basics juce::juce_graphics
    PUBLIC  juce::juce_recommended_config_flags ${STEMDECK_TEST_LTO_FLAGS}
            juce::juce_recommended_warning_flags)
stemdeck_link_tracktion(StemDeckMidiCapture)

# ── Plugin delay compensation contract (§3.3) ──────────────────────────────────
add_executable(StemDeckPdc EXCLUDE_FROM_ALL tests/stemdeck_pdc.cpp)
add_dependencies(StemDeckPdc SattariStemDeck)
target_include_directories(StemDeckPdc PRIVATE
    src ${CMAKE_CURRENT_BINARY_DIR}/SattariStemDeck_artefacts/JuceLibraryCode)
target_compile_definitions(StemDeckPdc PUBLIC JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0)
target_link_libraries(StemDeckPdc
    PRIVATE juce::juce_audio_basics juce::juce_graphics
    PUBLIC  juce::juce_recommended_config_flags ${STEMDECK_TEST_LTO_FLAGS}
            juce::juce_recommended_warning_flags)
stemdeck_link_tracktion(StemDeckPdc)

# ── Zero-dropout add/remove-under-playback contract (channel release gate) ─────
add_executable(StemDeckChannelDropout EXCLUDE_FROM_ALL tests/stemdeck_channel_dropout.cpp)
add_dependencies(StemDeckChannelDropout SattariStemDeck)
target_include_directories(StemDeckChannelDropout PRIVATE
    src ${CMAKE_CURRENT_BINARY_DIR}/SattariStemDeck_artefacts/JuceLibraryCode)
target_compile_definitions(StemDeckChannelDropout PUBLIC JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0)
target_link_libraries(StemDeckChannelDropout
    PRIVATE juce::juce_audio_basics juce::juce_graphics
    PUBLIC  juce::juce_recommended_config_flags ${STEMDECK_TEST_LTO_FLAGS}
            juce::juce_recommended_warning_flags)
stemdeck_link_tracktion(StemDeckChannelDropout)

# ── TrackDeckBody render test (Step 3): per-deck render via ChannelBody ─────────
add_executable(StemDeckTrackDeckBody EXCLUDE_FROM_ALL
    tests/stemdeck_trackdeckbody.cpp
    src/BeatSyncEngine.cpp
    src/ChunkedAudioFile.cpp
    src/DeckPlayer.cpp
    src/EQProcessor.cpp
    src/FilterProcessor.cpp
    src/HostGraph.cpp
    src/PlatformSupport.cpp
    src/PluginSandboxClient.cpp
    src/RealTimeStemSeparator.cpp
    src/StemPrint.cpp
    src/TimePitchEngine.cpp
    src/TrackAnalysis.cpp
    src/WarpEngine.cpp)
add_dependencies(StemDeckTrackDeckBody SattariStemDeck)
target_include_directories(StemDeckTrackDeckBody PRIVATE
    src ${CMAKE_CURRENT_BINARY_DIR}/SattariStemDeck_artefacts/JuceLibraryCode)
target_compile_definitions(StemDeckTrackDeckBody PUBLIC JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0
    # StemPrint renders hosted stem inserts through HostGraph (2026-12-12).
    JUCE_PLUGINHOST_AU=1 JUCE_PLUGINHOST_VST3=1 JUCE_PLUGINHOST_LV2=0 JUCE_PLUGINHOST_VST=0
    JUCE_VST3_CAN_REPLACE_VST2=0)
target_link_libraries(StemDeckTrackDeckBody
    PRIVATE juce::juce_audio_utils
    PUBLIC  juce::juce_recommended_config_flags ${STEMDECK_TEST_LTO_FLAGS}
            juce::juce_recommended_warning_flags)
stemdeck_link_tracktion(StemDeckTrackDeckBody)
sattari_enable_rubberband(StemDeckTrackDeckBody SATTARI_STEMDECK_HAS_RUBBERBAND)

# ── Stem knob contract: instant live split, click-free glide, clean engage ─────
add_executable(StemDeckStemKnobs EXCLUDE_FROM_ALL
    tests/stemdeck_stem_knobs.cpp
    src/BeatSyncEngine.cpp
    src/ChunkedAudioFile.cpp
    src/DeckPlayer.cpp
    src/EQProcessor.cpp
    src/FilterProcessor.cpp
    src/HostGraph.cpp
    src/PlatformSupport.cpp
    src/PluginSandboxClient.cpp
    src/RealTimeStemSeparator.cpp
    src/StemPrint.cpp
    src/TimePitchEngine.cpp
    src/TrackAnalysis.cpp
    src/WarpEngine.cpp)
add_dependencies(StemDeckStemKnobs SattariStemDeck)
target_include_directories(StemDeckStemKnobs PRIVATE
    src ${CMAKE_CURRENT_BINARY_DIR}/SattariStemDeck_artefacts/JuceLibraryCode)
target_compile_definitions(StemDeckStemKnobs PUBLIC JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0
    # StemPrint renders hosted stem inserts through HostGraph (2026-12-12).
    JUCE_PLUGINHOST_AU=1 JUCE_PLUGINHOST_VST3=1 JUCE_PLUGINHOST_LV2=0 JUCE_PLUGINHOST_VST=0
    JUCE_VST3_CAN_REPLACE_VST2=0)
target_link_libraries(StemDeckStemKnobs
    PRIVATE juce::juce_audio_utils
    PUBLIC  juce::juce_recommended_config_flags ${STEMDECK_TEST_LTO_FLAGS}
            juce::juce_recommended_warning_flags)
stemdeck_link_tracktion(StemDeckStemKnobs)
sattari_enable_rubberband(StemDeckStemKnobs SATTARI_STEMDECK_HAS_RUBBERBAND)

# ── Channel-architecture scaffolding compile + smoke check (Step 1a) ───────────
add_executable(StemDeckChannelCompile EXCLUDE_FROM_ALL tests/stemdeck_channel_compile.cpp)
add_dependencies(StemDeckChannelCompile SattariStemDeck)
target_include_directories(StemDeckChannelCompile PRIVATE
    src ${CMAKE_CURRENT_BINARY_DIR}/SattariStemDeck_artefacts/JuceLibraryCode)
target_compile_definitions(StemDeckChannelCompile PUBLIC JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0)
target_link_libraries(StemDeckChannelCompile
    PRIVATE juce::juce_audio_basics juce::juce_graphics
    PUBLIC  juce::juce_recommended_config_flags ${STEMDECK_TEST_LTO_FLAGS}
            juce::juce_recommended_warning_flags)
stemdeck_link_tracktion(StemDeckChannelCompile)   # JuceHeader.h pulls tracktion_graph

add_executable(StemDeckResamplerTest
    EXCLUDE_FROM_ALL
        tests/stemdeck_resampler.cpp)
add_dependencies(StemDeckResamplerTest SattariStemDeck)
target_include_directories(StemDeckResamplerTest PRIVATE
    src ${CMAKE_CURRENT_BINARY_DIR}/SattariStemDeck_artefacts/JuceLibraryCode)
target_compile_definitions(StemDeckResamplerTest PUBLIC
    JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0)
target_link_libraries(StemDeckResamplerTest
    PRIVATE juce::juce_audio_basics
    PUBLIC  juce::juce_recommended_config_flags ${STEMDECK_TEST_LTO_FLAGS}
            juce::juce_recommended_warning_flags)

# ── Neural separation smoke test (real audio → 4 stems via ONNX Runtime) ───────
# Exercises the app's exact NeuralStemEngine + ORT path headlessly. Only built
# when ONNX Runtime is present.
if(STEMDECK_ONNX_ENABLED)
    add_executable(StemDeckNeuralSmoke
        EXCLUDE_FROM_ALL
            tests/stemdeck_neural_smoke.cpp
            src/NeuralStemEngine.cpp)

    add_dependencies(StemDeckNeuralSmoke SattariStemDeck)

    target_include_directories(StemDeckNeuralSmoke
        PRIVATE
            src
            ${CMAKE_CURRENT_BINARY_DIR}/SattariStemDeck_artefacts/JuceLibraryCode)
    target_include_directories(StemDeckNeuralSmoke SYSTEM PRIVATE
        ${ONNXRUNTIME_INCLUDE_DIR})

    target_compile_definitions(StemDeckNeuralSmoke
        PUBLIC
            JUCE_WEB_BROWSER=0
            JUCE_USE_CURL=0
            JUCE_PLUGINHOST_AU=1
            JUCE_PLUGINHOST_VST3=1
            JUCE_PLUGINHOST_LV2=0
            JUCE_PLUGINHOST_VST=0
            JUCE_VST3_CAN_REPLACE_VST2=0
        PRIVATE
            SATTARI_STEMDECK_HAS_ONNX=1)

    target_link_libraries(StemDeckNeuralSmoke
        PRIVATE
            juce::juce_audio_utils
            ${ONNXRUNTIME_LIB}
        PUBLIC
            juce::juce_recommended_config_flags
            ${STEMDECK_TEST_LTO_FLAGS}
            juce::juce_recommended_warning_flags)

    stemdeck_link_tracktion(StemDeckNeuralSmoke)

    # ── Deterministic stem-separation cancellation test ────────────────────────
    # NeuralStemEngine::separate() already implements cancellation (shouldCancel +
    # cancelPending()/SetTerminate, mirroring NeuralBeatEngine's pattern) — an
    # audit initially assumed this needed to be BUILT, and found on inspection
    # that it needed to be RUN: it had never actually been exercised. This runs
    # the real model and cancels it mid-flight, on a background thread, with a
    # bounded-latency assertion. Zero-arg (unlike StemDeckNeuralSmoke, which needs
    # a WAV path), so it goes in the automatic contract suite below and skips
    # cleanly when no separation model is installed.
    add_executable(StemDeckStemCancelSmoke
        EXCLUDE_FROM_ALL
            tests/stemdeck_stemcancel_smoke.cpp
            src/NeuralStemEngine.cpp)

    add_dependencies(StemDeckStemCancelSmoke SattariStemDeck)

    target_include_directories(StemDeckStemCancelSmoke
        PRIVATE
            src
            ${CMAKE_CURRENT_BINARY_DIR}/SattariStemDeck_artefacts/JuceLibraryCode)
    target_include_directories(StemDeckStemCancelSmoke SYSTEM PRIVATE
        ${ONNXRUNTIME_INCLUDE_DIR})

    target_compile_definitions(StemDeckStemCancelSmoke
        PUBLIC
            JUCE_WEB_BROWSER=0
            JUCE_USE_CURL=0
            JUCE_PLUGINHOST_AU=1
            JUCE_PLUGINHOST_VST3=1
            JUCE_PLUGINHOST_LV2=0
            JUCE_PLUGINHOST_VST=0
            JUCE_VST3_CAN_REPLACE_VST2=0
        PRIVATE
            SATTARI_STEMDECK_HAS_ONNX=1)

    target_link_libraries(StemDeckStemCancelSmoke
        PRIVATE
            juce::juce_audio_utils
            ${ONNXRUNTIME_LIB}
        PUBLIC
            juce::juce_recommended_config_flags
            ${STEMDECK_TEST_LTO_FLAGS}
            juce::juce_recommended_warning_flags)

    stemdeck_link_tracktion(StemDeckStemCancelSmoke)
endif()

# ── CTest contract suite ──────────────────────────────────────────────────────
# Keep the render fixtures and corpus/live-I/O tools opt-in: they need output
# paths, real media, or hardware. The tests below are deterministic, zero-arg
# contracts and can be run uniformly by local builds and CI.
if(BUILD_TESTING)
    set(STEMDECK_CONTRACT_TESTS
        StemDeckArchitectureContract
        StemDeckSyncAudio
        StemDeckBeatDetectTest
        StemDeckBeatGridDecoderTest
        StemDeckRollingIntent
        StemDeckKeyDetectTest
        StemDeckAutomixTest
        StemDeckPerformanceFeatures
        StemDeckWorkflowPanels
        StemDeckAnalysisCacheTest
        StemDeckLongAudioTest
        StemDeckSessionTest
        StemDeckCaptureTest
        StemDeckRenderTest
        StemDeckRendererTest
        StemDeckTempoReexport
        StemDeckTempoExportJob
        StemDeckMixdownAlignment
        StemDeckHotChannelTake
        StemDeckExportTest
        StemDeckLoudnessTest
        StemDeckStructureTest
        StemDeckLayout
        StemDeckArrangementEditing
        StemDeckStemPrint
        StemDeckBlocks
        StemDeckStemFx
        StemDeckStemPitch
        StemDeckKeyLockTest
        StemDeckReplayHash
        StemDeckSessionClips
        StemDeckIntentClock
        StemDeckRecordingHealth
        StemDeckChannelIdentity
        StemDeckDispatch
        StemDeckRollingDispatch
        StemDeckEventStream
        StemDeckRtSafety
        StemDeckMultiInstance
        StemDeckLoadLatency
        StemDeckSolo
        StemDeckMidiCapture
        StemDeckPdc
        StemDeckChannelDropout
        StemDeckTrackDeckBody
        StemDeckStemKnobs
        StemDeckKeyMatch
        StemDeckChannelCompile
        StemDeckResamplerTest
        StemDeckNeuralBeatSmoke
        StemDeckNeuralKeySmoke
        StemDeckStemCancelSmoke)

    foreach(_sd_test IN LISTS STEMDECK_CONTRACT_TESTS)
        if(TARGET ${_sd_test})
            add_test(NAME ${_sd_test} COMMAND $<TARGET_FILE:${_sd_test}>)
            # StemDeckStemCancelSmoke runs the real ~370MB separation model,
            # CPU-bound, four times (including a 30s waits-for-progress step) —
            # 120s is tight for that specific test even though it's generous for
            # every other zero-arg contract, so it alone gets more room.
            # StemDeckStemPrint prints four takes, one through a real VST3 when one is
            # installed: about 90 s on a quiet Mac, 181 s at load ~100 (2026-12-12).
            if(_sd_test STREQUAL "StemDeckStemPrint")
                set_tests_properties(${_sd_test} PROPERTIES LABELS "stemdeck;contract" TIMEOUT 600)
            elseif(_sd_test STREQUAL "StemDeckStemCancelSmoke"
               OR _sd_test STREQUAL "StemDeckNeuralBeatSmoke")
                set_tests_properties(${_sd_test} PROPERTIES LABELS "stemdeck;contract" TIMEOUT 300)
            else()
                set_tests_properties(${_sd_test} PROPERTIES LABELS "stemdeck;contract" TIMEOUT 120)
            endif()
            # This contract intentionally measures cold loading of a five-minute
            # asset. Running it beside the neural model stress tests measures CPU
            # contention rather than the load path and creates a false failure.
            # Timing and large-model inference must measure the product, not
            # scheduler contention from another 370 MB model or render contract.
            # RUN_SERIAL keeps the complete gate deterministic on normal laptops.
            if(_sd_test STREQUAL "StemDeckLoadLatency"
               OR _sd_test STREQUAL "StemDeckRecordingHealth"
               OR _sd_test STREQUAL "StemDeckNeuralBeatSmoke"
               OR _sd_test STREQUAL "StemDeckNeuralKeySmoke"
               OR _sd_test STREQUAL "StemDeckStemCancelSmoke")
                set_tests_properties(${_sd_test} PROPERTIES RUN_SERIAL TRUE)
            endif()
        endif()
    endforeach()

    if(TARGET StemDeckLoadLatency)
        add_test(NAME StemDeckAutoStemLoad
                 COMMAND $<TARGET_FILE:StemDeckLoadLatency> --auto-stems)
        # Orchestration uses a deterministic local separator fixture. Keep real
        # model inference out of this contract and the cold-load timing gate.
        set_tests_properties(StemDeckAutoStemLoad StemDeckLoadLatency PROPERTIES
            ENVIRONMENT "SATTARI_STEMDECK_NEURAL_MODEL=${CMAKE_CURRENT_BINARY_DIR}/missing-test-model.onnx;SATTARI_STEMDECK_BEAT_MODEL=${CMAKE_CURRENT_BINARY_DIR}/missing-test-model.onnx;SATTARI_STEMDECK_KEY_MODEL=${CMAKE_CURRENT_BINARY_DIR}/missing-test-model.onnx")
        set_tests_properties(StemDeckAutoStemLoad PROPERTIES
            LABELS "stemdeck;contract" TIMEOUT 120 RUN_SERIAL TRUE)
    endif()

    # The Arrange screen end to end: perform a take, let it split into stems, check it
    # plays back as performed, then press the screen's own buttons. Run at the normal
    # and the smallest window, because the small one is where controls collide.
    if(TARGET StemDeckEditorRender)
        add_test(NAME StemDeckBlocksArrange
                 COMMAND $<TARGET_FILE:StemDeckEditorRender> ${CMAKE_CURRENT_BINARY_DIR}/blocks-arrange.png 1280 800 4 0 0 1 arranger 0 blocks-arrange)
        add_test(NAME StemDeckBlocksArrangeSmall
                 COMMAND $<TARGET_FILE:StemDeckEditorRender> ${CMAKE_CURRENT_BINARY_DIR}/blocks-arrange-small.png 1024 630 4 0 0 1 arranger 0 blocks-arrange)
        # Perform, the channel page and the mixer, the same way: tempo, key, beat counter
        # and crossfader against tracks with a known beat, at both window sizes.
        foreach(screen IN ITEMS "performance blocks" "performance channel" "performance detail"
                            "performance master-dock" "performance master-output" "mixer mixer")
            separate_arguments(parts UNIX_COMMAND "${screen}")
            list(GET parts 0 surface)
            list(GET parts 1 scenario)
            foreach(size IN ITEMS "1280 800" "1024 630")
                separate_arguments(wh UNIX_COMMAND "${size}")
                list(GET wh 0 w)
                add_test(NAME StemDeckBlocks_${scenario}_${w}
                         COMMAND $<TARGET_FILE:StemDeckEditorRender> ${CMAKE_CURRENT_BINARY_DIR}/blocks-${scenario}-${w}.png ${wh} 4 0 0 1 ${surface} 0 ${scenario})
                set_tests_properties(StemDeckBlocks_${scenario}_${w} PROPERTIES
                    LABELS "stemdeck;contract" TIMEOUT 240 RUN_SERIAL TRUE)
            endforeach()
        endforeach()
        # "Keep 2 min" in the header: on screen, pressed, and the take lands in Arrange.
        foreach(size IN ITEMS "1280 800" "1024 630")
            separate_arguments(wh UNIX_COMMAND "${size}")
            list(GET wh 0 w)
            add_test(NAME StemDeckKeepButton_${w}
                     COMMAND $<TARGET_FILE:StemDeckEditorRender> ${CMAKE_CURRENT_BINARY_DIR}/keep-${w}.png ${wh} 4 0 0 1 performance 0 keep-perform)
            set_tests_properties(StemDeckKeepButton_${w} PROPERTIES LABELS "stemdeck;contract" TIMEOUT 240 RUN_SERIAL TRUE)
        endforeach()
        # Whole channels (no stems): the crossfader, mute and solo reach Arrange, and
        # the fader is read as the fader.
        add_test(NAME StemDeckChannelArrange
                 COMMAND $<TARGET_FILE:StemDeckEditorRender> ${CMAKE_CURRENT_BINARY_DIR}/channel-arrange.png 1280 800 4 0 0 1 arranger 0 channel-arrange)
        # Mic and MIDI channels open their Blocks page; controls are captured.
        foreach(kind IN ITEMS input midi)
            foreach(size IN ITEMS "1280 800" "1024 630")
                separate_arguments(wh UNIX_COMMAND "${size}")
                list(GET wh 0 w)
                add_test(NAME StemDeckSource_${kind}_${w}
                         COMMAND $<TARGET_FILE:StemDeckEditorRender> ${CMAKE_CURRENT_BINARY_DIR}/source-${kind}-${w}.png ${wh} 2 1 0 1 performance 0 source-${kind})
                set_tests_properties(StemDeckSource_${kind}_${w} PROPERTIES LABELS "stemdeck;contract" TIMEOUT 240 RUN_SERIAL TRUE)
            endforeach()
        endforeach()
        # 264 s alone for the 1024 arrange at load ~160 (2026-12-12); 480 timed out in a -j2 run.
        set_tests_properties(StemDeckBlocksArrange StemDeckBlocksArrangeSmall StemDeckChannelArrange PROPERTIES
            LABELS "stemdeck;contract" TIMEOUT 900 RUN_SERIAL TRUE)
    endif()

    # The corpus gate itself needs private audio and stays opt-in, but its
    # generated-fixture DETECTOR carries a claim ("real music only") and must stay
    # falsifiable, so its self-test runs with the ordinary contracts. It caught a
    # real defect the first time it ran — the detector was passing this repo's own
    # sine fixture — which is exactly why it is wired here and not run by hand.
    if(TARGET StemDeckCorpusGate)
        add_test(NAME StemDeckCorpusSelfTest
                 COMMAND $<TARGET_FILE:StemDeckCorpusGate> --selftest)
        set_tests_properties(StemDeckCorpusSelfTest PROPERTIES
            LABELS "stemdeck;contract"
            TIMEOUT 120)
    endif()

    # StemDeckCorpusGate is EXCLUDE_FROM_ALL and not a contract itself, but its
    # --selftest IS registered above, so the suite has to build the binary or that
    # test cannot run.
    # Some contracts are feature-gated (for example the ONNX cancellation smoke
    # test). Depending on the raw name list makes the aggregate target impossible
    # to build whenever that feature is disabled. Mirror the TARGET guard used by
    # add_test above so the ordinary DSP fallback build remains fully testable.
    set(STEMDECK_CONTRACT_SUITE_DEPS)
    foreach(_sd_test IN LISTS STEMDECK_CONTRACT_TESTS)
        if(TARGET ${_sd_test})
            list(APPEND STEMDECK_CONTRACT_SUITE_DEPS ${_sd_test})
        endif()
    endforeach()
    if(TARGET StemDeckEditorRender)
        list(APPEND STEMDECK_CONTRACT_SUITE_DEPS StemDeckEditorRender)
    endif()
    if(TARGET StemDeckCorpusGate)
        list(APPEND STEMDECK_CONTRACT_SUITE_DEPS StemDeckCorpusGate)
    endif()
    list(APPEND STEMDECK_CONTRACT_SUITE_DEPS StemDeckLibraryImport StemDeckLibraryStore)
    # The plug-in file itself, loaded the way a DAW loads it.
    if(TARGET SattariStemDeck_VST3)
        add_test(NAME StemDeckPluginCheck COMMAND StemDeckPluginCheck
                 "$<GENEX_EVAL:$<TARGET_PROPERTY:SattariStemDeck_VST3,JUCE_PLUGIN_ARTEFACT_FILE>>")
        set_tests_properties(StemDeckPluginCheck PROPERTIES
            LABELS "stemdeck;contract" TIMEOUT 240 RUN_SERIAL TRUE)
        list(APPEND STEMDECK_CONTRACT_SUITE_DEPS StemDeckPluginCheck SattariStemDeck_VST3)
    endif()
    add_custom_target(StemDeckContractSuite
        DEPENDS ${STEMDECK_CONTRACT_SUITE_DEPS}
        COMMENT "Building the deterministic StemDeck contract suite")
endif()

# Neural refinement held back while a deck plays or a take is captured, applied at
# the next stop, and pinned on replay (refineAnalysisAsync -> applyWaitingDeckAnalyses).
add_executable(StemDeckAnalysisHold EXCLUDE_FROM_ALL tests/stemdeck_analysis_hold.cpp)
target_include_directories(StemDeckAnalysisHold PRIVATE
    src ${CMAKE_CURRENT_BINARY_DIR}/SattariStemDeck_artefacts/JuceLibraryCode)
target_compile_definitions(StemDeckAnalysisHold PUBLIC
    JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0
    JUCE_MODAL_LOOPS_PERMITTED=1)
target_link_libraries(StemDeckAnalysisHold
    PRIVATE SattariStemDeck
    PUBLIC  juce::juce_recommended_config_flags juce::juce_recommended_warning_flags)
stemdeck_link_tracktion(StemDeckAnalysisHold)
sattari_enable_rubberband(StemDeckAnalysisHold SATTARI_STEMDECK_HAS_RUBBERBAND)
stemdeck_enable_onnx(StemDeckAnalysisHold)
if(BUILD_TESTING)
    add_test(NAME StemDeckAnalysisHold COMMAND StemDeckAnalysisHold)
    set_tests_properties(StemDeckAnalysisHold PROPERTIES
        LABELS "stemdeck;contract" TIMEOUT 300 RUN_SERIAL TRUE)
    if(TARGET StemDeckContractSuite)
        add_dependencies(StemDeckContractSuite StemDeckAnalysisHold)
    endif()
endif()

# Always-on capture, slice 2b: the real processor keeps the moves made between takes,
# and a take is the same stream with rolling on or off.
add_executable(StemDeckRollingCapture EXCLUDE_FROM_ALL tests/stemdeck_rolling_capture.cpp)
target_include_directories(StemDeckRollingCapture PRIVATE
    src ${CMAKE_CURRENT_BINARY_DIR}/SattariStemDeck_artefacts/JuceLibraryCode)
target_compile_definitions(StemDeckRollingCapture PUBLIC
    JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0
    JUCE_MODAL_LOOPS_PERMITTED=1)
target_link_libraries(StemDeckRollingCapture
    PRIVATE SattariStemDeck
    PUBLIC  juce::juce_recommended_config_flags juce::juce_recommended_warning_flags)
stemdeck_link_tracktion(StemDeckRollingCapture)
sattari_enable_rubberband(StemDeckRollingCapture SATTARI_STEMDECK_HAS_RUBBERBAND)
stemdeck_enable_onnx(StemDeckRollingCapture)
if(BUILD_TESTING)
    add_test(NAME StemDeckRollingCapture COMMAND StemDeckRollingCapture)
    set_tests_properties(StemDeckRollingCapture PROPERTIES
        LABELS "stemdeck;contract" TIMEOUT 300 RUN_SERIAL TRUE)
    if(TARGET StemDeckContractSuite)
        add_dependencies(StemDeckContractSuite StemDeckRollingCapture)
    endif()
endif()

# Tempo link: the follower on made-up time, then the processor with a real peer in this
# process, and a take on the link replayed without it. It compiles its own TempoLink.cpp
# against a copy of ONE Link header with a private multicast address and port, so a test
# run never joins (and never changes the tempo of) whatever is really on the network.
if(STEMDECK_TEMPO_LINK)
    file(READ "${_sd_link}/include/ableton/discovery/IpInterface.hpp" _sd_link_ip)
    set(_sd_link_private "${_sd_link_ip}")
    string(REPLACE "224.76.78.75\"), 20808" "239.255.83.68\"), 20877" _sd_link_private "${_sd_link_private}")
    string(REPLACE "ff12::8080%" "ff12::5344%" _sd_link_private "${_sd_link_private}")
    string(REPLACE "scopeId)), 20808" "scopeId)), 20877" _sd_link_private "${_sd_link_private}")
    if(_sd_link_private MATCHES "20808|224\\.76")
        message(FATAL_ERROR "The tempo link test would use Link's real network address; fix the replacements above.")
    endif()
    file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/link-private/ableton/discovery/IpInterface.hpp" "${_sd_link_private}")
    add_executable(StemDeckTempoLink EXCLUDE_FROM_ALL tests/stemdeck_tempo_link.cpp src/TempoLink.cpp)
    target_include_directories(StemDeckTempoLink BEFORE PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/link-private)
    target_include_directories(StemDeckTempoLink PRIVATE
        src ${CMAKE_CURRENT_BINARY_DIR}/SattariStemDeck_artefacts/JuceLibraryCode)
    target_compile_definitions(StemDeckTempoLink
        PRIVATE STEMDECK_HAS_LINK=1
        PUBLIC JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_MODAL_LOOPS_PERMITTED=1)
    target_link_libraries(StemDeckTempoLink
        PRIVATE SattariStemDeck Ableton::Link
        PUBLIC  juce::juce_recommended_config_flags juce::juce_recommended_warning_flags)
    stemdeck_link_tracktion(StemDeckTempoLink)
    sattari_enable_rubberband(StemDeckTempoLink SATTARI_STEMDECK_HAS_RUBBERBAND)
    stemdeck_enable_onnx(StemDeckTempoLink)
    if(BUILD_TESTING)
        add_test(NAME StemDeckTempoLink COMMAND StemDeckTempoLink)
        set_tests_properties(StemDeckTempoLink PROPERTIES
            LABELS "stemdeck;contract" TIMEOUT 300 RUN_SERIAL TRUE SKIP_RETURN_CODE 77)
        if(TARGET StemDeckContractSuite)
            add_dependencies(StemDeckContractSuite StemDeckTempoLink)
        endif()
    endif()
endif()

# Always-on capture, slices 3 and 5: a window kept after the fact is the take that
# Record would have made, sample for sample (files, log and stem prints).
add_executable(StemDeckRollingKeep EXCLUDE_FROM_ALL tests/stemdeck_rolling_keep.cpp)
target_include_directories(StemDeckRollingKeep PRIVATE
    src ${CMAKE_CURRENT_BINARY_DIR}/SattariStemDeck_artefacts/JuceLibraryCode)
target_compile_definitions(StemDeckRollingKeep PUBLIC
    JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0
    JUCE_MODAL_LOOPS_PERMITTED=1)
target_link_libraries(StemDeckRollingKeep
    PRIVATE SattariStemDeck
    PUBLIC  juce::juce_recommended_config_flags juce::juce_recommended_warning_flags)
stemdeck_link_tracktion(StemDeckRollingKeep)
sattari_enable_rubberband(StemDeckRollingKeep SATTARI_STEMDECK_HAS_RUBBERBAND)
stemdeck_enable_onnx(StemDeckRollingKeep)
if(BUILD_TESTING)
    add_test(NAME StemDeckRollingKeep COMMAND StemDeckRollingKeep)
    set_tests_properties(StemDeckRollingKeep PROPERTIES
        LABELS "stemdeck;contract" TIMEOUT 300 RUN_SERIAL TRUE)
    if(TARGET StemDeckContractSuite)
        add_dependencies(StemDeckContractSuite StemDeckRollingKeep)
    endif()
endif()

# Separation quality on real multitrack stems (MUSDB18-HQ layout). Manual tool,
# not in ctest: it needs the songs and runs for hours. See the file header.
add_executable(StemDeckSeparationCheck EXCLUDE_FROM_ALL
    tests/stemdeck_separation_check.cpp)
target_include_directories(StemDeckSeparationCheck PRIVATE
    src ${CMAKE_CURRENT_BINARY_DIR}/SattariStemDeck_artefacts/JuceLibraryCode)
target_compile_definitions(StemDeckSeparationCheck PUBLIC
    JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0)
target_link_libraries(StemDeckSeparationCheck
    PRIVATE SattariStemDeck
    PUBLIC juce::juce_recommended_config_flags juce::juce_recommended_warning_flags)
stemdeck_link_tracktion(StemDeckSeparationCheck)
sattari_enable_rubberband(StemDeckSeparationCheck SATTARI_STEMDECK_HAS_RUBBERBAND)
stemdeck_enable_onnx(StemDeckSeparationCheck)

# Export loudness through the app's export job: aimed at a LUFS target, true peak
# under the ceiling, not shifted by the limiter's lookahead. Generated material.
add_executable(StemDeckExportLoudness EXCLUDE_FROM_ALL tests/stemdeck_export_loudness.cpp)
target_include_directories(StemDeckExportLoudness PRIVATE
    src ${CMAKE_CURRENT_BINARY_DIR}/SattariStemDeck_artefacts/JuceLibraryCode)
target_compile_definitions(StemDeckExportLoudness PUBLIC
    JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0)
target_link_libraries(StemDeckExportLoudness
    PRIVATE SattariStemDeck
    PUBLIC  juce::juce_recommended_config_flags juce::juce_recommended_warning_flags)
stemdeck_link_tracktion(StemDeckExportLoudness)
sattari_enable_rubberband(StemDeckExportLoudness SATTARI_STEMDECK_HAS_RUBBERBAND)
stemdeck_enable_onnx(StemDeckExportLoudness)
if(BUILD_TESTING)
    add_test(NAME StemDeckExportLoudness COMMAND StemDeckExportLoudness)
    set_tests_properties(StemDeckExportLoudness PROPERTIES
        LABELS "stemdeck;contract" TIMEOUT 300)
    if(TARGET StemDeckContractSuite)
        add_dependencies(StemDeckContractSuite StemDeckExportLoudness)
    endif()
endif()
# The "new grid" chip on a Blocks channel: shown while a newer beat grid waits, a tap
# applies it, and mid-take the tap is refused and the bar says why. Both window sizes.
if(BUILD_TESTING AND TARGET StemDeckEditorRender)
    foreach(size IN ITEMS "1280 800" "1680 1050")
        separate_arguments(wh UNIX_COMMAND "${size}")
        list(GET wh 0 w)
        add_test(NAME StemDeckBlocks_grid-chip_${w}
                 COMMAND $<TARGET_FILE:StemDeckEditorRender> ${CMAKE_CURRENT_BINARY_DIR}/blocks-grid-chip-${w}.png ${wh} 4 0 0 1 performance 0 blocks-grid)
        set_tests_properties(StemDeckBlocks_grid-chip_${w} PROPERTIES
            LABELS "stemdeck;contract" TIMEOUT 900 RUN_SERIAL TRUE)
    endforeach()
endif()

# ── The Perform surface and mixer: zoomed waveform, section markers, channel meters, every
# mixer move in a take. With --measure it opens a window and reports paint times by hand.
add_executable(StemDeckPerformSurface EXCLUDE_FROM_ALL tests/stemdeck_perform_surface.cpp)
target_include_directories(StemDeckPerformSurface PRIVATE
    src ${CMAKE_CURRENT_BINARY_DIR}/SattariStemDeck_artefacts/JuceLibraryCode)
target_compile_definitions(StemDeckPerformSurface PUBLIC
    JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_MODAL_LOOPS_PERMITTED=1)
target_link_libraries(StemDeckPerformSurface
    PRIVATE SattariStemDeck
    PUBLIC  juce::juce_recommended_config_flags ${STEMDECK_TEST_LTO_FLAGS}
            juce::juce_recommended_warning_flags)
stemdeck_link_tracktion(StemDeckPerformSurface)
sattari_enable_rubberband(StemDeckPerformSurface SATTARI_STEMDECK_HAS_RUBBERBAND)
stemdeck_enable_onnx(StemDeckPerformSurface)
if(BUILD_TESTING)
    add_test(NAME StemDeckPerformSurface COMMAND $<TARGET_FILE:StemDeckPerformSurface>)
    set_tests_properties(StemDeckPerformSurface PROPERTIES
        LABELS "stemdeck;contract" TIMEOUT 300 RUN_SERIAL TRUE)
    if(TARGET StemDeckContractSuite)
        add_dependencies(StemDeckContractSuite StemDeckPerformSurface)
    endif()
endif()

# The Tier-1 demo end to end on two REAL songs (perform, record, print stems, Arrange
# edits, export at 124 and 128 BPM). Run by hand, not in ctest: it needs the songs
# (validation/fmak/corpus/audio) and neural separation. See the tool's header.
add_executable(StemDeckDemoCheck EXCLUDE_FROM_ALL tests/stemdeck_demo_check.cpp)
target_include_directories(StemDeckDemoCheck PRIVATE
    src ${CMAKE_CURRENT_BINARY_DIR}/SattariStemDeck_artefacts/JuceLibraryCode)
target_compile_definitions(StemDeckDemoCheck PUBLIC
    JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_MODAL_LOOPS_PERMITTED=1)
target_link_libraries(StemDeckDemoCheck
    PRIVATE SattariStemDeck
    PUBLIC  juce::juce_recommended_config_flags juce::juce_recommended_warning_flags)
stemdeck_link_tracktion(StemDeckDemoCheck)
sattari_enable_rubberband(StemDeckDemoCheck SATTARI_STEMDECK_HAS_RUBBERBAND)
stemdeck_enable_onnx(StemDeckDemoCheck)
# The app bundles the Core ML model; a bare tool has to be told where it is, or it
# silently runs the ONNX separator instead.
if(STEMDECK_NATIVE_COREML AND TARGET SattariStemDeck_NativeModel)
    add_dependencies(StemDeckDemoCheck SattariStemDeck_NativeModel)
    target_compile_definitions(StemDeckDemoCheck PRIVATE
        STEMDECK_TEST_COREML_MODEL="${CMAKE_CURRENT_BINARY_DIR}/native-model-macOS/scnet_coreml.mlmodelc")
endif()

# The owner's own test end to end on two REAL songs (FMAK 123563 + 115680), through the
# app's buttons: drop, Line up, Match key, a take with drums off live, Arrange (move,
# split, delete, row level and pitch), export, each graded on the exported files.
# Long (it separates both songs); skipped (77) where the songs are not on disk.
add_executable(StemDeckUserFlow EXCLUDE_FROM_ALL tests/stemdeck_user_flow.cpp)
target_include_directories(StemDeckUserFlow PRIVATE
    src ${CMAKE_CURRENT_BINARY_DIR}/SattariStemDeck_artefacts/JuceLibraryCode)
target_compile_definitions(StemDeckUserFlow PUBLIC
    JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_MODAL_LOOPS_PERMITTED=1)
target_link_libraries(StemDeckUserFlow
    PRIVATE SattariStemDeck
    PUBLIC  juce::juce_recommended_config_flags juce::juce_recommended_warning_flags)
stemdeck_link_tracktion(StemDeckUserFlow)
sattari_enable_rubberband(StemDeckUserFlow SATTARI_STEMDECK_HAS_RUBBERBAND)
stemdeck_enable_onnx(StemDeckUserFlow)
if(STEMDECK_NATIVE_COREML AND TARGET SattariStemDeck_NativeModel)
    add_dependencies(StemDeckUserFlow SattariStemDeck_NativeModel)
    target_compile_definitions(StemDeckUserFlow PRIVATE
        STEMDECK_TEST_COREML_MODEL="${CMAKE_CURRENT_BINARY_DIR}/native-model-macOS/scnet_coreml.mlmodelc")
endif()
add_test(NAME StemDeckUserFlow COMMAND StemDeckUserFlow)
set_tests_properties(StemDeckUserFlow PROPERTIES
    LABELS "stemdeck;realsongs" TIMEOUT 7200 RUN_SERIAL TRUE SKIP_RETURN_CODE 77)

# The master leaves late (master-chain plug-ins + limiter lookahead): the recorded
# master still lines up with the channel files, and the headphone cue is held back
# to stay in time with the master. Generated material.
add_executable(StemDeckMasterAlignment EXCLUDE_FROM_ALL tests/stemdeck_master_alignment.cpp)
target_include_directories(StemDeckMasterAlignment PRIVATE
    src ${CMAKE_CURRENT_BINARY_DIR}/SattariStemDeck_artefacts/JuceLibraryCode)
target_compile_definitions(StemDeckMasterAlignment PUBLIC
    JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0)
target_link_libraries(StemDeckMasterAlignment
    PRIVATE SattariStemDeck
    PUBLIC  juce::juce_recommended_config_flags juce::juce_recommended_warning_flags)
stemdeck_link_tracktion(StemDeckMasterAlignment)
sattari_enable_rubberband(StemDeckMasterAlignment SATTARI_STEMDECK_HAS_RUBBERBAND)
stemdeck_enable_onnx(StemDeckMasterAlignment)
if(BUILD_TESTING)
    add_test(NAME StemDeckMasterAlignment COMMAND StemDeckMasterAlignment)
    set_tests_properties(StemDeckMasterAlignment PROPERTIES
        LABELS "stemdeck;contract" TIMEOUT 300)
    if(TARGET StemDeckContractSuite)
        add_dependencies(StemDeckContractSuite StemDeckMasterAlignment)
    endif()
endif()

# Native Core ML (SCNet) stems through the desktop processor: time to neural stems,
# hot cues in the order, teardown mid-separation, fallback to ONNX. Manual, not in
# ctest: needs a real song (argv[1]) and a -DSTEMDECK_NATIVE_COREML=ON build.
add_executable(StemDeckNativeStems EXCLUDE_FROM_ALL tests/stemdeck_native_stems.cpp)
target_include_directories(StemDeckNativeStems PRIVATE
    src ${CMAKE_CURRENT_BINARY_DIR}/SattariStemDeck_artefacts/JuceLibraryCode)
target_compile_definitions(StemDeckNativeStems PUBLIC
    JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_MODAL_LOOPS_PERMITTED=1)
target_link_libraries(StemDeckNativeStems
    PRIVATE SattariStemDeck
    PUBLIC  juce::juce_recommended_config_flags juce::juce_recommended_warning_flags)
stemdeck_link_tracktion(StemDeckNativeStems)
sattari_enable_rubberband(StemDeckNativeStems SATTARI_STEMDECK_HAS_RUBBERBAND)
stemdeck_enable_onnx(StemDeckNativeStems)
if(STEMDECK_NATIVE_COREML AND TARGET SattariStemDeck_NativeModel)
    add_dependencies(StemDeckNativeStems SattariStemDeck_NativeModel)
    target_compile_definitions(StemDeckNativeStems PRIVATE
        STEMDECK_TEST_COREML_MODEL="${CMAKE_CURRENT_BINARY_DIR}/native-model-macOS/scnet_coreml.mlmodelc")
endif()

# A synced channel lands on the project grid whenever Play is pressed, however long
# after it was cued, and stays there (DeckPlayer seek consume + BeatSyncEngine phase).
add_executable(StemDeckSyncedPlay EXCLUDE_FROM_ALL tests/stemdeck_synced_play.cpp)
target_include_directories(StemDeckSyncedPlay PRIVATE
    src ${CMAKE_CURRENT_BINARY_DIR}/SattariStemDeck_artefacts/JuceLibraryCode)
target_compile_definitions(StemDeckSyncedPlay PUBLIC
    JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_MODAL_LOOPS_PERMITTED=1)
target_link_libraries(StemDeckSyncedPlay
    PRIVATE SattariStemDeck
    PUBLIC  juce::juce_recommended_config_flags juce::juce_recommended_warning_flags)
stemdeck_link_tracktion(StemDeckSyncedPlay)
sattari_enable_rubberband(StemDeckSyncedPlay SATTARI_STEMDECK_HAS_RUBBERBAND)
stemdeck_enable_onnx(StemDeckSyncedPlay)
if(BUILD_TESTING)
    add_test(NAME StemDeckSyncedPlay COMMAND StemDeckSyncedPlay)
    set_tests_properties(StemDeckSyncedPlay PROPERTIES
        LABELS "stemdeck;contract" TIMEOUT 600 RUN_SERIAL TRUE)
    if(TARGET StemDeckContractSuite)
        add_dependencies(StemDeckContractSuite StemDeckSyncedPlay)
    endif()
endif()

# The app with an AI model left out of the copy (release_stemdeck.sh --models): no crash,
# no silent stems, and the screen says what is not available. Generated material.
add_executable(StemDeckMissingModels EXCLUDE_FROM_ALL tests/stemdeck_missing_models.cpp)
target_include_directories(StemDeckMissingModels PRIVATE
    src ${CMAKE_CURRENT_BINARY_DIR}/SattariStemDeck_artefacts/JuceLibraryCode)
target_compile_definitions(StemDeckMissingModels PUBLIC
    JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_MODAL_LOOPS_PERMITTED=1
    STEMDECK_TEST_MODELS_DIR="${CMAKE_CURRENT_LIST_DIR}/../../models")
target_link_libraries(StemDeckMissingModels
    PRIVATE SattariStemDeck
    PUBLIC  juce::juce_recommended_config_flags juce::juce_recommended_warning_flags)
stemdeck_link_tracktion(StemDeckMissingModels)
sattari_enable_rubberband(StemDeckMissingModels SATTARI_STEMDECK_HAS_RUBBERBAND)
stemdeck_enable_onnx(StemDeckMissingModels)
if(STEMDECK_NATIVE_COREML AND TARGET SattariStemDeck_NativeModel)
    add_dependencies(StemDeckMissingModels SattariStemDeck_NativeModel)
    target_compile_definitions(StemDeckMissingModels PRIVATE
        STEMDECK_TEST_COREML_MODEL="${CMAKE_CURRENT_BINARY_DIR}/native-model-macOS/scnet_coreml.mlmodelc")
endif()
if(BUILD_TESTING)
    # The four release choices of docs/release/MODEL-LICENCES.md on a new Mac and on an
    # old one (Intel or macOS 13: no Core ML stems), then beat and scnet left out alone.
    foreach(case IN ITEMS
            a_new:none a_old:old b_new:demucs b_old:old,demucs c_new:demucs,key c_old:old,demucs,key
            d_new:demucs,scnet,beat,key d_old:old,demucs,scnet,beat,key no_beat:old,beat no_scnet:scnet busy:demucs,busy
            locked:demucs,locked fingerprint:fingerprint bundled:bundled plugin:plugin)
        string(REPLACE ":" ";" pair "${case}")
        list(GET pair 0 case)
        list(GET pair 1 left_out)
        add_test(NAME StemDeckMissingModels_${case} COMMAND StemDeckMissingModels "${left_out}")
        set_tests_properties(StemDeckMissingModels_${case} PROPERTIES
            LABELS "stemdeck;contract" TIMEOUT 600 RUN_SERIAL TRUE SKIP_RETURN_CODE 77)
    endforeach()
    if(TARGET StemDeckContractSuite)
        add_dependencies(StemDeckContractSuite StemDeckMissingModels)
    endif()
endif()

# Takes recorded before synced tracks landed on the grid (2026-12-17) still play as they
# were heard: streams and block hashes made by the code of commit 239424f, replayed here.
# Generated click track. Remaking the fixture needs that commit (see the test's header).
add_executable(StemDeckOldTakes EXCLUDE_FROM_ALL tests/stemdeck_old_takes.cpp)
target_include_directories(StemDeckOldTakes PRIVATE
    src ${CMAKE_CURRENT_BINARY_DIR}/SattariStemDeck_artefacts/JuceLibraryCode)
target_compile_definitions(StemDeckOldTakes PUBLIC
    JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_MODAL_LOOPS_PERMITTED=1)
target_link_libraries(StemDeckOldTakes
    PRIVATE SattariStemDeck
    PUBLIC  juce::juce_recommended_config_flags juce::juce_recommended_warning_flags)
stemdeck_link_tracktion(StemDeckOldTakes)
sattari_enable_rubberband(StemDeckOldTakes SATTARI_STEMDECK_HAS_RUBBERBAND)
stemdeck_enable_onnx(StemDeckOldTakes)
if(BUILD_TESTING)
    add_test(NAME StemDeckOldTakes COMMAND StemDeckOldTakes check
        ${CMAKE_CURRENT_LIST_DIR}/tests/fixtures/old-takes)
    set_tests_properties(StemDeckOldTakes PROPERTIES
        LABELS "stemdeck;contract" TIMEOUT 900 RUN_SERIAL TRUE)
    add_test(NAME StemDeckOldTakes_6de08af COMMAND StemDeckOldTakes check
        ${CMAKE_CURRENT_LIST_DIR}/tests/fixtures/old-takes-6de08af)
    set_tests_properties(StemDeckOldTakes_6de08af PROPERTIES
        LABELS "stemdeck;contract" TIMEOUT 900 RUN_SERIAL TRUE)
    # Beat-grid moves made during a take, live against their own replay.
    add_test(NAME StemDeckGridMoves COMMAND StemDeckOldTakes live .)
    set_tests_properties(StemDeckGridMoves PROPERTIES LABELS "stemdeck;contract" TIMEOUT 600)
    if(TARGET StemDeckContractSuite)
        add_dependencies(StemDeckContractSuite StemDeckOldTakes)
    endif()
endif()

# Moves that could sound a block before their stamp (hosted inserts, session clips, a
# song loaded mid-take) now sound at it. Generated audio.
add_executable(StemDeckExactCapture EXCLUDE_FROM_ALL tests/stemdeck_exact_capture.cpp)
target_include_directories(StemDeckExactCapture PRIVATE
    src ${CMAKE_CURRENT_BINARY_DIR}/SattariStemDeck_artefacts/JuceLibraryCode)
target_compile_definitions(StemDeckExactCapture PUBLIC
    JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_MODAL_LOOPS_PERMITTED=1)
target_link_libraries(StemDeckExactCapture
    PRIVATE SattariStemDeck
    PUBLIC  juce::juce_recommended_config_flags juce::juce_recommended_warning_flags)
stemdeck_link_tracktion(StemDeckExactCapture)
sattari_enable_rubberband(StemDeckExactCapture SATTARI_STEMDECK_HAS_RUBBERBAND)
stemdeck_enable_onnx(StemDeckExactCapture)
if(BUILD_TESTING)
    add_test(NAME StemDeckExactCapture COMMAND StemDeckExactCapture)
    set_tests_properties(StemDeckExactCapture PROPERTIES LABELS "stemdeck;contract" TIMEOUT 900 RUN_SERIAL TRUE)
    if(TARGET StemDeckContractSuite)
        add_dependencies(StemDeckContractSuite StemDeckExactCapture)
    endif()
endif()

# A take survives kill -9: the journal is found, the take rebuilt, and it replays.
# Generated audio.
add_executable(StemDeckCrashRecovery EXCLUDE_FROM_ALL tests/stemdeck_crash_recovery.cpp)
target_include_directories(StemDeckCrashRecovery PRIVATE
    src ${CMAKE_CURRENT_BINARY_DIR}/SattariStemDeck_artefacts/JuceLibraryCode)
target_compile_definitions(StemDeckCrashRecovery PUBLIC
    JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_MODAL_LOOPS_PERMITTED=1)
target_link_libraries(StemDeckCrashRecovery
    PRIVATE SattariStemDeck
    PUBLIC  juce::juce_recommended_config_flags juce::juce_recommended_warning_flags)
stemdeck_link_tracktion(StemDeckCrashRecovery)
sattari_enable_rubberband(StemDeckCrashRecovery SATTARI_STEMDECK_HAS_RUBBERBAND)
stemdeck_enable_onnx(StemDeckCrashRecovery)
if(BUILD_TESTING)
    add_test(NAME StemDeckCrashRecovery COMMAND StemDeckCrashRecovery)
    set_tests_properties(StemDeckCrashRecovery PROPERTIES LABELS "stemdeck;contract" TIMEOUT 900 RUN_SERIAL TRUE)
    if(TARGET StemDeckContractSuite)
        add_dependencies(StemDeckContractSuite StemDeckCrashRecovery)
    endif()
endif()

# Memory with everything cleared over load / take / print / clear cycles (manual,
# needs a song): StemDeckMemoryCycle <song> [load|take|arrange] [cycles].
add_executable(StemDeckMemoryCycle EXCLUDE_FROM_ALL tests/stemdeck_memory_cycle.cpp)
target_include_directories(StemDeckMemoryCycle PRIVATE
    src ${CMAKE_CURRENT_BINARY_DIR}/SattariStemDeck_artefacts/JuceLibraryCode)
target_compile_definitions(StemDeckMemoryCycle PUBLIC
    JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_MODAL_LOOPS_PERMITTED=1)
target_link_libraries(StemDeckMemoryCycle
    PRIVATE SattariStemDeck
    PUBLIC  juce::juce_recommended_config_flags juce::juce_recommended_warning_flags)
stemdeck_link_tracktion(StemDeckMemoryCycle)
sattari_enable_rubberband(StemDeckMemoryCycle SATTARI_STEMDECK_HAS_RUBBERBAND)
stemdeck_enable_onnx(StemDeckMemoryCycle)

# Long-mix soak (manual, needs real songs): 65 minutes of performance on four channels,
# watched for memory, threads, open files, drops and missed locks. See the test's header.
add_executable(StemDeckSoak EXCLUDE_FROM_ALL tests/stemdeck_soak.cpp)
target_include_directories(StemDeckSoak PRIVATE
    src ${CMAKE_CURRENT_BINARY_DIR}/SattariStemDeck_artefacts/JuceLibraryCode)
target_compile_definitions(StemDeckSoak PUBLIC
    JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_MODAL_LOOPS_PERMITTED=1)
target_link_libraries(StemDeckSoak
    PRIVATE SattariStemDeck
    PUBLIC  juce::juce_recommended_config_flags juce::juce_recommended_warning_flags)
stemdeck_link_tracktion(StemDeckSoak)
sattari_enable_rubberband(StemDeckSoak SATTARI_STEMDECK_HAS_RUBBERBAND)
stemdeck_enable_onnx(StemDeckSoak)

# The operating-system layer and the sandbox helper's way in. No models, songs or plug-ins.
add_executable(StemDeckPlatformSupport EXCLUDE_FROM_ALL
    tests/stemdeck_platform_support.cpp
    src/PlatformSupport.cpp
    src/PluginSandboxClient.cpp)
add_dependencies(StemDeckPlatformSupport SattariStemDeck StemDeckPluginSandbox)
target_include_directories(StemDeckPlatformSupport PRIVATE
    src ${CMAKE_CURRENT_BINARY_DIR}/SattariStemDeck_artefacts/JuceLibraryCode)
target_compile_definitions(StemDeckPlatformSupport PUBLIC
    JUCE_PLUGINHOST_VST3=1 JUCE_VST3_CAN_REPLACE_VST2=0
    JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_MODAL_LOOPS_PERMITTED=1)
target_link_libraries(StemDeckPlatformSupport
    PRIVATE juce::juce_audio_utils
    PUBLIC  juce::juce_recommended_config_flags juce::juce_recommended_warning_flags)
stemdeck_link_tracktion(StemDeckPlatformSupport)
stemdeck_enable_onnx(StemDeckPlatformSupport)
if(BUILD_TESTING)
    add_test(NAME StemDeckPlatformSupport
             COMMAND StemDeckPlatformSupport $<TARGET_FILE:StemDeckPluginSandbox>)
    set_tests_properties(StemDeckPlatformSupport PROPERTIES LABELS "stemdeck;contract" TIMEOUT 120)
    if(TARGET StemDeckContractSuite)
        add_dependencies(StemDeckContractSuite StemDeckPlatformSupport)
    endif()
endif()

# Desktop export: performs a take, presses the Export page's own buttons and reads back
# every file (mix, stems, Ableton Live set, cue sheet). Generated audio; Live is not run.
add_executable(StemDeckDesktopExport EXCLUDE_FROM_ALL tests/stemdeck_desktop_export.cpp)
target_include_directories(StemDeckDesktopExport PRIVATE
    src ${CMAKE_CURRENT_BINARY_DIR}/SattariStemDeck_artefacts/JuceLibraryCode)
target_compile_definitions(StemDeckDesktopExport PUBLIC
    JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_MODAL_LOOPS_PERMITTED=1)
target_link_libraries(StemDeckDesktopExport
    PRIVATE SattariStemDeck
    PUBLIC  juce::juce_recommended_config_flags juce::juce_recommended_warning_flags)
stemdeck_link_tracktion(StemDeckDesktopExport)
sattari_enable_rubberband(StemDeckDesktopExport SATTARI_STEMDECK_HAS_RUBBERBAND)
stemdeck_enable_onnx(StemDeckDesktopExport)
if(BUILD_TESTING)
    add_test(NAME StemDeckDesktopExport COMMAND StemDeckDesktopExport)
    set_tests_properties(StemDeckDesktopExport PROPERTIES
        LABELS "stemdeck;contract" TIMEOUT 1200 RUN_SERIAL TRUE)
    if(TARGET StemDeckContractSuite)
        add_dependencies(StemDeckContractSuite StemDeckDesktopExport)
    endif()
endif()

# A release builds the product for both CPUs but runs the tests on this Mac's own, so
# the test programs need only that half. It halves their disk and compile time.
option(STEMDECK_TESTS_NATIVE_ARCH "Build test programs for this Mac's CPU only" OFF)
if(APPLE AND STEMDECK_TESTS_NATIVE_ARCH)
    get_property(_sd_targets DIRECTORY PROPERTY BUILDSYSTEM_TARGETS)
    foreach(_t IN LISTS _sd_targets)
        get_target_property(_type ${_t} TYPE)
        if(_type STREQUAL "EXECUTABLE" AND _t MATCHES "^StemDeck" AND NOT _t STREQUAL "StemDeckPluginSandbox")
            set_target_properties(${_t} PROPERTIES OSX_ARCHITECTURES "${CMAKE_HOST_SYSTEM_PROCESSOR}")
        endif()
    endforeach()
endif()
