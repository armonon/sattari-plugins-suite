cmake_minimum_required(VERSION 3.22)

include(${CMAKE_CURRENT_LIST_DIR}/../../cmake/SattariDeploymentTarget.cmake)
project(SATTARI_AUTO_PITCH_PLUGIN VERSION 0.5.3)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

include(${CMAKE_CURRENT_LIST_DIR}/../../cmake/SattariPlugin.cmake)
include(${CMAKE_CURRENT_LIST_DIR}/../../cmake/SattariRubberBand.cmake)
include(${CMAKE_CURRENT_LIST_DIR}/../../cmake/SattariOnnx.cmake)
include(${CMAKE_CURRENT_LIST_DIR}/../../cmake/SattariSignalsmith.cmake)
include(${CMAKE_CURRENT_LIST_DIR}/../../cmake/SattariTuningCandidate.cmake)

# Keep the released print engine deterministic.  Previously simply initialising
# the optional Signalsmith submodule changed the DSP selected by the same source
# revision, so local builds and recursive-submodule CI builds did not render the
# same audio.  Rubber Band is the release-candidate engine; Signalsmith remains an
# explicit experimental choice which must be requalified before release.
set(SATTARI_AUTOPITCH_PRINT_ENGINE "RUBBERBAND" CACHE STRING
    "Auto Pitch print engine: RUBBERBAND (qualified) or SIGNALSMITH (experimental)")
set_property(CACHE SATTARI_AUTOPITCH_PRINT_ENGINE PROPERTY STRINGS RUBBERBAND SIGNALSMITH)
string(TOUPPER "${SATTARI_AUTOPITCH_PRINT_ENGINE}" _sattari_auto_pitch_print_engine)
if(NOT _sattari_auto_pitch_print_engine STREQUAL "RUBBERBAND"
   AND NOT _sattari_auto_pitch_print_engine STREQUAL "SIGNALSMITH")
    message(FATAL_ERROR
        "Invalid SATTARI_AUTOPITCH_PRINT_ENGINE='${SATTARI_AUTOPITCH_PRINT_ENGINE}'. "
        "Choose RUBBERBAND or SIGNALSMITH.")
endif()

if(_sattari_auto_pitch_print_engine STREQUAL "RUBBERBAND")
    if(NOT SATTARI_USE_RUBBERBAND
       OR NOT EXISTS "${CMAKE_CURRENT_LIST_DIR}/../../third_party/rubberband/single/RubberBandSingle.cpp")
        message(FATAL_ERROR
            "Auto Pitch is pinned to RUBBERBAND, but the qualified engine is unavailable. "
            "Enable SATTARI_USE_RUBBERBAND and initialise third_party/rubberband.")
    endif()
    set(_sattari_auto_pitch_print_signalsmith 0)
else()
    if(NOT SATTARI_USE_SIGNALSMITH
       OR NOT EXISTS "${CMAKE_CURRENT_LIST_DIR}/../../third_party/signalsmith-stretch/signalsmith-stretch.h")
        message(FATAL_ERROR
            "Auto Pitch is pinned to SIGNALSMITH, but the experimental engine is unavailable. "
            "Enable SATTARI_USE_SIGNALSMITH and initialise third_party/signalsmith-stretch.")
    endif()
    set(_sattari_auto_pitch_print_signalsmith 1)
endif()

function(sattari_configure_auto_pitch_print_engine target)
    target_compile_definitions(${target} PRIVATE
        SATTARI_AUTOPITCH_PRINT_SIGNALSMITH=${_sattari_auto_pitch_print_signalsmith})
    # The contract/render targets compile the production processor independently.
    # They do not inherit juce_add_plugin's identity defines, which getName() also
    # needs now that the same processor is used by the separately named POLY.
    if(NOT target STREQUAL "SattariAutoPitch")
        target_compile_definitions(${target} PRIVATE
            JucePlugin_Name="Sattari Auto Pitch"
            SATTARI_CANDIDATE_ID="${SATTARI_TUNING_CANDIDATE_ID}")
    endif()
