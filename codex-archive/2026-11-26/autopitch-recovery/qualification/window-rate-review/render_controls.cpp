#include <rubberband/RubberBandStretcher.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>
using RB=RubberBand::RubberBandStretcher;
std::vector<float> stream(RB& r,int rate,int channels)
{
    const int block=257, duration=rate/2;
    std::vector<std::vector<float>> input(channels,std::vector<float>(block));
    std::vector<std::vector<float>> chunk(channels,std::vector<float>(8192));
    std::vector<const float*> in(channels);std::vector<float*> out(channels);
    for(int c=0;c<channels;++c){in[c]=input[c].data();out[c]=chunk[c].data();}
    std::vector<float> result;
    for(int at=0;at<duration+rate/3;at+=block)
    {
        const double scale=at<duration/3?1.0:(at<2*duration/3?1.25:.75);
        r.setPitchScale(scale);
        for(int c=0;c<channels;++c)for(int i=0;i<block;++i)
        {
            const double t=(at+i)/(double)rate;
            const double gate=at+i<duration?1.0:0.0;
            const double pulse=((at+i+c*37)%(rate/23)<15)?0.1:0.0;
            input[c][i]=(float)(gate*(.15*std::sin(6.283185307179586*(220+c*73)*t)+.04*std::cos(6.283185307179586*1273*t)+pulse));
        }
        r.process(in.data(),block,false);
        for(int available=r.available();available>0;available=r.available())
        {
            const int n=(int)r.retrieve(out.data(),std::min(8192,available));
            for(int i=0;i<n;++i)for(int c=0;c<channels;++c)result.push_back(out[c][i]);
        }
    }
    return result;
}
void save(const std::string& path,const std::vector<float>& output)
{
    FILE* f=std::fopen(path.c_str(),"wb");if(!f)throw 1;
    const uint64_t size=output.size();std::fwrite(&size,sizeof(size),1,f);
    std::fwrite(output.data(),sizeof(float),output.size(),f);std::fclose(f);
}
int main(int argc,char** argv)
{
    if(argc!=2)return 2;std::filesystem::create_directories(argv[1]);
    int cases=0;
    for(int rate:{32000,44100,48000,88200,96000})for(int channels:{1,2})for(int shortWindow:{0,1})for(int enabled:{0,1})
    {
        int opts=RB::OptionProcessRealTime|RB::OptionEngineFiner|RB::OptionPitchHighConsistency
                 |RB::OptionTransientsSmooth|RB::OptionDetectorSoft;
        if(shortWindow)opts|=RB::OptionWindowShort;
        if(enabled)opts|=0x40000000;
        RB engine(rate,channels,opts,1.0,1.0);engine.setMaxProcessSize(512);engine.setSourceFrameAlignment(!shortWindow);
        const auto fresh=stream(engine,rate,channels);
        engine.setPitchScale(1.0);engine.reset();
        const auto reset=stream(engine,rate,channels);
        const std::string name=std::string(argv[1])+"/r"+std::to_string(rate)+"_c"+std::to_string(channels)+"_short"+std::to_string(shortWindow)+"_flag"+std::to_string(enabled);
        save(name+"_fresh.bin",fresh);save(name+"_reset.bin",reset);
        std::printf("rate=%d channels=%d short=%d option=%d samples=%zu reset_equal=%d\n",rate,channels,shortWindow,enabled,fresh.size(),fresh==reset);++cases;
    }
    std::printf("Rendered %d cases\n",cases);
}
