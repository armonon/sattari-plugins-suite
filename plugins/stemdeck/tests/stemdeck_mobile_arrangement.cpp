#include "MobileArrangement.h"
#include "MobileLibrary.h"
#include "GainScale.h"
#include "MainPluginProcessor.h"
#include "GainScale.h"
#include "MobileStreamingZip.h"
#include <cmath>
#include <iostream>
#include <limits>

namespace
{
int failures=0;
void check(bool ok,const char* label){std::cout<<(ok?"PASS ":"FAIL ")<<label<<'\n';if(!ok)++failures;}
void pump(int ms=10){juce::MessageManager::getInstance()->runDispatchLoopUntil(ms);}
bool wait(const std::function<bool()>& predicate,int timeout=15000){auto until=juce::Time::getMillisecondCounterHiRes()+timeout;while(!predicate()&&juce::Time::getMillisecondCounterHiRes()<until)pump();return predicate();}
juce::var object(std::initializer_list<std::pair<juce::Identifier,juce::var>> props){auto* p=new juce::DynamicObject;for(auto& v:props)p->setProperty(v.first,v.second);return p;}
juce::File fixture(const juce::File& root,const char* name,float amplitude)
{
    auto file=root.getChildFile(name);juce::AudioBuffer<float> audio(2,192000);for(int i=0;i<audio.getNumSamples();++i)for(int c=0;c<2;++c)audio.setSample(c,i,amplitude*std::sin((float)(2*juce::MathConstants<double>::pi*440*i/48000.0)));
    std::unique_ptr<juce::OutputStream> stream=file.createOutputStream();juce::WavAudioFormat wav;auto writer=wav.createWriterFor(stream,juce::AudioFormatWriterOptions().withSampleRate(48000).withNumChannels(2).withBitsPerSample(24));
    if(!writer||!writer->writeFromAudioSampleBuffer(audio,0,audio.getNumSamples()))return {};return file;
}
juce::ValueTree tree(const juce::var& state){auto xml=juce::parseXML(state.getProperty("arrangementXml",{}).toString());return xml?juce::ValueTree::fromXml(*xml):juce::ValueTree{};}
juce::var withTree(juce::var state,const juce::ValueTree& t){state.getDynamicObject()->setProperty("arrangementXml",t.toXmlString());return state;}
int clips(const juce::var& s){auto a=s.getProperty("clips",{});return a.isArray()?a.size():0;}
juce::var point(double t,const char* parameter,juce::var value){return object({{"timeSeconds",t},{"parameter",parameter},{"value",value}});}
juce::File captureFixture(const juce::File& root,const char* name,const juce::File& audio,const juce::File& reference,float masterGain=-6,bool withEq=false)
{
    juce::Array<juce::var> regions;regions.add(object({{"startSeconds",0.0},{"endSeconds",4.0},{"source",audio.getFullPathName()}}));
    juce::Array<juce::var> fader;fader.add(point(0,"fader",.5));fader.add(point(1.99,"fader",.5));fader.add(point(2,"fader",.25));fader.add(point(4,"fader",.25));
    juce::Array<juce::var> autos;autos.add(object({{"id","fader"},{"name","Channel Fader"},{"points",fader}}));
    if(withEq){juce::Array<juce::var> eq;eq.add(point(0,"eq_low",3.0));autos.add(object({{"id","eq"},{"points",eq}}));}
    juce::Array<juce::var> masterPoints;masterPoints.add(point(0,"master_gain",masterGain));
    juce::Array<juce::var> masterAutos;masterAutos.add(object({{"id","gain"},{"points",masterPoints}}));
    juce::Array<juce::var> lanes;lanes.add(object({{"type","deck_lane"},{"name","Deck A"},{"slotIndex",0},{"renderedAudio",audio.getFullPathName()},{"captureStage","pre_fader_pre_insert"},{"clips",regions},{"automationLanes",autos}}));
    lanes.add(object({{"type","master_reference_lane"},{"name","Master Reference"},{"renderedAudio",reference.getFullPathName()},{"automationLanes",masterAutos}}));
    auto json=object({{"schema","SattariStemDeck.arrangement.v3"},{"masterAudio",reference.getFullPathName()},{"lanes",lanes}});
    auto file=root.getChildFile(name);file.replaceWithText(juce::JSON::toString(json));return file;
}
struct Audio {double rate=0;juce::AudioBuffer<float> samples;bool floating=false;unsigned int bits=0;};
Audio read(const juce::File& file){Audio a;juce::AudioFormatManager f;f.registerBasicFormats();std::unique_ptr<juce::AudioFormatReader> r(f.createReaderFor(file));if(r){a.rate=r->sampleRate;a.floating=r->usesFloatingPointData;a.bits=r->bitsPerSample;a.samples.setSize(2,(int)r->lengthInSamples);r->read(&a.samples,0,a.samples.getNumSamples(),0,true,true);}return a;}
float rms(const Audio& a,double start,double duration){if(a.rate<=0||a.samples.getNumSamples()<(start+duration)*a.rate)return 0;return a.samples.getRMSLevel(0,(int)(start*a.rate),(int)(duration*a.rate));}
void parameter(MainPluginProcessor& p,const char* id,float value){if(auto* v=p.parameters().getParameter(id))v->setValueNotifyingHost(v->convertTo0to1(value));}
}
int main()
{
    juce::ScopedJuceInitialiser_GUI gui;
    auto root=juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("stemdeck-mobile-arrangement-"+juce::Uuid().toString());root.createDirectory();
    setenv("STEMDECK_MOBILE_DATA_DIR",root.getFullPathName().toRawUTF8(),1);
    const auto source=fixture(root,"source.wav",.2f),alternate=fixture(root,"alternate.wav",.4f),reference=fixture(root,"reference.wav",.6f);
    const auto originalSize=source.getSize();check(source.existsAsFile()&&reference.existsAsFile(),"valid source and distinct master reference fixtures");
    {
        MainPluginProcessor processor;processor.setPlayConfigDetails(2,2,48000,128);processor.prepareToPlay(48000,128);
        parameter(processor,"master",0);parameter(processor,"masterFxY",0);parameter(processor,"smartMasterOn",0);
        MobileLibraryStore store(root.getChildFile("library"));MobileArrangementView editor(processor,store);editor.setSize(390,620);editor.setVisible(true);
        editor.openFile(source);check(editor.hasContent()&&clips(editor.captureState())==1,"audio import creates one editable source region");
        editor.selectClip(0,0);editor.setCursorSeconds(2);editor.perform(MobileArrangementView::Action::split);check(clips(editor.captureState())==2,"split makes adjacent source references");
        check(editor.selectClip(0,1)&&editor.setSelectedRegion(1,3,2,2,.1,.2,-6),"move between tracks with trim, fades and clip level");
        auto moved=tree(editor.captureState()).getChildWithProperty("index",1).getChildWithName("CLIP");check(std::abs((double)moved.getProperty("tlStart")-3)<.001&&std::abs((double)moved.getProperty("trimStart")-2)<.001,"timeline move does not rewrite source offset");
        check(!editor.setSelectedRegion(1,0,3,5,0,0,0),"out-of-source trim is rejected");
        editor.perform(MobileArrangementView::Action::duplicate);check(clips(editor.captureState())==3,"duplicate preserves original clip");
        editor.perform(MobileArrangementView::Action::copy);editor.setCursorSeconds(7);editor.perform(MobileArrangementView::Action::paste);check(clips(editor.captureState())==4,"copy and paste place a clip at the playhead");
        editor.perform(MobileArrangementView::Action::remove);check(clips(editor.captureState())==3,"delete removes only the selected region");editor.perform(MobileArrangementView::Action::undo);check(clips(editor.captureState())==4,"undo restores deletion");editor.perform(MobileArrangementView::Action::redo);check(clips(editor.captureState())==3,"redo reapplies deletion");
        check(editor.setFaderPoint(1,1,.25f)&&!editor.setFaderPoint(1,0,std::numeric_limits<float>::quiet_NaN()),"fader automation accepts finite values and rejects NaN");
        auto saved=editor.captureState();MobileArrangementView restored(processor,store);check(restored.restoreState(saved).wasOk()&&tree(restored.captureState()).isEquivalentTo(tree(saved)),"full canonical edit state round-trips");
        auto malformed=object({{"arrangementXml","<wrong/>"}});check(restored.restoreState(malformed).failed()&&restored.hasContent(),"invalid restore leaves existing arrangement intact");
        for(int width:{320,390}){editor.setSize(width,620);juce::Image image(juce::Image::ARGB,width,620,true);juce::Graphics g(image);editor.paintEntireComponent(g,true);check(image.isValid(),"mobile arrangement paints at supported phone width");}

        auto a=captureFixture(root,"take-a.json",source,reference);auto b=captureFixture(root,"take-b.json",alternate,reference,-3,true);
        const auto preCapture=editor.captureState();
        check(editor.openCapturedSession(a),"canonical capture loads clean source and separate master reference");
        auto captured=tree(editor.captureState());check(captured.getChildWithProperty("index",0).getChildWithName("EDITAUTO").getNumChildren()==4,"performed fader arrives as editable points");
        check(captured.getChildWithName("MASTERAUTO").isValid(),"captured master automation survives import");
        check(editor.captureState().getProperty("takes",{}).size()==2&&editor.restoreTake(0)&&clips(editor.captureState())==clips(preCapture),"pre-capture edits survive as a full recoverable arrangement");
        check(editor.perform(MobileArrangementView::Action::undo)&&tree(editor.captureState()).getChildWithName("MASTERAUTO").isEquivalentTo(captured.getChildWithName("MASTERAUTO")),"undo full restore reinstates captured master processing");
        check(editor.openCapturedSession(b)&&editor.captureState().getProperty("takes",{}).size()==3,"take drawer retains separate captures and previous edit snapshot");
        editor.perform(MobileArrangementView::Action::undo);const auto undoneCapture=tree(editor.captureState());
        check(undoneCapture.getChildWithName("MASTERAUTO").isEquivalentTo(captured.getChildWithName("MASTERAUTO"))&&undoneCapture.getChildWithProperty("index",0).isEquivalentTo(captured.getChildWithProperty("index",0)),"undo capture import restores all clip and captured DSP automation");
        editor.perform(MobileArrangementView::Action::redo);
        auto regionState=editor.captureState();auto region=tree(regionState);region.setProperty("loopStart",1.0,nullptr);region.setProperty("loopEnd",2.0,nullptr);region.setProperty("loopEnabled",true,nullptr);editor.restoreState(withTree(regionState,region));editor.selectClip(0,0);
        check(editor.compFromTake(1),"alternate take can replace a selected loop region");
        auto comp=tree(editor.captureState()).getChildWithProperty("index",0);int compCount=0;for(int i=0;i<comp.getNumChildren();++i)if(comp.getChild(i).hasType("CLIP"))++compCount;
        check(compCount==3&&comp.getChild(1).getProperty("file").toString()==source.getFullPathName(),"comp preserves both surrounding regions and substitutes only selection");
        editor.perform(MobileArrangementView::Action::undo);check(tree(editor.captureState()).getChildWithProperty("index",0).getChild(0).getProperty("file").toString()==alternate.getFullPathName(),"one undo restores original take before comp");

        check(editor.openCapturedSession(a),"restore first take for audio parity checks");
        juce::File exported;editor.onExport=[&](juce::File f){exported=f;};editor.exportAudio();check(wait([&]{return !editor.isExporting();})&&exported.existsAsFile(),"offline mix export completes through a drained worker");
        const auto mix=read(exported);const float first=rms(mix,.2,1),second=rms(mix,2.2,1);const float expected=.2f/std::sqrt(2.0f)*juce::Decibels::decibelsToGain(-6.0f)*.5f; // the captured fader is linear, so .5 is half the level
        check(mix.bits==24&&!mix.floating,"edited mix export is 24-bit integer WAV");
        check(std::abs(first-expected)<.002f,"mix applies captured master gain once and excludes printed reference");check(first>.001f&&std::abs(second/first-.5f)<.015f,"export replays performed fader automation sample-accurately");
        editor.selectClip(0,0);const float half=stemdeck::gainscale::linearToControlNorm(.5f);editor.setFaderPoint(0,2,half);editor.setFaderPoint(0,4,half);exported=juce::File{};editor.exportAudio();wait([&]{return !editor.isExporting();});const auto edited=read(exported);check(std::abs(rms(edited,2.2,1)/juce::jmax(.001f,rms(edited,.2,1))-1)<.02f,"editing fader changes rendered audio rather than only the curve display");
        editor.selectClip(0,0);editor.perform(MobileArrangementView::Action::muteLane);
        exported=juce::File{};editor.exportAudio(true);check(wait([&]{return !editor.isExporting();})&&exported.hasFileExtension("zip")&&exported.existsAsFile(),"aligned export creates a shareable session ZIP even with source lane muted");
        auto rendered=exported.getParentDirectory().findChildFiles(juce::File::findFiles,false,"*.wav");check(rendered.size()==2,"aligned export keeps master reference in a separate file");
        juce::int64 frames=-1;bool equal=true,floatFiles=true;for(const auto& f:rendered){auto audio=read(f);if(frames<0)frames=audio.samples.getNumSamples();equal&=audio.samples.getNumSamples()==frames;floatFiles&=audio.floating;}
        check(equal&&frames==192000&&floatFiles,"all exported tracks align at zero with equal duration and floating-point level preservation");
        juce::ZipFile archive(exported);bool exact=true;for(int i=0;i<archive.getNumEntries();++i){const auto* entry=archive.getEntry(i);std::unique_ptr<juce::InputStream> input(archive.createStreamForEntry(i));juce::MemoryBlock packaged,original;if(input)input->readIntoMemoryBlock(packaged);exported.getParentDirectory().getChildFile(entry->filename).loadFileAsData(original);exact&=packaged==original&&!original.isEmpty();}
        check(archive.getNumEntries()==2&&exact,"bounded streaming ZIP preserves every rendered WAV byte");
        auto sparse=root.getChildFile("too-large.wav");{auto out=sparse.createOutputStream();out->setPosition(0xffffffffLL);out->writeByte(0);}
        check(stemdeck::mobile::streamingZipSize({{sparse,"too-large.wav"}})<0,"ZIP32 overflow is rejected before reading large source audio");sparse.deleteFile();

        // Exercise the actual performance recorder, then import its generated
        // arrangement rather than testing only constructed capture JSON.
        processor.loadDeckFileAsync(0,source,false);check(wait([&]{return processor.getDeckLoadedAudio(0)!=nullptr;}),"real performance deck loads without neural inference");
        parameter(processor,"deckAPlay",1);parameter(processor,"micMonitor",1);parameter(processor,"deckAFader",.5f);
        check(processor.beginMasterRecording(root.getChildFile("recorded-performance.wav")),"actual multi-source performance recording starts");
        juce::AudioBuffer<float> block(2,128);juce::MidiBuffer midi;
        for(int i=0;i<400;++i){for(int n=0;n<128;++n)for(int c=0;c<2;++c)block.setSample(c,n,.05f*std::sin((float)((i*128+n)*.04)));if(i==200)parameter(processor,"deckAFader",.25f);processor.processBlock(block,midi);if(i%20==0)pump(2);}
        const auto master=processor.stopMasterRecording();parameter(processor,"deckAPlay",0);parameter(processor,"micMonitor",0);
        check(master.existsAsFile()&&processor.getLastArrangementFile().existsAsFile(),"recorder publishes real audio and canonical arrangement");
        check(editor.openLastCapture(),"last actual captured session opens in mobile editor");
        auto actual=tree(editor.captureState());bool voice=false,deck=false,masterRef=false;
        for(int i=0;i<actual.getNumChildren();++i){auto lane=actual.getChild(i);if(!lane.hasType("LANE")||!lane.getChildWithName("CLIP").isValid())continue;int index=lane.getProperty("index");if(index==16)masterRef=true;else if(index==0)deck=true;else if(lane.getProperty("name").toString().containsIgnoreCase("input"))voice=true;}
        check(voice&&deck&&masterRef,"recorded voice, clean deck and printed reference remain separate editable lanes");
        auto full=editor.captureState();juce::Array<juce::var> fullTakes;for(int i=0;i<32;++i)fullTakes.add(object({{"name","Saved take "+juce::String(i+1)},{"arrangementXml",tree(full).toXmlString()}}));full.getDynamicObject()->setProperty("takes",fullTakes);editor.restoreState(full);
        const auto beforeLimit=tree(editor.captureState());check(!editor.openCapturedSession(b)&&tree(editor.captureState()).isEquivalentTo(beforeLimit),"full take drawer refuses import without replacing current edits");
        check(editor.removeSavedTake(0)&&tree(editor.captureState()).isEquivalentTo(beforeLimit)&&master.existsAsFile(),"removing saved snapshot preserves audio and the current arrangement");
        check(editor.openLastCapture(),"latest captured session can be recovered after freeing a take slot");

        // Schema 5 (desktop Blocks Arrange, 2026-12-17): a stem row pitched -2 st names its
        // re-render as "file" and the print as "printFile". The phone must play and export
        // the re-render while it exists, keep the pitch when it saves, and fall back to the
        // print when the render is not on this device. Print .4, re-render .1, so the
        // export's level says which one played.
        {
            const auto pitched=root.getChildFile("alternate.down2st.flac");
            {juce::AudioBuffer<float> audio(2,192000);for(int i=0;i<audio.getNumSamples();++i)for(int c=0;c<2;++c)audio.setSample(c,i,.1f*std::sin((float)(2*juce::MathConstants<double>::pi*440*i/48000.0)));
             std::unique_ptr<juce::OutputStream> stream=pitched.createOutputStream();juce::FlacAudioFormat flac;auto writer=flac.createWriterFor(stream,juce::AudioFormatWriterOptions().withSampleRate(48000).withNumChannels(2).withBitsPerSample(24));
             check(writer!=nullptr&&writer->writeFromAudioSampleBuffer(audio,0,audio.getNumSamples()),"pitched re-render fixture is written beside the print");}
            juce::ValueTree arrangement("ARRANGEMENT");arrangement.setProperty("schemaVersion",5,nullptr);arrangement.setProperty("mode",2,nullptr);arrangement.setProperty("visibleLanes",1,nullptr);
            juce::ValueTree lane("LANE");lane.setProperty("index",0,nullptr);lane.setProperty("name","Bass",nullptr);lane.setProperty("gainDb",0.0,nullptr);lane.setProperty("pitchSt",-2,nullptr);
            juce::ValueTree c("CLIP");c.setProperty("file",pitched.getFullPathName(),nullptr);c.setProperty("printFile",alternate.getFullPathName(),nullptr);
            c.setProperty("dur",4.0,nullptr);c.setProperty("trimStart",0.0,nullptr);c.setProperty("trimEnd",4.0,nullptr);c.setProperty("tlStart",0.0,nullptr);
            c.setProperty("stemBlock",R"({"stem":1,"start":0,"end":4,"head":0,"tail":0,"from":0,"until":4,"label":"Bass"})",nullptr);
            lane.appendChild(c,nullptr);arrangement.appendChild(lane,nullptr);
            check(editor.restoreState(object({{"arrangementXml",arrangement.toXmlString()}})).wasOk(),"a schema 5 arrangement with a pitched row opens on the phone");
            const auto again=tree(editor.captureState());const auto savedLane=again.getChildWithProperty("index",0);const auto savedClip=savedLane.getChildWithName("CLIP");
            check((int)again.getProperty("schemaVersion",0)==5&&(int)savedLane.getProperty("pitchSt",0)==-2&&savedClip.getProperty("file").toString()==pitched.getFullPathName()
                  &&savedClip.getProperty("printFile").toString()==alternate.getFullPathName(),"the phone saves it back as schema 5: row pitch, re-render and print kept");
            exported=juce::File{};editor.exportAudio();check(wait([&]{return !editor.isExporting();})&&exported.existsAsFile(),"the pitched arrangement exports");
            const float heard=rms(read(exported),.2,3);
            check(std::abs(heard-.1f/std::sqrt(2.0f))<.003f,"the phone exports the pitched re-render, not the print");
            pitched.deleteFile();exported=juce::File{};editor.exportAudio();wait([&]{return !editor.isExporting();});
            check(std::abs(rms(read(exported),.2,3)-.4f/std::sqrt(2.0f))<.003f,"with no re-render on this device the row plays its print");
        }
        processor.releaseResources();
    }
    check(source.existsAsFile()&&source.getSize()==originalSize,"all edits and exports preserve original audio");
    if(failures==0)root.deleteRecursively();else std::cout<<"Artifacts: "<<root.getFullPathName()<<'\n';
    std::cout<<"Failures: "<<failures<<'\n';return failures==0?0:1;
}
