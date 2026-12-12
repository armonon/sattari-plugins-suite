#pragma once
#include <JuceHeader.h>
#include <sattari_audio_core/SattariVoxSynthEngine.h>
#include "FactoryPresets.h"
class GFunkProcessor final : public juce::AudioProcessor {
public:
 GFunkProcessor();
 void prepareToPlay(double,int) override;
 void releaseResources() override {}
 bool isBusesLayoutSupported(const BusesLayout& l) const override {return l.getMainInputChannelSet().isDisabled()&&(l.getMainOutputChannelSet()==juce::AudioChannelSet::mono()||l.getMainOutputChannelSet()==juce::AudioChannelSet::stereo());}
 void processBlock(juce::AudioBuffer<float>&,juce::MidiBuffer&) override;
 void processBlockBypassed(juce::AudioBuffer<float>& b,juce::MidiBuffer& m) override { resetVoice();b.clear();m.clear(); }
 const juce::String getName() const override {return "G Funk Prototype";}
 bool acceptsMidi() const override{return true;} bool producesMidi() const override{return false;} bool isMidiEffect() const override{return false;}
 double getTailLengthSeconds() const override{return 1.0;}
 bool hasEditor() const override{return true;} juce::AudioProcessorEditor* createEditor() override;
 int getNumPrograms() override{return 6;} int getCurrentProgram() override{return program.load();}
 void setCurrentProgram(int) override; const juce::String getProgramName(int i) override{return i>=0&&i<6?factoryPresets[(size_t)i].name:"";}
 void changeProgramName(int,const juce::String&) override{}
 void getStateInformation(juce::MemoryBlock&) override;void setStateInformation(const void*,int) override;
 void panic() noexcept {panicRequested.store(true);}
 juce::AudioProcessorValueTreeState state;
 static constexpr const char* ids[12]={"sine","triangle","saw","glide","attack","decay","sustain","release","tone","rate","depth","output"};
 std::atomic<float> meter{0};
private:
 static juce::AudioProcessorValueTreeState::ParameterLayout layout();
 void resetVoice() noexcept;void midiEvent(const juce::MidiMessage&) noexcept;void render(juce::AudioBuffer<float>&,int,int) noexcept;
 struct Key{bool down=false,sustained=false;float velocity=0;uint64_t order=0;};
 std::array<std::array<Key,128>,16> keys{};std::array<float,16> bend{},wheel{};std::array<bool,16> pedal{};
 void selectNote(bool retrigger) noexcept;
 std::array<std::atomic<float>*,12> params{};
 std::atomic<float>* mute=nullptr;
 std::atomic<bool> panicRequested{false};std::atomic<int> program{0};
 sattari::dsp::VoxSynthEngine voiceA,voiceB,voiceC;juce::ADSR envelope;
 double sr=48000,lfo=0;int note=-1,channel=0;float velocity=0;uint64_t counter=0;
};
