#include "MainPluginProcessor.h"
#include "MobilePluginEditor.h"
#include "MobileLibrary.h"
#include "MobileArrangement.h"
#include <iostream>
#include <cstdlib>

// Renders real controls using isolated synthetic fixture audio. This is visual
// and interaction evidence, not a real-music sound-quality benchmark.
static juce::File makeFixture (const juce::File& dir, juce::String name, int voice)
{
    const auto file = dir.getChildFile (name + ".wav");
    constexpr int sr = 44100, length = sr * 20;
    juce::AudioBuffer<float> audio (2, length);
    for (int i = 0; i < length; ++i)
    {
        const double t = i / (double) sr;
        const double pulse = std::pow (std::max (0.0, std::sin (t * 9.8)), 4.0);
        const double phrase = .2 + .8 * std::pow (std::abs (std::sin (t * .65)), 2.0);
        const double frequency = voice == 1 ? 65.4 : voice == 2 ? 330.0 : 164.8;
        const float value = (float) (.2 * phrase * std::sin (t * frequency * 6.2831853)
                                      + .13 * pulse * std::sin (t * (voice + 1) * 73.0));
        audio.setSample (0, i, value); audio.setSample (1, i, value * .96f);
    }
    auto fileStream = file.createOutputStream();
    if (! fileStream) return {};
    fileStream->setPosition (0); fileStream->truncate();
    std::unique_ptr<juce::OutputStream> stream = std::move (fileStream);
    juce::WavAudioFormat wav;
    const auto options = juce::AudioFormatWriterOptions{}.withSampleRate(sr).withNumChannels(2).withBitsPerSample(16);
    if (auto writer = wav.createWriterFor (stream, options)) writer->writeFromAudioSampleBuffer(audio,0,length);
    return file;
}

