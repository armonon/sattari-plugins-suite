# SPDX-License-Identifier: AGPL-3.0-or-later
cmake_minimum_required(VERSION 3.22)

include(${CMAKE_CURRENT_LIST_DIR}/../../cmake/SattariDeploymentTarget.cmake)
project(SATTARI_VOCAL_ENGINE_PLUGIN VERSION 0.4.0)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

include(${CMAKE_CURRENT_LIST_DIR}/../../cmake/SattariPlugin.cmake)
include(${CMAKE_CURRENT_LIST_DIR}/../../cmake/SattariRubberBand.cmake)

set(VOCAL_ENGINE_SOURCES
    src/Params.cpp
    src/Presets.cpp
    src/Assistant.cpp
    src/PluginProcessor.cpp
    src/PluginHistory.cpp
    src/PluginState.cpp
    src/PluginEditor.cpp
    src/EditorPanels.cpp
    src/ScopePanel.cpp
    src/rack/VeRack.cpp)

# Layers' pitch tracker and shifters come from sattari_audio_core (header-only). The rack's
# shared Face and Glass Choir modules use the vendored Rubber Band formant engine (GPLv2-or-later, combined here under AGPLv3; see LICENSE.md).
sattari_add_plugin(
    TARGET SattariVocalEngine
    SLUG vocal-engine
    PRODUCT_NAME "Sattari Vocal Engine"
    PLUGIN_CODE Ve01
    # Kept from the v0.3 test builds (when Lock followed MIDI) so the AU stays the same
    # component type and existing sessions still find it. MIDI is now ignored.
    NEEDS_MIDI_INPUT
    AU_MAIN_TYPE kAudioUnitType_MusicEffect
    SOURCES ${VOCAL_ENGINE_SOURCES})
sattari_enable_rubberband(SattariVocalEngine SATTARI_HAS_RUBBERBAND)

# juce::dsp snaps IIR state to zero at the end of every process call on x86 only (a no-op on
# ARM). Calls follow host block splits, so the snap made output depend on the host block size
# on Intel. processBlock already runs under ScopedNoDenormals, so the snap adds nothing.
# JUCE_USE_MP3AUDIOFORMAT: Match a Reference reads MP3 on every platform (macOS and Windows
# could already through the OS; Linux could not). JUCE's decoder is part of JUCE.
set(VOCAL_ENGINE_DEFINITIONS JUCE_DSP_ENABLE_SNAP_TO_ZERO=0 JUCE_USE_MP3AUDIOFORMAT=1)
target_compile_definitions(SattariVocalEngine PRIVATE ${VOCAL_ENGINE_DEFINITIONS})

# Offline render test: safety in every preset and mode, block-size determinism,
# no pitch correction, Motion, Performance Map, latency and state recall. --snapshot <png> renders the editor.
juce_add_console_app(VocalEngineRenderTest PRODUCT_NAME "VocalEngineRenderTest")
set_target_properties(VocalEngineRenderTest PROPERTIES EXCLUDE_FROM_ALL TRUE)
target_sources(VocalEngineRenderTest PRIVATE tests/render_test.cpp ${VOCAL_ENGINE_SOURCES})
target_compile_definitions(VocalEngineRenderTest PRIVATE
    JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 VE_HEADLESS_TEST=1 JucePlugin_VersionString="${PROJECT_VERSION}" ${VOCAL_ENGINE_DEFINITIONS}
    # Editor lifetime tests pump the message loop (MessageManager::runDispatchLoopUntil).
    JUCE_MODAL_LOOPS_PERMITTED=1)
target_link_libraries(VocalEngineRenderTest
    PRIVATE SattariAudioCore juce::juce_audio_utils juce::juce_dsp
    PUBLIC juce::juce_recommended_config_flags juce::juce_recommended_warning_flags)
juce_generate_juce_header(VocalEngineRenderTest)
sattari_enable_rubberband(VocalEngineRenderTest SATTARI_HAS_RUBBERBAND)
