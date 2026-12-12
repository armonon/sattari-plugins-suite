cmake_minimum_required(VERSION 3.22)
project(GFunk VERSION 0.1.0 LANGUAGES C CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_OSX_DEPLOYMENT_TARGET 12.0 CACHE STRING "")
set(JUCE_PATH "/Users/lillypad/Downloads/sattari-plugins-main/third_party/JUCE" CACHE PATH "Verified existing JUCE checkout")
add_subdirectory("${JUCE_PATH}" "${CMAKE_BINARY_DIR}/JUCE")
# Adapted from suite SattariPlugin.cmake: synth role, MIDI, AU/VST3/Standalone.
# Staged only. Never copies into installed plugin folders.
juce_add_plugin(GFunk COMPANY_NAME "Sattari" BUNDLE_ID "com.sattari.gfunk.prototype"
 PLUGIN_MANUFACTURER_CODE Satr PLUGIN_CODE Gf01 PRODUCT_NAME "G Funk Prototype"
 IS_SYNTH TRUE NEEDS_MIDI_INPUT TRUE NEEDS_MIDI_OUTPUT FALSE IS_MIDI_EFFECT FALSE
 COPY_PLUGIN_AFTER_BUILD FALSE FORMATS AU VST3 Standalone)
juce_generate_juce_header(GFunk)
target_sources(GFunk PRIVATE src/PluginProcessor.cpp src/PluginEditor.cpp)
target_include_directories(GFunk PUBLIC src vendor)
target_compile_definitions(GFunk PUBLIC JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_VST3_CAN_REPLACE_VST2=0)
target_link_libraries(GFunk PRIVATE juce::juce_audio_utils juce::juce_dsp PUBLIC juce::juce_recommended_config_flags juce::juce_recommended_warning_flags)
add_executable(GFunkContract tests/contract.cpp)
target_link_libraries(GFunkContract PRIVATE GFunk)
target_include_directories(GFunkContract PRIVATE "${CMAKE_BINARY_DIR}/GFunk_artefacts/JuceLibraryCode")
target_include_directories(GFunkContract PRIVATE "${JUCE_PATH}/modules")
