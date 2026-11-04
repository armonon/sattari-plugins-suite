#pragma once
#include <JuceHeader.h>
#include <array>
#include <atomic>
#include <cmath>
#include <memory>
#include <vector>

namespace stemdeck
{
// Resident, immutable phrase playback. Control-thread ownership never crosses the
// callback: commands carry borrowed pointers, and replacement is forbidden while
// queued/playing. A read-side guard also pins the final block after cancellation.
// This intentionally uses rate playback (tempo changes also change pitch).
class MusicalSceneEngine
{
public:
    static constexpr int slots = 8, channels = 16;
    enum class State { empty, preparing, prepared, queued, playing, cancelled, failed };
    struct Clip
    {
        int channelSlot = 0;
        juce::int64 channelId = -1;
        juce::String clipId, mediaId, path;
        juce::AudioBuffer<float> audio;
        double sampleRate = 44100;
        bool loop = true;
        float gain = 1;
    };
    struct Prepared
    {
        int slot = 0;
        juce::String id, name;
        double bpm = 120;
        std::vector<Clip> clips;
        std::uint32_t mask = 0;
        size_t bytes = 0;
    };
    struct Launch { int slot = -1; juce::int64 atSample = 0, absoluteSample = 0; double beat = 0; };
    State getState (int slot) const noexcept { return valid(slot) ? states[(size_t)slot].load() : State::empty; }
    juce::int64 launchSample (int slot) const noexcept { return valid(slot) ? launchedAt[(size_t)slot].load() : -1; }
    double positionSeconds(int slot) const noexcept {return valid(slot)?positions[(size_t)slot].load():0;}
    bool canReplace (int slot) const noexcept
    {
        const auto s = getState(slot);
        return valid(slot) && s != State::queued && s != State::playing;
    }
    void setState (int slot, State state) noexcept { if(valid(slot)) states[(size_t)slot].store(state); }
    bool publish (int slot, std::shared_ptr<const Prepared> prepared)
    {
        if (!canReplace(slot)) return false;
        if(owned[(size_t)slot])retired.push_back(std::move(owned[(size_t)slot]));
        owned[(size_t)slot] = std::move(prepared);
        states[(size_t)slot].store(owned[(size_t)slot] ? State::prepared : State::empty);
        collectRetired();
        return true;
    }
    const Prepared* prepared (int slot) const noexcept
    { return valid(slot) ? owned[(size_t)slot].get() : nullptr; } // control thread only
    size_t residentBytesExcluding (int slot) const noexcept
    { size_t n=0; for(int i=0;i<slots;++i) if(i!=slot&&owned[(size_t)i])n+=owned[(size_t)i]->bytes;for(const auto& p:retired)n+=p->bytes;return n; }
    void collectRetired(){if(readers.load()==0)retired.clear();} // control thread only
    bool queue (int slot, int quantum)
    {
        if(!valid(slot)||!owned[(size_t)slot])return false;
        const auto old=getState(slot);
        if(old!=State::prepared&&old!=State::cancelled)return false;
        states[(size_t)slot].store(State::queued);
        if(!push({Command::launch,owned[(size_t)slot].get(),slot,juce::jlimit(1,32,quantum)}))
        {states[(size_t)slot].store(old);return false;}
        return true;
    }
    bool cancel (int slot) noexcept { return valid(slot)&&push({Command::cancel,nullptr,slot,1}); }
    bool stop() noexcept { return push({Command::stop,nullptr,-1,1}); }
    void setRunning(bool on) noexcept { running.store(on); }
    bool isRunning() const noexcept { return running.load(); }
    bool hasActivity() const noexcept
    {for(const auto& s:states){auto v=s.load();if(v==State::queued||v==State::playing)return true;}return false;}
    // Control thread, with the processor callback suspended during state restore.
    void reset()
    {
        active=pending=before=after=nullptr;claimedMask=beforeMask=afterMask=0;position=0;
        read.store(write.load());launchRead.store(launchWrite.load());running.store(false);
        for(int i=0;i<slots;++i){owned[(size_t)i].reset();states[(size_t)i].store(State::empty);launchedAt[(size_t)i].store(-1);positions[(size_t)i].store(0);}
        retired.clear();
    }

