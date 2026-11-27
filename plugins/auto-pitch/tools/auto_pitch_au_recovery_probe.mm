// Direct-path AU regression harness. Does not install or discover user plugins.
// clang++ -O2 -std=c++17 -fobjc-arc -arch arm64 -arch x86_64 this.mm \
//   -framework Cocoa -framework AudioToolbox -o au-recovery-probe
// Usage: au-recovery-probe /absolute/plugin.component [quick|full|inspect]
// Synthetic fixtures are deterministic. This is wrapper/functional evidence,
// not an assertion of perceptual quality or full DAW project compatibility.
#import <Cocoa/Cocoa.h>
#include <AudioToolbox/AudioToolbox.h>
#include <dlfcn.h>
#include <mach-o/dyld.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <map>
#include <fstream>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <pthread/qos.h>
#include <time.h>
#include <vector>

namespace {
constexpr int capacity = 2048;
constexpr double pi = 3.14159265358979323846;
AudioComponent component = nullptr;
int checks = 0, failures = 0;
void require (OSStatus status, const char* op) {
    if (status != noErr) throw std::runtime_error (std::string(op)+": "+std::to_string(status));
}
void verdict (bool pass, const std::string& name, const std::string& detail = {}) {
    ++checks; if (!pass) ++failures;
    std::printf("%s %s %s\n", pass ? "PASS" : "FAIL", name.c_str(), detail.c_str());
    std::fflush(stdout);
}
double wallEpochSeconds(){return std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch()).count();}
double threadCpuMs() {timespec ts{};if(clock_gettime(CLOCK_THREAD_CPUTIME_ID,&ts)!=0)throw std::runtime_error("thread CPU clock unavailable");return double(ts.tv_sec)*1000+ts.tv_nsec*.000001;}
void configureHostQos() {
    qos_class_t before=QOS_CLASS_UNSPECIFIED,after=QOS_CLASS_UNSPECIFIED;int beforeRelative=0,afterRelative=0;
    if(pthread_get_qos_class_np(pthread_self(),&before,&beforeRelative)!=0)throw std::runtime_error("read initial host QoS");
    const char* env=std::getenv("AUTOPITCH_HOST_QOS");const std::string requested=env?env:"default";
    if(requested=="user-interactive"){const int status=pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE,0);if(status!=0)throw std::runtime_error("set host QoS: "+std::to_string(status));}
    else if(requested!="default")throw std::runtime_error("AUTOPITCH_HOST_QOS must be default or user-interactive");
    if(pthread_get_qos_class_np(pthread_self(),&after,&afterRelative)!=0)throw std::runtime_error("read resulting host QoS");
    std::printf("HOST_THREAD qos_request=%s requested_qos_before=%u relative_before=%d requested_qos_after=%u relative_after=%d main_thread=%d cpu_clock=CLOCK_THREAD_CPUTIME_ID no_audio_device=1\n",requested.c_str(),unsigned(before),beforeRelative,unsigned(after),afterRelative,pthread_main_np());
}
struct Audio { std::vector<float> l, r; };
struct Context { const Audio* input; double rate; long position=0; bool playing=true,loop=false;
    std::vector<float> channels = std::vector<float>(2*capacity); };
