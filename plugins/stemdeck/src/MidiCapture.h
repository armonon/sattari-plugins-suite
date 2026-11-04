#pragma once
#include <JuceHeader.h>
#include "MidiPerformance.h"
#include <array>
#include <atomic>
#include <map>
#include <tuple>
#include <vector>

// Single audio-thread writer. Finalization/readback occurs after endTake and the
// recording callback has retired. Fixed event storage never grows during capture.
class MidiCapture
{
public:
    MidiCapture() = default;
    static constexpr int kCapacity=65536;
    struct Event { juce::int64 sample=0; int status=0,data1=0,data2=0,sourceSlot=-1; };
    struct CapturedNote { int pitch=60; double startBeats=0,lengthBeats=.25; int velocity=100,channel=1,releaseVelocity=0,sourceSlot=-1; };
    using CapturedExpression=stemdeck::midi::Expression;
    void beginTake() noexcept {writeIndex.store(0);overflow.store(false);capturing.store(true,std::memory_order_release);}
    void endTake() noexcept {capturing.store(false,std::memory_order_release);}
    bool isCapturing() const noexcept {return capturing.load(std::memory_order_acquire);}
    bool overflowed() const noexcept {return overflow.load();}
    int getNumEvents() const noexcept {return writeIndex.load(std::memory_order_acquire);}
    void captureBlock(const juce::MidiBuffer& midi,juce::int64 blockStartSample,int sourceSlot=-1) noexcept
    {
        if(!isCapturing())return;
        int budget=4096;
        for(const auto meta:midi)
        {
            if(--budget<0){overflow.store(true);break;}
            if(!stemdeck::midi::isShortChannelMessage(meta.data,meta.numBytes))continue;
            const int index=writeIndex.load(std::memory_order_relaxed);
            if(index>=kCapacity){overflow.store(true);break;}
            ring[(size_t)index]={juce::jmax<juce::int64>(0,blockStartSample+meta.samplePosition),meta.data[0],meta.data[1],meta.numBytes>2?meta.data[2]:0,sourceSlot};
            writeIndex.store(index+1,std::memory_order_release);
        }
    }
    std::vector<CapturedNote> takeNotes(double sampleRate,double bpm,juce::int64 endSample) const
    {
        std::vector<CapturedNote> result;
        if(!validTiming(sampleRate,bpm))return result;
        const double factor=bpm/(60*sampleRate);
        using Key=std::tuple<int,int,int>;std::map<Key,Event> held;
        auto close=[&](auto it,juce::int64 at,int release)
        {const auto e=it->second;result.push_back({e.data1,e.sample*factor,juce::jmax(1.0/960,(at-e.sample)*factor),e.data2,(e.status&15)+1,release,e.sourceSlot});held.erase(it);};
        const int count=getNumEvents();
        for(int i=0;i<count;++i)
        {
            const auto& e=ring[(size_t)i];const int type=e.status&0xf0;const Key key{e.sourceSlot,e.status&15,e.data1};
            if(type==0x90&&e.data2>0){if(auto it=held.find(key);it!=held.end())close(it,e.sample,0);held[key]=e;}
            else if(type==0x80||(type==0x90&&e.data2==0)){if(auto it=held.find(key);it!=held.end())close(it,e.sample,type==0x80?e.data2:0);}
            else if(type==0xb0&&(e.data1==120||e.data1==123))
            {for(auto it=held.begin();it!=held.end();){auto current=it++;if(std::get<0>(current->first)==e.sourceSlot&&std::get<1>(current->first)==(e.status&15))close(current,e.sample,0);}}
        }
        while(!held.empty())close(held.begin(),endSample,0);
        std::stable_sort(result.begin(),result.end(),[](const auto& a,const auto& b){return a.startBeats<b.startBeats;});return result;
    }
    std::vector<CapturedExpression> takeExpression(double sampleRate,double bpm) const
    {
        std::vector<CapturedExpression> result;if(!validTiming(sampleRate,bpm))return result;
        const double factor=bpm/(60*sampleRate);
        for(int i=0,n=getNumEvents();i<n;++i){const auto& e=ring[(size_t)i];CapturedExpression x{e.sample*factor,e.status,e.data1,e.data2,e.sourceSlot};if(stemdeck::midi::validExpression(x))result.push_back(x);}
        return result;
    }
    // Called on the finalization worker after PerformanceRecorder has written JSON.
    juce::Result appendToArrangement(const juce::File& file,double sampleRate,double bpm,juce::int64 endSample,int targetLane,const juce::File& sampleFile={},int rootNote=60,bool oneShot=false,bool includeUnscoped=true) const
    {
        auto root=juce::JSON::parse(file);auto* object=root.getDynamicObject();if(!object)return juce::Result::fail("Cannot read captured arrangement.");
        juce::Array<juce::var> notes,expression;
        auto belongs=[&](int slot){return slot==targetLane||(includeUnscoped&&slot<0);};
        for(const auto& n:takeNotes(sampleRate,bpm,endSample))if(belongs(n.sourceSlot))
        {auto* o=new juce::DynamicObject();o->setProperty("pitch",n.pitch);o->setProperty("startBeats",n.startBeats);o->setProperty("lengthBeats",n.lengthBeats);o->setProperty("velocity",n.velocity);o->setProperty("channel",n.channel);o->setProperty("releaseVelocity",n.releaseVelocity);notes.add(juce::var(o));}
        for(const auto& e:takeExpression(sampleRate,bpm))if(belongs(e.sourceSlot))
        {auto* o=new juce::DynamicObject();o->setProperty("timeBeats",e.timeBeats);o->setProperty("status",e.status);o->setProperty("data1",e.data1);o->setProperty("data2",e.data2);expression.add(juce::var(o));}
        if(notes.isEmpty())return juce::Result::ok();
        auto* clip=new juce::DynamicObject();clip->setProperty("slotIndex",targetLane);clip->setProperty("notes",notes);clip->setProperty("expression",expression);clip->setProperty("samplerFile",sampleFile.getFullPathName());clip->setProperty("rootNote",juce::jlimit(0,127,rootNote));clip->setProperty("oneShot",oneShot);clip->setProperty("overflowed",overflowed());
        juce::Array<juce::var> captures;if(auto* previous=root.getProperty("midiCapture",{}).getArray())captures=*previous;
        for(int i=captures.size();--i>=0;)if((int)captures[i].getProperty("slotIndex",-1)==targetLane)captures.remove(i);
        captures.add(juce::var(clip));object->setProperty("midiCapture",captures);
        return file.replaceWithText(juce::JSON::toString(root))?juce::Result::ok():juce::Result::fail("Could not save captured MIDI.");
    }
    juce::Result exportMidi(const juce::File& file,double sampleRate,double bpm,juce::int64 endSample) const
    {
        if(!validTiming(sampleRate,bpm))return juce::Result::fail("Invalid MIDI tempo or sample rate.");
        std::map<int,juce::MidiMessageSequence> tracks;
        for(const auto& n:takeNotes(sampleRate,bpm,endSample))
        {auto& sequence=tracks[n.sourceSlot];auto on=juce::MidiMessage::noteOn(n.channel,n.pitch,(juce::uint8)n.velocity);on.setTimeStamp(n.startBeats*960);sequence.addEvent(on);auto off=juce::MidiMessage::noteOff(n.channel,n.pitch,(juce::uint8)n.releaseVelocity);off.setTimeStamp((n.startBeats+n.lengthBeats)*960);sequence.addEvent(off);}
        for(const auto& e:takeExpression(sampleRate,bpm)){auto m=stemdeck::midi::message(e.status,e.data1,e.data2);m.setTimeStamp(e.timeBeats*960);tracks[e.sourceSlot].addEvent(m);}
        juce::MidiFile midi;midi.setTicksPerQuarterNote(960);juce::MidiMessageSequence tempo;tempo.addEvent(juce::MidiMessage::tempoMetaEvent((int)std::llround(60000000/bpm)));midi.addTrack(tempo);
        for(auto& [slot,sequence]:tracks){sequence.addEvent(juce::MidiMessage::textMetaEvent(3,slot<0?"External MIDI":"Source "+juce::String(slot+1)));sequence.updateMatchedPairs();midi.addTrack(sequence);}
        juce::TemporaryFile temporary(file);juce::FileOutputStream stream(temporary.getFile());if(!stream.openedOk()||!midi.writeTo(stream))return juce::Result::fail("Could not write MIDI file.");stream.flush();if(stream.getStatus().failed())return stream.getStatus();
        return temporary.overwriteTargetFileWithTemporary()?juce::Result::ok():juce::Result::fail("Could not finish MIDI file.");
    }
private:
    static bool validTiming(double sr,double bpm){return std::isfinite(sr)&&std::isfinite(bpm)&&sr>0&&bpm>0;}
    std::array<Event,kCapacity> ring{};std::atomic<int> writeIndex{0};std::atomic<bool> capturing{false},overflow{false};
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(MidiCapture)
};