    // One begin/end pair surrounds every processor callback, including channels.
    void beginBlock(int n,double sampleRate,double bpm,double beat,juce::int64 absolute,
                    juce::int64 captureSample,bool capturing) noexcept
    {
        readers.fetch_add(1);
        blockN=n; rate=sampleRate; blockBpm=bpm; split=n;
        Command c;
        for(size_t commandsHandled=0;commandsHandled<commands.size()&&pop(c);++commandsHandled)
        {
            if(c.kind==Command::stop)
            {
                if(active)states[(size_t)active->slot].store(State::cancelled);
                if(pending)states[(size_t)pending->slot].store(State::cancelled);
                active=pending=nullptr; claimedMask=0; position=0;
            }
            else if(c.kind==Command::cancel)
            {
                if(pending&&pending->slot==c.slot){states[(size_t)c.slot].store(State::cancelled);pending=nullptr;}
                if(active&&active->slot==c.slot){states[(size_t)c.slot].store(State::cancelled);active=nullptr;claimedMask=0;position=0;}
                if(valid(c.slot))states[(size_t)c.slot].store(State::cancelled);
            }
            else
            {
                if(pending)states[(size_t)pending->slot].store(State::cancelled);
                pending=c.scene;
                targetBeat=std::ceil((beat-1.0e-9)/(double)c.quantum)*(double)c.quantum;
            }
        }
        before=active; beforePosition=position;
        beforeMask=claimedMask; afterMask=claimedMask;
        blockRunning=running.load();
        if(pending&&blockRunning&&rate>0&&bpm>0)
        {
            const double until=(targetBeat-beat)*60.0*rate/bpm;
            const auto offset=(juce::int64)std::llround(juce::jmax(0.0,until));
            if(offset<n)
            {
                split=(int)offset;
                if(active)states[(size_t)active->slot].store(State::prepared);
                active=pending;pending=nullptr;position=0;
                // A scene switch stops omitted clips; it does not unexpectedly
                // resurrect the underlying live deck. Stop explicitly releases
                // all claimed channels back to their original sources.
                claimedMask|=active->mask;afterMask=claimedMask;
                states[(size_t)active->slot].store(State::playing);
                launchedAt[(size_t)active->slot].store(absolute+offset);
                if(capturing)pushLaunch({active->slot,captureSample+offset,absolute+offset,targetBeat});
            }
        }
        after=active; afterPosition=position;
    }
    bool ownsChannel(int slot) const noexcept
    {return slot>=0&&slot<channels&&((beforeMask|afterMask)&(1u<<(unsigned)slot))!=0;}
    // Replace only claimed phrase sources. Untouched channels retain live sound.
    // Channel identity prevents a deleted/reused slot receiving an old phrase.
    bool renderChannel(int slot,juce::int64 channelId,juce::AudioBuffer<float>& output) noexcept
    {
        if(!ownsChannel(slot))return false;
        renderRange(before,beforeMask,beforePosition,slot,channelId,output,0,split);
        renderRange(after,afterMask,afterPosition,slot,channelId,output,split,blockN-split);
        return true;
    }
    void endBlock() noexcept
    {
        if(active&&blockRunning)position+=(double)(blockN-(split<blockN?split:0))/rate*blockBpm/active->bpm;
        if(active)
        {
            positions[(size_t)active->slot].store(position);
            bool done=!active->clips.empty();
            for(const auto& clip:active->clips)
                if(clip.loop||position<(double)clip.audio.getNumSamples()/clip.sampleRate)done=false;
            if(done){states[(size_t)active->slot].store(State::prepared);active=nullptr;claimedMask=0;position=0;}
        }
        before=after=nullptr;
        readers.fetch_sub(1);
    }
    bool popLaunch(Launch& value) noexcept
    {
        const auto r=launchRead.load();if(r==launchWrite.load())return false;
        value=launches[r%launches.size()];launchRead.store(r+1);return true;
    }
    int droppedLaunches() const noexcept{return dropped.load();}
private:
    struct Command { enum Kind{launch,cancel,stop}kind=stop;const Prepared* scene=nullptr;int slot=-1,quantum=4;};
    static bool valid(int i) noexcept{return i>=0&&i<slots;}
    bool push(Command value) noexcept
    {auto w=write.load();if(w-read.load()>=commands.size())return false;commands[w%commands.size()]=value;write.store(w+1);return true;}
    bool pop(Command& value) noexcept
    {auto r=read.load();if(r==write.load())return false;value=commands[r%commands.size()];read.store(r+1);return true;}
    void pushLaunch(Launch value) noexcept
    {auto w=launchWrite.load();if(w-launchRead.load()>=launches.size()){dropped.fetch_add(1);return;}launches[w%launches.size()]=value;launchWrite.store(w+1);}
    void renderRange(const Prepared* scene,std::uint32_t mask,double seconds,int slot,juce::int64 channelId,
                     juce::AudioBuffer<float>& out,int start,int count) noexcept
    {
        if(count<=0||(mask&(1u<<(unsigned)slot))==0)return;
        for(int c=0;c<out.getNumChannels();++c)out.clear(c,start,count);
        if(!scene||!blockRunning)return;
        const Clip* clip=nullptr;
        for(const auto& candidate:scene->clips)if(candidate.channelSlot==slot&&candidate.channelId==channelId){clip=&candidate;break;}
        if(!clip||clip->audio.getNumSamples()<2)return;
        double pos=seconds*clip->sampleRate;
        const auto length=clip->audio.getNumSamples();
        const double step=clip->sampleRate/rate*blockBpm/scene->bpm;
        for(int s=0;s<count;++s,pos+=step)
        {
            if(pos>=length){if(!clip->loop)break;pos=std::fmod(pos,(double)length);}
            const int a=(int)pos,b=(a+1<length?a+1:clip->loop?0:a);
            const float frac=(float)(pos-a);
            for(int c=0;c<out.getNumChannels();++c)
            {
                const auto* src=clip->audio.getReadPointer(juce::jmin(c,clip->audio.getNumChannels()-1));
                out.setSample(c,start+s,(src[a]+frac*(src[b]-src[a]))*clip->gain);
            }
        }
    }
    std::array<std::shared_ptr<const Prepared>,slots> owned;
    std::vector<std::shared_ptr<const Prepared>> retired; // released only by control thread
    std::array<std::atomic<State>,slots> states{};
    std::array<std::atomic<juce::int64>,slots> launchedAt{};
    std::array<std::atomic<double>,slots> positions{};
    std::array<Command,64> commands{};
    std::atomic<size_t> read{0},write{0};
    std::array<Launch,256> launches{};
    std::atomic<size_t> launchRead{0},launchWrite{0};
    std::atomic<int> readers{0},dropped{0};
    std::atomic<bool> running{true};
    const Prepared *active=nullptr,*pending=nullptr,*before=nullptr,*after=nullptr;
    std::uint32_t claimedMask=0,beforeMask=0,afterMask=0;
    double position=0,beforePosition=0,afterPosition=0,targetBeat=0,rate=44100,blockBpm=120;
    int blockN=0,split=0;bool blockRunning=true;
};
}
