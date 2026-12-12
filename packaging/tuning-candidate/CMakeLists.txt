cmake_minimum_required(VERSION 3.22)

get_filename_component(SATTARI_TUNING_SOURCE_ROOT "${CMAKE_CURRENT_LIST_DIR}/../.." ABSOLUTE)
include("${SATTARI_TUNING_SOURCE_ROOT}/cmake/SattariDeploymentTarget.cmake")
project(SATTARI_TUNING_CANDIDATE VERSION 0.1.0)

# Configure only the two products being frozen. Keep the same output layout as
# the full suite so its artifact tools and recorded test commands remain usable.
option(SATTARI_INCLUDE_STEMDECK "Unsupported in the focused tuning candidate" OFF)
if(SATTARI_INCLUDE_STEMDECK)
    message(FATAL_ERROR "The focused tuning candidate does not configure StemDeck")
endif()
include(CTest)
add_subdirectory("${SATTARI_TUNING_SOURCE_ROOT}/plugins/auto-pitch"
                 "${CMAKE_BINARY_DIR}/plugins/auto-pitch")
add_subdirectory("${SATTARI_TUNING_SOURCE_ROOT}/plugins/poly"
                 "${CMAKE_BINARY_DIR}/plugins/poly")
