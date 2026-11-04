#pragma once
#include <JuceHeader.h>
#include "MidiPerformance.h"
#include <array>

// Fixed voice/controller storage. No JUCE Synthesiser lock, MIDI reallocation,
// or ownership destruction occurs in the render path.
class MidiVoiceEngine
{
public:
    static constexpr int voiceCount=24;
    struct ChannelState
    { int bend=8192, bendSemitones=2, volume=127, expression=127, pan=64, pressure=0, modulation=0, brightness=0, program=0, rpnMsb=127,rpnLsb=127;bool sustain=false; };
    struct Voice
    { bool active=false,held=false,releasing=false;int channel=1,note=60,pressure=0;float velocity=0,envelope=0;double phase=0,position=0;juce::uint64 serial=0; };
    struct Snapshot {std::array<ChannelState,16> channels;std::array<Voice,voiceCount> voices;juce::uint64 serial=0;double modulationPhase=0;};
    struct SampleView {const juce::AudioBuffer<float>* audio=nullptr;double rate=44100;int rootNote=60;bool oneShot=false;};

    void prepare(double rate) noexcept {sr=std::isfinite(rate)&&rate>0?rate:44100;reset();}
    void reset() noexcept {state=Snapshot{};}
    void allNotesOff(int channel=0) noexcept {for(auto& v:state.voices)if(channel==0||v.channel==channel)v=Voice{};}
    bool isActive() const noexcept {for(const auto& v:state.voices)if(v.active)return true;return false;}
    Snapshot snapshot() const noexcept {return state;}
    void restore(const Snapshot& s) noexcept {state=s;}
    void setSampleView(SampleView view) noexcept {sample=view;}
    void handle(int status,int a,int b) noexcept
    {
        if(status<0x80||status>=0xf0)return;const int channel=(status&15)+1,type=status&0xf0;
        a=juce::jlimit(0,127,a);b=juce::jlimit(0,127,b);auto& c=state.channels[(size_t)channel-1];
        if(type==0x90&&b>0)
        {
            for(auto& v:state.voices)if(v.active&&v.channel==channel&&v.note==a){v.held=false;v.releasing=true;}
            auto* v=&state.voices[0];for(auto& candidate:state.voices){if(!candidate.active){v=&candidate;break;}if(candidate.serial<v->serial)v=&candidate;}
            *v=Voice{};v->active=v->held=true;v->channel=channel;v->note=a;v->velocity=b/127.0f;v->serial=++state.serial;return;
        }
        if(type==0x80||(type==0x90&&b==0))
        {for(auto& v:state.voices)if(v.active&&v.channel==channel&&v.note==a){v.held=false;if(!c.sustain&&!sample.oneShot)v.releasing=true;}return;}
        if(type==0xe0){c.bend=a+(b<<7);return;}
        if(type==0xd0){c.pressure=a;return;}
        if(type==0xa0){for(auto& v:state.voices)if(v.active&&v.channel==channel&&v.note==a)v.pressure=b;return;}
        if(type==0xc0){c.program=a;return;}
        if(type!=0xb0)return;
        switch(a)
        {
            case 1:c.modulation=b;break;case 7:c.volume=b;break;case 10:c.pan=b;break;case 11:c.expression=b;break;
            case 64:c.sustain=b>=64;if(!c.sustain&&!sample.oneShot)for(auto& v:state.voices)if(v.channel==channel&&!v.held)v.releasing=true;break;
            case 74:c.brightness=b;break;case 100:c.rpnLsb=b;break;case 101:c.rpnMsb=b;break;
            case 6:if(c.rpnMsb==0&&c.rpnLsb==0)c.bendSemitones=juce::jlimit(0,24,b);break;
            case 120:allNotesOff(channel);break;
            case 121:c=ChannelState{};for(auto& v:state.voices)if(v.channel==channel&&!v.held)v.releasing=true;break;
            case 123:for(auto& v:state.voices)if(v.channel==channel){v.held=false;if(!c.sustain)v.releasing=true;}break;
            default:break;
        }
    }
    void processMidi(juce::AudioBuffer<float>& out,const juce::MidiBuffer& midi,int count,float gain=1,int channelFilter=0) noexcept
    {
        count=juce::jlimit(0,out.getNumSamples(),count);int offset=0,events=0;
        for(const auto& m:midi)
        {
            if(++events>4096){allNotesOff();break;}
            if(!stemdeck::midi::isShortChannelMessage(m.data,m.numBytes))continue;
            if(channelFilter>0&&((m.data[0]&15)+1)!=channelFilter)continue;
            const int at=juce::jlimit(0,count,m.samplePosition);if(at>offset)render(out,offset,at-offset,gain);offset=at;
            handle(m.data[0],m.data[1],m.numBytes>2?m.data[2]:0);
        }
        if(offset<count)render(out,offset,count-offset,gain);
    }
    void advanceWithoutAudio(juce::int64 frames) noexcept
    {
        if(frames<=0)return;
        for(auto& v:state.voices)if(v.active)
        {
            const auto& c=state.channels[(size_t)v.channel-1];const auto bend=bendFor(c);
            v.phase=std::fmod(v.phase+frequency(v.note,bend)*frames/sr,1.0);
            v.position+=sample.rate/sr*std::pow(2.0,(v.note-sample.rootNote+bend)/12.0)*frames;
            v.envelope=v.releasing?juce::jmax(0.0f,v.envelope-(float)(frames/(sr*.12))):juce::jmin(1.0f,v.envelope+(float)(frames/(sr*.005)));
            if(v.envelope<=0||(sample.audio&&v.position>=sample.audio->getNumSamples()))v.active=false;
        }
        state.modulationPhase=std::fmod(state.modulationPhase+frames*5.5/sr,1.0);
    }
    void render(juce::AudioBuffer<float>& out,int start,int count,float gain=1) noexcept
    {
        if(out.getNumChannels()==0)return;count=juce::jlimit(0,out.getNumSamples()-start,count);
        // Controllers are constant between MIDI events. Compute pitch conversions
        // once for this segment instead of pow() per voice per output sample.
        std::array<double,voiceCount> increments{};
        for(size_t i=0;i<state.voices.size();++i){const auto& v=state.voices[i];if(!v.active)continue;const double bend=bendFor(state.channels[(size_t)v.channel-1]);increments[i]=sample.audio?sample.rate/sr*std::pow(2.0,(v.note-sample.rootNote+bend)/12.0):frequency(v.note,bend)/sr;}
        for(int n=0;n<count;++n)
        {
            float left=0,right=0;const double vibrato=std::sin(state.modulationPhase*juce::MathConstants<double>::twoPi);
            for(size_t index=0;index<state.voices.size();++index)if(auto& v=state.voices[index];v.active)
            {
                const auto& c=state.channels[(size_t)v.channel-1];const double increment=increments[index]*(1.0+vibrato*(c.modulation/127.0)*.0202168);
                v.envelope=v.releasing?juce::jmax(0.0f,v.envelope-(float)(1/(sr*.12))):juce::jmin(1.0f,v.envelope+(float)(1/(sr*.005)));
                if(v.envelope<=0){v.active=false;continue;}
                float l=0,r=0;
                if(sample.audio)
                {
                    const int length=sample.audio->getNumSamples();if(v.position>=length-1||length<2){v.active=false;continue;}
                    const int p=(int)v.position;const float fraction=(float)(v.position-p);const int rc=juce::jmin(1,sample.audio->getNumChannels()-1);
                    l=juce::jmap(fraction,sample.audio->getSample(0,p),sample.audio->getSample(0,p+1));r=juce::jmap(fraction,sample.audio->getSample(rc,p),sample.audio->getSample(rc,p+1));
                    v.position+=increment;
                }
                else
                {
                    const float pressure=juce::jmax(c.pressure,v.pressure)/127.0f;
                    const double phase=v.phase*juce::MathConstants<double>::twoPi;
                    const float harmonic=(c.brightness/127.0f)*.2f+pressure*.12f+(c.program%3)*.07f;
                    l=r=(float)(std::sin(phase)+harmonic*std::sin(phase*2))*.16f;
                    v.phase+=juce::jmin(.45,increment);if(v.phase>=1)v.phase-=1;
                }
                const float amplitude=v.velocity*v.envelope*(c.volume/127.0f)*(c.expression/127.0f)*(1.0f+juce::jmax(c.pressure,v.pressure)/127.0f*.2f)*gain;
                const float pan=(c.pan-64)/64.0f;left+=l*amplitude*(pan>0?1-pan:1);right+=r*amplitude*(pan<0?1+pan:1);
            }
            if(out.getNumChannels()==1)out.addSample(0,start+n,(left+right)*.5f);
            else{out.addSample(0,start+n,left);out.addSample(1,start+n,right);}
            state.modulationPhase+=5.5/sr;if(state.modulationPhase>=1)state.modulationPhase-=1;
        }
    }
private:
    static double bendFor(const ChannelState& c) noexcept {return (c.bend-8192)/(c.bend>=8192?8191.0:8192.0)*c.bendSemitones;}
    static double frequency(int note,double bend) noexcept {return 440.0*std::pow(2.0,(note-69+bend)/12.0);}
    double sr=44100;Snapshot state;SampleView sample;
};
