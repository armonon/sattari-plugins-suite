# Apply Sattari's local patches to vendored submodules at configure time.
#
# The patches live in patches/ because edits inside a submodule's working tree
# are tracked by nothing: a fresh clone, CI checkout or `git submodule update
# --force` silently drops them. Each patch is applied only if it is not already
# present (idempotent). If it neither applies nor is already applied, configure
# FAILS rather than building plugins whose compile definitions depend on it
# (e.g. SATTARI_VST3_SIGNED_PROJECT_TIME would silently do nothing).
find_package(Git QUIET)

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

sattari_apply_vendor_patch("${CMAKE_CURRENT_SOURCE_DIR}/third_party/JUCE"
                           "${CMAKE_CURRENT_SOURCE_DIR}/patches/juce-signed-project-time.patch")
