// Additional cases requested during the frozen baseline/patch experiment.
// Keep the already-running original experiment immutable.
#define main originalGuidanceContractMain
#include "vendor_guidance_reset_contract.cpp"
#undef main

int main(int argc,char** argv) {
    FILE* file=argc>1?std::fopen(argv[1],"wb"):nullptr;
    if (argc>1 && !file) return 2;
    int checks=0,failures=0; bool written=true;
    for (const auto ratecap:{std::pair<int,int>{44100,512},{48000,512},{48000,622},{96000,512}})
    for (int channels:{1,2}) for (int window:{0,1,2})
    for (int fixture:{0,1,2,3}) for (int semitones:{-12,-7,0,12}) {
        const Case c{ratecap.first,ratecap.second,channels,window,fixture,semitones};
        auto s=make(c); const auto first=render(*s,c);
        auto check=[&](const char* label,const Audio& actual) {
            ++checks; if (!compare(label,c,first,actual)) ++failures;
        };
        if (semitones==0) {
            written=artifact(file,c,first,0)&&written;
            check("repeat_reset",render(*s,c));
            for (int historySemitones:{-12,12}) {
                Case prior=c; prior.semitones=historySemitones; prior.fixture=fixture==3?1:3;
                (void)render(*s,prior);
                check(historySemitones<0?"minus12_to_unity_reset":"plus12_to_unity_reset",render(*s,c));
            }
            auto fresh=make(c); check("fresh_instance",render(*fresh,c));
            auto raw=make(c,false); const auto rawFirst=render(*raw,c,false);
            written=artifact(file,c,rawFirst,1)&&written;
            ++checks; if (!compare("first_constructor_finite",c,rawFirst,rawFirst)) ++failures;
        }
        Case silent=c; silent.fixture=2; silent.semitones=semitones==12?-12:12;
        (void)render(*s,silent);
        check("silence_history_reset",render(*s,c));
    }
    if (file && std::fclose(file)!=0) written=false;
    std::printf("SUMMARY vendor_guidance_reset checks=%d failures=%d artifact_written=%d\n",checks,failures,written);
    return failures==0&&written?0:1;
}