endfunction()

set(SATTARI_AUTOPITCH_ARA_SDK_PATH "${CMAKE_CURRENT_LIST_DIR}/../../third_party/ARA_SDK"
    CACHE PATH "Path to the ARA SDK 2.2 checkout")
if(EXISTS "${SATTARI_AUTOPITCH_ARA_SDK_PATH}/ARA_API")
    set(_sattari_ara_default ON)
else()
    set(_sattari_ara_default OFF)
endif()
option(SATTARI_AUTOPITCH_ENABLE_ARA "Build the Auto Pitch ARA2 extension" ${_sattari_ara_default})

set(SATTARI_AAX_SDK_PATH "${CMAKE_CURRENT_LIST_DIR}/../../third_party/AAX_SDK"
    CACHE PATH "Path to a licensed Avid AAX SDK checkout")
option(SATTARI_AUTOPITCH_ENABLE_AAX "Build Auto Pitch in AAX format for Pro Tools" OFF)

set(_sattari_formats AU VST3 Standalone)
set(_sattari_ara_args)
set(_sattari_extra_sources)
if(SATTARI_AUTOPITCH_ENABLE_ARA)
    if(NOT EXISTS "${SATTARI_AUTOPITCH_ARA_SDK_PATH}/ARA_API")
        message(FATAL_ERROR "ARA2 requested but the SDK was not found. Run scripts/fetch_ara_sdk.sh or set SATTARI_AUTOPITCH_ARA_SDK_PATH.")
    endif()
    list(APPEND _sattari_ara_args IS_ARA_EFFECT)
    list(APPEND _sattari_extra_sources src/AutoPitchARA.cpp)
endif()

if(SATTARI_AUTOPITCH_ENABLE_AAX)
    if(NOT EXISTS "${SATTARI_AAX_SDK_PATH}")
        message(FATAL_ERROR "AAX requested but Avid's licensed SDK was not found. Set SATTARI_AAX_SDK_PATH to your SDK checkout.")
    endif()
    list(APPEND _sattari_formats AAX)
endif()
include(${CMAKE_CURRENT_LIST_DIR}/../../cmake/SattariElastique.cmake)

sattari_add_plugin(
    TARGET SattariAutoPitch
    SLUG auto-pitch
    PRODUCT_NAME "Sattari Auto Pitch"
    PLUGIN_CODE Ap01
    VERSION ${PROJECT_VERSION}
    CANDIDATE_ID ${SATTARI_TUNING_CANDIDATE_ID}
    NEEDS_MIDI_INPUT
    AU_MAIN_TYPE kAudioUnitType_Effect
    EDITOR_WANTS_KEYBOARD_FOCUS
    ${_sattari_ara_args}
    ARA_SDK_PATH ${SATTARI_AUTOPITCH_ARA_SDK_PATH}
    AAX_SDK_PATH ${SATTARI_AAX_SDK_PATH}
    FORMATS ${_sattari_formats}
    SOURCES
        src/PluginProcessor.cpp
        src/PluginEditor.cpp
        ${_sattari_extra_sources})

if(TARGET SattariAutoPitch_VST3)
    target_compile_definitions(SattariAutoPitch_VST3 PRIVATE
        SATTARI_VST3_SIGNED_PROJECT_TIME=1)
endif()
if(TARGET SattariAutoPitch_AU)
    target_compile_definitions(SattariAutoPitch_AU PRIVATE
        SATTARI_AU_SIGNED_PROJECT_TIME=1)
endif()

# The MIT CREPE-tiny model is embedded so Neural Pitch is a real, portable
# capability rather than a machine-specific toggle. ONNX-less builds link no
# inference code and the linker drops the unreferenced model object.
juce_add_binary_data(SattariAutoPitchModelData
    HEADER_NAME SattariAutoPitchModelData.h
    NAMESPACE SattariAutoPitchModelData
    SOURCES
        models/crepe.onnx
        models/CREPE-LICENSE.txt)
