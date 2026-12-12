#include "sattari_audio_core/SattariCrepePitch.h"
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <thread>
int main(int argc,char** argv) {
 if(argc!=2)return 2;
 sattari::dsp::CrepePitchTracker tracker;tracker.prepare(48000);
 if(!tracker.loadModel(argv[1]))return 3;
 std::atomic<bool> done{false};std::atomic<unsigned> results{0};
 std::thread consumer([&]{while(!done.load()){if(tracker.analyse().voiced)++results;std::this_thread::yield();}});
 std::array<float,128> block{};double phase=0;
 for(int i=0;i<8000;++i) {
  for(auto& value:block){value=float(.2*std::sin(phase));phase+=6.283185307179586*440/48000;}
  tracker.pushBlock(block.data(),128);
  if((i&7)==0)std::this_thread::sleep_for(std::chrono::microseconds(100));
 }
 done.store(true);consumer.join();
 std::printf("actual voiced results=%u\n",results.load());
 return results?0:4;
}
