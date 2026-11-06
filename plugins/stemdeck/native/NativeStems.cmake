# Shared native engine used by the actual JUCE app, not a subprocess or web demo.
include_guard(GLOBAL)
set(STEMDECK_NATIVE_DIR "${CMAKE_CURRENT_LIST_DIR}")
set(STEMDECK_COREML_PACKAGE "${STEMDECK_NATIVE_DIR}/Models/scnet_coreml.mlpackage"
    CACHE PATH "Pinned portable SCNet model package")

function(stemdeck_enable_native_stems product)
    if(NOT APPLE)
        message(FATAL_ERROR "Native SCNet requires an Apple target")
    endif()
    if(CMAKE_SYSTEM_NAME STREQUAL "iOS")
        set(model_platform iOS)
        set(minimum_os 17.0)
    else()
        set(model_platform macOS)
        set(minimum_os 14.0)
    endif()
    if(CMAKE_OSX_DEPLOYMENT_TARGET VERSION_LESS minimum_os)
        message(FATAL_ERROR "Native SCNet requires ${model_platform} ${minimum_os} or later")
    endif()
    if(NOT EXISTS "${STEMDECK_COREML_PACKAGE}/Manifest.json")
        message(FATAL_ERROR "Run python3 plugins/stemdeck/native/fetch_model.py before enabling native stems")
    endif()
    set(engine ${product}_NativeStems)
    add_library(${engine} STATIC
        "${STEMDECK_NATIVE_DIR}/AppleStemBridge.swift"
        "${STEMDECK_NATIVE_DIR}/Sources/AudioIO.swift"
        "${STEMDECK_NATIVE_DIR}/Sources/SCNetDSP.swift"
        "${STEMDECK_NATIVE_DIR}/Sources/SCNetSeparator.swift"
        "${STEMDECK_NATIVE_DIR}/Sources/SCNetSeparationJob.swift"
        "${STEMDECK_NATIVE_DIR}/Sources/StemWindowSource.swift")
    set_target_properties(${engine} PROPERTIES Swift_LANGUAGE_VERSION 5
        Swift_MODULE_NAME StemDeckNativeCore Swift_COMPILATION_MODE wholemodule
        POSITION_INDEPENDENT_CODE TRUE)
    target_link_libraries(${engine} PUBLIC "-framework CoreML" "-framework AVFoundation" "-framework Accelerate" "-framework Foundation")
    # Keep JUCE's final link on clang++ (its C++ flags are invalid for swiftc).
    # Swift object autolink records name the required runtime/compatibility libs.
    execute_process(COMMAND xcrun swiftc -print-target-info
        OUTPUT_VARIABLE swift_info RESULT_VARIABLE swift_info_result)
    if(NOT swift_info_result EQUAL 0)
        message(FATAL_ERROR "Unable to locate the selected Xcode Swift runtime")
    endif()
    string(JSON swift_runtime GET "${swift_info}" paths runtimeResourcePath)
    if(CMAKE_SYSTEM_NAME STREQUAL "iOS")
        if(CMAKE_OSX_SYSROOT MATCHES "simulator")
            set(swift_platform iphonesimulator)
        else()
            set(swift_platform iphoneos)
        endif()
    else()
        set(swift_platform macosx)
    endif()
    if(NOT CMAKE_GENERATOR STREQUAL "Xcode")
        # CMake's Ninja Swift rules do not apply OSX_DEPLOYMENT_TARGET. Without
        # an explicit triple they silently build for the host's newest OS.
        set(swift_arches ${CMAKE_OSX_ARCHITECTURES})
        list(LENGTH swift_arches swift_arch_count)
        if(swift_arch_count GREATER 1)
            message(FATAL_ERROR "Use the Xcode generator for universal native-stem builds")
        elseif(swift_arch_count EQUAL 1)
            list(GET swift_arches 0 swift_arch)
        else()
            string(JSON swift_arch GET "${swift_info}" target arch)
        endif()
        if(CMAKE_SYSTEM_NAME STREQUAL "iOS")
            set(swift_triple "${swift_arch}-apple-ios${CMAKE_OSX_DEPLOYMENT_TARGET}")
            if(swift_platform STREQUAL "iphonesimulator")
                string(APPEND swift_triple "-simulator")
            endif()
        else()
            set(swift_triple "${swift_arch}-apple-macosx${CMAKE_OSX_DEPLOYMENT_TARGET}")
        endif()
        execute_process(COMMAND xcrun --sdk "${swift_platform}" --show-sdk-path
            OUTPUT_VARIABLE swift_sdk OUTPUT_STRIP_TRAILING_WHITESPACE COMMAND_ERROR_IS_FATAL ANY)
        target_compile_options(${engine} PRIVATE -target "${swift_triple}" -sdk "${swift_sdk}")
    endif()
    target_link_directories(${engine} INTERFACE "${swift_runtime}/${swift_platform}")
    target_link_options(${engine} INTERFACE "LINKER:-rpath,/usr/lib/swift")
    target_link_libraries(${product} PRIVATE ${engine})
    target_compile_definitions(${product} PUBLIC SATTARI_STEMDECK_HAS_COREML=1)

    set(model_dir "${CMAKE_CURRENT_BINARY_DIR}/native-model-${model_platform}")
    set(model_stamp "${model_dir}/compiled.stamp")
    file(GLOB_RECURSE model_inputs CONFIGURE_DEPENDS "${STEMDECK_COREML_PACKAGE}/*")
    add_custom_command(OUTPUT "${model_stamp}"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${model_dir}"
        COMMAND xcrun coremlcompiler compile "${STEMDECK_COREML_PACKAGE}" "${model_dir}"
            --platform "${model_platform}" --deployment-target "${minimum_os}"
        COMMAND "${CMAKE_COMMAND}" -E touch "${model_stamp}"
        DEPENDS ${model_inputs} VERBATIM)
    add_custom_target(${product}_NativeModel DEPENDS "${model_stamp}")
    foreach(bundle IN LISTS ARGN)
        if(TARGET ${bundle})
            add_dependencies(${bundle} ${product}_NativeModel)
            if(CMAKE_SYSTEM_NAME STREQUAL "iOS")
                set(resources "$<TARGET_BUNDLE_DIR:${bundle}>")
            else()
                set(resources "$<TARGET_BUNDLE_CONTENT_DIR:${bundle}>/Resources")
            endif()
            add_custom_command(TARGET ${bundle} POST_BUILD
                COMMAND "${CMAKE_COMMAND}" -E copy_directory "${model_dir}/scnet_coreml.mlmodelc" "${resources}/scnet_coreml.mlmodelc"
                COMMAND "${CMAKE_COMMAND}" -E copy_directory "${STEMDECK_NATIVE_DIR}/Licenses" "${resources}/StemSeparationLicenses"
                VERBATIM)
            if(NOT CMAKE_SYSTEM_NAME STREQUAL "iOS" AND NOT CMAKE_GENERATOR STREQUAL "Xcode")
                # ld's arm64 executable signature does not seal bundle resources.
                # Developer builds need a valid local signature after model copy;
                # distribution signing remains the release pipeline's job.
                add_custom_command(TARGET ${bundle} POST_BUILD
                    COMMAND codesign --force --sign - "$<TARGET_BUNDLE_DIR:${bundle}>" VERBATIM)
            endif()
            # Xcode links C++ app targets with clang. Explicitly embed the Swift
            # runtime when deployment/device requirements call for it.
            set_target_properties(${bundle} PROPERTIES XCODE_ATTRIBUTE_ALWAYS_EMBED_SWIFT_STANDARD_LIBRARIES YES)
        endif()
    endforeach()
endfunction()
