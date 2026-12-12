cmake_minimum_required(VERSION 3.22)

include(${CMAKE_CURRENT_LIST_DIR}/../../cmake/SattariDeploymentTarget.cmake)
project(SATTARI_POLY_PLUGIN VERSION 0.1.4)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

include(${CMAKE_CURRENT_LIST_DIR}/../../cmake/SattariPlugin.cmake)
include(${CMAKE_CURRENT_LIST_DIR}/../../cmake/SattariRubberBand.cmake)
include(${CMAKE_CURRENT_LIST_DIR}/../../cmake/SattariOnnx.cmake)
include(${CMAKE_CURRENT_LIST_DIR}/../../cmake/SattariSignalsmith.cmake)
include(${CMAKE_CURRENT_LIST_DIR}/../../cmake/SattariElastique.cmake)
include(${CMAKE_CURRENT_LIST_DIR}/../../cmake/SattariTuningCandidate.cmake)

set(POLY_AUTOPITCH_DIR "${CMAKE_CURRENT_LIST_DIR}/../auto-pitch")
set(SATTARI_AUTOPITCH_PRINT_ENGINE "RUBBERBAND" CACHE STRING
    "POLY print engine: RUBBERBAND (qualified) or SIGNALSMITH (experimental)")
set_property(CACHE SATTARI_AUTOPITCH_PRINT_ENGINE PROPERTY STRINGS RUBBERBAND SIGNALSMITH)
string(TOUPPER "${SATTARI_AUTOPITCH_PRINT_ENGINE}" _poly_print_engine)
if(NOT _poly_print_engine STREQUAL "RUBBERBAND"
   AND NOT _poly_print_engine STREQUAL "SIGNALSMITH")
    message(FATAL_ERROR
        "Invalid SATTARI_AUTOPITCH_PRINT_ENGINE='${SATTARI_AUTOPITCH_PRINT_ENGINE}'. "
        "Choose RUBBERBAND or SIGNALSMITH.")
endif()

if(_poly_print_engine STREQUAL "RUBBERBAND")
    if(NOT SATTARI_USE_RUBBERBAND
       OR NOT EXISTS "${CMAKE_CURRENT_LIST_DIR}/../../third_party/rubberband/single/RubberBandSingle.cpp")
        message(FATAL_ERROR
            "POLY is pinned to RUBBERBAND, but the qualified engine is unavailable.")
    endif()
    set(_poly_print_signalsmith 0)
else()
    if(NOT SATTARI_USE_SIGNALSMITH
       OR NOT EXISTS "${CMAKE_CURRENT_LIST_DIR}/../../third_party/signalsmith-stretch/signalsmith-stretch.h")
        message(FATAL_ERROR
            "POLY is pinned to SIGNALSMITH, but the experimental engine is unavailable.")
    endif()
    set(_poly_print_signalsmith 1)
endif()

sattari_add_plugin(
    TARGET SattariPoly
    SLUG poly
    PRODUCT_NAME "POLY"
    PLUGIN_CODE Poly
    VERSION ${PROJECT_VERSION}
    CANDIDATE_ID ${SATTARI_TUNING_CANDIDATE_ID}
    NEEDS_MIDI_INPUT
    AU_MAIN_TYPE kAudioUnitType_Effect
    EDITOR_WANTS_KEYBOARD_FOCUS
    FORMATS AU VST3
    SOURCES
        "${POLY_AUTOPITCH_DIR}/src/PluginProcessor.cpp"
        "${POLY_AUTOPITCH_DIR}/src/PluginEditor.cpp")

if(TARGET SattariPoly_VST3)
    target_compile_definitions(SattariPoly_VST3 PRIVATE
        SATTARI_VST3_SIGNED_PROJECT_TIME=1)
endif()
if(TARGET SattariPoly_AU)
    target_compile_definitions(SattariPoly_AU PRIVATE
        SATTARI_AU_SIGNED_PROJECT_TIME=1)
endif()

if(NOT TARGET SattariAutoPitchModelData)
    juce_add_binary_data(SattariAutoPitchModelData
        HEADER_NAME SattariAutoPitchModelData.h
        NAMESPACE SattariAutoPitchModelData
        SOURCES
            "${POLY_AUTOPITCH_DIR}/models/crepe.onnx"
            "${POLY_AUTOPITCH_DIR}/models/CREPE-LICENSE.txt")
endif()

