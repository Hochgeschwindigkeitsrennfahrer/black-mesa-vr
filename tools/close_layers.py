#!/usr/bin/env python3
"""close_layers.py [--json OUT] [--near 4] [map ...]: drawn surfaces so close behind another one that the depth buffer cannot
keep them apart where the player stands (z-fighting: pin boards, lab cabinet meters). Per placed prop: layers inside the
model, and the model against the wall, floor or brush behind or just in front of it. Reads the installed game; all maps when
none is named. Needs numpy, Pillow, g++.

Depth error (units) at distance d, near clip n, |p| from the map origin: (1.2e-7 |p| d + 6e-8 d^2) / n. Fits what was
measured: cabinet meters 0.018 at 290 u, pin board notes 0.5 at 1770 u and 9000 u from the origin.
Viewers = the map's AI nodes, items, NPCs, starts at eye height that see the spot past the world's brushes.
Score = screen pixels (one eye) that could show the wrong layer from the worst viewer x how different the layers look.
Overlays (posters, stains, signs laid on a wall by the map) lie exactly on it and live by $decal in their material = a depth
offset; the few without it are listed as [overlay].
Not covered: prop against prop, infodecals, displacements, body groups other than 0, other skins, lower LODs."""
import ctypes,io,json,math,os,re,struct,subprocess,sys,tempfile,time,zipfile
from collections import defaultdict
from multiprocessing import get_context
Pool=get_context("fork").Pool   # the workers use the indexes read here
import numpy as np
from PIL import Image
import blocked_pickups as bp
from blocked_pickups import U,G,VPK,dec,get,index,rot
GAP=.6; FOCAL=1700.; FACE=.985; HERE=os.path.dirname(os.path.abspath(__file__))
NEAR=4.
def lib():
    so=os.path.join(tempfile.gettempdir(),f'close_layers-{os.getuid()}.so'); src=HERE+'/close_layers.cpp'
    if not os.path.exists(so) or os.path.getmtime(so)<os.path.getmtime(src):
        subprocess.run(['g++','-O3','-march=native','-shared','-fPIC','-o',so+'.new',src],check=True); os.replace(so+'.new',so)
    l=ctypes.CDLL(so); l.bvh_new.restype=ctypes.c_void_p; l.bvh_free.argtypes=[ctypes.c_void_p]
    l.bvh_cast.argtypes=[ctypes.c_void_p]*4+[ctypes.c_int]+[ctypes.c_double]*3+[ctypes.c_void_p]*3; l.bvh_new.argtypes=[ctypes.c_void_p,ctypes.c_int]
    return l
L=None
class Bvh:
    def __init__(s,t): t=np.ascontiguousarray(t,float); s.h=L.bvh_new(t.ctypes.data,len(t))
    def __del__(s): L.bvh_free(s.h)
    def cast(s,o,d,tmax,tmin=0.,flo=-2.,fhi=2.,skip=None):
        n=len(o); o=np.ascontiguousarray(o,float); d=np.ascontiguousarray(d,float); m=np.ascontiguousarray(np.broadcast_to(tmax,(n,)),float)
        t=np.empty(n); i=np.empty(n,np.int32); k=None if skip is None else np.ascontiguousarray(skip,np.int32)
        L.bvh_cast(s.h,o.ctypes.data,d.ctypes.data,m.ctypes.data,n,tmin,flo,fhi,None if k is None else k.ctypes.data,t.ctypes.data,i.ctypes.data)
        return t,i
# --- materials
MAT={}; TEX={}
def vmt(name,depth=0):
    b=get('materials/'+name+'.vmt')
    if b is None: return None
    s=re.sub(r'//[^\n]*','',b.decode('latin1')); sh=re.match(r'\s*"?([\w/]+)"?',s); kv={k.lower():v.strip() for k,v in re.findall(r'"?([$%]?\w+)"?[ \t]+"?([^"\n{}]*)"?',s)}
    if 'include' in kv and depth<4:
        base=vmt(kv['include'].lower().replace('\\','/').removeprefix('materials/').removesuffix('.vmt'),depth+1)
        if base: return base[0],{**base[1],**kv}
    return (sh.group(1).lower() if sh else '?'),kv