include(Fonts.cmake)
target_link_libraries(SattariAutoPitch PRIVATE SattariAutoPitchModelData SattariAutoPitchFonts)

sattari_enable_rubberband(SattariAutoPitch SATTARI_AUTOPITCH_HAS_RUBBERBAND)
sattari_enable_onnx(SattariAutoPitch SATTARI_HAS_ONNX)
sattari_enable_elastique(SattariAutoPitch SATTARI_AUTOPITCH_HAS_ELASTIQUE)
sattari_enable_signalsmith(SattariAutoPitch SATTARI_AUTOPITCH_HAS_SIGNALSMITH)
sattari_configure_auto_pitch_print_engine(SattariAutoPitch)

add_executable(AutoPitchCoreContract
    EXCLUDE_FROM_ALL
        tests/auto_pitch_core_contract.cpp
        src/PluginProcessor.cpp
        src/PluginEditor.cpp)

add_dependencies(AutoPitchCoreContract SattariAutoPitch)

target_include_directories(AutoPitchCoreContract
    PRIVATE
        src
        ${CMAKE_CURRENT_BINARY_DIR}/SattariAutoPitch_artefacts/JuceLibraryCode)

target_compile_definitions(AutoPitchCoreContract
    PUBLIC
        JucePlugin_Build_Standalone=1
        JUCE_MODAL_LOOPS_PERMITTED=1
        JUCE_WEB_BROWSER=0
        JUCE_USE_CURL=0
        JUCE_VST3_CAN_REPLACE_VST2=0)

target_link_libraries(AutoPitchCoreContract
    PRIVATE
        SattariAutoPitchModelData
        SattariAutoPitchFonts
        SattariAudioCore
        juce::juce_audio_utils
        juce::juce_dsp
    PUBLIC
        juce::juce_recommended_config_flags
        juce::juce_recommended_lto_flags
        juce::juce_recommended_warning_flags)

sattari_enable_rubberband(AutoPitchCoreContract SATTARI_AUTOPITCH_HAS_RUBBERBAND)
sattari_enable_onnx(AutoPitchCoreContract SATTARI_HAS_ONNX)
sattari_enable_elastique(AutoPitchCoreContract SATTARI_AUTOPITCH_HAS_ELASTIQUE)
sattari_enable_signalsmith(AutoPitchCoreContract SATTARI_AUTOPITCH_HAS_SIGNALSMITH)
sattari_configure_auto_pitch_print_engine(AutoPitchCoreContract)

# The editor contract: layout, two-way parameter binding, accessibility, reopen.
# Also renders every workspace to PNG (--shots <dir>).
add_executable(AutoPitchEditorContract
    EXCLUDE_FROM_ALL
        tests/editor_ui_contract.cpp
        src/PluginProcessor.cpp
        src/PluginEditor.cpp)

add_dependencies(AutoPitchEditorContract SattariAutoPitch)

target_include_directories(AutoPitchEditorContract
    PRIVATE
        src
        ${CMAKE_CURRENT_BINARY_DIR}/SattariAutoPitch_artefacts/JuceLibraryCode)

target_compile_definitions(AutoPitchEditorContract
    PUBLIC
        JucePlugin_Build_Standalone=1
        JUCE_MODAL_LOOPS_PERMITTED=1
        JUCE_WEB_BROWSER=0
        JUCE_USE_CURL=0
        JUCE_VST3_CAN_REPLACE_VST2=0)

target_link_libraries(AutoPitchEditorContract
    PRIVATE
        SattariAutoPitchModelData
        SattariAutoPitchFonts
        SattariAudioCore
        juce::juce_audio_utils
        juce::juce_dsp
    PUBLIC
        juce::juce_recommended_config_flags
        juce::juce_recommended_lto_flags
        juce::juce_recommended_warning_flags)

