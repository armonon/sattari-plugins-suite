#pragma once
#include <JuceHeader.h>
#include <memory>
class MainPluginProcessor;

/** Native, touch-first StemDeck shell. UI state never owns the audio clock. */
class MobilePluginEditor final : public juce::AudioProcessorEditor
{
public:
    explicit MobilePluginEditor (MainPluginProcessor&);
    ~MobilePluginEditor() override;
    void resized() override;
    void paint (juce::Graphics&) override;
    // Render harness navigation only: these use the same real surfaces as taps.
    void setRootTabForPreview (int tab);
    void setStudioModeForPreview (int mode);
    void focusSourceForPreview (int sourceSlot);
    void openStemSheetForPreview (int deck);
    void openAudioInEditor (const juce::File&);
    void openLibraryEntryForPreview (const juce::File&);
    void openVoiceToolsForPreview();
    void openPadsForPreview();
    void openMasterForPreview();
    void revealPerformanceSectionForPreview(const juce::String&);
private:
    struct Impl;
    std::unique_ptr<Impl> impl;
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (MobilePluginEditor)
};
