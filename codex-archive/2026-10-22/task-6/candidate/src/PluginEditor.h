#pragma once
#include "PluginProcessor.h"
class GFunkEditor final:public juce::AudioProcessorEditor,private juce::Timer {
public:explicit GFunkEditor(GFunkProcessor&);~GFunkEditor()override;void paint(juce::Graphics&)override;void resized()override;
private:void timerCallback()override{repaint();}GFunkProcessor& p;juce::LookAndFeel_V4 look;std::array<juce::Slider,12> knobs;std::array<juce::Label,12> labels;std::array<std::unique_ptr<juce::AudioProcessorValueTreeState::SliderAttachment>,12> attachments;juce::ComboBox presets;juce::TextButton panicButton{"PANIC"},updates{"UPDATES / PLANNED"};juce::ToggleButton mute{"MUTE"};std::unique_ptr<juce::AudioProcessorValueTreeState::ButtonAttachment> muteAttachment;
};
