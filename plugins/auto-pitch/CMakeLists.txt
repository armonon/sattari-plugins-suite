cmake_minimum_required(VERSION 3.22)

include(${CMAKE_CURRENT_LIST_DIR}/../../cmake/SattariDeploymentTarget.cmake)
project(SATTARI_AUTO_PITCH_PLUGIN VERSION 0.5.0)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

include(${CMAKE_CURRENT_LIST_DIR}/../../cmake/SattariPlugin.cmake)
include(${CMAKE_CURRENT_LIST_DIR}/../../cmake/SattariRubberBand.cmake)
include(${CMAKE_CURRENT_LIST_DIR}/../../cmake/SattariOnnx.cmake)
include(${CMAKE_CURRENT_LIST_DIR}/../../cmake/SattariSignalsmith.cmake)

# Keep the released print engine deterministic.  Previously simply initialising
# the optional Signalsmith submodule changed the DSP selected by the same source
# revision, so local builds and recursive-submodule CI builds did not render the
# same audio.  Rubber Band is the qualified 0.5.0 engine; Signalsmith remains an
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
    NEEDS_MIDI_INPUT
    # Preserve the existing AU component identity for saved sessions while
    # exposing MIDI events in the wrapper (and the VST3 input event bus).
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

# The MIT CREPE-tiny model is embedded so Neural Pitch is a real, portable
# capability rather than a machine-specific toggle. ONNX-less builds link no
# inference code and the linker drops the unreferenced model object.
juce_add_binary_data(SattariAutoPitchModelData
    HEADER_NAME SattariAutoPitchModelData.h
    NAMESPACE SattariAutoPitchModelData
    SOURCES
        models/crepe.onnx
        models/CREPE-LICENSE.txt)
target_link_libraries(SattariAutoPitch PRIVATE SattariAutoPitchModelData)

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
add_executable(AutoPitchVocalEvaluation EXCLUDE_FROM_ALL tools/auto_pitch_vocal_evaluation.cpp)
target_include_directories(AutoPitchVocalEvaluation PRIVATE
    src $<TARGET_PROPERTY:SattariAutoPitch,INCLUDE_DIRECTORIES>)
target_compile_definitions(AutoPitchVocalEvaluation PRIVATE
    $<TARGET_PROPERTY:SattariAutoPitch,COMPILE_DEFINITIONS>
    JucePlugin_Build_Standalone=1 JUCE_MODAL_LOOPS_PERMITTED=1)
target_link_libraries(AutoPitchVocalEvaluation PRIVATE SattariAutoPitch)
if(SATTARI_AUTOPITCH_ENABLE_ARA)
    target_sources(AutoPitchVocalEvaluation PRIVATE
        ../../third_party/JUCE/modules/juce_audio_plugin_client/juce_audio_plugin_client_ARA.cpp)
