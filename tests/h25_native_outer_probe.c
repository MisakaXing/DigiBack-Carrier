// Isolated native AWB math with recovered H25 provider constants; not full H25 runtime.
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

typedef struct {double r,g,b;uint64_t pad;const char *name;uint64_t pad2[3];} Named;
typedef struct {void *begin,*end,*cap;} Vec;
typedef struct {void **vtable;uint16_t *pixels;int stride,w,h;} Buffer;
static Converter *nativeConverter;
static int metadataVariant=0;
static int MS fnumber(void *image,double *out){*out=metadataVariant==3?1.4:8;return metadataVariant!=0;}
static int MS exposureTime(void *image,double *out){*out=metadataVariant==3?.04:.01;return metadataVariant!=0;}
static int MS isoValue(void *image,int *out){*out=metadataVariant==3?800:50;return metadataVariant!=0;}
static int MS flashValue(void *image,int *out){*out=metadataVariant==2;return metadataVariant!=0;}
static Named named[5];
static void MS nothing(void){}
static int MS zero(void){return 0;}
static void *MS allocate(size_t n){return calloc(1,n);}
static void *MS ippAllocate(int n){void *p=NULL;posix_memalign(&p,64,n*4);return p;}
static void MS ippRelease(void *p){free(p);}
static void MS destroy(Buffer *b,int flags){free(b->pixels);free(b);}
static void *bufferVtable[]={destroy};
static Buffer *MS bufferCtor(Buffer *b,void *manager,const char *name){memset(b,0,sizeof(*b));b->vtable=bufferVtable;return b;}
static void MS format(Buffer *b,int w,int h,int p0,int p1,int p2){b->w=w;b->h=h;b->stride=(w*6+31)&~31;b->pixels=calloc(b->stride,h);}
static uint16_t *MS inner(Buffer *b){return b->pixels;}
static int MS stride(Buffer *b){return b->stride;}
static int MS width(Buffer *b){return b->w;}
static int MS height(Buffer *b){return b->h;}
static void MS fill(Buffer *b,int value){memset(b->pixels,value,b->stride*b->h);}
static void *MS vecInit(Vec *v){memset(v,0,sizeof(*v));return v;}
static void *MS vecMove(Vec *d,Vec *s){*d=*s;memset(s,0,sizeof(*s));return d;}
static size_t MS vecSize(Vec *v){return ((char*)v->end-(char*)v->begin)/sizeof(Named);}
static Named *MS vecAt(Vec *v,size_t i){return ((Named*)v->begin)+i;}
static size_t MS find(const char **name,const char *needle,size_t start){const char *s=strstr(*name+start,needle);return s?(size_t)(s-*name):SIZE_MAX;}
static Vec *MS presets(void *image,Vec *v){v->begin=named;v->end=named+5;v->cap=named+5;return v;}
static void MS rgbToKelvin(void *image,double r,double g,double b,double *k,double *t){uint8_t limited=0;((ToK)0x180702740UL)(nativeConverter,r,g,b,1,1,k,t,&limited);*t*=1000;}
static void MS kelvinToRgb(void *image,double k,double t,double *r,double *g,double *b){uint8_t limited=0;((ToRGB)0x180704370UL)(nativeConverter,k,t*.001,1,1,r,g,b,&limited);}
static float MS host_log2f(float x){return log2f(x);}
static double MS host_log2(double x){return log2(x);}
typedef struct {int w,h;} ROI;
static uint16_t roundEven(unsigned sum){unsigned q=sum>>8,v=sum&255;if(v>128||(v==128&&(q&1)))++q;return q;}
static int MS filterRow(const uint16_t *src,int ss,uint16_t *dest,int ds,ROI roi,const int *kernel,int count,int anchor,int divisor){
 for(int y=0;y<roi.h;++y)for(int x=0;x<roi.w;++x)for(int c=0;c<3;++c){unsigned sum=0;for(int k=0;k<count;++k)sum+=((const uint16_t*)((const char*)src+y*ss))[(x+k-anchor)*3+c]*kernel[k];((uint16_t*)((char*)dest+y*ds))[x*3+c]=roundEven(sum);}return 0;
}
static int MS filterColumn(const uint16_t *src,int ss,uint16_t *dest,int ds,ROI roi,const int *kernel,int count,int anchor,int divisor){
 for(int y=0;y<roi.h;++y)for(int x=0;x<roi.w;++x)for(int c=0;c<3;++c){unsigned sum=0;for(int k=0;k<count;++k)sum+=((const uint16_t*)((const char*)src+(y+k-anchor)*ss))[x*3+c]*kernel[k];((uint16_t*)((char*)dest+y*ds))[x*3+c]=roundEven(sum);}return 0;
}
static void hook(uint64_t address,void *fn){uint8_t *j=(uint8_t*)address;j[0]=0x48;j[1]=0xb8;*(uint64_t*)(j+2)=(uint64_t)fn;j[10]=0xff;j[11]=0xe0;}
static int outerProbe(Converter *converter,int scenes){
 nativeConverter=converter;
 struct {uint64_t addr;void *fn;} hooks[]={
 {0x180608e80,zero},{0x180ccab80,zero},{0x180cea250,zero},{0x180ccd330,zero},
 {0x1808226b0,inner},{0x18048fe60,stride},{0x180721cb0,width},{0x180824630,height},
 {0x1822ff5a0,allocate},{0x18081e460,bufferCtor},{0x1808240e0,format},{0x180822a80,fill},{0x180821600,nothing},
 {0x1806cd1c0,fnumber},{0x1806cf0c0,exposureTime},{0x1803ac160,vecInit},{0x180539da0,vecMove},{0x1803b4560,nothing},
 {0x180002a70,vecSize},{0x180539d90,vecAt},{0x18003cff0,find},{0x18144adc0,filterRow},{0x18144ade0,filterColumn},
 {0x1822e1680,host_log2f},{0x1822e16e0,host_log2},{0x18223d3d0,ippAllocate},{0x18152e350,ippRelease}};
 for(int i=0;i<sizeof(hooks)/sizeof(*hooks);++i){if(getenv("PHASEONE_NATIVE_REAL_IPP")&&(hooks[i].addr==0x18144adc0||hooks[i].addr==0x18144ade0))continue;hook(hooks[i].addr,hooks[i].fn);}
 double gains[][3]={{2.85,1,1.47},{3.11,1,1.21},{1.97,1,2.54},{2.22,1,2.15},{2.85,1,1.47}};
 const char *names[]={"shot","flash","fluorescent","tungsten","daylight"};
 for(int i=0;i<5;++i){named[i].r=gains[i][0];named[i].g=gains[i][1];named[i].b=gains[i][2];named[i].name=names[i];}
 void *vtable[400]={0};vtable[1048/8]=presets;vtable[1088/8]=rgbToKelvin;vtable[1096/8]=kelvinToRgb;vtable[1688/8]=flashValue;vtable[1440/8]=isoValue;
 void *image[]={vtable};uint8_t *manager=calloc(1,0x223800),settings[1024]={0};*(void**)(manager+152)=image;
 const char *proxyPath=getenv("PHASEONE_NATIVE_PROXY");int proxyWidth=proxyPath?atoi(getenv("PHASEONE_NATIVE_WIDTH")):120,proxyHeight=proxyPath?atoi(getenv("PHASEONE_NATIVE_HEIGHT")):100;
 Buffer buffer={0};format(&buffer,proxyWidth,proxyHeight,0,0,0);void *proxy[4]={0};proxy[3]=&buffer;*(void**)(manager+0x2236a8)=proxy;
 typedef int(MS *Auto)(void*,void*,float*,float*,float*);Auto autoWb=(Auto)0x180ce63d0UL;
 for(int scene=0;scene<scenes;++scene){if(proxyPath){FILE *f=fopen(proxyPath,"rb");for(int y=0;y<buffer.h;++y)fread((char*)buffer.pixels+y*buffer.stride,6,buffer.w,f);fclose(f);}
 if(!proxyPath)for(int y=0;y<buffer.h;++y)for(int x=0;x<buffer.w;++x){uint16_t *p=(uint16_t*)((char*)buffer.pixels+y*buffer.stride)+3*x;int level=2000+95*x+70*y+200*sin((x+y)*.12);
   if(scene<3){double rr=scene==1?2.22:scene==2?1.97:2.85,bb=scene==1?2.15:scene==2?2.54:1.47;p[0]=level/rr;p[1]=level;p[2]=level/bb;}
   if(scene==3){p[0]=20000;p[1]=2000;p[2]=1000;}
   if(scene==4){p[0]=p[1]=p[2]=0;}
   if(scene==5){p[0]=p[1]=p[2]=65535;}
   if(scene>=6){p[0]=((x*(101+scene)+y*193)%137)*400;p[1]=((x*197+y*(109+scene))%131)*470;p[2]=((x*181+y*137)%149)*430;}
  }
  float r=0,g=0,b=0;int result=autoWb(manager,settings,&r,&g,&b);printf("{\"scene\":%d,\"result\":%d,\"gains\":[%.12g,%.12g,%.12g]}\n",scene,result,r,g,b);
 }
 return 0;
}
int native_main(int argc,char**argv){
 FILE*f=fopen(argv[1],"rb");fseek(f,0,SEEK_END);long n=ftell(f);rewind(f);uint8_t*b=malloc(n);fread(b,1,n,f);fclose(f);
 uint32_t pe=*(uint32_t*)(b+0x3c);uint16_t ns=*(uint16_t*)(b+pe+6),op=*(uint16_t*)(b+pe+20);uint32_t size=*(uint32_t*)(b+pe+24+56);
 uint8_t*map=mmap((void*)BASE,size,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANON|MAP_FIXED,-1,0);if(map==MAP_FAILED){perror("mmap");return 1;}
 uint8_t*s=b+pe+24+op;for(int i=0;i<ns;i++,s+=40){uint32_t rva=*(uint32_t*)(s+12),sz=*(uint32_t*)(s+16),off=*(uint32_t*)(s+20);memcpy(map+rva,b+off,sz);}
 // Controlled test harness only: force original SSE dispatch; stack probe and
 // cookie functions return because this harness allocates valid local stack.
 *(uint32_t*)0x182d03290UL=1;*(uint32_t*)0x182d015c8UL=1;*(uint8_t*)0x1822ffbc0UL=0xc3;*(uint8_t*)0x1822ff620UL=0xc3;
 uint8_t*j=(uint8_t*)0x1822e1220UL;j[0]=0x48;j[1]=0xb8;*(uint64_t*)(j+2)=(uint64_t)&host_powf;j[10]=0xff;j[11]=0xe0;
 if(mprotect(map,size,PROT_READ|PROT_WRITE|PROT_EXEC)){perror("mprotect");return 2;}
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
 if(argc>=3&&!strcmp(argv[2],"outer")){metadataVariant=argc>4?atoi(argv[4]):0;return outerProbe(&c,argc>3?atoi(argv[3]):16);}
 ToRGB fn=(ToRGB)0x180704370UL;ToK inverse=(ToK)0x180702740UL;
 if(argc>=3&&!strcmp(argv[2],"grid")){
  for(int k=800;k<=12000;k+=37)for(int tint=-90;tint<=90;tint+=15){double r,g,b,kt,tt;uint8_t clipped=0;fn(&c,k,tint*.001,1,1,&r,&g,&b,&clipped);inverse(&c,r,g,b,1,1,&kt,&tt,&clipped);printf("%d %d %.12g %.12g %.12g %.12g %.12g\n",k,tint,r,g,b,kt,tt*1000);}
  for(int ri=1;ri<=16;++ri)for(int bi=1;bi<=16;++bi){double kt,tt;uint8_t clipped=0;double r=.15+ri*.15,b=.2+bi*.19;inverse(&c,r,1,b,1,1,&kt,&tt,&clipped);printf("-1 0 %.12g 1 %.12g %.12g %.12g\n",r,b,kt,tt*1000);}
  return 0;
 }
 if(argc>=6&&!strcmp(argv[2],"inverse")){double k,t;uint8_t lim=0;inverse(&c,atof(argv[3]),atof(argv[4]),atof(argv[5]),1,1,&k,&t,&lim);printf("%.12g %.12g %d\n",k,t*1000,lim);return 0;}
 if(argc>=4){double r,g,bl,k=atof(argv[2]),t=atof(argv[3])/1000,kt,tt;uint8_t lim=0;int ret=fn(&c,k,t,1,1,&r,&g,&bl,&lim);inverse(&c,r,g,bl,1,1,&kt,&tt,&lim);printf("{\"k\":%.9g,\"tint\":%.9g,\"rgb\":[%.12g,%.12g,%.12g],\"inverse\":[%.12g,%.12g],\"return\":%d,\"limited\":%d}\n",k,t*1000,r,g,bl,kt,tt*1000,ret,lim);return 0;}
 for(int k=800;k<=12000;k+=100){double r,g,bl;uint8_t lim=0;int ret=fn(&c,k,0,1,1,&r,&g,&bl,&lim);printf("%d %.12g %.12g %.12g %d %d\n",k,r,g,bl,ret,lim);}
 return 0;
}

int main(int argc,char**argv){return native_main(argc,argv);}
