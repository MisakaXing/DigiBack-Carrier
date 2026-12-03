// Isolated original C1 KelvinConverter with H25 factory points; never runs DLLMain.
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <sys/mman.h>
#include <math.h>
#define BASE 0x180000000UL
#define MS __attribute__((ms_abi))
typedef struct {int k,pad;double r,g,b,x,y,z;} Point;
typedef struct {double minK,maxK,tintRange,maxGain;Point *begin,*end,*cap;uint8_t ready,pad[7];} Converter;
typedef int(MS *ToRGB)(Converter*,double,double,double,double,double*,double*,double*,uint8_t*);
typedef int(MS *ToK)(Converter*,double,double,double,double,double,double*,double*,uint8_t*);
static double pts[][4]={{800,0.1,1.0,8.0},{1400,0.8,1.0,4.0},{2000,1.5299999713897705,1.0,2.759999990463257},{3000,2.2200000286102295,1.0,2.1500000953674316},{4000,2.740000009536743,1.0,1.600000023841858},{5000,3.0399999618530273,1.0,1.2999999523162842},{5500,3.109999895095825,1.0,1.2100000381469727},{6000,3.2699999809265137,1.0,1.1200000047683716},{7000,3.6500000953674316,1.0,1.0499999523162842},{10000,4.539999961853027,1.0800000429153442,1.0},{20000,7.760000228881836,1.4199999570846558,1}};
static float MS host_powf(float x,float y){return powf(x,y);}
int main(int argc,char**argv){
 FILE*f=fopen(argv[1],"rb");fseek(f,0,SEEK_END);long n=ftell(f);rewind(f);uint8_t*b=malloc(n);fread(b,1,n,f);fclose(f);
 uint32_t pe=*(uint32_t*)(b+0x3c);uint16_t ns=*(uint16_t*)(b+pe+6),op=*(uint16_t*)(b+pe+20);uint32_t size=*(uint32_t*)(b+pe+24+56);
 uint8_t*map=mmap((void*)BASE,size,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANON|MAP_FIXED,-1,0);if(map==MAP_FAILED){perror("mmap");return 1;}
 uint8_t*s=b+pe+24+op;for(int i=0;i<ns;i++,s+=40){uint32_t rva=*(uint32_t*)(s+12),sz=*(uint32_t*)(s+16),off=*(uint32_t*)(s+20);memcpy(map+rva,b+off,sz);}
 // Controlled test harness only: force original SSE dispatch; stack probe and
 // cookie functions return because this harness allocates valid local stack.
 *(uint32_t*)0x182d03290UL=1;*(uint8_t*)0x1822ffbc0UL=0xc3;*(uint8_t*)0x1822ff620UL=0xc3;
 uint8_t*j=(uint8_t*)0x1822e1220UL;j[0]=0x48;j[1]=0xb8;*(uint64_t*)(j+2)=(uint64_t)&host_powf;j[10]=0xff;j[11]=0xe0;
 if(mprotect(map,size,PROT_READ|PROT_EXEC)){perror("mprotect");return 2;}
 Point p[13]={0};for(int i=0;i<11;i++){Point*q=p+i+1;q->k=pts[i][0];q->r=pts[i][1];q->g=pts[i][2];q->b=pts[i][3];double sum=q->r+q->g+q->b;q->x=q->r/sum;q->y=q->g/sum;q->z=q->b/sum;}
 p[0]=p[1];p[12]=p[11];Converter c={800,14000,.1,8,p,p+13,p+13,1,{0}};
 if(argc>=3&&!strcmp(argv[2],"tile")){
  typedef void(MS *Tile)(void*,void*,uint16_t*,int,int,int,float,float,float,float*,float*,float*,float*,float*,float*);
  Tile tile=(Tile)0x180ce86d0UL;uint16_t rgb[16*16*3];
  for(int scene=0;scene<6;++scene){for(int y=0;y<16;++y)for(int x=0;x<16;++x){int i=(y*16+x)*3;int level=2000+700*x+200*y;rgb[i]=level*3/4;rgb[i+1]=level;rgb[i+2]=level*9/10;
   if(scene==1){rgb[i]=20000;rgb[i+1]=2000;rgb[i+2]=1000;}
   if(scene==2){rgb[i]=rgb[i+1]=rgb[i+2]=65535;}
   if(scene==3){rgb[i]=rgb[i+1]=rgb[i+2]=0;}
   if(scene==4){rgb[i]=level;rgb[i+1]=level*3/4;rgb[i+2]=level*2/3;}
   if(scene==5){rgb[i]=((x*101+y*193)%137)*400;rgb[i+1]=((x*197+y*109)%131)*470;rgb[i+2]=((x*181+y*137)%149)*430;}
  }float blue=0,green=0,r=0,g=0,b=0,confidence=0;tile(NULL,NULL,rgb,16*3,16,16,1.268546f,1,1.1511f,&blue,&green,&r,&g,&b,&confidence);printf("{\"scene\":%d,\"gains\":[%.12g,%.12g,%.12g],\"confidence\":%.12g,\"blue\":%.12g,\"green\":%.12g}\n",scene,r,g,b,confidence,blue,green);}
  return 0;
 }
 ToRGB fn=(ToRGB)0x180704370UL;ToK inverse=(ToK)0x180702740UL;
 if(argc>=3&&!strcmp(argv[2],"grid")){
  for(int k=800;k<=12000;k+=37)for(int tint=-90;tint<=90;tint+=15){double r,g,b,kt,tt;uint8_t clipped=0;fn(&c,k,tint*.001,1,1,&r,&g,&b,&clipped);inverse(&c,r,g,b,1,1,&kt,&tt,&clipped);printf("%d %d %.12g %.12g %.12g %.12g %.12g\n",k,tint,r,g,b,kt,tt*1000);}
  for(int ri=1;ri<=16;++ri)for(int bi=1;bi<=16;++bi){double kt,tt;uint8_t clipped=0;double r=.15+ri*.15,b=.2+bi*.19;inverse(&c,r,1,b,1,1,&kt,&tt,&clipped);printf("-1 0 %.12g 1 %.12g %.12g %.12g\n",r,b,kt,tt*1000);}
  return 0;
 }
 if(argc>=4){double r,g,bl,k=atof(argv[2]),t=atof(argv[3])/1000,kt,tt;uint8_t lim=0;int ret=fn(&c,k,t,1,1,&r,&g,&bl,&lim);inverse(&c,r,g,bl,1,1,&kt,&tt,&lim);printf("{\"k\":%.9g,\"tint\":%.9g,\"rgb\":[%.12g,%.12g,%.12g],\"inverse\":[%.12g,%.12g],\"return\":%d,\"limited\":%d}\n",k,t*1000,r,g,bl,kt,tt*1000,ret,lim);return 0;}
 for(int k=800;k<=12000;k+=100){double r,g,bl;uint8_t lim=0;int ret=fn(&c,k,0,1,1,&r,&g,&bl,&lim);printf("%d %.12g %.12g %.12g %d %d\n",k,r,g,bl,ret,lim);}
}
