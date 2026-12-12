#include "PluginProcessor.h"
#include "PluginEditor.h"
#include <set>
constexpr const char* GFunkProcessor::ids[12];
juce::AudioProcessorValueTreeState::ParameterLayout GFunkProcessor::layout(){
 juce::AudioProcessorValueTreeState::ParameterLayout l;
 const char* names[]={"Sine","Triangle","Saw","Glide ms","Attack ms","Decay ms","Sustain","Release ms","Tone Hz","Vibrato Hz","Vibrato cents","Output dB"};
 const float lo[]={0,0,0,0,3,20,0,30,100,0.5f,0,-60};const float hi[]={1,1,1,500,1000,2000,1,2000,16000,10,100,-6};
 for(int i=0;i<12;++i){juce::NormalisableRange<float> r(lo[i],hi[i]);if(i==8)r.setSkewForCentre(1500);l.add(std::make_unique<juce::AudioParameterFloat>(juce::ParameterID(ids[i],1),names[i],r,factoryPresets[0].values[(size_t)i]));}
 l.add(std::make_unique<juce::AudioParameterBool>(juce::ParameterID("mute",1),"Mute bypass",false));return l;
}
GFunkProcessor::GFunkProcessor():AudioProcessor(BusesProperties().withOutput("Output",juce::AudioChannelSet::stereo(),true)),state(*this,nullptr,"GFUNK_STATE",layout()){
 for(int i=0;i<12;++i)params[(size_t)i]=state.getRawParameterValue(ids[i]);mute=state.getRawParameterValue("mute");
}
void GFunkProcessor::resetVoice() noexcept{for(auto& ch:keys)for(auto& k:ch)k={};pedal.fill(false);bend.fill(0);wheel.fill(0);note=-1;velocity=0;envelope.reset();voiceA.reset();voiceB.reset();voiceC.reset();meter.store(0);counter=0;}
void GFunkProcessor::prepareToPlay(double rate,int){sr=std::isfinite(rate)&&rate>=8000?rate:48000;voiceA.prepare(sr);voiceB.prepare(sr);voiceC.prepare(sr);envelope.setSampleRate(sr);lfo=0;resetVoice();}
void GFunkProcessor::setCurrentProgram(int i){if(i<0||i>=6)return;for(int j=0;j<12;++j){auto* p=state.getParameter(ids[j]);p->setValueNotifyingHost(p->convertTo0to1(factoryPresets[(size_t)i].values[(size_t)j]));}program.store(i);panic();}
void GFunkProcessor::selectNote(bool retrigger) noexcept{uint64_t newest=0;int next=-1,ch=0;for(int c=0;c<16;++c)for(int n=0;n<128;++n){const auto& k=keys[(size_t)c][(size_t)n];if((k.down||k.sustained)&&k.order>newest){newest=k.order;next=n;ch=c;}}
 bool silent=note<0;note=next;channel=ch;if(note<0)envelope.noteOff();else{velocity=keys[(size_t)ch][(size_t)note].velocity;if(silent||retrigger)envelope.noteOn();}}
