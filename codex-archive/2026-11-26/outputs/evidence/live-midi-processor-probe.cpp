#include "PluginProcessor.h"
#include <cmath>
#include <cstdio>
#include <vector>

static void set(SattariAutoPitchAudioProcessor& p,const char* id,float v){auto* q=p.parameters().getParameter(id);q->setValueNotifyingHost(q->convertTo0to1(v));}
static void render(int mode) {
 SattariAutoPitchAudioProcessor p;
 set(p,"keyRoot",0);set(p,"scaleMode",2);set(p,"midiTarget",1);set(p,"amount",1);set(p,"speed",1);set(p,"doNoHarm",0);
 set(p,"vibrato",0);set(p,"humanize",0);
 set(p,"liveMode",mode>0?1:0);set(p,"liveProfile",mode==3?1:0);set(p,"extremeLive",mode==1?1:0);
 p.prepareToPlay(48000,512);
 double phase=0,maxdiff=0,err=0,energy=0;int count=0;
 for(int b=0;b<240;++b){juce::AudioBuffer<float> x(2,512);
  for(int i=0;i<512;++i){float v=.18f*std::sin(phase);phase+=6.283185307179586*440/48000;x.setSample(0,i,v);x.setSample(1,i,v);}
  juce::MidiBuffer midi;if(b==0)midi.addEvent(juce::MidiMessage::noteOn(1,72,(juce::uint8)100),0);
  p.processBlock(x,midi);
  for(int i=0;i<512;++i){double a=x.getSample(0,i),d=a-x.getSample(1,i);maxdiff=std::max(maxdiff,std::abs(d));err+=d*d;energy+=a*a;++count;}
 }
 std::printf("mode=%d latency=%d held=C5 status=%s maxLR=%g diffRMS=%g diffRelativeDb=%g\n",mode,p.getLatencySamples(),p.getLiveStatusSummary().toRawUTF8(),maxdiff,std::sqrt(err/count),10*std::log10(err/energy));
 p.releaseResources();
}
static void keymap(){
 SattariAutoPitchAudioProcessor p;
 juce::MemoryBlock blank; p.getStateInformation(blank);
 auto xml=juce::AudioProcessor::getXmlFromBinary(blank.getData(),(int)blank.getSize());
 auto state=juce::ValueTree::fromXml(*xml);
 state.removeChild(state.getChildWithName("KeyMap"),nullptr);
 juce::MemoryBlock old;juce::AudioProcessor::copyXmlToBinary(*state.createXml(),old);
 juce::ValueTree map("KeyMap"),seg("Seg");map.setProperty("file","PreviousSong.wav",nullptr);map.setProperty("dur",120.0,nullptr);seg.setProperty("t",0.0,nullptr);seg.setProperty("r",7,nullptr);seg.setProperty("s",0,nullptr);seg.setProperty("c",.9,nullptr);map.appendChild(seg,nullptr);state.appendChild(map,nullptr);
 juce::MemoryBlock populated;juce::AudioProcessor::copyXmlToBinary(*state.createXml(),populated);
 p.setStateInformation(populated.getData(),(int)populated.getSize());
 std::printf("mapBefore=%zu ",p.getKeyMapSegments().size());
 p.setStateInformation(old.getData(),(int)old.getSize());
 std::printf("mapAfterLegacyLoad=%zu file=%s\n",p.getKeyMapSegments().size(),p.getKeyMapStatus().loadedFileName.toRawUTF8());
}
int main(){juce::ScopedJuceInitialiser_GUI juce;for(int m=0;m<4;++m)render(m);keymap();}