sattari_enable_rubberband(AutoPitchEditorContract SATTARI_AUTOPITCH_HAS_RUBBERBAND)
sattari_enable_onnx(AutoPitchEditorContract SATTARI_HAS_ONNX)
sattari_enable_elastique(AutoPitchEditorContract SATTARI_AUTOPITCH_HAS_ELASTIQUE)
sattari_enable_signalsmith(AutoPitchEditorContract SATTARI_AUTOPITCH_HAS_SIGNALSMITH)
sattari_configure_auto_pitch_print_engine(AutoPitchEditorContract)

add_executable(AutoPitchNoHarm EXCLUDE_FROM_ALL tools/auto_pitch_noharm.cpp)
target_include_directories(AutoPitchNoHarm PRIVATE
    src
    $<TARGET_PROPERTY:SattariAutoPitch,INCLUDE_DIRECTORIES>)
target_compile_definitions(AutoPitchNoHarm PRIVATE
    $<TARGET_PROPERTY:SattariAutoPitch,COMPILE_DEFINITIONS>
    JucePlugin_Build_Standalone=1 JUCE_MODAL_LOOPS_PERMITTED=1)
target_link_libraries(AutoPitchNoHarm PRIVATE SattariAutoPitch)
if(SATTARI_AUTOPITCH_ENABLE_ARA)
    target_sources(AutoPitchNoHarm PRIVATE
        ../../third_party/JUCE/modules/juce_audio_plugin_client/juce_audio_plugin_client_ARA.cpp)
