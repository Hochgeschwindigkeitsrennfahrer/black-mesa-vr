#!/usr/bin/env python3
"""blocked_pickups.py [map ...]: weapon, ammo, health and battery pickups that can be seen but not reached: from many
directions nothing DRAWN is in the way, yet a prop's collision shape is. Also the pickups that lie inside such a shape, and
whether the drawn model hides them (then the sight check in vr_pickup.cpp, PropsAround, would light them through a closed
box). Reads the installed game; all maps when none is named (~30 s)."""
import lzma,math,os,re,struct,sys,time,warnings
from collections import Counter,defaultdict
from multiprocessing import Pool
import numpy as np
warnings.filterwarnings("ignore",category=RuntimeWarning)
G=os.path.expanduser("~/.local/share/Steam/steamapps/common/Black Mesa/bms/")
ITEMS=("item_ammo","item_weapon","weapon_","item_healthkit","item_battery","item_grenade")
DIST=40.; NDIR=96
VPK={}
def index(d):
    b=open(d,'rb').read(); ver,tree=struct.unpack_from('<II',b,4); h=12 if ver==1 else 28; p=h; out={}
    def rs():
        nonlocal p
        e=b.index(b'\0',p); s=b[p:e].decode('latin1'); p=e+1; return s
    while (x:=rs()):
        while (q:=rs()):
            while (n:=rs()):
                _,pre,arc,off,ln,_t=struct.unpack_from('<IHHIIH',b,p); p+=18
                out[f"{q}/{n}.{x}".lower()]=(arc,h+tree+off if arc==0x7fff else off,ln,b[p:p+pre]); p+=pre
    return out
def get(path):
    for d,ix in VPK.items():
        e=ix.get(path)
        if e:
            arc,off,ln,pre=e
            with open(d if arc==0x7fff else d.replace('_dir.vpk','_%03d.vpk'%arc),'rb') as f: f.seek(off); return pre+f.read(ln)
def dec(x):
    if x[:4]!=b'LZMA': return x
    real,lz=struct.unpack_from('<II',x,4)
    return lzma.LZMADecompressor(lzma.FORMAT_RAW,filters=[lzma._decode_filter_properties(lzma.FILTER_LZMA1,x[12:17])]).decompress(x[17:17+lz],real)
U=lambda f,b,o:struct.unpack_from('<'+f,b,o)
def hulls(ph):
    out=[]; _,_,ns,_=U('4i',ph,0); p=U('i',ph,0)[0]
    for _s in range(ns):
        sz=U('i',ph,p)[0]; surf=p+32; st=[surf+U('i',ph,surf+32)[0]]
        while st:
            a=st.pop(); r,lo=U('2i',ph,a)
            if r: st+=[a+r,a+28]; continue
            l=a+lo; pt=U('i',ph,l)[0]; nt=U('h',ph,l+12)[0]
            ix=np.array([[U('I',ph,l+20+t*16+e*4)[0]&0xffff for e in range(3)] for t in range(nt)])
            P={int(v):np.array(U('3f',ph,l+pt+int(v)*16)) for v in np.unique(ix)}
            P={k:np.array((v[0],v[2],-v[1]))*39.3701 for k,v in P.items()}; c=np.mean(list(P.values()),0); pl=[]
            for A,B,C in ([P[int(v)] for v in t] for t in ix):
                n=np.cross(B-A,C-A); L=np.linalg.norm(n)
                if L<1e-6: continue
                n/=L; d=n@A
                if n@c>d: n,d=-n,-d
                pl.append((*n,d))
            if pl: out.append(np.array(pl))
        p+=4+sz
    return out
