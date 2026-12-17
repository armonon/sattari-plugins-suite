#include "MainPluginProcessor.h"
#include "MobileAudioSession.h"
#include "MobileAudioBusAdapter.h"
#include "NativeStemProbe.h"
#include "DesignTokens.h"

class StemDeckMobileApplication final : public juce::JUCEApplication
{
public:
    const juce::String getApplicationName() override { return "Sattari Songboard"; }
    const juce::String getApplicationVersion() override { return "0.6.0"; }
    bool moreThanOneInstanceAllowed() override { return false; }
    void initialise (const juce::String& commandLine) override
    {
        const auto launchedMs = juce::Time::getMillisecondCounterHiRes();
        processor = std::make_unique<MainPluginProcessor>();
        deviceAdapter=std::make_unique<MobileAudioBusAdapter>(*processor);
        player.setProcessor (deviceAdapter.get());
        // Browsing and playback do not request microphone access.
        deviceManager.initialise (0, 2, nullptr, true);
        MobileAudioSession::attach (&deviceManager);
        MobileAudioSession::preferInteractiveBuffer();
       #if SATTARI_STEMDECK_NATIVE_QA
        if (NativeStemProbe::requested (commandLine))
        {
            nativeProbe = std::make_unique<NativeStemProbe> (*processor, player, deviceManager, commandLine, launchedMs);
            activeAudioCallback = nativeProbe.get();
        }
       #else
        juce::ignoreUnused (commandLine, launchedMs);
       #endif
        deviceManager.addAudioCallback (activeAudioCallback);
        deviceManager.addMidiInputDeviceCallback({},&player);
        window = std::make_unique<Window> (*processor);
       #if SATTARI_STEMDECK_NATIVE_QA
        if (nativeProbe) nativeProbe->begin();
       #endif
    }
    void shutdown() override
    {
       #if SATTARI_STEMDECK_NATIVE_QA
        if (nativeProbe) nativeProbe->stop();
       #endif
        window.reset();
        deviceManager.removeMidiInputDeviceCallback({},&player);
        deviceManager.removeAudioCallback (activeAudioCallback);
       #if SATTARI_STEMDECK_NATIVE_QA
        nativeProbe.reset();
       #endif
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
            : DocumentWindow ("Sattari Songboard", juce::Colour (stemdeck::tokens::bgApp), DocumentWindow::allButtons)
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
    juce::AudioIODeviceCallback* activeAudioCallback = &player;
   #if SATTARI_STEMDECK_NATIVE_QA
    std::unique_ptr<NativeStemProbe> nativeProbe;
   #endif
    std::unique_ptr<MainPluginProcessor> processor;
    std::unique_ptr<MobileAudioBusAdapter> deviceAdapter;
    std::unique_ptr<Window> window;
};
START_JUCE_APPLICATION (StemDeckMobileApplication)
