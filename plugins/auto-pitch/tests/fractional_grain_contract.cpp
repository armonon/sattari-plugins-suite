// Fractional grain placement must be continuous, causal and safely normalized.
// Compile this unchanged test against a preserved baseline or candidate header.
// The candidate renderer is never copied into this test.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <new>
#include <vector>

namespace { bool armed = false; unsigned newCalls = 0; }
void* operator new (std::size_t size)
{
    if (armed) ++newCalls;
    if (auto* p = std::malloc (std::max<std::size_t> (size, 1))) return p;
    throw std::bad_alloc();
}
void* operator new[] (std::size_t size) { return ::operator new (size); }
void operator delete (void* p) noexcept { std::free (p); }
void operator delete[] (void* p) noexcept { std::free (p); }

#define private public
#include <sattari_audio_core/SattariLivePitchEngine.h>
#undef private

namespace
{
using Shifter = sattari::dsp::LiveEpochShifter;
constexpr double pi = 3.1415926535897932384626433832795;
int checks = 0, failures = 0;
double worstContinuity = 0, worstEdgeDc = 0, witnessGain = 0;

void check (bool ok, const char* label)
{
    ++checks;
    if (!ok) ++failures;
    std::printf ("%s %s\n", ok ? "PASS" : "FAIL", label);
}

float signal (std::int64_t sample, double rate, int kind)
{
    const double phase = 2*pi*191.73*double(sample)/rate;
    std::uint32_t bits = std::uint32_t(sample)*747796405u+2891336453u;
    bits = ((bits >> ((bits >> 28u)+4u)) ^ bits)*277803737u;
    const double noise = double((bits >> 22u)^bits)/4294967295.0-.5;
    if (kind == 0) return .125f;
    if (kind == 1) return float(.12*std::sin(phase)+.04*std::sin(2.13*phase+.37));
    if (kind == 2) return float(.12*noise+.07*std::sin(phase));
    return sample%181 == 0 ? .25f : float(.1*noise);
}

Shifter seeded (double rate, int kind)
{
    Shifter e;
    e.prepare (rate, 70, 1100, 128);
    e.writePosition = 2*std::int64_t(e.inputRing.size())+137;
    e.readPosition = e.writePosition-std::int64_t(e.inputRing.size())/2;
    const auto oldest = e.writePosition-std::int64_t(e.inputRing.size());
    for (auto i=oldest; i<e.writePosition; ++i)
        e.inputRing[std::size_t(i&e.mask)] = signal(i,rate,kind);
    return e;
}

void place (Shifter& e, Shifter::Epoch epoch, double destination)
{
    armed = true;
    e.placeGrain (epoch, destination);
    armed = false;
}

bool healthy (const Shifter& e)
{
    for (std::size_t i=0; i<e.outputRing.size(); ++i)
        if (!std::isfinite(e.outputRing[i]) || !std::isfinite(e.normalisationRing[i])
            || e.normalisationRing[i] < 0) return false;
    return true;
}

double normalized (const Shifter& e, std::size_t i)
{
    return e.normalisationRing[i]>1e-5f
        ? double(e.outputRing[i]/e.normalisationRing[i]) : double(e.inputRing[i]);
}

bool exact (const std::vector<float>& a, const std::vector<float>& b)
{
    return a.size()==b.size() && std::memcmp(a.data(),b.data(),a.size()*sizeof(float))==0;
}

void boundaryCases()
{
    for (double rate : {44100.,48000.,96000.})
        for (double hz : {73.1,173.3,437.7,1080.1})
            for (int kind : {0,1,2,3})
                for (double boundary : {0.,.5})
                {
                    auto a=seeded(rate,kind), b=a;
                    const double period=rate/hz;
                    const auto centre=a.readPosition+std::int64_t(a.inputRing.size())/4;
                    const Shifter::Epoch epoch{centre,period};
                    place(a,epoch,double(centre)+boundary-1e-10);
                    place(b,epoch,double(centre)+boundary+1e-10);
                    double raw=0,weight=0,audio=0;
                    for (std::size_t i=0; i<a.outputRing.size(); ++i)
                    {
                        raw=std::max(raw,std::abs(double(a.outputRing[i])-b.outputRing[i]));
                        weight=std::max(weight,std::abs(double(a.normalisationRing[i])-b.normalisationRing[i]));
                        audio=std::max(audio,std::abs(normalized(a,i)-normalized(b,i)));
                    }
                    worstContinuity=std::max({worstContinuity,raw,weight,audio});
                    char label[220];
                    std::snprintf(label,sizeof(label),"boundary rate=%.0f hz=%.1f signal=%d at=%.1f raw=%.9g weight=%.9g audio=%.9g",
                                  rate,hz,kind,boundary,raw,weight,audio);
                    check(healthy(a)&&healthy(b)&&raw<=1e-6&&weight<=1e-6&&audio<=1e-6,label);
                }
}

// The historical integer-position contract is a discrete Hann-windowed sum.
// This small oracle specifies that contract, not the proposed fractional kernel.
void integerOracle (const Shifter& e, Shifter::Epoch epoch, std::int64_t destination,
                    std::vector<float>& sum, std::vector<float>& weight)
{
    const int half=std::max(4,int(std::floor(epoch.period)));
    const auto oldest=e.writePosition-std::int64_t(e.inputRing.size());
    for (int k=-half; k<=half; ++k)
    {
        const auto source=epoch.position+k, output=destination+k;
        if (source<oldest || source>=e.writePosition || output<e.readPosition) continue;
        const double unit=double(k+half)/(2.0*half);
        const int index=std::clamp(int(std::llround(unit*double(e.hannTable.size()-1))),0,int(e.hannTable.size()-1));
        const float w=e.hannTable[std::size_t(index)];
        sum[std::size_t(output&e.mask)] += w*e.inputRing[std::size_t(source&e.mask)];
        weight[std::size_t(output&e.mask)] += w;
    }
}

void integerCases()
{
    for (double rate : {44100.,48000.,96000.})
        for (double hz : {73.1,437.7,1080.1})
            for (int kind : {0,1,3})
                for (int edge : {-1,0,1})
                {
                    auto e=seeded(rate,kind);
                    const auto oldest=e.writePosition-std::int64_t(e.inputRing.size());
                    const auto centre=edge<0?oldest+3:edge>0?e.writePosition-4:e.readPosition+512;
                    const auto destination=e.readPosition+31; // Also exercises destination clipping.
                    const Shifter::Epoch epoch{centre,rate/hz};
                    const Shifter::Epoch overlap{centre+(edge>0?-7:7),.91*rate/hz};
                    std::vector<float> sum(e.outputRing.size(),0),weight(e.outputRing.size(),0);
                    integerOracle(e,epoch,destination,sum,weight);
                    integerOracle(e,overlap,destination+17,sum,weight);
                    place(e,epoch,double(destination));
                    place(e,overlap,double(destination+17));
                    char label[140];
                    std::snprintf(label,sizeof(label),"integer identity rate=%.0f hz=%.1f signal=%d edge=%d",rate,hz,kind,edge);
                    check(exact(sum,e.outputRing)&&exact(weight,e.normalisationRing)&&healthy(e),label);
                }
}

void causalEdgeDcCases()
{
    for (double rate : {44100.,48000.,96000.})
        for (int edge : {-1,1})
            for (double fraction : {.01,.25,.5,.75,.99})
            {
                auto e=seeded(rate,0);
                const auto oldest=e.writePosition-std::int64_t(e.inputRing.size());
                const auto newest=e.writePosition-1;
                // A missing clamp gives zero extension via inputAt, or reads the
                // deliberately poisoned opposite edge if raw masking is used.
                for (int k=0; k<64; ++k)
                    e.inputRing[std::size_t((edge<0?newest-k:oldest+k)&e.mask)] = -3.0f;
                const auto centre=edge<0?oldest:newest;
                place(e,{centre,rate/1100.},double(e.readPosition+256)+fraction);
                double error=0; int active=0;
                for (std::size_t i=0; i<e.outputRing.size(); ++i)
                    if (e.normalisationRing[i]>1e-5f)
                    {
                        ++active;
                        error=std::max(error,std::abs(double(e.outputRing[i]/e.normalisationRing[i])-.125));
                    }
                worstEdgeDc=std::max(worstEdgeDc,error);
                char label[150];
                std::snprintf(label,sizeof(label),"causal edge DC rate=%.0f edge=%d fraction=%.2f active=%d error=%.9g",rate,edge,fraction,active,error);
                check(active>0&&healthy(e)&&error<=1e-6,label);
            }
}

void cancellationWitness()
{
    auto zero=seeded(48000,0);
    std::fill(zero.inputRing.begin(),zero.inputRing.end(),0);
    const auto centre=zero.readPosition+512;
    const Shifter::Epoch epoch{centre,43.6};
    const double destination=double(centre)+.75;
    auto reference=zero;
    place(reference,epoch,destination);
    std::vector<double> l1(zero.outputRing.size(),0);
    auto impulse=zero;
    // Covers the full grain and the32-tap source interpolation neighbourhood.
    // All impulse measurements run through the actual header under test.
    for (int k=-59; k<=59; ++k)
    {
        std::fill(impulse.inputRing.begin(),impulse.inputRing.end(),0);
        std::fill(impulse.outputRing.begin(),impulse.outputRing.end(),0);
        std::fill(impulse.normalisationRing.begin(),impulse.normalisationRing.end(),0);
        impulse.inputRing[std::size_t((centre+k)&impulse.mask)]=1;
        place(impulse,epoch,destination);
        for (std::size_t i=0; i<l1.size(); ++i) l1[i]+=std::abs(double(impulse.outputRing[i]));
    }
    std::size_t at=0; double gain=0;
    for (std::size_t i=0; i<l1.size(); ++i)
        if (reference.normalisationRing[i]>1e-5f)
        {
            const double g=l1[i]/reference.normalisationRing[i];
            if (g>gain) {gain=g;at=i;}
        }
    auto adversarial=zero;
    for (int k=-59; k<=59; ++k)
    {
        std::fill(impulse.inputRing.begin(),impulse.inputRing.end(),0);
        std::fill(impulse.outputRing.begin(),impulse.outputRing.end(),0);
        std::fill(impulse.normalisationRing.begin(),impulse.normalisationRing.end(),0);
        impulse.inputRing[std::size_t((centre+k)&impulse.mask)]=1;
        place(impulse,epoch,destination);
        adversarial.inputRing[std::size_t((centre+k)&adversarial.mask)]=impulse.outputRing[at]>=0?.1f:-.1f;
    }
    place(adversarial,epoch,destination);
    const double actual=adversarial.normalisationRing[at]>1e-5f
        ? double(adversarial.outputRing[at]/adversarial.normalisationRing[at]) : 0;
    witnessGain=gain;
    char label[200];
    std::snprintf(label,sizeof(label),"signed-window cancellation witness half=43 fraction=.75 L1=%.12g input_peak=.1 output=%.12g",gain,actual);
    // FIR ringing is allowed. A4x bound is intentionally conservative; this is
    // not a1x peak guarantee. The rejected signed-window kernel gives~1129x.
    check(healthy(reference)&&healthy(adversarial)&&gain>0&&gain<=4.0
          &&std::isfinite(actual)&&std::abs(actual)<=.400001,label);
}

std::vector<float> drain (Shifter& e, int samples, bool fragmented)
{
    std::vector<float> result(std::size_t(samples),0);
    constexpr std::array<int,5> blocks{1,17,64,127,23};
    int block=0;
    for (int at=0; at<samples;)
    {
        const int n=std::min(samples-at,fragmented?blocks[std::size_t(block++%5)]:128);
        armed=true;e.drainOutput(result.data()+at,n,1.0);armed=false;
        at+=n;
    }
    return result;
}

void stateAndStereoCases()
{
    for (double rate : {44100.,48000.,96000.})
    {
        auto a=seeded(rate,1);
        const auto centre=a.readPosition+512;
        place(a,{centre,rate/173.3},double(centre)+.37);
        auto b=a;
        const auto fixed=drain(a,1024,false),fragmented=drain(b,1024,true);
        check(exact(fixed,fragmented),"drain partition preserves exact samples");
        armed=true;a.reset();armed=false;
        Shifter fresh;fresh.prepare(rate,70,1100,128);
        check(exact(a.inputRing,fresh.inputRing)&&exact(a.outputRing,fresh.outputRing)
              &&exact(a.normalisationRing,fresh.normalisationRing)&&a.readPosition==fresh.readPosition
              &&a.writePosition==fresh.writePosition&&a.getLatencySamples()==int(std::ceil(1.5*rate/70.))+8,
              "reset clears history and retains declared latency");
        std::array<float,128> input{},resetOutput{},freshOutput{};
        bool resetExact=true;
        for (int pos=0;pos<int(.08*rate);pos+=128)
        {
            for (int i=0;i<128;++i) input[std::size_t(i)]=signal(pos+i,rate,3);
            armed=true;
            a.process(input.data(),resetOutput.data(),128,.78,rate/173.3,true);
            fresh.process(input.data(),freshOutput.data(),128,.78,rate/173.3,true);
            armed=false;
            resetExact=resetExact&&std::memcmp(resetOutput.data(),freshOutput.data(),sizeof(resetOutput))==0;
        }
        check(resetExact,"reset then actual processing equals fresh samples");
        Shifter leader,follower;
        leader.prepare(rate,70,1100,128);follower.prepare(rate,70,1100,128);
        std::array<float,128> left{},right{},outL{},outR{};
        bool finite=true,linked=true;double delta=0;int grains=0;
        for (int pos=0;pos<int(.12*rate);pos+=128)
        {
            for (int i=0;i<128;++i) {left[std::size_t(i)]=signal(pos+i,rate,1);right[std::size_t(i)]=-.5f*left[std::size_t(i)];}
            armed=true;
            leader.process(left.data(),outL.data(),128,1.31,rate/173.3,true);
            linked=follower.processFollowing(right.data(),outR.data(),128,leader)&&linked;
            armed=false;
            grains+=leader.lastGrainCount;
            for (int i=0;i<128;++i)
            {
                finite=finite&&std::isfinite(outL[std::size_t(i)])&&std::isfinite(outR[std::size_t(i)]);
                delta=std::max(delta,std::abs(double(outR[std::size_t(i)])+.5*double(outL[std::size_t(i)])));
            }
        }
        char label[130];std::snprintf(label,sizeof(label),"linked polarity/scale rate=%.0f grains=%d delta=%.9g",rate,grains,delta);
        check(linked&&finite&&grains>0&&delta<=1e-6,label);
    }
}
}

int main()
{
    armed=true;armed=false;
    check(newCalls==0,"C++ new counter empty-scope control");
    armed=true;void* positive=::operator new(37);armed=false;::operator delete(positive);
    check(newCalls==1,"C++ new counter positive control");newCalls=0;
    boundaryCases();integerCases();causalEdgeDcCases();cancellationWitness();stateAndStereoCases();
    check(newCalls==0,"audited placement/drain/reset/link calls make no C++ new allocations");
    std::printf("SUMMARY checks=%d failures=%d maximum_boundary_difference=%.12g edge_dc_error=%.12g witness_L1=%.12g new_calls=%u\n",
                checks,failures,worstContinuity,worstEdgeDc,witnessGain,newCalls);
    return failures?1:0;
}
