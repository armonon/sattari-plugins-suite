#pragma once
#include <JuceHeader.h>

class MainPluginProcessor;
class MobileLibraryStore;

// One phone-sized sheet for deeper performance controls. Deck indices refer to
// permanent parameter slots; voice indices refer to the current channel list.
class MobilePerformancePanel final : public juce::Component
{
public:
    explicit MobilePerformancePanel (MainPluginProcessor&);
    ~MobilePerformancePanel() override;
    void showDeck (int deckIndex);
    void showVoice (int channelIndex);
    void showInstrument (int channelIndex);
    void showPads();
    void showPad (int padIndex);
    void showScene (int sceneIndex);
    void showMaster();
    void revealSection (const juce::String& section);
    void setEmbedded (bool);
    void setLibraryStore (MobileLibraryStore*);
    std::function<void()> onClose;
    void resized() override;
    void paint (juce::Graphics&) override;
private:
    struct Impl;
    std::unique_ptr<Impl> impl;
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (MobilePerformancePanel)
};