endif()
include(CTest)
if(BUILD_TESTING)
    find_package(Threads REQUIRED)
    add_executable(RubberBandRationalContract EXCLUDE_FROM_ALL
        tests/rubberband_rational_contract.cpp
        ../../third_party/rubberband/src/common/mathmisc.cpp)
    target_compile_features(RubberBandRationalContract PRIVATE cxx_std_17)
    target_include_directories(RubberBandRationalContract PRIVATE
        ../../third_party/rubberband/src/common)
    add_test(NAME RubberBandRationalContract COMMAND RubberBandRationalContract)
    add_executable(RubberBandDynamicPhaseContract EXCLUDE_FROM_ALL
        tests/rubberband_dynamic_phase_contract.cpp
        ../../third_party/rubberband/src/common/mathmisc.cpp)
    target_compile_features(RubberBandDynamicPhaseContract PRIVATE cxx_std_17)
    target_include_directories(RubberBandDynamicPhaseContract PRIVATE
        ../../third_party/rubberband/src/common)
    target_compile_definitions(RubberBandDynamicPhaseContract PRIVATE
        NO_TIMING NO_THREADING NO_THREAD_CHECKS)
    if(APPLE)
        target_compile_definitions(RubberBandDynamicPhaseContract PRIVATE HAVE_VDSP=1)
        target_link_libraries(RubberBandDynamicPhaseContract PRIVATE "-framework Accelerate")
    endif()
    add_test(NAME RubberBandDynamicPhaseContract COMMAND RubberBandDynamicPhaseContract)
    add_executable(MonoYinDifferenceContract EXCLUDE_FROM_ALL
        tests/mono_yin_difference_contract.cpp)
    target_compile_features(MonoYinDifferenceContract PRIVATE cxx_std_17)
    target_include_directories(MonoYinDifferenceContract PRIVATE src)
    add_test(NAME MonoYinDifferenceContract COMMAND MonoYinDifferenceContract)
    add_executable(MonoYinPrefixContract EXCLUDE_FROM_ALL
        tests/mono_yin_prefix_contract.cpp)
    target_compile_features(MonoYinPrefixContract PRIVATE cxx_std_17)
    target_include_directories(MonoYinPrefixContract PRIVATE src)
    add_test(NAME MonoYinPrefixContract COMMAND MonoYinPrefixContract)
    add_executable(PolyYinDifferenceContract EXCLUDE_FROM_ALL
        tests/poly_yin_difference_contract.cpp)
    target_compile_features(PolyYinDifferenceContract PRIVATE cxx_std_17)
    target_include_directories(PolyYinDifferenceContract PRIVATE src)
    add_test(NAME PolyYinDifferenceContract COMMAND PolyYinDifferenceContract)
    add_executable(PolyYinPrefixContract EXCLUDE_FROM_ALL
        tests/poly_yin_prefix_contract.cpp)
    target_compile_features(PolyYinPrefixContract PRIVATE cxx_std_17)
    target_include_directories(PolyYinPrefixContract PRIVATE src)
    add_test(NAME PolyYinPrefixContract COMMAND PolyYinPrefixContract)
    add_executable(HarmonicMaskContract EXCLUDE_FROM_ALL
        ../../core/tests/harmonic_mask_contract.cpp)
    target_compile_features(HarmonicMaskContract PRIVATE cxx_std_17)
    target_include_directories(HarmonicMaskContract PRIVATE ../../core/include)
    add_test(NAME HarmonicMaskContract COMMAND HarmonicMaskContract)
    add_executable(CrepeFrameExchangeContract EXCLUDE_FROM_ALL
        ../../core/tests/crepe_frame_exchange_contract.cpp)
    target_compile_features(CrepeFrameExchangeContract PRIVATE cxx_std_17)
    target_compile_definitions(CrepeFrameExchangeContract PRIVATE SATTARI_HAS_ONNX=0)
    target_include_directories(CrepeFrameExchangeContract PRIVATE ../../core/include)
    target_link_libraries(CrepeFrameExchangeContract PRIVATE Threads::Threads)
    add_test(NAME CrepeFrameExchangeContract COMMAND CrepeFrameExchangeContract)
    set_tests_properties(CrepeFrameExchangeContract PROPERTIES
        TIMEOUT 180 LABELS "contract;auto-pitch;non-stemdeck")

    add_executable(AutoPitchNeuralCandidateContract EXCLUDE_FROM_ALL
        tests/neural_candidate_contract.cpp)
    target_include_directories(AutoPitchNeuralCandidateContract PRIVATE
        src $<TARGET_PROPERTY:SattariAutoPitch,INCLUDE_DIRECTORIES>)
    target_compile_definitions(AutoPitchNeuralCandidateContract PRIVATE
        $<TARGET_PROPERTY:SattariAutoPitch,COMPILE_DEFINITIONS>
        JucePlugin_Build_Standalone=1 JUCE_MODAL_LOOPS_PERMITTED=1)
    target_link_libraries(AutoPitchNeuralCandidateContract PRIVATE SattariAutoPitch)
    if(SATTARI_AUTOPITCH_ENABLE_ARA)
        target_sources(AutoPitchNeuralCandidateContract PRIVATE
            ../../third_party/JUCE/modules/juce_audio_plugin_client/juce_audio_plugin_client_ARA.cpp)
    endif()
    add_test(NAME AutoPitchNeuralCandidateContract COMMAND AutoPitchNeuralCandidateContract)
    set_tests_properties(AutoPitchNeuralCandidateContract PROPERTIES
        TIMEOUT 900 LABELS "contract;auto-pitch;non-stemdeck" RUN_SERIAL TRUE)

    add_executable(AutoPitchAutoKeyRenderContract EXCLUDE_FROM_ALL
        tests/autokey_render_contract.cpp)
    target_include_directories(AutoPitchAutoKeyRenderContract PRIVATE
        src $<TARGET_PROPERTY:SattariAutoPitch,INCLUDE_DIRECTORIES>)
    target_compile_definitions(AutoPitchAutoKeyRenderContract PRIVATE
        $<TARGET_PROPERTY:SattariAutoPitch,COMPILE_DEFINITIONS>
        JucePlugin_Build_Standalone=1 JUCE_MODAL_LOOPS_PERMITTED=1)
    target_link_libraries(AutoPitchAutoKeyRenderContract PRIVATE SattariAutoPitch)
    if(SATTARI_AUTOPITCH_ENABLE_ARA)
        target_sources(AutoPitchAutoKeyRenderContract PRIVATE
            ../../third_party/JUCE/modules/juce_audio_plugin_client/juce_audio_plugin_client_ARA.cpp)
    endif()
    add_test(NAME AutoPitchAutoKeyRender COMMAND AutoPitchAutoKeyRenderContract)
    set_tests_properties(AutoPitchAutoKeyRender PROPERTIES
        TIMEOUT 900 LABELS "contract;auto-pitch;non-stemdeck" RUN_SERIAL TRUE)
    add_executable(AutoPitchCallbackScheduleContract EXCLUDE_FROM_ALL
        tests/callback_schedule_contract.cpp)
    target_include_directories(AutoPitchCallbackScheduleContract PRIVATE
        src $<TARGET_PROPERTY:SattariAutoPitch,INCLUDE_DIRECTORIES>)
    target_compile_definitions(AutoPitchCallbackScheduleContract PRIVATE
        $<TARGET_PROPERTY:SattariAutoPitch,COMPILE_DEFINITIONS>
        JucePlugin_Build_Standalone=1 JUCE_MODAL_LOOPS_PERMITTED=1)
    target_link_libraries(AutoPitchCallbackScheduleContract PRIVATE SattariAutoPitch)
    if(SATTARI_AUTOPITCH_ENABLE_ARA)
        target_sources(AutoPitchCallbackScheduleContract PRIVATE
            ../../third_party/JUCE/modules/juce_audio_plugin_client/juce_audio_plugin_client_ARA.cpp)
    endif()
    add_test(NAME AutoPitchCallbackSchedule COMMAND AutoPitchCallbackScheduleContract)
    set_tests_properties(AutoPitchCallbackSchedule PROPERTIES
        TIMEOUT 300 LABELS "contract;auto-pitch;non-stemdeck" RUN_SERIAL TRUE)
    if(TARGET sattari_rubberband)
        add_executable(AutoPitchResamplerPhaseContract EXCLUDE_FROM_ALL
            tests/rubberband_phase_carry_contract.cpp)
        target_link_libraries(AutoPitchResamplerPhaseContract PRIVATE sattari_rubberband)
        add_test(NAME AutoPitchResamplerPhaseCarry COMMAND AutoPitchResamplerPhaseContract)
        set_tests_properties(AutoPitchResamplerPhaseCarry PROPERTIES
            TIMEOUT 120 LABELS "contract;auto-pitch;non-stemdeck")
    endif()
    add_test(NAME AutoPitchEditor COMMAND AutoPitchEditorContract)
    set_tests_properties(AutoPitchEditor PROPERTIES
        TIMEOUT 600 LABELS "contract;auto-pitch;non-stemdeck" RUN_SERIAL TRUE)
    add_test(NAME AutoPitchAutoKeyEvidence COMMAND AutoPitchCoreContract --autokey-evidence)
    set_tests_properties(AutoPitchAutoKeyEvidence PROPERTIES
        TIMEOUT 180 LABELS "contract;auto-pitch;non-stemdeck" RUN_SERIAL TRUE)
    add_test(NAME AutoPitchNoHarmFast COMMAND AutoPitchNoHarm
        --check 1 --check 2 --check 3 --check 4 --check 5 --check 6 --check 7)
    add_test(NAME AutoPitchStudioRateIntegrity COMMAND AutoPitchNoHarm --check 9)
    add_test(NAME AutoPitchStudioLatencyTruth COMMAND AutoPitchNoHarm --check 10)
    add_test(NAME AutoPitchStudioRealtimeSafety COMMAND AutoPitchNoHarm --check 12)
    set_tests_properties(AutoPitchNoHarmFast AutoPitchStudioRateIntegrity
        AutoPitchStudioLatencyTruth AutoPitchStudioRealtimeSafety
        PROPERTIES TIMEOUT 900 LABELS "contract;auto-pitch;non-stemdeck" RUN_SERIAL TRUE)