def tex(name):
    """small RGBA copy of a texture, 0..1; None = unreadable"""
    if name in TEX: return TEX[name]
    r=None
    try:
        b=get('materials/'+name+'.vtf'); hs,w,h=struct.unpack_from('<IHH',b,12); fl,frames=struct.unpack_from('<IH',b,20); f=U('i',b,52)[0]; mips=b[56]; off=hs
        lf,lw,lh=struct.unpack_from('<iBB',b,57)
        if U('I',b,8)[0]>=3:
            for i in range(U('I',b,68)[0]):
                tag,o=struct.unpack_from('<4sI',b,80+8*i)
                if tag==b'\x30\0\0\0': off=o; break
        elif lf==13: off+=((lw+3)//4)*((lh+3)//4)*8
        bl={13:8,20:8,14:16,15:16}; px={0:4,12:4,16:4,2:3,3:3,1:4,11:4}
        sz=lambda a,c:((a+3)//4)*((c+3)//4)*bl[f] if f in bl else a*c*px[f]
        faces=6 if fl&0x4000 else 1; k=max(0,next((i for i in range(mips) if max(w>>i,h>>i)<=256),0))
        for m in range(mips-1,k,-1): off+=sz(max(w>>m,1),max(h>>m,1))*max(frames,1)*faces
        W,H=max(w>>k,1),max(h>>k,1); d=b[off:off+sz(W,H)]
        if f in bl:
            hd=b'DDS '+struct.pack('<7I44x',124,0x81007,H,W,len(d),0,1)+struct.pack('<2I4s5I',32,4,{8:b'DXT1'}.get(bl[f]) or (b'DXT3' if f==14 else b'DXT5'),0,0,0,0,0)+struct.pack('<5I',0x1000,0,0,0,0)
            r=np.asarray(Image.open(io.BytesIO(hd+d)).convert('RGBA'),float)/255
        else:
            a=np.frombuffer(d,np.uint8).reshape(H,W,px[f]).astype(float)/255
            a=a[...,{0:[0,1,2,3],12:[2,1,0,3],16:[2,1,0],2:[0,1,2],3:[2,1,0],1:[3,2,1,0],11:[1,2,3,0]}[f]]
            r=a if a.shape[2]==4 else np.dstack((a,np.ones((H,W))))
    except Exception: r=None
    TEX[name]=r; return r
def mat(name):
    """(what it does to depth, base texture or None, two-sided)"""
    if name in MAT: return MAT[name]
    v=vmt(name)
    if v is None: r=('missing',None,False)
    else:
        sh,k=v; on=lambda q:k.get(q,'0').strip() not in ('0','')
        kind='nodraw' if on('%compilenodraw') or on('$no_draw') or sh in ('sky','occlusion') else \
             'decal' if on('$decal') or on('$polygonoffset') or 'decal' in sh else 'blend' if on('$translucent') or on('$additive') or sh in ('refract','water','sprite','modulate') else 'test' if on('$alphatest') else 'solid'
        t=k.get('$basetexture','').lower().replace('\\','/').removesuffix('.vtf').strip(); r=(kind,t or None,on('$nocull'))
    MAT[name]=r; return r
def colour(name,uv):
    t=mat(name)[1]; t=tex(t) if t else None
    if t is None: return np.full((len(uv),4),np.nan)
    uv=np.nan_to_num(uv)%1.; c=t[(uv[:,1]*t.shape[0]).astype(int)%t.shape[0],(uv[:,0]*t.shape[1]).astype(int)%t.shape[1]].copy()
    if mat(name)[0] not in ('test','blend','decal'): c[:,3]=1
    return c
# --- models
def mesh(n):
    """triangles, uvs, material number of each, material names: LOD 0, body 0, skin 0"""
    m,v,x=get(n),get(n[:-4]+'.vvd'),get(n[:-4]+'.dx90.vtx')
    if not (m and v and x): raise ValueError('files missing')
    nf,fx,vs,ts=U('4i',v,48); cnt=(ts-vs)//48 if ts>vs else U('i',v,16)[0]
    A=np.frombuffer(v,dtype=np.dtype([('w','V16'),('p','<3f4'),('n','V12'),('t','<2f4')]),offset=vs,count=cnt)
    if nf: A=np.concatenate([A[s:s+k] for _l,s,k in (U('3i',v,fx+i*12) for i in range(nf))])
    cs=lambda o:m[o:m.index(b'\0',o)].decode('latin1').lower().replace('\\','/')
    nt,to,nc,co,nr,_nfam,so=U('7i',m,204); names=[cs(to+i*64+U('i',m,to+i*64)[0]) for i in range(nt)]; dirs=[cs(U('i',m,co+4*i)[0]) for i in range(nc)]
    full=[]
    for a in names: full.append(next((q for q in ((d+a).strip('/').replace('//','/') for d in dirs) if get('materials/'+q+'.vmt') is not None),(dirs[0] if dirs else '')+a))
    T=[];C=[];M=[]; nb,bo=U('2i',m,232); xb=U('i',x,32)[0]
    for b in range(nb):
        mb=bo+b*16; mo=mb+U('i',m,mb+12)[0]; q=xb+b*8; xm=q+U('i',x,q+4)[0]
        if not U('i',m,mb+4)[0]: continue
        nm,mi,_nv,vi=U('4i',m,mo+72); lod=xm+U('i',x,xm+4)[0]; xme=lod+U('i',x,lod+4)[0]
        for k in range(min(nm,U('i',x,lod)[0])):
            me=mo+mi+k*116; mt=U('i',m,me)[0]; mt=U('h',m,so+2*mt)[0] if 0<=mt<nr else mt; vo=vi//48+U('i',m,me+12)[0]; e=xme+k*9; ng,go=U('2i',x,e)
            for g in range(ng):
                s=e+go+g*25; nv,voff,ni,io_=U('4i',x,s)
                ids=np.frombuffer(x,np.uint8,offset=s+voff,count=nv*9).reshape(-1,9)[:,4:6].copy().view('<u2')[:,0].astype(int)+vo
                I=np.frombuffer(x,'<u2',offset=s+io_,count=ni//3*3).reshape(-1,3); T.append(A['p'][ids[I]]); C.append(A['t'][ids[I]]); M.append(np.full(len(I),mt))
    if not T: return np.zeros((0,3,3)),np.zeros((0,3,2)),np.zeros(0,int),full
    return np.concatenate(T).astype(float)[:,::-1],np.concatenate(C).astype(float)[:,::-1],np.concatenate(M),full
def normals(T):
    n=np.cross(T[:,1]-T[:,0],T[:,2]-T[:,0]); l=np.linalg.norm(n,axis=1); return n/np.maximum(l,1e-12)[:,None],l/2
def drawn(T,C,M,names):
    """only what is drawn; two-sided materials once per side"""
    kind=[mat(a) for a in names]; ok=np.array([kind[i][0] not in ('nodraw',) for i in M],bool) if len(M) else np.zeros(0,bool); T,C,M=T[ok],C[ok],M[ok]
    two=np.array([kind[i][2] for i in M],bool) if len(M) else np.zeros(0,bool)
    return np.concatenate((T,T[two][:,::-1])),np.concatenate((C,C[two][:,::-1])),np.concatenate((M,M[two]))
def samples(T,C,A,most=40000):
    """points on the triangles: triangle, place, uv, area each stands for"""
    s2=max(A.sum()/most*2,.05); k=np.clip(np.ceil(A/s2),1,2000).astype(int); i=np.repeat(np.arange(len(T)),k)
    r=np.random.default_rng(1).random((len(i),2)); f=r.sum(1)>1; r[f]=1-r[f]; r=r*.98+.0066
    one=(k==1)[i]; r[one]=1/3; w=np.stack((1-r.sum(1),r[:,0],r[:,1]),1)
    return i,np.einsum('ij,ijk->ik',w,T[i]),np.einsum('ij,ijk->ik',w,C[i]),(A/k)[i]
def uvat(T,C,i,p):
    a=T[i,0]; e1=T[i,1]-a; e2=T[i,2]-a; q=p-a; d11=(e1*e1).sum(1); d12=(e1*e2).sum(1); d22=(e2*e2).sum(1); q1=(q*e1).sum(1); q2=(q*e2).sum(1); D=d11*d22-d12*d12
    u=(d22*q1-d12*q2)/D; v=(d11*q2-d12*q1)/D; return C[i,0]*(1-u-v)[:,None]+C[i,1]*u[:,None]+C[i,2]*v[:,None]
def fights(a,b):   # front, back: both only blended = neither writes depth
    return not (a in ('blend','decal') and b in ('blend','decal'))
def groups(P,N,W,gap,fm,bm,fn,bn,fc,bc):
    """samples that share materials, side and gap -> one finding"""
    dif=np.sqrt(((fc[:,:3]-bc[:,:3])**2).sum(1)/3); dif=np.where(np.isnan(dif),.15,dif); al=np.where(np.isnan(fc[:,3]),1,fc[:,3])
    al=al*np.where(np.isnan(bc[:,3]),1,bc[:,3]); g=defaultdict(list)
    for k in range(len(P)): g[(fm[k],bm[k],int(round(math.log2(max(gap[k],.002))*2)),*np.round(N[k]*2).astype(int))].append(k)
    out=[]
    for ks in g.values():
        k=np.array(ks); w=W[k]*al[k]; s=w.sum()
        if s<.5: continue
        m=lambda q:(q[k]*w[:,None]).sum(0)/s
        n=m(N); n/=max(np.linalg.norm(n),1e-9); c=k[np.argmin(((P[k]-m(P))**2).sum(1))]; kf,kb=mat(fn[fm[k[0]]])[0],mat(bn[bm[k[0]]])[0]
        out.append(dict(front=fn[fm[k[0]]],back=bn[bm[k[0]]],kind=kf+'/'+kb,gap=float((gap[k]*w).sum()/s),area=float(s),diff=float((dif[k]*w).sum()/s),at=P[c].tolist(),n=n.tolist(),size=float(np.linalg.norm(np.ptp(P[k],0)))))
    return out
_a=(np.arange(16)+.5)*2.399963; _z=.3+.65*(np.arange(16)+.5)/16
HEMI=np.stack((np.cos(_a)*np.sqrt(1-_z**2),np.sin(_a)*np.sqrt(1-_z**2),_z),1)
def exposed(b,P,N,skin):
    """of 16 directions off the surface, a quarter must leave the model: else it is a contact face inside a stack"""
    if not len(P): return np.zeros(0,bool)
    a=np.where(np.abs(N[:,2:])<.9,[[0,0,1.]],[[1.,0,0]]); u=np.cross(a,N); u/=np.linalg.norm(u,axis=1)[:,None]; v=np.cross(N,u); free=np.zeros(len(P))
    for x,y,z in HEMI: free+=b.cast(P+N*skin,u*x+v*y+N*z,400.,1e-3)[1]<0
    return free>=4
def selfscan(n):
    try: T,C,M,names=mesh(n)
    except Exception as e: return n,None,repr(e)
    try:
        T,C,M=drawn(T,C,M,names); N,A=normals(T); ok=A>1e-4; T,C,M,N,A=T[ok],C[ok],M[ok],N[ok],A[ok]
        if not len(T): return n,[],None
        b=Bvh(T); i,P,uv,W=samples(T,C,A); D=-N[i]
        t,h=b.cast(P,D,GAP,-5e-4,-2,-FACE,i); k=h>=0
        # the same triangle twice is the same depth, not a fight
        ci=T.mean(1); same=np.zeros(len(k),bool); same[k]=(np.abs(T[i[k]].mean(1)-T[h[k]].mean(1)).max(1)<1e-3)&(np.abs(A[i[k]]-A[h[k]])<1e-3*A[i[k]]+1e-6); k&=~same
        kd=[mat(a)[0] for a in names]; kk=np.nonzero(k)[0]; kk=kk[[fights(kd[M[i[q]]],kd[M[h[q]]]) for q in kk]] if len(kk) else kk
        if not len(kk): return n,[],None
        # something else right on top: not the surface one sees
        t2,h2=b.cast(P[kk],N[i[kk]],6.,2e-3,-2,2,i[kk]); kk=kk[h2<0]; kk=kk[exposed(b,P[kk],N[i[kk]],.01)]
        if not len(kk): return n,[],None
        fm,bm=M[i[kk]],M[h[kk]]; fc=np.zeros((len(kk),4)); bc=np.zeros((len(kk),4)); buv=uvat(T,C,h[kk],P[kk]+D[kk]*t[kk,None])
        for a in set(fm): q=fm==a; fc[q]=colour(names[a],uv[kk][q])
        for a in set(bm): q=bm==a; bc[q]=colour(names[a],buv[q])
        return n,groups(P[kk],N[i[kk]],W[kk],np.maximum(t[kk],0),fm,bm,names,names,fc,bc),None
    except Exception as e: return n,None,repr(e)
# --- maps
def strip(s,mp):
    s=s.lower().replace('\\','/'); q=re.match(r'maps/[^/]+/(.*?)(?:_-?\d+_-?\d+_-?\d+|_wvt_patch|_depth_-?\d+)*$',s); return q.group(1) if q else s
def load(mp,only_props=False):
    b=get('maps/%s.bsp'%mp); H=[U('4i',b,8+16*i) for i in range(64)]; lump=lambda i:dec(b[H[i][0]:H[i][0]+H[i][1]])
    ents=[dict(re.findall(r'"([^"]*)"\s+"([^"]*)"',e)) for e in re.findall(r'\{[^{}]*\}',lump(0).decode('latin1'))]
    num=lambda s:np.array([float(q) for q in s.split()][:3]); props=[]
    o0=H[35][0]; n=U('i',b,o0)[0]; heads=[U('4sHHii',b,o0+4+j*16) for j in range(n)]
    for j,(i,_f,ver,o,l) in enumerate(heads):
        if i!=b'prps' or not l: continue
        x=dec(b[o:max([o+l]+[h[3] for h in heads[j+1:j+2]])]); nd=U('i',x,0)[0]; nm=[x[4+128*a:132+128*a].split(b'\0')[0].decode('latin1').lower().replace('\\','/') for a in range(nd)]
        p=4+128*nd; p+=4+2*U('i',x,p)[0]; c=U('i',x,p)[0]; p+=4; sz=80 if ver==11 else (len(x)-p)//max(c,1)
        for a in range(c):
            f=U('6f',x,p+a*sz); t=U('H',x,p+a*sz+24)[0]
            if t<nd: fade=U('f',x,p+a*sz+40)[0]; props.append((nm[t],np.array(f[:3]),f[3:],'static',fade if 0<fade<1e5 else 1e9))
    eyes=[]; bm={}
    for d in ents:
        c=d.get('classname',''); o=d.get('origin','')
        if len(o.split())<3: o='0 0 0'
        elif c.startswith(('info_node','prop_physics','item_','weapon_','npc_','monster_','info_player','info_landmark','path_corner')): eyes.append(num(o)+(0,0,56))
        m=d.get('model','').lower().replace('\\','/')
        if m.endswith('.mdl') and c.startswith(('prop_','item_','weapon_','func_','momentary','ent_')) and len(d.get('origin','').split())>=3: props.append((m,num(o),num(d.get('angles','0 0 0')),c,(lambda f:f if f>0 else 1e9)(float(d.get('fademaxdist') or 0))))
        if m.startswith('*') and not c.startswith(('trigger_','func_areaportal','func_occluder','func_clip','func_useableladder','env_','func_precip')) and d.get('rendermode','0') not in ('10',): bm[int(m[1:])]=(num(o),c)
    if only_props: return None,props
    F=np.frombuffer(lump(7),dtype=np.dtype([('pl','<u2'),('side','u1'),('on','u1'),('fe','<i4'),('ne','<i2'),('ti','<i2'),('di','<i2'),('r','V42')]))
    E=np.frombuffer(lump(12),'<u2').reshape(-1,2); SE=np.frombuffer(lump(13),'<i4'); V=np.frombuffer(lump(3),'<f4').reshape(-1,3).astype(float)
    PL=np.frombuffer(lump(1),'<f4').reshape(-1,5)[:,:3]; TI=np.frombuffer(lump(6),dtype=np.dtype([('v','<f4',(2,4)),('l','<f4',(2,4)),('f','<i4'),('td','<i4')]))
    TD=np.frombuffer(lump(2),'<i4').reshape(-1,8); so=np.frombuffer(lump(44),'<i4'); sd=lump(43); MO=np.frombuffer(lump(14),dtype=np.dtype([('b','<f4',9),('h','<i4'),('ff','<i4'),('nf','<i4')]))
    nm=[strip(sd[o:sd.index(b'\0',o)].decode('latin1'),mp) for o in so]; T=[];C=[];M=[];B=[]
    for mi,q in enumerate(MO):
        if mi and mi not in bm: continue
        off=bm[mi][0] if mi else 0.
        for f in F[q['ff']:q['ff']+q['nf']]:
            if f['ti']<0 or f['di']>=0: continue
            ti=TI[f['ti']]
            if ti['f']&(2|4|0x80|0x100|0x200|0x40): continue
            e=SE[f['fe']:f['fe']+f['ne']]; p=V[np.where(e>=0,E[np.abs(e),0],E[np.abs(e),1])]; td=TD[ti['td']]
            uv=np.stack([(p@ti['v'][a,:3]+ti['v'][a,3])/max(td[4+a],1) for a in (0,1)],1); n=PL[f['pl']]*(-1 if f['side'] else 1)
            tt=np.stack((np.repeat(p[:1],len(p)-2,0),p[1:-1],p[2:]),1); cc=np.stack((np.repeat(uv[:1],len(p)-2,0),uv[1:-1],uv[2:]),1)
            if np.cross(tt[:,1]-tt[:,0],tt[:,2]-tt[:,0]).sum(0)@n<0: tt,cc=tt[:,::-1],cc[:,::-1]
            T.append(tt+off); C.append(cc); M.append(np.full(len(tt),td[3])); B.append(np.full(len(tt),mi))
    ov=lump(45); over=[]
    for k in range(len(ov)//352):
        ti=U('h',ov,k*352+4)[0]; a=nm[TD[TI[ti]['td']][3]]; q=np.array(U('12f',ov,k*352+280)).reshape(4,3)[:,:2]; x,y=q.T
        over.append((a,np.array(U('3f',ov,k*352+328)),np.array(U('3f',ov,k*352+340)),abs(x@np.roll(y,-1)-y@np.roll(x,-1))/2))
    return over,props,np.array(eyes).reshape(-1,3),np.concatenate(T),np.concatenate(C),np.concatenate(M),np.concatenate(B),nm,bm
def err(p,d): return (1.2e-7*np.linalg.norm(p)*d+6e-8*d*d)/NEAR
def rate(world,eyes,p,n,g,area,diff,fade):
    """worst viewer: pixels x difference, its distance, px that flip; number of viewers it can be seen wrong from"""
    v=eyes-p; d=np.linalg.norm(v,axis=1); c=(v@n)/np.maximum(d,1); k=np.nonzero((c>.15)&(d>40)&(d<min(6000,fade)))[0]
    if not len(k): return None
    d,c,v=d[k],c[k],v[k]; E=err(p,d); f=np.clip(1-g/c/E,0,1)/2; px=area*c*(FOCAL/d)**2*f; k=np.nonzero(px>4)[0]
    if not len(k): return None
    k=k[np.argsort(-px[k])][:300]; o=np.repeat((p+n*1.)[None],len(k),0); t,h=world.cast(o,v[k]/d[k,None],d[k]-2); k=k[h<0]
    if not len(k): return None
    w=k[0]; return float(px[w]*min(diff/.1,1.5)),float(d[w]),float(px[w]),len(k),(eyes[np.argmin(np.linalg.norm(eyes-p-v[w],axis=1))]).round().tolist()
SELF={}
def mapscan(mp):
    try: over,props,eyes,T,C,M,B,nm,bm=load(mp)
    except Exception as e: return mp,[],f'{mp}: {e!r}',0
    N,A=normals(T); world=Bvh(T); wall=Bvh(T[[mat(nm[q])[0] not in ('blend','test','decal') for q in M]]); out=[];   # one looks through glass and grates
    lo,hi=T.min(1),T.max(1); cache={}; bad=set()
    for a,o,n,area in over:
        if a.startswith('tools/') or 'hide_fade' in a or mat(a)[0] in ('decal','nodraw'): continue
        r=rate(wall,eyes,o,n,0.,area,.2,1e9)
        if r: out.append(dict(front=a,back='?',kind=mat(a)[0]+'/?',gap=0.,area=float(area),diff=.2,at=o.tolist(),n=n.round(3).tolist(),size=0.,map=mp,model=a,cls='overlay',where='overlay',pos=o.round(1).tolist(),score=r[0],dist=r[1],px=r[2],viewers=r[3],eye=r[4]))
    for name,o,ang,cls,fade in props:
        R=rot(ang)   # world = local @ R + o
        for g in SELF.get(name) or ():
            p=np.array(g['at'])@R+o; n=np.array(g['n'])@R; r=rate(wall,eyes,p,n,g['gap'],g['area'],g['diff'],fade)
            if r: out.append(dict(g,map=mp,model=name,cls=cls,where='inside',pos=p.round(1).tolist(),n=n.round(3).tolist(),score=r[0],dist=r[1],px=r[2],viewers=r[3],eye=r[4]))
        # against the world
        if name not in cache:
            try: q=mesh(name); t,c,m=drawn(*q); a=normals(t)[1]; k=a>1e-3; cache[name]=(t[k],c[k],m[k],q[3],samples(t[k],c[k],a[k],6000) if k.any() else None)
            except Exception as e: cache[name]=None; bad.add(name)
        if not cache[name] or cache[name][4] is None: continue
        t,c,m,names,(i,P,uv,W)=cache[name]; Pw=P@R+o; l,h=Pw.min(0)-1,Pw.max(0)+1
        if not ((lo<h)&(hi>l)).all(1).any(): continue
        n=normals(t)[0][i]@R; kd=[mat(a)[0] for a in names]
        for s,fl,fh in ((-1,-2,-FACE),(1,FACE,2)):    # the world behind the model's face, or just in front of it
            tt,hh=world.cast(Pw,n*s,GAP,-5e-4 if s<0 else 5e-4,fl,fh); k=np.nonzero(hh>=0)[0]
            if not len(k): continue
            wk=[mat(nm[q])[0] for q in M[hh[k]]]; mk=[kd[q] for q in m[i[k]]]; ok=[('nodraw' not in (a,b)) and (fights(b,a) if s<0 else fights(a,b)) for a,b in zip(wk,mk)]; k=k[ok]
            if not len(k): continue
            # seen at all? nothing of the model or the world right on top
            mb=cache.setdefault(('b',name),None) or Bvh(t); cache[('b',name)]=mb
            _,h1=mb.cast(P[k],normals(t)[0][i[k]],6.,2e-3,-2,2,i[k]); top=GAP+.05 if s>0 else 2e-3; _,h2=world.cast(Pw[k],n[k],6.,top); k=k[(h1<0)&(h2<0)]; k=k[exposed(mb,P[k],normals(t)[0][i[k]],.01)]
            if not len(k): continue
            q=Pw[k]+n[k]*s*tt[k,None]; wu=uvat(T,C,hh[k],q); mm=m[i[k]]; wm=M[hh[k]]; mc=np.zeros((len(k),4)); wc=np.zeros((len(k),4))
            for a in set(mm): z=mm==a; mc[z]=colour(names[a],uv[k][z])
            for a in set(wm): z=wm==a; wc[z]=colour(nm[a],wu[z])
            G_=groups(Pw[k],n[k],W[k],np.maximum(tt[k],0),mm,wm,names,nm,mc,wc) if s<0 else groups(q,n[k],W[k],tt[k],wm,mm,nm,names,wc,mc)
            for g in G_:
                r=rate(wall,eyes,np.array(g['at']),np.array(g['n']),g['gap'],g['area'],g['diff'],fade)
                if r: out.append(dict(g,map=mp,model=name,cls=cls,where='on world' if s<0 else 'under world',pos=np.round(g['at'],1).tolist(),score=r[0],dist=r[1],px=r[2],viewers=r[3],eye=r[4]))
    return mp,out,f'{mp}: unread {sorted(bad)}' if bad else None,len(props)
def init():
    global L
    L=lib()
    import glob
    for d in sorted(glob.glob(G+'*_dir.vpk'))+sorted(glob.glob(G+'../hl2/*_dir.vpk'))+sorted(glob.glob(G+'../platform/*_dir.vpk')):
        if 'sound' not in d and d not in VPK: VPK[d]=index(d)
def models(mp): 
    try: return sorted({p[0] for p in load(mp,True)[1]})
    except Exception: return []
if __name__=='__main__':
    a=sys.argv[1:]; js=None
    while a and a[0].startswith('--'):
        if a[0]=='--json': js=a[1]
        elif a[0]=='--near': NEAR=float(a[1])
        else: sys.exit(__doc__)
        a=a[2:]
    init(); maps=a or sorted(m[5:-4] for m in {k for ix in VPK.values() for k in ix} if m.endswith('.bsp') and m.startswith('maps/')); maps.sort(key=lambda m:-max(ix.get(f'maps/{m}.bsp',(0,0,0))[2] for ix in VPK.values())); t0=time.time(); w=max(1,(os.cpu_count() or 4)*3//4)
    with Pool(w) as pool: ms=sorted({m for r in pool.imap_unordered(models,maps) for m in r})
    with Pool(w) as pool: R=list(pool.imap_unordered(selfscan,ms,chunksize=2))
    SELF.update({n:g for n,g,_ in R}); bad=[(n,e) for n,_,e in R if e]
    print(f'{len(maps)} maps, {len(ms)} models, {sum(bool(g) for g in SELF.values())} with close layers inside, {len(bad)} unreadable, {time.time()-t0:.0f} s',file=sys.stderr)
    for n,e in bad[:8]: print('  unread',n,e,file=sys.stderr)
    out=[]; np_=0
    with Pool(w) as pool:
        for mp,o,e,n in pool.imap_unordered(mapscan,maps):
            out+=o; np_+=n
            if e: print('  '+e[:300],file=sys.stderr)
    if js: json.dump(out,open(js,'w'))
    g=defaultdict(list)
    for r in out: g[(r['model'],r['where'])].append(r)
    rank=sorted(g.items(),key=lambda q:-max(r['score'] for r in q[1]))
    print(f'{np_} props, {len(out)} findings on {len(g)} models, {time.time()-t0:.0f} s')
    for (m,wh),rs in rank[:120]:
        r=max(rs,key=lambda r:r['score']); pl={(q['map'],*q['pos']) for q in rs}
        print(f"{r['score']:8.0f}  {m} [{wh}] gap {r['gap']:.3f} {r['kind']} diff {r['diff']:.2f} area {r['area']:.0f}; {len(pl)} spots, {len({q['map'] for q in rs})} maps; worst {r['map']} {r['pos']} from {r['dist']:.0f} u, {r['px']:.0f} px\n            {r['front']} over {r['back']}")
