#include "FactoryPresets.h"
#include <cassert>
#include <cmath>
#include <set>
#include <string>
int main(){std::set<std::string> names;for(auto& p:factoryPresets){assert(names.insert(p.name).second);auto v=p.values;for(auto x:v)assert(std::isfinite(x));assert(std::abs(v[0]+v[1]+v[2]-1)<.0001);for(int i=0;i<3;++i)assert(v[i]>=0&&v[i]<=1);assert(v[3]>=0&&v[3]<=300);assert(v[4]>=3&&v[4]<=100);assert(v[5]>=20&&v[5]<=600);assert(v[6]>=.3&&v[6]<=1);assert(v[7]>=30&&v[7]<=600);assert(v[8]>=200&&v[8]<=8000);assert(v[9]>=3&&v[9]<=7);assert(v[10]>=0&&v[10]<=20);assert(v[11]>=-24&&v[11]<=-18);}assert(names.size()==6);}
