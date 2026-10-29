#import <UIKit/UIKit.h>
#include "MobileAudioSession.h"
#include <cmath>

juce::BorderSize<int> MobileAudioSession::getSafeAreaInsets (juce::Component& component)
{
    // JUCE's standalone display query creates an unattached temporary UIWindow,
    // whose insets can be zero. Read the actual visible peer instead.
    if (auto* peer = component.getPeer())
        if (auto* view = static_cast<UIView*> (peer->getNativeHandle()))
        {
            const auto insets = view.safeAreaInsets;
            const auto scale = juce::jmax (0.01, (double) juce::Desktop::getInstance().getGlobalScaleFactor());
            const auto points = [scale] (CGFloat value) { return (int) std::ceil (value / scale); };
            return { points(insets.top), points(insets.left), points(insets.bottom), points(insets.right) };
        }
    return {};
}
