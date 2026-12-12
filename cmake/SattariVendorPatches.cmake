# Apply Sattari's local patches to vendored submodules at configure time.
#
# The patches live in patches/ because edits inside a submodule's working tree
# are tracked by nothing: a fresh clone, CI checkout or `git submodule update
# --force` silently drops them. Each patch is applied only if it is not already
# present (idempotent). If it neither applies nor is already applied, configure
# FAILS rather than building plugins whose compile definitions depend on it
# (e.g. SATTARI_VST3_SIGNED_PROJECT_TIME would silently do nothing).
#
# Included from the suite root and from SattariPlugin.cmake before JUCE is added,
# so focused roots (e.g. packaging/tuning-candidate) get the same guarantee.
include_guard(GLOBAL)
find_package(Git QUIET)
get_filename_component(_sattari_vendor_repo_root "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)

function(sattari_apply_vendor_patch submodule_dir patch_file)
    if(NOT EXISTS "${submodule_dir}/.git" OR NOT GIT_FOUND)
        message(WARNING "Sattari: cannot check ${patch_file} (no git checkout at ${submodule_dir})")
        return()
    endif()
    execute_process(COMMAND "${GIT_EXECUTABLE}" -C "${submodule_dir}" apply --reverse --check "${patch_file}"
                    RESULT_VARIABLE already_applied OUTPUT_QUIET ERROR_QUIET)
    if(already_applied EQUAL 0)
        return()
    endif()
    execute_process(COMMAND "${GIT_EXECUTABLE}" -C "${submodule_dir}" apply "${patch_file}"
                    RESULT_VARIABLE applied ERROR_VARIABLE apply_error)
    if(NOT applied EQUAL 0)
        message(FATAL_ERROR "Sattari: vendored patch ${patch_file} neither applies to nor is present in "
                            "${submodule_dir}:\n${apply_error}\nSee patches/README.md.")
    endif()
    message(STATUS "Sattari: applied ${patch_file}")
endfunction()

sattari_apply_vendor_patch("${_sattari_vendor_repo_root}/third_party/JUCE"
                           "${_sattari_vendor_repo_root}/patches/juce-signed-project-time.patch")

# Content check independent of git (e.g. a source archive without submodule
# metadata, where the apply step above can only warn): Auto Pitch and POLY define
# SATTARI_{VST3,AU}_SIGNED_PROJECT_TIME=1, which compiles to nothing without
# the patched wrapper code. Fail configure instead of shipping that silently.
foreach(_sattari_patched_file
        "modules/juce_audio_plugin_client/juce_audio_plugin_client_VST3.cpp:SATTARI_VST3_SIGNED_PROJECT_TIME"
        "modules/juce_audio_plugin_client/juce_audio_plugin_client_AU_1.mm:SATTARI_AU_SIGNED_PROJECT_TIME")
    string(REPLACE ":" ";" _sattari_pair "${_sattari_patched_file}")
    list(GET _sattari_pair 0 _sattari_rel)
    list(GET _sattari_pair 1 _sattari_marker)
    file(STRINGS "${_sattari_vendor_repo_root}/third_party/JUCE/${_sattari_rel}" _sattari_hits
         REGEX "${_sattari_marker}")
    if(NOT _sattari_hits)
        message(FATAL_ERROR "Sattari: third_party/JUCE/${_sattari_rel} lacks ${_sattari_marker}; "
                            "apply patches/juce-signed-project-time.patch (see patches/README.md).")
    endif()
endforeach()
