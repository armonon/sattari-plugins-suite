#pragma once
#include <JuceHeader.h>
#include "MidiVoiceEngine.h"
#include "MidiRealtimePublication.h"
#include "MidiSampleData.h"
#include "EQProcessor.h"
#include "FilterProcessor.h"
#include "DeckFX.h"
#include <array>
#include <atomic>
#include <vector>

// Immutable schedules are built off the audio thread. Rendering uses fixed voice
// storage, a bounded event budget and precomputed seek checkpoints.
class MidiClipPlayer
{
    struct Schedule;
public:
    static constexpr int numLanes=17;
    struct SourceNote {int lane=0,pitch=60;double startBeats=0,lengthBeats=1;int velocity=100,channel=1,releaseVelocity=0;};
    struct SourceExpression {int lane=0;double timeBeats=0;int status=0xb0,data1=0,data2=0;};
    struct LaneInstrument {int lane=0;juce::File sampleFile;int rootNote=60;bool oneShot=false;};
    struct LaneAutomation {int lane=0;std::vector<std::pair<double,float>> gainAutomation,lowAutomation,midAutomation,highAutomation,filterAutomation,reverbAutomation,echoAutomation;};
    using PreparedSequence=std::shared_ptr<const Schedule>;
    void prepare(double sampleRate,int blockSize)
    {sr=std::isfinite(sampleRate)&&sampleRate>0?sampleRate:44100;for(auto& synth:synths)synth.prepare(sr);live.prepare(sr);for(auto& g:laneGain)g.store(1);expectedPos=-1;for(auto& d:dsp){d.buffer.setSize(2,juce::jmax(1,blockSize));d.eq.prepare(sr,2);d.filter.prepare(sr);d.fx.prepare(sr,blockSize);}}
    void processLive(juce::AudioBuffer<float>& out,const juce::MidiBuffer& midi,int n,float gain,int channelFilter=0) noexcept
    {live.processMidi(out,midi,n,gain,channelFilter);}
    bool liveIsActive() const noexcept{return live.isActive();}
    void liveAllNotesOff() noexcept{live.allNotesOff();}
    void setLaneGain(int lane,float value) noexcept{if(juce::isPositiveAndBelow(lane,numLanes))laneGain[(size_t)lane].store(std::isfinite(value)?juce::jlimit(0.f,3.f,value):0.f);}
    void setNotes(const std::vector<SourceNote>& notes,double bpm){setSequence(notes,{},bpm);}
    bool setSequence(const std::vector<SourceNote>& notes,const std::vector<SourceExpression>& expression,double bpm,const std::vector<LaneInstrument>& instruments={},const std::vector<LaneAutomation>& automation={})
    {auto result=buildSequence(notes,expression,bpm,instruments,automation);if(!result)return false;publishSequence(std::move(result));return true;}
    void publishSequence(PreparedSequence sequence){schedules.publish(std::move(sequence));}
    PreparedSequence buildSequence(const std::vector<SourceNote>& notes,const std::vector<SourceExpression>& expression,double bpm,const std::vector<LaneInstrument>& instruments={},const std::vector<LaneAutomation>& automation={})
    {
        if(!std::isfinite(bpm)||bpm<=0||notes.size()*2+expression.size()>131072)return {};
        auto built=std::make_shared<Schedule>();built->generation=++generation;const double factor=sr*60/bpm;
        for(const auto& instrument:instruments)
        {
            if(!juce::isPositiveAndBelow(instrument.lane,numLanes))return {};
            auto& lane=built->lanes[(size_t)instrument.lane];lane.root=juce::jlimit(0,127,instrument.rootNote);lane.oneShot=instrument.oneShot;
            if(instrument.sampleFile!=juce::File{}){lane.sample=MidiSampleData::load(instrument.sampleFile);if(!lane.sample)return {};}
        }
        for(const auto& note:notes)
        {
            if(!juce::isPositiveAndBelow(note.lane,numLanes)||note.pitch<0||note.pitch>127||note.channel<1||note.channel>16
               ||!std::isfinite(note.startBeats)||!std::isfinite(note.lengthBeats)||note.startBeats<0||note.lengthBeats<=0||note.startBeats+note.lengthBeats>1000000)return {};
            auto& events=built->lanes[(size_t)note.lane].events;const int ch=note.channel-1;
            events.push_back({(juce::int64)std::llround(note.startBeats*factor),0x90+ch,note.pitch,juce::jlimit(1,127,note.velocity)});
            events.push_back({(juce::int64)std::llround((note.startBeats+note.lengthBeats)*factor),0x80+ch,note.pitch,juce::jlimit(0,127,note.releaseVelocity)});
        }
        for(const auto& event:expression)
        {if(!juce::isPositiveAndBelow(event.lane,numLanes)||!stemdeck::midi::validExpression({event.timeBeats,event.status,event.data1,event.data2})||event.timeBeats>1000000)return {};
         built->lanes[(size_t)event.lane].events.push_back({(juce::int64)std::llround(event.timeBeats*factor),event.status,event.data1,event.data2});}
        for(auto curves:automation){if(!juce::isPositiveAndBelow(curves.lane,numLanes))return {};for(auto* points:{&curves.gainAutomation,&curves.lowAutomation,&curves.midAutomation,&curves.highAutomation,&curves.filterAutomation,&curves.reverbAutomation,&curves.echoAutomation}){if(points->size()>65536)return {};for(const auto& p:*points)if(!std::isfinite(p.first)||!std::isfinite(p.second)||p.first<0)return {};std::stable_sort(points->begin(),points->end(),[](const auto& a,const auto& b){return a.first<b.first;});}built->lanes[(size_t)curves.lane].automation=std::move(curves);}
        for(auto& lane:built->lanes)
        {
            const auto order=[](const Event& e){const int type=e.status&0xf0;return type==0x80?0:type==0x90?2:1;};
            std::stable_sort(lane.events.begin(),lane.events.end(),[&](const auto& a,const auto& b){return a.sample!=b.sample?a.sample<b.sample:order(a)<order(b);});
            MidiVoiceEngine chase;chase.prepare(sr);chase.setSampleView(view(lane));juce::int64 position=0;
            lane.checkpoints.push_back({0,0,chase.snapshot()});
            for(size_t i=0;i<lane.events.size();++i){const auto& e=lane.events[i];chase.advanceWithoutAudio(e.sample-position);position=e.sample;chase.handle(e.status,e.a,e.b);if((i+1)%128==0)lane.checkpoints.push_back({position,i+1,chase.snapshot()});}
            if(!lane.events.empty())built->end=juce::jmax(built->end,lane.events.back().sample);
        }
        return built;
    }
    double lengthSeconds() const {auto p=schedules.getOnMessageThread();return p?p->end/sr:0;}
    bool didEventBudgetOverflow() const noexcept{return overflow.load();}
    void process(juce::AudioBuffer<float>& out,juce::int64 pos,int n) noexcept
    {
        if(n<=0)return;n=juce::jmin(n,out.getNumSamples());if(n>dsp[0].buffer.getNumSamples()){overflow.store(true);allNotesOff();return;}const auto* schedule=schedules.pin();
        if(!schedule){schedules.unpin();return;}
        const bool seek=pos!=expectedPos||schedule->generation!=activeGeneration;
        activeGeneration=schedule->generation;expectedPos=pos+n;int budget=4096;
        for(int index=0;index<numLanes;++index)
        {
            auto& synth=synths[(size_t)index];const auto& lane=schedule->lanes[(size_t)index];synth.setSampleView(view(lane));auto& cursor=indices[(size_t)index];auto& processing=dsp[(size_t)index];processing.buffer.clear();
            if(seek)
            {
                processing.eq.reset();processing.filter.reset();processing.fx.reset();
                auto cp=std::lower_bound(lane.checkpoints.begin(),lane.checkpoints.end(),pos,[](const auto& a,auto value){return a.sample<value;});
                if(cp!=lane.checkpoints.begin())--cp;synth.restore(cp->state);cursor=cp->next;auto last=cp->sample;
                int chased=0;while(cursor<lane.events.size()&&lane.events[cursor].sample<pos)
                {if(++chased>256){overflow.store(true);synth.allNotesOff();cursor=(size_t)std::distance(lane.events.begin(),std::lower_bound(lane.events.begin(),lane.events.end(),pos,[](const auto& e,auto p){return e.sample<p;}));break;}const auto& e=lane.events[cursor++];synth.advanceWithoutAudio(e.sample-last);last=e.sample;synth.handle(e.status,e.a,e.b);}
                synth.advanceWithoutAudio(pos-last);
            }
            int offset=0;const float gain=laneGain[(size_t)index].load();
            while(cursor<lane.events.size()&&lane.events[cursor].sample<pos+n)
            {
                if(--budget<0){overflow.store(true);for(auto& s:synths)s.allNotesOff();schedules.unpin();return;}
                const auto& e=lane.events[cursor++];const int at=(int)juce::jlimit<juce::int64>(0,n,e.sample-pos);
                if(at>offset)synth.render(processing.buffer,offset,at-offset);offset=at;synth.handle(e.status,e.a,e.b);
            }
            if(offset<n&&synth.isActive())synth.render(processing.buffer,offset,n-offset);
            if(!lane.events.empty())for(int frame=0;frame<n;++frame)
            {const double time=(pos+frame)/sr;const auto& a=lane.automation;const float sourceGain=juce::jlimit(0.f,3.f,value(a.gainAutomation,time,1));float l=processing.buffer.getSample(0,frame)*sourceGain,r=processing.buffer.getSample(1,frame)*sourceGain;
             const float low=value(a.lowAutomation,time,0),mid=value(a.midAutomation,time,0),high=value(a.highAutomation,time,0),filter=value(a.filterAutomation,time,0);
             if(std::abs(low)+std::abs(mid)+std::abs(high)>.001f)processing.eq.processSample(l,r,low,mid,high);if(std::abs(filter)>.001f)processing.filter.processSample(l,r,filter);
             processing.fx.processSample(l,r,value(a.reverbAutomation,time,0),value(a.echoAutomation,time,0));const float amplitude=gain;
             if(out.getNumChannels()==1)out.addSample(0,frame,(l+r)*.5f*amplitude);else if(out.getNumChannels()>1){out.addSample(0,frame,l*amplitude);out.addSample(1,frame,r*amplitude);}}
        }
        schedules.unpin();
    }
    void allNotesOff() noexcept{for(auto& synth:synths)synth.allNotesOff();expectedPos=-1;}
private:
    struct Event {juce::int64 sample=0;int status=0,a=0,b=0;};
    struct Checkpoint {juce::int64 sample=0;size_t next=0;MidiVoiceEngine::Snapshot state;};
    struct Lane {std::vector<Event> events;std::vector<Checkpoint> checkpoints;std::shared_ptr<const MidiSampleData> sample;int root=60;bool oneShot=false;LaneAutomation automation;};
    struct Schedule {std::array<Lane,numLanes> lanes;juce::int64 end=0;juce::uint64 generation=0;};
    static MidiVoiceEngine::SampleView view(const Lane& lane) noexcept{return {lane.sample?&lane.sample->audio:nullptr,lane.sample?lane.sample->sampleRate:44100,lane.root,lane.oneShot};}
    static float value(const std::vector<std::pair<double,float>>& points,double time,float fallback) noexcept{if(points.empty())return fallback;if(time<=points.front().first)return points.front().second;if(time>=points.back().first)return points.back().second;const auto b=std::upper_bound(points.begin(),points.end(),time,[](double t,const auto& p){return t<p.first;});const auto& a=*(b-1);return juce::jmap((float)((time-a.first)/juce::jmax(1.e-9,b->first-a.first)),a.second,b->second);}
    struct LaneDsp{juce::AudioBuffer<float> buffer;EQProcessor eq;FilterProcessor filter;DeckFX fx;};std::array<LaneDsp,numLanes> dsp;
    double sr=44100;std::array<MidiVoiceEngine,numLanes> synths;MidiVoiceEngine live;
    MidiRealtimePublication<Schedule> schedules;std::array<std::atomic<float>,numLanes> laneGain{};std::array<size_t,numLanes> indices{};
    juce::int64 expectedPos=-1;std::atomic<juce::uint64> generation{0};juce::uint64 activeGeneration=0;std::atomic<bool> overflow{false};
};
