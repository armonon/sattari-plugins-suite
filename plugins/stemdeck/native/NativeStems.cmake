# Shared native engine used by the actual JUCE app, not a subprocess or web demo.
include_guard(GLOBAL)
set(STEMDECK_NATIVE_DIR "${CMAKE_CURRENT_LIST_DIR}")
set(STEMDECK_COREML_PACKAGE "${STEMDECK_NATIVE_DIR}/Models/scnet_coreml.mlpackage"
    CACHE PATH "Pinned portable SCNet model package")

# ld's arm64 executable signature does not seal bundle resources, and it leaves Intel
# code unsigned. Developer builds need a valid local signature, helper included (--deep);
# distribution signing remains the release pipeline's job.
function(stemdeck_sign_developer_bundle bundle)
    add_custom_command(TARGET ${bundle} POST_BUILD
        COMMAND codesign --force --deep --sign - "$<TARGET_BUNDLE_DIR:${bundle}>" VERBATIM)
endfunction()

function(stemdeck_enable_native_stems product)
    if(NOT APPLE)
        message(FATAL_ERROR "Native SCNet requires an Apple target")
    endif()
    if(CMAKE_SYSTEM_NAME STREQUAL "iOS")
        set(model_platform iOS)
        set(minimum_os 17.0)
    else()
        set(model_platform macOS)
        # The floor of the model (spec 7) and of every API the engine uses. The
        # app only turns the engine on at macOS 14 (stemdeck::nativeStemsSupportedHere).
        set(minimum_os 13.0)
    endif()
    if(CMAKE_OSX_DEPLOYMENT_TARGET VERSION_LESS minimum_os)
        message(FATAL_ERROR "Native SCNet requires a ${model_platform} ${minimum_os} or later deployment target "
            "(this build: ${CMAKE_OSX_DEPLOYMENT_TARGET}). Raise it, or pass -DSTEMDECK_NATIVE_COREML=OFF.")
    endif()
    if(model_platform STREQUAL "macOS")
        # Swift has no Float16 on Intel Macs, so the engine exists for Apple Silicon
        # only. A universal build carries it in the arm64 slice; Intel uses ONNX.
        set(mac_arches ${CMAKE_OSX_ARCHITECTURES})
        if(NOT mac_arches)
            set(mac_arches ${CMAKE_SYSTEM_PROCESSOR})
        endif()
        if(NOT "arm64" IN_LIST mac_arches)
            message(STATUS "StemDeck: no Apple Silicon slice in this build, so no native Core ML stems (ONNX is used)")
            target_compile_definitions(${product} PUBLIC SATTARI_STEMDECK_HAS_COREML=0)
            return()
        endif()
    endif()
    if(NOT EXISTS "${STEMDECK_COREML_PACKAGE}/Manifest.json")
        message(FATAL_ERROR "The native stem model is missing: ${STEMDECK_COREML_PACKAGE}\n"
            "Run: python3 plugins/stemdeck/native/fetch_model.py (34.5 MB, SHA-256 checked).\n"
            "To build without native Core ML stems, pass -DSTEMDECK_NATIVE_COREML=OFF.")
    endif()
    set(engine ${product}_NativeStems)
    set(engine_sources
        "${STEMDECK_NATIVE_DIR}/AppleStemBridge.swift"
        "${STEMDECK_NATIVE_DIR}/Sources/AudioIO.swift"
        "${STEMDECK_NATIVE_DIR}/Sources/SCNetDSP.swift"
        "${STEMDECK_NATIVE_DIR}/Sources/SCNetSeparator.swift"
        "${STEMDECK_NATIVE_DIR}/Sources/SCNetSeparationJob.swift"
        "${STEMDECK_NATIVE_DIR}/Sources/StemWindowSource.swift")
    set(engine_frameworks "-framework CoreML" "-framework AVFoundation" "-framework Accelerate" "-framework Foundation")
    execute_process(COMMAND xcrun swiftc -print-target-info
        OUTPUT_VARIABLE swift_info RESULT_VARIABLE swift_info_result ERROR_QUIET)
    if(NOT swift_info_result EQUAL 0)
        message(FATAL_ERROR "Native SCNet needs the Swift compiler, which comes with Xcode. Install Xcode, "
            "or pass -DSTEMDECK_NATIVE_COREML=OFF to build without native Core ML stems.")
    endif()
    string(JSON swift_runtime GET "${swift_info}" paths runtimeResourcePath)
    if(CMAKE_SYSTEM_NAME STREQUAL "iOS")
        if(CMAKE_OSX_SYSROOT MATCHES "[Ss]imulator")
            set(swift_platform iphonesimulator)
        else()
            set(swift_platform iphoneos)
        endif()
    else()
        set(swift_platform macosx)
    endif()
    execute_process(COMMAND xcrun --sdk "${swift_platform}" --show-sdk-path
        OUTPUT_VARIABLE swift_sdk OUTPUT_STRIP_TRAILING_WHITESPACE COMMAND_ERROR_IS_FATAL ANY)
    if(model_platform STREQUAL "macOS")
        # Built by swiftc directly, arm64 only. CMake's own Swift rules cannot make one
        # slice of a universal build, and ignore the deployment target under Ninja.
        set(engine_dir "${CMAKE_CURRENT_BINARY_DIR}/native-engine-macOS")
        set(engine_lib "${engine_dir}/lib${engine}.a")
        file(MAKE_DIRECTORY "${engine_dir}")
        add_custom_command(OUTPUT "${engine_lib}"
            COMMAND "${CMAKE_COMMAND}" -E rm -f "${engine_lib}"
            COMMAND xcrun swiftc -emit-library -static -parse-as-library -O -whole-module-optimization
                -swift-version 5 -module-name StemDeckNativeCore
                -target "arm64-apple-macosx${CMAKE_OSX_DEPLOYMENT_TARGET}" -sdk "${swift_sdk}"
                -module-cache-path "${engine_dir}/ModuleCache"
                -o "${engine_lib}" ${engine_sources}
            DEPENDS ${engine_sources} WORKING_DIRECTORY "${engine_dir}"
            COMMENT "Compiling the native Core ML stem engine (arm64, macOS ${CMAKE_OSX_DEPLOYMENT_TARGET}+)" VERBATIM)
        add_custom_target(${engine}_Build DEPENDS "${engine_lib}")
        add_library(${engine} STATIC IMPORTED GLOBAL)
        set_target_properties(${engine} PROPERTIES IMPORTED_LOCATION "${engine_lib}")
        add_dependencies(${engine} ${engine}_Build)
        add_dependencies(${product} ${engine}_Build)
        target_link_libraries(${engine} INTERFACE ${engine_frameworks})
        target_link_directories(${engine} INTERFACE "${swift_sdk}/usr/lib/swift")
    else()
        add_library(${engine} STATIC ${engine_sources})
        set_target_properties(${engine} PROPERTIES Swift_LANGUAGE_VERSION 5
            Swift_MODULE_NAME StemDeckNativeCore Swift_COMPILATION_MODE wholemodule
            POSITION_INDEPENDENT_CODE TRUE)
        target_link_libraries(${engine} PUBLIC ${engine_frameworks})
        # Keep JUCE's final link on clang++ (its C++ flags are invalid for swiftc).
        # Swift object autolink records name the required runtime/compatibility libs.
        if(NOT CMAKE_GENERATOR STREQUAL "Xcode")
            # CMake's Ninja Swift rules do not apply OSX_DEPLOYMENT_TARGET. Without
            # an explicit triple they silently build for the host's newest OS.
            set(swift_arches ${CMAKE_OSX_ARCHITECTURES})
            list(LENGTH swift_arches swift_arch_count)
            if(swift_arch_count GREATER 1)
                message(FATAL_ERROR "Use the Xcode generator for multi-architecture iOS native-stem builds")
            elseif(swift_arch_count EQUAL 1)
                list(GET swift_arches 0 swift_arch)
            else()
                string(JSON swift_arch GET "${swift_info}" target arch)
            endif()
            set(swift_triple "${swift_arch}-apple-ios${CMAKE_OSX_DEPLOYMENT_TARGET}")
            if(swift_platform STREQUAL "iphonesimulator")
                string(APPEND swift_triple "-simulator")
            endif()
            target_compile_options(${engine} PRIVATE -target "${swift_triple}" -sdk "${swift_sdk}")
        endif()
    endif()
    target_link_directories(${engine} INTERFACE "${swift_runtime}/${swift_platform}")
    target_link_options(${engine} INTERFACE "LINKER:-rpath,/usr/lib/swift")
    target_link_libraries(${product} PRIVATE ${engine})
    target_compile_definitions(${product} PUBLIC SATTARI_STEMDECK_HAS_COREML=1)

    # coremlcompiler ships with Xcode, not the Command Line Tools. Find it even when
    # xcode-select points at the Command Line Tools (a common developer setup).
    if(NOT STEMDECK_COREMLCOMPILER)
        execute_process(COMMAND xcrun --find coremlcompiler
            OUTPUT_VARIABLE found OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET RESULT_VARIABLE found_result)
        if(NOT found_result EQUAL 0 OR NOT EXISTS "${found}")
            file(GLOB xcodes "/Applications/Xcode*.app")
            set(found "")
            foreach(xcode IN LISTS xcodes)
                set(candidate "${xcode}/Contents/Developer/Toolchains/XcodeDefault.xctoolchain/usr/bin/coremlcompiler")
                if(EXISTS "${candidate}")
                    set(found "${candidate}")
                    break()
                endif()
            endforeach()
        endif()
        if(NOT found)
            message(FATAL_ERROR "Native SCNet needs coremlcompiler, which comes with Xcode (the Command Line "
                "Tools do not have it). Install Xcode in /Applications, pass -DSTEMDECK_COREMLCOMPILER=<path>, "
                "or build without native Core ML stems with -DSTEMDECK_NATIVE_COREML=OFF.")
        endif()
        set(STEMDECK_COREMLCOMPILER "${found}" CACHE FILEPATH "coremlcompiler used to compile the SCNet model")
    endif()
    set(model_dir "${CMAKE_CURRENT_BINARY_DIR}/native-model-${model_platform}")
    set(model_stamp "${model_dir}/compiled.stamp")
    file(GLOB_RECURSE model_inputs CONFIGURE_DEPENDS "${STEMDECK_COREML_PACKAGE}/*")
    add_custom_command(OUTPUT "${model_stamp}"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${model_dir}"
        COMMAND "${STEMDECK_COREMLCOMPILER}" compile "${STEMDECK_COREML_PACKAGE}" "${model_dir}"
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
                # After every other copy into the bundle (the plug-in helper is added
                # later in CMakeLists.txt), or the seal is broken straight away.
                cmake_language(EVAL CODE "cmake_language(DEFER CALL stemdeck_sign_developer_bundle ${bundle})")
            endif()
            # Xcode links C++ app targets with clang. Explicitly embed the Swift
            # runtime when deployment/device requirements call for it.
            set_target_properties(${bundle} PROPERTIES XCODE_ATTRIBUTE_ALWAYS_EMBED_SWIFT_STANDARD_LIBRARIES YES)
        endif()
    endforeach()
endfunction()
