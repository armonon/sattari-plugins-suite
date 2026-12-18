cmake_minimum_required(VERSION 3.28)
option(STEMDECK_MOBILE_DESKTOP_PREVIEW "Run the phone UI on macOS for QA" OFF)
option(STEMDECK_MOBILE_ONNX "Enable on-device background separation" OFF)
option(STEMDECK_MOBILE_BUNDLE_MODEL "Bundle the existing separation model" OFF)
option(STEMDECK_MOBILE_COREML "Enable native progressive four-stem separation" ON)
option(STEMDECK_MOBILE_NATIVE_QA "Include explicitly launched on-device stem QA probe" OFF)

# Never inherit the desktop deployment floor, Homebrew ONNX, VST3 packaging or
# universal macOS architecture detection. A device arm64 binary is not a Mac binary.
if(NOT CMAKE_SYSTEM_NAME STREQUAL "iOS" AND NOT STEMDECK_MOBILE_DESKTOP_PREVIEW)
    message(FATAL_ERROR "Native mobile target requires -DCMAKE_SYSTEM_NAME=iOS")
endif()
if(NOT CMAKE_OSX_DEPLOYMENT_TARGET)
    if(CMAKE_SYSTEM_NAME STREQUAL "iOS")
        set(CMAKE_OSX_DEPLOYMENT_TARGET "17.0" CACHE STRING "Minimum iOS version")
    else()
        set(CMAKE_OSX_DEPLOYMENT_TARGET "14.0" CACHE STRING "Minimum macOS version")
    endif()
endif()
project(StemDeckNativeMobile VERSION 0.6.0 LANGUAGES C CXX)
if(STEMDECK_MOBILE_COREML)
    enable_language(Swift)
    # The Swift bridge is a dependency of JUCE's C++ archive, not its linker.
    set(CMAKE_Swift_LINKER_PREFERENCE_PROPAGATES 0)
endif()
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

get_filename_component(STEMDECK_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)
include(${CMAKE_CURRENT_LIST_DIR}/../StemDeckSources.cmake)
# JUCE forwards this variable to its separately configured macOS juceaide host
# tool. iOS 17 is not a macOS deployment version; keep the host floor separate.
if(CMAKE_SYSTEM_NAME STREQUAL "iOS")
    set(stemdeck_device_deployment_target "${CMAKE_OSX_DEPLOYMENT_TARGET}")
    set(CMAKE_OSX_DEPLOYMENT_TARGET "14.0")
endif()
add_subdirectory(${STEMDECK_ROOT}/third_party/JUCE ${CMAKE_BINARY_DIR}/juce)
if(CMAKE_SYSTEM_NAME STREQUAL "iOS")
    set(CMAKE_OSX_DEPLOYMENT_TARGET "${stemdeck_device_deployment_target}")
endif()
add_subdirectory(${STEMDECK_ROOT}/core ${CMAKE_BINARY_DIR}/core EXCLUDE_FROM_ALL)
include(${STEMDECK_ROOT}/cmake/SattariRubberBand.cmake)

# Native standalone app: audio device/callback lifetime is JUCE's iOS backend.
# No WKWebView, remote URL, javascript audio fallback or microphone auto-grant.
juce_add_plugin(StemDeckNativeMobile
    COMPANY_NAME Sattari
    PRODUCT_NAME "Sattari Songboard"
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
    MICROPHONE_PERMISSION_TEXT "Record microphone or audio-interface inputs into your Sattari Songboard performances."
    FILE_SHARING_ENABLED TRUE
    BACKGROUND_AUDIO_ENABLED TRUE
    ICON_BIG ${CMAKE_CURRENT_LIST_DIR}/Icon.png)
juce_generate_juce_header(StemDeckNativeMobile)
target_sources(StemDeckNativeMobile PRIVATE ${STEMDECK_PRODUCT_SOURCES})
target_include_directories(StemDeckNativeMobile PUBLIC
    ${CMAKE_CURRENT_LIST_DIR}/../src ${STEMDECK_ROOT}/core/include
    ${STEMDECK_ROOT}/third_party/rubberband
    ${CMAKE_CURRENT_BINARY_DIR}/StemDeckNativeMobile_artefacts/JuceLibraryCode)
