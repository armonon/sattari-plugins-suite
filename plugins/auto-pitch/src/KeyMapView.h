#pragma once

// =============================================================================
//  The song's key sections, drawn as strings: each section is one string between
//  two pegs, named above, over a quiet waveform. Data, clicks and playhead are
//  the shared KeyMapTimeline's; only the drawing is this editor's.
// =============================================================================

#include "StringsUI.h"
#include <sattari_audio_core/SattariKeyMapTimeline.h>

class KeyMapView final : public sattari::ui::KeyMapTimeline
{
public:
    void paint (juce::Graphics& g) override
    {
        const auto all = getLocalBounds().toFloat();
        g.setColour (strings::plot);
        g.fillRect (all);
        if (! hasData())
        {
            g.setColour (strings::quiet);
            g.setFont (strings::font (14.5f));
            g.drawFittedText ("Scan a track to map its key changes. Use Key Map then follows them.",
                              getLocalBounds().reduced (16, 6), juce::Justification::centred, 4, 1.0f);     // wrap, never squash
            return;
        }

        const float top = 30.0f, bottom = all.getBottom() - 20.0f, mid = 0.5f * (top + bottom), half = juce::jmax (4.0f, 0.46f * (bottom - top));
        const int w = getWidth(), n = (int) wave.size();
        if (n > 0)
        {
            juce::RectangleList<float> bars;
            for (int x = 0; x < w; x += 2)
            {
                const int i0 = (int) ((double) x / w * n), i1 = juce::jlimit (i0 + 1, n, (int) ((double) (x + 2) / w * n));
                float peak = 0.0f;
                for (int i = i0; i < i1 && i < n; ++i) peak = juce::jmax (peak, wave[(size_t) i]);
                const float a = juce::jmax (0.5f, juce::jmin (1.0f, peak) * half);
                bars.addWithoutMerging ({ (float) x, mid - a, 1.0f, 2.0f * a });
            }
            g.setColour (strings::line);
            g.fillRectList (bars);
        }

        for (size_t i = 0; i < segs.size(); ++i)
        {
            const float x0 = (float) xForTime (segs[i].timeSec) + 4.0f;
            const float x1 = (float) xForTime (i + 1 < segs.size() ? segs[i + 1].timeSec : durationSec) - 4.0f;
            if (x1 - x0 < 2.0f) continue;
            // The colour belongs to the key, so a return to the same key is easy to see.
            const auto c = segs[i].scale == 2 ? strings::quiet
                : juce::Colour::fromHSV ((float) (((segs[i].root % 12) + 12) % 12) / 12.0f, segs[i].scale == 1 ? 0.34f : 0.55f, 1.0f, 1.0f);
            strings::rule (g, x0, x1, top - 5.0f, c, 2.0f);
            strings::peg (g, x0, strings::crisp (top - 5.0f), c, 3.0f);
            strings::peg (g, x1, strings::crisp (top - 5.0f), c, 3.0f);
            if (i > 0) { g.setColour (c.withAlpha (0.8f)); g.fillRect (juce::Rectangle<float> (strings::crisp (x0 - 4.0f) - 0.6f, top - 5.0f, 1.2f, bottom - top + 5.0f)); }
            if (x1 - x0 > 30.0f)
            {
                g.setColour (strings::text);
                g.setFont (strings::font (14.0f, strings::Weight::medium));
                g.drawText (keyName (segs[i].root, segs[i].scale), juce::Rectangle<float> (x0, 1.0f, x1 - x0, 20.0f), juce::Justification::centredLeft, true);
            }
        }

        if (playheadSec > 0.0 && playheadSec <= durationSec)
        {
            const float x = strings::crisp ((float) xForTime (playheadSec));
            g.setColour (strings::bead);
            g.fillRect (juce::Rectangle<float> (x - 0.8f, top - 5.0f, 1.6f, bottom - top + 5.0f));
            strings::peg (g, x, top - 5.0f, strings::bead, 4.0f);
        }

        g.setColour (strings::quiet);
        g.setFont (strings::digits (12.5f, strings::Weight::book));
        const int ticks = juce::jlimit (2, 8, w / 90);
        for (int t = 0; t <= ticks; ++t)
        {
            const double sec = durationSec * (double) t / ticks;
            g.drawText (juce::String ((int) sec / 60) + ":" + juce::String ((int) sec % 60).paddedLeft ('0', 2),
                        juce::Rectangle<int> (juce::jlimit (2, juce::jmax (2, w - 42), xForTime (sec) - 20), getHeight() - 18, 40, 16),
                        t == 0 ? juce::Justification::centredLeft : t == ticks ? juce::Justification::centredRight : juce::Justification::centred, false);
        }
    }
};
