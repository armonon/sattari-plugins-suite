#pragma once

#include <JuceHeader.h>
#include <functional>
#include <memory>

class MainPluginProcessor;
class MobileLibraryStore;

// Phone interaction surface over the canonical native arrangement model and
// playback/export graph. Editing references source audio; it never rewrites it.
class MobileArrangementView final : public juce::Component
{
public:
    MobileArrangementView (MainPluginProcessor&, MobileLibraryStore&);
    ~MobileArrangementView() override;
    void openFile (const juce::File&, bool voiceTake = false);
    bool openCapturedSession (const juce::File&);
    bool openLastCapture();
    bool hasContent() const;
    juce::var captureState() const;
    juce::Result restoreState (const juce::var&);
    std::function<void()> onAddAudio;
    std::function<void (juce::String)> onStatus;
    std::function<void (juce::File)> onExport;
    // Completion reports a real prepared asset: kind 0 = pad, 1 = scene.
    std::function<void (int kind, int slot)> onPerformanceMaterialReady;
    void sendSelectionToPad (int padIndex);
    void createSceneFromSelection (int sceneIndex);
    bool isPreparingPerformanceMaterial() const;
    void togglePlayback();
    bool isPlaying() const;
    void setExternalTransport (bool);

    enum class Action { split, duplicate, remove, copy, paste, undo, redo,
                        muteLane, soloLane, loopSelection, toggleLoop };
    // Shared commands also support keyboard/accessibility and deterministic QA.
    bool perform (Action);
    bool selectClip (int lane, int clip);
    void setCursorSeconds (double);
    bool setSelectedRegion (int lane, double start, double source,
                            double length, double fadeIn, double fadeOut,
                            float gainDb);
    bool setFaderPoint (int lane, double seconds, float normalized);
    enum class Automation { volume, low, mid, high, filter, reverb, echo };
    void setAutomation (Automation);
    bool setAutomationPoint (int lane, Automation, double seconds, float normalized);
    bool addMidiNote (int lane, int pitch, double startBeats, double lengthBeats,
                      int velocity = 100, int channel = 1);
    bool setMidiNote (int lane, int clip, int note, int pitch,
                      double startBeats, double lengthBeats, int velocity, int channel);
    bool removeMidiNote (int lane, int clip, int note);
    void showMidiEditor (int lane = -1, int clip = -1);
    bool compFromTake (int index);
    bool restoreTake (int index);
    bool removeSavedTake (int index);
    void showTakes();
    void exportAudio (bool alignedTracks = false, bool abletonArchive = false);
    bool isExporting() const;
    // What the last finished mix export measured in its file, or empty.
    juce::String getExportReport() const;
    void resized() override;
    void paint (juce::Graphics&) override;

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (MobileArrangementView)
};
