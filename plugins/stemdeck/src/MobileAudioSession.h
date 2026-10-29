#pragma once
#include <JuceHeader.h>
#include <functional>

// Device lifecycle belongs to the app, not the editor or an audio callback.
class MobileAudioSession final
{
public:
    static void attach (juce::AudioDeviceManager*);
    // Message-thread access for the in-app audio settings panel.
    static juce::AudioDeviceManager* getDeviceManager();
    static juce::BorderSize<int> getSafeAreaInsets (juce::Component&);
    static void requestMicrophone (std::function<void (bool)> completion);
    static juce::String getRouteDescription();
    static void preferInteractiveBuffer();
};
