#include "MobileLibrary.h"
#include "MobileExport.h"
#include <cmath>
#include <iostream>
#include <limits>
#include <set>
namespace
{
int failures = 0;
// Admission budget for tiny fixtures, independent of host recording capacity. Real writes
// and ZIP byte/flush checks still use the filesystem and can fail normally.
juce::int64 fixtureSpace(const juce::File&) { return 4LL * 1024 * 1024 * 1024; }
void expect (bool ok, const char* text) { std::cout << (ok ? "PASS " : "FAIL ") << text << '\n'; if (! ok) ++failures; }
bool wait (const std::function<bool()>& test)
{
    const auto end = juce::Time::getMillisecondCounterHiRes()+10000;
    while (! test() && juce::Time::getMillisecondCounterHiRes()<end) juce::MessageManager::getInstance()->runDispatchLoopUntil (10);
    return test();
}
bool audio (const juce::File& file, float amplitude)
{
    file.getParentDirectory().createDirectory(); juce::AudioBuffer<float> buffer (2, 48000);
    for (int i=0;i<buffer.getNumSamples();++i) for (int c=0;c<2;++c) buffer.setSample (c,i,amplitude*std::sin ((float)i*.05f));
    std::unique_ptr<juce::OutputStream> stream=file.createOutputStream(); juce::WavAudioFormat wav;
    auto writer=wav.createWriterFor (stream,juce::AudioFormatWriterOptions().withSampleRate(48000).withNumChannels(2).withBitsPerSample(24));
    return writer && writer->writeFromAudioSampleBuffer(buffer,0,buffer.getNumSamples());
}
juce::var object() { return juce::var (new juce::DynamicObject()); }
bool sameBytes (const juce::File& a,const juce::File& b) { juce::MemoryBlock x,y;return a.loadFileAsData(x)&&b.loadFileAsData(y)&&x==y; }
void walk (juce::XmlElement& xml,const std::function<void(juce::XmlElement&)>& fn) { fn(xml);for(auto* c:xml.getChildIterator())walk(*c,fn); }
juce::File malicious (const juce::File& root,const juce::String& name,const std::vector<juce::String>& paths,const juce::String& manifest)
{
    const auto txt=root.getChildFile(juce::Uuid().toString()+".txt");txt.replaceWithText(manifest);
    juce::ZipFile::Builder zip;for(const auto& path:paths)zip.addFile(txt,6,path);
    const auto file=root.getChildFile(name+".stemdeck");auto stream=file.createOutputStream();zip.writeToStream(*stream,nullptr);stream.reset();txt.deleteFile();return file;
}
}
int main()
{
    juce::ScopedJuceInitialiser_GUI init;
    const auto sandbox=juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("stemdeck-carryover-"+juce::Uuid().toString());sandbox.createDirectory();
    const auto root=sandbox.getChildFile("Library"), first=root.getChildFile("Audio/first.wav"), second=root.getChildFile("Recordings/second-mic.wav");
    expect(audio(first,.2f)&&audio(second,.4f),"create real 24-bit audio fixtures");
    juce::String firstId,secondId,crateId;juce::File project,portable;
    {
        MobileLibraryStore store (root, fixtureSpace);store.addFile(first,"stem");store.addFile(second,"take");
        expect(wait([&]{return store.getEntries().size()==2;}),"both files index asynchronously");
        for(const auto& e:store.getEntries())(e.file==first?firstId:secondId)=e.id;
        expect(store.updateMetadata(firstId,{"Midnight & Light","Ada","Night Shift","F#m",124.5}).wasOk(),"musical metadata saves");
        expect(store.setFavorite(firstId,true).wasOk(),"favorite persists");
        expect(store.createCollection("Warm up").wasOk()&&store.createCollection("warm UP").failed(),"crate names are unique without case ambiguity");
        crateId=store.getCollections().front().id;
        expect(store.setCollectionMembership(crateId,firstId,true).wasOk()&&store.setCollectionMembership(crateId,firstId,true).wasOk()&&store.getCollections().front().entryIds.size()==1,"crate membership is idempotent");
        expect(store.renameCollection(crateId,"Opening set").wasOk(),"crate can be renamed");
        expect(store.enqueue(firstId).wasOk()&&store.enqueue(secondId).wasOk()&&store.enqueue(firstId).wasOk(),"queue supports deliberate repeated tracks");
        auto queue=store.getQueue();
        expect(store.moveQueueItem(queue[2].id,0).wasOk()&&store.getQueue()[0].id==queue[2].id&&store.getQueue()[2].entryId==secondId,"queue reorder preserves item identity");
        expect(store.removeQueueItem(queue[0].id).wasOk()&&store.getQueue().size()==2,"queue item removes without deleting music");
        MobileLibraryStore::Query q;q.text="ada f#m";q.favoritesOnly=true;q.collectionId=crateId;
        expect(store.queryEntries(q).size()==1&&store.queryEntries(q).front().file==first,"search matches artist and key inside favorites/crates");
        const auto before=root.getChildFile("library.json").loadFileAsString();
        expect(store.updateMetadata(firstId,{"Broken","","","",std::numeric_limits<double>::quiet_NaN()}).failed()&&root.getChildFile("library.json").loadFileAsString()==before,"invalid metadata cannot alter persisted catalog");
        store.addFile(first,"track");
        wait([&]{juce::MessageManager::getInstance()->runDispatchLoopUntil(20);return true;});
        juce::XmlElement engine("StemDeck");engine.setAttribute("source",first.getFullPathName());juce::MemoryBlock state;juce::AudioProcessor::copyXmlToBinary(engine,state);
        auto edit=object();auto take=object();auto clip=object();clip.getDynamicObject()->setProperty("file",second.getFullPathName());
        juce::Array<juce::var> clips;clips.add(clip);take.getDynamicObject()->setProperty("clips",clips);
        juce::XmlElement arrangement("ARRANGEMENT");auto* xmlClip=arrangement.createNewChildElement("CLIP");xmlClip->setAttribute("file",second.getFullPathName());
        take.getDynamicObject()->setProperty("arrangementXml",arrangement.toString());juce::Array<juce::var> takes;takes.add(take);
        edit.getDynamicObject()->setProperty("takes",takes);edit.getDynamicObject()->setProperty("arrangementXml",arrangement.toString());
        expect(store.saveProject("Midnight & Light",state,edit).wasOk(),"project saves nested takes and canonical arrangement XML");
        project=store.listProjects().front().file;
        auto exported=store.exportPortableProject(project,portable);expect(exported.wasOk()&&portable.existsAsFile(),"portable project packages engine and take audio");if(exported.failed())std::cout<<exported.getErrorMessage()<<'\n';
        juce::ZipFile zip(portable);expect(zip.getNumEntries()==3,"portable bundle includes only two referenced audio files and manifest");
    }
    {
        MobileLibraryStore reopened (root, fixtureSpace);auto entries=reopened.getEntries();
        for(const auto& e:entries)if(e.id==firstId)expect(e.title=="Midnight & Light"&&e.artist=="Ada"&&e.favorite&&e.kind=="stem"&&e.bpm==124.5,"reindex/restart preserve edited metadata, kind and favorite");
        expect(reopened.getCollections().size()==1&&reopened.getCollections().front().name=="Opening set"&&reopened.getQueue().size()==2,"crates and queue survive restart");
    }
    const auto importedRoot=sandbox.getChildFile("Imported");juce::File importedProject;
    {
        MobileLibraryStore lowSpace(sandbox.getChildFile("LowPortableSpace"),
            [](const juce::File&)->juce::int64{return 512LL*1024*1024-1;});
        juce::File unchanged=project;const auto result=lowSpace.importPortableProject(juce::URL(portable),unchanged);
        expect(result.failed()&&result.getErrorMessage().containsIgnoreCase("free")&&unchanged==project,
               "injected low storage rejects portable import without replacing the current project");
        expect(portable.existsAsFile()&&lowSpace.getEntries().empty()&&lowSpace.listProjects().empty(),
               "low-storage portable rejection preserves the archive and publishes no media or project");
    }
    {
        MobileLibraryStore imported (importedRoot, fixtureSpace);const auto result=imported.importPortableProject(juce::URL(portable),importedProject);
        expect(result.wasOk()&&importedProject.existsAsFile(),"portable project imports into independent library");if(result.failed())std::cout<<result.getErrorMessage()<<'\n';
        juce::MemoryBlock state;juce::var edit;juce::StringPairArray paths;
        expect(imported.restoreProject(importedProject,state,edit,&paths).wasOk()&&paths.size()>=2,"restored bundle supplies engine source relocations");
        const juce::File remappedTake(paths.getValue(second.getFullPathName(),{}));
        expect(remappedTake.isAChildOf(importedRoot)&&sameBytes(second,remappedTake),"portable take retains exact audio bytes in owned storage");
        const auto xml=juce::parseXML(edit.getProperty("arrangementXml",{}).toString());
        expect(xml&&xml->getChildElement(0)->getStringAttribute("file")==remappedTake.getFullPathName(),"canonical arrangement XML follows imported media");
        auto takes=edit.getProperty("takes",{});expect(takes.isArray()&&takes[0].getProperty("clips",{})[0].getProperty("file",{}).toString()==remappedTake.getFullPathName(),"nested take clip paths follow imported media");
        bool meta=false;for(const auto& e:imported.getEntries())if(e.title=="Midnight & Light")meta=e.artist=="Ada"&&e.favorite&&e.bpm==124.5;
        expect(meta,"portable import preserves musical metadata and favorite");
        const auto count=imported.listProjects().size();
        for(const auto& bad:std::vector<juce::File>{
            malicious(sandbox,"traversal",{"../outside.wav","project.json"},"{}"),
            malicious(sandbox,"collision",{"Audio/A.wav","audio/a.wav","project.json"},"{}"),
            malicious(sandbox,"bad-json",{"project.json"},"not json"),
            malicious(sandbox,"oversize-manifest",{"project.json"},juce::String::repeatedString("x",20*1024*1024+1))})
        {juce::File unchanged=importedProject;expect(imported.importPortableProject(juce::URL(bad),unchanged).failed()&&unchanged==importedProject,"invalid portable archive cannot replace a current project");}
        {
            juce::ZipFile valid(portable);std::unique_ptr<juce::InputStream> manifestInput(valid.createStreamForEntry(valid.getIndexOfFileName("project.json")));
            auto manifest=juce::JSON::parse(manifestInput->readEntireStreamAsString());auto assets=manifest.getProperty("assets",{});
            if(assets.isArray()&&assets.size()==2)
            {
                assets[1].getDynamicObject()->setProperty("source",assets[0].getProperty("source",{}));
                const auto json=sandbox.getChildFile("duplicate-sources.json");json.replaceWithText(juce::JSON::toString(manifest));
                juce::ZipFile::Builder builder;builder.addFile(first,0,assets[0].getProperty("archivePath",{}).toString());builder.addFile(second,0,assets[1].getProperty("archivePath",{}).toString());builder.addFile(json,6,"project.json");
                const auto bad=sandbox.getChildFile("duplicate-sources.stemdeck");auto out=bad.createOutputStream();builder.writeToStream(*out,nullptr);out.reset();juce::File untouched=importedProject;
                expect(imported.importPortableProject(juce::URL(bad),untouched).failed()&&untouched==importedProject,"ambiguous duplicate source mappings are rejected");
            }
        }
        expect(imported.listProjects().size()==count&&!sandbox.getChildFile("outside.wav").existsAsFile(),"rejected archives publish no project and cannot escape import folder");
    }
    const auto movedImported=sandbox.getChildFile("Moved Imported Container");
    const auto relativeProject=importedProject.getRelativePathFrom(importedRoot);
    expect(importedRoot.moveFileTo(movedImported),"move imported app container");
    {
        MobileLibraryStore moved (movedImported, fixtureSpace);juce::MemoryBlock state;juce::var edit;juce::StringPairArray paths;
        const auto result=moved.restoreProject(movedImported.getChildFile(relativeProject),state,edit,&paths);
        const auto relocated=paths.getValue(second.getFullPathName(),{});const auto xml=juce::parseXML(edit.getProperty("arrangementXml",{}).toString());
        expect(result.wasOk()&&juce::File(relocated).isAChildOf(movedImported)&&juce::File(relocated).existsAsFile()&&xml&&xml->getChildElement(0)->getStringAttribute("file")==relocated,"portable XML/take relocation survives a later app-container move");
    }
    {
        juce::File archive;auto result=stemdeck::mobile::createAbletonArchive({{"Music & more",first,juce::Colour(0xff69e1c1),false},{"Voice",second,juce::Colour(0xffff7766),true}},124.5,"Midnight & Light",sandbox.getChildFile("Exports"),archive);
        expect(result.wasOk()&&archive.existsAsFile(),"Ableton archive builds from rendered aligned WAV lanes");if(result.failed())std::cout<<result.getErrorMessage()<<'\n';
        juce::ZipFile zip(archive);int setIndex=-1;for(int i=0;i<zip.getNumEntries();++i)if(zip.getEntry(i)->filename.endsWith(".als"))setIndex=i;
        std::unique_ptr<juce::InputStream> compressed(setIndex>=0?zip.createStreamForEntry(setIndex):nullptr);
        std::unique_ptr<juce::XmlElement> set;
        if(compressed){juce::GZIPDecompressorInputStream gzip(compressed.get(),false,juce::GZIPDecompressorInputStream::gzipFormat);set=juce::parseXML(gzip.readEntireStreamAsString());}
        expect(set&&set->hasTagName("Ableton"),"Live Set is valid gzip XML");
        int tracks=0,clips=0,files=0;bool tempo=false,tempoEnvelope=false,muted=false,aligned=true,unique=true;std::set<int> targetIds;
        if(set)walk(*set,[&](juce::XmlElement& node){
            if(node.hasTagName("AudioTrack")){++tracks;if(node.getIntAttribute("Id")==101){auto* chain=node.getChildByName("DeviceChain");auto* mixer=chain?chain->getChildByName("Mixer"):nullptr;auto* speaker=mixer?mixer->getChildByName("Speaker"):nullptr;auto* manual=speaker?speaker->getChildByName("Manual"):nullptr;muted=manual&&manual->getStringAttribute("Value")=="false";}}
            if(node.hasTagName("AutomationEnvelope")){auto* target=node.getChildByName("EnvelopeTarget");auto* pointee=target?target->getChildByName("PointeeId"):nullptr;if(pointee&&pointee->getIntAttribute("Value")==8)walk(node,[&](juce::XmlElement& event){if(event.hasTagName("FloatEvent"))tempoEnvelope=std::abs(event.getDoubleAttribute("Value")-124.5)<.0001;});}
            if(node.hasTagName("AudioClip")){++clips;aligned=aligned&&node.getDoubleAttribute("Time",-1)==0;}
            if(node.hasTagName("Tempo"))if(auto* manual=node.getChildByName("Manual"))tempo=std::abs(manual->getDoubleAttribute("Value")-124.5)<.0001;
            if(node.hasTagName("RelativePath")){const auto value=node.getStringAttribute("Value");if(value.startsWith("Samples/Imported/")){++files;expect(zip.getIndexOfFileName("Midnight & Light/"+value)>=0,"Live clip relative sample reference resolves inside ZIP");}}
            if((node.getTagName().endsWith("Target")||node.hasTagName("Pointee"))&&node.hasAttribute("Id"))unique=targetIds.insert(node.getIntAttribute("Id")).second&&unique;
        });
        expect(tracks==2&&clips==2&&files==2&&tempo&&aligned,"Live Set carries every rendered lane at time zero and project BPM");
        expect(unique,"Live automation and modulation target IDs remain unique");
        expect(muted&&tempoEnvelope,"Live reference track mute and arrangement tempo envelope are explicit");
        bool exact=true;int wavs=0;for(int i=0;i<zip.getNumEntries();++i)if(zip.getEntry(i)->filename.endsWith(".wav"))
        {std::unique_ptr<juce::InputStream> input(zip.createStreamForEntry(i));juce::MemoryBlock packed,original;if(input)input->readIntoMemoryBlock(packed);const auto source=zip.getEntry(i)->filename.contains("01-")?first:second;source.loadFileAsData(original);exact=exact&&packed==original;++wavs;}
        expect(exact&&wavs==2,"Ableton ZIP retains exact rendered WAV bytes without re-encoding");
        juce::File invalid=archive;expect(stemdeck::mobile::createAbletonArchive({},120,"Empty",sandbox,invalid).failed()&&invalid==archive,"invalid Ableton export leaves prior output untouched");
    }
    juce::MessageManager::getInstance()->runDispatchLoopUntil(100);sandbox.deleteRecursively();std::cout<<failures<<" failure(s)\n";return failures==0?0:1;
}
