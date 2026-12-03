#include "../qt/white_balance.h"
#include <cassert>
#include <cmath>
#include <iostream>
#include <limits>

using Gains=std::array<float,3>;
static bool near(float a,float b,float fraction=.03f){return std::abs(a-b)<=fraction*std::max(a,b);}
static void gainsNear(Gains a,Gains b,float tolerance=.03f){assert(near(a[0],b[0],tolerance)&&near(a[1],b[1],tolerance)&&near(a[2],b[2],tolerance));}
// Synthetic neutral textured chart under a known camera-space illuminant.
static std::vector<Gains> chart(int w,int h,Gains illuminant){
 std::vector<Gains> data;for(int y=0;y<h;++y)for(int x=0;x<w;++x){const float level=2000+95.f*x+70.f*y+200*std::sin((x+y)*.12f);data.push_back({level/illuminant[0],level,level/illuminant[2]});}return data;
}
int main(){
 const auto day=lightPhaseWhiteBalancePreset("daylight"),tungsten=lightPhaseWhiteBalancePreset("tungsten");
 assert(lightPhaseWhiteBalancePresets().size()==7);
 gainsNear(day,{1.268546f,1,1.1511f},1e-6);
 // Original SSE converter clamps 800 K to its derived low endpoint (~885 K).
 gainsNear(lightPhaseTemperatureTint(800),{.180303126574f,1,6.34249973297f},2e-6);
 gainsNear(lightPhaseWhiteBalancePreset("fluorescent"),{1.254695f,1,1.600265f},1e-6);
 gainsNear(tungsten,{float(1/1.21883),1,float(2.03263/1.21883)},1e-6);
 for(float k:{1300.f,2000.f,3000.f,5000.f,7000.f,11000.f,12000.f}){
  auto wb=lightPhaseTemperatureTint(k);auto t=lightPhaseGainsToTemperatureTint(wb);
  assert(std::abs(t[0]-k)<2&&std::abs(t[1])<.01);
 }
 for(float k:{2500.f,4500.f,8500.f})for(float tint:{-30.f,0.f,30.f}){
  auto t=lightPhaseGainsToTemperatureTint(lightPhaseTemperatureTint(k,tint));
  assert(std::abs(t[0]-k)<2&&std::abs(t[1]-tint)<.01);
 }
 const auto base=lightPhaseTemperatureTint(5000),magenta=lightPhaseTemperatureTint(5000,20);
 assert(near(magenta[0],base[0]*1.2f,1e-6)&&near(magenta[2],base[2]*1.2f,1e-6));
 for(float k:{800.f,12000.f})for(float tint:{-100.f,100.f})for(float g:lightPhaseTemperatureTint(k,tint))assert(g>=.001f&&g<=8.f);
 const int w=120,h=100;WhiteBalanceOptions opts;
 auto neutral=chart(w,h,day);auto result=estimateWhiteBalance(neutral,w,h,65535,opts);
 assert(result.samples>100&&result.confidence>.5&&result.method=="auto-camera-gradient8-native-math");
 gainsNear(result.gains,day,.05f);
 auto warm=estimateWhiteBalance(chart(w,h,tungsten),w,h,65535,opts);
 gainsNear(warm.gains,tungsten,.1f);
 auto fluorescent=lightPhaseWhiteBalancePreset("fluorescent");
 auto underFluorescent=estimateWhiteBalance(chart(w,h,fluorescent),w,h,65535,opts);
 gainsNear(underFluorescent.gains,fluorescent,.1f);
 // A clipped highlight region must not dominate the estimated illuminant.
 for(int y=20;y<80;++y)for(int x=20;x<50;++x)neutral[y*w+x]={65535,65535,65535};
 auto clipped=estimateWhiteBalance(neutral,w,h,65535,opts);gainsNear(clipped.gains,result.gains,.05f);
 // Native V2012 also sees the zero-padded proxy edge. Featureless/no-light
 // scenes retain finite prior-constrained gains and explicitly low confidence.
 for(Gains flat:{Gains{20000,2000,1000},Gains{0,0,0},Gains{65535,65535,65535},Gains{std::numeric_limits<float>::quiet_NaN(),0,0}}){
  auto r=estimateWhiteBalance(std::vector<Gains>(w*h,flat),w,h,65535,opts);
  for(float value:r.gains)assert(std::isfinite(value)&&value>=.001f&&value<=8.f);assert(r.confidence<.001f);
 }
 // Colored texture is bounded by camera priors; arbitrary channel ratios
 // should not produce a failed render or an extreme temperature/gain.
 auto color=chart(w,h,{.15f,1,4.f});auto r=estimateWhiteBalance(color,w,h,65535,opts);
 for(float v:r.gains)assert(std::isfinite(v)&&v>0&&v<9);
 opts.referenceGains=tungsten;opts.strength=0;
 gainsNear(estimateWhiteBalance(chart(w,h,day),w,h,65535,opts).gains,tungsten,1e-6f);
 opts.referenceGains=day;opts.strength=1;opts.temperatureBias=500;opts.tintBias=10;
 auto biased=estimateWhiteBalance(chart(w,h,day),w,h,65535,opts);
 assert(biased.temperatureKelvin>result.temperatureKelvin+450&&biased.tint>result.tint+9);
 for(const QString method:{"grayness-index","shades-of-gray","gray-world"}){
  WhiteBalanceOptions alternative;alternative.method=method;
  gainsNear(estimateWhiteBalance(chart(w,h,day),w,h,65535,alternative).gains,day,.02f);
 }
 bool threw=false;try{lightPhaseWhiteBalancePreset("unknown");}catch(...){threw=true;}assert(threw);
 threw=false;try{estimateWhiteBalance({},1,1,65535,opts);}catch(...){threw=true;}assert(threw);
 std::cout<<"WB presets, conversion, neutral illuminants, highlights, fallback, settings and alternative methods passed\n";
}
