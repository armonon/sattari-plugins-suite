from pathlib import Path
import hashlib
q=Path(__file__).resolve().parent;base=q.parents[1]/'autopitch-recovery/source/plugins/auto-pitch/tools/auto_pitch_au_recovery_probe.mm'
s=base.read_text();assert hashlib.sha256(base.read_bytes()).hexdigest()=='ed61cb53861a6434c4b53922709fadd0b0f4950d9069b857b2f38fc5c2ef062b'
s=s.replace('struct Config {int profile=0;','struct Config {int listeningPreset=-1;int profile=0;')
s=s.replace('    u.set("Neural Pitch",c.neural);\n}', '''    u.set("Neural Pitch",c.neural);
    if(c.listeningPreset>=0) {
        const int p=c.listeningPreset;
        if(p>2)throw std::runtime_error("unknown listening preset");
        u.set("Enable Correction",1);u.set("Style",p==2?2:p==1?1:0);
        u.set("Sound Source",0);u.set("Transpose to Key",0);
        u.set("Target Notes from MIDI",0);u.set("Neural Pitch",0);
        u.set("Do No Harm",p==2?0:1);u.set("Formant Preserve",1);
        u.setPlain("Amount",p==0?.85f:1.f);
        u.setPlain("Speed",p==0?.35f:p==1?.85f:1.f);
        u.setPlain("Humanize",p==0?.35f:0.f);
        u.setPlain("Preserve Vibrato",p==0?.5f:0.f);
        u.setPlain("Output Gain",0);u.setPlain("Reference Detune",0);
        u.set("Follow Song Reference",0);
        std::printf("LISTENING_PARAMETERS preset=%d style_index=%d sound_source=Wide scale=Chromatic amount_plain=%.2f speed_plain=%.2f humanize_plain=%.2f preserve_vibrato_plain=%.2f do_no_harm=%d formant_preserve=1 neural=0 output_gain_db=0 reference_hz=440 midi_target=0 auto_key=0 song_follow=0 input_gain_linear=.25 offline=%d block=%d\\n",p,p==2?2:p==1?1:0,p==0?.85:1.,p==0?.35:p==1?.85:1.,p==0?.35:0.,p==0?.5:0.,p==2?0:1,c.offline,c.block);
    }
}''')
addition=r'''
void writeNewAudio(const std::string& path,const Audio& source,double rate) {
    if(std::ifstream(path).good())throw std::runtime_error("refusing existing output file: "+path);
    writeAudio(path,source,rate);
}
void listening(const char* input,const std::string& prefix,double seconds) {
    if(!std::isfinite(seconds)||seconds<=0||seconds>120)throw std::runtime_error("listening duration must be0..120seconds");
    constexpr double rate=48000;
    Audio source=readAudio(input,rate,seconds);const size_t inputFrames=source.l.size();
    double sourcePeak=0;
    for(size_t i=0;i<inputFrames;++i){sourcePeak=std::max({sourcePeak,std::abs(double(source.l[i])),std::abs(double(source.r[i]))});source.l[i]*=.25f;source.r[i]*=.25f;}
    if(!std::isfinite(sourcePeak)||sourcePeak<=0)throw std::runtime_error("invalid/silent listening source");
    writeNewAudio(prefix+"-dry.wav",source,rate);
    std::printf("LISTENING_SOURCE frames=%zu rate=48000 original_peak=%.9g common_input_gain=.25 maximum_requested_seconds=%.6f mono_expanded_to_dual_mono_if_needed=1\n",inputFrames,sourcePeak,seconds);
    source.l.resize(inputFrames+size_t(rate),0);source.r.resize(source.l.size(),0);
    const char* names[]={"natural-studio","live-extreme","hard-studio"};
    for(int preset=0;preset<3;++preset) {
        Config c;c.listeningPreset=preset;c.profile=preset==1?1:0;c.block=preset==1?64:512;c.offline=true;
        const Result result=render(source,c);
        if(result.latency<0||size_t(result.latency)+inputFrames>result.audio.l.size())throw std::runtime_error("latency exceeds flushed listening tail");
        Audio aligned;aligned.l.assign(result.audio.l.begin()+result.latency,result.audio.l.begin()+result.latency+inputFrames);aligned.r.assign(result.audio.r.begin()+result.latency,result.audio.r.begin()+result.latency+inputFrames);
        writeNewAudio(prefix+"-"+names[preset]+"-raw.wav",result.audio,rate);
        writeNewAudio(prefix+"-"+names[preset]+".wav",aligned,rate);
        std::printf("LISTENING_RENDER preset=%s profile=%d latency_samples=%d latency_ms=%.9f trim_leading_samples=%d aligned_frames=%zu raw_frames=%zu peak=%.9g\n",names[preset],c.profile,result.latency,1000.*result.latency/rate,result.latency,aligned.l.size(),result.audio.l.size(),result.maxSample);
        verdict(result.maxSample>1e-8&&result.maxSample<.999,"listening-headroom-and-nonzero preset="+std::string(names[preset]));
    }
    std::printf("LISTENING_SCOPE evaluation_presets_not_a_claim_of_optimal_settings; frozen_common_input_gain_no_independent_loudness_normalization; float32WAV_no_output_clipping; aligned_outputs_trim_only_reported_PDC_after_one_second_zero_tail_flush; raw_outputs_retained; offline_renders_not_live_latency_demonstration; listener_judgment_required\n");
}
'''
s=s.replace('\nvoid stereoEdges() {',addition+'\nvoid stereoEdges() {')
needle='            if(requested=="stereo-edge")'
s=s.replace(needle,'''            if(requested=="listening"){if(argc!=5&&argc!=6)throw std::runtime_error("listening requires input WAV output-prefix [maximum-seconds]");listening(argv[3],argv[4],argc==6?std::stod(argv[5]):20.);std::printf("SUMMARY checks=%d failures=%d\\n",checks,failures);return failures?1:0;}
'''+needle)
(q/'au-listening-probe-v11.mm').write_text(s)
