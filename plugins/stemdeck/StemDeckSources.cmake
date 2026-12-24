# Native mobile product sources, with the phone editor and shared audio engine.
# Absolute paths allow separate device, simulator and desktop-preview builds.
set(STEMDECK_PRODUCT_SOURCES
    AnalysisCache.cpp ArrangementBuilder.cpp BeatSyncEngine.cpp ChunkedAudioFile.cpp
    DeckPlayer.cpp EQProcessor.cpp FilterProcessor.cpp HostGraph.cpp
    MainPluginProcessor.cpp MainPluginProcessor_Session.cpp MainPluginProcessor_Events.cpp MainPluginProcessor_Loading.cpp MainPluginProcessor_Transport.cpp MainPluginProcessor_Recording.cpp MainPluginProcessor_Rolling.cpp MainPluginProcessor_Analysis.cpp MainPluginProcessor_State.cpp MobilePluginEditor.cpp MobileLibrary.cpp MobileAudioSession.cpp
    MobileLibraryTransfer.cpp AbletonSet.cpp MobileExport.cpp MobilePerformance.cpp MobileArrangement.cpp MainPluginEditor_Arrangement.cpp MainPluginEditor_ArrangementInput.cpp MainPluginEditor_ArrangementState.cpp MainPluginEditor_ArrangementEditing.cpp MainPluginEditor_ArrangementPaint.cpp WaveformDisplay.cpp
    MasterRecorder.cpp PerformanceRecorder.cpp PlatformSupport.cpp PluginSandboxClient.cpp RetrospectiveRecorder.cpp
    PadBank.cpp SamplePad.cpp SessionModel.cpp SessionCapture.cpp
    RealTimeStemSeparator.cpp StemPrint.cpp NeuralBeatEngine.cpp NeuralStemEngine.cpp AppleStemEngine.cpp StemProvider.cpp
    TimePitchEngine.cpp TrackAnalysis.cpp TransportSync.cpp TempoLink.cpp MainPluginProcessor_TempoLink.cpp WarpEngine.cpp)
list(TRANSFORM STEMDECK_PRODUCT_SOURCES PREPEND "${CMAKE_CURRENT_LIST_DIR}/src/")
