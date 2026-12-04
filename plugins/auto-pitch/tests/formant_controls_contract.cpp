#include "PluginProcessor.h"
#include "PluginEditor.h"
#include <sattari_audio_core/SattariEditorRender.h>
#include <cmath>
#include <cstdio>
#include <memory>

namespace {
void set(SattariAutoPitchAudioProcessor& p,const char* id,float value) {
    auto* param=p.parameters().getParameter(id);
    param->setValueNotifyingHost(param->convertTo0to1(value));
}
juce::Component* find(juce::Component& root,const juce::String& id) {
    if(root.getComponentID()==id)return &root;
    for(auto* child:root.getChildren())if(auto* result=find(*child,id))return result;
    return nullptr;
}
PitchEditTimeline* timeline(juce::Component& root) {
    if(auto* t=dynamic_cast<PitchEditTimeline*>(&root))return t;
    for(auto* child:root.getChildren())if(auto* t=timeline(*child))return t;
    return nullptr;
}
template<class Ready> void serviceTimers(Ready ready) {
    // The linked production JUCE build deliberately excludes modal event loops.
    // The Timer thread starts asynchronously. Wait for the required UI state,
    // dispatching due callbacks on this message thread, with a bounded timeout.
    // This verifies state transitions, not GUI scheduling latency under load.
    const double start=juce::Time::getMillisecondCounterHiRes();
    int attempts=0;
    while(attempts<100&&!ready()) {
        juce::Thread::sleep(20);
        juce::Timer::callPendingTimersSynchronously();
        ++attempts;
    }
    std::printf("  UI timer wait_ms=%.3f attempts=%d timeout=%d\n",
        juce::Time::getMillisecondCounterHiRes()-start,attempts,!ready());
}
bool openAdvanced(juce::Component& root) {
    if(auto* b=dynamic_cast<juce::Button*>(&root);b&&b->getButtonText().contains("ADVANCED")) {
        b->setToggleState(true,juce::dontSendNotification);
        if(b->onClick)b->onClick();return true;
    }
    for(auto* child:root.getChildren())if(openAdvanced(*child))return true;
    return false;
}
bool check(juce::Component& editor,bool active) {
    bool pass=true;
    for(const char* id:{"formantPreserve","formantShift","throat","objectFormant"}) {
        auto* c=find(editor,id);
        pass &= c && c->isEnabled()==active && std::abs(c->getAlpha()-(active?1.f:.4f))<1e-6f;
        auto* tooltip=dynamic_cast<juce::TooltipClient*>(c);
        pass &= tooltip && tooltip->getTooltip().contains("Studio");
        if(!active)pass &= tooltip && tooltip->getTooltip().contains("Saved settings are retained");
    }
    return pass;
}
}
int main(int argc,char** argv) {
    juce::ScopedJuceInitialiser_GUI juce;
    SattariAutoPitchAudioProcessor p;
    set(p,"enableCorrection",1);set(p,"liveMode",0);set(p,"polyphonic",0);set(p,"xposeMode",0);
    set(p,"formantPreserve",1);set(p,"formantShift",3);set(p,"throat",1.3f);
    auto state=p.parameters().copyState();
    juce::ValueTree edits("PitchEdits"), note("Note");
    note.setProperty("id",(juce::int64)1,nullptr);note.setProperty("start",0.,nullptr);
    note.setProperty("end",1.,nullptr);note.setProperty("formant",4.,nullptr);
    edits.appendChild(note,nullptr);state.appendChild(edits,nullptr);
    juce::MemoryBlock data;juce::AudioProcessor::copyXmlToBinary(*state.createXml(),data);
    p.setStateInformation(data.getData(),(int)data.getSize());
    std::unique_ptr<juce::AudioProcessorEditor> editor(p.createEditor());
    auto* t=timeline(*editor);if(!t||!t->onSelectionChanged)return 2;
    t->onSelectionChanged(1);
    if(argc>1) {editor->setSize(1120,820);openAdvanced(*editor);}
    int failures=0,checks=0;
    auto verify=[&](bool active,const char* label) {
        const auto saved=p.getPitchEdits();
        const bool unchanged=std::abs(p.parameters().getRawParameterValue("formantShift")->load()-3)<1e-6
            &&std::abs(p.parameters().getRawParameterValue("throat")->load()-1.3f)<1e-6
            &&p.parameters().getRawParameterValue("formantPreserve")->load()>.5f
            &&saved.size()==1&&saved[0].formantSemitones==4.f;
        const bool ok=check(*editor,active)&&unchanged;
        ++checks;failures+=!ok;std::printf("%s %s enabled=%d saved-values=%d\n",ok?"PASS":"FAIL",label,active,unchanged);
        if(!ok)for(const char* id:{"formantPreserve","formantShift","throat","objectFormant"}) {
            auto* c=find(*editor,id);auto* tip=dynamic_cast<juce::TooltipClient*>(c);
            std::printf("  %s present=%d enabled=%d alpha=%g tooltip=%s\n",id,c!=nullptr,
                c&&c->isEnabled(),c?c->getAlpha():-1.,tip?tip->getTooltip().toRawUTF8():"missing");
        }
        if(argc>1) {
            const auto file=juce::File(juce::String(argv[1])).getChildFile(
                juce::String(checks)+"-"+juce::String(active?"studio":"disabled")+".png");
            if(!sattari::test::renderComponentToPng(*editor,file))++failures;
        }
    };
    verify(true,"Studio initial editor and selected note");
    for(const char* mode:{"liveMode","polyphonic","xposeMode","enableCorrection"}) {
        const bool correction=juce::String(mode)=="enableCorrection";
        set(p,mode,correction?0.f:1.f);
        serviceTimers([&]{return check(*editor,false);});
        // Re-selecting a note must not re-enable an unsupported formant control.
        t->onSelectionChanged(1);
        verify(false,mode);
        set(p,mode,correction?1.f:0.f);
        serviceTimers([&]{return check(*editor,true);});
        verify(true,"Studio restored without losing saved values");
    }
    std::printf("Formant controls: %d checks, %d failures\n",checks,failures);return failures?1:0;
}
