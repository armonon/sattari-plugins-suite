# The editor typeface (Jost, SIL OFL 1.1), embedded with its licence so the
# look never depends on what is installed. Shared by Auto Pitch and POLY: every
# target that compiles src/PluginEditor.cpp links it.
if(NOT TARGET SattariAutoPitchFonts)
    set(_jost "${CMAKE_CURRENT_LIST_DIR}/assets/jost")
    juce_add_binary_data(SattariAutoPitchFonts
        HEADER_NAME SattariAutoPitchFonts.h
        NAMESPACE SattariAutoPitchFonts
        SOURCES
            "${_jost}/Jost-300-Light.ttf"
            "${_jost}/Jost-400-Book.ttf"
            "${_jost}/Jost-500-Medium.ttf"
            "${_jost}/OFL.txt")
endif()