def tris(m,v,x):
    nf,fx,vs=U('3i',v,48); raw=np.frombuffer(v,np.uint8,offset=vs); 
    total=U('i',v,16)[0]
    allv=np.frombuffer(v,dtype=np.dtype([('w','V16'),('p','<3f4'),('r','V20')]),offset=vs,count=(U('i',v,60)[0]-vs)//48 if U('i',v,60)[0]>vs else total)['p']
    if nf: allv=np.concatenate([allv[s:s+n] for _l,s,n in (U('3i',v,fx+i*12) for i in range(nf))])
    out=[]; nb,bo=U('2i',m,232); xb=U('i',x,32)[0]
    for b in range(nb):
        mb=bo+b*16; mo=mb+U('i',m,mb+12)[0]; q=xb+b*8; xm=q+U('i',x,q+4)[0]
        # model 0 of each part, LOD 0
        if not U('i',m,mb+4)[0]: continue
        nm,mi,_nv,vi=U('4i',m,mo+72); lod=xm+U('i',x,xm+4)[0]; xme=lod+U('i',x,lod+4)[0]
        for k in range(min(nm,U('i',x,lod)[0])):
            me=mo+mi+k*116; vo=vi//48+U('i',m,me+12)[0]; e=xme+k*9; ng,go=U('2i',x,e)
            for g in range(ng):
                s=e+go+g*25; nv,voff,ni,io,_ns,_so=U('6i',x,s)
                ids=np.array([U('H',x,s+voff+j*9+4)[0] for j in range(nv)],int)+vo
                I=np.frombuffer(x,'<u2',offset=s+io,count=ni//3*3).reshape(-1,3); out.append(allv[ids[I]])
    return np.concatenate(out).astype(float) if out else np.zeros((0,3,3))
MC={}
def model(n):
    if n in MC: return MC[n]
    h=[];t=np.zeros((0,3,3)); err=None
    try:
        ph=get(n[:-4]+'.phy')
        if ph: h=hulls(ph)
        if h: t=tris(get(n),get(n[:-4]+'.vvd'),get(n[:-4]+'.dx90.vtx'))
    except Exception as e: err=repr(e)
    MC[n]=(h,t,err); return MC[n]
def rot(a):
    p,y,r=map(math.radians,a); sp,cp,sy,cy,sr,cr=math.sin(p),math.cos(p),math.sin(y),math.cos(y),math.sin(r),math.cos(r)
    return np.array([(cp*cy,cp*sy,-sp),(sr*sp*cy-cr*sy,sr*sp*sy+cr*cy,sr*cp),(cr*sp*cy+sr*sy,cr*sp*sy-sr*cy,cr*cp)])
def hithull(pl,O,D):
    """per ray O+tD, t 0..1: the t it goes in at, inf = not"""
    dn=D@pl[:,:3].T; on=pl[:,3]-O@pl[:,:3].T
    with np.errstate(divide='ignore',invalid='ignore'): t=on/dn
    lo=np.where(dn<-1e-9,t,-np.inf).max(1); hi=np.where(dn>1e-9,t,np.inf).min(1)
    out=((np.abs(dn)<=1e-9)&(on<0)).any(1); ok=(lo<hi)&~out&(hi>0)&(lo<1); return np.where(ok,np.maximum(lo,0),np.inf)
def hittri(T,O,D):
    if not len(T): return np.zeros(len(D),bool)
    a=T[:,0]; e1=T[:,1]-a; e2=T[:,2]-a; res=np.zeros(len(D),bool)
    for i,(o,d) in enumerate(zip(O,D)):
        h=np.cross(d,e2); det=(e1*h).sum(1)
        with np.errstate(divide='ignore',invalid='ignore'):
            f=1/det; s=o-a; u=f*(s*h).sum(1); q=np.cross(s,e1); v=f*(q@d); t=f*(e2*q).sum(1)
        res[i]=((np.abs(det)>1e-9)&(u>=0)&(v>=0)&(u+v<=1)&(t>0)&(t<1)).any()
    return res
k=np.arange(NDIR)+.5; ph=np.arccos(1-2*k/NDIR); th=math.pi*(1+5**.5)*k
DIRS=np.stack((np.cos(th)*np.sin(ph),np.sin(th)*np.sin(ph),np.cos(ph)),1); DIRS=DIRS[DIRS[:,2]>-.5]
def scan(mp):
    b=get('maps/%s.bsp'%mp); L=[U('4i',b,8+16*i) for i in range(64)]; lump=lambda i:dec(b[L[i][0]:L[i][0]+L[i][1]])
    ents=[dict(re.findall(r'"([^"]*)"\s+"([^"]*)"',e)) for e in re.findall(r'\{[^{}]*\}',lump(0).decode('latin1'))]
    num=lambda s:[float(q) for q in s.split()]
    items=[(d['classname'],np.array(num(d['origin']))) for d in ents if d.get('classname','').startswith(ITEMS) and len(d.get('origin','').split())==3]
    props=[]; o0=L[35][0]; n=U('i',b,o0)[0]; heads=[U('4sHHii',b,o0+4+j*16) for j in range(n)]
    for j,(i,_f,ver,o,l) in enumerate(heads):
        if i!=b'prps' or not l: continue
        x=dec(b[o:max([o+l]+[h[3] for h in heads[j+1:j+2]])]); nd=U('i',x,0)[0]; nm=[x[4+128*a:132+128*a].split(b'\0')[0].decode().lower() for a in range(nd)]
        p=4+128*nd; p+=4+2*U('i',x,p)[0]; np_=U('i',x,p)[0]; p+=4; sz=80 if ver==11 else (len(x)-p)//max(np_,1)
        for a in range(np_):
            f=U('6f',x,p+a*sz); t=U('H',x,p+a*sz+24)[0]
            if x[p+a*sz+30]==6 and t<nd: props.append((nm[t],np.array(f[:3]),f[3:],'static'))
    for d in ents:
        if d.get('classname','').startswith('prop_dynamic') and d.get('solid','6')!='0' and d.get('model','').endswith('.mdl') and len(d.get('origin','').split())==3:
            props.append((d['model'].lower(),np.array(num(d['origin'])),num(d.get('angles','0 0 0')),'dynamic'))
    PL=np.frombuffer(lump(1),'<f4').reshape(-1,5)[:,:4].astype(float); BR=np.frombuffer(lump(18),'<i4').reshape(-1,3); BS=np.frombuffer(lump(19),'<u2').reshape(-1,4)
    solid=[(f,c) for f,c,ct in BR if ct&0xb]; W=[PL[BS[f:f+c,0]] for f,c in solid]
    lo=np.full((len(W),3),-1e9); hi=np.full((len(W),3),1e9)
    for a,w in enumerate(W):
        for pl in w:
            for q in range(3):
                if pl[q]>.999: hi[a,q]=min(hi[a,q],pl[3])
                elif pl[q]<-.999: lo[a,q]=max(lo[a,q],-pl[3])
    org=np.array([p[1] for p in props]) if props else np.zeros((0,3)); out=[]; errs=set(); ins=[]
    for cls,o in items:
        c=o+(0,0,3); O=c+DIRS*DIST; D=c-O; wall=np.zeros(len(D),bool)
        for a in np.nonzero(((lo<c+DIST)&(hi>c-DIST)).all(1))[0]: wall|=hithull(W[a],O,D)<.97
        seen=np.zeros(len(D),bool); blk=np.full(len(D),False); by=Counter()
        for a in np.nonzero(((org-c)**2).sum(1)<220**2)[0] if len(org) else []:
            name,po,ang,kind=props[a]; h,t,err=model(name)
            if err: errs.add((name,err))
            if not h: continue
            R=rot(ang); lO=(O-po)@R.T; lD=D@R.T
            q=R@(c-po)
            if any((g[:,:3]@q<g[:,3]-.5).all() for g in h): ins.append((name,mp,cls,[round(float(z)) for z in o],int((~hittri(t,lO,lD*.95)).sum())))
            if all((np.minimum(hithull(q,lO,lD),9)>1).all() for q in h) and not len(t): continue
            H=np.min([hithull(q,lO,lD) for q in h],0)<1-2/DIST
            if not H.any(): continue
            seen|=hittri(t,lO,lD*(1-2/DIST)); blk|=H; by[(name,kind)]+=int(H.sum())
        free=~wall&~seen; nf=int(free.sum()); bad=int((free&blk).sum())
        if bad: out.append((mp,cls,[round(float(q)) for q in o],bad,nf,[f"{k[0]} ({k[1]})" for k,_ in by.most_common(2)]))
    return mp,len(items),out,errs,ins
def init():
    for d in ('maps','models','misc'): VPK[G+f'bms_{d}_dir.vpk']=index(G+f'bms_{d}_dir.vpk')
if __name__=='__main__':
    init(); maps=sys.argv[1:] or sorted(m[5:-4] for m in VPK[G+'bms_maps_dir.vpk'] if m.endswith('.bsp') and m.startswith('maps/'))
    t0=time.time(); tot=0; R=[]; E=set(); N=[]
    with Pool(max(1,(os.cpu_count() or 4)//2),init) as pool:
        for mp,n,o,e,i in pool.imap_unordered(scan,maps): tot+=n; R+=o; E|=e; N+=i
    R.sort(key=lambda r:(-r[3]/max(r[4],1),r[0]))
    print(f"{len(maps)} maps, {tot} pickups, {len(R)} with some view blocked by an unseen shape, {time.time()-t0:.0f} s; unreadable models {len(E)}")
    for e in sorted(E)[:6]: print("  unread",e)
    g=defaultdict(list)
    for r in R:
        if r[3]>=.25*max(r[4],1) and r[4]>=4: g[r[5][0]].append(r)
    for m,rs in sorted(g.items(),key=lambda x:-len(x[1])):
        print(f"{len(rs):4d}  {m}  e.g. "+"; ".join(f"{r[0]} {r[1]} {r[2]} {r[3]}/{r[4]}" for r in rs[:3]))
    hid=[r for r in N if r[4]<=2]
    print(f"{len(N)} pickups lie inside a prop's shape, {len(hid)} of them hidden by its drawn model:",hid[:10])
    for m,n in Counter(r[0] for r in N).most_common(): print(f"{n:4d}  inside {m}")
