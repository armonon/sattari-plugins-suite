// SPDX-License-Identifier: AGPL-3.0-or-later
#pragma once
#include <juce_gui_basics/juce_gui_basics.h>

namespace ve::ui::lab
{
// A screen's layers that never change between frames (bezel, glass, grid, labels, sheen),
// drawn once into an image at the display's pixel scale and blitted each frame. Redrawn
// when the size, the pixel scale or the caller's variant changes.
class Backdrop
{
public:
    template <typename PaintStatic>
    void draw (juce::Graphics& g, juce::Rectangle<float> bounds, int variant, PaintStatic&& paintStatic)
    {
        const float pixelScale = juce::jmax (1.0f, g.getInternalContext().getPhysicalPixelScaleFactor());
        const auto size = bounds.getSmallestIntegerContainer().getBottomRight();
        if (image.isNull() || size != builtSize || pixelScale != builtScale || variant != builtVariant)
        {
            builtSize = size; builtScale = pixelScale; builtVariant = variant;
            image = juce::Image (juce::Image::RGB, juce::jmax (1, juce::roundToInt (bounds.getWidth() * pixelScale)),
                                 juce::jmax (1, juce::roundToInt (bounds.getHeight() * pixelScale)), false);
            juce::Graphics ig (image);
            ig.addTransform (juce::AffineTransform::scale (pixelScale));
            paintStatic (ig);
        }
        g.drawImage (image, bounds);
    }
    void invalidate() { image = {}; }

private:
    juce::Image image;
    juce::Point<int> builtSize;
    float builtScale = 0.0f;
    int builtVariant = -1;
};
// The panel's grey behind a screen's rounded corners, for screens drawn opaque.
inline juce::Colour behindScreen() { return juce::Colour (0xffa3aaa6).interpolatedWith (juce::Colour (0xff8b938f), 0.4f); }
} // namespace ve::ui::lab
