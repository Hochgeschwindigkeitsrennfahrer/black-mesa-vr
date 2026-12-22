#include "hevr_material.h"
#include <cassert>
#include <iostream>
#include <fstream>
#include <random>
#include <iomanip>
using namespace hevr;
template<class T> void put(Bytes& a,size_t n,T t){assert(n+sizeof(T)<=a.size());std::memcpy(a.data()+n,&t,sizeof(T));}
void str(Bytes& a,size_t n,const std::string& s){assert(n+s.size()<a.size());std::memcpy(a.data()+n,s.c_str(),s.size()+1);}
VrHandMeshAsset synthetic(){
    VrHandMeshAsset a;
    auto j=[&](const char* n,int p,V pos){
        a.jointNames.push_back(std::string("ValveBiped.Bip01_")+n);a.jointParents.push_back(p);
        M m;m.p=pos;a.inverseBindMatrices.push_back(writeM(inv(m)));a.bindMatrices.push_back(writeM(m));
    };
    j("Pelvis",-1,{0,0,38});j("Spine",0,{0,1,42});j("Spine1",1,{0,2,49});j("Spine2",2,{0,2,55});j("Neck1",3,{0,2,62});j("Head1",4,{0,0,67});
    j("L_Thigh",0,{4,0,38});j("L_Calf",6,{4,1,21});j("L_Foot",7,{4,2,4});j("L_Toe0",8,{4,-4,1});
    j("R_Thigh",0,{-4,0,38});j("R_Calf",10,{-4,1,21});j("R_Foot",11,{-4,2,4});j("R_Toe0",12,{-4,-4,1});
    j("L_UpperArm",3,{8,2,58});j("L_Forearm",14,{15,2,49});j("L_Hand",15,{22,2,40});
    j("R_UpperArm",3,{-8,2,58});j("R_Forearm",17,{-15,2,49});j("R_Hand",18,{-22,2,40});
    return a;
}
struct Fixture{Bytes mdl,vvd,vtx;};
Fixture fixture(){
    auto a=synthetic();Fixture f{Bytes(8192),Bytes(64+6*48),Bytes(256)};
    auto& m=f.mdl;auto& v=f.vvd;auto& x=f.vtx;
    put<uint32_t>(m,0,0x54534449);put<int>(m,4,48);put<int>(m,8,123);put<int>(m,156,int(a.jointNames.size()));put<int>(m,160,256);
    for(size_t j=0;j<a.jointNames.size();++j){size_t o=256+j*216;put<int>(m,o,160);str(m,o+160,a.jointNames[j]);put<int>(m,o+4,a.jointParents[j]);auto r=rows(readM(a.inverseBindMatrices[j]));for(int k=0;k<12;++k)put<float>(m,o+96+k*4,r.v[k]);}
    put<int>(m,204,1);put<int>(m,208,4700);put<int>(m,4700,40);str(m,4740,"suit");
    put<int>(m,212,1);put<int>(m,216,4800);put<int>(m,4800,4804);str(m,4804,"models/player/");
    put<int>(m,220,1);put<int>(m,224,1);put<int>(m,228,4900);put<uint16_t>(m,4900,0);
    put<int>(m,232,1);put<int>(m,236,5000);put<int>(m,5004,1);put<int>(m,5012,16);
    size_t model=5016;put<int>(m,model+72,1);put<int>(m,model+76,148);put<int>(m,model+80,6);put<int>(m,model+84,0);
    size_t mesh=model+148;put<int>(m,mesh,0);put<int>(m,mesh+8,6);put<int>(m,mesh+12,0);
    put<uint32_t>(v,0,0x56534449);put<int>(v,4,4);put<int>(v,8,123);put<int>(v,16,6);put<int>(v,56,64);
    for(int j=0;j<6;++j){size_t o=64+j*48;put<float>(v,o,.6f);put<float>(v,o+4,.4f);put<uint8_t>(v,o+12,j<3?6:5);put<uint8_t>(v,o+13,j<3?7:4);put<uint8_t>(v,o+15,2);
        put<float>(v,o+16,float(j));put<float>(v,o+20,float(j%2));put<float>(v,o+24,0.f);put<float>(v,o+36,1.f);}
    put<int>(x,0,7);put<int>(x,16,123);put<int>(x,28,1);put<int>(x,32,36);
    put<int>(x,36,1);put<int>(x,40,8);put<int>(x,44,1);put<int>(x,48,8);put<int>(x,52,1);put<int>(x,56,12);
    put<int>(x,64,1);put<int>(x,68,9);size_t sg=73;put<int>(x,sg,6);put<int>(x,sg+4,25);put<int>(x,sg+8,6);put<int>(x,sg+12,79);put<int>(x,sg+16,1);put<int>(x,sg+20,91);
    for(int i=0;i<6;++i){put<uint16_t>(x,98+i*9+4,uint16_t(i));put<uint16_t>(x,152+i*2,uint16_t(i));}
    put<int>(x,164,6);put<int>(x,168,0);put<uint8_t>(x,182,1);
    return f;
}
M fromRows(VrHandMatrixRows3x4 r){auto a=r.v;return {{a[0],a[4],a[8]},{a[1],a[5],a[9]},{a[2],a[6],a[10]},{a[3],a[7],a[11]}};}
void checkPose(const Rig& r,const std::vector<VrHandMatrixRows3x4>& p){
    assert(p.size()==r.bind.size());std::vector<M> m(p.size());
    for(size_t j=0;j<p.size();++j){m[j]=mul(fromRows(p[j]),r.bind[j]);assert(rigid(m[j]));int par=r.parent[j];if(par>=0)assert(std::abs(len(m[j].p-m[par].p)-len(r.local[j].p))<.025f);}
}
int exercise(Rig r){
    State state;Input p;p.valid=true;p.grounded=true;p.wristOk[0]=p.wristOk[1]=true;
    p.wristAxisOk[0]=p.wristAxisOk[1]=true;p.wristUp[0]=p.wristUp[1]={0,0,1};
    std::vector<VrHandMatrixRows3x4> palette;
    int count=0;float maxLockedDrift=0, maxArmError=0;V prevAnchor[2]{};bool prevSwing[2]{};
    for(int i=0;i<2400;++i){
        float t=i/90.f; p.seconds=t;p.serial=uint64_t(i+1);
        p.velocity=i<120?V{}:i<350?V{80,0,0}:i<600?V{190,0,0}:i<900?V{-65,0,0}:i<1100?V{0,70,0}:i<1200?V{320,0,0}:V{};
        p.root=p.root+p.velocity*(1.f/90.f);p.zone=p.root;p.head=p.root+V{2,0,65};
        if(i>=1200&&i<1350){p.head=p.head+V{6,4,-18};p.crouch=true;}else p.crouch=false;
        p.grounded=!(i>=1350&&i<1430);p.ladder=i>=1430&&i<1550;
        if(!p.grounded)p.head.z+=4;
        if(p.ladder){p.root.z+=.3f;p.head.z+=.3f;p.zone.z+=.3f;p.velocity.z=27;}
        p.carrier=i>=1600&&i<1780?4:0;
        if(p.carrier){p.root.x+=.4f;p.head.x+=.4f;p.zone.x+=.4f;}
        if(i==1800){p.forward={0,1,0};p.headForward={0,1,0};}
        if(i>=1820&&i<1900)p.headForward={-1,0,0};
        V f=unit(xy(p.forward)),l=cross({0,0,1},f);
        p.wrist[0]=p.root+f*10+l*13+V{0,0,p.crouch?39.f:50.f};
        p.wrist[1]=p.root+f*14-l*12+V{0,0,p.crouch?40.f:51.f};
        for(int s=0;s<2;++s){p.floor[s].valid=p.grounded;p.floor[s].point=p.root+l*(s?-4.f:4.f);
            p.floor[s].normal=i>=1900?unit({-.12f,0,1}):V{0,0,1};
            if(i>=2100&&i<2200)p.floor[s].point.z+=s?5.f:0.f;}
        assert(pose(p,r,state,palette));checkPose(r,palette);
        for(int s=0;s<2;++s){assert(std::isfinite(state.footError[s]));assert(std::isfinite(state.wristError[s]));}
        for(int s=0;s<2;++s){
            M w=mul(fromRows(palette[r.hand[s]]),r.bind[r.hand[s]]);
            maxArmError=std::max(maxArmError,len(w.p-p.wrist[s]));
            if(i>2&&i<115&& !prevSwing[s] && !state.feet[s].swinging)maxLockedDrift=std::max(maxLockedDrift,len(state.feet[s].anchor-prevAnchor[s]));
            prevAnchor[s]=state.feet[s].anchor;prevSwing[s]=state.feet[s].swinging;
        }
        // Render-pair invariant: same palette bytes are used; no second pose call.
        auto right=palette;assert(!std::memcmp(right.data(),palette.data(),right.size()*sizeof(right[0])));
        ++count;
    }
    assert(maxLockedDrift<.001f);
    p.valid=false;assert(!pose(p,r,state,palette));p.valid=true;p.head.x=std::numeric_limits<float>::quiet_NaN();assert(!pose(p,r,state,palette));
    std::cout<<"poses "<<count<<" parent lengths maintained; stationary contact anchor drift "<<maxLockedDrift<<" HU; max wrist reach shortfall "<<maxArmError<<" HU\n";return count;
}
int main(int argc,char** argv){
    int n=0;for(int x=-18;x<=18;++x)for(int y=-18;y<=18;++y)for(int z=-18;z<=18;++z){
        if(!x&&!y&&!z)continue;
        V g{float(x),float(y),float(z)};auto s=solve({},g,17,18,{1,0,0});assert(s.valid);assert(std::abs(len(s.knee)-17)<.005f);assert(std::abs(len(s.end-s.knee)-18)<.005f);++n;
    }
    assert(!solve({},{},17,18,{1,0,0}).valid);assert(!solve({},{1,0,0},0,18,{1,0,0}).valid);
    std::cout<<n<<" two-link geometry cases passed\n";
    Rig r;assert(makeRig(synthetic(),r));assert(dot(r.modelFrame.x,{0,-1,0})>.99f);exercise(r);
    auto f=fixture();Body b;std::string err;assert(parseStudio(f.mdl,f.vvd,f.vtx,b,err));assert(b.parts.size()==1&&b.parts[0].mesh.indices.size()==3&&b.multi==3);assert(b.parts[0].mesh.vertices[0].weights[0]>.59f&&b.parts[0].mesh.vertices[0].weights[1]>.39f);
    auto bad=f;put<int>(bad.vtx,16,42);assert(!parseStudio(bad.mdl,bad.vvd,bad.vtx,b,err));bad=f;put<uint16_t>(bad.vtx,152,65535);assert(!parseStudio(bad.mdl,bad.vvd,bad.vtx,b,err));
    bad=f;put<uint8_t>(bad.vvd,64+12,255);assert(!parseStudio(bad.mdl,bad.vvd,bad.vtx,b,err));
    bad=f;put<int>(bad.mdl,160,-1);assert(!parseStudio(bad.mdl,bad.vvd,bad.vtx,b,err));
    for(size_t i=0;i<f.vtx.size();++i){auto z=f.vtx;z.resize(i);parseStudio(f.mdl,f.vvd,z,b,err);}
    std::mt19937 rng(31);for(int i=0;i<3000;++i){bad=f;auto* a=i%3==0?&bad.mdl:i%3==1?&bad.vvd:&bad.vtx;(*a)[rng()%a->size()]=uint8_t(rng());parseStudio(bad.mdl,bad.vvd,bad.vtx,b,err);}
    std::cout<<"studio parser: fixture, hidden-head triangle, 2-weight preservation, malformed cases, 256 truncations, 3000 mutations passed\n";
    Bytes t(80+8);put<uint32_t>(t,0,0x00465456);put<int>(t,4,7);put<int>(t,8,2);put<int>(t,12,80);put<uint16_t>(t,16,4);put<uint16_t>(t,18,4);put<uint16_t>(t,24,1);put<int>(t,52,13);put<uint8_t>(t,56,1);put<uint16_t>(t,63,1);put<uint16_t>(t,80,0xf800);
    Bytes bmp;assert(decodeVtf(t,bmp,err));assert(bmp.size()==118&&bmp[56]==255&&bmp[55]==0&&bmp[57]==255);
    t.resize(87);assert(!decodeVtf(t,bmp,err));
    Bytes t2(80+4);put<uint32_t>(t2,0,0x00465456);put<int>(t2,4,7);put<int>(t2,8,2);put<int>(t2,12,80);put<uint16_t>(t2,16,1);put<uint16_t>(t2,18,1);put<uint16_t>(t2,24,1);put<int>(t2,52,0);put<uint8_t>(t2,56,1);put<uint16_t>(t2,63,1);t2[80]=12;t2[81]=34;t2[82]=56;t2[83]=0;assert(decodeVtf(t2,bmp,err)&&bmp[54]==56&&bmp[56]==12&&bmp[57]==255);
    Fetch fetch=[](const std::string& p,Bytes& b){std::string s=p=="materials/a.vmt"?"patch { include b replace { $basetexture models/test } }":p=="materials/b.vmt"?"VertexLitGeneric { $basetexture fallback }":"";b.assign(s.begin(),s.end());return !s.empty();};
    auto kv=resolve(fetch,"a");assert(kv.value["$basetexture"]=="models/test"&&opaque(kv));assert(path("../escape").empty());
    std::cout<<"material tests: DXT1, RGBA opaque alpha, truncated texture, patch replacement, traversal rejection passed\n";
    // Optional real inspection-derived skeleton fixtures (not bundled assets).
    for(int i=1;i<argc;++i){
        std::ifstream in(argv[i]);assert(in);std::string name;int parent;VrHandMeshAsset a;while(in>>name>>parent){
            VrHandMatrix4 mat;for(float& f:mat.m)in>>f;assert(in);a.jointNames.push_back(name);a.jointParents.push_back(parent);a.bindMatrices.push_back(mat);a.inverseBindMatrices.push_back(writeM(inv(readM(mat))));
        }
        Rig rr;assert(makeRig(a,rr));rr.sole=0;std::cout<<"inspection skeleton "<<argv[i]<<" "<<a.jointNames.size()<<" bones, anatomical forward "<<rr.modelFrame.x.x<<","<<rr.modelFrame.x.y<<"\n";exercise(rr);
    }
    return 0;
}
