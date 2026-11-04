#include "MainPluginProcessor.h"
#include "MobilePerformance.h"
#include "MobileDesignTokens.h"
#include "MobileArrangement.h"
#include "MobileLibrary.h"
#include <cmath>
#include <iostream>

namespace
{
int failed=0;
void check(bool ok,const char* message){std::cout<<(ok?"ok   ":"FAIL ")<<message<<'\n';if(!ok)++failed;}
float renderTail(InputBody& body,bool bypass,int channels=2)
{
    body.prepare(48000,512,channels);body.setLowLatency(bypass);
    juce::AudioBuffer<float> source(channels,512),scratch(channels,512);
    BlockContext context;context.inputAudio=&source;context.numSamples=128;
    float tail=0;bool finite=true;
    for(int block=0;block<150;++block)
    {
        source.clear();scratch.clear();
        if(block==0)for(int channel=0;channel<channels;++channel)source.setSample(channel,0,.4f);
        // Prepared capacity exceeds the current callback. FX must not consume it.
        for(int channel=0;channel<channels;++channel)
            for(int sample=128;sample<512;++sample)scratch.setSample(channel,sample,.125f);
        body.processInto(scratch,context);
        if(block>=75)tail=juce::jmax(tail,scratch.getMagnitude(0,128));
        if(block==149)check(scratch.getSample(0,511)==.125f,"voice effects respect actual callback length");
        finite=finite&&std::isfinite(scratch.getSample(0,0));
    }
    check(finite,"voice render remains finite");return tail;
}
bool phoneTargetsFit(juce::Component& component)
{
    if(auto* button=dynamic_cast<stemdeck::mobile::TouchButton*>(&component))
        if(button->getWidth()<44||button->getHeight()<44)return false;
    for(auto* child:component.getChildren())if(child->isVisible()&&!phoneTargetsFit(*child))return false;
    return true;
}
}
int main(int argc,char** argv)
{
    juce::ScopedJuceInitialiser_GUI juce;
    InputBody input;input.setReverbMix(.35f);input.setEchoMix(.5f);
    const auto wetTail=renderTail(input,false);
    check(wetTail>.05f,"built-in voice effects produce an audible delayed tail");
    check(renderTail(input,true)==0,"low-latency input bypasses all voice effect tails");
    check(renderTail(input,false,1)>.05f,"mono voice routes receive real effects");
    input.setEchoMix(std::numeric_limits<float>::quiet_NaN());
    input.setReverbMix(std::numeric_limits<float>::infinity());
    check(input.getEchoMix()==0&&input.getReverbMix()==0,"malformed wet controls fall back to dry");
    input.prepare(48000,128,2);input.setLowLatency(false);input.setCompThreshold(-18);input.setCompRatio(4);input.setCompAttack(1);
    juce::AudioBuffer<float> compSource(2,128),compOutput(2,128);BlockContext compContext;compContext.numSamples=128;compContext.inputAudio=&compSource;
    for(int c=0;c<2;++c)for(int s=0;s<128;++s)compSource.setSample(c,s,.8f);
    for(int block=0;block<40;++block){compOutput.clear();input.processInto(compOutput,compContext);}
    check(compOutput.getSample(0,127)<.3f&&compOutput.getSample(0,127)>.05f,"voice compressor reduces sustained peaks according to threshold and ratio");
    input.setLowLatency(true);compOutput.clear();input.processInto(compOutput,compContext);
    check(std::abs(compOutput.getSample(0,127)-.8f)<.0001f,"low-latency mode bypasses compressor without attenuating dry input");
    input.setLowLatency(false);input.setPerformanceFxBypassed(true);compOutput.clear();input.processInto(compOutput,compContext);
    check(std::abs(compOutput.getSample(0,127)-.8f)<.0001f,"performance safety bypass also releases the input compressor");

    MainPluginProcessor processor;processor.setPlayConfigDetails(2,2,48000,256);processor.prepareToPlay(48000,256);
    const int index=processor.addChannel(ChannelType::input);
    check(index>=0,"voice channel can be created");
    auto directory=juce::File::getSpecialLocation(juce::File::tempDirectory).getNonexistentChildFile("stemdeck-phone-voice",{},false);
    directory.createDirectory();check(processor.beginMasterRecording(directory.getChildFile("voice.wav")),"voice intent capture begins");
    processor.setInputEqDispatched(index,0,-6);processor.setInputEqDispatched(index,1,2);processor.setInputEqDispatched(index,2,-3);
    processor.setInputFilterDispatched(index,.65f);processor.setInputReverbDispatched(index,.3f);processor.setInputEchoDispatched(index,.4f);
    processor.setInputCompressorDispatched(index,0,-22);processor.setInputCompressorDispatched(index,1,3);processor.setInputCompressorDispatched(index,2,7);processor.setInputCompressorDispatched(index,3,120);
    processor.setInputArmedDispatched(index,true);
    processor.stopPad(2);
    auto events=processor.getIntentCaptureSnapshot();
    const auto id=processor.getChannelId(index);
    int voiceEffects=0;
    for(const auto& e:events)
        if(e.type==stemdeck::events::EventType::param&&e.scope.channel==id)
            switch(e.param.id)
            {
                case stemdeck::events::ParamId::eqLow:case stemdeck::events::ParamId::eqMid:case stemdeck::events::ParamId::eqHigh:
                case stemdeck::events::ParamId::filter:case stemdeck::events::ParamId::reverbMix:case stemdeck::events::ParamId::echoMix:++voiceEffects;break;
                case stemdeck::events::ParamId::inputCompThreshold:case stemdeck::events::ParamId::inputCompRatio:
                case stemdeck::events::ParamId::inputCompAttack:case stemdeck::events::ParamId::inputCompRelease:++voiceEffects;break;
                default:break;
            }
    check(voiceEffects>=10,"all ten input EQ/FX/compressor gestures enter the stable-channel intent stream");
    check(std::any_of(events.begin(),events.end(),[](const auto& e){return e.type==stemdeck::events::EventType::param&&e.param.id==stemdeck::events::ParamId::padStop&&e.param.index==2;}),"pad stop is captured as an indexed replayable intent");
    juce::AudioBuffer<float> audio(2,256);audio.clear();audio.setSample(0,0,.4f);audio.setSample(1,0,.4f);juce::MidiBuffer midi;processor.processBlock(audio,midi);processor.stopMasterRecording();
    juce::AudioFormatManager formats;formats.registerBasicFormats();
    std::unique_ptr<juce::AudioFormatReader> dryReader(formats.createReaderFor(processor.getMicRecordingTarget()));
    std::unique_ptr<juce::AudioFormatReader> printedReader(formats.createReaderFor(processor.getLastDeckPrintedRecordingFile(processor.getChannelSlot(index))));
    check(dryReader&&printedReader&&dryReader->lengthInSamples==printedReader->lengthInSamples,"dry safety and processed input takes share the same captured sample length");
    if(dryReader&&printedReader)
    {
        juce::AudioBuffer<float> dry(2,256),printed(2,256);dryReader->read(&dry,0,256,0,true,true);printedReader->read(&printed,0,256,0,true,true);
        check(std::abs(dry.getSample(0,0)-.4f)<.00001f&&std::abs(dry.getSample(0,1))<.00001f,"dry mic safety file preserves the device impulse before vocal processing");
        check(std::abs(printed.getSample(0,0)-dry.getSample(0,0))>.01f||std::abs(printed.getSample(0,1))>.0001f,"armed input print contains actual voice processing independently of dry safety");
    }
    const auto captured=juce::JSON::parse(processor.getLastArrangementFile());
    bool postFx=false;
    if(const auto* lanes=captured.getProperty("lanes",{}).getArray())
        for(const auto& lane:*lanes)
            if(lane.getProperty("type",{}).toString()=="input_lane")postFx=lane.getProperty("captureStage",{}).toString()=="post_fx";
    check(postFx,"canonical capture marks the processed voice lane as post-FX");
    {
        MobileLibraryStore library(directory.getChildFile("qa-library"));MobileArrangementView arrangement(processor,library);
        check(arrangement.openCapturedSession(processor.getLastArrangementFile()),"processed voice take opens in the canonical phone arrangement");
        const auto state=arrangement.captureState();const auto xml=juce::parseXML(state.getProperty("arrangementXml",{}).toString());
        const auto tree=xml?juce::ValueTree::fromXml(*xml):juce::ValueTree{};
        const auto lane=tree.getChildWithProperty("index",processor.getChannelSlot(index));
        check(lane.isValid()&&!lane.getChildWithName("DSPAUTO").isValid(),"printed vocal processing is not applied a second time by arrangement DSP automation");
    }
    auto* body=dynamic_cast<InputBody*>(processor.getChannelBody(index));
    check(body&&std::abs(body->getLowDb()+6)<.001f&&std::abs(body->getFilter()-.65f)<.001f&&std::abs(body->getEchoMix()-.4f)<.001f,"captured input events reach the actual input DSP");
    juce::MemoryBlock saved;processor.getStateInformation(saved);
    processor.setInputReverbDispatched(index,0);processor.setInputEchoDispatched(index,0);
    processor.setStateInformation(saved.getData(),(int)saved.getSize());
    body=dynamic_cast<InputBody*>(processor.getChannelBody(index));
    check(body&&std::abs(body->getReverbMix()-.3f)<.001f&&std::abs(body->getEchoMix()-.4f)<.001f&&std::abs(body->getMidDb()-2)<.001f,"voice EQ and built-in wet effects survive session restore");
    check(body&&!body->isMonitorEnabled(),"restoring vocal effects never turns monitoring on");
    check(body&&body->getCompThreshold()==-22&&body->getCompRatio()==3&&body->getCompAttack()==7&&body->getCompRelease()==120,"compressor controls survive session restore");
    if(body){body->setLowDb(0);body->setEchoMix(0);}
    for(const auto& event:events)if(event.type==stemdeck::events::EventType::param&&event.scope.channel==id)processor.applyEvent(event);
    check(body&&std::abs(body->getLowDb()+6)<.001f&&std::abs(body->getEchoMix()-.4f)<.001f,"captured vocal EQ/FX replay to the same input body");
    {
        MobilePerformancePanel panel(processor);
        for(int width:{320,390})
        {
            panel.setBounds(0,0,width,740);
            for(int page=0;page<4;++page)
            {
                if(page==0)panel.showDeck(0);else if(page==1)panel.showVoice(index);else if(page==2)panel.showPads();else panel.showMaster();
                juce::Image screenshot(juce::Image::ARGB,width,740,true);juce::Graphics graphics(screenshot);panel.paintEntireComponent(graphics,true);
                // Inactive categories intentionally have no layout. Visit every
                // real page rather than measuring hidden, zero-sized controls.
                const auto sections=page==0?juce::StringArray{"Wave","Cues","Loop","Level","EQ","FX","Stems","Tempo","Grid","Routing"}
                    :page==1?juce::StringArray{"Input","Tone","FX","Comp","Routing"}
                    :page==2?juce::StringArray{"Samples","XY","Scenes","Loop","Snapshots"}
                    :juce::StringArray{"Level","Monitor","FX","Mastering"};
                for(const auto& section:sections){panel.revealSection(section);check(phoneTargetsFit(panel),"every focused phone tools page preserves 44-point buttons at supported widths");}
                panel.revealSection(sections[0]);
                if(argc>1)
                {
                    const juce::File output(argv[1]);output.createDirectory();
                    const char* names[]={"deck","voice","pads","master"};
                    const auto file=output.getChildFile(juce::String(names[page])+"-"+juce::String(width)+".png");
                    auto stream=file.createOutputStream();if(stream){stream->setPosition(0);stream->truncate();juce::PNGImageFormat png;png.writeImageToStream(screenshot,*stream);}
                }
            }
        }
    }
    dryReader.reset();printedReader.reset();directory.deleteRecursively();
    std::cout<<"Failures: "<<failed<<'\n';return failed==0?0:1;
}
