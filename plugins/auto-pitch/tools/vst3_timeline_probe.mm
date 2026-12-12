// Direct exact-bundle VST3 signed-timeline/bypass contract; no install, device,
// actual DAW or timing claim. Build from the repository root:
// clang++ -std=c++17 -O2 -fobjc-arc \
//   -I third_party/JUCE/modules/juce_audio_processors_headless/format_types/VST3_SDK \
//   plugins/auto-pitch/tools/vst3_timeline_probe.mm -framework Cocoa \
//   -o /tmp/vst3-timeline-probe
// Run into a NEW output prefix (one fresh process per run):
// vst3-timeline-probe exact.vst3 prefix 96000 64 -8192 32768 continuous
// Repeat with start 0 and compare exact output/input/latency. The indexed input
// is identical regardless of the project clock. Optional seek/restart controls
// at input frame 16384 must reset the dry-delay origin; continuous mode must not.
// Exit 2 means host/API failure. Exit 0 means the diagnostic completed; inspect
// exactDelayedDry and independently compare raw output before declaring a pass.
#import <Cocoa/Cocoa.h>
#include <pluginterfaces/base/ipluginbase.h>
#include <pluginterfaces/base/ibstream.h>
#include <pluginterfaces/vst/ivstcomponent.h>
#include <pluginterfaces/vst/ivstaudioprocessor.h>
#include <pluginterfaces/vst/ivsteditcontroller.h>
#include <pluginterfaces/vst/ivsthostapplication.h>
#include <pluginterfaces/vst/ivstparameterchanges.h>
#include <pluginterfaces/vst/ivstprocesscontext.h>
#include <pluginterfaces/vst/vstspeaker.h>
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
using namespace Steinberg;
using namespace Steinberg::Vst;
static void require(bool condition,const char* text) { if(!condition) throw std::runtime_error(text); }
static bool same(const TUID a,const TUID b) { return std::memcmp(a,b,16)==0; }
static std::string title(const String128 text) {
    std::string result; for(int i=0;i<128&&text[i];++i) result+=text[i]<128?char(text[i]):'?'; return result;
}
// Stack-owned host interfaces outlive every component/controller/processing call.
#define REFS uint32 PLUGIN_API addRef() override {return ++refs;} uint32 PLUGIN_API release() override {return --refs;} uint32 refs=1
struct Host: IHostApplication,IComponentHandler {
    REFS;
    int32 restartFlags=0;
    tresult PLUGIN_API queryInterface(const TUID iid,void** obj) override {
        *obj=nullptr;
        if(same(iid,IHostApplication_iid)||same(iid,FUnknown_iid)) *obj=static_cast<IHostApplication*>(this);
        else if(same(iid,IComponentHandler_iid)) *obj=static_cast<IComponentHandler*>(this);
        if(*obj) {addRef();return kResultOk;} return kNoInterface;
    }
    tresult PLUGIN_API getName(String128 name) override {
        const char* s="Sattari signed-timeline diagnostic";std::fill(name,name+128,0);
        for(int i=0;s[i];++i)name[i]=s[i];return kResultOk;
    }
    tresult PLUGIN_API createInstance(TUID,TUID,void** obj) override {*obj=nullptr;return kNoInterface;}
    tresult PLUGIN_API beginEdit(ParamID) override{return kResultOk;}
    tresult PLUGIN_API performEdit(ParamID,ParamValue) override{return kResultOk;}
    tresult PLUGIN_API endEdit(ParamID) override{return kResultOk;}
    tresult PLUGIN_API restartComponent(int32 flags) override{restartFlags|=flags;return kResultOk;}
};
struct MemoryStream: IBStream {
    REFS;
    std::vector<char> bytes;int64 position=0;
    tresult PLUGIN_API queryInterface(const TUID iid,void** obj) override {
        *obj=nullptr;if(same(iid,IBStream_iid)||same(iid,FUnknown_iid)){*obj=this;addRef();return kResultOk;}return kNoInterface;
    }
    tresult PLUGIN_API read(void* dst,int32 n,int32* count) override {
        if(n<0)return kInvalidArgument;
        auto size=int32(std::min<int64>(n,std::max<int64>(0,int64(bytes.size())-position)));
        if(size)std::memcpy(dst,bytes.data()+position,size);position+=size;if(count)*count=size;
        return size==n?kResultOk:kResultFalse;
    }
    tresult PLUGIN_API write(void* src,int32 n,int32* count) override {
        if(n<0||position<0)return kInvalidArgument;
        bytes.resize(std::max<std::size_t>(bytes.size(),position+n));
        if(n)std::memcpy(bytes.data()+position,src,n);position+=n;if(count)*count=n;return kResultOk;
    }
    tresult PLUGIN_API seek(int64 n,int32 mode,int64* result) override {
        const int64 p=mode==kIBSeekSet?n:mode==kIBSeekCur?position+n:mode==kIBSeekEnd?int64(bytes.size())+n:-1;
        if(p<0)return kInvalidArgument;position=p;if(result)*result=p;return kResultOk;
    }
    tresult PLUGIN_API tell(int64* p) override {if(!p)return kInvalidArgument;*p=position;return kResultOk;}
};
struct Queue: IParamValueQueue {
    REFS;ParamID id=0;bool present=true;
    tresult PLUGIN_API queryInterface(const TUID iid,void** obj) override {
        *obj=nullptr;if(same(iid,IParamValueQueue_iid)||same(iid,FUnknown_iid)){*obj=this;addRef();return kResultOk;}return kNoInterface;
    }
    ParamID PLUGIN_API getParameterId() override{return id;}
    int32 PLUGIN_API getPointCount() override{return present?1:0;}
    tresult PLUGIN_API getPoint(int32 i,int32& sample,ParamValue& value) override {
        if(i!=0||!present)return kInvalidArgument;sample=0;value=1.0;return kResultOk;
    }
    tresult PLUGIN_API addPoint(int32,ParamValue,int32&) override{return kNotImplemented;}
};
struct Changes: IParameterChanges {
    REFS;Queue queue;
    tresult PLUGIN_API queryInterface(const TUID iid,void** obj) override {
        *obj=nullptr;if(same(iid,IParameterChanges_iid)||same(iid,FUnknown_iid)){*obj=this;addRef();return kResultOk;}return kNoInterface;
    }
    int32 PLUGIN_API getParameterCount() override{return queue.present?1:0;}
    IParamValueQueue* PLUGIN_API getParameterData(int32 i) override{return i==0&&queue.present?&queue:nullptr;}
    IParamValueQueue* PLUGIN_API addParameterData(const ParamID&,int32&) override{return nullptr;}
};
static void writeRaw(const std::string& path,const std::vector<float>& samples) {
    std::ofstream f(path,std::ios::binary);require(bool(f),"raw file open");
    f.write(reinterpret_cast<const char*>(samples.data()),samples.size()*sizeof(float));require(bool(f),"raw file write");
}
int main(int argc,char** argv) {
 @autoreleasepool {
  try {
    require(argc==7||argc==8,"usage: probe exact.vst3 output-prefix rate block timeline-start frames [continuous|seek|restart]");
    const std::string prefix=argv[2];const double rate=std::stod(argv[3]);const int block=std::stoi(argv[4]);
    const int64 start=std::stoll(argv[5]);const int frames=std::stoi(argv[6]);
    const std::string mode=argc==8?argv[7]:"continuous";
    require(mode=="continuous"||mode=="seek"||mode=="restart","timeline mode");
    const int resetAt=mode=="continuous"?-1:16384;
    require((rate==48000||rate==96000)&&(block==64||block==128)&&frames>=32768&&frames%block==0,"configuration");
    [NSApplication sharedApplication];
    NSURL* url=[NSURL fileURLWithPath:[NSString stringWithUTF8String:argv[1]] isDirectory:YES];
    CFBundleRef bundle=CFBundleCreate(kCFAllocatorDefault,(__bridge CFURLRef)url);
    require(bundle&&CFBundleLoadExecutable(bundle),"load exact bundle");
    auto entry=reinterpret_cast<bool(*)(CFBundleRef)>(CFBundleGetFunctionPointerForName(bundle,CFSTR("bundleEntry")));
    auto leave=reinterpret_cast<bool(*)()>(CFBundleGetFunctionPointerForName(bundle,CFSTR("bundleExit")));
    auto getFactory=reinterpret_cast<IPluginFactory*(*)()>(CFBundleGetFunctionPointerForName(bundle,CFSTR("GetPluginFactory")));
    require(entry&&leave&&getFactory&&entry(bundle),"direct bundle entry");
    IPluginFactory* factory=getFactory();require(factory,"factory");PClassInfo chosen{};int effects=0;
    for(int32 i=0;i<factory->countClasses();++i){PClassInfo p{};require(factory->getClassInfo(i,&p)==kResultOk,"class info");
      if(std::strcmp(p.category,"Audio Module Class")==0){chosen=p;++effects;}}
    require(effects==1,"one exact audio module class required");
    Host host;IComponent* component=nullptr;IAudioProcessor* processor=nullptr;IEditController* controller=nullptr;
    require(factory->createInstance(chosen.cid,IComponent_iid,reinterpret_cast<void**>(&component))==kResultOk&&component,"component creation");
    require(component->initialize(static_cast<IHostApplication*>(&host))==kResultOk,"component initialize");
    require(component->queryInterface(IAudioProcessor_iid,reinterpret_cast<void**>(&processor))==kResultOk&&processor,"processor interface");
    bool separate=component->queryInterface(IEditController_iid,reinterpret_cast<void**>(&controller))!=kResultOk;
    if(separate){TUID cid{};require(component->getControllerClassId(cid)==kResultOk,"controller class");
      require(factory->createInstance(cid,IEditController_iid,reinterpret_cast<void**>(&controller))==kResultOk&&controller,"controller creation");
      require(controller->initialize(static_cast<IHostApplication*>(&host))==kResultOk,"controller initialize");}
    require(controller->setComponentHandler(&host)==kResultOk,"component handler");
    IConnectionPoint* cp=nullptr;IConnectionPoint* ep=nullptr;
    if(separate){
      require(component->queryInterface(IConnectionPoint_iid,reinterpret_cast<void**>(&cp))==kResultOk&&cp,"component connection");
      require(controller->queryInterface(IConnectionPoint_iid,reinterpret_cast<void**>(&ep))==kResultOk&&ep,"controller connection");
      require(cp->connect(ep)==kResultOk&&ep->connect(cp)==kResultOk,"connect component/controller");}
    MemoryStream state;require(component->getState(&state)==kResultOk,"component state");
    state.position=0;require(controller->setComponentState(&state)==kResultOk,"controller state sync");
    Changes changes;std::string bypassTitle;int bypassCount=0;
    for(int32 i=0;i<controller->getParameterCount();++i){ParameterInfo p{};require(controller->getParameterInfo(i,p)==kResultOk,"parameter info");
      if(p.flags&ParameterInfo::kIsBypass){++bypassCount;changes.queue.id=p.id;bypassTitle=title(p.title);}}
    require(bypassCount==1,"exactly one kIsBypass parameter required");
    const int inputs=component->getBusCount(kAudio,kInput),outputs=component->getBusCount(kAudio,kOutput);
    require(inputs>=1&&inputs<=2&&outputs==1,"expected main stereo and optional sidechain");
    std::vector<SpeakerArrangement> inputLayout(inputs,SpeakerArr::kStereo),outputLayout(outputs,SpeakerArr::kStereo);
    require(processor->setBusArrangements(inputLayout.data(),inputs,outputLayout.data(),outputs)==kResultOk,"stereo bus arrangements");
    for(int32 i=0;i<inputs;++i)require(component->activateBus(kAudio,kInput,i,i==0)==kResultOk,"input activate");
    require(component->activateBus(kAudio,kOutput,0,true)==kResultOk,"output activate");
    ProcessSetup setup{kRealtime,kSample32,block,rate};require(processor->canProcessSampleSize(kSample32)==kResultOk,"float32 support");
    require(processor->setupProcessing(setup)==kResultOk,"processing setup");
    require(component->setActive(true)==kResultOk,"component active");
    require(processor->setProcessing(true)==kResultOk,"processing active");
    const uint32 latency=processor->getLatencySamples();require(latency>0&&latency<unsigned(frames-8192),"reasonable declared latency");
    std::vector<float> input(std::size_t(frames)*2),output(input.size());
    for(int i=0;i<frames;++i)for(int c=0;c<2;++c){
      const uint32 bits=uint32(i)*1664525u+uint32(c)*1013904223u+12345u;
      input[std::size_t(i)*2+c]=float(int32(bits&0xfffffu)-524288)/1048576.f;}
    input[0]=0.75f;input[1]=-0.625f;
    std::array<std::vector<float>,4> inBlock;std::array<std::vector<float>,2> outBlock;
    for(auto& v:inBlock)v.resize(block);for(auto& v:outBlock)v.resize(block);
    std::array<float*,4> inPointers{inBlock[0].data(),inBlock[1].data(),inBlock[2].data(),inBlock[3].data()};
    std::array<float*,2> outPointers{outBlock[0].data(),outBlock[1].data()};
    std::vector<AudioBusBuffers> ins(inputs);AudioBusBuffers outs{};
    for(int i=0;i<inputs;++i){ins[i].numChannels=2;ins[i].silenceFlags=i==0?0:3;ins[i].channelBuffers32=inPointers.data()+2*i;}
    outs.numChannels=2;outs.channelBuffers32=outPointers.data();
    ProcessContext context{};context.state=ProcessContext::kPlaying|ProcessContext::kTempoValid|ProcessContext::kTimeSigValid;
    context.sampleRate=rate;context.tempo=120;context.timeSigNumerator=4;context.timeSigDenominator=4;
    ProcessData data;data.processMode=kRealtime;data.symbolicSampleSize=kSample32;data.numSamples=block;
    data.numInputs=inputs;data.inputs=ins.data();data.numOutputs=1;data.outputs=&outs;
    data.inputParameterChanges=&changes;data.processContext=&context;
    std::ofstream clocks(prefix+".callbacks.csv");require(bool(clocks),"callback log open");clocks<<"input_frame,project_time_samples,frames,latency,bypass_point_count,lifecycle_restart\n";
    for(int at=0;at<frames;at+=block){
      const bool restart=mode=="restart"&&at==resetAt;
      if(restart){
        require(processor->setProcessing(false)==kResultOk,"lifecycle stop processing");
        require(component->setActive(false)==kResultOk,"lifecycle deactivate");
        require(component->setActive(true)==kResultOk,"lifecycle reactivate");
        require(processor->setProcessing(true)==kResultOk,"lifecycle resume processing");
      }
      context.projectTimeSamples=start+at+(mode=="seek"&&at>=resetAt?16384:0);
      for(int i=0;i<block;++i)for(int c=0;c<2;++c)inBlock[c][i]=input[std::size_t(at+i)*2+c];
      for(auto& v:outBlock)std::fill(v.begin(),v.end(),12345.f);outs.silenceFlags=0;
      changes.queue.present=at==0||restart;
      require(processor->process(data)==kResultOk,"process");
      require(processor->getLatencySamples()==latency,"latency changed midstream");
      for(int i=0;i<block;++i)for(int c=0;c<2;++c){float v=outBlock[c][i];require(std::isfinite(v),"finite output");output[std::size_t(at+i)*2+c]=v;}
      clocks<<at<<','<<context.projectTimeSamples<<','<<block<<','<<latency<<','<<(changes.queue.present?1:0)<<','<<restart<<'\n';
    }
    clocks.close();writeRaw(prefix+".input.f32",input);writeRaw(prefix+".output.f32",output);
    std::uint64_t unequal=0;int64 first=-1;double maxAbs=0;std::vector<float> expected(output.size());
    for(int i=0;i<frames;++i)for(int c=0;c<2;++c){auto k=std::size_t(i)*2+c;
      const int origin=resetAt>=0&&i>=resetAt?resetAt:0;
      expected[k]=i-origin<int(latency)?0.f:input[std::size_t(i-latency)*2+c];
      if(std::memcmp(&expected[k],&output[k],sizeof(float))!=0){++unequal;if(first<0)first=i;}
      maxAbs=std::max(maxAbs,std::fabs(double(expected[k])-output[k]));}
    writeRaw(prefix+".expected-delayed-dry.f32",expected);
    NSString* candidate=(__bridge NSString*)CFBundleGetValueForInfoDictionaryKey(bundle,CFSTR("SattariCandidateID"));
    NSString* version=(__bridge NSString*)CFBundleGetValueForInfoDictionaryKey(bundle,CFSTR("CFBundleShortVersionString"));
    NSMutableDictionary* report=[@{@"scope":@"Direct-factory VST3 signed-timeline host-bypass diagnostic; no device/DAW/deadline claim",@"candidateId":candidate?:@"",@"productVersion":version?:@"",
      @"productClass":[NSString stringWithUTF8String:chosen.name],@"sampleRate":@(rate),@"block":@(block),@"channels":@2,@"frames":@(frames),@"projectStart":@(start),@"projectEndExclusive":@(start+frames+(mode=="seek"?16384:0)),
      @"mode":[NSString stringWithUTF8String:mode.c_str()],@"resetAtInputFrame":@(resetAt),@"lifecycleReinitializations":@(mode=="restart"?1:0),
      @"latencySamples":@(latency),@"bypassParamId":@(changes.queue.id),@"bypassTitle":[NSString stringWithUTF8String:bypassTitle.c_str()],@"bypassFlagEnumerated":@YES,@"bypassQueueAtInputFrame":@0,
      @"exactDelayedDry":@(unequal==0),@"unequalSamples":@(unequal),@"firstUnequalFrame":@(first),@"maxAbsError":@(maxAbs),@"restartFlags":@(host.restartFlags),@"finite":@YES} mutableCopy];
#if defined(__aarch64__)
    report[@"architecture"]=@"arm64";
#else
    report[@"architecture"]=@"x86_64";
#endif
    NSError* error=nil;NSData* json=[NSJSONSerialization dataWithJSONObject:report options:NSJSONWritingPrettyPrinted error:&error];
    require(json&&[json writeToFile:[NSString stringWithUTF8String:(prefix+".json").c_str()] atomically:YES],"metadata write");
    require(processor->setProcessing(false)==kResultOk,"stop processing");require(component->setActive(false)==kResultOk,"deactivate");
    if(cp&&ep){cp->disconnect(ep);ep->disconnect(cp);cp->release();ep->release();}
    controller->setComponentHandler(nullptr);if(separate)controller->terminate();controller->release();
    processor->release();component->terminate();component->release();factory->release();leave();CFRelease(bundle);
    std::printf("DIAGNOSTIC exactDelayedDry=%d firstUnequalFrame=%lld latency=%u\n",unequal==0,(long long)first,latency);
    return 0; // Correctness assertions belong to the guarded pair driver; retain failing audio.
  }catch(const std::exception& e){std::fprintf(stderr,"HOST FAILURE: %s\n",e.what());return 2;}
 }
}
