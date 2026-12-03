#include "../qt/egl_renderer.h"
#include <QCoreApplication>
#include <QJsonDocument>
#include <QJsonObject>
#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <iostream>

static void require(bool value,const char *message){if(!value)throw std::runtime_error(message);}
int main(int argc,char **argv){
 QCoreApplication app(argc,argv);
 try{
  constexpr int width=521,height=529,left=3,top=5,ow=511,oh=517;
  std::vector<quint16> pixels(size_t(width)*height);
  for(int y=0;y<height;++y)for(int x=0;x<width;++x)pixels[size_t(y)*width+x]=quint16((x*37+y*71+x*y)%65536);
  std::vector<float> black(height,0);
  const std::array<int,4> cfa{1,2,0,1};const std::array<float,3> wb{1,1,1};
  const float matrix[9]={1,0,0,0,1,0,0,0,1};
  // Integer coordinates, odd crop parity and vertical neighbours detect a
  // shifted or repeated strip and missing sensor rows at a strip boundary.
  const QString fragment=R"(
uniform highp usampler2D sensor;
uniform ivec2 cropOrigin;
out vec4 result;
void main(){
 ivec2 p=cropOrigin+ivec2(gl_FragCoord.xy);
 float a=float(texelFetch(sensor,p,0).r);
 float b=float(texelFetch(sensor,p+ivec2(0,-1),0).r);
 float c=float(texelFetch(sensor,p+ivec2(0,1),0).r);
 result=vec4(a/65535.,(a+b+c)/(3.*65535.),float(p.y)/1024.,1.);
})";
  EglRawJob job{width,height,left,top,ow,oh,pixels,black,cfa,wb,matrix,65535,65535,fragment,false,true};
  const auto full=renderSurfacelessEgl(job);require(full.rgba32.size()==size_t(ow)*oh*4,"Incomplete full GPU reference");
  int tiles=0;
  for(int rows:{3,127,256}){
   int next=0;job.floatTileRows=rows;
   job.floatTile=[&](int y,int n,const std::vector<float> &rgba){
    require(y==next && n==std::min(rows,oh-y),"Noncontiguous or oversized GPU strip");
    require(rgba.size()==size_t(ow)*n*4,"Wrong strip byte count");
    require(std::equal(rgba.begin(),rgba.end(),full.rgba32.begin()+size_t(y)*ow*4),"GPU strip changed pixels or a boundary");
    next+=n;++tiles;
   };
   const auto result=renderSurfacelessEgl(job);
   require(next==oh && result.rgba32.empty(),"Strip mode retained a full float image");
  }
  job.floatTileRows=0;bool rejected=false;
  try{renderSurfacelessEgl(job);}catch(const std::exception&){rejected=true;}
  require(rejected,"Invalid strip height accepted");
  std::cout<<QJsonDocument(QJsonObject{{"status","passed"},{"gpu",full.renderer},{"tested_strips",tiles},{"pixel_equality","exact float equality to full target"}}).toJson(QJsonDocument::Compact).constData()<<'\n';
  return 0;
 }catch(const std::exception &error){std::cerr<<error.what()<<'\n';return 1;}
}