target_compile_definitions(StemDeckNativeMobile PUBLIC
    JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_DISPLAY_SPLASH_SCREEN=0
    JUCE_PLUGINHOST_AU=0 JUCE_PLUGINHOST_VST3=0 JUCE_PLUGINHOST_VST=0
    JUCE_PLUGINHOST_LV2=0 JUCE_VST3_CAN_REPLACE_VST2=0
    SATTARI_STEMDECK_NATIVE_MOBILE=1 JUCE_USE_CUSTOM_PLUGIN_STANDALONE_APP=1)
target_sources(StemDeckNativeMobile_Standalone PRIVATE MobileStandalone.cpp)
target_compile_definitions(StemDeckNativeMobile_Standalone PRIVATE
    SATTARI_STEMDECK_NATIVE_QA=$<BOOL:${STEMDECK_MOBILE_NATIVE_QA}>)
target_link_libraries(StemDeckNativeMobile PRIVATE
    SattariAudioCore juce::juce_audio_utils juce::juce_dsp sqlite3
    PUBLIC juce::juce_recommended_config_flags)
if(STEMDECK_MOBILE_COREML)
    include(${CMAKE_CURRENT_LIST_DIR}/../native/NativeStems.cmake)
    stemdeck_enable_native_stems(StemDeckNativeMobile StemDeckNativeMobile_Standalone)
else()
    target_compile_definitions(StemDeckNativeMobile PUBLIC SATTARI_STEMDECK_HAS_COREML=0)
endif()
sattari_enable_rubberband(StemDeckNativeMobile SATTARI_STEMDECK_HAS_RUBBERBAND)
if(SATTARI_USE_RUBBERBAND AND TARGET sattari_rubberband)
    target_compile_definitions(StemDeckNativeMobile INTERFACE SATTARI_STEMDECK_HAS_RUBBERBAND=1)
else()
    target_compile_definitions(StemDeckNativeMobile INTERFACE SATTARI_STEMDECK_HAS_RUBBERBAND=0)
endif()

# Optional legacy ONNX path. Native progressive separation uses Core ML above;
# never resolve a desktop ONNX dylib while building an iPhone target.
if(STEMDECK_MOBILE_ONNX)
    set(ORT_ROOT "${STEMDECK_ROOT}/third_party/onnxruntime-ios-1.24.2")
    if(CMAKE_SYSTEM_NAME STREQUAL "iOS")
        if(CMAKE_OSX_SYSROOT MATCHES "[Ss]imulator")
            set(ORT_SLICE "ios-arm64_x86_64-simulator")
        else()
            set(ORT_SLICE "ios-arm64")
        endif()
    else()
        set(ORT_SLICE "macos-arm64_x86_64")
    endif()
    set(ORT_FRAMEWORK "${ORT_ROOT}/onnxruntime.xcframework/${ORT_SLICE}/onnxruntime.framework")
    if(NOT EXISTS "${ORT_FRAMEWORK}/onnxruntime")
        message(FATAL_ERROR "Run scripts/fetch-stemdeck-ios-runtime.py before enabling ONNX")
    endif()
    target_include_directories(StemDeckNativeMobile PUBLIC "${ORT_ROOT}/Headers")
    target_link_libraries(StemDeckNativeMobile PRIVATE "${ORT_FRAMEWORK}" "-framework CoreML" "-framework Accelerate")
    target_compile_definitions(StemDeckNativeMobile PUBLIC SATTARI_STEMDECK_HAS_ONNX=1 SATTARI_HAS_ONNX=1)
else()
    target_compile_definitions(StemDeckNativeMobile PUBLIC SATTARI_STEMDECK_HAS_ONNX=0 SATTARI_HAS_ONNX=0)
