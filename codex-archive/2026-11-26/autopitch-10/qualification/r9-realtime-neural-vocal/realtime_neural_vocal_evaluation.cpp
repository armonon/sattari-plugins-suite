// Evaluation only: actual fixed processors, asynchronous Neural Pitch, paired
// identical source samples. No detector or production policy is implemented here.
#include "PluginProcessor.h"
#include <juce_audio_formats/juce_audio_formats.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <iomanip>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {
using Processor = SattariAutoPitchAudioProcessor;
using Clock = std::chrono::steady_clock;
constexpr int blockSize = 128;
const char* profileNames[] = {"Studio", "Extreme", "Ultra", "Range"};
void parameter(Processor& p, const char* name, float value) {
    auto* v = p.parameters().getParameter(name);
    if (!v) throw std::runtime_error(std::string("missing parameter ") + name);
    v->setValueNotifyingHost(v->convertTo0to1(value));
}
struct Playhead : juce::AudioPlayHead {
    double sampleRate = 44100.; juce::int64 sample = 0;
    juce::Optional<PositionInfo> getPosition() const override {
        PositionInfo p; p.setTimeInSamples(sample); p.setTimeInSeconds(double(sample)/sampleRate);
        p.setIsPlaying(true); p.setIsRecording(false); p.setBpm(120.);
        p.setPpqPosition(2.*double(sample)/sampleRate); return p;
    }
};
struct Observed {
    double detectedMidi=0, targetMidi=0, wantedCents=0, appliedCents=0, confidence=0;
    bool voiced=false;
    Processor::NeuralPitchDiagnostics neural {0,0,0,0};
    double startWall=0, finishWall=0;
};
struct Row {
    int end=0; std::array<Observed,2> observed;
    double wakeLateness=0, pairDeadlineLateness=0;
};
void configure(Processor& p, Playhead& head, double rate, int profile, bool neural) {
    auto layout=p.getBusesLayout();
    layout.inputBuses.set(0,juce::AudioChannelSet::stereo());
    layout.outputBuses.set(0,juce::AudioChannelSet::stereo());
    for(int i=1;i<layout.inputBuses.size();++i) layout.inputBuses.set(i,juce::AudioChannelSet::disabled());
    if(!p.setBusesLayout(layout)) throw std::runtime_error("stereo layout refused");
    parameter(p,"autoKey",0); parameter(p,"followSongKey",0);
    parameter(p,"neuralPitch",neural?1.f:0.f); parameter(p,"liveMode",1);
    parameter(p,"extremeLive",0); parameter(p,"liveProfile",profile==3?1.f:0.f);
    parameter(p,"enableCorrection",1); parameter(p,"amount",1); parameter(p,"speed",.7f);
    parameter(p,"scale",2); parameter(p,"keyRoot",0); parameter(p,"humanize",0);
    parameter(p,"classicMode",0); parameter(p,"doNoHarm",0);
    p.setNonRealtime(false); head.sampleRate=rate; p.setPlayHead(&head);
    p.prepareToPlay(rate,blockSize);
    if(p.isNonRealtime()) throw std::runtime_error("processor unexpectedly offline");
#if JucePlugin_Enable_ARA
    if(p.isBoundToARA()) throw std::runtime_error("evaluation must not be bound to ARA");
#endif
    if(!p.neuralModelPresent()) throw std::runtime_error("embedded neural model unavailable");
}
void evaluate(const juce::File& input,const juce::File& output,int profile,
              std::array<std::ofstream,2>& manifests,std::ofstream& pairManifest) {
    juce::WavAudioFormat wav;
    std::unique_ptr<juce::AudioFormatReader> reader(wav.createReaderFor(new juce::FileInputStream(input),true));
    if(!reader||reader->numChannels!=1||reader->lengthInSamples<=0||reader->lengthInSamples>100000000)
        throw std::runtime_error("expected finite mono WAV");
    const double rate=reader->sampleRate; const int frames=int(reader->lengthInSamples);
    juce::AudioBuffer<float> source(1,frames);
    if(!reader->read(&source,0,frames,0,true,false)) throw std::runtime_error("WAV read failed");
    reader.reset();
    std::array<Playhead,2> heads;
    std::array<std::unique_ptr<Processor>,2> processors;
    for(int mode=0;mode<2;++mode) {
        processors[(size_t)mode]=std::make_unique<Processor>();
        configure(*processors[(size_t)mode],heads[(size_t)mode],rate,profile,mode==1);
    }
    const int total=((frames+int(std::ceil(rate*.2))+blockSize-1)/blockSize)*blockSize;
    const int points=total/blockSize;
    std::vector<Row> rows((size_t)points); // no telemetry allocation or disk I/O in paced loop
    std::array<juce::AudioBuffer<float>,2> blocks;
    std::array<juce::MidiBuffer,2> midi;
    for(auto& block:blocks) block.setSize(2,blockSize);
    std::array<double,2> peak {0,0}; std::array<bool,2> finite {true,true};
    const auto start=Clock::now();
    auto seconds=[&](Clock::time_point t){return std::chrono::duration<double>(t-start).count();};
    double maxWakeLateness=0,maxPairLateness=0; int pairMisses=0;
    for(int pos=0,index=0;pos<total;pos+=blockSize,++index) {
        for(int mode=0;mode<2;++mode) {
            blocks[(size_t)mode].clear(); midi[(size_t)mode].clear();
            const int copy=std::min(blockSize,frames-pos);
            if(copy>0) for(int ch=0;ch<2;++ch) blocks[(size_t)mode].copyFrom(ch,0,source,0,pos,copy);
            heads[(size_t)mode].sample=pos;
        }
        auto& row=rows[(size_t)index]; row.end=pos+blockSize;
        // Input quantum becomes available at its logical end. Preserve the
        // absolute source clock; late wakes/catch-up are recorded, never hidden
        // by changing logical timestamps, skipping audio or pausing the clock.
        const auto due=start+std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(row.end/rate));
        std::this_thread::sleep_until(due);
        row.wakeLateness=std::max(0.,std::chrono::duration<double>(Clock::now()-due).count());
        for(int mode:{1,0}) { // neural ON first: OFF adds no artificial inference waiting time
            auto& p=*processors[(size_t)mode]; auto& observed=row.observed[(size_t)mode];
            observed.startWall=seconds(Clock::now());
            p.processBlock(blocks[(size_t)mode],midi[(size_t)mode]);
            observed.finishWall=seconds(Clock::now());
            const auto debug=p.getDebugFrame();
            observed.detectedMidi=debug.detectedMidi; observed.targetMidi=debug.targetMidi;
            observed.wantedCents=debug.wantedCents; observed.appliedCents=debug.appliedCents;
            observed.confidence=debug.confidence; observed.voiced=debug.voiced;
            observed.neural=p.neuralPitchDiagnostics();
            finite[(size_t)mode] &= !p.isNonRealtime() && std::isfinite(debug.detectedMidi)
                && std::isfinite(debug.targetMidi) && std::isfinite(debug.wantedCents)
                && std::isfinite(debug.appliedCents) && std::isfinite(debug.confidence);
        }
        const double pairFinish=seconds(Clock::now());
        row.pairDeadlineLateness=std::max(0.,pairFinish-(row.end+blockSize)/rate);
        maxWakeLateness=std::max(maxWakeLateness,row.wakeLateness);
        maxPairLateness=std::max(maxPairLateness,row.pairDeadlineLateness);
        pairMisses+=row.pairDeadlineLateness>0.;
        for(int mode=0;mode<2;++mode) for(int ch=0;ch<2;++ch) for(int i=0;i<blockSize;++i) {
            const double x=blocks[(size_t)mode].getSample(ch,i);
            finite[(size_t)mode] &= std::isfinite(x); peak[(size_t)mode]=std::max(peak[(size_t)mode],std::abs(x));
        }
    }
    const double pacedWall=seconds(Clock::now());
    // Final counters below are exactly the snapshot at the last callback; do
    // not wait for post-stream inference and retroactively change a trace.
    sattari::dsp::LivePitchTracker full,fast;
    full.prepare(rate,profile==2?128.:70.,1100.,256); fast.prepare(rate,100.,1100.,128);
    const int fullWindow=full.analysisWindowSamples(),fullHop=full.analysisHopSamples();
    const int fastWindow=fast.analysisWindowSamples(),fastHop=fast.analysisHopSamples();
    const auto clip=input.getFileNameWithoutExtension().toStdString();
    for(int mode=0;mode<2;++mode) {
        const char* condition=mode==0?"off":"on";
        const auto file=output.getChildFile(condition).getChildFile(juce::String(clip)+"-"+profileNames[profile]+".csv");
        std::ofstream trace(file.getFullPathName().toStdString());
        if(!trace) throw std::runtime_error("cannot write trace");
        trace<<std::setprecision(17)<<"end_sample,end_seconds,nominal_center_seconds,nominal_fast_center_seconds,voiced,frequency_hz,confidence,target_midi,applied_cents,detected_midi,wanted_cents,inferred,consumed,used_for_fusion,stale_rejected,callback_start_wall_seconds,callback_finish_wall_seconds\n";
        for(const auto& row:rows) {
            const auto& o=row.observed[(size_t)mode]; const auto& n=o.neural;
            const int lastFullEnd=(row.end/fullHop)*fullHop,lastFastEnd=(row.end/fastHop)*fastHop;
            const double hz=o.voiced?440.*std::pow(2.,(o.detectedMidi-69.)/12.):0.;
            trace<<row.end<<','<<row.end/rate<<','<<(lastFullEnd-.5*(fullWindow+1))/rate<<','
                 <<(lastFastEnd-.5*(fastWindow+1))/rate<<','<<int(o.voiced)<<','<<hz<<','
                 <<o.confidence<<','<<o.targetMidi<<','<<o.appliedCents<<','<<o.detectedMidi<<','<<o.wantedCents<<','
                 <<n.inferred<<','<<n.consumed<<','<<n.usedForFusion<<','<<n.staleRejected<<','<<o.startWall<<','<<o.finishWall<<'\n';
        }
        const auto n=rows.back().observed[(size_t)mode].neural;
        const bool neuralOk=mode==0?(n.inferred==0&&n.consumed==0&&n.usedForFusion==0&&n.staleRejected==0)
                                  :(n.inferred>0&&n.consumed>0);
        manifests[(size_t)mode]<<std::setprecision(17)<<clip<<','<<profileNames[profile]<<','<<rate<<','<<frames<<','<<points<<','
            <<fullWindow<<','<<fullHop<<','<<fastWindow<<','<<fastHop<<','<<processors[(size_t)mode]->getLatencySamples()<<','
            <<peak[(size_t)mode]<<','<<int(finite[(size_t)mode])<<",2,"<<mode<<",0,1,"<<n.inferred<<','<<n.consumed<<','
            <<n.usedForFusion<<','<<n.staleRejected<<','<<int(neuralOk)<<'\n';
        manifests[(size_t)mode].flush();
        std::printf("NEURAL clip=%s profile=%s mode=%s model=1 inferred=%llu consumed=%llu used=%llu stale=%llu valid=%d\n",clip.c_str(),profileNames[profile],condition,
            (unsigned long long)n.inferred,(unsigned long long)n.consumed,(unsigned long long)n.usedForFusion,(unsigned long long)n.staleRejected,int(neuralOk));
        processors[(size_t)mode]->releaseResources(); processors[(size_t)mode]->setPlayHead(nullptr);
        if(!finite[(size_t)mode]||!neuralOk) throw std::runtime_error("nonfinite output, offline mode, or missing/disabled inference contract");
    }
    const auto timingFile=output.getChildFile("timing").getChildFile(juce::String(clip)+"-"+profileNames[profile]+".csv");
    std::ofstream timing(timingFile.getFullPathName().toStdString());
    if(!timing) throw std::runtime_error("cannot write timing trace");
    timing<<std::setprecision(17)<<"end_sample,end_seconds,wake_lateness_seconds,pair_deadline_lateness_seconds,on_start_seconds,on_finish_seconds,off_start_seconds,off_finish_seconds\n";
    for(const auto& r:rows) timing<<r.end<<','<<r.end/rate<<','<<r.wakeLateness<<','<<r.pairDeadlineLateness<<','<<r.observed[1].startWall<<','<<r.observed[1].finishWall<<','<<r.observed[0].startWall<<','<<r.observed[0].finishWall<<'\n';
    pairManifest<<std::setprecision(17)<<clip<<','<<profileNames[profile]<<','<<rate<<','<<frames<<','<<points<<','<<total/rate<<','<<pacedWall<<','<<maxWakeLateness<<','<<maxPairLateness<<','<<pairMisses<<'\n'; pairManifest.flush();
    std::printf("PASS clip=%s profile=%s logical_seconds=%.6f paced_wall_seconds=%.6f pair_misses=%d max_pair_lateness=%.9f\n",clip.c_str(),profileNames[profile],total/rate,pacedWall,pairMisses,maxPairLateness); std::fflush(stdout);
}
}
int main(int argc,char** argv) {
    juce::ScopedJuceInitialiser_GUI init;
    try {
        if(argc!=3) throw std::runtime_error("usage: realtime_neural_evaluation CORPUS_ROOT NEW_OUTPUT_DIR");
        const juce::File corpus{juce::String(argv[1])},out{juce::String(argv[2])};
        if(out.exists()) throw std::runtime_error("refusing to overwrite existing evaluation directory");
        if(!out.createDirectory()) throw std::runtime_error("cannot create output directory");
        for(const char* sub:{"off","on","timing"}) if(!out.getChildFile(sub).createDirectory()) throw std::runtime_error("cannot create trace directory");
        std::array<std::ofstream,2> manifests;
        for(int mode=0;mode<2;++mode) {
            manifests[(size_t)mode].open(out.getChildFile(mode==0?"off/manifest.csv":"on/manifest.csv").getFullPathName().toStdString());
            if(!manifests[(size_t)mode]) throw std::runtime_error("cannot write condition manifest");
            manifests[(size_t)mode]<<"clip,profile,rate,input_frames,points,full_window,full_hop,fast_window,fast_hop,latency,output_peak,finite,center_schema,neural_enabled,non_realtime,model_present,inferred,consumed,used_for_fusion,stale_rejected,neural_contract\n";
        }
        std::ofstream pairManifest(out.getChildFile("paired-manifest.csv").getFullPathName().toStdString());
        if(!pairManifest) throw std::runtime_error("cannot write paired manifest");
        pairManifest<<"clip,profile,rate,input_frames,points,logical_seconds,paced_wall_seconds,max_wake_lateness_seconds,max_pair_lateness_seconds,pair_deadline_misses\n";
        for(int clip=1;clip<=40;++clip) for(int profile:{2,3})
            evaluate(corpus.getChildFile("Audio/vocadito_"+juce::String(clip)+".wav"),out,profile,manifests,pairManifest);
        return 0;
    } catch(const std::exception& e) {std::fprintf(stderr,"FAIL: %s\n",e.what());return 1;}
}
