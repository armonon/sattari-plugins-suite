#include "rubberband/RubberBandStretcher.h"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <utility>
#include <vector>

// Deterministic direct-vendor contract: reset must remove previous programme
// history. Optional argv[1] stores every fresh output for before/after comparison.
// This is a correctness test; elapsed time is not a realtime performance claim.
using RB = RubberBand::RubberBandStretcher;
constexpr double pi = 3.1415926535897932384626433832795;
struct Case { int rate, cap, channels, window, fixture, semitones; };
using Audio = std::vector<std::vector<float>>;

std::unique_ptr<RB> make(const Case& c, bool productionWarmup = true) {
    int options = RB::OptionProcessRealTime | RB::OptionEngineFiner
        | RB::OptionTransientsSmooth | RB::OptionDetectorSoft
        | RB::OptionPitchHighConsistency | RB::OptionPitchHighQuality;
    if (c.window == 1) options |= RB::OptionWindowRateConsistent;
    if (c.window == 2) options |= RB::OptionWindowShort;
    auto s = std::make_unique<RB>(c.rate, c.channels, options, 1., 1.);
    s->setMaxProcessSize(c.cap);
    s->setSourceFrameAlignment(true);
    if (productionWarmup) {
        s->setPitchScale(.5); (void)s->getStartDelay();
        s->setPitchScale(1.); s->reset();
    }
    return s;
}

Audio input(const Case& c) {
    Audio a(c.channels, std::vector<float>(int(.45 * c.rate)));
    for (int ch = 0; ch < c.channels; ++ch) {
        for (size_t i = 0; i < a[ch].size(); ++i) {
            const double t = double(i) / c.rate;
            const double ph = 2*pi*233.3*t + .31*ch;
            double v = 0;
            if (c.fixture == 0) {
                v = (.12-.03*ch)*(std::sin(ph)+(.22-.09*ch)*std::sin((2+ch)*ph));
            } else if (c.fixture == 1) {
                // Sparse nonperiodic attacks and intervening exact silence.
                const int period = int(.073*c.rate) + ch*17;
                const int age = int(i)%period;
                if (age < int(.021*c.rate))
                    v = .16*std::exp(-age/(.004*c.rate))*(std::sin(ph*2.87)+.3*std::sin(ph*.45));
                if (age == 0) v += .32;
            } else if (c.fixture == 3) {
                // A changing, polyphonic programme with a silent gap.
                const double f = t < .19 ? 196.0 : 349.228;
                v = .09*std::sin(2*pi*f*t + ch*.17)
                    + .055*std::sin(2*pi*311.127*t + ch*.4)
                    + .035*std::sin(2*pi*(127.0*t + 160*t*t));
                if (t > .21 && t < .247) v = 0;
            } // fixture2 is exact silence, including after non-silent history.
            a[ch][i] = float(v);
        }
    }
    return a;
}

Audio render(RB& s, const Case& c, bool reset = true) {
    const double ratio = std::pow(2., c.semitones/12.);
    s.setPitchScale(ratio);
    s.setSourceFrameAlignment(true);
    if (reset) s.reset();
    s.setFormantOption(RB::OptionFormantShifted);
    s.setFormantScale(0.);
    s.setPitchScale(ratio);
    Audio out(c.channels), chunk(c.channels, std::vector<float>(8192));
    std::vector<float*> dst(c.channels);
    std::vector<const float*> src(c.channels);
    size_t trim = s.getStartDelay();
    auto drain = [&] {
        while (s.available() > 0) {
            for (int ch=0; ch<c.channels; ++ch) dst[ch]=chunk[ch].data();
            const size_t n=s.retrieve(dst.data(), std::min(8192,s.available()));
            const size_t skip=std::min(n,trim); trim-=skip;
            for (int ch=0; ch<c.channels; ++ch)
                out[ch].insert(out[ch].end(),chunk[ch].begin()+skip,chunk[ch].begin()+n);
        }
    };
    std::vector<float> zero(c.cap,0);
    std::fill(src.begin(),src.end(),zero.data());
    for (size_t done=0,pad=s.getPreferredStartPad(); done<pad;) {
        const size_t n=std::min(size_t(c.cap),pad-done);
        s.process(src.data(),n,false); done+=n;
    }
    const auto samples=input(c);
    for (size_t at=0; at<samples[0].size(); at+=128) {
        const size_t n=std::min(size_t(128),samples[0].size()-at);
        for (int ch=0; ch<c.channels; ++ch) src[ch]=samples[ch].data()+at;
        s.process(src.data(),n,false); drain();
    }
    return out;
}

