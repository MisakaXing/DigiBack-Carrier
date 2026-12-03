#include "c1_v9_math.h"
#include <algorithm>
#include <array>
#include <cmath>
namespace {
// Engine-900 scalar math, validated against isolated original functions.
// The constructor mirrors original POGradationCurve::GetPoints float roundtrip.
template<size_t N> struct C1V9FilmScalar {
 std::array<double,N> x{},y{},m{};
 std::array<double,N-1> a{},b{},c{};
 double firstSlope=0,lastSlope=0;
 C1V9FilmScalar(const std::array<unsigned,N> &px,const std::array<unsigned,N> &py){
  for(size_t i=0;i<N;++i){x[i]=float(px[i]*0x1p-32);y[i]=float(py[i]*0x1p-32);}
  std::array<double,N> u{};
  for(size_t i=1;i<N-1;++i){double s=(x[i]-x[i-1])/(x[i+1]-x[i-1]),p=s*m[i-1]+2;m[i]=(s-1)/p;double d=(y[i+1]-y[i])/(x[i+1]-x[i])-(y[i]-y[i-1])/(x[i]-x[i-1]);u[i]=(6*d/(x[i+1]-x[i-1])-s*u[i-1])/p;}
  for(int i=int(N)-2;i>=0;--i)m[i]=m[i]*m[i+1]+u[i];
  // Cache the exact cubic polynomial coefficients. Per-pixel evaluation
  // avoids divisions without a sampled LUT or input quantization.
  for(size_t i=0;i<N-1;++i){const double h=x[i+1]-x[i];
   a[i]=(m[i+1]-m[i])/(6*h);b[i]=m[i]/2;
   c[i]=(y[i+1]-y[i])/h-h*(2*m[i]+m[i+1])/6;
  }
  firstSlope=c.front();const double h=x.back()-x[N-2];
  lastSlope=(3*a.back()*h+2*b.back())*h+c.back();
 }
 float operator()(float v)const{
  if(v<x.front())return float(y[0]+(v-x[0])*firstSlope);
  if(v>x.back())return float(y.back()+(v-x.back())*lastSlope);
  const int i=std::clamp(int(std::upper_bound(x.begin(),x.end(),double(v))-x.begin())-1,0,int(N)-2);
  const double d=double(v)-x[i];
  return float(((a[i]*d+b[i])*d+c[i])*d+y[i]);
 }
 std::array<C1V9FilmSegment,N-1> segments() const {
  std::array<C1V9FilmSegment,N-1> result{};
  for(size_t i=0;i<result.size();++i)result[i]={float(x[i]),float(a[i]),float(b[i]),float(c[i]),float(y[i])};
  return result;
 }
};
const C1V9FilmScalar<8> &filmCurve() {
    static const C1V9FilmScalar<8> curve(
        {0,64585974,592038098,1076432906,1668471004,2152865812,3229298718,4294967295},
        {0,157286399,1776114294,2917133175,3659871880,3972037423,4219616991,4294967295});
    return curve;
}
const C1V9FilmScalar<9> &p25FilmCurve() {
    // Both original P25 Auto and Film Standard carry these exact nine knots.
    static const C1V9FilmScalar<9> curve(
        {0,131863030,489776972,847690913,1196186066,1789569706,2486560012,3221225471,4294967295},
        {0,203982615,974583607,1790514070,2538450327,3343048422,3853004961,4124981782,4294967295});
    return curve;
}
} // namespace
std::array<C1V9FilmSegment,7> c1V9FilmSegments(){return filmCurve().segments();}
std::array<C1V9FilmSegment,8> c1V9P25FilmSegments(){return p25FilmCurve().segments();}
float c1V9FilmEndSlope(){return float(filmCurve().lastSlope);}
float c1V9P25FilmEndSlope(){return float(p25FilmCurve().lastSlope);}
float c1V9LightPhaseFilm(float x){return filmCurve()(x);}
float c1V9P25Film(float x){return p25FilmCurve()(x);}
float c1V9Gamma(float x,bool piecewise){
 if(!piecewise)return std::pow(std::max(x,0.f),1.f/1.8f);
 if(x>.01947f)return 1.075f*std::sqrt(x)+(1.f-1.075f);
 return x>0?3.8521f*x:0.f;
}
