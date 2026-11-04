#include "MainPluginProcessor.h"
#include "MobilePluginEditor.h"
#include "MobileArrangement.h"
#include "MobileLibrary.h"
#include <cstdlib>
#include <iostream>

namespace {
void pump(int ms){juce::MessageManager::getInstance()->runDispatchLoopUntil(ms);}
juce::Component* find(juce::Component& c,const juce::String& name)
{
    if(!c.isVisible())return nullptr;
    if(c.getName()==name||c.getTitle()==name)return &c;
    for(auto* child:c.getChildren())if(auto* found=find(*child,name))return found;
    return nullptr;
}
bool reachable(juce::Component& root,const juce::String& name)
{
    auto* c=find(root,name);if(!c)return false;
    auto visible=c->getLocalBounds();
    for(auto* parent=c->getParentComponent();parent;parent=parent->getParentComponent())
        visible=visible.getIntersection(c->getLocalArea(parent,parent->getLocalBounds()));
    return visible.getWidth()>=44&&visible.getHeight()>=44;
}
bool click(juce::Component& root,const juce::String& name)
{
    auto* c=dynamic_cast<juce::Button*>(find(root,name));
    if(!c||!c->isEnabled()||!reachable(root,name))return false;
    c->triggerClick();pump(80);return true;
}
}
int main()
{
    juce::ScopedJuceInitialiser_GUI gui;int checks=0,failures=0;
    auto check=[&](bool ok,const char* message){++checks;if(!ok){++failures;std::cerr<<"FAIL "<<message<<"\n";}};
    const auto root=juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("stemdeck-layout-"+juce::Uuid().toString());
    root.createDirectory();setenv("STEMDECK_MOBILE_DATA_DIR",root.getFullPathName().toRawUTF8(),1);
    {
        MainPluginProcessor processor;processor.prepareToPlay(48000,128);
        MobilePluginEditor editor(processor);editor.setVisible(true);
        for(const auto size:std::array<juce::Point<int>,3>{{{320,568},{390,844},{430,932}}})
        {
            setenv("STEMDECK_PREVIEW_SAFE_TOP",size.x==320?"20":"59",1);
            setenv("STEMDECK_PREVIEW_SAFE_BOTTOM",size.x==320?"0":"34",1);
            editor.setSize(size.x,size.y);editor.setStudioModeForPreview(0);pump(80);
            check(reachable(editor,"Record voice"),"voice record stays reachable without scrolling");
            editor.setStudioModeForPreview(1);
            check(reachable(editor,"Perform")&&reachable(editor,"Edit")&&reachable(editor,"Mix"),"shared musical mode tabs have 44-point targets");
            for(int slot=0;slot<4;++slot)
            {
                const auto name="Source "+juce::String::charToString((juce::juce_wchar)('A'+slot));
                check(reachable(editor,name),"all four source selectors stay visible without shrinking full decks");
                check(click(editor,name),"source selection works through its real button");
            }
            check(reachable(editor,"Play or pause session"),"one persistent session transport stays reachable");
            check(click(editor,"Mix"),"open shared Mix surface");
            check(reachable(editor,"Master")||reachable(editor,"Studio tools and audio settings"),"master routing remains available through a full-size mixer or compact tools control");
            check(click(editor,"Perform"),"return to focused Perform surface");
            check(reachable(editor,"Launch"),"focused source launch stays reachable without scrolling even on a small phone");
            check(reachable(editor,"Crossfader between A and B"),"crossfader stays reachable");
            check(reachable(editor,"Record set"),"live set record stays reachable");
            editor.openStemSheetForPreview(0);editor.revealPerformanceSectionForPreview("Routing");pump(30);
            check(reachable(editor,"Headphone cue"),"source cue control is accessible on its focused page");
            auto* cue=dynamic_cast<juce::Button*>(find(editor,"Headphone cue"));
            check(cue!=nullptr&&(processor.hasDedicatedCueOutput()||!cue->isEnabled()),"headphone cue is not falsely enabled without a dedicated output");
            check(reachable(editor,"FX send"),"source send control has a full touch target");
            editor.openPadsForPreview();editor.revealPerformanceSectionForPreview("Scenes");pump(30);
            check(find(editor,"Launch on")!=nullptr,"musical scenes expose launch quantization");
            check(find(editor,"Store mode")==nullptr,"mixer snapshots are not presented as musical scenes");
            check(reachable(editor,"Play or pause session"),"session transport remains reachable in focused tools");
            editor.setStudioModeForPreview(1);
            check(click(editor,"Record set"),"start live capture through the actual button");
            check(processor.isMasterRecording(),"capture started");
            juce::AudioBuffer<float> audio(2,128);juce::MidiBuffer midi;
            for(int i=0;i<80;++i){audio.clear();processor.processBlock(audio,midi);}
            for(int tab=0;tab<3;++tab)
            {
                editor.setRootTabForPreview(tab);pump(40);
                check(reachable(editor,"Stop recording and open editable take"),"stop capture stays reachable on every tab");
                check(reachable(editor,"Bounce")&&reachable(editor,"Studio")&&reachable(editor,"Projects"),"all bottom navigation targets stay reachable");
            }
            check(click(editor,"Stop recording and open editable take"),"stop capture through the actual fixed control");
            check(!processor.isMasterRecording(),"capture finalized");
            check(find(editor,"Arrangement timeline")!=nullptr,"finished recording opens Edit");
            for(int i=0;i<10;++i)pump(30);
            MobileLibraryStore store(root);check(!store.listProjects().empty(),"finished take has a recovery project");
        }
        // Touch keys must reach the audio engine, not merely animate a pad.
        setenv("STEMDECK_PREVIEW_SAFE_TOP","59",1);setenv("STEMDECK_PREVIEW_SAFE_BOTTOM","34",1);
        editor.setSize(390,844);check(processor.setChannelType(2,ChannelType::midiInstrument),"create a real instrument in source C");
        editor.setStudioModeForPreview(1);check(click(editor,"Source C"),"focus the instrument source");pump(120);
        auto* key=dynamic_cast<juce::Button*>(find(editor,"C4"));
        check(key!=nullptr&&reachable(editor,"C4"),"instrument exposes a playable full-size key");
        float magnitude=0;
        if(key)
        {
            key->setState(juce::Button::buttonDown);pump(20);
            juce::AudioBuffer<float> audio(2,128);juce::MidiBuffer midi;
            for(int i=0;i<50;++i){audio.clear();processor.processBlock(audio,midi);magnitude=juce::jmax(magnitude,audio.getMagnitude(0,audio.getNumSamples()));}
            key->setState(juce::Button::buttonNormal);pump(20);
        }
        check(magnitude>.0001f,"touching the instrument produces rendered audio");
        editor.setStudioModeForPreview(2);check(reachable(editor,"Play or pause session"),"Edit uses the shared session transport");
        processor.releaseResources();
    }
    if(!failures)root.deleteRecursively();
    std::cout<<checks<<" layout/capture checks, "<<failures<<" failures\n";
    return failures?1:0;
}
