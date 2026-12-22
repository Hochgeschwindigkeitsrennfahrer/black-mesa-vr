#!/usr/bin/env python3
"""Convert local HEVR-inspection.json to test-only bind matrices; do not commit output."""
import argparse,json,pathlib
p=argparse.ArgumentParser()
p.add_argument('inspection',type=pathlib.Path)
p.add_argument('out',type=pathlib.Path)
a=p.parse_args()
a.out.mkdir(parents=True,exist_ok=True)
for model in json.loads(a.inspection.read_text())['models']:
    name=model['name']
    if name not in ('mp_scientist_hev','mp_scientist','hev_gordon'):continue
    dest=a.out/(name+'.rig')
    with dest.open('w') as f:
        for b in model['links']:
            x,y,z,w=b['q'];tx,ty,tz=b['xyz']
            mat=[1-2*(y*y+z*z),2*(x*y+z*w),2*(x*z-y*w),0,
                 2*(x*y-z*w),1-2*(x*x+z*z),2*(y*z+x*w),0,
                 2*(x*z+y*w),2*(y*z-x*w),1-2*(x*x+y*y),0,
                 tx,ty,tz,1]
            f.write(b['name']+' '+str(b['parent'])+' '+' '.join(str(v) for v in mat)+'\n')
    print(dest)
