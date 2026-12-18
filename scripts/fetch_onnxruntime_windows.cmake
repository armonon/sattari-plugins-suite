# Fetch the official ONNX Runtime CPU package for Windows into third_party/, checked
# against a SHA-256 you have confirmed. Works from any shell that has CMake:
#
#   cmake -P scripts/fetch_onnxruntime_windows.cmake
#   cmake -DORT_ARCH=arm64 -P scripts/fetch_onnxruntime_windows.cmake
#   cmake -DORT_ZIP=C:/Downloads/onnxruntime-win-x64-1.22.0.zip -P scripts/...   # already downloaded
#
# THE CHECKSUM IS NOT FILLED IN YET. This was written without downloading the package, and
# a made-up or unconfirmed value would be worse than none. Nothing is unpacked until it is
# known. Once, on a machine you trust:
#   1. download onnxruntime-win-x64-1.22.0.zip from
#      https://github.com/microsoft/onnxruntime/releases/tag/v1.22.0
#   2. cmake -E sha256sum onnxruntime-win-x64-1.22.0.zip
#   3. compare it with the digest GitHub shows for that file, if it shows one, and check
#      that onnxruntime.dll inside is signed by Microsoft (right-click, Digital Signatures)
#   4. put the value below and commit it, or pass it as -DORT_SHA256=... or the
#      environment variable ORT_WINDOWS_SHA256.
cmake_minimum_required(VERSION 3.22)

if(NOT ORT_VERSION)
    set(ORT_VERSION 1.22.0)      # the same release as scripts/fetch_onnxruntime.sh
endif()
if(NOT ORT_ARCH)
    set(ORT_ARCH x64)
endif()

set(ORT_SHA256_1.22.0_x64 "")    # fill in, see above
set(ORT_SHA256_1.22.0_arm64 "")

if(NOT ORT_SHA256)
    set(ORT_SHA256 "${ORT_SHA256_${ORT_VERSION}_${ORT_ARCH}}")
endif()
if(NOT ORT_SHA256)
    set(ORT_SHA256 "$ENV{ORT_WINDOWS_SHA256}")
endif()

if(NOT ORT_DEST)
    set(ORT_DEST "${CMAKE_CURRENT_LIST_DIR}/../third_party")
endif()
get_filename_component(ORT_DEST "${ORT_DEST}" ABSOLUTE)

set(name "onnxruntime-win-${ORT_ARCH}-${ORT_VERSION}")
set(root "${ORT_DEST}/${name}")
set(needed include/onnxruntime_cxx_api.h lib/onnxruntime.lib lib/onnxruntime.dll LICENSE ThirdPartyNotices.txt)

function(missing_files dir out)
    set(result "")
    foreach(file IN LISTS needed)
        if(NOT EXISTS "${dir}/${file}")
            list(APPEND result "${file}")
        endif()
    endforeach()
    set(${out} "${result}" PARENT_SCOPE)
endfunction()

if(EXISTS "${root}")
    missing_files("${root}" missing)
    if(missing)
        message(FATAL_ERROR "${root} is there but incomplete (${missing}). Delete it and run this again.")
    endif()
    message(STATUS "ONNX Runtime already present: ${root}")
    return()
endif()

string(TOLOWER "${ORT_SHA256}" ORT_SHA256)
if(NOT ORT_SHA256 MATCHES "^[0-9a-f]+$")
    message(FATAL_ERROR "No SHA-256 is set for ${name}.zip. Read the top of "
        "scripts/fetch_onnxruntime_windows.cmake: confirm it once, then fill it in or pass -DORT_SHA256=...")
endif()
string(LENGTH "${ORT_SHA256}" digits)
if(NOT digits EQUAL 64)
    message(FATAL_ERROR "That is not a SHA-256 (64 hex digits): ${ORT_SHA256}")
endif()

set(work "${ORT_DEST}/.fetch-${name}")
file(REMOVE_RECURSE "${work}")
file(MAKE_DIRECTORY "${work}/out")
if(ORT_ZIP)
    set(zip "${ORT_ZIP}")
else()
    set(zip "${work}/${name}.zip")
    set(url "https://github.com/microsoft/onnxruntime/releases/download/v${ORT_VERSION}/${name}.zip")
    message(STATUS "Downloading ${url}")
    file(DOWNLOAD "${url}" "${zip}" SHOW_PROGRESS TLS_VERIFY ON STATUS status)
    list(GET status 0 code)
    if(NOT code EQUAL 0)
        file(REMOVE_RECURSE "${work}")
        message(FATAL_ERROR "Download failed: ${status}")
    endif()
endif()

file(SHA256 "${zip}" actual)
if(NOT actual STREQUAL ORT_SHA256)
    file(REMOVE_RECURSE "${work}")
    message(FATAL_ERROR "Checksum mismatch, nothing was unpacked.\n  expected ${ORT_SHA256}\n  got      ${actual}")
endif()

file(ARCHIVE_EXTRACT INPUT "${zip}" DESTINATION "${work}/out")
missing_files("${work}/out/${name}" missing)
if(missing)
    file(REMOVE_RECURSE "${work}")
    message(FATAL_ERROR "The package does not have the layout this build expects; missing: ${missing}")
endif()
file(RENAME "${work}/out/${name}" "${root}")
file(REMOVE_RECURSE "${work}")
message(STATUS "ONNX Runtime ${ORT_VERSION} (${ORT_ARCH}) is in ${root}")
message(STATUS "Configure with: cmake -S plugins/stemdeck -B build/stemdeck -A x64 -DSATTARI_USE_ONNX=ON")