endif()

# Offline render + null-test driver (regression net on the actual sound).
add_executable(AutoPitchRender
    EXCLUDE_FROM_ALL
        tools/auto_pitch_render.cpp
        src/PluginProcessor.cpp
        src/PluginEditor.cpp)

add_dependencies(AutoPitchRender SattariAutoPitch)

target_include_directories(AutoPitchRender
    PRIVATE
        src
        ${CMAKE_CURRENT_BINARY_DIR}/SattariAutoPitch_artefacts/JuceLibraryCode)

target_compile_definitions(AutoPitchRender
    PUBLIC
        JucePlugin_Build_Standalone=1
        JUCE_WEB_BROWSER=0
        JUCE_USE_CURL=0
        JUCE_VST3_CAN_REPLACE_VST2=0
        SATTARI_REPO_ROOT="${CMAKE_CURRENT_LIST_DIR}/../..")

target_link_libraries(AutoPitchRender
    PRIVATE
        SattariAutoPitchModelData
        SattariAutoPitchFonts
        SattariAudioCore
        juce::juce_audio_utils
        juce::juce_dsp
    PUBLIC
        juce::juce_recommended_config_flags
        juce::juce_recommended_lto_flags
        juce::juce_recommended_warning_flags)

sattari_enable_rubberband(AutoPitchRender SATTARI_AUTOPITCH_HAS_RUBBERBAND)
sattari_enable_onnx(AutoPitchRender SATTARI_HAS_ONNX)
sattari_enable_elastique(AutoPitchRender SATTARI_AUTOPITCH_HAS_ELASTIQUE)
sattari_enable_signalsmith(AutoPitchRender SATTARI_AUTOPITCH_HAS_SIGNALSMITH)
sattari_configure_auto_pitch_print_engine(AutoPitchRender)

