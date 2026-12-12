#include <array>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <vector>
#include "scale-masks.inc"

namespace juce { int roundToInt(double x) { return int(std::round(x)); } }
struct Value { float value=0; float load() const { return value; } };
struct Parameters {
    Value midi, edits;
    Value* getRawParameterValue(const char* id) { return std::strcmp(id,"midiTarget")==0 ? &midi : &edits; }
};
struct Probe {
    struct PitchFrame { double midi=0,targetMidi=0,correctionCents=0; bool voiced=true; int targetContext=0; };
    Parameters apvts;
    bool targetHysteresisEnabled=true;
    int heldTargetMidi=-1,heldTargetContext=-1;
    double heldTargetAwaySec=0,heldTargetSilentSec=0;
    void applyTargetHysteresis(PitchFrame&,double);
};
#include "method.inc"

int failures=0, checks=0, stepCovariant=0, stepNoncovariant=0;
void check(bool value,const char* name) {
    ++checks;
    if(!value) { ++failures; std::printf("FAIL %s\n",name); }
}
int snap(double midi,int root,int scale,int enabled=4095) {
    // Mirrors nearestScaleMidi followed by correctionTargetForMidi's mask
    // fallback, including the source's ascending/down-first tie breaks.
    const auto inScale=[&](int note){return (scaleMasks[(size_t)scale]&(1u<<(((note-root)%12+12)%12)))!=0;};
    const auto permitted=[&](int note){return (enabled&(1u<<((note%12+12)%12)))!=0;};
    int centre=int(std::round(midi)),target=centre;double distance=1e9;
    if(scale!=2)for(int note=centre-12;note<=centre+12;++note) {
        if(!inScale(note))continue;
        const double candidate=std::abs(note-midi);
        if(candidate<distance){distance=candidate;target=note;}
    }
    if(enabled!=0&&!permitted(target)) {
        int selected=target;
        for(int radius=1;radius<=12&&!permitted(selected);++radius) {
            if(inScale(target-radius)&&permitted(target-radius)){selected=target-radius;break;}
            if(inScale(target+radius)&&permitted(target+radius)){selected=target+radius;break;}
        }
        target=selected;
    }
    return target;
}
Probe::PitchFrame frame(double pitch,int root,int scale,int enabled=4095) {
    Probe::PitchFrame f;f.midi=pitch;f.targetMidi=snap(pitch,root,scale,enabled);
    f.correctionCents=100*(f.targetMidi-f.midi);
    f.targetContext=root|(scale<<4)|(enabled<<9);return f;
}
int main() {
    const std::array<double,3> hops{64./44100,128./48000,256./96000};
    for(int root=0;root<12;++root)for(int scale=0;scale<13;++scale)for(int mask:{4095,0x555,0xaaa}) {
        // Skip a mask/scale pair with no common legal pitch class.
        bool legal=false;
        for(int note=48;note<60;++note)legal|=(scaleMasks[(size_t)scale]&(1u<<((note-root+120)%12)))&&(mask&(1u<<(note%12)));
        if(!legal)continue;
        for(double hop:hops)for(int shift:{-12,12,24}) {
            Probe a,b;
            std::vector<double> trajectory;
            for(int i=0;i<200;++i)trajectory.push_back(60.+3.*std::sin(i*.071)+.17*std::sin(i*.43));
            for(double pitch:trajectory) {
                auto fa=frame(pitch,root,scale,mask),fb=frame(pitch+shift,root,scale,mask);
                a.applyTargetHysteresis(fa,hop);b.applyTargetHysteresis(fb,hop);
                check(std::abs(fb.targetMidi-fa.targetMidi-shift)<1e-9 && std::abs(fb.correctionCents-fa.correctionCents)<1e-9,"whole_history_octave_covariance");
                check(std::abs(a.heldTargetAwaySec-b.heldTargetAwaySec)<1e-12,"translated_hold_age");
            }
        }
        std::vector<int> notes;
        for(int note=48;note<=72;++note)if(snap(note,root,scale,mask)==note)notes.push_back(note);
        for(size_t j=1;j<notes.size();++j)for(int direction:{-1,1})for(int shift:{-24,-12,12,24}) {
            const int low=notes[j-1],high=notes[j];
            const int held=direction>0?low:high;
            const double midpoint=.5*(low+high),pitch=midpoint+direction*.125;
            Probe base;auto init=frame(held,root,scale,mask);base.applyTargetHysteresis(init,.01);
            auto heldFrame=frame(pitch,root,scale,mask);base.applyTargetHysteresis(heldFrame,.01);
            check(heldFrame.targetMidi==held,"inside_margin_retains_prior_note");
            const int expected=snap(pitch+shift,root,scale,mask);
            Probe jumped=base;auto after=frame(pitch+shift,root,scale,mask);jumped.applyTargetHysteresis(after,.01);
            const double margin=std::abs(after.midi-held)-std::abs(after.midi-expected);
            if(margin>.5)check(after.targetMidi==expected,"octave_jump_releases_distant_absolute_target");
            if(snap(pitch,root,scale,mask)!=held) { if(after.targetMidi==heldFrame.targetMidi+shift)++stepCovariant;else ++stepNoncovariant; }
            // Starting exactly on the held note creates no residual hold conflict.
            Probe exact;auto first=frame(held,root,scale,mask);exact.applyTargetHysteresis(first,.01);
            auto toggle=frame(held+shift,root,scale,mask);exact.applyTargetHysteresis(toggle,.01);
            check(toggle.targetMidi==first.targetMidi+shift,"exact_note_octave_toggle");
            // Other interval changes have the same documented margin rule.
            for(int interval:{-7,-5,-2,2,5,7}) {
                Probe real=base;auto changed=frame(pitch+interval,root,scale,mask);
                const auto nearest=changed.targetMidi;
                const double realMargin=std::abs(changed.midi-held)-std::abs(changed.midi-nearest);
                real.applyTargetHysteresis(changed,.01);
                if(realMargin>.5)check(changed.targetMidi==nearest,"genuine_interval_nearest_switch");
            }
        }
    }
    for(double hop:hops)for(double margin:{.48,.50,.52}) {
        Probe p;auto init=frame(60,0,2);p.applyTargetHysteresis(init,hop);
        // Held60 versus nearest61: margin=2*(pitch-60)-1.
        const double pitch=60.+.5*(1.+margin);auto f=frame(pitch,0,2);p.applyTargetHysteresis(f,hop);
        check(f.targetMidi==(margin>.5?61:60),"switch_margin_strict_boundary");
        if(margin<=.5) {
            int count=1;
            while(p.heldTargetMidi==60 && count<1000){f=frame(pitch,0,2);p.applyTargetHysteresis(f,hop);++count;}
            check(count*hop>=.120-1e-12 && (count-1)*hop<.120+1e-12,"bounded_120ms_hold");
        }
    }
    for(int overrideType:{0,1,2}) {
        Probe p;auto initial=frame(60,0,2);p.applyTargetHysteresis(initial,.01);
        if(overrideType==0)p.apvts.midi.value=1;
        if(overrideType==1)p.apvts.edits.value=1;
        if(overrideType==2)p.targetHysteresisEnabled=false;
        auto supplied=frame(60.6,0,2);supplied.targetMidi=77;supplied.correctionCents=1640;
        p.applyTargetHysteresis(supplied,.01);
        check(supplied.targetMidi==77&&supplied.correctionCents==1640&&p.heldTargetMidi==-1,"explicit_target_bypass");
    }
    for(double silentDuration:{.10,.16}) {
        Probe p;auto initial=frame(60,0,2);p.applyTargetHysteresis(initial,.01);
        auto silent=initial;silent.voiced=false;p.applyTargetHysteresis(silent,silentDuration);
        auto resumed=frame(60.6,0,2);p.applyTargetHysteresis(resumed,.01);
        check(resumed.targetMidi==(silentDuration>.150?61:60),"phrase_silence_reset");
    }
    {
        Probe p;auto initial=frame(60,0,2);p.applyTargetHysteresis(initial,.01);
        auto changed=frame(60.6,0,2);++changed.targetContext;p.applyTargetHysteresis(changed,.01);
        check(changed.targetMidi==61,"changed_context_releases_hold");
    }
    // Extra read-only diagnostics added after the initial review, without
    // changing the registered production-contract expectations.
    for(int shift:{-24,-12,12,24})for(double epsilon:{-1.e-7,0.,1.e-7}) {
        Probe a,b;auto fa=frame(60.5+epsilon,0,2),fb=frame(60.5+epsilon+shift,0,2);
        a.applyTargetHysteresis(fa,.005);b.applyTargetHysteresis(fb,.005);
        check(fb.targetMidi-fa.targetMidi==shift,"midpoint_translation_ties");
    }
    {
        Probe p;auto init=frame(60,0,2);p.applyTargetHysteresis(init,.005);
        auto before=frame(60.625,0,2);p.applyTargetHysteresis(before,.005);
        auto after=frame(72.625,0,2);p.applyTargetHysteresis(after,.005);
        std::printf("DIAGNOSTIC exact_octave input_delta=12 target_delta=%.3f wanted_cents_before=%.3f wanted_cents_after=%.3f\n",after.targetMidi-before.targetMidi,before.correctionCents,after.correctionCents);
    }
    {
        Probe p;auto init=frame(60,0,2);p.applyTargetHysteresis(init,.005);
        int count=0;Probe::PitchFrame f;
        while(p.heldTargetMidi==60&&count<100){f=frame(60.+(count%2?.625:-.625),0,2);p.applyTargetHysteresis(f,.005);++count;}
        std::printf("DIAGNOSTIC alternating_candidates longest_same_candidate_ms=5 cumulative_away_ms=%.3f selected_target=%.3f\n",count*5.,f.targetMidi);
    }
    std::printf("SUMMARY contract_checks=%d failures=%d midphrase_hold_step_covariant=%d midphrase_hold_step_noncovariant=%d\n",checks,failures,stepCovariant,stepNoncovariant);
    return failures?1:0;
}
