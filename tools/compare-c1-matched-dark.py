"""Independent reconstruction and measurement of recovered BB01 flags0/0 dark math."""
from pathlib import Path
import json,numpy as np,hashlib
p=Path('evidence/c1-color/matched-dark-20261028')
s=np.fromfile('artifacts/c1-red-latest/sensor-u16le.bin',dtype='<u2').reshape(2060,3120).astype(np.int32)
d=np.fromfile('artifacts/c1-dark-iso100/sensor-u16le.bin',dtype='<u2').reshape(2060,3120).astype(np.int32)
edge=lambda a:a[:,4:20].sum(axis=1,dtype=np.int64)+a[:,3104:3120].sum(axis=1,dtype=np.int64)
se,de=edge(s),edge(d);sr=se[5:104].copy();dr=de[5:104].copy();ss=int(sr.sum());ds=int(dr.sum());i=0;row=np.zeros(2060,np.int32);expected=s.copy()
for y in range(5,2053):
 if y>49 and y<2060-51:
  ss+=int(se[y+49])-int(sr[i]);ds+=int(de[y+49])-int(dr[i]);sr[i]=se[y+49];dr[i]=de[y+49];i=(i+1)%99
 row[y]=ss//3168-ds//3168
 expected[y,22:3094]=np.clip(s[y,22:3094]-d[y,22:3094]-row[y],0,65535)
native=np.fromfile(p/'iso100-native-matched-dark-u16le.bin',dtype='<u2').reshape(2060,3120).astype(np.int32)
assert np.array_equal(expected,native), (np.max(np.abs(expected-native)),np.count_nonzero(expected!=native))
# Same row median arithmetic as current renderer, before source flat-field.
e=np.median(s[:,2:18],axis=1);ob=np.array([np.floor(np.median(e[max(y%2,y-16):min(2060,y+17):2])+.5) for y in range(2060)],dtype=np.int32)
opt=np.maximum(0,s-ob[:,None]);delta=native-opt
r={'native_vs_independent_max_u16':0,'native_vs_independent_equal_samples':int(native.size),'scene':'ISO100, 6000us, counter15777','dark':'ISO100, 6000us, counter15778','row_drift_range':[int(row[5:2053].min()),int(row[5:2053].max())],'regions':{}}
for name,(x,y,w,h) in {'full_active':(22,6,3072,2046),'building_candidate_neutral':(210,210,800,700)}.items():
 stats={};means={}
 for channel,dy,dx in [('R',1,0),('G0',0,0),('G1',1,1),('B',0,1)]:
  yy=np.arange(y,y+h);yy=yy[yy%2==dy];xx=np.arange(x,x+w);xx=xx[xx%2==dx]
  a=opt[np.ix_(yy,xx)];b=native[np.ix_(yy,xx)];diff=b-a;mask=(a>1024)&(a<50000)
  stats[channel]={'all_delta_median':float(np.median(diff)),'all_delta_p01_p99':[float(np.quantile(diff,.01)),float(np.quantile(diff,.99))],'midtone_delta_mean':float(diff[mask].mean()),'midtone_original_mean':float(a[mask].mean()),'midtone_relative_mean_percent':float(100*diff[mask].mean()/a[mask].mean())};means[channel]=[float(a[mask].mean()),float(b[mask].mean())]
 g=[(means['G0'][j]+means['G1'][j])/2 for j in [0,1]]
 r['regions'][name]={'source_box':[x,y,w,h],'channels':stats,'ratio_change_percent':{c:100*((means[c][1]/g[1])/(means[c][0]/g[0])-1) for c in ['R','B']}}
r['caution']='The building patch is a candidate neutral area, not a calibrated gray target. Ratios measure black-method changes, not absolute white-balance accuracy. Original x86 flags0/0 math was executed; the complete C1 pipeline was not.'
(p/'matched-dark-comparison.json').write_text(json.dumps(r,indent=2)+'\n');print(json.dumps(r,indent=2))
