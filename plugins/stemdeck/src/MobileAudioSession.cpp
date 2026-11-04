#include "MobileAudioSession.h"

namespace { juce::AudioDeviceManager* manager = nullptr; }

void MobileAudioSession::attach (juce::AudioDeviceManager* next) { manager = next; }
juce::AudioDeviceManager* MobileAudioSession::getDeviceManager() { return manager; }

void MobileAudioSession::preferInteractiveBuffer()
{
    if (manager == nullptr) return;
    auto* device = manager->getCurrentAudioDevice();
    if (device == nullptr) return;
    auto setup = manager->getAudioDeviceSetup();
    const auto sizes = device->getAvailableBufferSizes();
    int selected = device->getDefaultBufferSize(), distance = std::numeric_limits<int>::max();
    for (int size : sizes)
        if (std::abs (size - 128) < distance)
        { selected = size; distance = std::abs (size - 128); }
    setup.bufferSize = selected;
    // Preserve the device's actual sample rate; the engine already handles it.
    manager->setAudioDeviceSetup (setup, true);
}

void MobileAudioSession::requestMicrophone (std::function<void (bool)> completion)
{
    auto activate = [completion = std::move (completion)] (bool granted)
    {
        if (! granted || manager == nullptr) { if (completion) completion (false); return; }
        auto* device = manager->getCurrentAudioDevice();
        if (device != nullptr && ! device->getActiveInputChannels().isZero())
        { if (completion) completion (true); return; }
        // Re-open only on the first explicit mic action. Never change the route
        // during an already active capture just because the Record view opened.
        auto setup=manager->getAudioDeviceSetup();
        // Preserve a deliberately selected four-output interface and its channel
        // mask. Enabling the microphone must never collapse headphones to stereo.
        const int outputs=device?juce::jmax(2,device->getActiveOutputChannels().countNumberOfSetBits()):2;
        setup.inputChannels.clear();setup.inputChannels.setBit(0);setup.useDefaultInputChannels=false;
        if(setup.inputDeviceName.isEmpty())
            if(auto* type=manager->getCurrentDeviceTypeObject())
            {
                const auto names=type->getDeviceNames(true);
                const int preferred=type->getDefaultDeviceIndex(true);
                if(juce::isPositiveAndBelow(preferred,names.size()))setup.inputDeviceName=names[preferred];
            }
        const auto error = manager->initialise (1, outputs, nullptr, true, {}, &setup);
        if (error.isNotEmpty()) { if (completion) completion (false); return; }
        preferInteractiveBuffer();
        device = manager->getCurrentAudioDevice();
        if (completion) completion (device != nullptr && ! device->getActiveInputChannels().isZero());
    };
    if (juce::RuntimePermissions::isRequired (juce::RuntimePermissions::recordAudio)
        && ! juce::RuntimePermissions::isGranted (juce::RuntimePermissions::recordAudio))
        juce::RuntimePermissions::request (juce::RuntimePermissions::recordAudio, std::move (activate));
    else
        activate (true);
}

juce::String MobileAudioSession::getRouteDescription()
{
    if (manager != nullptr)
        if (const auto* device = manager->getCurrentAudioDevice())
            return device->getName();
    return "Audio preview";
}

#if ! JUCE_IOS
juce::BorderSize<int> MobileAudioSession::getSafeAreaInsets(juce::Component& component)
{
    if(auto* display=juce::Desktop::getInstance().getDisplays().getDisplayForRect(component.getScreenBounds()))return display->safeAreaInsets;
    return {};
}
#endif
