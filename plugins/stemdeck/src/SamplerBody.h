#pragma once
#include "ChannelBody.h"
#include "DeckPlayer.h"
#include "MidiVoiceEngine.h"
#include "MidiRealtimePublication.h"

class SamplerBody final : public ChannelBody
{
public:
    ChannelType type() const noexcept override{return ChannelType::sampler;}
    // Message thread. Resident one-shots only: the processor decodes off-thread.
    bool setLoadedAudio(std::shared_ptr<const DeckPlayer::LoadedAudio> audio)
    {
        if(audio&&(audio->streamed||!std::isfinite(audio->sourceSampleRate)||audio->sourceSampleRate<8000||audio->sourceSampleRate>384000||audio->audio.getNumSamples()<2||audio->audio.getNumChannels()<1
            ||audio->audio.getNumSamples()>audio->sourceSampleRate*60
            ||(juce::int64)audio->audio.getNumSamples()*audio->audio.getNumChannels()*sizeof(float)>64*1024*1024))return false;
        auto payload=std::make_shared<SamplePayload>();payload->audio=std::move(audio);payload->generation=++generation;samples.publish(std::move(payload));return true;
    }
    std::shared_ptr<const DeckPlayer::LoadedAudio> getLoadedAudio() const{auto payload=samples.getOnMessageThread();return payload?payload->audio:nullptr;}
    juce::String getPath() const {auto sample=getLoadedAudio();return sample?sample->path:juce::String{};}
    void setRootNote(int note) noexcept{rootNote.store(juce::jlimit(0,127,note));}
    int getRootNote() const noexcept{return rootNote.load();}
    void setMidiChannel(int channel) noexcept{midiChannel.store(juce::jlimit(0,16,channel));}
    int getMidiChannel() const noexcept{return midiChannel.load();}
    void setGain(float value) noexcept{gain.store(std::isfinite(value)?juce::jlimit(0.f,3.f,value):0.f);}
    float getGain() const noexcept{return gain.load();}
    void setOneShot(bool value) noexcept{oneShot.store(value);}
    bool isOneShot() const noexcept{return oneShot.load();}
    bool isActive() const noexcept{return active.load();}
    bool hasReceivedMidi() const noexcept{return received.load();}
    void prepare(double rate,int,int) override{engine.prepare(rate);lastGeneration=0;}
    void release() override{engine.allNotesOff();active.store(false);}
    void processInto(juce::AudioBuffer<float>& scratch,const BlockContext& ctx) noexcept override
    {
        const auto* payload=samples.pin();const auto* sample=payload?payload->audio.get():nullptr;
        if(payload&&payload->generation!=lastGeneration){engine.allNotesOff();lastGeneration=payload->generation;}
        if(!sample){samples.unpin();active.store(false);return;}
        engine.setSampleView({&sample->audio,sample->sourceSampleRate,rootNote.load(),oneShot.load()});
        if(ctx.midi){int budget=4096;for(const auto& event:*ctx.midi){if(--budget<0)break;if(event.numBytes==3&&(event.data[0]&0xf0)==0x90&&event.data[2]>0&&
            (midiChannel.load()==0||(event.data[0]&15)+1==midiChannel.load())){received.store(true);break;}
            }
            engine.processMidi(scratch,*ctx.midi,ctx.numSamples,gain.load(),midiChannel.load());}
        else engine.render(scratch,0,ctx.numSamples,gain.load());
        active.store(engine.isActive());samples.unpin();
    }
private:
    struct SamplePayload{std::shared_ptr<const DeckPlayer::LoadedAudio> audio;juce::uint64 generation=0;};
    MidiRealtimePublication<SamplePayload> samples;MidiVoiceEngine engine;
    juce::uint64 generation=0,lastGeneration=0;
    std::atomic<int> rootNote{60},midiChannel{0};std::atomic<float> gain{1};
    std::atomic<bool> oneShot{false},active{false},received{false};
};
