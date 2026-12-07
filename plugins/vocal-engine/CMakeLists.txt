# SPDX-License-Identifier: AGPL-3.0-or-later
cmake_minimum_required(VERSION 3.22)

include(${CMAKE_CURRENT_LIST_DIR}/../../cmake/SattariDeploymentTarget.cmake)
project(SATTARI_VOCAL_ENGINE_PLUGIN VERSION 0.3.0)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

include(${CMAKE_CURRENT_LIST_DIR}/../../cmake/SattariPlugin.cmake)
include(${CMAKE_CURRENT_LIST_DIR}/../../cmake/SattariRubberBand.cmake)

set(VOCAL_ENGINE_SOURCES
    src/Params.cpp
    src/Presets.cpp
    src/Assistant.cpp
    src/PluginProcessor.cpp
    src/PluginEditor.cpp
    src/EditorPanels.cpp
    src/rack/VeRack.cpp)

# Lock runs Auto Pitch's Extreme Live engine (sattari_audio_core/SattariLivePitchEngine.h,
# header-only). The rack's shared Face and Glass Choir modules use the vendored Rubber
# Band formant engine (GPLv2-or-later, combined here under AGPLv3; see LICENSE.md).
sattari_add_plugin(
    TARGET SattariVocalEngine
    SLUG vocal-engine
    PRODUCT_NAME "Sattari Vocal Engine"
    PLUGIN_CODE Ve01
    SOURCES ${VOCAL_ENGINE_SOURCES})
sattari_enable_rubberband(SattariVocalEngine SATTARI_HAS_RUBBERBAND)

# Offline render test: safety in every preset and mode, block-size determinism,
# Lock accuracy, Performance Map, latency and state recall. --snapshot <png> renders the editor.
juce_add_console_app(VocalEngineRenderTest PRODUCT_NAME "VocalEngineRenderTest")
set_target_properties(VocalEngineRenderTest PROPERTIES EXCLUDE_FROM_ALL TRUE)
target_sources(VocalEngineRenderTest PRIVATE tests/render_test.cpp ${VOCAL_ENGINE_SOURCES})
target_compile_definitions(VocalEngineRenderTest PRIVATE
    JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 VE_HEADLESS_TEST=1)
target_link_libraries(VocalEngineRenderTest
    PRIVATE SattariAudioCore juce::juce_audio_utils juce::juce_dsp
    PUBLIC juce::juce_recommended_config_flags juce::juce_recommended_warning_flags)
juce_generate_juce_header(VocalEngineRenderTest)
sattari_enable_rubberband(VocalEngineRenderTest SATTARI_HAS_RUBBERBAND)
