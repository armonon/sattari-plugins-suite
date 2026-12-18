# Windows build settings for StemDeck. Does nothing anywhere else.
#
# Written on a Mac from the documented behaviour of MSVC, the Windows SDK and the ONNX
# Runtime package. Not yet configured or built on Windows.

include_guard(GLOBAL)

set(STEMDECK_USE_WINSQLITE OFF)

function(stemdeck_ship_onnxruntime_dll)
endfunction()

if(NOT WIN32)
    return()
endif()

if(MSVC)
    # The sources are UTF-8 without a byte order mark, and the big editor and processor
    # files pass the default section limit of an object file.
    add_compile_options(/utf-8 /bigobj)
    # M_PI in the shared core headers.
    add_compile_definitions(_USE_MATH_DEFINES)
    # No Visual C++ runtime to install for our own code. (onnxruntime.dll still needs the
    # Visual C++ 2015-2022 redistributable.)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    # The main thread has 8 MB of stack on the Mac and 1 MB here. Applies to the .exe files;
    # in a DAW the host decides.
    add_link_options($<$<STREQUAL:$<TARGET_PROPERTY:TYPE>,EXECUTABLE>:/STACK:8388608>)
endif()

# Low-latency audio. JUCE carries the ASIO header; using it means following Steinberg's
# terms or the GPLv3 (third_party/JUCE/modules/juce_audio_devices/native/asio). OFF until
# the owner has decided; without it the app offers Windows Audio (WASAPI) and DirectSound.
option(STEMDECK_WINDOWS_ASIO "Offer ASIO devices in the Windows app" OFF)
if(STEMDECK_WINDOWS_ASIO)
    add_compile_definitions(JUCE_ASIO=1)
endif()

# ── SQLite ────────────────────────────────────────────────────────────────────
# Windows 10 and later ship SQLite as winsqlite3.dll, with the header and import library
# in the Windows SDK. Same API. -DSTEMDECK_WINDOWS_SQLITE=external uses a sqlite3 found by
# CMake instead (vcpkg, or -DCMAKE_PREFIX_PATH=...).
set(STEMDECK_WINDOWS_SQLITE "winsqlite" CACHE STRING "winsqlite (Windows SDK) or external")
if(STEMDECK_WINDOWS_SQLITE STREQUAL "winsqlite")
    include(CheckCXXSourceCompiles)
    set(CMAKE_REQUIRED_LIBRARIES winsqlite3)
    check_cxx_source_compiles("
        #include <winsqlite/winsqlite3.h>
        int main() { return sqlite3_libversion_number() > 0 ? 0 : 1; }" STEMDECK_WINSQLITE_WORKS)
    unset(CMAKE_REQUIRED_LIBRARIES)
    if(NOT STEMDECK_WINSQLITE_WORKS)
        message(FATAL_ERROR "StemDeck: the Windows SDK's winsqlite3 does not compile and link here "
            "(see CMakeFiles/CMakeConfigureLog.yaml). Install a Windows 10 or 11 SDK, or use "
            "-DSTEMDECK_WINDOWS_SQLITE=external with a sqlite3 that CMake can find.")
    endif()
    set(STEMDECK_USE_WINSQLITE ON)
    add_compile_definitions(STEMDECK_USE_WINSQLITE=1)
endif()

# ── ONNX Runtime ──────────────────────────────────────────────────────────────
# Never linked, always loaded by full path from beside our own binary: Windows has an older
# onnxruntime.dll in System32 that a plug-in would otherwise get. src/OnnxRuntimeLoader.h.
add_compile_definitions(ORT_API_MANUAL_INIT)

function(stemdeck_ship_onnxruntime_dll)
    get_filename_component(_lib_dir "${ONNXRUNTIME_LIB}" DIRECTORY)
    set(_dll "${_lib_dir}/onnxruntime.dll")
    if(NOT EXISTS "${_dll}")
        message(FATAL_ERROR "StemDeck: ${_dll} is missing. Run cmake -P scripts/fetch_onnxruntime_windows.cmake")
    endif()
    foreach(format Standalone VST3)
        if(TARGET SattariStemDeck_${format})
            add_custom_command(TARGET SattariStemDeck_${format} POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different "${_dll}" "$<TARGET_FILE_DIR:SattariStemDeck_${format}>"
                VERBATIM)
        endif()
    endforeach()
    # The test programs are all built into one folder, after SattariStemDeck.
    get_property(_multi GLOBAL PROPERTY GENERATOR_IS_MULTI_CONFIG)
    set(_tests "${CMAKE_CURRENT_BINARY_DIR}$<$<BOOL:${_multi}>:/$<CONFIG>>")
    add_custom_command(TARGET SattariStemDeck POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory "${_tests}"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${_dll}" "${_tests}"
        VERBATIM)
endfunction()
