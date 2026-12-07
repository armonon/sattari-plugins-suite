// Exact-bundle AU signed-timeline/bypass contract. No installation, device,
// actual DAW, listening or performance claim. Build from repository root:
// clang++ -std=c++17 -O2 -fobjc-arc -arch arm64 -arch x86_64 \
//   plugins/auto-pitch/tools/au_timeline_probe.mm -framework Cocoa \
//   -framework AudioToolbox -o /tmp/au-timeline-probe
// Run one fresh process/output prefix per case:
// au-timeline-probe exact.component prefix 96000 64 -8192 32768 continuous transport
// Clock paths: transport supplies signed host callback time in realtime mode;
// fallback omits transport callback and sets OfflineRender=1 so the processor
// follows signed render timestamps even without an isPlaying host flag.
// Seek at input frame 16384 jumps clock forward 16384 and must clear dry history.
// Indexed input is independent of the clock; expected output is exact delayed dry.
// Exit 2 means API/setup failure; exit 0 means completed diagnostic. Require
// exactDelayedDry and independently verify raw files before declaring a pass.
#import <Cocoa/Cocoa.h>
#include <AudioToolbox/AudioToolbox.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <stdexcept>
#include <string>
#include <vector>
namespace {
void require(bool ok,const char* text) {if(!ok)throw std::runtime_error(text);}
void check(OSStatus value,const char* text) {if(value!=noErr)throw std::runtime_error(std::string(text)+": "+std::to_string(value));}
struct Context {
    double rate=48000;int position=0,frames=0,block=0;std::int64_t project=0;
    std::vector<float> stimulus;
    std::array<std::vector<float>,4> scratch;
    int transportCalls=0,inputCalls=0;
};
OSStatus input(void* user,AudioUnitRenderActionFlags*,const AudioTimeStamp*,UInt32 bus,UInt32 frames,AudioBufferList* buffers) {
    auto& c=*static_cast<Context*>(user);
    if(bus>1||frames>UInt32(c.block)||buffers->mNumberBuffers>2||c.position+int(frames)>c.frames)
        return kAudioUnitErr_TooManyFramesToProcess;
    ++c.inputCalls;
    for(UInt32 ch=0;ch<buffers->mNumberBuffers;++ch) {
        auto* out=c.scratch[bus*2+ch].data();
        for(UInt32 i=0;i<frames;++i)out[i]=bus==0?c.stimulus[std::size_t(c.position+i)*2+ch]:0.f;
        buffers->mBuffers[ch]={1,frames*UInt32(sizeof(float)),out};
    }
    return noErr;
}
OSStatus tempo(void* user,Float64* beat,Float64* bpm) {
    const auto& c=*static_cast<Context*>(user);
    if(beat)*beat=double(c.project)/(c.rate/2);if(bpm)*bpm=120;return noErr;
}
OSStatus transport(void* user,Boolean* playing,Boolean* changed,Float64* sample,Boolean* cycling,Float64* start,Float64* end) {
    auto& c=*static_cast<Context*>(user);++c.transportCalls;
    if(playing)*playing=true;if(changed)*changed=false;if(sample)*sample=double(c.project);
    if(cycling)*cycling=false;if(start)*start=0;if(end)*end=0;return noErr;
}
void writeRaw(const std::string& path,const std::vector<float>& values) {
    std::ofstream f(path,std::ios::binary);require(bool(f),"raw open");
    f.write(reinterpret_cast<const char*>(values.data()),values.size()*sizeof(float));require(bool(f),"raw write");
}
struct Unit {
    AudioUnit value=nullptr;CFBundleRef bundle=nullptr;
    ~Unit() {if(value){AudioUnitUninitialize(value);AudioComponentInstanceDispose(value);}if(bundle)CFRelease(bundle);}
};
}
int main(int argc,char** argv) {
 @autoreleasepool {
  try {
    require(argc==9,"usage: probe exact.component prefix rate block start frames continuous|seek transport|fallback");
    const std::string prefix=argv[2],mode=argv[7],clockPath=argv[8];
    const double rate=std::stod(argv[3]);const int block=std::stoi(argv[4]),frames=std::stoi(argv[6]);
    const std::int64_t start=std::stoll(argv[5]);const int resetAt=mode=="seek"?16384:-1;
    require((rate==48000||rate==96000)&&(block==64||block==128)&&frames>=32768&&frames%block==0,"configuration");
    require(mode=="continuous"||mode=="seek","timeline mode");require(clockPath=="transport"||clockPath=="fallback","clock path");
    [NSApplication sharedApplication];Unit unit;
    NSURL* url=[NSURL fileURLWithPath:[NSString stringWithUTF8String:argv[1]] isDirectory:YES];
    unit.bundle=CFBundleCreate(kCFAllocatorDefault,(__bridge CFURLRef)url);
    require(unit.bundle&&CFBundleLoadExecutable(unit.bundle),"load exact AU bundle");
    NSArray* entries=(__bridge NSArray*)CFBundleGetValueForInfoDictionaryKey(unit.bundle,CFSTR("AudioComponents"));
    require([entries count]==1,"one AU identity required");NSDictionary* entry=entries[0];
    const bool vocal=[entry[@"subtype"] isEqualToString:@"Ap01"],poly=[entry[@"subtype"] isEqualToString:@"Poly"];
    require([entry[@"type"] isEqualToString:@"aufx"]&&[entry[@"manufacturer"] isEqualToString:@"Satr"]&&(vocal||poly),"expected AU identity");
    auto factory=reinterpret_cast<AudioComponentFactoryFunction>(CFBundleGetFunctionPointerForName(unit.bundle,(__bridge CFStringRef)entry[@"factoryFunction"]));
    require(factory,"exact factory missing");
    AudioComponentDescription description{kAudioUnitType_Effect,OSType(vocal?'Ap01':'Poly'),'Satr',0,0};
    const auto component=AudioComponentRegister(&description,CFSTR("Sattari exact signed timeline probe"),[entry[@"version"] unsignedIntValue],factory);
    require(component,"local factory registration");CFStringRef registeredName=nullptr;
    check(AudioComponentCopyName(component,&registeredName),"registered name");
    const bool exact=registeredName&&CFStringCompare(registeredName,CFSTR("Sattari exact signed timeline probe"),0)==kCFCompareEqualTo;
    if(registeredName)CFRelease(registeredName);require(exact,"registration selected an installed component");
    check(AudioComponentInstanceNew(component,&unit.value),"instantiate exact factory");const auto au=unit.value;
    Context context;context.rate=rate;context.block=block;context.frames=frames;context.stimulus.resize(std::size_t(frames)*2);
    for(auto& v:context.scratch)v.resize(block);
    for(int i=0;i<frames;++i)for(int c=0;c<2;++c) {
        const std::uint32_t bits=std::uint32_t(i)*1664525u+std::uint32_t(c)*1013904223u+12345u;
        context.stimulus[std::size_t(i)*2+c]=float(std::int32_t(bits&0xfffffu)-524288)/1048576.f;
    }
    context.stimulus[0]=0.75f;context.stimulus[1]=-0.625f;
    UInt32 maxFrames=UInt32(block);
    check(AudioUnitSetProperty(au,kAudioUnitProperty_MaximumFramesPerSlice,kAudioUnitScope_Global,0,&maxFrames,sizeof(maxFrames)),"maximum frames");
    AudioStreamBasicDescription format{rate,kAudioFormatLinearPCM,kAudioFormatFlagsNativeFloatPacked|kAudioFormatFlagIsNonInterleaved,4,1,4,2,32,0};
    for(auto scope:{kAudioUnitScope_Input,kAudioUnitScope_Output})
        check(AudioUnitSetProperty(au,kAudioUnitProperty_StreamFormat,scope,0,&format,sizeof(format)),"stereo stream format");
    AURenderCallbackStruct callback{input,&context};
    check(AudioUnitSetProperty(au,kAudioUnitProperty_SetRenderCallback,kAudioUnitScope_Input,0,&callback,sizeof(callback)),"main input callback");
    UInt32 inputBuses=0,busSize=sizeof(inputBuses);
    check(AudioUnitGetProperty(au,kAudioUnitProperty_ElementCount,kAudioUnitScope_Input,0,&inputBuses,&busSize),"input bus count");
    require(inputBuses>=1&&inputBuses<=2,"main plus optional sidechain");
    if(inputBuses==2) {
        check(AudioUnitSetProperty(au,kAudioUnitProperty_StreamFormat,kAudioUnitScope_Input,1,&format,sizeof(format)),"sidechain format");
        check(AudioUnitSetProperty(au,kAudioUnitProperty_SetRenderCallback,kAudioUnitScope_Input,1,&callback,sizeof(callback)),"silent sidechain callback");
    }
    HostCallbackInfo host{};host.hostUserData=&context;host.beatAndTempoProc=tempo;
    if(clockPath=="transport")host.transportStateProc=transport;
    check(AudioUnitSetProperty(au,kAudioUnitProperty_HostCallbacks,kAudioUnitScope_Global,0,&host,sizeof(host)),"host callbacks");
    UInt32 offline=clockPath=="fallback"?1:0;
    check(AudioUnitSetProperty(au,kAudioUnitProperty_OfflineRender,kAudioUnitScope_Global,0,&offline,sizeof(offline)),"offline mode");
    check(AudioUnitInitialize(au),"initialize");
    UInt32 bypass=1;
    check(AudioUnitSetProperty(au,kAudioUnitProperty_BypassEffect,kAudioUnitScope_Global,0,&bypass,sizeof(bypass)),"engage host bypass");
    auto readBypass=[&] {
        UInt32 actual=0,size=sizeof(actual);
        check(AudioUnitGetProperty(au,kAudioUnitProperty_BypassEffect,kAudioUnitScope_Global,0,&actual,&size),"bypass readback");
        require(actual==1&&size==sizeof(actual),"host bypass not engaged");
    };
    auto readLatency=[&] {
        Float64 seconds=0;UInt32 size=sizeof(seconds);
        check(AudioUnitGetProperty(au,kAudioUnitProperty_Latency,kAudioUnitScope_Global,0,&seconds,&size),"latency");
        const double samples=seconds*rate;require(std::isfinite(samples)&&samples>0&&samples<frames-8192&&std::abs(samples-std::round(samples))<1e-6,"integer declared latency");
        return int(std::llround(samples));
    };
    readBypass();const int latency=readLatency();
    std::array<std::vector<float>,2> audio{std::vector<float>(block),std::vector<float>(block)};
    struct Buffers{UInt32 count;AudioBuffer buffers[2];} buffers{2,{{1,UInt32(block*4),audio[0].data()},{1,UInt32(block*4),audio[1].data()}}};
    std::vector<float> output(context.stimulus.size());
    std::ofstream clocks(prefix+".callbacks.csv");require(bool(clocks),"callback log open");
    clocks<<"input_frame,project_time_samples,render_sample_time,frames,latency,bypass,transport_calls,input_calls\n";
    for(int at=0;at<frames;at+=block) {
        context.position=at;context.project=start+at+(mode=="seek"&&at>=resetAt?16384:0);
        for(auto& v:audio)std::fill(v.begin(),v.end(),12345.f);
        for(auto& b:buffers.buffers)b.mDataByteSize=UInt32(block*4);
        AudioTimeStamp stamp{};stamp.mFlags=kAudioTimeStampSampleTimeValid;stamp.mSampleTime=double(context.project);
        AudioUnitRenderActionFlags flags=0;const int calls=context.transportCalls,inputs=context.inputCalls;
        check(AudioUnitRender(au,&flags,&stamp,0,UInt32(block),reinterpret_cast<AudioBufferList*>(&buffers)),"render");
        require(readLatency()==latency,"latency changed");readBypass();
        for(int i=0;i<block;++i)for(int c=0;c<2;++c) {
            require(std::isfinite(audio[c][i]),"finite output");output[std::size_t(at+i)*2+c]=audio[c][i];
        }
        clocks<<at<<','<<context.project<<','<<context.project<<','<<block<<','<<latency<<",1,"<<context.transportCalls-calls<<','<<context.inputCalls-inputs<<'\n';
    }
    clocks.close();require(bool(clocks),"callback log write");
    require(clockPath=="transport"?context.transportCalls>0:context.transportCalls==0,"transport path exercised");
    std::vector<float> expected(output.size());std::uint64_t unequal=0;int first=-1;double maximum=0;
    for(int i=0;i<frames;++i)for(int c=0;c<2;++c) {
        const auto k=std::size_t(i)*2+c;const int origin=resetAt>=0&&i>=resetAt?resetAt:0;
        expected[k]=i-origin<latency?0.f:context.stimulus[std::size_t(i-latency)*2+c];
        if(std::memcmp(&expected[k],&output[k],sizeof(float))!=0){++unequal;if(first<0)first=i;}
        maximum=std::max(maximum,std::abs(double(expected[k])-output[k]));
    }
    writeRaw(prefix+".input.f32",context.stimulus);writeRaw(prefix+".output.f32",output);writeRaw(prefix+".expected-delayed-dry.f32",expected);
    NSString* candidate=(__bridge NSString*)CFBundleGetValueForInfoDictionaryKey(unit.bundle,CFSTR("SattariCandidateID"));
    NSString* version=(__bridge NSString*)CFBundleGetValueForInfoDictionaryKey(unit.bundle,CFSTR("CFBundleShortVersionString"));
    NSMutableDictionary* report=[@{@"scope":@"Exact-factory AU signed-timeline host-bypass diagnostic; no device/DAW/deadline claim",
        @"candidateId":candidate?:@"",@"productVersion":version?:@"",@"subtype":entry[@"subtype"],@"factoryFunction":entry[@"factoryFunction"],
        @"sampleRate":@(rate),@"block":@(block),@"channels":@2,@"frames":@(frames),@"projectStart":@(start),@"projectEndExclusive":@(start+frames+(mode=="seek"?16384:0)),
        @"mode":[NSString stringWithUTF8String:mode.c_str()],@"clockPath":[NSString stringWithUTF8String:clockPath.c_str()],@"offlineRender":@(offline!=0),@"resetAtInputFrame":@(resetAt),
        @"latencySamples":@(latency),@"hostBypass":@YES,@"bypassReadback":@1,@"transportCalls":@(context.transportCalls),@"inputCalls":@(context.inputCalls),
        @"exactDelayedDry":@(unequal==0),@"unequalSamples":@(unequal),@"firstUnequalFrame":@(first),@"maxAbsError":@(maximum),@"finite":@YES} mutableCopy];
#if defined(__aarch64__)
    report[@"architecture"]=@"arm64";
#else
    report[@"architecture"]=@"x86_64";
#endif
    NSError* error=nil;NSData* json=[NSJSONSerialization dataWithJSONObject:report options:NSJSONWritingPrettyPrinted error:&error];
    require(json&&[json writeToFile:[NSString stringWithUTF8String:(prefix+".json").c_str()] atomically:YES],"metadata write");
    std::printf("DIAGNOSTIC exactDelayedDry=%d firstUnequalFrame=%d latency=%d path=%s\n",unequal==0,first,latency,clockPath.c_str());
    return 0;
  }catch(const std::exception& e){std::fprintf(stderr,"HOST FAILURE: %s\n",e.what());return 2;}
 }
}
