# One source list for the desktop product and the native iOS port.
# Absolute paths let an out-of-tree mobile target reuse the actual engine.
set(STEMDECK_PRODUCT_SOURCES
    AnalysisCache.cpp ArrangementBuilder.cpp ArrangementView.cpp BeatSyncEngine.cpp
    DeckPlayer.cpp DeckStrip.cpp EQProcessor.cpp FilterProcessor.cpp HostGraph.cpp
    MainPluginEditor.cpp MainPluginEditor_Arrangement.cpp MainPluginProcessor.cpp
    MasterRecorder.cpp MixerSection.cpp MusicLibraryView.cpp PerformanceRecorder.cpp
    PadBank.cpp RoadmapAdapters.h SamplePad.cpp SessionModel.cpp SessionCapture.cpp
    RealTimeStemSeparator.cpp NeuralBeatEngine.cpp NeuralStemEngine.cpp StemProvider.cpp
    TimePitchEngine.cpp TrackAnalysis.cpp TransportSync.cpp WarpEngine.cpp WaveformDisplay.cpp)
list(TRANSFORM STEMDECK_PRODUCT_SOURCES PREPEND "${CMAKE_CURRENT_LIST_DIR}/src/")
