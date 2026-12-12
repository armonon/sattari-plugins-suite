#undef NDEBUG
#include "PluginProcessor.h"
#include <iostream>
#include <fstream>
#include <cassert>
#include <cstdlib>
#include <new>
static thread_local bool watch=false;static thread_local int allocations=0;
void* operator new(std::size_t n){if(watch)++allocations;if(void* p=std::malloc(n))return p;throw std::bad_alloc();}
void operator delete(void* p) noexcept{std::free(p);}
void* operator new[](std::size_t n){return ::operator new(n);}
void operator delete[](void* p) noexcept{std::free(p);}
static float run(GFunkProcessor& p,juce::AudioBuffer<float>& b,juce::MidiBuffer& m){watch=true;p.processBlock(b,m);watch=false;assert(allocations==0);float peak=0;for(int c=0;c<b.getNumChannels();++c)for(int i=0;i<b.getNumSamples();++i){auto v=b.getSample(c,i);assert(std::isfinite(v)&&std::abs(v)<=.451f);peak=std::max(peak,std::abs(v));}return peak;}
int main(int argc,char** argv){juce::ScopedJuceInitialiser_GUI gui;GFunkProcessor p;int checks=0;for(double sr:{22050.,44100.,48000.,96000.,192000.})for(int n:{1,17,64,511,2048}){p.prepareToPlay(sr,n);juce::AudioBuffer<float>b(2,n);juce::MidiBuffer m;assert(run(p,b,m)==0);m.addEvent(juce::MidiMessage::noteOn(1,60,(juce::uint8)90),0);for(int j=0;j<(int)sr/n+1;++j)run(p,b,m);m.addEvent(juce::MidiMessage::noteOff(1,60),0);for(int j=0;j<(int)sr/n+1;++j)run(p,b,m);assert(run(p,b,m)<1e-6);checks++;}
 p.prepareToPlay(48000,256);juce::AudioBuffer<float>b(2,256);juce::MidiBuffer m;for(int preset=0;preset<6;++preset){p.setCurrentProgram(preset);run(p,b,m);m.addEvent(juce::MidiMessage::noteOn(1,48,(juce::uint8)100),17);float peak=0;for(int i=0;i<200;++i)peak=std::max(peak,run(p,b,m));assert(peak>1e-4);m.addEvent(juce::MidiMessage::pitchWheel(1,16383),0);m.addEvent(juce::MidiMessage::controllerEvent(1,1,127),0);run(p,b,m);p.panic();assert(run(p,b,m)==0);checks++;}
 p.setCurrentProgram(2);juce::MemoryBlock saved;p.getStateInformation(saved);p.setCurrentProgram(4);p.setStateInformation(saved.getData(),(int)saved.getSize());assert(p.getCurrentProgram()==2);assert(std::abs(p.state.getRawParameterValue("glide")->load()-factoryPresets[2].values[3])<.01);checks++;

 p.prepareToPlay(48000,256);p.panic();run(p,b,m);
 m.addEvent(juce::MidiMessage::noteOn(1,60,(juce::uint8)100),0);m.addEvent(juce::MidiMessage::noteOn(1,67,(juce::uint8)100),64);run(p,b,m);
 m.addEvent(juce::MidiMessage::controllerEvent(1,64,127),0);m.addEvent(juce::MidiMessage::noteOff(1,67),64);run(p,b,m);m.addEvent(juce::MidiMessage::noteOff(1,60),0);run(p,b,m);for(int i=0;i<50;++i)run(p,b,m);assert(run(p,b,m)>0);
 m.addEvent(juce::MidiMessage::controllerEvent(1,64,0),0);run(p,b,m);for(int i=0;i<500;++i)run(p,b,m);assert(run(p,b,m)<1e-6);checks++;
 for(int cc:{120,123}){m.addEvent(juce::MidiMessage::noteOn(2,48,(juce::uint8)100),0);for(int i=0;i<30;++i)run(p,b,m);m.addEvent(juce::MidiMessage::controllerEvent(2,cc,0),0);for(int i=0;i<500;++i)run(p,b,m);assert(run(p,b,m)<1e-6);checks++;}
 m.addEvent(juce::MidiMessage::noteOn(1,72,(juce::uint8)100),0);run(p,b,m);p.processBlockBypassed(b,m);assert(b.getMagnitude(0,256)==0);for(int i=0;i<50;++i)assert(run(p,b,m)==0);checks++;
 juce::MemoryBlock before;p.getStateInformation(before);char bad[8]={};p.setStateInformation(bad,8);juce::MemoryBlock after;p.getStateInformation(after);assert(before==after);checks++;
 juce::Random rng(945);for(int i=0;i<2000;++i){int ch=rng.nextInt(16)+1,n=rng.nextInt(128);m.addEvent(i%2?juce::MidiMessage::noteOn(ch,n,(juce::uint8)rng.nextInt(128)):juce::MidiMessage::noteOff(ch,n),rng.nextInt(256));if(i%31==0)m.addEvent(juce::MidiMessage::allSoundOff(ch),255);run(p,b,m);}p.panic();assert(run(p,b,m)==0);checks++;
 // Offline original monophonic phrase, never opens audio device.
 p.setCurrentProgram(2);p.prepareToPlay(48000,256);run(p,b,m);juce::File dir(argc>1?argv[1]:"/tmp/gfunk-evidence");dir.createDirectory();juce::WavAudioFormat wav;std::unique_ptr<juce::OutputStream> stream=dir.getChildFile("G-Funk-original-midi-demo.wav").createOutputStream();assert(stream);stream->setPosition(0);static_cast<juce::FileOutputStream*>(stream.get())->truncate();auto writer=wav.createWriterFor(stream,juce::AudioFormatWriterOptions().withSampleRate(48000).withNumChannels(2).withBitsPerSample(24));int notes[]={60,67,70,72,67,63,60,48};for(int k=0;k<8;++k){m.addEvent(juce::MidiMessage::noteOn(1,notes[k],(juce::uint8)86),0);for(int j=0;j<90;++j){run(p,b,m);writer->writeFromAudioSampleBuffer(b,0,256);}m.addEvent(juce::MidiMessage::noteOff(1,notes[k]),0);for(int j=0;j<20;++j){run(p,b,m);writer->writeFromAudioSampleBuffer(b,0,256);}}writer.reset();
 auto editor=std::unique_ptr<juce::AudioProcessorEditor>(p.createEditor());auto image=editor->createComponentSnapshot(editor->getLocalBounds(),true,1);juce::PNGImageFormat png;auto os=dir.getChildFile("G-Funk-native-editor.png").createOutputStream();assert(os);os->setPosition(0);os->truncate();assert(png.writeImageToStream(image,*os));std::cout<<"PASS "<<checks<<" grouped contracts; native editor render and offline MIDI WAV created; no ordinary new/new[] allocations observed in processBlock\n";
 if(argc>2){class Window:public juce::DocumentWindow{public:Window(juce::Component* c):DocumentWindow("G Funk / silent native preview",juce::Colour(0xff171123),DocumentWindow::closeButton){setUsingNativeTitleBar(true);setContentOwned(c,true);setBounds(100,100,960,700);setVisible(true);}void closeButtonPressed()override{juce::MessageManager::getInstance()->stopDispatchLoop();}};Window window(p.createEditor());juce::MessageManager::getInstance()->runDispatchLoop();}
}
