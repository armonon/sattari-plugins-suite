#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <vector>
#include <cstdio>
#include <fstream>
#include <cstdlib>
#define private public
#include <sattari_audio_core/SattariLivePitchEngine.h>
#undef private
int main(int argc,char**argv){if(argc!=4)return 2;std::ifstream f(argv[1],std::ios::binary|std::ios::ate);auto bytes=f.tellg();if(bytes<=0||bytes%4)return 3;f.seekg(0);std::vector<float>x(size_t(bytes)/4),y(x.size());f.read((char*)x.data(),bytes);
 sattari::dsp::ExtremeLivePitchEngine e;e.prepare(48000,128,70,1100);e.reset();sattari::dsp::LiveCorrectionPlanner::Settings s;s.retuneMilliseconds=3;s.preserveVibrato=0;s.transitionAmount=.5;
 const double delta=std::strtod(argv[3],nullptr);for(size_t i=0;i<x.size();++i){if(i==915866&&delta!=0)e.shifter.phase=1.+delta;e.processCorrected(x.data()+i,y.data()+i,1,s);}
 std::ofstream o(argv[2],std::ios::binary);o.write((const char*)y.data(),bytes);return 0;}