bool compare(const char* label,const Case& c,const Audio& a,const Audio& b) {
    bool equal=a.size()==b.size(); size_t samples=0,different=0,peakAt=0; int peakCh=0;
    double peak=0,energy=0; bool finite=true;
    for (size_t ch=0; ch<std::min(a.size(),b.size()); ++ch) {
        equal &= !a[ch].empty() && a[ch].size()==b[ch].size();
        for (size_t i=0; i<std::min(a[ch].size(),b[ch].size()); ++i) {
            finite &= std::isfinite(a[ch][i])&&std::isfinite(b[ch][i]);
            const double d=std::abs(double(a[ch][i])-b[ch][i]);
            ++samples; different+=d!=0; energy+=d*d;
            if (d>peak) {peak=d;peakAt=i;peakCh=int(ch);}
        }
    }
    equal &= finite && samples>0 && different==0;
    std::printf("%s vendor_guidance_reset rate=%d cap=%d channels=%d window=%d fixture=%d semitones=%d case=%s samples=%zu max=%.17g rms=%.17g peak_channel=%d peak_frame=%zu nonzero=%zu finite=%d\n",
        equal?"PASS":"FAIL",c.rate,c.cap,c.channels,c.window,c.fixture,c.semitones,label,
        samples,peak,samples?std::sqrt(energy/samples):0,peakCh,peakAt,different,finite);
    return equal;
}

bool artifact(FILE* file,const Case& c,const Audio& a,int kind) {
    if (!file) return true;
    const std::uint32_t header[]={std::uint32_t(c.rate),std::uint32_t(c.cap),
        std::uint32_t(c.channels),std::uint32_t(c.window),std::uint32_t(c.fixture),
        std::uint32_t(c.semitones+12),std::uint32_t(kind),std::uint32_t(a[0].size())};
    if (std::fwrite(header,sizeof(header),1,file)!=1) return false;
    for (const auto& channel:a)
        if (std::fwrite(channel.data(),sizeof(float),channel.size(),file)!=channel.size()) return false;
    return true;
}

int main(int argc,char** argv) {
    FILE* file=argc>1?std::fopen(argv[1],"wb"):nullptr;
    if (argc>1 && !file) return 2;
    int checks=0,failures=0; bool written=true;
    for (const auto ratecap:{std::pair<int,int>{44100,512},{48000,512},{48000,622},{96000,512}})
    for (int channels:{1,2}) for (int window:{0,1,2})
    for (int fixture:{0,1,2,3}) for (int semitones:{-12,-7,0,12}) {
        const Case c{ratecap.first,ratecap.second,channels,window,fixture,semitones};
        auto s=make(c); const auto first=render(*s,c);
        written=artifact(file,c,first,0)&&written;
        auto check=[&](const char* label,const Audio& actual) {
            ++checks; if (!compare(label,c,first,actual)) ++failures;
        };
        check("repeat_reset",render(*s,c));
        Case prior=c; prior.semitones=semitones==12?-12:12; prior.fixture=fixture==3?1:3;
        (void)render(*s,prior);
        check("changed_ratio_programme_reset",render(*s,c));
        if (semitones==0) {
            prior.semitones=-12;
            (void)render(*s,prior);
            check("minus12_to_unity_reset",render(*s,c));
        }
        Case silent=c; silent.fixture=2; silent.semitones=semitones==12?-12:12;
        (void)render(*s,silent);
        check("silence_history_reset",render(*s,c));
        auto fresh=make(c); check("fresh_instance",render(*fresh,c));
        // Also serialize output from a constructor with no preliminary reset;
        // this independently verifies value-initialization does not alter audio.
        auto raw=make(c,false); const auto rawFirst=render(*raw,c,false);
        written=artifact(file,c,rawFirst,1)&&written;
        ++checks; if (!compare("first_constructor_finite",c,rawFirst,rawFirst)) ++failures;
    }
    if (file && std::fclose(file)!=0) written=false;
    std::printf("SUMMARY vendor_guidance_reset checks=%d failures=%d artifact_written=%d\n",checks,failures,written);
    return failures==0&&written?0:1;
}
