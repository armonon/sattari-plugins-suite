cmake_minimum_required(VERSION 3.22)

# Never inherit the desktop deployment floor, Homebrew ONNX, VST3 packaging or
# universal macOS architecture detection. A device arm64 binary is not a Mac binary.
if(NOT CMAKE_SYSTEM_NAME STREQUAL "iOS")
    message(FATAL_ERROR "Native mobile target requires -DCMAKE_SYSTEM_NAME=iOS")
endif()
if(NOT CMAKE_OSX_DEPLOYMENT_TARGET)
    set(CMAKE_OSX_DEPLOYMENT_TARGET "16.0" CACHE STRING "Minimum iOS version")
endif()
project(StemDeckNativeMobile VERSION 0.5.0 LANGUAGES C CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

get_filename_component(STEMDECK_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)
include(${CMAKE_CURRENT_LIST_DIR}/../StemDeckSources.cmake)
add_subdirectory(${STEMDECK_ROOT}/third_party/JUCE ${CMAKE_BINARY_DIR}/juce)
add_subdirectory(${STEMDECK_ROOT}/core ${CMAKE_BINARY_DIR}/core EXCLUDE_FROM_ALL)
include(${STEMDECK_ROOT}/cmake/SattariRubberBand.cmake)
include(${STEMDECK_ROOT}/cmake/SattariTracktionEngine.cmake)

# Native standalone app: audio device/callback lifetime is JUCE's iOS backend.
# No WKWebView, remote URL, javascript audio fallback or microphone auto-grant.
juce_add_plugin(StemDeckNativeMobile
    COMPANY_NAME Sattari
    PRODUCT_NAME "STEMDECK Native Preview"
    BUNDLE_ID com.sattarimusic.stemdeck.native.mobile
    PLUGIN_MANUFACTURER_CODE Satr
    PLUGIN_CODE SdM1
    VERSION ${PROJECT_VERSION}
    FORMATS Standalone
    IS_SYNTH TRUE
    NEEDS_MIDI_INPUT TRUE
    NEEDS_MIDI_OUTPUT TRUE
    EDITOR_WANTS_KEYBOARD_FOCUS TRUE
    COPY_PLUGIN_AFTER_BUILD FALSE
    TARGETED_DEVICE_FAMILY "1,2"
    MICROPHONE_PERMISSION_ENABLED TRUE
    MICROPHONE_PERMISSION_TEXT "Record microphone or audio-interface inputs into your StemDeck performances."
    FILE_SHARING_ENABLED TRUE
    BACKGROUND_AUDIO_ENABLED FALSE
    ICON_BIG ${CMAKE_CURRENT_LIST_DIR}/Icon.png)
juce_generate_juce_header(StemDeckNativeMobile)
target_sources(StemDeckNativeMobile PRIVATE ${STEMDECK_PRODUCT_SOURCES})
target_include_directories(StemDeckNativeMobile PRIVATE
    ${CMAKE_CURRENT_LIST_DIR}/../src ${STEMDECK_ROOT}/core/include)
target_compile_definitions(StemDeckNativeMobile PUBLIC
    JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_DISPLAY_SPLASH_SCREEN=0
    JUCE_PLUGINHOST_AU=0 JUCE_PLUGINHOST_VST3=0 JUCE_PLUGINHOST_VST=0
    JUCE_PLUGINHOST_LV2=0 JUCE_VST3_CAN_REPLACE_VST2=0
    SATTARI_STEMDECK_NATIVE_MOBILE=1
    SATTARI_STEMDECK_HAS_ONNX=0 SATTARI_HAS_ONNX=0)
target_link_libraries(StemDeckNativeMobile PRIVATE
    SattariAudioCore juce::juce_audio_utils juce::juce_dsp sqlite3
    PUBLIC juce::juce_recommended_config_flags)
sattari_enable_rubberband(StemDeckNativeMobile SATTARI_STEMDECK_HAS_RUBBERBAND)
sattari_enable_tracktion_engine(StemDeckNativeMobile)

# Deliberately no desktop ONNX find_library fallback. Separation is unavailable
# until an iOS runtime/model budget is provided and qualified. Imported stems work.
set_target_properties(StemDeckNativeMobile_Standalone PROPERTIES
    XCODE_ATTRIBUTE_CODE_SIGN_STYLE Automatic
    XCODE_ATTRIBUTE_SUPPORTED_PLATFORMS "iphoneos iphonesimulator")
