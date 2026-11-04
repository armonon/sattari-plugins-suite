#include "MainPluginProcessor.h"
#include "MobileAudioSession.h"
#include "MobileAudioBusAdapter.h"

class StemDeckMobileApplication final : public juce::JUCEApplication
{
public:
    const juce::String getApplicationName() override { return "StemDeck"; }
    const juce::String getApplicationVersion() override { return "0.6.0"; }
    bool moreThanOneInstanceAllowed() override { return false; }
    void initialise (const juce::String&) override
    {
        processor = std::make_unique<MainPluginProcessor>();
        deviceAdapter=std::make_unique<MobileAudioBusAdapter>(*processor);
        player.setProcessor (deviceAdapter.get());
        // Browsing and playback do not request microphone access.
        deviceManager.initialise (0, 2, nullptr, true);
        MobileAudioSession::attach (&deviceManager);
        MobileAudioSession::preferInteractiveBuffer();
        deviceManager.addAudioCallback (&player);
        deviceManager.addMidiInputDeviceCallback({},&player);
        window = std::make_unique<Window> (*processor);
    }
    void shutdown() override
    {
        window.reset();
        deviceManager.removeMidiInputDeviceCallback({},&player);
        deviceManager.removeAudioCallback (&player);
        player.setProcessor (nullptr);
        MobileAudioSession::attach (nullptr);
        if (processor && processor->isMasterRecording()) processor->stopMasterRecording();
        deviceAdapter.reset();
        processor.reset();
        deviceManager.closeAudioDevice();
    }
    void systemRequestedQuit() override { quit(); }
    void anotherInstanceStarted (const juce::String&) override {}
private:
    class Window final : public juce::DocumentWindow
    {
    public:
        explicit Window (MainPluginProcessor& processor)
            : DocumentWindow ("StemDeck", juce::Colour (0xff101312), DocumentWindow::allButtons)
        {
           #if JUCE_IOS
            setUsingNativeTitleBar (false);
            setTitleBarHeight (0);
            setTitleBarButtonsRequired (0, false);
            setDropShadowEnabled (false);
           #else
            setUsingNativeTitleBar (true);
           #endif
            setContentOwned (processor.createEditor(), true);
           #if JUCE_IOS
            setFullScreen (true);
           #else
            setResizable (true, false);
            setResizeLimits (320, 568, 2560, 1600);
            centreWithSize (390, 844);
           #endif
            setVisible (true);
        }
        void closeButtonPressed() override { juce::JUCEApplication::getInstance()->systemRequestedQuit(); }
    };
    juce::AudioDeviceManager deviceManager;
    juce::AudioProcessorPlayer player;
    std::unique_ptr<MainPluginProcessor> processor;
    std::unique_ptr<MobileAudioBusAdapter> deviceAdapter;
    std::unique_ptr<Window> window;
};
START_JUCE_APPLICATION (StemDeckMobileApplication)
