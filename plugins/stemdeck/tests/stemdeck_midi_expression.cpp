#include "MidiCapture.h"
#include "MidiClipPlayer.h"
#include "MidiInstrumentBody.h"
#include "SamplerBody.h"
#include "MainPluginEditor.h"
#include <iostream>
#include <cmath>

struct StemDeckArrangementTestAccess
{
    static bool printedFallback(const juce::File& file,const juce::File& sample)
    {
        auto json=juce::JSON::parse(file);auto* root=json.getDynamicObject();if(!root)return false;auto capture=json.getProperty("midiCapture",{})[0];capture.getDynamicObject()->setProperty("usePrintedAudio",true);capture.getDynamicObject()->setProperty("gain",.25);
        auto* lane=new juce::DynamicObject();lane->setProperty("type","instrument_lane");lane->setProperty("name","Instrument C");lane->setProperty("slotIndex",2);lane->setProperty("renderedAudio",sample.getFullPathName());lane->setProperty("captureStage","post_fx");juce::Array<juce::var> lanes;lanes.add(juce::var(lane));root->setProperty("lanes",lanes);file.replaceWithText(juce::JSON::toString(json));
        juce::AudioFormatManager formats;formats.registerBasicFormats();juce::AudioThumbnailCache cache(4);MainPluginEditor::ArrangementRecorderView view;view.initialise(formats,cache);if(!view.setArrangementFromCapture(file,"test"))return false;
        if(view.midiClips[2].size()!=1||view.clips[2].size()!=1||view.midiClips[2][0].active||!view.editAuto[2].empty())return false;
        auto state=view.toState();view.fromState(state);if(view.midiClips[2][0].active||!view.midiClips[2][0].usePrintedAudio)return false;
        if(!view.activateMidiClip(2,0)||view.clips[2][0].active||!view.midiClips[2][0].active||view.midiClips[2][0].usePrintedAudio)return false;
        return view.clips[2][0].file==sample&&std::abs(view.midiLaneAutomation(2).gainAutomation.front().second-.25f)<.001f;
    }
    static bool roundTrip(const juce::File& capture,const juce::File& sample)
    {
        juce::AudioFormatManager formats;formats.registerBasicFormats();juce::AudioThumbnailCache cache(4);
        MainPluginEditor::ArrangementRecorderView view;view.initialise(formats,cache);
        if(!view.setArrangementFromCapture(capture,"test"))return false;
        if(view.midiClips[2].empty()||!view.clips[2].empty())return false;
        auto state=view.toState();MainPluginEditor::ArrangementRecorderView restored;restored.initialise(formats,cache);restored.fromState(state);
        const auto& clips=restored.midiClips[2];if(clips.size()!=1)return false;
        return clips[0].notes.size()==2&&clips[0].notes[0].channel==2&&clips[0].notes[0].releaseVelocity==45&&clips[0].expression.size()==4&&clips[0].samplerFile==sample&&clips[0].rootNote==60;
    }
};
namespace {
int failures=0;void check(bool ok,const char* text){std::cout<<(ok?"PASS ":"FAIL ")<<text<<std::endl;if(!ok)++failures;}
float rms(const juce::AudioBuffer<float>& b,int from=2400,int count=12000){return b.getRMSLevel(0,from,juce::jmin(count,b.getNumSamples()-from));}
double frequency(const juce::AudioBuffer<float>& b,int from=2400,int count=12000){int crossings=0;for(int i=from+1;i<from+count;++i)if(b.getSample(0,i-1)<=0&&b.getSample(0,i)>0)++crossings;return crossings*48000.0/count;}
juce::AudioBuffer<float> synth(int bend=8192,int expression=127,bool sustain=false)
{MidiVoiceEngine e;e.prepare(48000);juce::AudioBuffer<float> b(2,24000);b.clear();e.handle(0xe1,bend&127,bend>>7);e.handle(0xb1,11,expression);e.handle(0x91,69,100);e.handle(0xb1,64,sustain?127:0);if(sustain)e.handle(0x81,69,0);e.render(b,0,b.getNumSamples());return b;}
juce::File sampleFile(const juce::File& root)
{auto f=root.getChildFile("original.wav");juce::AudioBuffer<float> b(2,48000);for(int i=0;i<48000;++i)for(int c=0;c<2;++c)b.setSample(c,i,.3f*std::sin((float)(i*220*juce::MathConstants<double>::twoPi/48000)));std::unique_ptr<juce::OutputStream> s=f.createOutputStream();juce::WavAudioFormat wav;auto w=wav.createWriterFor(s,juce::AudioFormatWriterOptions().withSampleRate(48000).withNumChannels(2).withBitsPerSample(24));if(!w||!w->writeFromAudioSampleBuffer(b,0,b.getNumSamples()))return {};return f;}
}
int main()
{
    juce::ScopedJuceInitialiser_GUI gui;auto root=juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("stemdeck-midi-"+juce::Uuid().toString());root.createDirectory();
    auto capture=std::make_unique<MidiCapture>();capture->beginTake();juce::MidiBuffer midi;
    midi.addEvent(juce::MidiMessage::noteOn(2,69,(juce::uint8)100),0);midi.addEvent(juce::MidiMessage::noteOn(3,69,(juce::uint8)80),20);
    midi.addEvent(juce::MidiMessage::controllerEvent(2,64,127),30);midi.addEvent(juce::MidiMessage::pitchWheel(2,12000),40);midi.addEvent(juce::MidiMessage::channelPressureChange(2,91),50);midi.addEvent(juce::MidiMessage::aftertouchChange(3,69,70),60);
    midi.addEvent(juce::MidiMessage::noteOff(2,69,(juce::uint8)45),4800);midi.addEvent(juce::MidiMessage::noteOff(3,69,(juce::uint8)22),9600);
    capture->captureBlock(midi,0,2);capture->endTake();auto notes=capture->takeNotes(48000,120,12000);auto expression=capture->takeExpression(48000,120);
    check(notes.size()==2&&notes[0].channel==2&&notes[1].channel==3&&notes[0].lengthBeats<notes[1].lengthBeats&&notes[0].releaseVelocity==45,"capture pairs equal pitches independently by MIDI channel and preserves release velocity");
    check(expression.size()==4&&expression[0].status==0xb1&&expression[1].status==0xe1&&expression[2].status==0xd1&&expression[3].status==0xa2&&expression[0].sourceSlot==2,"capture preserves sustain, bend, channel pressure, poly pressure and source slot");
    const auto mid=root.getChildFile("take.mid");check(capture->exportMidi(mid,48000,120,12000).wasOk(),"standard MIDI file exports");juce::FileInputStream stream(mid);juce::MidiFile smf;bool read=smf.readFrom(stream);int controllers=0,channels=0;if(read)for(int track=0;track<smf.getNumTracks();++track)for(int i=0;i<smf.getTrack(track)->getNumEvents();++i){auto m=smf.getTrack(track)->getEventPointer(i)->message;if(m.isController()||m.isPitchWheel()||m.isChannelPressure()||m.isAftertouch())++controllers;if(m.isNoteOn())channels|=1<<m.getChannel();}check(read&&controllers==4&&channels==((1<<2)|(1<<3)),"MIDI file readback retains expression and distinct note channels");
    auto a=synth(),b=synth(16383),quiet=synth(8192,64);check(std::abs(frequency(a)-440)<5&&std::abs(frequency(b)/frequency(a)-std::pow(2.,2./12))<.015,"rendered pitch bend raises actual fundamental by two semitones");check(std::abs(rms(quiet)/rms(a)-64./127)<.01,"CC11 changes rendered level");
    MidiVoiceEngine pressure;pressure.prepare(48000);pressure.handle(0x91,69,100);pressure.handle(0xd1,127,0);juce::AudioBuffer<float> pressureAudio(2,24000);pressureAudio.clear();pressure.render(pressureAudio,0,24000);check(rms(pressureAudio)>rms(a)*1.15f,"channel pressure audibly changes instrument response");
    auto pedal=synth(8192,127,true);check(rms(pedal)>.02,"sustain holds sound after key release");MidiVoiceEngine voice;voice.prepare(48000);voice.handle(0x90,69,100);voice.handle(0xb0,64,127);voice.handle(0x80,69,0);juce::AudioBuffer<float> tail(2,24000);tail.clear();voice.render(tail,0,12000);voice.handle(0xb0,64,0);voice.render(tail,12000,12000);check(tail.getRMSLevel(0,22000,2000)<1.e-6&&!voice.isActive(),"pedal release ends sustained voice without stuck notes");
    MidiInstrumentBody instrument;instrument.prepare(48000,256,2);instrument.setMidiChannel(3);juce::AudioBuffer<float> block(2,256);block.clear();juce::MidiBuffer wrong;wrong.addEvent(juce::MidiMessage::noteOn(2,69,(juce::uint8)100),0);BlockContext context{};context.numSamples=256;context.midi=&wrong;instrument.processInto(block,context);check(block.getMagnitude(0,256)==0&&!instrument.hasReceivedMidi(),"instrument channel filter rejects wrong-channel notes and activity");
    const auto sample=sampleFile(root);auto loaded=MidiSampleData::load(sample);check(loaded&&loaded->audio.getNumSamples()==48000,"sampler decodes resident source off audio thread");
    SamplerBody sampler;sampler.prepare(48000,24000,2);auto resident=std::make_shared<DeckPlayer::LoadedAudio>();resident->audio=loaded->audio;resident->sourceSampleRate=48000;resident->path=sample.getFullPathName();check(sampler.setLoadedAudio(resident),"sampler accepts bounded resident audio");sampler.setRootNote(60);juce::MidiBuffer keys;keys.addEvent(juce::MidiMessage::noteOn(1,72,(juce::uint8)100),0);juce::AudioBuffer<float> sampled(2,24000);sampled.clear();context.numSamples=24000;context.midi=&keys;sampler.processInto(sampled,context);check(std::abs(frequency(sampled)-440)<5&&sampler.getPath()==sample.getFullPathName(),"pitched sampler note transposes source octave and preserves source reference");
    auto player=std::make_unique<MidiClipPlayer>();player->prepare(48000,256);std::vector<MidiClipPlayer::SourceNote> source{{0,69,0,1,100,2,45}};std::vector<MidiClipPlayer::SourceExpression> controls{{0,0,0xe1,127,127},{0,0,0xb1,64,127},{0,1.5,0xb1,64,0}};check(player->setSequence(source,controls,120),"immutable note/controller schedule builds");juce::AudioBuffer<float> chased(2,256);chased.clear();player->process(chased,30000,256);check(chased.getMagnitude(0,256)>.01,"seek chases held pedal voice and controller state");chased.clear();player->process(chased,47000,256);check(chased.getMagnitude(0,256)<1.e-6,"seek after pedal release contains no stale note");
    MidiClipPlayer::LaneAutomation automation;automation.lane=0;automation.gainAutomation={{0,.25f}};auto dry=std::make_unique<MidiClipPlayer>();dry->prepare(48000,256);dry->setSequence(source,{},120);player->setSequence(source,{},120,{}, {automation});juce::AudioBuffer<float> db(2,256),wb(2,256);db.clear();wb.clear();dry->process(db,10000,256);player->process(wb,10000,256);check(std::abs(wb.getRMSLevel(0,0,256)/db.getRMSLevel(0,0,256)-.25f)<.001,"MIDI arrangement applies captured lane gain once");
    auto json=root.getChildFile("capture.json");json.replaceWithText("{\"schema\":\"SattariStemDeck.arrangement.v3\",\"lanes\":[]}");check(capture->appendToArrangement(json,48000,120,12000,2,sample).wasOk(),"capture appends portable notes/controllers/source metadata");check(StemDeckArrangementTestAccess::roundTrip(json,sample),"canonical capture import and XML save/reopen preserve notes, expression, channels and sampler reference");
    check(StemDeckArrangementTestAccess::printedFallback(json,sample),"routed take defaults to preserved print, survives reopen, and explicit MIDI activation replaces print once");
    root.deleteRecursively();std::cout<<"Failures: "<<failures<<std::endl;return failures?1:0;
}
