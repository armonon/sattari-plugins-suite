#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <limits>
#include <string>
#include <vector>

namespace juce {
using String=std::string;
struct StringArray : std::vector<String> {
    using std::vector<String>::vector;
    int size() const { return int(std::vector<String>::size()); }
    int indexOf(const String& value) const {
        auto found=std::find(begin(),end(),value);
        return found==end()?-1:int(found-begin());
    }
};
template<class T>T jlimit(T low,T high,T value){return std::clamp(value,low,high);}
template<class T>T jmax(T a,T b){return std::max(a,b);}
}
#include "source-scales.inc"
#include "source-helpers.inc"
struct Value { float value=0;float load() const{return value;} };
struct Parameters {Value midi;const Value* getRawParameterValue(const char*) const{return &midi;} };
struct Probe {
    struct KeyOrigin {int root=0,scale=0;};
    Parameters apvts;
    std::atomic<int> midiTargetNote{-1};
    int baselineTargetForMidi(double,const KeyOrigin&,int)const;
    int correctionTargetForMidi(double,const KeyOrigin&,int)const;
};
#include "baseline-method.inc"
#include "patched-method.inc"

// Independent brute-force oracle: enumerate a wide absolute MIDI range,
// instead of reproducing production's rounded-anchor +/-12 search.
int oracle(double source,int root,int scale,int mask,bool midiOn,int held) {
    const auto allowed=[&](int note){const int degree=(note-root)%12;return (scaleMasks[(size_t)scale]&(1u<<((degree+12)%12)))!=0;};
    int unmasked=int(std::round(source));
    if(scale!=2) {
        double best=1e9;
        for(int note=-256;note<=256;++note)if(allowed(note)) {
            const double distance=std::abs(source-note);
            if(distance<best){best=distance;unmasked=note;}
        }
    }
    const bool forced=midiOn&&held>=0;
    if(forced)unmasked=held;
    const auto enabled=[&](int note){return (mask&(1u<<((note%12+12)%12)))!=0;};
    if(mask==0||enabled(unmasked))return unmasked;
    double best=1e9;int target=unmasked;
    for(int note=-256;note<=256;++note)if(allowed(note)&&enabled(note)&&(!forced||(note>=0&&note<=127))) {
        const double distance=std::abs((forced?double(held):source)-note);
        if(distance<best){best=distance;target=note;}
    }
    return target;
}

int main() {
    std::vector<int> masks{0,4095,0x555,0xaaa};
    for(int pc=0;pc<12;++pc) {
        masks.push_back(1<<pc);
        masks.push_back((1<<pc)|(1<<((pc+1)%12)));
        masks.push_back((1<<pc)|(1<<((pc+6)%12)));
    }
    std::sort(masks.begin(),masks.end());masks.erase(std::unique(masks.begin(),masks.end()),masks.end());
    int cases=0,baselineFailures=0,patchedFailures=0,unaffectedFailures=0,forcedFailures=0,boundaryChanges=0,boundaryFailures=0,fullMidiCases=0;
    for(int root=0;root<12;++root)for(int scale=0;scale<13;++scale)for(int mask:masks)
    for(double anchor:{-60.,-12.,0.,48.,60.,108.})for(double fraction:{-.75,-.5,-.25,0.,.2,.25,.5,.75})
    for(int mode=0;mode<5;++mode) {
        const double source=anchor+fraction;
        const bool midiOn=mode>=2;const int held=mode==0?-1:mode==1?61:mode==2?0:mode==3?61:127;
        Probe p;p.apvts.midi.value=midiOn?1:0;p.midiTargetNote.store(held);
        const Probe::KeyOrigin key{root,scale};
        const int old=p.baselineTargetForMidi(source,key,mask),now=p.correctionTargetForMidi(source,key,mask);
        const int expected=oracle(source,root,scale,mask,midiOn,held);
        ++cases;
        if(old!=expected) {
            ++baselineFailures;
            if(baselineFailures<=8)std::printf("BASELINE_FAIL root=%d scale=%d mask=%d source=%.4f forced=%d held=%d actual=%d expected=%d\n",root,scale,mask,source,int(midiOn),held,old,expected);
        }
        if(now!=expected) {
            ++patchedFailures;
            if(patchedFailures<=8)std::printf("PATCH_FAIL root=%d scale=%d mask=%d source=%.4f forced=%d held=%d actual=%d expected=%d\n",root,scale,mask,source,int(midiOn),held,now,expected);
        }
        if((mask==0||mask==4095)&&now!=old)++unaffectedFailures;
        if(midiOn&&held>=12&&held<=115&&now!=old)++forcedFailures;
        if(midiOn&&now!=old)++boundaryChanges;
        if(midiOn&&(now<0||now>127))++boundaryFailures;
    }
    for(int root=0;root<12;++root)for(int scale=0;scale<13;++scale)for(int mask:masks)
    for(int held=0;held<=127;++held)for(double source:{-60.2,108.2}) {
        Probe p;p.apvts.midi.value=1;p.midiTargetNote.store(held);const Probe::KeyOrigin key{root,scale};
        const int old=p.baselineTargetForMidi(source,key,mask),now=p.correctionTargetForMidi(source,key,mask);
        const int expected=oracle(source,root,scale,mask,true,held);
        ++cases;++fullMidiCases;
        baselineFailures+=old!=expected;patchedFailures+=now!=expected;
        if(held>=12&&held<=115&&now!=old)++forcedFailures;
        if(now!=old)++boundaryChanges;
        if(now<0||now>127)++boundaryFailures;
        if(now!=p.correctionTargetForMidi(double(held),key,mask))++forcedFailures;
        if((mask==0||mask==4095)&&now!=old)++unaffectedFailures;
    }
    Probe example;const Probe::KeyOrigin chromatic{0,2};
    std::printf("EXAMPLE source=61.2 mask=C_D baseline=%d patched=%d\n",example.baselineTargetForMidi(61.2,chromatic,(1<<0)|(1<<2)),example.correctionTargetForMidi(61.2,chromatic,(1<<0)|(1<<2)));
    std::printf("SUMMARY cases=%d roots=12 scales=13 masks=%zu baseline_oracle_failures=%d patched_oracle_failures=%d mask0_or_all_enabled_changes=%d interior_midi_or_studio_live_anchor_changes=%d intentional_boundary_changes=%d invalid_forced_outputs=%d full_midi_sweep_cases=%d\n",cases,masks.size(),baselineFailures,patchedFailures,unaffectedFailures,forcedFailures,boundaryChanges,boundaryFailures,fullMidiCases);
    return baselineFailures>0&&patchedFailures==0&&unaffectedFailures==0&&forcedFailures==0&&boundaryFailures==0&&boundaryChanges>0?0:1;
}
