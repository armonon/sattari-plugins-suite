#include <rubberband/RubberBandStretcher.h>
#include "AllocationAuditControls.h"
#include <cmath>
#include <algorithm>
#include <vector>
int main()
{
    sattari_allocation_audit_prepare();if(!allocation_audit::positiveControls())return 2;
    using RB=RubberBand::RubberBandStretcher;
    RB engine(48000,1,RB::OptionProcessRealTime|RB::OptionEngineFiner|RB::OptionPitchHighConsistency|RB::OptionWindowRateConsistent,1.0,1.25);
    engine.setMaxProcessSize(512);engine.setSourceFrameAlignment(true);
    std::vector<float> input(512),output(8192);const float* in=input.data();float* out=output.data();
    unsigned long long total=0;
    for(int block=0;block<64;++block)
    {
        for(int i=0;i<512;++i)input[i]=(float)(.2*std::sin(6.283185307179586*440*(block*512+i)/48000.0));
        AllocationSnapshot counts;sattari_allocation_audit_begin();engine.process(&in,512,false);
        while(engine.available()>0)engine.retrieve(&out,(size_t)std::min(8192,engine.available()));
        sattari_allocation_audit_end(&counts);total+=counts.allocations;
        if(counts.allocations){char label[80];std::snprintf(label,sizeof(label),"cold block=%d",block);sattari_allocation_audit_print(label,&counts);sattari_allocation_audit_print_traces();}
    }
    std::printf("Cold vendor total allocations=%llu\n",total);return total==0?0:1;
}