OSStatus inputCallback(void* user, AudioUnitRenderActionFlags*, const AudioTimeStamp*,
                       UInt32 bus, UInt32 frames, AudioBufferList* data) {
    auto& c=*static_cast<Context*>(user);
    if (frames>capacity || data->mNumberBuffers>2) return kAudioUnitErr_TooManyFramesToProcess;
    for (UInt32 ch=0;ch<data->mNumberBuffers;++ch) {
        const auto& src=ch==0 ? c.input->l:c.input->r;
        float* dst=c.channels.data()+ch*capacity;
        for(UInt32 i=0;i<frames;++i) {
            const long n=c.loop ? (c.position+i)%long(src.size()) : c.position+i;
            dst[i]=bus==0 && n>=0 && n<long(src.size()) ? src[size_t(n)] : 0;
        }
        data->mBuffers[ch]={1,UInt32(frames*sizeof(float)),dst};
    }
    return noErr;
}
OSStatus tempo(void* user,Float64* beat,Float64* bpm) {
    auto& c=*static_cast<Context*>(user);
    if(beat)*beat=c.playing?c.position/(c.rate/2):0;if(bpm)*bpm=120;return noErr;
}
OSStatus transport(void* user,Boolean* playing,Boolean* changed,Float64* sample,
                   Boolean* cycling,Float64* start,Float64* end) {
    auto& c=*static_cast<Context*>(user);
    if(playing)*playing=c.playing;if(changed)*changed=false;if(sample)*sample=c.playing?c.position:0;
    if(cycling)*cycling=false;if(start)*start=0;if(end)*end=0;return noErr;
}
struct Unit {
    AudioUnit unit=nullptr; std::map<std::string,AudioUnitParameterID> params;
    Unit() {
        require(AudioComponentInstanceNew(component,&unit),"instantiate requested AU");
        UInt32 bytes=0;
        require(AudioUnitGetPropertyInfo(unit,kAudioUnitProperty_ParameterList,kAudioUnitScope_Global,0,&bytes,nullptr),"parameter count");
        std::vector<AudioUnitParameterID> ids(bytes/sizeof(AudioUnitParameterID));
        require(AudioUnitGetProperty(unit,kAudioUnitProperty_ParameterList,kAudioUnitScope_Global,0,ids.data(),&bytes),"parameter list");
        for(auto id:ids) {
            AudioUnitParameterInfo p={};bytes=sizeof(p);
            require(AudioUnitGetProperty(unit,kAudioUnitProperty_ParameterInfo,kAudioUnitScope_Global,id,&p,&bytes),"parameter info");
            char name[512]={};
            if((p.flags&kAudioUnitParameterFlag_HasCFNameString)&&p.cfNameString)
                CFStringGetCString(p.cfNameString,name,sizeof(name),kCFStringEncodingUTF8);
            else std::strncpy(name,p.name,sizeof(name)-1);
            params.emplace(name,id);
            if((p.flags&kAudioUnitParameterFlag_CFNameRelease)&&p.cfNameString)CFRelease(p.cfNameString);
        }
    }
    ~Unit(){if(unit){AudioUnitUninitialize(unit);AudioComponentInstanceDispose(unit);}}
    AudioUnitParameterID id(const std::string& name)const {
        auto p=params.find(name);if(p!=params.end())return p->second;
        // Display labels may change; only accept an unambiguous prefix.
        std::vector<AudioUnitParameterID> matches;
        for(const auto& v:params)if(v.first.rfind(name,0)==0)matches.push_back(v.second);
        if(matches.size()!=1)throw std::runtime_error("missing/ambiguous parameter: "+name);
        return matches.front();
    }
    void set(const std::string& name,float value,UInt32 offset=0) {
        require(AudioUnitSetParameter(unit,id(name),kAudioUnitScope_Global,0,value,offset),name.c_str());
    }
    // AU continuous parameters are normalised, while discrete choices use indices.
    // Convert physical numeric values through the plugin's own public text parser.
    void setPlain(const std::string& name,float value) {
        NSString* str=[NSString stringWithFormat:@"%.9g",double(value)];
        AudioUnitParameterValueFromString conversion={id(name),(__bridge CFStringRef)str,0};UInt32 bytes=sizeof(conversion);
        require(AudioUnitGetProperty(unit,kAudioUnitProperty_ParameterValueFromString,kAudioUnitScope_Global,0,&conversion,&bytes),"physical parameter conversion");
        set(name,conversion.outValue);
    }
    float get(const std::string& name)const {
        float v=0;require(AudioUnitGetParameter(unit,id(name),kAudioUnitScope_Global,0,&v),name.c_str());return v;
    }
    void configure(Context& context,bool offline) {
        UInt32 maxFrames=capacity;
        require(AudioUnitSetProperty(unit,kAudioUnitProperty_MaximumFramesPerSlice,kAudioUnitScope_Global,0,&maxFrames,sizeof(maxFrames)),"maximum frames");
        AudioStreamBasicDescription f={context.rate,kAudioFormatLinearPCM,kAudioFormatFlagsNativeFloatPacked|kAudioFormatFlagIsNonInterleaved,4,1,4,2,32,0};
        require(AudioUnitSetProperty(unit,kAudioUnitProperty_StreamFormat,kAudioUnitScope_Input,0,&f,sizeof(f)),"input format");
        require(AudioUnitSetProperty(unit,kAudioUnitProperty_StreamFormat,kAudioUnitScope_Output,0,&f,sizeof(f)),"output format");
        AURenderCallbackStruct cb={inputCallback,&context};
        require(AudioUnitSetProperty(unit,kAudioUnitProperty_SetRenderCallback,kAudioUnitScope_Input,0,&cb,sizeof(cb)),"input callback");
        HostCallbackInfo h={};h.hostUserData=&context;h.beatAndTempoProc=tempo;h.transportStateProc=transport;
        require(AudioUnitSetProperty(unit,kAudioUnitProperty_HostCallbacks,kAudioUnitScope_Global,0,&h,sizeof(h)),"host callbacks");
        UInt32 off=offline;
        require(AudioUnitSetProperty(unit,kAudioUnitProperty_OfflineRender,kAudioUnitScope_Global,0,&off,sizeof(off)),"offline flag");
        require(AudioUnitInitialize(unit),"initialise");
        CFRunLoopRunInMode(kCFRunLoopDefaultMode,0.005,false);
    }
    std::vector<unsigned char> state()const {
        CFPropertyListRef s=nullptr;UInt32 bytes=sizeof(s);
        require(AudioUnitGetProperty(unit,kAudioUnitProperty_ClassInfo,kAudioUnitScope_Global,0,&s,&bytes),"capture state");
        CFErrorRef error=nullptr;CFDataRef data=CFPropertyListCreateData(nullptr,s,kCFPropertyListBinaryFormat_v1_0,0,&error);
        CFRelease(s);if(!data)throw std::runtime_error("serialize binary plist");
        std::vector<unsigned char> result(CFDataGetBytePtr(data),CFDataGetBytePtr(data)+CFDataGetLength(data));CFRelease(data);
        if(error)CFRelease(error);return result;
    }
    void restore(const std::vector<unsigned char>& bytes) {
        CFDataRef data=CFDataCreate(nullptr,bytes.data(),bytes.size());CFErrorRef error=nullptr;
        CFPropertyListRef s=CFPropertyListCreateWithData(nullptr,data,kCFPropertyListImmutable,nullptr,&error);CFRelease(data);
        if(!s)throw std::runtime_error("parse restored binary plist");
        auto status=AudioUnitSetProperty(unit,kAudioUnitProperty_ClassInfo,kAudioUnitScope_Global,0,&s,sizeof(s));CFRelease(s);if(error)CFRelease(error);require(status,"restore state");
    }
};
struct Config {int profile=0;int block=512;bool offline=false,stopped=false,automation=false,bypass=false,heldMidi=false,scheduledMidi=false,midiTargetOnly=false,independentStereo=false,neural=false;double rate=48000;};
void setup(Unit& u,const Config& c) {
    u.set("Live Mode",c.profile>0);u.set("Extreme Live",c.profile==1);u.set("Live Profile",c.profile==3?1:0);
    u.set("Key Root",0);u.set("Scale Mode",2);u.set("AutoKey Follow",0);u.set("Follow Song Key",0);
    u.set("Amount",1);u.set("Speed",1);u.set("Do No Harm",0);u.set("Preserve Vibrato",0);u.set("Humanize",0);
    u.set("Target Notes from MIDI",c.heldMidi||c.scheduledMidi||c.midiTargetOnly);u.set("Formant Preserve",0);
    u.set("Neural Pitch",c.neural);
}
Audio fixture(double rate,double seconds,bool tone=false,bool independent=false) {
    Audio a;a.l.resize(size_t(rate*seconds));a.r.resize(a.l.size());double phase=0,phaseR=0;
    for(size_t i=0;i<a.l.size();++i) {
        const double t=i/rate;
        double hz=tone?440:440*std::pow(2.,((int(t/.43)%5)-2)*.37/12.);
        phase+=2*pi*hz/rate;phaseR+=2*pi*(hz*.7937005259)/rate;
        const float gain=tone?.18f:float(.15*(.7+.3*std::sin(2*pi*2.1*t)));
        a.l[i]=gain*float(std::sin(phase)+(tone?0:.3*std::sin(2*phase)+.12*std::sin(3*phase)));
        a.r[i]=independent?.6f*gain*float(std::sin(phaseR)):a.l[i];
    }return a;
}
struct Result {Audio audio;double maxLR=0,maxSample=0,maxCallbackMs=0,p99CallbackMs=0;int latency=0;bool neuralEnabled=false;OSStatus midiStatus=0;std::vector<unsigned char> state;};
Result render(const Audio& source,const Config& c,const std::vector<unsigned char>* state=nullptr) {
    Unit u;setup(u,c);if(state){u.setPlain("Output Gain",-12);u.set("Amount",0);u.set("Speed",0);u.restore(*state);}
    Context ctx{&source,c.rate};u.configure(ctx,c.offline);
    Result r;r.state=u.state();r.neuralEnabled=u.get("Neural Pitch")>.5f;r.audio.l.reserve(source.l.size());r.audio.r.reserve(source.r.size());
    Float64 latency=0;UInt32 size=sizeof(latency);require(AudioUnitGetProperty(u.unit,kAudioUnitProperty_Latency,kAudioUnitScope_Global,0,&latency,&size),"latency");r.latency=int(std::llround(latency*c.rate));
    std::vector<double> durations;std::vector<float> left(capacity),right(capacity);
    struct Buffers {UInt32 count;AudioBuffer b[2];} buffers{2,{{1,0,left.data()},{1,0,right.data()}}};
    auto process=[&](int n,bool collect){
        buffers.b[0].mDataByteSize=buffers.b[1].mDataByteSize=UInt32(n*sizeof(float));
        AudioTimeStamp stamp={};stamp.mFlags=kAudioTimeStampSampleTimeValid;stamp.mSampleTime=ctx.position;AudioUnitRenderActionFlags flags=0;
        auto start=std::chrono::steady_clock::now();
        require(AudioUnitRender(u.unit,&flags,&stamp,0,n,reinterpret_cast<AudioBufferList*>(&buffers)),"render");
        durations.push_back(std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-start).count());
        for(int i=0;i<n;++i) {
            if(!std::isfinite(left[i])||!std::isfinite(right[i]))throw std::runtime_error("nonfinite output");
            if(collect){r.audio.l.push_back(left[i]);r.audio.r.push_back(right[i]);r.maxLR=std::max(r.maxLR,std::abs(double(left[i]-right[i])));r.maxSample=std::max({r.maxSample,std::abs(double(left[i])),std::abs(double(right[i]))});}
        }
    };
    if(c.stopped){ctx.playing=false;for(long p=0;p<48017;){int n=int(std::min(127L,48017-p));ctx.position=p;process(n,false);p+=n;}ctx.playing=true;}
    if(c.heldMidi)r.midiStatus=MusicDeviceMIDIEvent(u.unit,0x90,72,100,0);
    // Event boundaries are identical sample positions regardless of partition.
    const std::vector<long> events{long(c.rate),long(2*c.rate),long(3*c.rate)};
    for(long p=0;p<long(source.l.size());) {
        ctx.position=p;
        for(size_t e=0;e<events.size();++e)if(p==events[e]) {
            if(c.automation)u.setPlain("Output Gain",e==0?-6.f:e==1?3.f:0.f);
            if(c.bypass){UInt32 bypass=e==1?0:1;require(AudioUnitSetProperty(u.unit,kAudioUnitProperty_BypassEffect,kAudioUnitScope_Global,0,&bypass,sizeof(bypass)),"bypass property");}
        }
        int n=std::min(c.block,int(source.l.size()-p));
        for(long e:events)if(e>p&&e<p+n)n=int(e-p);
        if(c.scheduledMidi) {
            struct Midi{long at;UInt32 status,note,velocity;};
            for(const Midi e: {Midi{997,0x90,72,100},Midi{16501,0x90,76,100},Midi{48533,0x80,76,0},Midi{72001,0x80,72,0}})
                if(e.at>=p&&e.at<p+n) {const auto status=MusicDeviceMIDIEvent(u.unit,e.status,e.note,e.velocity,UInt32(e.at-p));if(status!=noErr)r.midiStatus=status;}
        }
        process(n,true);p+=n;
    }
    if(!durations.empty()){std::sort(durations.begin(),durations.end());r.maxCallbackMs=durations.back();r.p99CallbackMs=durations[size_t(.99*(durations.size()-1))];}
    return r;
}
Audio readAudio(const char* path,double rate,double maximumSeconds=20) {
    NSURL* url=[NSURL fileURLWithPath:[NSString stringWithUTF8String:path]];
    ExtAudioFileRef file=nullptr;require(ExtAudioFileOpenURL((__bridge CFURLRef)url,&file),"open local audio");
    AudioStreamBasicDescription original={};UInt32 bytes=sizeof(original);
    require(ExtAudioFileGetProperty(file,kExtAudioFileProperty_FileDataFormat,&bytes,&original),"audio file format");
    const UInt32 channels=std::min(UInt32(2),original.mChannelsPerFrame);
    AudioStreamBasicDescription f={rate,kAudioFormatLinearPCM,kAudioFormatFlagsNativeFloatPacked|kAudioFormatFlagIsNonInterleaved,4,1,4,channels,32,0};
    require(ExtAudioFileSetProperty(file,kExtAudioFileProperty_ClientDataFormat,sizeof(f),&f),"decoded audio format");
    Audio a;std::vector<float> l(capacity),r(capacity);
    struct Buffers{UInt32 count;AudioBuffer b[2];} buffers{channels,{{1,UInt32(capacity*sizeof(float)),l.data()},{1,UInt32(capacity*sizeof(float)),r.data()}}};
    while(a.l.size()<size_t(maximumSeconds*rate)) {
        UInt32 n=std::min(UInt32(capacity),UInt32(maximumSeconds*rate-a.l.size()));
        buffers.b[0].mDataByteSize=buffers.b[1].mDataByteSize=n*sizeof(float);
        require(ExtAudioFileRead(file,&n,reinterpret_cast<AudioBufferList*>(&buffers)),"decode local audio");
        if(n==0)break;a.l.insert(a.l.end(),l.begin(),l.begin()+n);
        const auto& right=channels==1?l:r;a.r.insert(a.r.end(),right.begin(),right.begin()+n);
    }
    ExtAudioFileDispose(file);if(a.l.empty())throw std::runtime_error("empty local audio");return a;
}
void writeAudio(const std::string& path,const Audio& a,double rate) {
    NSURL* url=[NSURL fileURLWithPath:[NSString stringWithUTF8String:path.c_str()]];
    AudioStreamBasicDescription f={rate,kAudioFormatLinearPCM,kAudioFormatFlagsNativeFloatPacked,8,1,8,2,32,0};
    ExtAudioFileRef file=nullptr;require(ExtAudioFileCreateWithURL((__bridge CFURLRef)url,kAudioFileWAVEType,&f,nullptr,kAudioFileFlags_EraseFile,&file),"create local render");
    std::vector<float> interleaved(a.l.size()*2);for(size_t i=0;i<a.l.size();++i){interleaved[2*i]=a.l[i];interleaved[2*i+1]=a.r[i];}
    AudioBufferList buffers={1,{{2,UInt32(interleaved.size()*sizeof(float)),interleaved.data()}}};
    require(ExtAudioFileWrite(file,UInt32(a.l.size()),&buffers),"write local render");ExtAudioFileDispose(file);
}
double frequency(const std::vector<float>& x,double rate);
void soak(double seconds,bool paced) {
    if(!std::isfinite(seconds)||seconds<1||seconds>86400)throw std::runtime_error("soak seconds must be 1..86400");
    constexpr double rate=48000;constexpr int block=512;const Audio source=fixture(rate,4,true);
    struct Voice {std::unique_ptr<Unit> unit;std::unique_ptr<Context> ctx;std::vector<double> durations,cpuDurations;double energy=0,maxLR=0,maxAbs=0;long frames=0,zeroBlocks=0,lateBlocks=0,lateCpuBlocks=0;double maxWallMinusCpu=0;Audio head,tail;};
    std::vector<Voice> voices(4);
    for(int p=0;p<4;++p){auto& v=voices[p];v.unit=std::make_unique<Unit>();Config cfg;cfg.profile=p;cfg.heldMidi=true;setup(*v.unit,cfg);v.ctx=std::make_unique<Context>(Context{&source,rate});v.ctx->loop=true;v.unit->configure(*v.ctx,false);require(MusicDeviceMIDIEvent(v.unit->unit,0x90,72,100,0),"soak initial MIDI");v.durations.reserve(size_t(seconds*rate/block)+1);}
    std::vector<float> left(block),right(block);
    struct Buffers{UInt32 count;AudioBuffer b[2];} buffers{2,{{1,block*sizeof(float),left.data()},{1,block*sizeof(float),right.data()}}};
    std::vector<double> batchDurations,batchCpuDurations;batchDurations.reserve(size_t(seconds*rate/block)+1);long lateBatches=0,lateCpuBatches=0;
    const auto began=std::chrono::steady_clock::now();long nextAutomation=0,nextHeartbeat=0;const long total=long(seconds*rate);
    std::printf("HOST_RUN_START kind=four-profile unix_seconds=%.6f audio_seconds=%.3f paced=%d instances=4 rate=%.0f block=%d\n",wallEpochSeconds(),seconds,paced,rate,block);
    for(long pos=0;pos<total;pos+=block) {
        const int n=int(std::min(long(block),total-pos));double batchMs=0,batchCpuMs=0;
        if(pos>=nextAutomation){for(auto& v:voices)v.unit->setPlain("Output Gain",((pos/long(rate*11))%3-1)*3.f);nextAutomation+=long(rate*11);}
        for(int p=0;p<4;++p) {
            auto& v=voices[p];v.ctx->position=pos;buffers.b[0].mDataByteSize=buffers.b[1].mDataByteSize=n*sizeof(float);
            AudioTimeStamp stamp={};stamp.mFlags=kAudioTimeStampSampleTimeValid;stamp.mSampleTime=pos;AudioUnitRenderActionFlags flags=0;
            const double cpuStart=threadCpuMs();const auto t=std::chrono::steady_clock::now();require(AudioUnitRender(v.unit->unit,&flags,&stamp,0,n,reinterpret_cast<AudioBufferList*>(&buffers)),"soak render");
            const double ms=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-t).count();batchMs+=ms;v.durations.push_back(ms);if(ms>1000*n/rate)++v.lateBlocks;const double cpuMs=threadCpuMs()-cpuStart;v.cpuDurations.push_back(cpuMs);batchCpuMs+=cpuMs;if(cpuMs>1000*n/rate)++v.lateCpuBlocks;v.maxWallMinusCpu=std::max(v.maxWallMinusCpu,ms-cpuMs);
            double blockEnergy=0;for(int i=0;i<n;++i){if(!std::isfinite(left[i])||!std::isfinite(right[i]))throw std::runtime_error("nonfinite soak sample");blockEnergy+=double(left[i])*left[i];v.maxLR=std::max(v.maxLR,std::abs(double(left[i]-right[i])));v.maxAbs=std::max({v.maxAbs,std::abs(double(left[i])),std::abs(double(right[i]))});}
            if(pos>long(rate)&&blockEnergy<1e-12)++v.zeroBlocks;v.energy+=blockEnergy;v.frames+=n;
            if(pos>=long(rate*2)&&pos<long(rate*3))v.head.l.insert(v.head.l.end(),left.begin(),left.begin()+n);
            if(pos>=total-long(rate))v.tail.l.insert(v.tail.l.end(),left.begin(),left.begin()+n);
        }
        batchDurations.push_back(batchMs);batchCpuDurations.push_back(batchCpuMs);if(batchMs>1000*n/rate)++lateBatches;if(batchCpuMs>1000*n/rate)++lateCpuBatches;
        if(pos>=nextHeartbeat){std::printf("HEARTBEAT audio_seconds=%.3f elapsed_seconds=%.3f paced=%d profiles=4 late_batches=%ld\n",pos/rate,std::chrono::duration<double>(std::chrono::steady_clock::now()-began).count(),paced,lateBatches);std::fflush(stdout);nextHeartbeat+=long(rate*60);}
        if(paced)std::this_thread::sleep_until(began+std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::duration<double>((pos+n)/rate)));
    }
    const double elapsed=std::chrono::duration<double>(std::chrono::steady_clock::now()-began).count();
    std::printf("HOST_RUN_END kind=four-profile unix_seconds=%.6f elapsed_seconds=%.6f audio_seconds=%.3f\n",wallEpochSeconds(),elapsed,seconds);
    for(int p=0;p<4;++p){auto& v=voices[p];std::sort(v.durations.begin(),v.durations.end());std::sort(v.cpuDurations.begin(),v.cpuDurations.end());
        const auto quantile=[&](double q){return v.durations[size_t(q*(v.durations.size()-1))];};
        const double initialHz=frequency(v.head.l,rate),finalHz=frequency(v.tail.l,rate);const double drift=initialHz>0&&finalHz>0?1200*std::log2(finalHz/initialHz):INFINITY;
        std::printf("SOAK profile=%d seconds=%.3f elapsed=%.3f paced=%d frames=%ld rms=%.9g peak=%.9g maxLR=%.9g zero_blocks=%ld late_callbacks=%ld p99_ms=%.6f p999_ms=%.6f max_ms=%.6f initial_hz=%.9f final_hz=%.9f drift_cents=%.6f\n",p,seconds,elapsed,paced,v.frames,std::sqrt(v.energy/v.frames),v.maxAbs,v.maxLR,v.zeroBlocks,v.lateBlocks,quantile(.99),quantile(.999),v.durations.back(),initialHz,finalHz,drift);
        std::printf("SOAK_CPU profile=%d late_cpu_callbacks=%ld cpu_p99_ms=%.6f cpu_p999_ms=%.6f cpu_max_ms=%.6f max_wall_minus_cpu_ms=%.6f\n",p,v.lateCpuBlocks,v.cpuDurations[size_t(.99*(v.cpuDurations.size()-1))],v.cpuDurations[size_t(.999*(v.cpuDurations.size()-1))],v.cpuDurations.back(),v.maxWallMinusCpu);
        verdict(v.frames==total&&v.maxLR==0&&v.zeroBlocks==0&&v.maxAbs<2&&std::abs(drift)<1,"soak-health profile="+std::to_string(p));
    }
    std::sort(batchDurations.begin(),batchDurations.end());std::printf("SOAK_BATCH profiles=4 deadline_ms=%.6f late_batches=%ld sum_render_p99_ms=%.6f sum_render_p999_ms=%.6f sum_render_max_ms=%.6f\n",1000*block/rate,lateBatches,batchDurations[size_t(.99*(batchDurations.size()-1))],batchDurations[size_t(.999*(batchDurations.size()-1))],batchDurations.back());
    std::sort(batchCpuDurations.begin(),batchCpuDurations.end());std::printf("SOAK_BATCH_CPU profiles=4 late_cpu_batches=%ld cpu_sum_p99_ms=%.6f cpu_sum_p999_ms=%.6f cpu_sum_max_ms=%.6f\n",lateCpuBatches,batchCpuDurations[size_t(.99*(batchCpuDurations.size()-1))],batchCpuDurations[size_t(.999*(batchCpuDurations.size()-1))],batchCpuDurations.back());
    verdict(!paced||elapsed>=seconds,"soak-duration");
}

