# Sattari exact-bundle host matrix: loads the EXACT built AU/VST3 bundles by
# path (nothing installed) and runs the automatable part of the DAW acceptance
# matrix through JUCE's plugin hosting. Standalone project so it never touches
# the suite build:
#   cmake -S tools/host-matrix -B /tmp/sattari-host-matrix -G Ninja -DCMAKE_BUILD_TYPE=Release
#   cmake --build /tmp/sattari-host-matrix -j4
cmake_minimum_required(VERSION 3.22)
project(SattariHostMatrix VERSION 0.1.0 LANGUAGES C CXX OBJCXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_OSX_DEPLOYMENT_TARGET "11.0" CACHE STRING "")

add_subdirectory(${CMAKE_CURRENT_LIST_DIR}/../../third_party/JUCE ${CMAKE_BINARY_DIR}/JUCE EXCLUDE_FROM_ALL)

juce_add_console_app(SattariHostMatrix PRODUCT_NAME "SattariHostMatrix")
juce_generate_juce_header(SattariHostMatrix)
target_sources(SattariHostMatrix PRIVATE host_matrix.mm)
target_compile_definitions(SattariHostMatrix PRIVATE
    JUCE_PLUGINHOST_AU=1 JUCE_PLUGINHOST_VST3=1 JUCE_PLUGINHOST_VST=0 JUCE_PLUGINHOST_LADSPA=0
    JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_USE_CAMERA=0 JUCE_STANDALONE_APPLICATION=1)
target_link_libraries(SattariHostMatrix PRIVATE
    juce::juce_audio_utils juce::juce_audio_processors juce::juce_gui_extra
    "-framework AudioToolbox" "-framework CoreFoundation"
    juce::juce_recommended_config_flags juce::juce_recommended_warning_flags)
