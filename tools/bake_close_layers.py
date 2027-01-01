#!/usr/bin/env python3
"""bake_close_layers.py: writes src/vr_close_layers_data.inc for src/vr_close_layers.cpp, from the installed game: which vertices of
the models below form a label or gauge that lies too close on the surface behind it (found with close_layers.py), and which way
out is. A label is a separate piece of the mesh: all its vertices move alike. Every LOD. Prints what it took; look at it."""
import os,sys
import numpy as np
import close_layers as c
from close_layers import U
# model: how far out (units); pieces with their nearest gap under MAXGAP, flat, at least MINAREA over the surface behind
MODELS={'props_industrial/cylinder_store':.3,'props_blackmesa/securitystation':.2,'props_vehicles/fuel_truck':.15,'props_vehicles/fuel_truck_destroyed':.15}   # not the metal crates (0.04-0.06): steady in pictures at 350-600 u
MAXGAP,MINAREA,THICK=.09,.8,.3
def lodmesh(n,L):
    """triangles as indices into the vertex array with its LOD fixups applied, and that array"""
    m,v,x=c.get(n),c.get(n[:-4]+'.vvd'),c.get(n[:-4]+'.dx90.vtx'); nf,fx,vs,ts=U('4i',v,48)
    A=np.frombuffer(v,dtype=np.dtype([('w','V16'),('p','<3f4'),('r','V20')]),offset=vs,count=(ts-vs)//48)['p']
    if nf: A=np.concatenate([A[s:s+k] for _l,s,k in (U('3i',v,fx+i*12) for i in range(nf))])
    I=[]; nb,bo=U('2i',m,232); xb=U('i',x,32)[0]
    for b in range(nb):
        mb=bo+b*16; mo=mb+U('i',m,mb+12)[0]; q=xb+b*8; xm=q+U('i',x,q+4)[0]
        if not U('i',m,mb+4)[0]: continue
        nm,mi,_nv,vi=U('4i',m,mo+72)
        if L>=U('i',x,xm)[0]: return None,A
        lod=xm+U('i',x,xm+4)[0]+12*L; xme=lod+U('i',x,lod+4)[0]
        for k in range(min(nm,U('i',x,lod)[0])):
            me=mo+mi+k*116; vo=vi//48+U('i',m,me+12)[0]; e=xme+k*9; ng,go=U('2i',x,e)
            for g in range(ng):
                s=e+go+g*25; nv,voff,ni,io=U('4i',x,s); ids=np.array([U('H',x,s+voff+j*9+4)[0] for j in range(nv)],int)+vo
                I.append(ids[np.frombuffer(x,'<u2',offset=s+io,count=ni//3*3).reshape(-1,3)])
    return np.concatenate(I)[:,::-1],A
def pieces(I,A):
    _u,w=np.unique(A.round(3),axis=0,return_inverse=True); w=w.ravel(); par=np.arange(w.max()+1)
    def root(a):
        while par[a]!=a: par[a]=par[par[a]]; a=par[a]
        return a
    for t in w[I]:
        a=root(t[0])
        for z in t[1:]: par[root(z)]=a
    return np.array([root(a) for a in w[I[:,0]]])
def main():
    c.init(); out=['// Made by tools/bake_close_layers.py from the stock models. Do not edit.']; rows=[]
    for n,far in MODELS.items():
        f='models/'+n+'.mdl'; m=c.get(f); move={}; first=[]   # middles of LOD 0's pieces: the lower LODs move the same ones
        for L in range(8):
            I,A=lodmesh(f,L)
            if I is None: break
            T=A[I].astype(float); N,a=c.normals(T); ok=a>1e-4; I,T,N,a=I[ok],T[ok],N[ok],a[ok]; lab=pieces(I,A); b=c.Bvh(T); s,P,_uv,W=c.samples(T,np.zeros((len(T),3,2)),a)
            t,h=b.cast(P,-N[s],.6,-5e-4,-2,-c.FACE,s); k=np.nonzero((h>=0)&(t>=.002)&(t<MAXGAP)&(lab[s]!=lab[h]))[0]; k=k[b.cast(P[k],N[s[k]],6.,2e-3,-2,2,s[k])[1]<0]
            mid={p:T[lab==p].reshape(-1,3) for p in np.unique(lab)}; mid={p:(v.min(0)+v.max(0))/2 for p,v in mid.items()}
            if L:
                for w,d in first:
                    p=min(mid,key=lambda p:np.linalg.norm(mid[p]-w)); e=np.linalg.norm(mid[p]-w); print(f'{n} LOD {L}: piece at {mid[p].round(1)}, {e:.2f} from its LOD 0 one'+('' if e<.4 else '   NONE'))
                    if e<.4:
                        for i in np.unique(I[lab==p]): move[int(i)]=d
                continue
            for p in np.unique(lab[s[k]]):
                q=k[lab[s[k]]==p]; ar=W[q].sum(); d=(N[s[q]]*W[q,None]).sum(0); d/=np.linalg.norm(d); v=T[lab==p].reshape(-1,3); th=np.ptp(v@d)
                take=ar>=MINAREA and th<THICK; print(f'{n} LOD {L}: piece of {(lab==p).sum()} triangles at {v.mean(0).round(1)}, size {np.ptp(v,0).round(2)}, thick {th:.2f}, gap {t[q].min():.3f}, area {ar:.1f}, out {d.round(2)}'+('' if take else '   LEFT'))
                if take:
                    first.append((mid[p],tuple(round(float(z)*far,4) for z in d)))
                    for i in np.unique(I[lab==p]): move[int(i)]=tuple(round(float(z)*far,4) for z in d)
        V=sorted(move); h=2166136261
        for i in V:
            for z in A[i].tobytes(): h=(h^z)*16777619&0xffffffff
        runs=[]
        for i in V:
            if runs and runs[-1][0]+runs[-1][1]==i and runs[-1][2]==move[i]: runs[-1][1]+=1
            else: runs.append([i,1,move[i]])
        id=os.path.basename(n); out.append(f'constexpr LayerRun k_{id}[] = {{'); out+=['    { %d, %d, { %sf, %sf, %sf } },'%(a_,b_,*map(repr,d_)) for a_,b_,d_ in runs]; out.append('};')
        name=m[12:76].split(b'\0')[0].decode().replace('\\','\\\\'); rows.append('    { 0x%08Xu, "%s", 0x%08Xu, %d, %d, k_%s, static_cast<int>(std::size(k_%s)) },'%(U('I',m,8)[0],name,h,len(A),len(V),id,id)); print('  ->',len(V),'vertices in',len(runs),'runs of',len(A))
    out+=['constexpr LayerModel kLayerModels[] = {','    // checksum, name, hash of the moved vertices, vertices in the model, moved']+rows+['};']
    open(os.path.join(c.HERE,'..','src','vr_close_layers_data.inc'),'w').write('\n'.join(out)+'\n')
if __name__=='__main__': main()