void GFunkProcessor::midiEvent(const juce::MidiMessage& m) noexcept{int c=m.getChannel()-1;if(c<0||c>=16)return;
 if(m.isNoteOn()){auto& k=keys[(size_t)c][(size_t)m.getNoteNumber()];k={true,false,m.getFloatVelocity(),++counter};selectNote(false);}
 else if(m.isNoteOff()){auto& k=keys[(size_t)c][(size_t)m.getNoteNumber()];if(k.down){k.down=false;k.sustained=pedal[(size_t)c];selectNote(false);}}
 else if(m.isPitchWheel())bend[(size_t)c]=(m.getPitchWheelValue()-8192)/8192.0f*2.0f;
 else if(m.isController()){int cc=m.getControllerNumber(),v=m.getControllerValue();if(cc==1)wheel[(size_t)c]=v/127.0f;else if(cc==64){pedal[(size_t)c]=v>=64;if(v<64){for(auto& k:keys[(size_t)c])k.sustained=false;selectNote(false);}}else if(cc==120){for(auto& k:keys[(size_t)c])k={};selectNote(false);if(note<0){envelope.reset();voiceA.reset();voiceB.reset();voiceC.reset();}}else if(cc==123){for(auto& k:keys[(size_t)c])k={};selectNote(false);}else if(cc==121){bend[(size_t)c]=wheel[(size_t)c]=0;pedal[(size_t)c]=false;for(auto& k:keys[(size_t)c])k.sustained=false;selectNote(false);}}
}
void GFunkProcessor::render(juce::AudioBuffer<float>& b,int start,int end) noexcept{
 float v[12];for(int i=0;i<12;++i)v[i]=params[(size_t)i]->load();
 juce::ADSR::Parameters e;e.attack=v[4]*.001f;e.decay=v[5]*.001f;e.sustain=v[6];e.release=v[7]*.001f;envelope.setParameters(e);
 sattari::dsp::VoxSynthEngine::Params p;p.mix=0;p.glideMs=v[3];p.filterBaseHz=juce::jmin(v[8],(float)sr*.4f);p.filterAmount=0;p.filterReso=.1f;p.level=1;
 float sum=juce::jmax(.001f,v[0]+v[1]+v[2]),gain=juce::Decibels::decibelsToGain(v[11]);float peak=0;
 p.osc1Wave=p.osc2Wave=sattari::dsp::VoxSynthEngine::Sine;voiceA.setParams(p);p.osc1Wave=p.osc2Wave=sattari::dsp::VoxSynthEngine::Triangle;voiceB.setParams(p);p.osc1Wave=p.osc2Wave=sattari::dsp::VoxSynthEngine::Saw;voiceC.setParams(p);
 for(int i=start;i<end;++i){lfo+=v[9]/sr;if(lfo>=1)lfo-=1;float semis=bend[(size_t)channel]+std::sin(juce::MathConstants<double>::twoPi*lfo)*(v[10]+wheel[(size_t)channel]*40)*.01f;float hz=(float)(440*std::pow(2.0,((note<0?60:note)-69+semis)/12.0));hz=juce::jlimit(8.0f,(float)sr*.2f,hz);
 // Preserve release pitch after key-up; envelope owns note release, engine follows it.
 if(note>=0){voiceA.setTarget(hz,1,0,true);voiceB.setTarget(hz,1,0,true);voiceC.setTarget(hz,1,0,true);}
 float a=0,t=0,s=0;voiceA.render(&a,1);voiceB.render(&t,1);voiceC.render(&s,1);float env=envelope.getNextSample();float x=(a*v[0]+t*v[1]+s*v[2])/sum*env*velocity*gain;float y=std::isfinite(x)?0.45f*std::tanh(x/0.45f):0;peak=juce::jmax(peak,std::abs(y));for(int ch=0;ch<b.getNumChannels();++ch)b.setSample(ch,i,y);
 }meter.store(peak,std::memory_order_relaxed);
}
void GFunkProcessor::processBlock(juce::AudioBuffer<float>& b,juce::MidiBuffer& midi){juce::ScopedNoDenormals nd;b.clear();if(panicRequested.exchange(false)||mute->load()>.5f){resetVoice();midi.clear();return;}int pos=0;for(const auto metadata:midi){int at=juce::jlimit(pos,b.getNumSamples(),metadata.samplePosition);render(b,pos,at);midiEvent(metadata.getMessage());pos=at;}render(b,pos,b.getNumSamples());midi.clear();}
void GFunkProcessor::getStateInformation(juce::MemoryBlock& out){auto tree=state.copyState();tree.setProperty("schema",1,nullptr);tree.setProperty("program",program.load(),nullptr);juce::MemoryOutputStream stream(out,false);tree.writeToStream(stream);}
void GFunkProcessor::setStateInformation(const void* data,int size){if(size<1||size>65536)return;auto tree=juce::ValueTree::readFromData(data,(size_t)size);if(!tree.hasType("GFUNK_STATE"))return;std::set<juce::String> seen;if((int)tree.getProperty("schema",0)!=1)return;for(auto child:tree){auto id=child.getProperty("id").toString();auto* p=state.getParameter(id);if(!seen.insert(id).second||!p||!child.hasProperty("value"))return;auto value=child.getProperty("value");if(!(value.isDouble()||value.isInt()||value.isInt64())||!std::isfinite((double)value))return;auto r=p->getNormalisableRange();if((double)value<r.start||(double)value>r.end)return;}if(tree.getNumChildren()!=13)return;state.replaceState(tree);program.store(juce::jlimit(0,5,(int)tree.getProperty("program",0)));panic();}
juce::AudioProcessorEditor* GFunkProcessor::createEditor(){return new GFunkEditor(*this);}
juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter(){return new GFunkProcessor;}