# TWO benches, deliberately. Both sides of the merge defined a target called
# AutoPitchBench from different sources, so neither is dropped:
#
#   AutoPitchBench          main's headless driver — takes real audio files and
#                           writes corrected.wav + trace.json. The name is
#                           hard-coded in scripts/vocalbench_run.py, so it keeps it.
#   AutoPitchObjectiveBench the objective suite — correction accuracy, latency/PDC,
#                           THD, CPU real-time factor, transitions, vibrato. Its
#                           CLOCK_THREAD_CPUTIME_ID measurement is what withdrew a
#                           false "Studio mode is too slow" blocker, so it survives
#                           under its own name rather than being replaced.
add_executable(AutoPitchBench
    EXCLUDE_FROM_ALL
        tools/autopitch_bench.cpp
        src/PluginProcessor.cpp
        src/PluginEditor.cpp)
add_dependencies(AutoPitchBench SattariAutoPitch)

add_executable(AutoPitchObjectiveBench
    EXCLUDE_FROM_ALL
        tools/auto_pitch_bench.cpp
        src/PluginProcessor.cpp
        src/PluginEditor.cpp)
add_dependencies(AutoPitchObjectiveBench SattariAutoPitch)
target_include_directories(AutoPitchBench
    PRIVATE
        src
        ${CMAKE_CURRENT_BINARY_DIR}/SattariAutoPitch_artefacts/JuceLibraryCode)

target_compile_definitions(AutoPitchBench
    PUBLIC
        JucePlugin_Build_Standalone=1
        JUCE_WEB_BROWSER=0
        JUCE_USE_CURL=0
        JUCE_VST3_CAN_REPLACE_VST2=0
        SATTARI_REPO_ROOT="${CMAKE_CURRENT_LIST_DIR}/../..")

target_link_libraries(AutoPitchBench
    PRIVATE
        SattariAutoPitchModelData
        SattariAutoPitchFonts
        SattariAudioCore
        juce::juce_audio_utils
        juce::juce_dsp
    PUBLIC
        juce::juce_recommended_config_flags
        juce::juce_recommended_lto_flags
        juce::juce_recommended_warning_flags)