int main (int argc, char** argv)
{
    juce::ScopedJuceInitialiser_GUI gui;
    const auto output = argc > 1 ? juce::File (argv[1]) : juce::File::getCurrentWorkingDirectory().getChildFile ("mobile-renders");
    const int width = argc > 2 ? juce::String(argv[2]).getIntValue() : 390;
    const int height = argc > 3 ? juce::String(argv[3]).getIntValue() : 844;
    output.createDirectory();
    const auto data = output.getChildFile ("fixture-library"); data.createDirectory();
    setenv ("STEMDECK_MOBILE_DATA_DIR", data.getFullPathName().toRawUTF8(), 1);
    const auto media = data.getChildFile("Audio"); media.createDirectory();
    const auto a = makeFixture (media,"After hours",0);
    const auto b = makeFixture (media,"Slow motion",1);
    const auto v = makeFixture (media,"Take 03 - After hours",2);
    MainPluginProcessor processor;
    processor.prepareToPlay (48000,128);
    const auto voice=processor.addChannel(ChannelType::input);
    processor.setChannelName(voice,"Voice");processor.setInputLowLatencyDispatched(voice,false);
    processor.loadDeckFileAsync(0,a,false); processor.loadDeckFileAsync(1,b,false);
    for(int lane=1;lane<=4;++lane)
        processor.loadDeckStemFileAsync(0,lane,lane==DeckPlayer::vocalsStem?v:a,false);
    {
        MobileLibraryStore store (data);store.addFile(a);store.addFile(b);store.addFile(v,"take");
        for(int i=0;i<50;++i) juce::MessageManager::getInstance()->runDispatchLoopUntil(20);
        store.createCollection("Night drive");
        for(const auto& entry:store.getEntries())
        {
            store.updateMetadata(entry.id,{entry.title,"Sattari","Night drive","Am",122});
            if(entry.file==a){store.setFavorite(entry.id,true);store.enqueue(entry.id);}
            for(const auto& crate:store.getCollections())store.setCollectionMembership(crate.id,entry.id,true);
        }
    }
    processor.setHotCue(0,0,1.0);processor.setHotCue(0,1,8.0);processor.setHotCue(0,2,14.0);
    processor.setDeckLoopSeconds(0,8.0,12.0);processor.setDeckLoopActive(0,true);
    MobilePluginEditor editor(processor);
    editor.setSize(width,height);
    editor.setVisible(true);
    auto render=[&](const char* name)
    {
        editor.resized();
        for(int i=0;i<10;++i)juce::MessageManager::getInstance()->runDispatchLoopUntil(20);
        auto image=editor.createComponentSnapshot(editor.getLocalBounds(),true,2.0f);
        const auto file=output.getChildFile(juce::String(name)+".png");
        auto stream=file.createOutputStream();
        if(!stream)return false;
        stream->setPosition(0);stream->truncate();
        juce::PNGImageFormat png;
        const bool ok=png.writeImageToStream(image,*stream);
        std::cout<<(ok?"Rendered ":"FAILED ")<<file.getFullPathName()<<"\n";return ok;
    };
    bool ok=true;
    editor.setRootTabForPreview(0);ok &= render("bounce");
    editor.openLibraryEntryForPreview(a);ok &= render("bounce-detail");
    std::function<MobileLibraryView*(juce::Component&)> findLibrary=[&](juce::Component& c)->MobileLibraryView*
    {if(auto* v=dynamic_cast<MobileLibraryView*>(&c))return v;for(auto* child:c.getChildren())if(auto* v=findLibrary(*child))return v;return nullptr;};
    if(auto* library=findLibrary(editor)){library->editMetadata(a);ok &= render("metadata");library->showLibrary();}
    editor.setRootTabForPreview(1);editor.setStudioModeForPreview(0);ok &= render("record");
    editor.setStudioModeForPreview(1);ok &= render("mix");
    editor.openStemSheetForPreview(0);ok &= render("stems");
    editor.revealPerformanceSectionForPreview("Wave");ok &= render("wave");
    editor.revealPerformanceSectionForPreview("Tempo");ok &= render("tempo");
    editor.revealPerformanceSectionForPreview("Grid");ok &= render("grid");
    editor.revealPerformanceSectionForPreview("Cues");ok &= render("cues");
    editor.revealPerformanceSectionForPreview("Loop");ok &= render("loops");
    editor.revealPerformanceSectionForPreview("FX");ok &= render("effects");
    editor.openVoiceToolsForPreview();editor.revealPerformanceSectionForPreview("Comp");ok &= render("voice-fx");
    editor.openPadsForPreview();ok &= render("pads");
    editor.revealPerformanceSectionForPreview("XY");ok &= render("xy");
    editor.openMasterForPreview();ok &= render("master");
    editor.setStudioModeForPreview(2);editor.openAudioInEditor(v);editor.openAudioInEditor(a);
    // Use the implemented editing commands to create a realistic review fixture.
    std::function<MobileArrangementView*(juce::Component&)> arrangement=[&](juce::Component& c)->MobileArrangementView*
    {if(auto* a=dynamic_cast<MobileArrangementView*>(&c))return a;for(auto* child:c.getChildren())if(auto* a=arrangement(*child))return a;return nullptr;};
    if(auto* edit=arrangement(editor))
    {
        edit->selectClip(0,0);edit->setCursorSeconds(8);edit->perform(MobileArrangementView::Action::split);
        edit->setSelectedRegion(0,8,8,12,.3,.8,-2);
        juce::MemoryBlock state;processor.getStateInformation(state);MobileLibraryStore store(data);
        for(const auto& project:store.listProjects())if(project.name=="After hours session")project.file.deleteFile();
        store.saveProject("After hours session",state,edit->captureState());
    }
    // Let transient add-audio feedback expire before capturing the stable UI.
    juce::MessageManager::getInstance()->runDispatchLoopUntil(6600);
    ok &= render("edit");
    if(auto* edit=arrangement(editor))
    {
        edit->addMidiNote(2,60,0,1,105,1);
        edit->addMidiNote(2,64,1,1,94,1);
        edit->addMidiNote(2,67,2,1.5,112,1);
        edit->showMidiEditor(2,0);ok &= render("midi");
    }
    editor.setRootTabForPreview(2);ok &= render("projects");
    editor.setStudioModeForPreview(3);ok &= render("mixer");
    processor.capturePerformanceScene(0);
    MainPluginProcessor::SceneClip sceneA;sceneA.channelSlot=0;sceneA.file=a;sceneA.lengthSeconds=8;sceneA.clipId="render-phrase-a";
    MainPluginProcessor::SceneClip sceneB;sceneB.channelSlot=1;sceneB.file=b;sceneB.lengthSeconds=8;sceneB.clipId="render-phrase-b";
    processor.storeMusicalScene(0,"After hours / chorus",{sceneA,sceneB},122);
    for(int i=0;i<100&&processor.getMusicalSceneState(0).state==MainPluginProcessor::SceneLaunchState::preparing;++i)juce::MessageManager::getInstance()->runDispatchLoopUntil(20);
    editor.openPadsForPreview();editor.revealPerformanceSectionForPreview("Scenes");ok &= render("scenes");
    editor.revealPerformanceSectionForPreview("Snapshots");ok &= render("snapshots");
    processor.setChannelType(2,ChannelType::midiInstrument);
    editor.setStudioModeForPreview(1);editor.focusSourceForPreview(2);ok &= render("instrument");
    processor.setChannelType(3,ChannelType::sampler);processor.loadSamplerFileAsync(3,b);
    for(int i=0;i<100&&processor.getSamplerPath(3).isEmpty();++i)juce::MessageManager::getInstance()->runDispatchLoopUntil(20);
    editor.focusSourceForPreview(3);ok &= render("sampler");
    processor.releaseResources();
    return ok?0:1;
}
