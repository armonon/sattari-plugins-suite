#include "finer/BinClassifier.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <vector>

namespace
{
using RubberBand::BinClassifier;
using RubberBand::process_t;
struct InspectableClassifier : BinClassifier
{
    using BinClassifier::BinClassifier;
    std::vector<process_t*> buffers() const
    {
        std::vector<process_t*> result((std::size_t)m_vfQueue.getReadSpace()+1);
        m_vfQueue.peek(result.data(),(int)result.size()-1);
        result.back()=m_vf;
        return result;
    }
    bool queueIsZero() const
    {
        const auto entries=buffers();
        if((int)entries.size()!=m_parameters.horizontalFilterLag+1)return false;
        for(std::size_t i=0;i+1<entries.size();++i)
            for(int bin=0;bin<m_parameters.binCount;++bin)
                if(entries[i][bin]!=process_t(0))return false;
        return true;
    }
};
void frame(std::vector<process_t>& input,int time)
{
    for(std::size_t bin=0;bin<input.size();++bin)
    {
        // Mix persistent harmonic bins, moving sparse transients, and silence
        // so stale horizontal/vertical history changes actual classifications.
        const double steady=(bin%11==0)?2.0:0.03;
        const double transient=((int)bin+time*7)%23==0?5.0:0.0;
        input[bin]=time%13==0?0:(process_t)(steady+transient+.02*std::abs(std::sin((double)bin+time)));
    }
}
}
int main()
{
    int checks=0,failures=0;
    for(int bins:{6,128,1364})for(int lag:{0,1,2,3,7})for(int dirtyFrames:{0,1,2,5,16,31})
    {
        const BinClassifier::Parameters parameters(bins,9,lag,5,2.0,2.0);
        InspectableClassifier used(parameters),fresh(parameters);
        std::vector<process_t> input((std::size_t)bins);
        std::vector<BinClassifier::Classification> actual((std::size_t)bins),expected((std::size_t)bins);
        for(int t=0;t<dirtyFrames;++t){frame(input,t+37);used.classify(input.data(),actual.data());}
        const auto before=used.buffers();
        used.reset();
        const bool ownership=used.buffers()==before&&used.queueIsZero();
        used.reset();
        const bool repeated=used.buffers()==before&&used.queueIsZero();
        bool equivalent=true;
        for(int t=0;t<100;++t)
        {
            frame(input,t);
            used.classify(input.data(),actual.data());fresh.classify(input.data(),expected.data());
            equivalent &= actual==expected;
        }
        checks+=3;failures+=!ownership;failures+=!repeated;failures+=!equivalent;
        if(!ownership||!repeated||!equivalent)
            std::printf("FAIL bins=%d lag=%d history=%d ownership=%d repeated=%d fresh-equivalence=%d\n",
                        bins,lag,dirtyFrames,ownership,repeated,equivalent);
    }
    std::printf("BinClassifier reset: %d checks, %d failures\n",checks,failures);
    return failures==0?0:1;
}