sattari_enable_rubberband(AutoPitchBench SATTARI_AUTOPITCH_HAS_RUBBERBAND)
sattari_enable_onnx(AutoPitchBench SATTARI_HAS_ONNX)
sattari_enable_elastique(AutoPitchBench SATTARI_AUTOPITCH_HAS_ELASTIQUE)
sattari_enable_signalsmith(AutoPitchBench SATTARI_AUTOPITCH_HAS_SIGNALSMITH)
sattari_configure_auto_pitch_print_engine(AutoPitchBench)

# The objective suite mirrors the bench's configuration exactly, so the two
# measure the same engine rather than two differently-configured builds.
target_compile_definitions(AutoPitchObjectiveBench
    PUBLIC
        JucePlugin_Build_Standalone=1
        JUCE_WEB_BROWSER=0
        JUCE_USE_CURL=0
        JUCE_VST3_CAN_REPLACE_VST2=0
        SATTARI_REPO_ROOT="${CMAKE_CURRENT_LIST_DIR}/../..")
target_link_libraries(AutoPitchObjectiveBench
    PRIVATE
        SattariAutoPitchModelData
        SattariAutoPitchFonts
        SattariAudioCore
        juce::juce_audio_utils
        juce::juce_dsp
    PUBLIC
        juce::juce_recommended_config_flags
        juce::juce_recommended_lto_flags
        juce::juce_recommended_warning_flags)
target_include_directories(AutoPitchObjectiveBench
    PRIVATE
        src
        ${CMAKE_CURRENT_BINARY_DIR}/SattariAutoPitch_artefacts/JuceLibraryCode)
sattari_enable_rubberband(AutoPitchObjectiveBench SATTARI_AUTOPITCH_HAS_RUBBERBAND)
sattari_enable_onnx(AutoPitchObjectiveBench SATTARI_HAS_ONNX)
# Both benches get the same engine configuration, or they measure different builds.
sattari_enable_elastique(AutoPitchObjectiveBench SATTARI_AUTOPITCH_HAS_ELASTIQUE)
sattari_enable_signalsmith(AutoPitchObjectiveBench SATTARI_AUTOPITCH_HAS_SIGNALSMITH)
sattari_configure_auto_pitch_print_engine(AutoPitchObjectiveBench)

# Phase 3 — deterministic motion-estimator bench (pure C++17, no JUCE).
# Tests all 5 estimators × 5 window sizes against synthetic trajectories.
# Run: autopitch_motionbench [--window-ms W] [--estimator E]
# Exit 0 ⟹ best RMSE ≤ 2 MIDI/sec ⟹ enable kSlideDestinationV2Enabled.
add_executable(AutoPitchMotionBench
    EXCLUDE_FROM_ALL
        tools/autopitch_motionbench.cpp)

if(SATTARI_AUTOPITCH_ENABLE_ARA)
    add_executable(AutoPitchARAContract EXCLUDE_FROM_ALL
        ../song-key/tests/arrangement_ara_contract.cpp
        ../../third_party/JUCE/modules/juce_audio_plugin_client/juce_audio_plugin_client_ARA.cpp)
    target_include_directories(AutoPitchARAContract PRIVATE $<TARGET_PROPERTY:SattariAutoPitch,INCLUDE_DIRECTORIES>)
    target_compile_definitions(AutoPitchARAContract PRIVATE
        $<TARGET_PROPERTY:SattariAutoPitch,COMPILE_DEFINITIONS> JucePlugin_Build_Standalone=1 SATTARI_TEST_AUTOPITCH=1)
    target_link_libraries(AutoPitchARAContract PRIVATE SattariAutoPitch)
endif()

target_include_directories(AutoPitchMotionBench
    PRIVATE
        src)

target_compile_features(AutoPitchMotionBench PRIVATE cxx_std_17)

target_compile_options(AutoPitchMotionBench PRIVATE
    $<$<CXX_COMPILER_ID:AppleClang,Clang,GNU>:-O2 -Wall -Wextra>
    $<$<CXX_COMPILER_ID:MSVC>:/O2 /W4>)
