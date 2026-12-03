// Camera-auto ports recovered C1 V2012 mathematics; see
// docs/C1_AWB_EXACT_FOLLOWUP.md. GI is an independent implementation of
// Qian et al., CVPR 2019; see docs/WHITE_BALANCE.md for deviations.
#include "white_balance.h"
#include <algorithm>
#include <cmath>
#include <numeric>
#include <stdexcept>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
namespace {
using Gains=std::array<float,3>;
using TemperaturePoint=CameraWBTemperaturePoint;
// Original, unnormalised LightPhase SKelvinPoint tuples (not fitted values).
constexpr TemperaturePoint lightPhaseTemperatures[]={
 {800,.1,1,8},{1300,.3,1,3.5},{2000,1,1.772446,3.817154},
 {3000,1,1.141919,1.810249},{4000,1.104148,1,1.30648},
 {5000,1.268546,1,1.1511},{6000,1.388061,1,1.054473},
 {7000,1.492092,1.010492,1},{8000,1.635843,1.059750,1},
 {9000,1.753986,1.099381,1},{10000,1.851862,1.131729,1},
 {11000,1.933707,1.158486,1},{12000,2.002809,1.180893,1}};
// Model points recovered from H25 GetKelvinFixPoints, 0x180619420.
constexpr TemperaturePoint h25Temperatures[]={
 {800,.1,1,8},{1400,.8,1,4},{2000,double(1.53f),1,double(2.76f)},
 {3000,double(2.22f),1,double(2.15f)},{4000,double(2.74f),1,double(1.60f)},
 {5000,double(3.04f),1,double(1.30f)},{5500,double(3.11f),1,double(1.21f)},
 {6000,double(3.27f),1,double(1.12f)},{7000,double(3.65f),1,double(1.05f)},
 {10000,double(4.54f),double(1.08f),1},{20000,double(7.76f),double(1.42f),1}};
constexpr const char *lpTableKey="c1-wb:0x180620bc0/0x1806210b0";
constexpr const char *h25TableKey="c1-wb:0x180619100/0x180619420";
struct NativeKelvinCurve {
 std::vector<float> h,u,reciprocalBlue;
 float blueOffset=0;
 NativeKelvinCurve(const TemperaturePoint *points,int count):h(count+2),u(count+2),reciprocalBlue(count+2){
  std::vector<float> blue(count+2);int below3100=0,below6600=0;
  for(int i=1;i<=count;++i){const auto &p=points[i-1];const float green=float(p.g)+1e-6f;
   const float r=float(p.r/double(green));blue[i]=float(p.b/double(green));h[i]=r/(r+blue[i]);u[i]=1.f/std::sqrt(float(p.kelvin)+.001f);
   if(p.kelvin<3100)below3100=i;if(p.kelvin<6600)below6600=i;
  }
  const int other=below3100+1==below6600?below6600-1:below3100+1;
  const float slope=(u[below6600]-u[other])/(h[below6600]-h[other]);
  h[0]=0;h[count+1]=1;u[0]=u[1]-h[1]*slope;u[count+1]=u[count]+(1-h[count])*slope;
  int middle=1;while(middle<count-1&&h[middle+1]<.5f)++middle;
  blueOffset=blue[middle]+(blue[middle+1]-blue[middle])*((.5f-h[middle])/(h[middle+1]-h[middle]));
  for(int i=1;i<=count;++i)reciprocalBlue[i]=1.f/(blue[i]+blueOffset);
  reciprocalBlue[0]=reciprocalBlue[1]-h[1]*(reciprocalBlue[2]-reciprocalBlue[1])/(h[2]-h[1]);
  // Native endpoint uses the last and third-last interior points.
  reciprocalBlue[count+1]=reciprocalBlue[count]+(1-h[count])*(reciprocalBlue[count]-reciprocalBlue[count-2])/(h[count]-h[count-2]);
 }
 int segment(float value)const{int i=0;while(i<int(h.size())-2&&h[i+1]<value)++i;return i;}
 float blueAt(float value)const{const int i=segment(value);const float f=(value-h[i])/(h[i+1]-h[i]);return 1.f/(reciprocalBlue[i]+f*(reciprocalBlue[i+1]-reciprocalBlue[i]))-blueOffset;}
};
const NativeKelvinCurve &kelvinCurve(const QString &model){
 const auto &table=requireCameraWBTable(model);
 // Preserve the original validated LP/H25 arrays and arithmetic unchanged.
 static const NativeKelvinCurve lp(lightPhaseTemperatures,13),h25(h25Temperatures,11);
 if(table.key==lpTableKey)return lp;if(table.key==h25TableKey)return h25;
 static std::mutex lock;static std::map<QString,std::unique_ptr<NativeKelvinCurve>> curves;
 std::lock_guard<std::mutex> guard(lock);auto at=curves.find(table.key);
 if(at==curves.end())at=curves.emplace(table.key,std::make_unique<NativeKelvinCurve>(table.temperatures.data(),int(table.temperatures.size()))).first;
 return *at->second;
}
Gains normalized(const Gains &g){
 for(float v:g)if(!std::isfinite(v)||v<=0||v>64)throw std::runtime_error("Invalid white-balance gains");
 return {g[0]/g[1],1,g[2]/g[1]};
}
Gains blend(const Gains &a,const Gains &b,double fraction){
 Gains r{1,1,1};for(int c:{0,2})r[c]=float(std::exp((1-fraction)*std::log(a[c])+fraction*std::log(b[c])));return r;
}
void validateScales(const CameraWBScales &scales){
 for(double v:scales)if(!std::isfinite(v)||v<=0||v>64)throw std::runtime_error("Invalid per-body WB calibration scales");
}
void describe(WhiteBalanceEstimate &e,const QString &model="LightPhase",CameraWBScales scales={1,1}){
 const auto resolution=resolveCameraWhiteBalanceModel(std::nullopt,model);
 if(!resolution.resolved||!resolution.color){e.temperatureKelvin=0;e.tint=0;return;}
 const auto t=cameraGainsToTemperatureTint(model,e.gains,scales);e.temperatureKelvin=t[0];e.tint=t[1];
}
using Plane=std::vector<double>;
Plane box(const Plane &a,int w,int h){
    Plane tmp(a.size()),out(a.size());
    for(int y=0;y<h;++y)for(int x=0;x<w;++x){double s=0;for(int k=-3;k<=3;++k)s+=a[y*w+std::clamp(x+k,0,w-1)];tmp[y*w+x]=s/7;}
    for(int y=0;y<h;++y)for(int x=0;x<w;++x){double s=0;for(int k=-3;k<=3;++k)s+=tmp[std::clamp(y+k,0,h-1)*w+x];out[y*w+x]=s/7;}
    return out;
}
Plane derivative(const Plane &a,int w,int h){
    Plane out(a.size());
    double kernel[5][5];for(int y=-2;y<=2;++y)for(int x=-2;x<=2;++x)
        kernel[y+2][x+2]=-x*std::exp(-2.*(x*x+y*y))/(3.141592653589793*.25);
    for(int y=0;y<h;++y)for(int x=0;x<w;++x){double dx=0,dy=0;
        for(int j=-2;j<=2;++j)for(int i=-2;i<=2;++i){const auto v=a[std::clamp(y+j,0,h-1)*w+std::clamp(x+i,0,w-1)];dx+=v*kernel[j+2][i+2];dy+=v*kernel[i+2][j+2];}
        out[y*w+x]=std::hypot(dx,dy);
    }
    return out;
}
WhiteBalanceEstimate fromSum(const std::array<double,3> &s,int count,const QString &method){
    WhiteBalanceEstimate r;r.samples=count;r.method=method;
    if(count<32||s[0]<=0||s[1]<=0||s[2]<=0){r.method="unity-insufficient-signal";return r;}
    r.gains={std::clamp(float(s[1]/s[0]),.25f,8.f),1,std::clamp(float(s[1]/s[2]),.25f,8.f)};return r;
}
Plane nativeBlur(const Plane &a,int w,int h){
 constexpr int kernel[]={7,17,32,46,52,46,32,17,7};
 // IPP's scalar RGB16 filter performs nearest-even conversion after each
 // separable pass; retaining a floating intermediate changes edge statistics.
 auto quantize=[](uint32_t sum){uint32_t q=sum>>8,remainder=sum&255;if(remainder>128||(remainder==128&&(q&1)))++q;return double(q);};
 Plane tmp(a.size()),out(a.size());
 for(int y=0;y<h-8;++y)for(int x=4;x<w-4;++x){uint32_t sum=0;for(int k=-4;k<=4;++k)sum+=uint32_t(a[y*w+x+k])*kernel[k+4];tmp[y*w+x]=quantize(sum);}
 for(int y=4;y<h-4;++y)for(int x=0;x<w-8;++x){uint32_t sum=0;for(int k=-4;k<=4;++k)sum+=uint32_t(tmp[(y+k)*w+x])*kernel[k+4];out[y*w+x]=quantize(sum);}
 return out;
}
WhiteBalanceEstimate cameraAuto(const std::vector<Gains> &grid,int w,int h,float white,const Gains &shot,const WhiteBalanceOptions &options){
 Q_UNUSED(white);
 WhiteBalanceEstimate out;out.gains=shot;out.method="auto-camera-prior-insufficient-signal";
 const int tw=(w-8)/10,th=(h-8)/10;if(tw<2||th<2)return out;
 // Original shared worker uses model daylight/flash and only enables its
 // fixed [2,1,1.2] reference when that model actually has a cloudy preset.
 const auto names=cameraWhiteBalancePresets(options.cameraModel);
 const auto day=cameraWhiteBalancePreset(options.cameraModel,"daylight",options.calibrationScales),flash=cameraWhiteBalancePreset(options.cameraModel,"flash",options.calibrationScales);
 const bool cloudy=names.contains("cloudy");const Gains fixed{2,1,1.2f};Gains reference{};
 for(int c=0;c<3;++c)reference[c]=(day[c]+(cloudy?2.f*fixed[c]:0.f)+flash[c])/(cloudy?4.f:2.f);
 struct Prior {QString name;Gains gains;float cost;};
 std::vector<Prior> priors{{"shot",shot,1}};
 for(const QString &name:QStringList{"flash","hmi","fluorescent","tungsten","daylight","cloudy","shade"})if(names.contains(name))priors.push_back({name,cameraWhiteBalancePreset(options.cameraModel,name,options.calibrationScales),name=="hmi"?4.f:1.f});
 const bool hasExposure=std::isfinite(options.fNumber)&&options.fNumber>0&&std::isfinite(options.exposureSeconds)&&options.exposureSeconds>0&&options.iso>0;
 const float exposure=hasExposure?float(double(options.fNumber)*options.fNumber/(double(options.iso)*options.exposureSeconds)):0;
 for(auto &prior:priors){if(prior.name=="flash"&&options.flashFired==1)prior.cost=.01f;if(hasExposure&&(prior.name=="daylight"||prior.name=="cloudy"||prior.name=="shade"||prior.name=="flash"))prior.cost*=std::min(1.f,10.f/exposure);}
 float minTint=-10,maxTint=10,minKelvin=2000,maxKelvin=9000;
 for(const auto &prior:priors){const auto t=cameraGainsToTemperatureTint(options.cameraModel,prior.gains,options.calibrationScales);minTint=std::min(minTint,t[1]);maxTint=std::max(maxTint,t[1]);minKelvin=std::min(minKelvin,t[0]);maxKelvin=std::max(maxKelvin,t[0]);}
 std::vector<std::array<uint16_t,3>> rgb(grid.size());
 for(int c=0;c<3;++c){Plane p(grid.size());for(size_t i=0;i<grid.size();++i)p[i]=std::isfinite(grid[i][c])?std::clamp(double(grid[i][c]),0.,65535.):0;
  const auto filtered=nativeBlur(p,w,h);for(size_t i=0;i<grid.size();++i)rgb[i][c]=uint16_t(std::clamp(filtered[i],0.,65535.));
 }
 std::array<double,3> total{};double confidenceSum=0;float blueSum=0,greenSum=0;int gradients=0;
 for(int ty=0;ty<10;++ty)for(int tx=0;tx<10;++tx){
  auto tile=captureOneWhiteBalanceTile(rgb,w,h,4+tw*tx,4+th*ty,tw,th,reference);gradients+=tile.gradients;blueSum+=tile.blueScene;greenSum+=tile.greenScene;
  auto t=cameraGainsToTemperatureTint(options.cameraModel,tile.gains,options.calibrationScales);
  if(t[0]>maxKelvin){t[0]=maxKelvin*1.1f;tile.confidence*=.1f;}
  if(t[0]<minKelvin){t[0]=minKelvin*.9f;tile.confidence*=.1f;}
  if(t[1]>maxTint){t[1]=maxTint;tile.confidence*=.1f;}
  if(t[1]<minTint){t[1]=minTint;tile.confidence*=.1f;}
  tile.gains=cameraTemperatureTint(options.cameraModel,t[0],t[1],options.calibrationScales);
  for(int c=0;c<3;++c)total[c]+=float(tile.gains[c]*tile.confidence);confidenceSum+=tile.confidence;
 }
 const bool noEvidence=confidenceSum<=0;
 // The original zero-confidence mean becomes NaN; its SSE clamps map that
 // RGB triplet to [1,1,1] after undoing body scales in KelvinConverter,
 // and retain the first shot prior. Represent that finite camera-domain value.
 // Reproduce the finite result explicitly, without propagating NaNs on ARM.
 Gains estimate=noEvidence?Gains{float(options.calibrationScales[0]),1,float(options.calibrationScales[1])}:Gains{float(total[0]/confidenceSum),float(total[1]/confidenceSum),float(total[2]/confidenceSum)};
 // Recovered scene-dependent prior costs, including the exposure-gated
 // blue-scene path. Unknown mechanical aperture does not enable that path.
 if(blueSum>w*h*.125f&&exposure>10){const float factor=std::max(.25f,w*h*.125f/blueSum);for(auto &prior:priors)if(prior.name=="daylight"||prior.name=="shade")prior.cost*=factor;}
 if(greenSum>w*h*.125f){const float factor=std::max(.25f,w*h*.125f/greenSum);for(auto &prior:priors)if(prior.name=="daylight"||prior.name=="cloudy"||prior.name=="shade")prior.cost*=factor;}
 Gains prior=priors.front().gains;double best=std::numeric_limits<double>::infinity();
 if(!noEvidence)for(const auto &candidate:priors){const double r=std::log2(candidate.gains[0]/estimate[0]),b=std::log2(candidate.gains[2]/estimate[2]),distance=candidate.cost*(r*r+b*b);if(distance<best){best=distance;prior=candidate.gains;}}
 auto global=cameraGainsToTemperatureTint(options.cameraModel,estimate,options.calibrationScales);estimate=cameraTemperatureTint(options.cameraModel,global[0],std::clamp(global[1],minTint,maxTint),options.calibrationScales);
 const float alpha=float(std::clamp(confidenceSum/50.,.15,.9));
 for(int c=0;c<3;++c)out.gains[c]=float((1-alpha)*prior[c]+alpha*double(estimate[c]));
 auto t=cameraGainsToTemperatureTint(options.cameraModel,out.gains,options.calibrationScales);
 if(t[1]<0)t[1]*=.5f;
 if(t[1]>maxTint*.5f)t[1]=(maxTint+t[1])*.5f;
 t[0]=1.02f*t[0]+100;
 out.gains=cameraTemperatureTint(options.cameraModel,t[0],t[1],options.calibrationScales);out.samples=gradients;
 out.confidence=float(std::clamp(confidenceSum/100.,0.,1.));out.method="auto-camera-gradient8-native-math";
 return out;
}
}
std::vector<std::array<float,3>> lightPhaseAreaProxy(const std::vector<std::array<float,3>> &cells,int sw,int sh,int dw,int dh){
 if(sw<=0||sh<=0||dw<=0||dh<=0||dw>sw||dh>sh||size_t(sw)*sh!=cells.size())throw std::runtime_error("Invalid LightPhase proxy dimensions");
 struct Weight {int index,weight;};
 auto axis=[](int source,int dest){
  std::vector<std::vector<Weight>> weights(dest);const int64_t step=(int64_t(source)<<16)/dest,half=step>>1;
  for(int i=0;i<dest;++i){const int64_t start=step*i,end=start+2*half-1;const int first=int(start>>16),last=int(end>>16);
   for(int j=first;j<=last;++j){const int weight=j==first?int(((start&65535)^65535)>>12):j==last?int((end&65535)>>12):16;weights[i].push_back({j,weight});}
  }return weights;
 };
 const auto xs=axis(sw,dw),ys=axis(sh,dh);std::vector<Gains> output(size_t(dw)*dh);
 for(int y=0;y<dh;++y)for(int x=0;x<dw;++x){std::array<uint64_t,3> sum{};uint64_t denominator=1;
  for(const auto &yy:ys[y])for(const auto &xx:xs[x]){const uint64_t weight=uint64_t(yy.weight)*xx.weight;const auto &cell=cells[size_t(yy.index)*sw+xx.index];denominator+=weight;
   for(int c=0;c<3;++c){if(!std::isfinite(cell[c])||cell[c]<0||cell[c]>65535)throw std::runtime_error("Invalid RGB16 proxy cell");sum[c]+=weight*uint32_t(cell[c]);}
  }
  for(int c=0;c<3;++c){if(sum[c]>0x7fffffff)throw std::runtime_error("LightPhase proxy exceeds verified native accumulator domain");output[size_t(y)*dw+x][c]=float(sum[c]/denominator);}
 }return output;
}
CameraWhiteBalanceTile captureOneWhiteBalanceTile(const std::vector<std::array<uint16_t,3>> &rgb,int w,int h,int x0,int y0,int tw,int th,const Gains &reference){
 if(w<=0||h<=0||rgb.size()!=size_t(w)*h||tw<2||th<2||x0<0||y0<0||x0+tw>w||y0+th>h)throw std::runtime_error("Invalid C1 white-balance tile");
 const auto ref=normalized(reference);CameraWhiteBalanceTile out;out.gains=ref;
 std::array<float,3> sum{};float neutral=0,blue=0,green=0;
 constexpr float reciprocal=1.f/65535.f;
 for(int y=y0;y<y0+th-1;++y)for(int x=x0;x<x0+tw-1;++x){
  const size_t i=size_t(y)*w+x;std::array<float,3> p{},balanced{},dx{},dy{},e{};
  for(int c=0;c<3;++c){p[c]=float(rgb[i][c]);balanced[c]=p[c]*ref[c];}
  blue+=balanced[2]>1.2f*balanced[1]&&balanced[1]>balanced[0]&&p[2]>4096?1.f:0.f;
  green+=balanced[1]>1.1f*balanced[2]&&balanced[1]>balanced[0]&&p[1]>1024?.5f:0.f;
  green+=balanced[1]>1.21f*balanced[2]&&balanced[1]>1.1f*balanced[0]&&p[1]>1024?1.f:0.f;
  if(p[0]>=32767.5f||p[1]>=32767.5f||p[2]>=32767.5f)continue;
  for(int c=0;c<3;++c){dx[c]=(float(rgb[i+1][c])-p[c])*reciprocal;dy[c]=(float(rgb[i+w][c])-p[c])*reciprocal;e[c]=dx[c]*dx[c]+dy[c]*dy[c];}
  if(dx[0]*dx[1]<=0||dx[1]*dx[2]<=0||dx[0]*dy[0]<=0||dx[1]*dy[1]<=0||dx[2]*dy[2]<=0)continue;
  const float er=(e[0]*ref[0])*ref[0],eg=(e[1]*ref[1])*ref[1],eb=(e[2]*ref[2])*ref[2];
  const float q=(std::min(er,eb)+eg)/(std::max(er,eb)+eg+.0001525902189f);
  for(int c=0;c<3;++c)sum[c]+=(((e[c]*e[c])*e[c])*e[c])*q;
  const float n=*std::min_element(balanced.begin(),balanced.end())/(*std::max_element(balanced.begin(),balanced.end())+100.f);
  neutral+=n*n;++out.gradients;
 }
 if(sum[0]>0&&sum[1]>0&&sum[2]>0){out.gains={std::pow(sum[1]/sum[0],.125f),1,std::pow(sum[1]/sum[2],.125f)};}
 else neutral*=.01f;
 out.confidence=std::sqrt(neutral/float((tw-1)*(th-1)));
 const float sceneDenominator=float(tw*th)*.5f;
 out.blueScene=(blue/sceneDenominator)*blue;out.greenScene=(green/sceneDenominator)*green;
 return out;
}
QStringList lightPhaseWhiteBalancePresets(){return {"daylight","flash","cloudy","shade","tungsten","fluorescent","hmi"};}
std::array<float,3> lightPhaseWhiteBalancePreset(const QString &name){
 if(name=="daylight")return {1.268546f,1,1.151100f};
 if(name=="flash")return {1.355993f,1,1.079283f};
 if(name=="cloudy")return {1.372391f,1,1.066502f};
 if(name=="shade")return {float(1.492092/1.010492),1,float(1/1.010492)};
 if(name=="tungsten")return {float(1/1.218830),1,float(2.032630/1.218830)};
 if(name=="fluorescent")return {1.254695f,1,1.600265f};
 if(name=="hmi")return {float(1.183075/1.034516),1,float(1/1.034516)};
 throw std::runtime_error("Unknown LightPhase white-balance preset");
}
std::array<float,3> cameraTemperatureTint(const QString &model,float kelvin,float tint,CameraWBScales scales){
 validateScales(scales);
 if(!std::isfinite(kelvin)||!std::isfinite(tint))throw std::runtime_error("Nonfinite temperature or tint");
 const auto &curve=kelvinCurve(model);
 const float low=1.f/(curve.u[0]*curve.u[0])+100.f,high=1.f/(curve.u.back()*curve.u.back())-1000.f;
 const double k=std::clamp(double(kelvin),double(low),double(high));const float u=float(1./std::sqrt(k));
 int i=0;while(i<int(curve.u.size())-2&&u<=curve.u[i+1])++i;
 const float h=curve.h[i]+(curve.h[i+1]-curve.h[i])*((u-curve.u[i])/(curve.u[i+1]-curve.u[i]));
 const double internalTint=std::clamp(double(tint)*.001,-.09989999979734421,.09989999979734421);
 const float factor=float(internalTint/.10000000149011612)+1.f;
 const float blue=curve.blueAt(h)*factor,red=h<1?(h*blue)/(1-h):1.f;
 return {float(std::clamp(double(red)*scales[0],double(.001f),8.)),1,float(std::clamp(double(blue)*scales[1],double(.001f),8.))};
}
std::array<float,2> cameraGainsToTemperatureTint(const QString &model,const std::array<float,3> &gains,CameraWBScales scales){
 validateScales(scales);
 for(float value:gains)if(!std::isfinite(value)||value<=0)throw std::runtime_error("Invalid white-balance gains");
 // Original converter clamps channels before G-normalizing.
 const float green=float(std::clamp(double(gains[1]),double(.009999999776482582),20.));
 const float blue=float(std::clamp(double(gains[2])/scales[1],double(.009999999776482582),20.)/green);
 const float red=float(std::clamp(double(gains[0])/scales[0],double(.009999999776482582),20.)/green);
 const auto &curve=kelvinCurve(model);const float h=std::min(red/(red+blue),.9990000128746033f);const int i=curve.segment(h);
 const float f=(h-curve.h[i])/(curve.h[i+1]-curve.h[i]),u=curve.u[i]+f*(curve.u[i+1]-curve.u[i]);
 const float baseBlue=curve.blueAt(h);const float tint=((blue-baseBlue)/baseBlue)*.10000000149011612f;
 return {std::clamp(1.f/(u*u),800.f,14000.f),std::clamp(tint,-.1f,.1f)*1000.f};
}
std::array<float,3> lightPhaseTemperatureTint(float kelvin,float tint){return cameraTemperatureTint("LightPhase",kelvin,tint);}
std::array<float,2> lightPhaseGainsToTemperatureTint(const Gains &gains){return cameraGainsToTemperatureTint("LightPhase",gains);}
QStringList cameraWhiteBalancePresets(const QString &model){
 const auto &table=requireCameraWBTable(model);
 if(table.key==lpTableKey)return lightPhaseWhiteBalancePresets();
 if(table.key==h25TableKey)return {"daylight","flash","tungsten","fluorescent"};
 QStringList names;for(const auto &p:table.named)names<<p.name;return names;
}
static Gains uncalibratedCameraWhiteBalancePreset(const QString &model,const QString &name){
 const auto &table=requireCameraWBTable(model);
 if(table.key==lpTableKey)return lightPhaseWhiteBalancePreset(name);
 if(table.key==h25TableKey){
  if(name=="daylight")return {2.85f,1,1.47f};if(name=="flash")return {3.11f,1,1.21f};
  if(name=="tungsten")return {2.22f,1,2.15f};if(name=="fluorescent")return {1.97f,1,2.54f};
 }
 for(const auto &p:table.named)if(p.name==name)return {float(p.rgb[0]/p.rgb[1]),1,float(p.rgb[2]/p.rgb[1])};
 throw std::runtime_error("No recovered factory preset for requested camera/name");
}
Gains cameraWhiteBalancePreset(const QString &model,const QString &name,CameraWBScales scales){
 validateScales(scales);auto g=uncalibratedCameraWhiteBalancePreset(model,name);g[0]=float(double(g[0])*scales[0]);g[2]=float(double(g[2])*scales[1]);return g;
}
Gains cameraDerivedWhiteBalancePreset(const QString &model,const QString &name,CameraWBScales scales){
 const float k=name=="cloudy"?6500.f:name=="shade"?7500.f:name=="hmi"?5600.f:0.f;
 if(k==0)throw std::runtime_error("Unknown derived white-balance preset");
 return cameraTemperatureTint(model,k,0,scales);
}
static WhiteBalanceEstimate independentEstimate(const std::vector<std::array<float,3>> &grid,int w,int h,float white,const QString &method){
    if(w<=0||h<=0||size_t(w)*h!=grid.size()||!std::isfinite(white)||white<=0)throw std::runtime_error("Invalid white-balance grid");
    if(method!="grayness-index"&&method!="gray-world"&&method!="shades-of-gray")throw std::runtime_error("Unknown automatic WB method");
    const size_t n=grid.size();std::vector<bool> valid(n);std::array<double,3>sum{},moment{};int count=0;
    for(size_t i=0;i<n;++i){const auto &p=grid[i];const float lo=*std::min_element(p.begin(),p.end()),hi=*std::max_element(p.begin(),p.end());
        valid[i]=std::isfinite(p[0])&&std::isfinite(p[1])&&std::isfinite(p[2])&&lo>=64&&hi<white*.95f&&p[1]>=256;
        if(valid[i]){++count;for(int c=0;c<3;++c){sum[c]+=p[c];moment[c]+=std::pow(p[c]/double(white),6);}}
    }
    if(method=="gray-world"||count<32)return fromSum(sum,count,"auto-gray-world");
    for(auto &v:moment)v=std::pow(v/count,1./6);
    auto fallback=fromSum(moment,count,"auto-shades-of-gray-p6");
    if(method=="shades-of-gray"||w<12||h<12)return fallback;
    Plane sm[3];for(int c=0;c<3;++c){Plane p(n);for(size_t i=0;i<n;++i)p[i]=grid[i][c]/double(white);sm[c]=box(p,w,h);}
    Plane contrast(n,0),logs[2];logs[0].resize(n);logs[1].resize(n);
    for(int c=0;c<3;++c){auto d=derivative(sm[c],w,h);for(size_t i=0;i<n;++i)contrast[i]=std::max(contrast[i],d[i]);}
    for(size_t i=0;i<n;++i){const double total=sm[0][i]+sm[1][i]+sm[2][i];logs[0][i]=std::log(std::max(sm[0][i],1e-12)/std::max(total,1e-12));logs[1][i]=std::log(std::max(sm[2][i],1e-12)/std::max(total,1e-12));}
    auto dr=derivative(logs[0],w,h),db=derivative(logs[1],w,h);Plane score(n);double largest=0;
    for(size_t i=0;i<n;++i){score[i]=std::hypot(dr[i],db[i]);largest=std::max(largest,score[i]);valid[i]=valid[i]&&contrast[i]>1e-4;}
    for(size_t i=0;i<n;++i)if(!valid[i])score[i]=largest;
    score=box(score,w,h);std::vector<size_t>indices;
    for(int y=5;y<h-5;++y)for(int x=5;x<w-5;++x){size_t i=size_t(y)*w+x;if(valid[i]&&std::isfinite(score[i]))indices.push_back(i);}
    if(indices.size()<32)return fallback;
    const auto wanted=std::min(indices.size(),std::max(size_t(32),n/1000));
    std::partial_sort(indices.begin(),indices.begin()+wanted,indices.end(),[&](size_t a,size_t b){return score[a]<score[b];});
    sum={};for(size_t j=0;j<wanted;++j)for(int c=0;c<3;++c)sum[c]+=grid[indices[j]][c];
    return fromSum(sum,int(wanted),"auto-grayness-index-cvpr2019");
}
WhiteBalanceEstimate estimateWhiteBalance(const std::vector<std::array<float,3>> &grid,int w,int h,float white,const WhiteBalanceOptions &options){
 if(w<=0||h<=0||size_t(w)*h!=grid.size()||!std::isfinite(white)||white<=0)throw std::runtime_error("Invalid white-balance grid");
 if(!std::isfinite(options.strength)||options.strength<0||options.strength>1||!std::isfinite(options.temperatureBias)||!std::isfinite(options.tintBias))throw std::runtime_error("Invalid automatic white-balance settings");
 validateScales(options.calibrationScales);
 if(options.method=="camera-auto")requireCameraWBTable(options.cameraModel);
 Gains reference;
 const Gains legacyDefault{1.268546f,1,1.1511f};
 const bool hasReference=options.referenceGainsSpecified||options.referenceGains!=legacyDefault;
 if(hasReference)reference=normalized(options.referenceGains);
 else{
  const auto model=resolveCameraWhiteBalanceModel(std::nullopt,options.cameraModel);
  reference=model.resolved&&model.color?cameraWhiteBalancePreset(model.key,"daylight",options.calibrationScales):Gains{1,1,1};
 }
 auto out=options.method=="camera-auto"?cameraAuto(grid,w,h,white,reference,options):independentEstimate(grid,w,h,white,options.method);
 if(options.method!="camera-auto")out.confidence=out.method=="unity-insufficient-signal"?0:std::min(1.f,out.samples/128.f);
 // A failed estimator keeps the actual per-image reference, rather than
 // letting the old GI unity fallback silently discard a camera setting.
 if(out.confidence==0&&out.method!="auto-camera-gradient8-native-math"){out.gains=reference;if(options.method!="camera-auto")out.method="auto-reference-insufficient-signal";}
 out.gains=blend(reference,out.gains,options.strength);
 if(options.temperatureBias!=0||options.tintBias!=0){auto t=cameraGainsToTemperatureTint(options.cameraModel,out.gains,options.calibrationScales);out.gains=cameraTemperatureTint(options.cameraModel,t[0]+options.temperatureBias,t[1]+options.tintBias,options.calibrationScales);}
 describe(out,options.cameraModel,options.calibrationScales);
 if(options.method=="camera-auto"){
  const auto resolution=resolveCameraWhiteBalanceModel(std::nullopt,options.cameraModel);
  if(resolution.resolved&&!resolution.originalMathFixtureAvailable)out.method+="-model-constants-runtime-unverified";
 }
 return out;
}
WhiteBalanceEstimate estimateWhiteBalance(const std::vector<std::array<float,3>> &grid,int w,int h,float white,const QString &method){
 // Preserve legacy GI/gray fallback semantics for existing callers.
 if(method!="camera-auto"){auto out=independentEstimate(grid,w,h,white,method);describe(out);return out;}
 WhiteBalanceOptions options;options.method=method;return estimateWhiteBalance(grid,w,h,white,options);
}
