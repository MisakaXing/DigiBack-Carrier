#include "../qt/white_balance.h"
#include <algorithm>
#include <cmath>
#include <fstream>
#include <iostream>
#include <stdexcept>
static void check(bool ok,const char *message){if(!ok)throw std::runtime_error(message);}
int main(int argc,char **argv){try{
 check(argc==3,"Supply original SSE converter and AWB outer fixtures");std::ifstream fixture(argv[1]);check(bool(fixture),"Missing native WB fixture");
 float k,t,r,g,b,kt,tt;double maxGain=0,maxK=0,maxTint=0;int count=0;
 while(fixture>>k>>t>>r>>g>>b>>kt>>tt){
  if(k>=0){const auto out=cameraTemperatureTint("H25",k,t);maxGain=std::max(maxGain,double(std::max(std::abs(out[0]-r),std::abs(out[2]-b))));}
  const auto inverse=cameraGainsToTemperatureTint("H25",{r,g,b});maxK=std::max(maxK,double(std::abs(inverse[0]-kt)));maxTint=std::max(maxTint,double(std::abs(inverse[1]-tt)));++count;
 }
 check(count==4195,"Incomplete native converter fixture");check(maxGain<1e-5&&maxK<.01&&maxTint<.001,"Native converter numeric mismatch");
 std::ifstream outer(argv[2]);check(bool(outer),"Missing original outer AWB fixture");int variant,scene,result,outerCount=0;double maxOuter=0;
 while(outer>>variant>>scene>>result>>r>>g>>b){check(result==0,"Original AWB returned error");std::vector<std::array<float,3>> grid;
  for(int y=0;y<100;++y)for(int x=0;x<120;++x){std::array<float,3> p{};const int level=2000+95*x+70*y+200*std::sin((x+y)*.12);
   if(scene<3){const double rr=scene==1?2.22:scene==2?1.97:2.85,bb=scene==1?2.15:scene==2?2.54:1.47;p={float(uint16_t(level/rr)),float(level),float(uint16_t(level/bb))};}
   if(scene==3)p={20000,2000,1000};if(scene==4)p={0,0,0};if(scene==5)p={65535,65535,65535};
   if(scene>=6)p={float(((x*(101+scene)+y*193)%137)*400),float(((x*197+y*(109+scene))%131)*470),float(((x*181+y*137)%149)*430)};grid.push_back(p);
  }
  WhiteBalanceOptions options;options.cameraModel="H25";options.referenceGains={2.85f,1,1.47f};if(variant){options.fNumber=variant==3?1.4f:8.f;options.exposureSeconds=variant==3?.04f:.01f;options.iso=variant==3?800:50;options.flashFired=variant==2?1:0;}
  const auto out=estimateWhiteBalance(grid,120,100,65535,options);const double error=std::max(std::abs(out.gains[0]-r),std::abs(out.gains[2]-b));
  if(error>maxOuter){maxOuter=error;std::cerr<<"outer max variant="<<variant<<" scene="<<scene<<" error="<<error<<" got="<<out.gains[0]<<","<<out.gains[2]<<" expected="<<r<<","<<b<<"\n";}
  ++outerCount;
 }
 check(outerCount==256,"Incomplete native outer fixture");check(maxOuter<1e-4,"Original outer AWB mismatch");
 check(cameraWhiteBalancePresets("H25").size()==4,"Unexpected H25 native preset count");
 const auto nativeDay=cameraWhiteBalancePreset("H25","daylight");check(std::abs(nativeDay[0]-2.85f)<1e-6f&&std::abs(nativeDay[2]-1.47f)<1e-6f,"Wrong H25 daylight");
 for(const auto &name:QStringList{"cloudy","shade","hmi"}){const auto p=cameraDerivedWhiteBalancePreset("H25",name);check(std::isfinite(p[0])&&std::isfinite(p[2]),"Invalid derived preset");}
 bool rejected=false;try{cameraWhiteBalancePreset("Unknown", "daylight");}catch(const std::exception &){rejected=true;}check(rejected,"Unknown model must not receive LP calibration");
 WhiteBalanceOptions generic;generic.cameraModel="unmodelled";generic.method="gray-world";
 const auto genericOut=estimateWhiteBalance(std::vector<std::array<float,3>>(144,{2000,3000,4000}),12,12,65535,generic);
 check(genericOut.temperatureKelvin==0,"Unknown model must not claim calibrated Kelvin");
 std::cout<<"{\"native_kelvin_cases\":"<<count<<",\"max_gain_absolute_error\":"<<maxGain<<",\"max_kelvin_error\":"<<maxK<<",\"max_tint_error\":"<<maxTint<<",\"native_outer_cases\":"<<outerCount<<",\"max_outer_gain_error\":"<<maxOuter<<",\"model\":\"H25\",\"passed\":true}\n";
 return 0;
 }catch(const std::exception &error){std::cerr<<error.what()<<"\n";return 1;}}
