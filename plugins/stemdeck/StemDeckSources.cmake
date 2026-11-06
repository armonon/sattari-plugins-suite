# Native mobile product sources, with the phone editor and shared audio engine.
# Absolute paths allow separate device, simulator and desktop-preview builds.
set(STEMDECK_PRODUCT_SOURCES
    AnalysisCache.cpp ArrangementBuilder.cpp BeatSyncEngine.cpp ChunkedAudioFile.cpp
    DeckPlayer.cpp EQProcessor.cpp FilterProcessor.cpp HostGraph.cpp
    MainPluginProcessor.cpp MobilePluginEditor.cpp MobileLibrary.cpp MobileAudioSession.cpp
    MobileLibraryTransfer.cpp MobileExport.cpp MobilePerformance.cpp MobileArrangement.cpp MainPluginEditor_Arrangement.cpp WaveformDisplay.cpp
    MasterRecorder.cpp PerformanceRecorder.cpp PluginSandboxClient.cpp RetrospectiveRecorder.cpp
    PadBank.cpp SamplePad.cpp SessionModel.cpp SessionCapture.cpp
    RealTimeStemSeparator.cpp NeuralBeatEngine.cpp NeuralStemEngine.cpp AppleStemEngine.cpp StemProvider.cpp
    TimePitchEngine.cpp TrackAnalysis.cpp TransportSync.cpp WarpEngine.cpp)
list(TRANSFORM STEMDECK_PRODUCT_SOURCES PREPEND "${CMAKE_CURRENT_LIST_DIR}/src/")
