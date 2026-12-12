#include <fstream>
#include <cstdlib>
#include "SensitivityLivePitchEngine.h"
int main(int argc,char**argv){if(argc!=5)return 2;std::ifstream f(argv[1],std::ios::binary|std::ios::ate);auto bytes=f.tellg();if(bytes<=0||bytes%4)return 3;f.seekg(0);std::vector<float>x(size_t(bytes)/4),y(x.size());f.read((char*)x.data(),bytes);
 const int profile=std::atoi(argv[3]);sattari::dsp::probeProfile=profile;sattari::dsp::probeSynthesisDelta=std::strtod(argv[4],nullptr);sattari::dsp::LivePitchEngine e;e.prepare(48000,128,profile==2?128:70,1100);e.reset();sattari::dsp::LiveCorrectionPlanner::Settings s;s.retuneMilliseconds=3;s.preserveVibrato=0;s.transitionAmount=.5;
 for(size_t i=0;i<x.size();i+=128)e.processCorrected(x.data()+i,y.data()+i,int(std::min<size_t>(128,x.size()-i)),s);
 std::ofstream o(argv[2],std::ios::binary);o.write((const char*)y.data(),bytes);return 0;}
