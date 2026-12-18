#pragma once

#include <JuceHeader.h>
#include "DesignTokens.h"

namespace stemdeck
{
class QuickInspector final : public juce::Component
{
public:
    struct State
    {
        juce::String deckName, trackName, source, tempo, musicalKey, analysis;
        juce::String audioStatus, storageStatus, midiStatus, captureStatus;
        bool loaded = false;
        bool playing = false;
        bool focusMode = false;
    };

    QuickInspector()
    {
        setWantsKeyboardFocus (true);
        setSize (340, 450);
        configure (focus, "Show only this");
        configure (load, "Load a song");
        configure (split, "Get stems");
        configure (sync, "Match all");
        sync.setTooltip ("Play every channel at the project tempo, in a key that fits");
        focus.setTooltip ("Show only this channel on the board");
        load.setTooltip ("Choose a song for this channel");
        split.setTooltip ("Split this channel's song into vocals, drums, bass and other");
        clear.setTooltip ("Take the song off this channel. Undo brings it back");
        configure (clear, "Empty the channel");
        focus.onClick = [this] { if (onToggleFocus) onToggleFocus(); };
        load.onClick  = [this] { if (onLoad) onLoad(); };
        split.onClick = [this] { if (onSplit) onSplit(); };
        sync.onClick  = [this] { if (onSync) onSync(); };
        clear.onClick = [this] { if (onClear) onClear(); };
        clear.setColour (juce::TextButton::textColourOffId,
                         stemdeck::tokens::c (stemdeck::tokens::danger));
    }

    std::function<void()> onToggleFocus, onLoad, onSplit, onSync, onClear;

    void visibilityChanged() override
    {
        if (isVisible())
            juce::MessageManager::callAsync (
                [safe = juce::Component::SafePointer<QuickInspector> (this)]
                {
                    if (safe != nullptr)
                        safe->grabKeyboardFocus();
                });
    }

    void setState (State next)
    {
        state = std::move (next);
        focus.setButtonText (state.focusMode ? "Show every channel" : "Show only this");
        split.setEnabled (state.loaded);
        clear.setEnabled (state.loaded);
        repaint();
    }

    void resized() override
    {
        auto area = getLocalBounds().reduced (18);
        area.removeFromTop (280);
        auto first = area.removeFromTop (38);
        focus.setBounds (first.removeFromLeft ((first.getWidth() - 6) / 2));
        first.removeFromLeft (6);
        load.setBounds (first);
        area.removeFromTop (6);
        auto second = area.removeFromTop (38);
        split.setBounds (second.removeFromLeft ((second.getWidth() - 6) / 2));
        second.removeFromLeft (6);
        sync.setBounds (second);
        area.removeFromTop (6);
        clear.setBounds (area.removeFromTop (36));
    }

    void paint (juce::Graphics& g) override
    {
        const auto bounds = getLocalBounds().toFloat();
        // Flat overlay: elevation is one tone step up from the panels below, no frame.
        g.setColour (tokens::c (tokens::bgApp));
        g.fillRoundedRectangle (bounds, tokens::radiusPanel);

        auto area = getLocalBounds().reduced (18);
        g.setColour (tokens::c (tokens::fgMuted));
        g.setFont (juce::FontOptions (tokens::tSmall, juce::Font::bold));
        g.drawText (state.deckName, area.removeFromTop (18),
                    juce::Justification::centredLeft);

        g.setColour (tokens::c (tokens::fgPrimary));
        g.setFont (juce::FontOptions (17.0f, juce::Font::bold));
        g.drawFittedText (state.trackName.isNotEmpty() ? state.trackName : "No track loaded",
                          area.removeFromTop (30), juce::Justification::centredLeft, 1);

        g.setColour (tokens::c (tokens::fgTertiary));
        g.setFont (juce::FontOptions (tokens::tSmall));
        g.drawFittedText (state.source, area.removeFromTop (20),
                          juce::Justification::centredLeft, 1);
        area.removeFromTop (8);

        drawMetric (g, area.removeFromTop (30), "Tempo", state.tempo);
        drawMetric (g, area.removeFromTop (30), "Key", state.musicalKey);
        drawMetric (g, area.removeFromTop (30), "Reading the song", state.analysis);
        area.removeFromTop (6);

        drawHealth (g, area.removeFromTop (24), state.audioStatus);
        drawHealth (g, area.removeFromTop (24), state.storageStatus);
        drawHealth (g, area.removeFromTop (24), state.midiStatus);
        drawHealth (g, area.removeFromTop (24), state.captureStatus);
    }

private:
    void configure (juce::TextButton& button, const juce::String& text)
    {
        button.setButtonText (text);
        button.setTitle (text);
        button.setDescription ("Quick inspector action: " + text);
        button.setColour (juce::TextButton::buttonColourId, tokens::c (tokens::bgControl));
        button.setColour (juce::TextButton::textColourOffId, tokens::c (tokens::fgPrimary));
        addAndMakeVisible (button);
    }

    int deckIndex() const noexcept
    {
        const auto last = state.deckName.getLastCharacter();
        return last >= 'A' && last <= 'D' ? (int) (last - 'A') : 0;
    }

    static void drawMetric (juce::Graphics& g, juce::Rectangle<int> row,
                            const juce::String& label, const juce::String& value)
    {
        g.setColour (tokens::c (tokens::fgMuted));
        g.setFont (juce::FontOptions (tokens::tLabel, juce::Font::bold));
        g.drawText (label, row.removeFromLeft (120), juce::Justification::centredLeft);
        g.setColour (tokens::c (tokens::fgSecondary));
        g.setFont (tokens::numeric (tokens::tControl, true));
        g.drawText (value, row, juce::Justification::centredRight);
    }

    static void drawHealth (juce::Graphics& g, juce::Rectangle<int> row,
                            const juce::String& text)
    {
        const bool warning = text.containsIgnoreCase ("warning")
                          || text.containsIgnoreCase ("missing");
        g.setColour (warning ? tokens::c (tokens::warn)
                             : tokens::c (tokens::signal));
        g.fillEllipse ((float) row.getX(), (float) row.getCentreY() - 3.0f, 6.0f, 6.0f);
        g.setColour (tokens::c (tokens::fgTertiary));
        g.setFont (juce::FontOptions (tokens::tSmall));
        g.drawText (text, row.withTrimmedLeft (14), juce::Justification::centredLeft);
    }

    State state;
    juce::TextButton focus, load, split, sync, clear;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (QuickInspector)
};
} // namespace stemdeck
