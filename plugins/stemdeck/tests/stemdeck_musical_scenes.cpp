#include "MainPluginProcessor.h"
#include "MobileArrangement.h"
#include "MobileLibrary.h"
#include "MobileAudioBusAdapter.h"
#include <iostream>
#include <cmath>

namespace {
int failed=0,passed=0;
void check(bool yes,const char* name){std::cout<<(yes?"PASS ":"FAIL ")<<name<<'\n';yes?++passed:++failed;}
using Engine=stemdeck::MusicalSceneEngine;
std::shared_ptr<Engine::Prepared> scene(int slot,float value,bool loop=true)
{
    auto p=std::make_shared<Engine::Prepared>();p->slot=slot;p->id="synthetic-scene";p->bpm=120;p->mask=1;
    Engine::Clip c;c.channelSlot=0;c.channelId=42;c.sampleRate=48000;c.loop=loop;c.audio.setSize(2,4800);
    for(int ch=0;ch<2;++ch)for(int s=0;s<4800;++s)c.audio.setSample(ch,s,value);
    c.clipId="synthetic-clip";c.mediaId="synthetic-media";p->clips.push_back(std::move(c));return p;
}
void param(MainPluginProcessor& p,const char* id,float value)
{if(auto* q=p.parameters().getParameter(id))q->setValueNotifyingHost(q->convertTo0to1(value));}
bool ready(MainPluginProcessor& p,int slot)
{
    for(int i=0;i<500;++i)
    {
        juce::MessageManager::getInstance()->runDispatchLoopUntil(5);
        const auto s=p.getMusicalSceneState(slot).state;
        if(s==MainPluginProcessor::SceneLaunchState::prepared)return true;
        if(s==MainPluginProcessor::SceneLaunchState::failed){std::cout<<p.getMusicalSceneState(slot).detail<<'\n';return false;}
    }
    return false;
}
}
int main()
{
    juce::ScopedJuceInitialiser_GUI gui;
    Engine engine;auto original=scene(0,.2f);check(engine.publish(0,original),"immutable synthetic phrase prepared");
    check(engine.queue(0,4),"prepared scene accepts quantized launch");
    check(!engine.publish(0,scene(0,.7f)),"queued media cannot be replaced before launch");
    juce::AudioBuffer<float> output(2,128);output.clear();
    const double beat=4.0-37.0*120.0/(60.0*48000.0);
    engine.beginBlock(128,48000,120,beat,123456,1000,true);engine.renderChannel(0,42,output);engine.endBlock();
    check(output.getMagnitude(0,0,37)==0&&std::abs(output.getSample(0,37)-.2f)<1e-6f,"launch changes audio at exact sample 37 within callback");
    Engine::Launch launch;check(engine.popLaunch(launch)&&launch.atSample==1037&&launch.absoluteSample==123493,"actual launch captures exact take and device clock samples");
    check(engine.getState(0)==Engine::State::playing,"queued scene becomes playing after audio boundary");
    output.clear();engine.beginBlock(128,48000,120,4.1,123584,1128,true);engine.renderChannel(0,99,output);engine.endBlock();
    check(output.getMagnitude(0,128)==0,"reused slot with different stable channel identity cannot receive old media");
    engine.cancel(0);engine.beginBlock(128,48000,120,4.2,123712,1256,true);engine.endBlock();
    check(engine.getState(0)==Engine::State::cancelled&&engine.canReplace(0),"audio callback acknowledges cancellation and releases source safely");
    check(engine.publish(1,scene(1,.4f))&&engine.queue(1,4),"second scene prepares independently");
    engine.cancel(1);output.clear();engine.beginBlock(128,48000,120,4.25,123840,1384,true);engine.renderChannel(0,42,output);engine.endBlock();
    check(output.getMagnitude(0,128)==0&&engine.getState(1)==Engine::State::cancelled,"cancel before quantized boundary prevents sound");
    engine.reset();check(engine.publish(0,scene(0,.3f,false))&&engine.queue(0,1),"one-shot scene setup");engine.setRunning(true);
    for(int i=0;i<40;++i){output.clear();engine.beginBlock(128,48000,120,i*128.0/24000,128*i,128*i,false);engine.renderChannel(0,42,output);engine.endBlock();}
    check(engine.getState(0)==Engine::State::prepared,"one-shot scene finishes and returns to prepared");
    engine.reset();engine.setRunning(true);auto outgoing=scene(0,.2f);std::weak_ptr<const Engine::Prepared> retiring=outgoing;
    engine.publish(0,outgoing);outgoing.reset();engine.queue(0,1);
    engine.beginBlock(128,48000,120,0,0,0,false);engine.endBlock();
    auto incoming=scene(1,.4f);incoming->mask=2;incoming->clips[0].channelSlot=1;incoming->clips[0].channelId=43;
    engine.publish(1,incoming);engine.queue(1,1);output.clear();
    engine.beginBlock(128,48000,120,1,24000,24000,false);
    check(engine.publish(0,scene(0,.8f))&&!retiring.expired(),"outgoing scene storage stays alive while an audio block owns its raw view");
    engine.renderChannel(0,42,output);engine.endBlock();engine.collectRetired();
    check(retiring.expired(),"retired scene storage is reclaimed later on control thread");
    check(output.getMagnitude(0,128)==0,"scene switching stops omitted clips instead of reviving underlying live decks");
    output.clear();engine.setRunning(false);engine.beginBlock(128,48000,120,1.1,24128,24128,false);engine.renderChannel(1,43,output);engine.endBlock();
    check(output.getMagnitude(0,128)==0&&engine.getState(1)==Engine::State::playing,"global pause silences and holds prepared scene playback without dropping identity");

    auto dir=juce::File::getSpecialLocation(juce::File::tempDirectory).getNonexistentChildFile("stemdeck-scenes-synthetic",{},false);dir.createDirectory();
    const auto file=dir.getChildFile("source.wav");
    {
        juce::WavAudioFormat format;std::unique_ptr<juce::AudioFormatWriter> writer(format.createWriterFor(file.createOutputStream().release(),48000,2,24,{},0));
        juce::AudioBuffer<float> tone(2,4800);for(int c=0;c<2;++c)for(int s=0;s<4800;++s)tone.setSample(c,s,.2f);
        check(writer&&writer->writeFromAudioSampleBuffer(tone,0,4800),"synthetic audio source written");
    }
    MainPluginProcessor p;
    auto layout=p.getBusesLayout();layout.outputBuses.set(0,juce::AudioChannelSet::stereo());layout.outputBuses.set(1,juce::AudioChannelSet::stereo());
    check(p.setBusesLayout(layout),"dedicated four-output cue bus enabled");p.prepareToPlay(48000,128);param(p,"masterBpm",120);param(p,"master",0);
    MainPluginProcessor::SceneClip clip;clip.channelSlot=0;clip.file=file;clip.lengthSeconds=.1;
    check(p.storeMusicalScene(0,"Synthetic phrase",{clip},120)&&ready(p,0),"processor decodes phrase asynchronously into prepared media");
    const auto definition=p.getMusicalSceneDefinition(0);const auto mediaId=definition.getChild(0).getProperty("mediaId").toString();
    check(mediaId.isNotEmpty()&&definition.getChild(0).getProperty("clipId").toString().isNotEmpty(),"scene persists stable clip identity and source content hash");
    const auto deckBefore=p.getDeckPath(0);p.setChannelCueEnabled(0,true);p.toggleChannelMute(0);
    check(p.beginMasterRecording(dir.getChildFile("take.wav")),"capture starts with separated cue and wet return recorders");
    check(!p.setChannelType(0,ChannelType::input),"source type cannot change in the middle of a take");
    check(!p.storeMusicalScene(0,"replace during take",{clip},120),"recording pins scene definitions against media replacement");
    check(p.queueMusicalScene(0,4),"scene launch intent accepted during capture");
    juce::AudioBuffer<float> buses(4,128);juce::MidiBuffer midi;buses.clear();p.processBlock(buses,midi);
    check(buses.getMagnitude(0,0,128)<1e-7f&&buses.getMagnitude(2,0,128)>.05f,"muted source auditions on headphones without entering main mix");
    p.stopMasterRecording();check(p.getDeckPath(0)==deckBefore,"scene preparation and launch never replace deck source assignment");
    const auto json=juce::JSON::parse(p.getLastArrangementFile());
    const auto* launches=json.getProperty("sceneLaunches",{}).getArray();
    check(launches&&launches->size()==1&&(juce::int64)(*launches)[0].getProperty("sample",-1)==0,"capture stores actual scene launch with take-relative sample boundary");
    bool printed=false;if(const auto* lanes=json.getProperty("lanes",{}).getArray())for(const auto& lane:*lanes)
        if((bool)lane.getProperty("scenePrinted",false))printed=lane.getProperty("captureStage",{}).toString()=="post_fx";
    check(printed,"scene take lane is explicitly printed once, avoiding duplicate deck effects");
    bool intent=false;for(const auto& event:p.getIntentCaptureSnapshot())if(event.type==stemdeck::events::EventType::param&&event.param.id==stemdeck::events::ParamId::musicalSceneQueue)intent=true;
    check(intent,"scene queue enters typed capture intent stream");
    juce::AudioFormatManager formats;formats.registerBasicFormats();std::unique_ptr<juce::AudioFormatReader> recorded(formats.createReaderFor(p.getMasterRecordingTarget()));
    if(recorded){juce::AudioBuffer<float> take(2,(int)recorded->lengthInSamples);recorded->read(&take,0,take.getNumSamples(),0,true,true);check(take.getMagnitude(0,take.getNumSamples())<1e-7f,"headphone cue is absent from recorded master");}
    else check(false,"recorded master readable");
    const auto originalTake=p.getLastDeckRecordingFile(0);const auto hashBefore=AnalysisCache::hashFile(originalTake);
    p.setChannelSendLevel(0,.55f);p.setSendReturnLevel(.4f);
    juce::MemoryBlock state;p.getStateInformation(state);
    MainPluginProcessor restored;restored.prepareToPlay(48000,128);restored.setStateInformation(state.getData(),(int)state.getSize());
    check(ready(restored,0),"restored scene prepares asynchronously without auto-playing");
    check(restored.getMusicalSceneState(0).state==MainPluginProcessor::SceneLaunchState::prepared&&!restored.isPerformanceTransportPlaying(),"restoring session never launches saved scene implicitly");
    check(restored.getMusicalSceneDefinition(0).getChild(0).getProperty("mediaId").toString()==mediaId,"scene media content identity survives state roundtrip");
    check(restored.isChannelCueEnabled(0)&&std::abs(restored.getChannelSendLevel(0)-.55f)<1e-6f&&std::abs(restored.getSendReturnLevel()-.4f)<1e-6f,"headphone assignment and send/return levels survive state roundtrip");
    check(AnalysisCache::hashFile(originalTake)==hashBefore,"restoring and loading scene sources leaves captured media unchanged");
    restored.setPerformanceTransportPlaying(true);check(restored.isPerformanceTransportPlaying(),"explicit transport runs a clock even with no playing deck");restored.setPerformanceTransportPlaying(false);

    // Shared return contains only wet audio and continues after the phrase stops.
    p.toggleChannelMute(0);p.setChannelCueEnabled(0,false);p.setChannelSendLevel(0,1);p.setSendReturnLevel(1);
    check(p.beginMasterRecording(dir.getChildFile("send.wav")),"second capture opens an independent wet return lane");
    for(int i=0;i<100;++i){buses.clear();midi.clear();p.processBlock(buses,midi);}
    p.stopMusicalScenes();float tail=0;
    for(int i=0;i<50;++i){buses.clear();midi.clear();p.processBlock(buses,midi);tail=juce::jmax(tail,buses.getMagnitude(0,0,128));}
    p.stopMasterRecording();check(tail>.00001f,"shared reverb return produces real audio tail after source stops");
    std::unique_ptr<juce::AudioFormatReader> wet(formats.createReaderFor(p.getLastSendReturnRecordingFile()));
    check(wet&&wet->lengthInSamples==150*128,"wet return recording stays sample-aligned with master capture");

    // A two-output device never substitutes the speakers for per-channel cue.
    MainPluginProcessor stereo;stereo.prepareToPlay(48000,128);
    check(!stereo.hasDedicatedCueOutput(),"two-output route reports no dedicated headphones");
    const int input=stereo.addChannel(ChannelType::input);stereo.setInputMonitorDispatched(input,false);stereo.setChannelCueEnabled(input,true);
    juce::AudioBuffer<float> stereoAudio(2,128);for(int c=0;c<2;++c)for(int s=0;s<128;++s)stereoAudio.setSample(c,s,.2f);
    midi.clear();stereo.processBlock(stereoAudio,midi);check(stereoAudio.getMagnitude(0,128)<1e-7f,"unavailable per-channel headphones never leak a monitored-off input to speakers");
    check(stereo.setChannelType(0,ChannelType::input)&&stereo.storeMusicalScene(0,"Printed voice phrase",{clip},120)&&ready(stereo,0),"printed scene can prepare on an input-typed source slot");
    auto* voice=dynamic_cast<InputBody*>(stereo.getChannelBody(0));
    stereo.queueMusicalScene(0,4);
    for(int c=0;c<2;++c)for(int s=0;s<128;++s)stereoAudio.setSample(c,s,.7f);
    midi.clear();stereo.processBlock(stereoAudio,midi);
    check(voice&&!voice->isMonitorEnabled()&&stereoAudio.getMagnitude(0,128)>.05f&&stereoAudio.getMagnitude(0,128)<.25f,
          "input-slot scene plays its prepared phrase without enabling or leaking live microphone monitoring");
    stereo.stopMusicalScenes();for(int c=0;c<2;++c)for(int s=0;s<128;++s)stereoAudio.setSample(c,s,.7f);
    midi.clear();stereo.processBlock(stereoAudio,midi);
    check(stereoAudio.getMagnitude(0,128)<1e-7f&&!voice->isMonitorEnabled(),"stopping input-slot scene returns to the unchanged monitor-off live source");
    MobileAudioBusAdapter deviceAdapter(stereo);
    deviceAdapter.setPlayConfigDetails(2,4,48000,128);deviceAdapter.prepareToPlay(48000,128);
    check(stereo.hasDedicatedCueOutput()&&stereo.getMainBusNumOutputChannels()==2&&stereo.getTotalNumOutputChannels()==4,
          "standalone hardware adapter maps four selected outputs to stereo main plus stereo cue");
    stereo.setChannelCueEnabled(input,false);stereo.setChannelCueEnabled(0,true);
    buses.clear();for(int c=0;c<2;++c)for(int s=0;s<128;++s)buses.setSample(c,s,.2f);
    midi.clear();deviceAdapter.processBlock(buses,midi);
    check(buses.getMagnitude(0,0,128)<1e-7f&&buses.getMagnitude(2,0,128)>.05f,
          "standalone hardware adapter sends cue to device outputs three/four without speaker leakage");
    deviceAdapter.setPlayConfigDetails(2,2,48000,128);deviceAdapter.prepareToPlay(48000,128);
    check(!stereo.hasDedicatedCueOutput()&&stereo.getTotalNumOutputChannels()==2,
          "two-output route restores stereo-only engine without enabling channel cue fallback");
    check(restored.setChannelType(1,ChannelType::sampler)&&restored.getChannelType(1)==ChannelType::sampler,"source slot can become a real sampler while idle");
    const auto stable=restored.getChannelId(1);check(restored.setChannelType(1,ChannelType::midiInstrument)&&restored.getChannelId(1)==stable,"source type changes preserve stable channel identity");
    {
        auto instrument=std::make_unique<MainPluginProcessor>();instrument->setPlayConfigDetails(2,2,48000,128);instrument->prepareToPlay(48000,128);
        param(*instrument,"master",0);param(*instrument,"masterBpm",120);
        const int index=instrument->addChannel(ChannelType::midiInstrument);instrument->setInstGainDispatched(index,.35f);
        check(instrument->beginMasterRecording(dir.getChildFile("instrument.wav")),"typed live instrument capture begins");
        instrument->queueChannelMidi(index,juce::MidiMessage::noteOn(3,60,(juce::uint8)90));
        juce::AudioBuffer<float> sound(2,128);
        for(int block=0;block<188;++block)
        {
            if(block==140)instrument->queueChannelMidi(index,juce::MidiMessage::noteOff(3,60,(juce::uint8)24));
            sound.clear();midi.clear();instrument->processBlock(sound,midi);
            // Pace the synthetic callback like a device. An unpaced tight loop
            // intentionally outruns the bounded disk FIFO and records drop gaps.
            juce::Thread::sleep(3);
        }
        instrument->stopMasterRecording();
        check(instrument->getRecorderDroppedBlockCount()==0,"live/export parity fixture captures without disk FIFO drops");
        const auto capture=juce::JSON::parse(instrument->getLastArrangementFile());const auto* captures=capture.getProperty("midiCapture",{}).getArray();
        check(captures&&captures->size()==1&&std::abs((float)(*captures)[0].getProperty("gain",0.f)-.35f)<1e-6f,"final capture preserves source instrument, gain and MIDI performance metadata");
        const auto printed=instrument->getLastDeckPrintedRecordingFile(instrument->getChannelSlot(index));
        std::unique_ptr<juce::AudioFormatReader> printReader(formats.createReaderFor(printed));
        juce::AudioBuffer<float> live(2,188*128);live.clear();if(printReader)printReader->read(&live,0,live.getNumSamples(),0,true,true);
        MobileLibraryStore library(dir.getChildFile("midi-library"));MobileArrangementView edit(*instrument,library);
        check(edit.openCapturedSession(instrument->getLastArrangementFile()),"captured typed MIDI opens in actual mobile arrangement");
        juce::File exported;edit.onExport=[&](juce::File file){exported=file;};edit.exportAudio();
        for(int i=0;i<1500&&edit.isExporting();++i)juce::MessageManager::getInstance()->runDispatchLoopUntil(5);
        std::unique_ptr<juce::AudioFormatReader> rendered(formats.createReaderFor(exported));
        juce::AudioBuffer<float> replay(2,188*128);replay.clear();if(rendered)rendered->read(&replay,0,replay.getNumSamples(),0,true,true);
        const auto expected=live.getRMSLevel(0,0,live.getNumSamples()),actual=replay.getRMSLevel(0,0,replay.getNumSamples());
        std::cout<<"synthetic live instrument RMS="<<expected<<" edited export RMS="<<actual<<'\n';
        check(expected>.001f&&actual>.001f&&std::abs(actual-expected)/expected<.02f,"live touch instrument -> capture -> mobile import -> export retains RMS within 2 percent");
    }
    std::cout<<passed<<" passed, "<<failed<<" failed (synthetic fixtures; no hardware latency claim)\n";
    return failed?1:0;
}