endif()
if(STEMDECK_MOBILE_BUNDLE_MODEL)
    if(NOT STEMDECK_MOBILE_ONNX)
        message(FATAL_ERROR "Model bundling requires STEMDECK_MOBILE_ONNX")
    endif()
    set(model "${STEMDECK_ROOT}/models/neural-model.onnx")
    if(NOT EXISTS "${model}")
        message(FATAL_ERROR "No model provisioned at ${model}")
    endif()
    target_sources(StemDeckNativeMobile_Standalone PRIVATE "${model}")
    set_source_files_properties("${model}" PROPERTIES MACOSX_PACKAGE_LOCATION Resources)
endif()
if(CMAKE_SYSTEM_NAME STREQUAL "iOS")
    target_sources(StemDeckNativeMobile PRIVATE MobileInsets.mm)
    set_target_properties(StemDeckNativeMobile_Standalone PROPERTIES
        XCODE_ATTRIBUTE_CODE_SIGN_STYLE Automatic
        XCODE_ATTRIBUTE_SUPPORTED_PLATFORMS "iphoneos iphonesimulator")
else()
    target_compile_definitions(StemDeckNativeMobile PUBLIC JUCE_MODAL_LOOPS_PERMITTED=1)
    enable_testing()
    foreach(pair
        "StemDeckMobileRender|stemdeck_mobile_render.cpp"
        "StemDeckStemPerformanceProbe|stemdeck_stem_performance_probe.cpp"
        "StemDeckNativeCoreML|stemdeck_native_coreml.cpp"
        "StemDeckMobileLibraryContract|stemdeck_mobile_library.cpp"
        "StemDeckMobileLibraryCarryover|stemdeck_mobile_library_carryover.cpp"
        "StemDeckMobileArrangementContract|stemdeck_mobile_arrangement.cpp"
        "StemDeckMobileVoiceFx|stemdeck_mobile_voice_fx.cpp"
        "StemDeckMobileWorkflow|stemdeck_mobile_workflow.cpp"
        "StemDeckMobileFlow|stemdeck_mobile_flow.cpp"
        "StemDeckRecordingHealth|stemdeck_recording_health.cpp"
        "StemDeckChannelIdentity|stemdeck_channel_identity.cpp"
        "StemDeckLoadLatency|stemdeck_loadlatency.cpp"
        "StemDeckStemFx|stemdeck_stemfx.cpp"
        "StemDeckMobileLayout|stemdeck_mobile_layout.cpp"
        "StemDeckMidiExpressionContract|stemdeck_midi_expression.cpp"
        "StemDeckMusicalScenes|stemdeck_musical_scenes.cpp"
        "StemDeckPerformanceReuse|stemdeck_performance_reuse.cpp")
        string(REPLACE "|" ";" fields "${pair}")
        list(GET fields 0 target)
        list(GET fields 1 source)
        if(EXISTS "${CMAKE_CURRENT_LIST_DIR}/../tests/${source}")
            add_executable(${target} EXCLUDE_FROM_ALL "${CMAKE_CURRENT_LIST_DIR}/../tests/${source}")
            target_include_directories(${target} PRIVATE "${STEMDECK_ROOT}/third_party/JUCE/modules")
            target_link_libraries(${target} PRIVATE StemDeckNativeMobile)
            if(NOT target STREQUAL "StemDeckMobileRender" AND NOT target STREQUAL "StemDeckStemPerformanceProbe" AND NOT target STREQUAL "StemDeckNativeCoreML")
                add_test(NAME ${target} COMMAND ${target})
                set_tests_properties(${target} PROPERTIES
                    ENVIRONMENT "SATTARI_STEMDECK_COREML_MODEL=/nonexistent/stemdeck-test.mlmodelc;SATTARI_STEMDECK_NEURAL_MODEL=/nonexistent/stemdeck-test.onnx;SATTARI_STEMDECK_BEAT_MODEL=/nonexistent/stemdeck-test.onnx;SATTARI_STEMDECK_KEY_MODEL=/nonexistent/stemdeck-test.onnx;SATTARI_STEMDECK_SEPARATOR_CMD=/usr/bin/false"
                    TIMEOUT 180)
            endif()
        endif()
    endforeach()
endif()