target_include_directories(SattariPoly PRIVATE "${POLY_AUTOPITCH_DIR}/src")
include("${POLY_AUTOPITCH_DIR}/Fonts.cmake")
target_link_libraries(SattariPoly PRIVATE SattariAutoPitchModelData SattariAutoPitchFonts)
target_compile_definitions(SattariPoly PRIVATE
    SATTARI_AUTOPITCH_POLY_VARIANT=1
    SATTARI_AUTOPITCH_PRINT_SIGNALSMITH=${_poly_print_signalsmith})
sattari_enable_rubberband(SattariPoly SATTARI_AUTOPITCH_HAS_RUBBERBAND)
sattari_enable_onnx(SattariPoly SATTARI_HAS_ONNX)
sattari_enable_elastique(SattariPoly SATTARI_AUTOPITCH_HAS_ELASTIQUE)
sattari_enable_signalsmith(SattariPoly SATTARI_AUTOPITCH_HAS_SIGNALSMITH)

add_executable(PolyCoreContract EXCLUDE_FROM_ALL
    tests/poly_core_contract.cpp
    "${POLY_AUTOPITCH_DIR}/src/PluginProcessor.cpp"
    "${POLY_AUTOPITCH_DIR}/src/PluginEditor.cpp")
add_dependencies(PolyCoreContract SattariPoly)
target_include_directories(PolyCoreContract PRIVATE
    "${POLY_AUTOPITCH_DIR}/src"
    "${POLY_AUTOPITCH_DIR}/tests"
    "${CMAKE_CURRENT_BINARY_DIR}/SattariPoly_artefacts/JuceLibraryCode"
    $<TARGET_PROPERTY:SattariPoly,INCLUDE_DIRECTORIES>)
target_compile_definitions(PolyCoreContract PRIVATE
    $<TARGET_PROPERTY:SattariPoly,COMPILE_DEFINITIONS>
    JUCE_MODAL_LOOPS_PERMITTED=1)
target_link_libraries(PolyCoreContract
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
target_compile_definitions(PolyCoreContract PRIVATE
    SATTARI_AUTOPITCH_PRINT_SIGNALSMITH=${_poly_print_signalsmith})
sattari_enable_rubberband(PolyCoreContract SATTARI_AUTOPITCH_HAS_RUBBERBAND)
sattari_enable_onnx(PolyCoreContract SATTARI_HAS_ONNX)
sattari_enable_elastique(PolyCoreContract SATTARI_AUTOPITCH_HAS_ELASTIQUE)
sattari_enable_signalsmith(PolyCoreContract SATTARI_AUTOPITCH_HAS_SIGNALSMITH)

add_executable(PolyEditorContract EXCLUDE_FROM_ALL
    "${POLY_AUTOPITCH_DIR}/tests/editor_ui_contract.cpp"
    "${POLY_AUTOPITCH_DIR}/src/PluginProcessor.cpp"
    "${POLY_AUTOPITCH_DIR}/src/PluginEditor.cpp")
add_dependencies(PolyEditorContract SattariPoly)
target_include_directories(PolyEditorContract PRIVATE
    "${POLY_AUTOPITCH_DIR}/src"
    "${POLY_AUTOPITCH_DIR}/tests"
    "${CMAKE_CURRENT_BINARY_DIR}/SattariPoly_artefacts/JuceLibraryCode"
    $<TARGET_PROPERTY:SattariPoly,INCLUDE_DIRECTORIES>)
target_compile_definitions(PolyEditorContract PRIVATE
    $<TARGET_PROPERTY:SattariPoly,COMPILE_DEFINITIONS>
    JUCE_MODAL_LOOPS_PERMITTED=1)
target_link_libraries(PolyEditorContract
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
target_compile_definitions(PolyEditorContract PRIVATE
    SATTARI_AUTOPITCH_PRINT_SIGNALSMITH=${_poly_print_signalsmith})
sattari_enable_rubberband(PolyEditorContract SATTARI_AUTOPITCH_HAS_RUBBERBAND)
sattari_enable_onnx(PolyEditorContract SATTARI_HAS_ONNX)
sattari_enable_elastique(PolyEditorContract SATTARI_AUTOPITCH_HAS_ELASTIQUE)
sattari_enable_signalsmith(PolyEditorContract SATTARI_AUTOPITCH_HAS_SIGNALSMITH)

include(CTest)
if(BUILD_TESTING)
    add_test(NAME PolyCore COMMAND PolyCoreContract)
    add_test(NAME PolyEditor COMMAND PolyEditorContract)
    set_tests_properties(PolyEditor PROPERTIES TIMEOUT 600 RUN_SERIAL TRUE)
endif()