endif()
if(BUILD_TESTING)
    add_executable(AutoPitchLiveYinContract EXCLUDE_FROM_ALL
        tools/auto_pitch_live_yin_contract.cpp)
    target_include_directories(AutoPitchLiveYinContract PRIVATE ../../core/include)
    target_compile_features(AutoPitchLiveYinContract PRIVATE cxx_std_17)
    target_compile_definitions(AutoPitchLiveYinContract PRIVATE CANDIDATE_LANES=1)
    if(APPLE AND CMAKE_CXX_COMPILER_ID STREQUAL "AppleClang")
        # Match the Release arithmetic/codegen context qualified for this kernel.
        target_compile_options(AutoPitchLiveYinContract PRIVATE $<$<CONFIG:Release>:-flto>)
        target_link_options(AutoPitchLiveYinContract PRIVATE $<$<CONFIG:Release>:-flto>)
    endif()
    add_test(NAME AutoPitchLiveYinContract COMMAND AutoPitchLiveYinContract)
    set_tests_properties(AutoPitchLiveYinContract PROPERTIES
        TIMEOUT 120 LABELS "contract;auto-pitch;pitch;causality")
    add_executable(AutoPitchSupportedPitchContract EXCLUDE_FROM_ALL
        tests/live_supported_pitch_contract.cpp)
    target_include_directories(AutoPitchSupportedPitchContract PRIVATE ../../core/include)
    target_compile_features(AutoPitchSupportedPitchContract PRIVATE cxx_std_17)
    add_test(NAME AutoPitchSupportedPitchContract COMMAND AutoPitchSupportedPitchContract)
    set_tests_properties(AutoPitchSupportedPitchContract PROPERTIES
        TIMEOUT 120 LABELS "contract;auto-pitch;pitch;causality")
    add_executable(AutoPitchFractionalGrainContract EXCLUDE_FROM_ALL
        tests/fractional_grain_contract.cpp)
    target_include_directories(AutoPitchFractionalGrainContract PRIVATE ../../core/include)
    target_compile_features(AutoPitchFractionalGrainContract PRIVATE cxx_std_17)
    add_test(NAME AutoPitchFractionalGrainContract COMMAND AutoPitchFractionalGrainContract)
    set_tests_properties(AutoPitchFractionalGrainContract PROPERTIES
        TIMEOUT 120 LABELS "contract;auto-pitch;continuity;causality")
    add_executable(AutoPitchExtremeWrapContinuityContract EXCLUDE_FROM_ALL
        tests/extreme_wrap_continuity_contract.cpp)
    target_include_directories(AutoPitchExtremeWrapContinuityContract PRIVATE ../../core/include)
    add_test(NAME AutoPitchExtremeWrapContinuityContract COMMAND AutoPitchExtremeWrapContinuityContract)
    set_tests_properties(AutoPitchExtremeWrapContinuityContract PROPERTIES
        TIMEOUT 120 LABELS "contract;auto-pitch;continuity")
    add_executable(AutoPitchLivePitchReacquisitionContract EXCLUDE_FROM_ALL
        tests/live_pitch_reacquisition_contract.cpp)
    target_include_directories(AutoPitchLivePitchReacquisitionContract PRIVATE ../../core/include)
    add_test(NAME AutoPitchLivePitchReacquisitionContract COMMAND AutoPitchLivePitchReacquisitionContract)
    set_tests_properties(AutoPitchLivePitchReacquisitionContract PROPERTIES
        TIMEOUT 120 LABELS "contract;auto-pitch;pitch")
    add_executable(AutoPitchYinDifferenceContract EXCLUDE_FROM_ALL
        tests/yin_difference_contract.cpp)
    target_include_directories(AutoPitchYinDifferenceContract PRIVATE ../../core/include)
    add_test(NAME AutoPitchYinDifferenceContract COMMAND AutoPitchYinDifferenceContract)
    add_executable(AutoPitchLiveLinkedStereoContract EXCLUDE_FROM_ALL
        tests/live_linked_stereo_contract.cpp)
    target_include_directories(AutoPitchLiveLinkedStereoContract PRIVATE ../../core/include)
    add_test(NAME AutoPitchLiveLinkedStereoContract COMMAND AutoPitchLiveLinkedStereoContract)
    add_executable(AutoPitchRubberBandPolarityContract EXCLUDE_FROM_ALL
        tests/rubberband_polarity_contract.cpp)
    target_link_libraries(AutoPitchRubberBandPolarityContract PRIVATE sattari_rubberband)
    add_test(NAME AutoPitchRubberBandPolarityContract COMMAND AutoPitchRubberBandPolarityContract)
    set_tests_properties(AutoPitchRubberBandPolarityContract PROPERTIES
        TIMEOUT 120 LABELS "contract;auto-pitch;stereo")
    add_executable(AutoPitchLiveGuidedStereoContract EXCLUDE_FROM_ALL
        tests/live_guided_stereo_contract.cpp)
    target_include_directories(AutoPitchLiveGuidedStereoContract PRIVATE ../../core/include)
    add_test(NAME AutoPitchLiveGuidedStereoContract COMMAND AutoPitchLiveGuidedStereoContract)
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
    set(recovery_contracts LiveTargetStereo RecoveryState StereoGuidance NeuralConsumption FormantControls TransposeAnalysis StudioReacquisition NearestEnabled)
    if(APPLE)
        list(APPEND recovery_contracts PopupControls)
    endif()
    foreach(recovery_contract IN LISTS recovery_contracts)
        set(recovery_target "AutoPitch${recovery_contract}Contract")
        if(recovery_contract STREQUAL "LiveTargetStereo")
            set(recovery_source tests/live_target_stereo_contract.cpp)
        elseif(recovery_contract STREQUAL "StereoGuidance")
            set(recovery_source tests/stereo_guidance_contract.cpp)
        elseif(recovery_contract STREQUAL "NeuralConsumption")
            set(recovery_source tests/neural_consumption_contract.cpp)
        elseif(recovery_contract STREQUAL "FormantControls")
            set(recovery_source tests/formant_controls_contract.cpp)
        elseif(recovery_contract STREQUAL "PopupControls")
            set(recovery_source tests/popup_controls_contract.cpp)
        elseif(recovery_contract STREQUAL "NearestEnabled")
            set(recovery_source tests/nearest_enabled_contract.cpp)
        elseif(recovery_contract STREQUAL "StudioReacquisition")
            set(recovery_source tests/studio_reacquisition_contract.cpp)
        elseif(recovery_contract STREQUAL "TransposeAnalysis")
            set(recovery_source tests/transpose_analysis_contract.cpp)
        else()
            set(recovery_source tests/recovery_state_contract.cpp)
        endif()
        add_executable(${recovery_target} EXCLUDE_FROM_ALL ${recovery_source})
        target_include_directories(${recovery_target} PRIVATE
            src $<TARGET_PROPERTY:SattariAutoPitch,INCLUDE_DIRECTORIES>)
        target_compile_definitions(${recovery_target} PRIVATE
            $<TARGET_PROPERTY:SattariAutoPitch,COMPILE_DEFINITIONS>
            JucePlugin_Build_Standalone=1 JUCE_MODAL_LOOPS_PERMITTED=1)
        target_link_libraries(${recovery_target} PRIVATE SattariAutoPitch)
        if(recovery_contract STREQUAL "PopupControls")
            target_link_libraries(${recovery_target} PRIVATE "-framework CoreFoundation")
        endif()
        if(SATTARI_AUTOPITCH_ENABLE_ARA)
            target_sources(${recovery_target} PRIVATE
                ../../third_party/JUCE/modules/juce_audio_plugin_client/juce_audio_plugin_client_ARA.cpp)
        endif()
        add_test(NAME ${recovery_target} COMMAND ${recovery_target})
        set_tests_properties(${recovery_target} PROPERTIES
            TIMEOUT 300 LABELS "contract;auto-pitch;recovery" RUN_SERIAL TRUE)
    endforeach()
    option(SATTARI_AUTOPITCH_ALLOCATION_AUDIT "Build the macOS 14+ test-only allocator interposer" OFF)
    if(APPLE AND SATTARI_AUTOPITCH_ALLOCATION_AUDIT)
        add_library(SattariAllocationAudit SHARED EXCLUDE_FROM_ALL tests/allocation_interposer.cpp)
        target_compile_features(SattariAllocationAudit PRIVATE cxx_std_17)
        target_compile_options(SattariAllocationAudit PRIVATE
            -fno-builtin -fno-omit-frame-pointer -fno-lto -mmacosx-version-min=14.0)
        target_link_options(SattariAllocationAudit PRIVATE -fno-lto -mmacosx-version-min=14.0)
        add_executable(AutoPitchAllocationContract EXCLUDE_FROM_ALL tests/allocation_contract.cpp)
        target_include_directories(AutoPitchAllocationContract PRIVATE
            src $<TARGET_PROPERTY:SattariAutoPitch,INCLUDE_DIRECTORIES>)
        target_compile_definitions(AutoPitchAllocationContract PRIVATE
            $<TARGET_PROPERTY:SattariAutoPitch,COMPILE_DEFINITIONS>
            JucePlugin_Build_Standalone=1 JUCE_MODAL_LOOPS_PERMITTED=1)
        target_compile_options(AutoPitchAllocationContract PRIVATE -fno-builtin -mmacosx-version-min=14.0)
        target_link_options(AutoPitchAllocationContract PRIVATE -mmacosx-version-min=14.0)
        target_link_libraries(AutoPitchAllocationContract PRIVATE SattariAutoPitch SattariAllocationAudit)
        if(SATTARI_AUTOPITCH_ENABLE_ARA)
            target_sources(AutoPitchAllocationContract PRIVATE
                ../../third_party/JUCE/modules/juce_audio_plugin_client/juce_audio_plugin_client_ARA.cpp)
        endif()
        add_test(NAME AutoPitchAllocationContract COMMAND AutoPitchAllocationContract)
        set_tests_properties(AutoPitchAllocationContract PROPERTIES
            TIMEOUT 300 LABELS "contract;auto-pitch;realtime;allocation" RUN_SERIAL TRUE)
        target_compile_definitions(AutoPitchStudioReacquisitionContract PRIVATE SATTARI_STUDIO_ALLOCATION_AUDIT=1)
        target_compile_options(AutoPitchStudioReacquisitionContract PRIVATE -fno-builtin -mmacosx-version-min=14.0)
        target_link_options(AutoPitchStudioReacquisitionContract PRIVATE -mmacosx-version-min=14.0)
        target_link_libraries(AutoPitchStudioReacquisitionContract PRIVATE SattariAllocationAudit)
        if(TARGET sattari_rubberband)
            add_executable(AutoPitchResamplerCapacityContract EXCLUDE_FROM_ALL
                tests/resampler_capacity_contract.cpp)
            target_include_directories(AutoPitchResamplerCapacityContract PRIVATE
                ../../third_party/rubberband/src/common)
            target_compile_features(AutoPitchResamplerCapacityContract PRIVATE cxx_std_17)
            target_compile_options(AutoPitchResamplerCapacityContract PRIVATE -fno-builtin -mmacosx-version-min=14.0)
            target_link_options(AutoPitchResamplerCapacityContract PRIVATE -mmacosx-version-min=14.0)
            target_link_libraries(AutoPitchResamplerCapacityContract PRIVATE sattari_rubberband SattariAllocationAudit)
            add_test(NAME AutoPitchResamplerCapacityContract COMMAND AutoPitchResamplerCapacityContract)
            set_tests_properties(AutoPitchResamplerCapacityContract PROPERTIES
                TIMEOUT 300 LABELS "contract;auto-pitch;realtime;allocation" RUN_SERIAL TRUE)
        endif()
    endif()
    if(TARGET sattari_rubberband)
        add_executable(AutoPitchRationalSearchContract EXCLUDE_FROM_ALL
            tests/rubberband_rational_search_contract.cpp)
        target_include_directories(AutoPitchRationalSearchContract PRIVATE
            ../../third_party/rubberband/src)
        target_compile_features(AutoPitchRationalSearchContract PRIVATE cxx_std_17)
        target_link_libraries(AutoPitchRationalSearchContract PRIVATE sattari_rubberband)
        add_test(NAME AutoPitchRationalSearchContract COMMAND AutoPitchRationalSearchContract)
        set_tests_properties(AutoPitchRationalSearchContract PROPERTIES
            TIMEOUT 300 LABELS "contract;auto-pitch;resampler")
        add_executable(AutoPitchClassifierResetContract EXCLUDE_FROM_ALL
            tests/rubberband_classifier_reset_contract.cpp)
        target_include_directories(AutoPitchClassifierResetContract PRIVATE
            ../../third_party/rubberband/src)
        target_compile_features(AutoPitchClassifierResetContract PRIVATE cxx_std_17)
        target_compile_definitions(AutoPitchClassifierResetContract PRIVATE NO_TIMING NO_TIMING_COMPLETE_NOOP)
        add_test(NAME AutoPitchClassifierResetContract COMMAND AutoPitchClassifierResetContract)
        set_tests_properties(AutoPitchClassifierResetContract PROPERTIES
            TIMEOUT 30 LABELS "contract;auto-pitch;realtime;reset")
        add_executable(AutoPitchRubberBandGuidanceResetContract EXCLUDE_FROM_ALL
            tests/rubberband_guidance_reset_contract.cpp)
        target_compile_features(AutoPitchRubberBandGuidanceResetContract PRIVATE cxx_std_17)
        target_link_libraries(AutoPitchRubberBandGuidanceResetContract PRIVATE sattari_rubberband)
        add_test(NAME AutoPitchRubberBandGuidanceResetContract COMMAND AutoPitchRubberBandGuidanceResetContract)
        set_tests_properties(AutoPitchRubberBandGuidanceResetContract PROPERTIES
            TIMEOUT 1200 LABELS "contract;auto-pitch;reset")
        add_executable(AutoPitchRubberBandSourceAlignmentContract EXCLUDE_FROM_ALL
            tests/rubberband_source_alignment_contract.cpp)
        target_link_libraries(AutoPitchRubberBandSourceAlignmentContract PRIVATE sattari_rubberband)
        add_test(NAME AutoPitchRubberBandSourceAlignmentContract COMMAND AutoPitchRubberBandSourceAlignmentContract)
        set_tests_properties(AutoPitchRubberBandSourceAlignmentContract PROPERTIES
            TIMEOUT 120 LABELS "contract;auto-pitch;latency")
        add_executable(AutoPitchResamplerPhaseContract EXCLUDE_FROM_ALL
            tests/rubberband_phase_carry_contract.cpp)
        target_link_libraries(AutoPitchResamplerPhaseContract PRIVATE sattari_rubberband)
        add_executable(AutoPitchResamplerContinuityContract EXCLUDE_FROM_ALL
            tests/rubberband_continuity_contract.cpp)
        target_link_libraries(AutoPitchResamplerContinuityContract PRIVATE sattari_rubberband)
        add_test(NAME AutoPitchResamplerContinuityContract COMMAND AutoPitchResamplerContinuityContract)
        add_test(NAME AutoPitchResamplerPhaseCarry COMMAND AutoPitchResamplerPhaseContract)
        set_tests_properties(AutoPitchResamplerPhaseCarry PROPERTIES
            TIMEOUT 120 LABELS "contract;auto-pitch;non-stemdeck")
    endif()
    add_test(NAME AutoPitchAutoKeyEvidence COMMAND AutoPitchCoreContract --autokey-evidence)
    set_tests_properties(AutoPitchAutoKeyEvidence PROPERTIES
        TIMEOUT 180 LABELS "contract;auto-pitch;non-stemdeck" RUN_SERIAL TRUE)
    add_test(NAME AutoPitchCore COMMAND AutoPitchCoreContract)
    set_tests_properties(AutoPitchCore PROPERTIES
        TIMEOUT 900 LABELS "contract;auto-pitch;recovery" RUN_SERIAL TRUE)
    add_test(NAME AutoPitchNoHarmFast COMMAND AutoPitchNoHarm
        --check 1 --check 2 --check 3 --check 4 --check 5 --check 6 --check 7)
    add_test(NAME AutoPitchStudioRateIntegrity COMMAND AutoPitchNoHarm --check 9)
    add_test(NAME AutoPitchStudioLatencyTruth COMMAND AutoPitchNoHarm --check 10)
    add_test(NAME AutoPitchTransposeTiming COMMAND AutoPitchNoHarm --check 11)
    add_test(NAME AutoPitchStudioRealtimeSafety COMMAND AutoPitchNoHarm --check 12)
    set_tests_properties(AutoPitchNoHarmFast AutoPitchStudioRateIntegrity
        AutoPitchStudioLatencyTruth AutoPitchStudioRealtimeSafety
        PROPERTIES TIMEOUT 900 LABELS "contract;auto-pitch;non-stemdeck" RUN_SERIAL TRUE)
    # The complete preset/state/automation matrix takes about 19 minutes on
    # the qualification Mac. These are wall-clock limits, not audio-quality
    # tolerances; retain every assertion on slower machines and under Rosetta.
    set_tests_properties(AutoPitchNoHarmFast PROPERTIES TIMEOUT 3600)
    set_tests_properties(AutoPitchStudioRateIntegrity AutoPitchTransposeTiming
        PROPERTIES TIMEOUT 1800 LABELS "contract;auto-pitch;non-stemdeck" RUN_SERIAL TRUE)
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
        SATTARI_REPO_ROOT="${CMAKE_SOURCE_DIR}")

target_link_libraries(AutoPitchBench
    PRIVATE
        SattariAutoPitchModelData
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
        SATTARI_REPO_ROOT="${CMAKE_SOURCE_DIR}")
target_link_libraries(AutoPitchObjectiveBench
    PRIVATE
        SattariAutoPitchModelData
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