void transposeSoak(double seconds,bool paced,double rate=48000,bool fixedRatio=false) {
    if(!std::isfinite(seconds)||seconds<6||seconds>86400)throw std::runtime_error("transpose soak seconds must be 6..86400");
    if(rate!=44100&&rate!=48000&&rate!=96000)throw std::runtime_error("transpose soak rate must be 44100,48000,96000");
    constexpr int block=512;const int envFrames=int(std::llround(.010*rate)),lagStep=int(std::llround(.001*rate));const long segmentFrames=long(12*rate);
    // Continuous carrier avoids confusing expected silence with FIFO starvation.
    // A 35ms Gaussian AM marker every400ms supplies a sharp, known envelope.
    const auto amplitude=[](double t){const double phase=t-.4*std::floor(t/.4);const double z=(phase-.2)/.035;return .08+.15*std::exp(-.5*z*z)+.02*std::sin(2*pi*.7*t);};
    Audio source;source.l.resize(size_t(10*rate));source.r.resize(source.l.size());
    for(size_t i=0;i<source.l.size();++i)source.l[i]=source.r[i]=float(amplitude(i/rate)*std::sin(2*pi*440*i/rate));
    Unit unit;Config cfg;cfg.rate=rate;setup(unit,cfg);unit.set("Transpose to Key",1);unit.setPlain("Transpose",-12);unit.setPlain("Output Gain",0);
    Context ctx{&source,rate};ctx.loop=true;unit.configure(ctx,false);
    auto latency=[&](){Float64 value=0;UInt32 bytes=sizeof(value);require(AudioUnitGetProperty(unit.unit,kAudioUnitProperty_Latency,kAudioUnitScope_Global,0,&value,&bytes),"transpose soak latency");return int(std::llround(value*rate));};
    const int declared=latency();
    std::vector<float> left(block),right(block),segment;segment.reserve(segmentFrames);
    struct Buffers{UInt32 count;AudioBuffer b[2];}buffers{2,{{1,0,left.data()},{1,0,right.data()}}};
    std::vector<double> durations,cpuDurations;durations.reserve(size_t(seconds*rate/block)+2);
    double energy=0,maxAbs=0,maxLR=0,maxPitchError=0,maxEnvelopePdcErrorMs=0,minEnvelopeCorrelation=1;long zeroBlocks=0,lateCallbacks=0,lateCpuCallbacks=0,segments=0,frames=0,nextHeartbeat=0;double maxWallMinusCpu=0;bool allLatencyFixed=declared>0;
    const long total=long(seconds*rate);
    const auto envelopeObservation=[&](const std::vector<float>& samples,long begin){
        struct EnvelopePoint{double seconds,value;};std::vector<EnvelopePoint> envelope;
        for(size_t s=size_t(2*rate);s+envFrames<=samples.size();s+=envFrames){double sum=0;for(size_t i=0;i<envFrames;++i)sum+=double(samples[s+i])*samples[s+i];envelope.push_back({(begin+double(s)+.5*envFrames)/rate,std::sqrt(sum/envFrames)});}
        double bestCorrelation=-2;int bestLag=0;
        for(int lag=std::max(0,declared-int(std::llround(.080*rate)));lag<=declared+int(std::llround(.080*rate));lag+=lagStep){double sx=0,sy=0,sxx=0,syy=0,sxy=0;for(const auto& point:envelope){const double x=amplitude(point.seconds-lag/rate),y=point.value;sx+=x;sy+=y;sxx+=x*x;syy+=y*y;sxy+=x*y;}const double n=envelope.size(),denom=std::sqrt(std::max(0.,(n*sxx-sx*sx)*(n*syy-sy*sy)));const double correlation=denom>0?(n*sxy-sx*sy)/denom:-2;if(correlation>bestCorrelation){bestCorrelation=correlation;bestLag=lag;}}
        return std::pair<int,double>{bestLag,bestCorrelation};
    };
    // Calibrate this estimator independently with known AM delays at both carrier pitches.
    for(int knownLag:{declared,declared+int(std::llround(.020*rate))})for(double hz:{220.,880.}) {
        std::vector<float> control(size_t(4*rate));
        for(size_t i=0;i<control.size();++i){const double t=(double(i)-knownLag)/rate;control[i]=float(amplitude(t)*std::sin(2*pi*hz*t));}
        const auto observation=envelopeObservation(control,0);
        verdict(std::abs(observation.first-knownLag)<=int(std::llround(.0015*rate))&&observation.second>.98,"transpose-envelope-estimator-control","hz="+std::to_string(hz)+" known_lag="+std::to_string(knownLag)+" measured_lag="+std::to_string(observation.first)+" correlation="+std::to_string(observation.second));
    }
    auto analyse=[&](long begin,int semitones){
        if(segment.size()<size_t(3*rate)){std::printf("TRANSPOSE_SEGMENT skipped_short samples=%zu\n",segment.size());segment.clear();return;}
        const double hz=frequency(segment,rate),expectedHz=semitones<0?220:880;
        const double cents=hz>0?1200*std::log2(hz/expectedHz):INFINITY;maxPitchError=std::max(maxPitchError,std::abs(cents));
        const auto observation=envelopeObservation(segment,begin);const int bestLag=observation.first;const double bestCorrelation=observation.second;
        const double pdcErrorMs=1000.*(bestLag-declared)/rate;maxEnvelopePdcErrorMs=std::max(maxEnvelopePdcErrorMs,std::abs(pdcErrorMs));minEnvelopeCorrelation=std::min(minEnvelopeCorrelation,bestCorrelation);
        CFRunLoopRunInMode(kCFRunLoopDefaultMode,0,false);const int actualLatency=latency();allLatencyFixed&=actualLatency==declared;
        std::printf("TRANSPOSE_SEGMENT rate=%.0f index=%ld start_seconds=%.3f seconds=%.3f semitones=%d hz=%.9f cents=%.6f declared_samples=%d observed_envelope_lag_samples=%d envelope_pdc_error_ms=%.6f envelope_correlation=%.9f estimator_step_samples=%d observed_declared_samples=%d\n",rate,segments,begin/rate,segment.size()/rate,semitones,hz,cents,declared,bestLag,pdcErrorMs,bestCorrelation,lagStep,actualLatency);
        verdict(std::abs(cents)<20&&actualLatency==declared,"transpose-settled-pitch/fixed-pdc segment="+std::to_string(segments));++segments;segment.clear();
    };
    int semitones=-12;long segmentStart=0;const auto began=std::chrono::steady_clock::now();
    std::printf("HOST_RUN_START kind=transpose unix_seconds=%.6f audio_seconds=%.3f paced=%d instances=1 rate=%.0f block=%d fixed_ratio=%d\n",wallEpochSeconds(),seconds,paced,rate,block,fixedRatio);
    for(long pos=0;pos<total;){
        if(pos>segmentStart&&pos%segmentFrames==0){analyse(segmentStart,semitones);segmentStart=pos;if(!fixedRatio){semitones=-semitones;unit.setPlain("Transpose",float(semitones));}}
        const int n=int(std::min({long(block),total-pos,segmentStart+segmentFrames-pos}));ctx.position=pos;buffers.b[0].mDataByteSize=buffers.b[1].mDataByteSize=n*sizeof(float);
        AudioTimeStamp stamp={};stamp.mFlags=kAudioTimeStampSampleTimeValid;stamp.mSampleTime=pos;AudioUnitRenderActionFlags flags=0;
        const double cpuStart=threadCpuMs();const auto t=std::chrono::steady_clock::now();require(AudioUnitRender(unit.unit,&flags,&stamp,0,n,reinterpret_cast<AudioBufferList*>(&buffers)),"transpose soak render");
        const double ms=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-t).count();durations.push_back(ms);if(ms>1000*n/rate)++lateCallbacks;const double cpuMs=threadCpuMs()-cpuStart;cpuDurations.push_back(cpuMs);if(cpuMs>1000*n/rate)++lateCpuCallbacks;maxWallMinusCpu=std::max(maxWallMinusCpu,ms-cpuMs);
        double blockEnergy=0;for(int i=0;i<n;++i){if(!std::isfinite(left[i])||!std::isfinite(right[i]))throw std::runtime_error("nonfinite transpose soak sample");blockEnergy+=double(left[i])*left[i];maxLR=std::max(maxLR,std::abs(double(left[i]-right[i])));maxAbs=std::max({maxAbs,std::abs(double(left[i])),std::abs(double(right[i]))});}
        if(pos>long(rate)&&blockEnergy<1e-12)++zeroBlocks;energy+=blockEnergy;frames+=n;segment.insert(segment.end(),left.begin(),left.begin()+n);pos+=n;
        if(pos>=nextHeartbeat){std::printf("TRANSPOSE_HEARTBEAT audio_seconds=%.3f elapsed_seconds=%.3f paced=%d semitones=%d late_callbacks=%ld\n",pos/rate,std::chrono::duration<double>(std::chrono::steady_clock::now()-began).count(),paced,semitones,lateCallbacks);std::fflush(stdout);nextHeartbeat+=long(60*rate);}
        if(paced)std::this_thread::sleep_until(began+std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::duration<double>(pos/rate)));
    }
    analyse(segmentStart,semitones);const double elapsed=std::chrono::duration<double>(std::chrono::steady_clock::now()-began).count();std::sort(durations.begin(),durations.end());std::sort(cpuDurations.begin(),cpuDurations.end());
    std::printf("HOST_RUN_END kind=transpose unix_seconds=%.6f elapsed_seconds=%.6f audio_seconds=%.3f\n",wallEpochSeconds(),elapsed,seconds);
    std::printf("TRANSPOSE_SOAK rate=%.0f seconds=%.3f elapsed=%.3f paced=%d frames=%ld segments=%ld rms=%.9g peak=%.9g maxLR=%.9g zero_blocks=%ld late_callbacks=%ld p99_ms=%.6f p999_ms=%.6f max_ms=%.6f max_pitch_error_cents=%.6f max_envelope_pdc_error_ms=%.6f min_envelope_correlation=%.9f fixed_pdc=%d\n",rate,seconds,elapsed,paced,frames,segments,std::sqrt(energy/frames),maxAbs,maxLR,zeroBlocks,lateCallbacks,durations[size_t(.99*(durations.size()-1))],durations[size_t(.999*(durations.size()-1))],durations.back(),maxPitchError,maxEnvelopePdcErrorMs,minEnvelopeCorrelation,allLatencyFixed);
    std::printf("TRANSPOSE_CPU fixed_ratio=%d late_cpu_callbacks=%ld cpu_p99_ms=%.6f cpu_p999_ms=%.6f cpu_max_ms=%.6f max_wall_minus_cpu_ms=%.6f\n",fixedRatio,lateCpuCallbacks,cpuDurations[size_t(.99*(cpuDurations.size()-1))],cpuDurations[size_t(.999*(cpuDurations.size()-1))],cpuDurations.back(),maxWallMinusCpu);
    std::printf("TRANSPOSE_SCOPE direct_AU_hostAPI; ratio_policy=%s; envelope_lag_is_observation_with_1ms_grid_not_sample_exact_alignment_gate; FIFO_health_is_output_proxy_not_internal_occupancy; no_device_or_DAW_claim\n",fixedRatio?"fixed_minus_12":"repeated_plus_minus_12");
    verdict(frames==total&&segments>0&&maxLR==0&&zeroBlocks==0&&maxAbs<2&&allLatencyFixed,"transpose-soak-health");verdict(!paced||elapsed>=seconds,"transpose-soak-duration");
}

