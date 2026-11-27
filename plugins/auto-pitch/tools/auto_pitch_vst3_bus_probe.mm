// Direct-path VST3 interface and render contract, independent of JUCE hosting wrappers.
// Build with -I path/to/VST3_SDK, -framework Cocoa, -fobjc-arc, C++17.
// Checks actual buses, held MIDI targeting, stereo identity and callback partitioning.
// Does not claim DAW project/routing or physical audio-device coverage.
#import <Cocoa/Cocoa.h>
#include "pluginterfaces/base/ipluginbase.h"
#include "pluginterfaces/vst/ivstcomponent.h"
#include "pluginterfaces/vst/ivstaudioprocessor.h"
#include "pluginterfaces/vst/ivsteditcontroller.h"
#include "pluginterfaces/vst/ivstparameterchanges.h"
#include "pluginterfaces/vst/ivstevents.h"
#include "pluginterfaces/vst/ivstmessage.h"
#include "pluginterfaces/vst/ivstprocesscontext.h"
#include "pluginterfaces/vst/vstspeaker.h"
#include <dlfcn.h>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <vector>
#include <map>
#include <memory>
#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <string>
using namespace Steinberg;
using namespace Steinberg::Vst;
namespace {
const TUID componentID=INLINE_UID(0xE831FF31,0xF2D54301,0x928EBBEE,0x25697802);
const TUID processorID=INLINE_UID(0x42043F99,0xB7DA453C,0xA569E79D,0x9AAEC33D);
const TUID controllerID=INLINE_UID(0xDCD7BBE3,0x7742448D,0xA874AACC,0x979C759E);
const TUID connectionID=INLINE_UID(0x70A4156F,0x6E6E4026,0x989148BF,0xAA60D8D1);
const TUID unknownID=INLINE_UID(0,0,0xC0000000,0x00000046);
const TUID queueID=INLINE_UID(0x01263A18,0xED074F6F,0x98C9D356,0x4686F9BA);
const TUID changesID=INLINE_UID(0xA4779663,0x0BB64A56,0xB44384A8,0x466FEB9D);
const TUID eventsID=INLINE_UID(0x3A2C4214,0x346349FE,0xB2C4F397,0xB9695A44);
void require(tresult r,const char* message){if(r!=kResultOk)throw std::runtime_error(std::string(message)+" result="+std::to_string(r));}
std::string text(const TChar* chars) {size_t n=0;while(n<128&&chars[n])++n;NSString* s=[[NSString alloc]initWithCharacters:reinterpret_cast<const unichar*>(chars) length:n];return s.UTF8String;}
// Process-scoped host-owned interface objects. No plugin may retain them beyond process().
template<class Interface>struct HostObject:Interface {
    const char* iid;uint32 references=1;
    explicit HostObject(const char* id):iid(id){}
    tresult PLUGIN_API queryInterface(const TUID id,void** object)override {if(!object)return kInvalidArgument;*object=nullptr;if(!std::memcmp(id,iid,16)||!std::memcmp(id,unknownID,16)){*object=static_cast<Interface*>(this);addRef();return kResultOk;}return kNoInterface;}
    uint32 PLUGIN_API addRef()override{return ++references;}
    uint32 PLUGIN_API release()override{return --references;}
};
struct Queue:HostObject<IParamValueQueue> {
    ParamID id;std::vector<std::pair<int32,ParamValue>> points;
    explicit Queue(ParamID p):HostObject(queueID),id(p){}
    ParamID PLUGIN_API getParameterId()override{return id;}
    int32 PLUGIN_API getPointCount()override{return int32(points.size());}
    tresult PLUGIN_API getPoint(int32 index,int32& offset,ParamValue& value)override{if(index<0||size_t(index)>=points.size())return kInvalidArgument;offset=points[size_t(index)].first;value=points[size_t(index)].second;return kResultOk;}
    tresult PLUGIN_API addPoint(int32 offset,ParamValue value,int32& index)override{index=int32(points.size());points.emplace_back(offset,value);return kResultOk;}
};
struct Changes:HostObject<IParameterChanges> {
    std::vector<std::unique_ptr<Queue>> queues;Changes():HostObject(changesID){}
    int32 PLUGIN_API getParameterCount()override{return int32(queues.size());}
    IParamValueQueue* PLUGIN_API getParameterData(int32 index)override{return index<0||size_t(index)>=queues.size()?nullptr:queues[size_t(index)].get();}
    IParamValueQueue* PLUGIN_API addParameterData(const ParamID& id,int32& index)override{for(size_t i=0;i<queues.size();++i)if(queues[i]->id==id){index=int32(i);return queues[i].get();}index=int32(queues.size());queues.push_back(std::make_unique<Queue>(id));return queues.back().get();}
    void set(ParamID id,double value){int32 index;auto* q=addParameterData(id,index);q->addPoint(0,value,index);}
};
struct Events:HostObject<IEventList> {
    std::vector<Event> events;Events():HostObject(eventsID){}
    int32 PLUGIN_API getEventCount()override{return int32(events.size());}
    tresult PLUGIN_API getEvent(int32 index,Event& event)override{if(index<0||size_t(index)>=events.size())return kInvalidArgument;event=events[size_t(index)];return kResultOk;}
    tresult PLUGIN_API addEvent(Event& event)override{events.push_back(event);return kResultOk;}
};
struct Instance {
    IComponent* component=nullptr;IAudioProcessor* processor=nullptr;IEditController* controller=nullptr;
    IConnectionPoint* componentConnection=nullptr;IConnectionPoint* controllerConnection=nullptr;bool active=false,processing=false;
    std::map<std::string,ParameterInfo> params;
    Instance(IPluginFactory* factory,const TUID cid) {
        require(factory->createInstance(cid,componentID,reinterpret_cast<void**>(&component)),"create component");require(component->initialize(nullptr),"initialise component");
        require(component->queryInterface(processorID,reinterpret_cast<void**>(&processor)),"query processor");TUID editID={};require(component->getControllerClassId(editID),"controller class");
        require(factory->createInstance(editID,controllerID,reinterpret_cast<void**>(&controller)),"create controller");require(controller->initialize(nullptr),"initialise controller");
        require(component->queryInterface(connectionID,reinterpret_cast<void**>(&componentConnection)),"component connection");require(controller->queryInterface(connectionID,reinterpret_cast<void**>(&controllerConnection)),"controller connection");
        require(componentConnection->connect(controllerConnection),"connect component");require(controllerConnection->connect(componentConnection),"connect controller");
        for(int32 i=0;i<controller->getParameterCount();++i){ParameterInfo p={};require(controller->getParameterInfo(i,p),"parameter info");params.emplace(text(p.title),p);}
    }
    ~Instance(){if(processing)processor->setProcessing(false);if(active)component->setActive(false);if(controllerConnection&&componentConnection){controllerConnection->disconnect(componentConnection);componentConnection->disconnect(controllerConnection);}if(controllerConnection)controllerConnection->release();if(componentConnection)componentConnection->release();if(controller){controller->terminate();controller->release();}if(processor)processor->release();if(component){component->terminate();component->release();}}
    ParameterInfo parameter(const std::string& name)const{auto i=params.find(name);if(i!=params.end())return i->second;std::vector<ParameterInfo> matches;for(const auto& p:params)if(p.first.rfind(name,0)==0)matches.push_back(p.second);if(matches.size()!=1)throw std::runtime_error("missing/ambiguous VST3 parameter: "+name);return matches.front();}
};
struct Render {std::vector<float> left,right;double maxLR=0,maxAbs=0,hz=0;uint32 latency=0;};
Render render(IPluginFactory* factory,const TUID cid,int profile,int block,double rate,bool midi,bool stepped=false) {
    Instance i(factory,cid);Changes changes;
    auto set=[&](const char* name,double normalized){const auto p=i.parameter(name);require(i.controller->setParamNormalized(p.id,normalized),name);changes.set(p.id,normalized);};
    set("Live Mode",profile>0);set("Extreme Live",profile==1);set("Live Profile",profile==3?1:0);
    set("Key Root",0);const auto scale=i.parameter("Scale Mode");if(scale.stepCount<=0)throw std::runtime_error("Scale Mode must be discrete");set("Scale Mode",2./scale.stepCount);
    set("AutoKey Follow",0);set("Follow Song Key",0);set("Amount",1);set("Speed",1);set("Do No Harm",0);set("Preserve Vibrato",0);set("Humanize",0);set("Formant Preserve",0);set("Target Notes from MIDI",midi);
    const int32 inCount=i.component->getBusCount(kAudio,kInput),outCount=i.component->getBusCount(kAudio,kOutput);
    std::vector<SpeakerArrangement> inputArr(size_t(inCount),SpeakerArr::kEmpty),outputArr(size_t(outCount),SpeakerArr::kEmpty);inputArr[0]=SpeakerArr::kStereo;outputArr[0]=SpeakerArr::kStereo;
    require(i.processor->setBusArrangements(inputArr.data(),inCount,outputArr.data(),outCount),"stereo bus arrangements");
    for(int32 b=0;b<inCount;++b)require(i.component->activateBus(kAudio,kInput,b,b==0),"activate audio input");
    for(int32 b=0;b<outCount;++b)require(i.component->activateBus(kAudio,kOutput,b,b==0),"activate audio output");
    if(i.component->getBusCount(kEvent,kInput)>0)require(i.component->activateBus(kEvent,kInput,0,true),"activate event input");
    ProcessSetup setup={kRealtime,kSample32,1024,rate};require(i.processor->setupProcessing(setup),"setup processing");require(i.component->setActive(true),"activate component");i.active=true;require(i.processor->setProcessing(true),"start processing");i.processing=true;
    CFRunLoopRunInMode(kCFRunLoopDefaultMode,.005,false);
    std::vector<float> inputL(1024),inputR(1024),outputL(1024),outputR(1024);float* inputPointers[2]={inputL.data(),inputR.data()};float* outputPointers[2]={outputL.data(),outputR.data()};float* emptyPointers[2]={nullptr,nullptr};
    std::vector<AudioBusBuffers> inputBuffers(static_cast<size_t>(inCount));
    std::vector<AudioBusBuffers> outputBuffers(static_cast<size_t>(outCount));
    for(int32 b=0;b<inCount;++b){inputBuffers[size_t(b)].numChannels=b==0?2:0;inputBuffers[size_t(b)].channelBuffers32=b==0?inputPointers:emptyPointers;}
    for(int32 b=0;b<outCount;++b){outputBuffers[size_t(b)].numChannels=b==0?2:0;outputBuffers[size_t(b)].channelBuffers32=b==0?outputPointers:emptyPointers;}
    Render result;result.latency=i.processor->getLatencySamples();const int total=int(rate*3.2);result.left.reserve(size_t(total));result.right.reserve(size_t(total));double phase=0;
    for(int pos=0;pos<total;pos+=block){const int n=std::min(block,total-pos);for(int s=0;s<n;++s){const double t=(pos+s)/rate;const double hz=stepped?440*std::pow(2.,((int(t/.43)%5)-2)*.37/12.):440;phase+=6.283185307179586*hz/rate;inputL[size_t(s)]=inputR[size_t(s)]=float(.18*(std::sin(phase)+(stepped?.3*std::sin(2*phase):0)));}
        Events events;if(midi&&pos==0){Event event={};event.type=Event::kNoteOnEvent;event.busIndex=0;event.sampleOffset=0;event.noteOn.channel=0;event.noteOn.pitch=72;event.noteOn.velocity=.8f;event.noteOn.noteId=1;events.addEvent(event);}
        ProcessContext context={};context.state=ProcessContext::kPlaying|ProcessContext::kTempoValid|ProcessContext::kTimeSigValid|ProcessContext::kProjectTimeMusicValid;context.sampleRate=rate;context.projectTimeSamples=pos;context.projectTimeMusic=2*pos/rate;context.tempo=120;context.timeSigNumerator=4;context.timeSigDenominator=4;
        ProcessData data;data.processMode=kRealtime;data.symbolicSampleSize=kSample32;data.numSamples=n;data.numInputs=inCount;data.numOutputs=outCount;data.inputs=inputBuffers.data();data.outputs=outputBuffers.data();data.inputEvents=&events;data.inputParameterChanges=pos==0?&changes:nullptr;data.processContext=&context;
        require(i.processor->process(data),"VST3 process");
        for(int s=0;s<n;++s){const float l=outputL[size_t(s)],r=outputR[size_t(s)];if(!std::isfinite(l)||!std::isfinite(r))throw std::runtime_error("nonfinite VST3 output");result.left.push_back(l);result.right.push_back(r);result.maxLR=std::max(result.maxLR,std::abs(double(l-r)));result.maxAbs=std::max({result.maxAbs,std::abs(double(l)),std::abs(double(r))});}
    }
    double first=-1,last=-1;int crossings=0;for(size_t s=result.left.size()-size_t(rate);s<result.left.size();++s)if(result.left[s-1]<=0&&result.left[s]>0){const double x=s-1+(-double(result.left[s-1]))/(result.left[s]-result.left[s-1]);if(first<0)first=x;last=x;++crossings;}result.hz=crossings>1?(crossings-1)*rate/(last-first):0;
    return result;
}
}
int main(int argc,char** argv) {
    @autoreleasepool { [NSApplication sharedApplication];
        try {
            if(argc<2||argc>3||(argc==3&&std::strcmp(argv[2],"full")&&std::strcmp(argv[2],"inspect")))throw std::runtime_error("Usage: vst3-bus-probe /absolute/plugin.vst3 [full|inspect]");
            NSString* path=[NSString stringWithUTF8String:argv[1]];
            NSDictionary* plist=[NSDictionary dictionaryWithContentsOfFile:[path stringByAppendingPathComponent:@"Contents/Info.plist"]];
            if(!plist)throw std::runtime_error("bundle plist missing");
            NSString* executable=[path stringByAppendingPathComponent:[@"Contents/MacOS" stringByAppendingPathComponent:plist[@"CFBundleExecutable"]]];
            void* module=dlopen(executable.fileSystemRepresentation,RTLD_NOW|RTLD_LOCAL);if(!module)throw std::runtime_error(dlerror());
            auto enter=reinterpret_cast<bool(*)(CFBundleRef)>(dlsym(module,"bundleEntry"));
            auto leave=reinterpret_cast<bool(*)()>(dlsym(module,"bundleExit"));
            auto get=reinterpret_cast<IPluginFactory*(*)()>(dlsym(module,"GetPluginFactory"));
            if(!enter||!leave||!get)throw std::runtime_error("missing VST3 module entry points");
            Dl_info origin={};if(!dladdr(reinterpret_cast<void*>(get),&origin))throw std::runtime_error("factory origin missing");
            char actual[PATH_MAX],expected[PATH_MAX];if(!realpath(origin.dli_fname,actual)||!realpath(executable.fileSystemRepresentation,expected)||std::strcmp(actual,expected))throw std::runtime_error("wrong VST3 factory origin");
            NSURL* url=[NSURL fileURLWithPath:path];CFBundleRef bundle=CFBundleCreate(nullptr,(__bridge CFURLRef)url);
            if(!bundle||!enter(bundle))throw std::runtime_error("VST3 bundleEntry failed");
            IPluginFactory* factory=get();if(!factory)throw std::runtime_error("null VST3 factory");
            std::printf("ORIGIN factory=%s\n",actual);
            int examined=0,failures=0;
            for(int32 i=0;i<factory->countClasses();++i) {
                PClassInfo info={};if(factory->getClassInfo(i,&info)!=kResultOk)throw std::runtime_error("getClassInfo failed");
                if(std::strcmp(info.category,"Audio Module Class"))continue;
                IComponent* component=nullptr;
                if(factory->createInstance(info.cid,componentID,reinterpret_cast<void**>(&component))!=kResultOk||!component)throw std::runtime_error("create IComponent failed");
                if(component->initialize(nullptr)!=kResultOk)throw std::runtime_error("component initialize failed");
                const auto audioIn=component->getBusCount(kAudio,kInput),audioOut=component->getBusCount(kAudio,kOutput),eventIn=component->getBusCount(kEvent,kInput);
                const bool pass=audioIn>=1&&audioOut>=1&&eventIn>=1;++examined;if(!pass)++failures;
                std::printf("%s VST3 buses class=%s audio_inputs=%d audio_outputs=%d event_inputs=%d\n",pass?"PASS":"FAIL",info.name,audioIn,audioOut,eventIn);
                for(const MediaType media:{kAudio,kEvent})for(const BusDirection direction:{kInput,kOutput})for(int32 b=0;b<component->getBusCount(media,direction);++b) {
                    BusInfo bus={};if(component->getBusInfo(media,direction,b,bus)!=kResultOk)throw std::runtime_error("getBusInfo failed");
                    size_t length=0;while(length<128&&bus.name[length])++length;
                    NSString* name=[[NSString alloc]initWithCharacters:reinterpret_cast<const unichar*>(bus.name) length:length];
                    std::printf("BUS media=%d direction=%d index=%d channels=%d flags=%u name=%s\n",media,direction,b,bus.channelCount,bus.flags,name.UTF8String);
                }
                component->terminate();component->release();
                if(argc==3&&std::strcmp(argv[2],"inspect")==0)continue;
                const std::vector<double> rates=argc==3?std::vector<double>{44100,48000,96000}:std::vector<double>{48000};
                for(double rate:rates)for(int profile=0;profile<4;++profile){
                    const auto a=render(factory,info.cid,profile,512,rate,true);const double cents=a.hz>0?1200*std::log2(a.hz/523.251130601):INFINITY;
                    const auto check=[&](bool ok,const char* name){++examined;if(!ok)++failures;std::printf("%s VST3 %s profile=%d rate=%.0f latency=%u hz=%.9f cents=%.6f maxLR=%.9g peak=%.9g\n",ok?"PASS":"FAIL",name,profile,rate,a.latency,a.hz,cents,a.maxLR,a.maxAbs);std::fflush(stdout);};
                    check(a.maxAbs>.01,"nonzero-render");check(eventIn>=1&&std::abs(cents)<20,"held-C5-target");check(a.maxLR==0,"MIDI-stereo-identity");
                    const auto b=render(factory,info.cid,profile,127,rate,true);double difference=0;for(size_t s=0;s<a.left.size();++s)difference=std::max({difference,std::abs(double(a.left[s]-b.left[s])),std::abs(double(a.right[s]-b.right[s]))});std::printf("VST3_PARTITION profile=%d rate=%.0f peak_difference=%.9g\n",profile,rate,difference);check(a.left==b.left&&a.right==b.right,"MIDI-callback-partition");
                    const auto stepped=render(factory,info.cid,profile,512,rate,false,true);std::printf("VST3_STEPPED profile=%d rate=%.0f maxLR=%.9g\n",profile,rate,stepped.maxLR);check(stepped.maxLR==0,"changing-ratio-stereo-identity");
                }
            }
            factory->release();leave();CFRelease(bundle);
            if(examined==0)throw std::runtime_error("no audio processor class found");
            std::printf("SUMMARY checks=%d failures=%d\n",examined,failures);return failures?1:0;
        }catch(const std::exception& e){std::fprintf(stderr,"ERROR %s\n",e.what());return 2;}
    }
}
