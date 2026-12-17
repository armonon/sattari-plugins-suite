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
// Every control a finger can use must be at least 44 points each way, and must say
// what it is. Lists what is not; controls scrolled out of sight count too.
void misfits(juce::Component& c,juce::StringArray& out)
{
    if(!c.isVisible()||c.getWidth()==0||c.getHeight()==0)return;
    const bool control=dynamic_cast<juce::Button*>(&c)||dynamic_cast<juce::Slider*>(&c)||dynamic_cast<juce::ComboBox*>(&c)
        ||(dynamic_cast<juce::TextEditor*>(&c)&&!dynamic_cast<juce::Label*>(c.getParentComponent()));
    if(control)
    {
        const auto spoken=c.getTitle().isNotEmpty()?c.getTitle():c.getName();
        if(spoken.isEmpty())out.add("a control without a name, "+c.getBounds().toString());
        auto seen=c.getLocalBounds();
        for(auto* parent=c.getParentComponent();parent&&!dynamic_cast<juce::Viewport*>(parent->getParentComponent())&&!dynamic_cast<juce::Viewport*>(parent);parent=parent->getParentComponent())
            seen=seen.getIntersection(c.getLocalArea(parent,parent->getLocalBounds()));
        if(seen!=c.getLocalBounds())out.add("\""+spoken+"\" is cut off");
        if(c.getWidth()<44||c.getHeight()<44)out.add("\""+spoken+"\" is "+juce::String(c.getWidth())+"x"+juce::String(c.getHeight()));
        return;
    }
    if(dynamic_cast<juce::ScrollBar*>(&c))return;
    for(auto* child:c.getChildren())misfits(*child,out);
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
        {
            juce::AudioBuffer<float> tone(2,48000*8);for(int i=0;i<tone.getNumSamples();++i)for(int c=0;c<2;++c)tone.setSample(c,i,.2f*std::sin(i*.03f));
            const auto file=root.getChildFile("Song.wav");std::unique_ptr<juce::OutputStream> out=file.createOutputStream();juce::WavAudioFormat wav;
            auto writer=wav.createWriterFor(out,juce::AudioFormatWriterOptions{}.withSampleRate(48000).withNumChannels(2).withBitsPerSample(16));
            if(writer)writer->writeFromAudioSampleBuffer(tone,0,tone.getNumSamples());writer.reset();
            processor.loadDeckFileAsync(0,file,false);
            for(int i=0;i<400&&!processor.getDeckStemReadiness(0).sourcePlayable;++i)pump(20);
            check(processor.getDeckStemReadiness(0).sourcePlayable,"a song is on channel A");
        }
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
                const auto name="Channel "+juce::String::charToString((juce::juce_wchar)('A'+slot));
                check(reachable(editor,name),"all four channel tabs stay visible without shrinking full decks");
                check(click(editor,name),"channel selection works through its real button");
            }
            check(reachable(editor,"Play or pause session"),"one persistent session transport stays reachable");
            check(click(editor,"Mix"),"open shared Mix surface");
            check(reachable(editor,"Master level, loudness and export level")||reachable(editor,"Studio tools and audio settings"),"master routing remains available through a full-size mixer or compact tools control");
            check(click(editor,"Perform"),"return to focused Perform surface");
            check(reachable(editor,"Choose audio for channel D"),"an empty channel offers to add a song");
            check(click(editor,"Channel A"),"back to the loaded channel");pump(60);
            check(reachable(editor,"Play or pause channel A"),"the channel's play button stays reachable without scrolling even on a small phone");
            for(const char* stem:{"Vocals","Drums","Bass","Other"})check(reachable(editor,juce::String(stem)+", channel A, on"),"all four stem blocks are whole on the smallest phone");
            check(reachable(editor,"Crossfader between A and B"),"crossfader stays reachable");
            check(reachable(editor,"Record this mix"),"live set record stays reachable");
            const auto fits=[&](const juce::String& screen)
            {
                pump(60);juce::StringArray bad;misfits(editor,bad);
                const auto message=screen+" at "+juce::String(size.x)+"x"+juce::String(size.y)+": "+bad.joinIntoString(", ");
                check(bad.isEmpty(),message.toRawUTF8());
            };
            for(int mode=0;mode<4;++mode){editor.setStudioModeForPreview(mode);fits("studio mode "+juce::String(mode));}
            for(int tab=0;tab<3;tab+=2){editor.setRootTabForPreview(tab);fits("tab "+juce::String(tab));}
            editor.setStudioModeForPreview(1);editor.openStemSheetForPreview(0);
            for(const char* section:{"Wave","Cues","Loop","FX","EQ","Grid","Level","Tempo","Stems","Routing"}){editor.revealPerformanceSectionForPreview(section);fits(juce::String("channel tools, ")+section);}
            editor.openPadsForPreview();for(const char* section:{"Samples","Scenes","Snapshots","XY"}){editor.revealPerformanceSectionForPreview(section);fits(juce::String("pads, ")+section);}
            editor.openMasterForPreview();for(const char* section:{"Level","Monitor","FX","Mastering"}){editor.revealPerformanceSectionForPreview(section);fits(juce::String("master, ")+section);}
            editor.setStudioModeForPreview(1);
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
            check(click(editor,"Record this mix"),"start live capture through the actual button");
            check(processor.isMasterRecording(),"capture started");
            juce::AudioBuffer<float> audio(2,128);juce::MidiBuffer midi;
            for(int i=0;i<80;++i){audio.clear();processor.processBlock(audio,midi);}
            for(int tab=0;tab<3;++tab)
            {
                editor.setRootTabForPreview(tab);pump(40);
                check(reachable(editor,"Stop recording and open editable take"),"stop capture stays reachable on every tab");
                check(reachable(editor,"Library")&&reachable(editor,"Studio")&&reachable(editor,"Projects"),"all bottom navigation targets stay reachable");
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
        editor.setStudioModeForPreview(1);check(click(editor,"Channel C"),"focus the instrument source");pump(120);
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