void stereoEdges() {
    for(double rate:{44100.,48000.,96000.})for(int profile=0;profile<4;++profile)for(bool midiTarget:{false,true})for(bool antiPhase:{false,true}) {
        const double inputHz=midiTarget?440:440*std::pow(2.,.4/12),targetHz=midiTarget?523.251130601:440;
        auto input=fixture(rate,3.2,true);
        for(size_t i=0;i<input.l.size();++i){const float sample=float(.18*std::sin(2*pi*inputHz*(i+1)/rate));input.l[i]=antiPhase?sample:0;input.r[i]=antiPhase?-sample:sample;}
        Config cfg;cfg.profile=profile;cfg.rate=rate;cfg.heldMidi=midiTarget;const auto result=render(input,cfg);
        const double hz=frequency(result.audio.r,rate),cents=hz>0?1200*std::log2(hz/targetHz):INFINITY;double relation=0;
        for(size_t i=0;i<result.audio.l.size();++i)relation=std::max(relation,std::abs(double(antiPhase?result.audio.l[i]+result.audio.r[i]:result.audio.l[i])));
        const auto label="stereo-edge rate="+std::to_string(int(rate))+" profile="+std::to_string(profile)+" target="+(midiTarget?"MIDI":"automatic")+" layout="+(antiPhase?"anti-phase":"right-only");
        verdict(result.midiStatus==0&&std::abs(cents)<20&&relation<1e-5,label,"right_hz="+std::to_string(hz)+" target_cents="+std::to_string(cents)+" relation_peak="+std::to_string(relation)+" latency="+std::to_string(result.latency));
    }
}
void modeSwitch() {
    for(double rate:{44100.,48000.,96000.}) {
        Audio source;source.l.resize(size_t(rate*20));source.r.resize(source.l.size());uint32_t rng=0x31415926;
        for(size_t s=0;s<source.l.size();++s){rng=rng*1664525u+1013904223u;source.l[s]=source.r[s]=float((int32_t(rng>>8)-8388608)*(0.15/8388608));}
        Unit u;Config cfg;cfg.rate=rate;setup(u,cfg);u.setPlain("Output Gain",0);Context ctx{&source,rate};u.configure(ctx,false);
        std::vector<float> left(512),right(512);struct Buffers{UInt32 count;AudioBuffer b[2];} buffers{2,{{1,0,left.data()},{1,0,right.data()}}};long pos=0,verifiedSamples=0;
        const auto process=[&](int n,int expectedDelay,bool verify){ctx.position=pos;buffers.b[0].mDataByteSize=buffers.b[1].mDataByteSize=n*sizeof(float);AudioTimeStamp stamp={};stamp.mFlags=kAudioTimeStampSampleTimeValid;stamp.mSampleTime=pos;AudioUnitRenderActionFlags flags=0;require(AudioUnitRender(u.unit,&flags,&stamp,0,n,reinterpret_cast<AudioBufferList*>(&buffers)),"mode switch render");double difference=0;for(int s=0;s<n;++s){if(!std::isfinite(left[s])||!std::isfinite(right[s]))throw std::runtime_error("nonfinite mode-switch output");if(verify){const long index=pos+s-expectedDelay;const float expected=index>=0?source.l[size_t(index)]:0;difference=std::max({difference,std::abs(double(left[s]-expected)),std::abs(double(right[s]-expected))});}}if(verify)verifiedSamples+=n;pos+=n;return difference;};
        struct Stage{int profile,transpose;bool xpose;};
        for(const Stage stage:{Stage{0,0,false},Stage{1,0,false},Stage{2,0,false},Stage{3,0,false},Stage{0,-12,true},Stage{0,12,true},Stage{0,0,false}}) {
            verifiedSamples=0;
            u.set("Live Mode",stage.profile>0);u.set("Extreme Live",stage.profile==1);u.set("Live Profile",stage.profile==3?1:0);u.setPlain("Transpose",float(stage.transpose));u.set("Transpose to Key",stage.xpose);
            UInt32 bypass=0;require(AudioUnitSetProperty(u.unit,kAudioUnitProperty_BypassEffect,kAudioUnitScope_Global,0,&bypass,sizeof(bypass)),"mode wet");
            CFRunLoopRunInMode(kCFRunLoopDefaultMode,.03,false);
            for(long end=pos+long(rate);pos<end;){process(int(std::min(512L,end-pos)),0,false);}
            CFRunLoopRunInMode(kCFRunLoopDefaultMode,.03,false);
            Float64 latency=0;UInt32 bytes=sizeof(latency);require(AudioUnitGetProperty(u.unit,kAudioUnitProperty_Latency,kAudioUnitScope_Global,0,&latency,&bytes),"settled mode latency");const int delay=int(std::llround(latency*rate));
            bypass=1;require(AudioUnitSetProperty(u.unit,kAudioUnitProperty_BypassEffect,kAudioUnitScope_Global,0,&bypass,sizeof(bypass)),"mode bypass");const long bypassStart=pos;double maxDifference=0;
            for(long end=pos+long(rate*.5);pos<end;){const int n=int(std::min(512L,end-pos));const bool verify=pos-bypassStart>long(rate*.1)+delay;maxDifference=std::max(maxDifference,process(n,delay,verify));}
            const auto label="mode-switch/bypass rate="+std::to_string(int(rate))+" profile="+std::to_string(stage.profile)+" xpose="+std::to_string(stage.xpose)+" semis="+std::to_string(stage.transpose);
            verdict(delay>0&&verifiedSamples>long(rate*.1)&&maxDifference==0,label,"reported_samples="+std::to_string(delay)+" max_dry_error="+std::to_string(maxDifference)+" verified_samples="+std::to_string(verifiedSamples));
        }
    }
}
double peakDiff(const Audio& a,const Audio& b) {
    if(a.l.size()!=b.l.size()||a.r.size()!=b.r.size())return INFINITY;
    double p=0;for(size_t i=0;i<a.l.size();++i)p=std::max({p,std::abs(double(a.l[i]-b.l[i])),std::abs(double(a.r[i]-b.r[i]))});return p;
}
double frequency(const std::vector<float>& x,double rate) {
    // A steady single-tone fixture permits independent positive-zero-crossing frequency.
    double first=-1,last=-1;int count=0;size_t start=x.size()>size_t(rate)?x.size()-size_t(rate):1;
    for(size_t i=std::max(size_t(1),start);i<x.size();++i)if(x[i-1]<=0&&x[i]>0){double p=i-1+(-double(x[i-1]))/(x[i]-x[i-1]);if(first<0)first=p;last=p;++count;}
    return count>1?(count-1)*rate/(last-first):0;
}
void load(const char* bundle) {
    NSString* path=[NSString stringWithUTF8String:bundle];NSDictionary* plist=[NSDictionary dictionaryWithContentsOfFile:[path stringByAppendingPathComponent:@"Contents/Info.plist"]];
    if(!plist)throw std::runtime_error("bundle Info.plist missing");
    NSArray* entries=plist[@"AudioComponents"];if(entries.count!=1)throw std::runtime_error("expected exactly one AU component");
    NSDictionary* entry=entries[0];NSString* executable=[path stringByAppendingPathComponent:[@"Contents/MacOS" stringByAppendingPathComponent:plist[@"CFBundleExecutable"]]];
    void* handle=dlopen(executable.fileSystemRepresentation,RTLD_NOW|RTLD_LOCAL);if(!handle)throw std::runtime_error(dlerror());
    const char* symbol=[entry[@"factoryFunction"] UTF8String];auto factory=reinterpret_cast<AudioComponentFactoryFunction>(dlsym(handle,symbol));if(!factory)throw std::runtime_error("factory symbol missing");
    Dl_info origin={};if(!dladdr(reinterpret_cast<void*>(factory),&origin))throw std::runtime_error("factory origin unavailable");
    char actual[PATH_MAX],expected[PATH_MAX];if(!realpath(origin.dli_fname,actual)||!realpath(executable.fileSystemRepresentation,expected)||std::strcmp(actual,expected))throw std::runtime_error("factory origin differs from requested bundle");
    auto code=[](NSString* s){const char* p=s.UTF8String;if(std::strlen(p)!=4)throw std::runtime_error("invalid fourcc");return OSType((unsigned char)p[0]<<24|(unsigned char)p[1]<<16|(unsigned char)p[2]<<8|(unsigned char)p[3]);};
    AudioComponentDescription d={code(entry[@"type"]),code(entry[@"subtype"]),code(entry[@"manufacturer"]),0,0};
    component=AudioComponentRegister(&d,CFSTR("Sattari isolated qualification"),UInt32([entry[@"version"] unsignedIntValue]),factory);if(!component)throw std::runtime_error("local component registration failed");
    std::printf("ORIGIN factory=%s type=%s subtype=%s\n",actual,[entry[@"type"] UTF8String],[entry[@"subtype"] UTF8String]);
    int onnx=0;bool embeddedOnnx=true;const std::string embeddedPrefix=std::string(bundle)+"/Contents/Frameworks/";
    for(uint32_t i=0;i<_dyld_image_count();++i){const char* name=_dyld_get_image_name(i);if(std::strstr(name,"libonnxruntime")){++onnx;std::printf("DEPENDENCY onnx=%s\n",name);char actualOnnx[PATH_MAX],expectedDirectory[PATH_MAX];const bool resolved=realpath(name,actualOnnx)&&realpath(embeddedPrefix.c_str(),expectedDirectory);embeddedOnnx&=resolved&&std::string(actualOnnx).rfind(std::string(expectedDirectory)+"/",0)==0;}}
    std::printf("DEPENDENCY onnx_images=%d\n",onnx);
    if(const char* required=std::getenv("AUTOPITCH_REQUIRE_BUNDLED_ONNX")) {if(std::strcmp(required,"1")&&std::strcmp(required,"0"))throw std::runtime_error("AUTOPITCH_REQUIRE_BUNDLED_ONNX must be0or1");if(std::strcmp(required,"1")==0&&(!embeddedOnnx||onnx!=1))throw std::runtime_error("expected one ONNXimage in requested bundle Frameworks");}
}
}
int main(int argc,char** argv) {
    @autoreleasepool { [NSApplication sharedApplication];
        try {
            if(argc<2)throw std::runtime_error("Usage: au-recovery-probe plugin.component [quick|full|inspect|soak seconds|accelerated seconds|file input output-prefix]");
            const std::string session="autopitch-au-qualification-"+std::to_string(getpid());setenv("SATTARI_SESSION_ID",session.c_str(),1);
            configureHostQos();load(argv[1]);const std::string mode=argc==3?argv[2]:"quick";
            const std::string requested=argc>=3?argv[2]:"quick";
            if(requested=="stereo-edge"){if(argc!=3)throw std::runtime_error("stereo-edge accepts no extra arguments");stereoEdges();std::printf("SUMMARY checks=%d failures=%d\n",checks,failures);return failures?1:0;}
            if(requested=="switch") {if(argc!=3)throw std::runtime_error("switch mode accepts no extra arguments");modeSwitch();std::printf("SUMMARY checks=%d failures=%d\n",checks,failures);return failures?1:0;}
            if(requested=="neural") {
                if(argc!=3)throw std::runtime_error("neural mode accepts no extra arguments");
                const auto source=fixture(48000,6.2);
                for(int profile=0;profile<4;++profile)for(bool offline:{false,true}){Config c;c.profile=profile;c.neural=true;c.offline=offline;const auto r=render(source,c);verdict(r.neuralEnabled&&r.maxSample>.01&&r.maxLR==0,"neural-enabled-health profile="+std::to_string(profile)+" offline="+std::to_string(offline),"latency="+std::to_string(r.latency)+" peak="+std::to_string(r.maxSample)+" maxLR="+std::to_string(r.maxLR));}
                std::printf("NEURAL_SCOPE enabled-control/runtime-health; no public wrapper diagnostic proves inference-result consumption; no realtime/offline bit-equality requirement\nSUMMARY checks=%d failures=%d\n",checks,failures);return failures?1:0;
            }
            if(requested=="soak"||requested=="accelerated") {if(argc!=4)throw std::runtime_error("soak/accelerated requires seconds");soak(std::stod(argv[3]),requested=="soak");std::printf("SUMMARY checks=%d failures=%d\n",checks,failures);return failures?1:0;}
            if(requested=="transpose-soak"||requested=="transpose-accelerated"||requested=="transpose-fixed-soak"||requested=="transpose-fixed-accelerated") {if(argc!=4&&argc!=5)throw std::runtime_error("transpose-soak/transpose-accelerated requires seconds and optional sample rate");transposeSoak(std::stod(argv[3]),requested=="transpose-soak"||requested=="transpose-fixed-soak",argc==5?std::stod(argv[4]):48000,requested.find("fixed")!=std::string::npos);std::printf("SUMMARY checks=%d failures=%d\n",checks,failures);return failures?1:0;}
            if(requested=="file") {
                if(argc!=5)throw std::runtime_error("file requires input-audio and output-prefix");
                const auto source=readAudio(argv[3],48000);std::printf("LOCAL_AUDIO frames=%zu rate=48000 maximum_seconds=20 source=%s\n",source.l.size(),argv[3]);
                for(int profile=0;profile<4;++profile){Config c;c.profile=profile;const auto a=render(source,c);c.block=127;const auto b=render(source,c);const auto tag="local-vocal profile="+std::to_string(profile);verdict(a.maxSample>1e-5,tag+" nonzero");verdict(peakDiff(a.audio,b.audio)==0,tag+" callback-parity");c.block=512;c.offline=true;const auto offline=render(source,c);verdict(peakDiff(a.audio,offline.audio)==0,tag+" offline-parity");writeAudio(std::string(argv[4])+"-profile"+std::to_string(profile)+".wav",a.audio,48000);std::printf("LOCAL_AUDIO_RENDER profile=%d latency=%d maxLR=%.9g peak=%.9g\n",profile,a.latency,a.maxLR,a.maxSample);}
                std::printf("SUMMARY checks=%d failures=%d\n",checks,failures);return failures?1:0;
            }
            if(argc>3||(requested!="quick"&&requested!="full"&&requested!="inspect"))throw std::runtime_error("unknown mode or extra arguments");
            if(mode=="inspect"){Unit u;for(const auto& p:u.params)std::printf("PARAM %u %s value=%.9g\n",p.second,p.first.c_str(),u.get(p.first));return 0;}
            std::vector<double> rates=mode=="full"?std::vector<double>{44100,48000,96000}:std::vector<double>{48000};
            for(double rate:rates)for(int profile=0;profile<4;++profile) {
                const std::string label="rate="+std::to_string(int(rate))+" profile="+std::to_string(profile);
                const auto source=fixture(rate,4.2);Config cfg;cfg.profile=profile;cfg.rate=rate;
                auto reference=render(source,cfg);verdict(reference.maxSample>0.01&&reference.maxLR==0,"nonzero/stereo-identity "+label,"maxLR="+std::to_string(reference.maxLR)+" latency="+std::to_string(reference.latency));
                for(int block:{127,1024}){auto c=cfg;c.block=block;auto r=render(source,c);double p=peakDiff(reference.audio,r.audio);verdict(p==0,"callback-parity "+label+" block="+std::to_string(block),"peak="+std::to_string(p));}
                auto c=cfg;c.offline=true;auto offline=render(source,c);verdict(peakDiff(reference.audio,offline.audio)==0,"offline-parity "+label);
                auto restored=render(source,cfg,&reference.state);verdict(peakDiff(reference.audio,restored.audio)==0,"binary-plist-state-audio "+label);
                c=cfg;c.stopped=true;auto stopped=render(source,c);verdict(peakDiff(reference.audio,stopped.audio)==0,"stopped-restart "+label);
                for(bool bypass:{false,true}){c=cfg;c.bypass=bypass;c.automation=!bypass;auto a=render(source,c);c.block=127;auto b=render(source,c);const double effect=peakDiff(reference.audio,a.audio);verdict(peakDiff(a.audio,b.audio)==0&&effect>1e-5,(bypass?"bypass":"automation")+std::string("-partition ")+label,"effect_peak="+std::to_string(effect));}
                c=cfg;c.heldMidi=true;auto midi=render(fixture(rate,3.2,true),c);const double hz=frequency(midi.audio.l,rate);const double cents=hz>0?1200*std::log2(hz/523.251130601):INFINITY;
                verdict(midi.midiStatus==0,"native-midi-event "+label,"status="+std::to_string(midi.midiStatus));
                verdict(midi.midiStatus==0&&std::abs(cents)<20,"held-C5-target "+label,"hz="+std::to_string(hz)+" cents="+std::to_string(cents));
                c=cfg;c.scheduledMidi=true;const auto scheduled=render(fixture(rate,2.2,true),c);c.block=127;const auto partitionedMidi=render(fixture(rate,2.2,true),c);
                auto noMidiConfig=cfg;noMidiConfig.midiTargetOnly=true;const auto noMidi=render(fixture(rate,2.2,true),noMidiConfig);const double midiEffect=peakDiff(scheduled.audio,noMidi.audio);verdict(scheduled.midiStatus==0&&partitionedMidi.midiStatus==0&&peakDiff(scheduled.audio,partitionedMidi.audio)==0&&midiEffect>1e-5,"sample-offset-midi-partition "+label,"peak="+std::to_string(peakDiff(scheduled.audio,partitionedMidi.audio))+" effect_peak="+std::to_string(midiEffect)+" status="+std::to_string(scheduled.midiStatus));
                const auto independent=render(fixture(rate,2.2,false,true),cfg);verdict(independent.maxLR>0.01,"independent-stereo-preserved "+label);
                std::printf("TIMING %s p99_ms=%.6f max_ms=%.6f block=512 offline_unpaced=1\n",label.c_str(),reference.p99CallbackMs,reference.maxCallbackMs);
            }
            std::printf("SUMMARY checks=%d failures=%d\n",checks,failures);return failures?1:0;
        }catch(const std::exception& e){std::fprintf(stderr,"ERROR %s\n",e.what());return 2;}
    }
}
