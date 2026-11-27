#include "PluginProcessor.h"
#include "AllocationAuditControls.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <stdexcept>

namespace
{
using Processor = SattariAutoPitchAudioProcessor;
void set (Processor& p,const char* id,float value)
{
    auto* parameter=p.parameters().getParameter(id);
    if(parameter==nullptr) throw std::runtime_error(std::string("missing parameter: ")+id);
    parameter->setValueNotifyingHost(parameter->convertTo0to1(value));
}
void drain (Processor& p) { ((juce::AsyncUpdater&)p).handleUpdateNowIfNeeded(); }
void add (AllocationSnapshot& total,const AllocationSnapshot& part)
{
    total.allocations+=part.allocations;total.frees+=part.frees;total.nonNullFrees+=part.nonNullFrees;
    for(std::size_t i=0;i<(std::size_t)AllocationAPI::count;++i)total.api[i]+=part.api[i];
}
const char* modes[] { "Studio", "Extreme", "Ultra", "Range", "Transpose" };
int failures=0,checks=0,midiIntegrityChecks=0,midiSemanticsChecks=0;
void result (const char* label,const AllocationSnapshot& counts)
{
    const bool pass=counts.allocations==0;
    ++checks;if(!pass)++failures;
    std::printf("%s ",pass?"PASS":"FAIL");
    sattari_allocation_audit_print(label,&counts);
}
void run (int mode,double rate)
{
    Processor p;
    p.setNonRealtime(false);
    p.setRateAndBufferSizeDetails(rate,512);
    set(p,"autoKey",0);set(p,"neuralPitch",0);set(p,"humanize",0);
    set(p,"midiTarget",1);set(p,"scaleMode",2);set(p,"speed",1);set(p,"doNoHarm",0);
    set(p,"liveMode",mode>=1&&mode<=3?1.0f:0.0f);
    set(p,"extremeLive",mode==1?1.0f:0.0f);
    set(p,"liveProfile",mode==3?1.0f:0.0f);
    set(p,"xposeSemis",-12);set(p,"xposeMode",mode==4?1.0f:0.0f);
    p.prepareToPlay(rate,512);drain(p);
    juce::AudioBuffer<float> audio(std::max(p.getTotalNumInputChannels(),p.getTotalNumOutputChannels()),512);
    juce::MidiBuffer midi;midi.ensureSize(4096);
    double phase=0.0;
    auto fill=[&](int n,bool withMidi)
    {
        audio.setSize(audio.getNumChannels(),n,false,false,true);
        for(int i=0;i<n;++i)
        {
            const float value=(float)(.18*std::sin(phase)+.04*std::sin(2*phase));
            phase+=juce::MathConstants<double>::twoPi*442.0/rate;
            for(int ch=0;ch<audio.getNumChannels();++ch)audio.setSample(ch,i,value);
        }
        midi.clear();
        if(withMidi && n>110)
        {
            midi.addEvent(juce::MidiMessage::noteOn(1,72,(juce::uint8)100),17);
            midi.addEvent(juce::MidiMessage::noteOff(1,72),65);
            midi.addEvent(juce::MidiMessage::noteOn(1,69,(juce::uint8)100),109);
        }
    };
    auto callback=[&](bool measured,bool bypass=false)
    {
        AllocationSnapshot counts;
        if(measured)sattari_allocation_audit_begin();
        if(bypass)p.processBlockBypassed(audio,midi);else p.processBlock(audio,midi);
        if(measured)sattari_allocation_audit_end(&counts);
        return counts;
    };
    auto label=[&](const char* stage)
    {
        char text[160];std::snprintf(text,sizeof(text),"mode=%s rate=%.0f stage=%s",modes[mode],rate,stage);
        return std::string(text);
    };
    fill(512,true);
    auto counts=callback(true);result(label("first-callback-midi").c_str(),counts);
    if(counts.allocations)sattari_allocation_audit_print_traces();
    // Keep the entire startup interval armed. FFT plans and other lazy state
    // may first be touched when a full analysis frame arrives, well after the
    // first host callback. An unmeasured warm-up would hide those allocations.
    AllocationSnapshot startup;bool startupTraced=false;
    for(int i=0;i<96;++i)
    {
        fill(512,false);counts=callback(true);add(startup,counts);
        if(counts.allocations&&!startupTraced){sattari_allocation_audit_print_traces();startupTraced=true;}
    }
    result(label("cold-start-through-first-analysis").c_str(),startup);
    for(const char* stage:{"steady","fragmented-midi","host-bypass"})
    {
        AllocationSnapshot total;bool traced=false;
        constexpr int sizes[]{7,257,31,127,512};
        for(int i=0;i<100;++i)
        {
            fill(sizes[i%5],std::strcmp(stage,"fragmented-midi")==0);
            counts=callback(true,std::strcmp(stage,"host-bypass")==0);
            add(total,counts);
            if(counts.allocations&&!traced){sattari_allocation_audit_print_traces();traced=true;}
        }
        result(label(stage).c_str(),total);
    }
    sattari_allocation_audit_begin();p.reset();sattari_allocation_audit_end(&counts);
    result(label("reset").c_str(),counts);
    if(counts.allocations)sattari_allocation_audit_print_traces();
    fill(512,true);counts=callback(true);result(label("after-reset-midi").c_str(),counts);
    if(counts.allocations)sattari_allocation_audit_print_traces();
    if(mode==4)
    {
        set(p,"xposeSemis",12);drain(p);
        AllocationSnapshot total;bool traced=false;
        for(int i=0;i<100;++i)
        {
            fill(512,false);counts=callback(true);add(total,counts);
            if(counts.allocations&&!traced){sattari_allocation_audit_print_traces();traced=true;}
        }
        result(label("transpose-ratio-change").c_str(),total);
        total={};traced=false;
        for(int i=0;i<100;++i)
        {
            // Both engine banks are prepared before the first measured
            // callback. Exercise every actual on/off bank transition here.
            set(p,"xposeMode",(float)(i%2));drain(p);
            fill(512,false);counts=callback(true);add(total,counts);
            if(counts.allocations&&!traced){sattari_allocation_audit_print_traces();traced=true;}
        }
        result(label("transpose-toggle").c_str(),total);
    }
    p.releaseResources();
}
std::uint64_t midiHash(const juce::MidiBuffer& midi)
{
    std::uint64_t hash=1469598103934665603ULL;
    auto byte=[&](unsigned value){hash^=(value&255U);hash*=1099511628211ULL;};
    for(const auto event:midi)
    {
        for(int shift=0;shift<32;shift+=8)byte((unsigned)event.samplePosition>>shift);
        for(int shift=0;shift<32;shift+=8)byte((unsigned)event.numBytes>>shift);
        for(int i=0;i<event.numBytes;++i)byte(event.data[i]);
    }
    return hash;
}
void midiStress(bool sysex)
{
    Processor p;p.setNonRealtime(false);p.setRateAndBufferSizeDetails(48000,512);
    set(p,"autoKey",0);set(p,"neuralPitch",0);set(p,"liveMode",1);set(p,"extremeLive",1);
    set(p,"midiTarget",1);set(p,"scaleMode",2);set(p,"speed",1);set(p,"humanize",0);set(p,"doNoHarm",0);
    p.prepareToPlay(48000,512);drain(p);
    juce::ValueTree learnState("State"),mappings("MidiLearn"),mapping("Map");
    mapping.setProperty("cc",123,nullptr);mapping.setProperty("p","speed",nullptr);
    mappings.appendChild(mapping,nullptr);learnState.appendChild(mappings,nullptr);
    p.midiLearn.loadFrom(learnState);p.midiLearn.armForParam("humanize");
    juce::AudioBuffer<float> audio(std::max(p.getTotalNumInputChannels(),p.getTotalNumOutputChannels()),128);
    juce::MidiBuffer midi;midi.ensureSize(250000);double phase=0;
    auto fill=[&]
    {
        for(int i=0;i<128;++i)
        {
            const float value=(float)(.2*std::sin(phase));phase+=juce::MathConstants<double>::twoPi*440/48000;
            for(int ch=0;ch<audio.getNumChannels();++ch)audio.setSample(ch,i,value);
        }
    };
    for(int i=0;i<64;++i){fill();p.processBlock(audio,midi);}
    const char* label=sysex?"adversarial-large-sysex":"adversarial-dense-notes";
    if(sysex)
    {
        std::vector<juce::uint8> message(60000,1);message.front()=0xf0;message.back()=0xf7;
        if(!midi.addEvent(message.data(),(int)message.size(),17))throw std::runtime_error("SysEx setup failed");
    }
    else
        for(int i=0;i<20000;++i)midi.addEvent(juce::MidiMessage::noteOn(1,48+i%36,(juce::uint8)100),17);
    const auto before=midiHash(midi);const auto count=midi.getNumEvents();
    fill();
    AllocationSnapshot counts;sattari_allocation_audit_begin();p.processBlock(audio,midi);sattari_allocation_audit_end(&counts);
    result(label,counts);if(counts.allocations)sattari_allocation_audit_print_traces();
    const bool unchanged=midi.getNumEvents()==count&&midiHash(midi)==before;
    ++midiIntegrityChecks;if(!unchanged)++failures;
    std::printf("%s MIDI preservation %s events=%d bytes-and-offsets-unchanged=%d\n",unchanged?"PASS":"FAIL",label,count,unchanged);
    ((juce::AsyncUpdater&)p.midiLearn).handleUpdateNowIfNeeded();
    const bool learnUnchanged=p.midiLearn.armedFor()=="humanize"&&p.midiLearn.ccForParam("speed")==123
        &&p.parameters().getRawParameterValue("speed")->load()==1.0f;
    ++midiSemanticsChecks;if(!learnUnchanged)++failures;
    std::printf("%s MIDI Learn armed parameter and CC123 mapping unchanged %s\n",learnUnchanged?"PASS":"FAIL",label);
    if(!sysex)
    {
        const auto cleared=p.getDebugFrame();
        const bool released=cleared.voiced&&std::abs(cleared.targetMidi-69.0)<.01;
        ++midiSemanticsChecks;if(!released)++failures;
        std::printf("%s MIDI overflow released held target target=%.3f voiced=%d\n",released?"PASS":"FAIL",cleared.targetMidi,cleared.voiced);
        midi.clear();midi.addEvent(juce::MidiMessage::noteOn(1,72,(juce::uint8)100),0);fill();
        sattari_allocation_audit_begin();p.processBlock(audio,midi);sattari_allocation_audit_end(&counts);
        result("adversarial-next-quantum",counts);if(counts.allocations)sattari_allocation_audit_print_traces();
        const auto next=p.getDebugFrame();const bool accepted=next.voiced&&std::abs(next.targetMidi-72.0)<.01;
        ++midiSemanticsChecks;if(!accepted)++failures;
        std::printf("%s MIDI next quantum accepts new note target=%.3f voiced=%d\n",accepted?"PASS":"FAIL",next.targetMidi,next.voiced);
    }
    p.releaseResources();
}
}
int main(int argc,char** argv)
{
    juce::ScopedJuceInitialiser_GUI juce;
    sattari_allocation_audit_prepare();
    if(!allocation_audit::positiveControls())
    {
        std::fprintf(stderr,"FAIL allocator positive controls: callback results NOT VERIFIED\n");return 2;
    }
    std::printf("SCOPE callback/reset thread only, AutoKey and Neural Pitch off; C/zone/typed allocation APIs and C++ new families. "
                "Counters are absolute; nested API calls are not summed as separate top-level allocations. "
                "Model workers, direct zone-vtable/private allocators, VM mappings and hardware deadlines are not measured.\n");
    AllocationSnapshot empty;sattari_allocation_audit_begin();sattari_allocation_audit_end(&empty);
    result("empty-scope-negative-control",empty);
    const bool stressOnly=argc>1&&std::strcmp(argv[1],"--midi-stress-only")==0;
    try
    {
        if(!stressOnly)for(double rate:{44100.0,48000.0,96000.0})for(int mode=0;mode<5;++mode)run(mode,rate);
        midiStress(true);midiStress(false);
    }
    catch(const std::exception& e){std::fprintf(stderr,"FAIL exception: %s\n",e.what());return 2;}
    std::printf("Allocation contract: %d zero-allocation gates, %d MIDI integrity checks, %d MIDI semantics checks, %d failures\n",checks,midiIntegrityChecks,midiSemanticsChecks,failures);
    return failures==0?0:1;
}
