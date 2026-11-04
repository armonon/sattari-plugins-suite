#pragma once
#include "MainPluginProcessor.h"

// AudioProcessorPlayer negotiates a single hardware-facing bus. Exposing the
// engine directly collapses its optional cue bus into the main layout, so a
// four-output interface would otherwise never receive separate headphone audio.
// This app-only adapter preserves the engine's two logical stereo buses.
class MobileAudioBusAdapter final : public juce::AudioProcessor
{
public:
    explicit MobileAudioBusAdapter(MainPluginProcessor& engine)
        : AudioProcessor(BusesProperties().withInput("Device input",juce::AudioChannelSet::stereo(),true)
                                         .withOutput("Device outputs",juce::AudioChannelSet::stereo(),true)),target(engine) {}
    bool isBusesLayoutSupported(const BusesLayout& layout) const override
    {return layout.inputBuses.size()==1&&layout.outputBuses.size()==1
        &&layout.getMainInputChannelSet().size()<=32&&layout.getMainOutputChannelSet().size()>=1
        &&layout.getMainOutputChannelSet().size()<=64;}
    void prepareToPlay(double rate,int block) override
    {
        if(target.isMasterRecording())target.stopMasterRecording();
        auto layout=target.getBusesLayout();
        const int inputs=getMainBusNumInputChannels(),outputs=getMainBusNumOutputChannels();
        layout.inputBuses.set(0,inputs>0?juce::AudioChannelSet::canonicalChannelSet(inputs):juce::AudioChannelSet::disabled());
        layout.outputBuses.set(0,outputs==1?juce::AudioChannelSet::mono():juce::AudioChannelSet::stereo());
        layout.outputBuses.set(1,outputs>=4?juce::AudioChannelSet::stereo():juce::AudioChannelSet::disabled());
        configured=target.setBusesLayout(layout);
        if(configured){target.setRateAndBufferSizeDetails(rate,block);target.prepareToPlay(rate,block);}
    }
    void releaseResources() override {target.releaseResources();}
    void processBlock(juce::AudioBuffer<float>& audio,juce::MidiBuffer& midi) override
    {
        if(!configured){audio.clear();return;}
        // Device outputs above the two stereo buses remain intentionally silent.
        for(int channel=target.getTotalNumOutputChannels();channel<audio.getNumChannels();++channel)
            if(channel>=target.getTotalNumInputChannels())audio.clear(channel,0,audio.getNumSamples());
        target.processBlock(audio,midi);
        for(int channel=target.getTotalNumOutputChannels();channel<audio.getNumChannels();++channel)
            audio.clear(channel,0,audio.getNumSamples());
    }
    const juce::String getName() const override{return "StemDeck device routing";}
    bool acceptsMidi() const override{return true;}
    bool producesMidi() const override{return true;}
    bool isMidiEffect() const override{return false;}
    double getTailLengthSeconds() const override{return target.getTailLengthSeconds();}
    bool hasEditor() const override{return false;}
    juce::AudioProcessorEditor* createEditor() override{return nullptr;}
    int getNumPrograms() override{return 1;}
    int getCurrentProgram() override{return 0;}
    void setCurrentProgram(int) override{}
    const juce::String getProgramName(int) override{return {};}
    void changeProgramName(int,const juce::String&) override{}
    void getStateInformation(juce::MemoryBlock& data) override{target.getStateInformation(data);}
    void setStateInformation(const void* data,int size) override{target.setStateInformation(data,size);}
private:
    MainPluginProcessor& target;
    bool configured=false; // device lifecycle serializes prepare and render
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(MobileAudioBusAdapter)
};
