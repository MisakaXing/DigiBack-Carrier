#!/usr/bin/env python3
"""Offline C1-resource probes, not Capture One execution or pixel equivalence.
Keeps the RAW matrix, recovered hue-preserving film math, and separate ICC
conversion. Gamma branch/recipe are explicit hypotheses in the output report.
"""
import argparse,ctypes,hashlib,json
from pathlib import Path
import numpy as np
from scipy.interpolate import CubicSpline
from PIL import Image,ImageCms
p=argparse.ArgumentParser();p.add_argument('--meta',required=True);p.add_argument('--wb-report',required=True);p.add_argument('--output',required=True);p.add_argument('--inventory',default='evidence/c1-color/resources/inventory.json');p.add_argument('--library',default='/opt/homebrew/lib/liblcms2.dylib');a=p.parse_args()
meta=Path(a.meta);m=json.loads(meta.read_text());wb=json.loads(Path(a.wb_report).read_text());out=Path(a.output);out.mkdir(parents=True,exist_ok=True);inventory=json.loads(Path(a.inventory).read_text());data=(meta.parent/m['raw_file']).read_bytes();digest=hashlib.sha256(data).hexdigest()
raw=np.frombuffer(data,dtype='<u2').reshape(m['raw_height'],m['raw_width']).astype(float)
if m.get('black_correction'):
 edge=np.median(raw[:,2:18],axis=1);black=np.array([np.round(np.median(edge[max(y%2,y-16):min(raw.shape[0],y+17):2])) for y in range(raw.shape[0])]);raw=np.maximum(raw-black[:,None],0)
else:black=np.zeros(raw.shape[0])
x,y,w,h=m['crop'];x+=(x&1);y+=(y&1);w=(w-2)//2*2;h=(h-2)//2*2
# One complete Bayer quad per preview pixel, half size; no missing photosite.
c=np.array([{'R':0,'G':1,'B':2}[v] for v in m['cfa']]).reshape(2,2);rgb=np.zeros((h//2,w//2,3));counts=np.zeros(3)
for j in range(2):
 for i in range(2):rgb[:,:,c[j,i]]+=raw[y+j:y+h:2,x+i:x+w:2];counts[c[j,i]]+=1
rgb/=counts;rgb*=np.array(wb['wb']);matrix=np.array(m['color_matrix']).reshape(3,3);white=m.get('white_level',65532)-black.max();romm=(rgb@matrix.T)/white
points=next(v['points_div_uint32max'] for v in inventory['lightphase_curves'] if v['relative_path'].endswith('-Film Standard.fcrv'));spline=CubicSpline(*np.array(points).T,bc_type='natural')
A=np.array([[1.821573,-.557973,-.263600],[-.238584,1.234391,.004193],[-.019920,-.190733,1.210653]])
B=np.array([[.587731,.285289,.126981],[.113504,.864778,.021718],[.027552,.140936,.831512]])
weights=np.array([.288047,.711861,.000092])
def film(v):
 # Recovered applyFilmcurve SSE: curve an expanded RGB, then affine-transform
 # the ORIGINAL RGB using its luma and the curved luma/saturation.
 t=v@A.T;index=np.clip(np.trunc(t*65535),0,65534).astype(int);lut=spline(np.arange(65537)/65536)*65536
 curved=lut[index]+(lut[index+1]-lut[index])*(t*65535-index)
 curved=np.maximum((curved@B.T)/65535,0)
 vmax=v.max(axis=2);vmin=v.min(axis=2);cmax=curved.max(axis=2);cmin=curved.min(axis=2);delta=vmax-vmin;cdelta=cmax-cmin;luma=v@weights;target=curved@weights
 denom=cmax*delta+cdelta*(luma-vmax)
 slope=np.divide(cdelta*target,denom,out=np.zeros_like(target),where=(delta>0.1/65535)&(np.abs(denom)>1e-20));offset=target-luma*slope
 mask=offset<0;slope=np.where(mask,np.divide(target,luma,out=np.zeros_like(target),where=luma!=0),slope);offset=np.maximum(offset,0)
 return slope[:,:,None]*v+offset[:,:,None]
def gamma(v,kind):
 v=np.clip(v,0,1)
 if kind=='power18':return v**(1/1.8)
 return np.where(v<=.01947,3.852099895477295*v,1.0750000476837158*np.sqrt(v)-.07500004768371582)
lib=ctypes.CDLL(a.library)
for name,args,restype in [('cmsOpenProfileFromFile',[ctypes.c_char_p,ctypes.c_char_p],ctypes.c_void_p),('cmsCreate_sRGBProfile',[],ctypes.c_void_p),('cmsCreateTransform',[ctypes.c_void_p,ctypes.c_uint32,ctypes.c_void_p,ctypes.c_uint32,ctypes.c_uint32,ctypes.c_uint32],ctypes.c_void_p),('cmsDoTransform',[ctypes.c_void_p,ctypes.c_void_p,ctypes.c_void_p,ctypes.c_uint32],None),('cmsCloseProfile',[ctypes.c_void_p],None),('cmsDeleteTransform',[ctypes.c_void_p],None)]:fn=getattr(lib,name);fn.argtypes=args;fn.restype=restype
rgbdbl=(1<<22)|(4<<16)|(3<<3);srgb=lib.cmsCreate_sRGBProfile();records=[]
for profile in inventory['lightphase_profiles']:
 src=lib.cmsOpenProfileFromFile(profile['path'].encode(),b'r');tr=lib.cmsCreateTransform(src,rgbdbl,srgb,rgbdbl,0,0x100);assert tr
 label=Path(profile['path']).stem.replace('PhaseOneLightPhase-','').replace(' ','-')
 for curve in ['none','film-standard']:
  for encoding in ['native-piecewise','power18']:
   linear=romm*1.35
   if curve!='none':linear=film(linear)
   encoded=np.ascontiguousarray(gamma(linear,encoding),dtype=np.float64);result=np.empty_like(encoded);lib.cmsDoTransform(tr,encoded.ctypes.data,result.ctypes.data,encoded.shape[0]*encoded.shape[1]);name=f'{label}-{curve}-{encoding}.jpg';Image.fromarray(np.round(np.clip(result,0,1)*255).astype('uint8')).save(out/name,quality=95,icc_profile=ImageCms.ImageCmsProfile(ImageCms.createProfile('sRGB')).tobytes())
   records.append({'file':name,'profile_sha256':profile['sha256'],'curve':curve,'encoding':encoding,'flow_adjust_hypothesis':1.35,'validation':'rejected as complete pipeline: film composition washes out this scene; intermediate LUT composition remains unresolved','dimensions':[encoded.shape[1],encoded.shape[0]],'pipeline':'row black -> fixed camera WB -> RAW0x106 matrix -> flow gain 1.35 hypothesis -> native film if selected -> explicit gamma branch -> original LightPhase ICC via LittleCMS -> sRGB','limits':'half-size Bayer quad preview; no factory demosaic or dark calibration; source/recipe fields not observed at runtime'})
 lib.cmsDeleteTransform(tr);lib.cmsCloseProfile(src)
lib.cmsCloseProfile(srgb)
assert hashlib.sha256((meta.parent/m['raw_file']).read_bytes()).hexdigest()==digest
(out/'report.json').write_text(json.dumps({'raw_sha256':digest,'wb':wb['wb'],'renders':records,'source':'Static C1 math and resources plus independent LittleCMS; not original program execution'},indent=2))
print(json.dumps({'renders':len(records),'output':str(out)}))
