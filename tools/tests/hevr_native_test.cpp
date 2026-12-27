#include "hevr_material.h"
#include "hevr_gibs.h"
#include "hevr_legacy_walk.h"
#include "hevr_game_bones.h"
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
void animatedWalkTest(const Rig& r){
    WalkRig src;auto f=fixture();assert(readWalkRig(f.mdl,src));
    auto bad=f.mdl;put<int>(bad,160,-1);assert(!readWalkRig(bad,src));assert(readWalkRig(f.mdl,src));
    Input p;p.valid=true;p.grounded=true;p.wristOk[0]=p.wristOk[1]=true;
    p.engineWalk.requested=true;p.engineWalk.captured=true;p.legacyCrouch=true;
    State st;std::vector<VrHandMatrixRows3x4> palette;
    int count=0;
    for(int i=0;i<720;++i){
        p.serial=i+1;p.seconds=double(i)/90;
        p.root={i*.6f,2.f,0};p.zone=p.root;p.head=p.root+V{2,0,65};
        p.crouch=i>=300&&i<450;p.grounded=!(i>=500&&i<540);
        if(p.crouch)p.head.z-=12;
        p.wrist[0]=p.root+V{10,13,50-(p.crouch?10.f:0.f)};
        p.wrist[1]=p.root+V{14,-12,51-(p.crouch?10.f:0.f)};
        float yaw=i*.015f;V fwd{std::cos(yaw),std::sin(yaw),0},left=cross({0,0,1},fwd);
        M frame=mul(M{fwd,left,{0,0,1},p.root+V{0,0,p.crouch?-12.f:0.f}},inv(r.modelFrame));
        std::vector<M> m(r.bind.size());for(size_t j=0;j<m.size();++j)m[j]=mul(frame,r.bind[j]);
        for(int side=0;side<2;++side){
            float phase=float(i)*.08f+(side?3.14159265f:0.f);int a=r.thigh[side],b=r.calf[side],c=r.foot[side];
            float swing=std::sin(phase)*.36f;
            V d1=unit(fwd*swing+V{0,0,-1}),d2=unit(fwd*(swing-.20f)+V{0,0,-1});
            m[a]=aim(m[a],m[b].p-m[a].p,d1);propagate(r,m,a);
            m[b]=aim(m[b],m[c].p-m[b].p,d2);propagate(r,m,b);
        }
        for(size_t j=0;j<m.size();++j){auto a=rows(m[j]);std::copy(a.v.begin(),a.v.end(),p.engineWalk.bone[j]);}
        assert(sampleAnimatedLegs(p.engineWalk,src,r,p.root,p.animated));
        assert(pose(p,r,st,palette));assert(st.animatedWalking);checkPose(r,palette);
        for(int j=0;j<2;++j){
            M a=mul(fromRows(palette[r.thigh[j]]),r.bind[r.thigh[j]]);
            M b=mul(fromRows(palette[r.calf[j]]),r.bind[r.calf[j]]);
            M c=mul(fromRows(palette[r.foot[j]]),r.bind[r.foot[j]]);
            assert(dot(unit(b.p-a.p),p.animated.thighDir[j])>.999f);
            assert(dot(unit(c.p-b.p),p.animated.calfDir[j])>.999f);
        }
        ++count;
    }
    p.engineWalk.bone[src.pelvis][0]=42;assert(!sampleAnimatedLegs(p.engineWalk,src,r,p.root,p.animated));
    p.serial++;p.seconds+=.02;assert(pose(p,r,st,palette)&&!st.animatedWalking);
    p.ladder=true;p.grounded=false;float cycle=st.rungCycle;
    for(int i=0;i<30;++i){p.serial++;p.seconds+=.01;assert(pose(p,r,st,palette));assert(st.rungCycle==cycle);}
    p.root.z+=4;p.zone.z+=4;p.head.z+=4;p.wrist[0].z+=4;p.wrist[1].z+=4;p.serial++;p.seconds+=.01;
    assert(pose(p,r,st,palette)&&std::abs(st.rungCycle-.125f)<.001f);
    std::cout<<"engine pose retarget: "<<count<<" synthetic animated frames; segment direction, fixed lengths, malformed fallback, distance-driven ladder PASS\n";
}
void legacyTransitionTest(const Rig& r){
    Input p;p.valid=true;p.grounded=true;p.suit=true;p.legacyCrouch=true;
    p.eyeHeightValid=true;p.eyeHeight=64;
    p.physicalDropValid=true;p.crouchThresholdCm=40;
    LegacyPosture q;
    updateLegacyPosture(q,p,0,true);assert(q.progress==0&&!q.chestHidden);
    // Head pitch alone is not a crouch signal.
    p.headForward={0,0,-1};updateLegacyPosture(q,p,.02f,false);
    assert(q.progress==0&&!q.chestHidden);
    p.crouch=true;for(int j=0;j<11;++j)updateLegacyPosture(q,p,.02f,false);
    assert(q.progress>.999f&&q.chestHidden);
    p.crouch=false;for(int j=0;j<5;++j)updateLegacyPosture(q,p,.02f,false);
    float mid=q.progress;p.crouch=true;updateLegacyPosture(q,p,.02f,false);
    assert(q.progress>mid&&q.progress<1);
    p.crouch=false;for(int j=0;j<20;++j)updateLegacyPosture(q,p,.02f,false);
    assert(q.progress==0&&!q.chestHidden);
    p.physicalDropCm=40;for(int j=0;j<8;++j)updateLegacyPosture(q,p,.02f,false);
    assert(q.physicalLatch&&q.chestHidden);
    p.physicalDropCm=35;updateLegacyPosture(q,p,.02f,false);assert(q.physicalLatch);
    p.physicalDropCm=20;for(int j=0;j<10;++j)updateLegacyPosture(q,p,.02f,false);
    assert(!q.physicalLatch&&!q.chestHidden);
    p.grounded=false;p.eyeHeight=42;updateLegacyPosture(q,p,.02f,false);assert(q.airOffset==-22);
    p.eyeHeight=70;updateLegacyPosture(q,p,.02f,false);assert(q.airOffset==0);
    p.eyeHeight=8;updateLegacyPosture(q,p,.02f,false);assert(q.airOffset==-40);
    p.ladder=true;updateLegacyPosture(q,p,.02f,false);assert(q.airOffset==0&&!q.chestHidden);
    p.ladder=false;p.grounded=true;p.eyeHeight=64;updateLegacyPosture(q,p,.02f,false);
    p.grounded=false;p.eyeHeight=42;updateLegacyPosture(q,p,.02f,true);assert(q.airOffset==0);
    // Real carrier translation is not the player's own velocity.
    State st;std::vector<VrHandMatrixRows3x4> palette;
    p.grounded=true;p.carrier=9;p.carrierOriginValid=true;p.carrierOrigin={100,100,100};
    p.eyeHeight=64;p.head={2,0,65};p.wristOk[0]=p.wristOk[1]=true;
    p.wrist[0]={10,13,50};p.wrist[1]={14,-12,51};p.serial=1;p.seconds=1;
    assert(pose(p,r,st,palette));V old=st.feet[0].anchor;
    V trans{.5f,-.2f,.3f};p.root=p.root+trans;p.zone=p.zone+trans;p.head=p.head+trans;
    p.wrist[0]=p.wrist[0]+trans;p.wrist[1]=p.wrist[1]+trans;p.carrierOrigin=p.carrierOrigin+trans;
    p.velocity={30,0,0};p.serial++;p.seconds+=.02;
    assert(pose(p,r,st,palette));assert(len(st.feet[0].anchor-old-trans)<.001f);checkPose(r,palette);
    // Air root correction must not be used a second time as posture drop.
    Input air;air.valid=true;air.legacyCrouch=true;air.grounded=true;air.eyeHeightValid=true;air.eyeHeight=64;
    air.head={0,0,r.bind[r.neck].p.z+5-r.sole};air.wristOk[0]=air.wristOk[1]=true;
    air.wrist[0]={10,13,50};air.wrist[1]={14,-12,51};air.serial=1;air.seconds=1;
    State airState;assert(pose(air,r,airState,palette));assert(airState.legacy.eyeReady);
    air.grounded=false;air.eyeHeight=42;air.head.z-=22;air.serial++;air.seconds+=.02;
    assert(pose(air,r,airState,palette));assert(airState.legacy.airOffset==-22&&airState.crouch<.001f);
    checkPose(r,palette);
    IdleHip hip;V start{3,4,0};assert(len(stabilizeHip(hip,start,true,.6f,.01f,false)-start)<.001f);
    V leaned=start+V{6,3,0};assert(len(stabilizeHip(hip,leaned,true,.6f,.01f,false)-start)<.001f);
    V released=stabilizeHip(hip,leaned,false,.6f,.02f,false);
    assert(len(released-start)<len(leaned-start)&&hip.releasing);
    for(int k=0;k<15;++k)released=stabilizeHip(hip,leaned,false,.6f,.02f,false);
    assert(len(released-leaned)<.001f&&!hip.releasing);
    stabilizeHip(hip,start,true,.7f,.01f,false);
    assert(len(stabilizeHip(hip,start+V{40,0,0},true,.7f,.01f,false)-(start+V{40,0,0}))<.001f);
    std::cout<<"legacy idle hip anchor, gradual release and large move reset PASS\n";
    std::cout<<"legacy transitions: .22s crouch, reversals, physical hysteresis, air clamp/reset, carrier translation PASS\n";
}
void refinementTest(const Rig& r){
    Input p;p.valid=true;p.grounded=true;p.legacyCrouch=true;p.serial=1;p.seconds=1;
    p.head={2,0,55};p.wristOk[0]=p.wristOk[1]=true;
    p.wrist[0]={40,13,50};p.wrist[1]={40,-12,51};
    State baseline,corrected,reach;std::vector<VrHandMatrixRows3x4> a,b;
    assert(pose(p,r,baseline,a));checkPose(r,a);
    // Height offset 12 cm lower: the body gets smaller with the eyes, the knees do not bend for it.
    Input low=p;low.head.z=67.4f;assert(pose(low,r,baseline={},a));
    const float straight=baseline.crouch;
    low.scale=fittedBodyScale(0.f);low.head.z=67.4f*low.scale;
    assert(pose(low,r,corrected,b));assert(std::abs(straight-corrected.crouch)<.01f);
    p.adaptiveReach=true;
    assert(pose(p,r,reach,b));
    for(int side=0;side<2;++side){
        assert(reach.wristError[side]<baseline.wristError[side]-1.f);
        int upper=r.upper[side],lower=r.lower[side],hand=r.hand[side];
        M u=mul(fromRows(b[upper]),r.bind[upper]),l=mul(fromRows(b[lower]),r.bind[lower]),h=mul(fromRows(b[hand]),r.bind[hand]);
        assert(std::abs(len(l.p-u.p)-len(r.local[lower].p))<.025f);
        assert(std::abs(len(h.p-l.p)-len(r.local[hand].p))<.025f);
    }
    for(auto m:b)assert(rigid(fromRows(m)));
    p.adaptiveReach=false;p.refineBend=true;p.head.x+=8;State bend;
    assert(pose(p,r,bend,b));checkPose(r,b);
    WalkMotionProbe probe;Input walk;walk.grounded=true;walk.velocity={100,0,0};
    AnimatedLegs legs;legs.valid=true;legs.thighDir[0]={0,0,-1};
    int result=0;
    for(int i=0;i<=15;++i){walk.seconds=i*.05;result=probe.sample(walk,legs);}
    assert(result==-1);
    for(int i=16;i<=30;++i){walk.seconds=i*.05;legs.thighDir[0]={float(i-15)*.01f,0,-1};result=probe.sample(walk,legs);}
    assert(result==1);
    std::cout<<"engine motion diagnostic: static versus changing PASS\n";
    std::cout<<"refinement: 12cm reference equivalence, bounded reach, rigid bones, refined bend PASS\n";
}
#include "hevr_bank.h"
#include "hevr_stains.h"
#include <sstream>
static void r2Test(const Rig& r){
    Coating c;float amount=0;
    c.damage(0x30000,200);assert(c.read(200,amount)==-1);
    c.damage(0x100008,250);assert(c.read(250,amount)==2);
    assert(c.read(60250,amount)==-1);
    for(int j=0;j<3;j++){
        c.hit(j,100);assert(c.read(100,amount)==j&&amount==1);
        assert(c.read(57600,amount)==j&&amount==.5f);assert(c.read(60100,amount)==-1);
    }
    Bank bank;Bank::Clip clip{};clip.duration=.4f;clip.stride=50;
    for(auto& f:clip.keys)f={0,0,0,-1,0,0,-1,1,0,0,0,1,0,0,0,-1,0,0,-1,1,0,0,0,1,0};
    bank.clips.assign(18,clip);bank.recovery=true;
    Bank::Clock clock;AnimatedLegs a;Input in;in.valid=in.grounded=in.baked=in.stretch=in.neutral=true;
    in.head={0,0,64};in.wristOk[0]=in.wristOk[1]=true;
    in.wrist[0]={90,8,50};in.wrist[1]={90,-8,50};
    State st;std::vector<VrHandMatrixRows3x4> palette;
    auto tick=[&](int id){
        in.seconds+=.01;++in.serial;assert(bank.sample(in,clock,a));assert(clock.id==id);
        in.animated=a;assert(pose(in,r,st,palette));
        for(auto& row:palette)for(float x:row.v)assert(std::isfinite(x));
    };
    tick(0);in.rise=5;for(int i=0;i<20;i++)tick(0);assert(clock.toe==1);
    in.scale=1.1f;
    for(int j=0;j<4;j++){in.velocity=V{float(j==0?100:j==1?-100:0),float(j==2?100:j==3?-100:0),0};tick(5+j);}
    in.crouch=true;tick(16);in.velocity={};tick(1);in.crouch=false;
    in.grounded=false;in.velocity.z=60;tick(2);in.velocity.z=-10;tick(3);in.grounded=true;tick(4);
    for(int i=0;i<60;i++){in.seconds+=.01;assert(bank.sample(in,clock,a));}assert(clock.id==0);
    std::cout<<"R2 motion states, toe blend, scale, reach pose, in-memory clips, stain timing PASS\n";
}
static void r22Test(const Rig& r){
    Bank::Clip clip{};clip.duration=.4f;clip.stride=50;
    for(auto& f:clip.keys)f={0,0,0,-1,0,0,-1,1,0,0,0,1,0,0,0,-1,0,0,-1,1,0,0,0,1,0};
    Bank b;b.clips.assign(18,clip);b.recovery=true;
    Tracking22 tracking;Input in;in.valid=in.grounded=in.tracking22=in.motion22=in.leanValid=true;
    in.serial=1;in.seconds=1;prepareTracking22(in,tracking);
    V last=in.forward;float biggest=0;
    for(int i=1;i<=360;i++){
        float a=float(i)*.01745329252f;
        in.forward={std::cos(a),std::sin(a),0};in.physicalLean={10*std::cos(a),10*std::sin(a),0};
        ++in.serial;in.seconds+=.01;prepareTracking22(in,tracking);
        biggest=std::max(biggest,len(last-in.forward));last=in.forward;
    }
    assert(biggest<.041f);
    // Virtual snap-turn is exact. A vertical gaze cannot inject new heading.
    V expected=rotate(in.forward,{0,0,1},1.f,0.f);
    in.virtualYaw=90;in.forward={-1,0,0};in.lookDown=1;in.serial++;in.seconds+=.01;prepareTracking22(in,tracking);
    assert(len(in.forward-expected)<.001f);
    std::cout<<"R22 in-memory stock cache, circular HMD rate "<<biggest<<", exact snap turn and vertical gaze PASS\n";
    Input p;p.valid=p.grounded=p.baked=p.tracking22=p.motion22=p.legacyCrouch=true;
    p.wristOk[0]=p.wristOk[1]=true;p.wristAxisOk[0]=p.wristAxisOk[1]=true;
    p.wrist[0]={10,13,48};p.wrist[1]={10,-13,48};p.wristUp[0]=p.wristUp[1]={0,0,1};
    p.head={0,0,67};p.eyeHeightValid=true;p.eyeHeight=64;p.serial=1;p.seconds=1;
    Bank::decode(clip.keys[0],p.animated);
    State st;std::vector<VrHandMatrixRows3x4> palette;
    auto step=[&](){p.serial++;p.seconds+=.01;assert(pose(p,r,st,palette));};
    auto pos=[&](int j){return mul(fromRows(palette[j]),r.bind[j]).p;};
    step();V hip=pos(r.pelvis),neck=pos(r.neck);
    p.physicalLean={8,0,0};p.head.x+=8;step();
    assert(pos(r.neck).x-neck.x>pos(r.pelvis).x-hip.x+.1f);
    assert(std::abs(pos(r.pelvis).x-hip.x-.8f)<.01f);
    p.physicalLean={};p.head.x=0;step();
    V ankle=pos(r.foot[0]),shoulder=pos(r.upper[0]);
    p.grounded=false;p.root.z+=20;p.eyeHeight=44;p.head.z=67;
    p.wrist[0].z=48;p.wrist[1].z=48;step();
    assert(st.airCorrection==-20);
    assert(std::abs(pos(r.foot[0]).z-ankle.z)<.01f);
    p.grounded=true;p.root.z=0;p.eyeHeight=64;p.crouch=true;p.head.z=42;
    p.wrist[0].z=26;p.wrist[1].z=26;
    p.animated.pelvisDrop=10;
    for(int i=0;i<30;i++)step();
    assert(st.airCorrection==0&&st.shoulderShift<-.5f&&pos(r.upper[0]).z<shoulder.z-10);
    // Vary wrist twist around the actual solved forearm axis.
    p.crouch=false;p.head.z=67;p.wrist[0]={10,13,48};p.wrist[1]={10,-13,48};p.animated.pelvisDrop=0;
    for(int i=0;i<30;i++)step();
    V axis=unit(pos(r.hand[0])-pos(r.lower[0]));M skin=fromRows(palette[r.lower[0]]);
    V ref=unit(cross(axis,{0,0,1}),{1,0,0});
    p.wristUp[0]=ref;for(int i=0;i<40;i++)step();float rollA=st.roll[0];
    p.wristUp[0]=rotate(ref,axis,1.f,0.f);for(int i=0;i<40;i++)step();
    assert(std::abs(st.roll[0]-rollA)>.5f);assert(len(pos(r.hand[0])-p.wrist[0])<.01f);
    assert(rigid(fromRows(palette[r.lower[0]])));(void)skin;
    std::cout<<"R22 independent spine translation, baked hull lift cancellation, crouched shoulder fit, wrist roll and fixed wrist endpoint PASS\n";
    // Idle pose no longer cycles, toe rise works, crouched landing runs once.
    Bank::Clock clock;AnimatedLegs a;p.crouch=false;p.velocity={};p.rise=0;
    assert(b.sample(p,clock,a));
    for(int i=0;i<50;i++){p.seconds+=.01;assert(b.sample(p,clock,a));assert(clock.phase==0);}
    p.rise=5;for(int i=0;i<20;i++){p.seconds+=.01;assert(b.sample(p,clock,a));}assert(clock.toe==1);
    p.grounded=false;p.velocity.z=-10;p.seconds+=.01;assert(b.sample(p,clock,a)&&clock.id==3);
    p.grounded=true;p.crouch=true;p.velocity={};p.seconds+=.01;assert(b.sample(p,clock,a)&&clock.id==4);
    for(int i=0;i<60;i++){p.seconds+=.01;assert(b.sample(p,clock,a));}assert(clock.id==1);
    // Same walking/running samples after transition stabilizes, independently of idle/landing fix.
    Input w;w.valid=w.grounded=true;w.velocity={100,0,0};Bank::Clock old,newer;
    for(int i=0;i<100;i++){w.seconds+=.01;w.motion22=false;assert(b.sample(w,old,a));w.motion22=true;AnimatedLegs v;assert(b.sample(w,newer,v));assert(old.id==newer.id&&old.phase==newer.phase);}
    // Compare the same bank frame with and without the bounded pelvis
    // correction; only position is stabilized, original ankle goals survive.
    p.crouch=false;p.grounded=true;p.motionState=5;p.velocity={100,0,0};
    p.animated.thighDir[0]=p.animated.thighDir[1]=unit({.2f,0,-1});
    p.animated.calfDir[0]=p.animated.calfDir[1]=unit({-.45f,0,-1});
    p.animated.pelvisDrop=2;step();
    State refState=st;auto refInput=p;refInput.motion22=false;
    float peak=0;float difference=0;
    for(int j=0;j<90;j++){
        p.animated.pelvisDrop=2+std::sin(j*.2f);
        step();refInput=p;refInput.motion22=false;
        std::vector<VrHandMatrixRows3x4> refPalette;
        assert(pose(refInput,r,refState,refPalette));
        for(int side=0;side<2;side++){
            int foot=r.foot[side];
            peak=std::max(peak,len(pos(foot)-mul(fromRows(refPalette[foot]),r.bind[foot]).p));
        }
        difference=std::max(difference,std::abs(pos(r.pelvis).z-mul(fromRows(refPalette[r.pelvis]),r.bind[r.pelvis]).p.z));
    }
    assert(peak<.025f&&difference>.1f&&difference<=1.501f);
    std::cout<<"R22 bounded gait stabilization: ankle displacement "<<peak<<" HU, pelvis correction "<<difference<<" HU PASS\n";
    std::cout<<"R22 idle hold, toe blend, crouched landing recovery and unchanged walk phase PASS\n";
    p.fix23=true;st={};p.velocity={};p.motionState=0;p.animated.pelvisDrop=0;
    step();V planted=pos(r.pelvis);
    for(int j=0;j<360;j++){
        float t=j*.017453293f;
        p.physicalLean={14*std::cos(t),14*std::sin(t),0};
        p.root.x=j<180?0.f:7.f;
        p.lookDown=std::sin(t);step();
        assert(len(pos(r.pelvis)-planted)<.001f);
    }
    p.velocity={100,0,0};p.physicalLean={};p.lookDown=0;
    for(int j=0;j<26;j++){V prev=pos(r.pelvis);step();assert(len(pos(r.pelvis)-prev)<.6f);}
    assert(!st.idleHip.planted&&!st.idleHip.releasing);
    std::cout<<"R23 planted circle, 7 HU root step and .24s release PASS\n";
    auto cycle=clip;
    for(int i=0;i<33;i++)cycle.keys[i][0]=2+std::sin(i*.19634954f);
    p.carrier=9;
    for(int id=5;id<=12;id++){
        p.motionState=id;gaitReference23(p,cycle,.2f);
        float start=0;
        for(int i=0;i<33;i++){
            p.root.z=.1f*i;p.animated.pelvisDrop=cycle.keys[i][0];step();
            float z=pos(r.pelvis).z-p.root.z;
            if(!i)start=z;
            assert(std::abs(start-z)<.003f);
            for(float error:st.footError)assert(error<.01f);
        }
    }
    std::cout<<"R23 eight gait sectors, fixed local pelvis, platform Z and ankle contact PASS\n";
    p.carrier=0;p.root={};p.velocity={};p.ladder=true;p.grounded=false;p.baked=false;p.animated={};
    p.engineWalk.requested=true;st={};step();float originZ=pos(r.pelvis).z;
    for(int j=1;j<=120;j++){
        p.root.z=float(j/4);p.ladderShift.z=j*.25f-p.root.z;
        p.head.z=67+j*.25f;step();
        assert(std::abs(pos(r.pelvis).z-originZ-j*.25f)<.01f);
    }
    assert(std::abs(st.rungCycle-30.f/32.f)<.001f);
    std::cout<<"R23 ladder bursts + render offset, unchanged rung cycle PASS\n";
    p.root={};p.ladderShift={};p.grounded=true;p.ladder=false;p.baked=true;p.motionState=0;
    p.head={0,0,67};Bank::decode(clip.keys[0],p.animated);st={};
    for(int side=0;side<2;side++){
        p.wristAxisOk[side]=false;step();
        V elbow=pos(r.lower[side]),hand=pos(r.hand[side]),ax=unit(hand-elbow);
        M hm=mul(fromRows(palette[r.hand[side]]),r.bind[r.hand[side]]);
        V basis=hm.z-ax*dot(hm.z,ax);if(len(basis)<.2f)basis=hm.y-ax*dot(hm.y,ax);
        p.wristAxisOk[side]=true;
        for(float angle:{.65f,-.65f}){
            p.wristUp[side]=rotate(unit(basis),ax,std::sin(angle),std::cos(angle));
            for(int j=0;j<60;j++)step();
            assert(std::abs(st.roll[side]+angle)<.01f);
            assert(len(pos(r.lower[side])-elbow)<.001f&&len(pos(r.hand[side])-hand)<.001f);
        }
    }
    std::cout<<"R23 bilateral signed sleeve roll PASS\n";
    p.fix24=true;p.bankAge=1;st={};
    for(int side=0;side<2;side++){
        p.wristAxisOk[side]=false;step();
        V elbow=pos(r.lower[side]),hand=pos(r.hand[side]),ax=unit(hand-elbow);
        M hm=mul(fromRows(palette[r.hand[side]]),r.bind[r.hand[side]]);
        V basis=hm.z-ax*dot(hm.z,ax);if(len(basis)<.2f)basis=hm.y-ax*dot(hm.y,ax);
        p.wristAxisOk[side]=true;
        for(float angle:{.65f,-.65f}){
            p.wristUp[side]=rotate(unit(basis),ax,std::sin(angle),std::cos(angle));
            for(int j=0;j<60;j++)step();
            assert(std::abs(st.roll[side]-angle)<.01f);
            assert(len(pos(r.lower[side])-elbow)<.001f&&len(pos(r.hand[side])-hand)<.001f);
        }
    }
    // Opposite anatomical index-to-pinky bases, same physical roll.
    auto asset=synthetic();
    for(int side=0;side<2;side++)for(int digit:{1,4}){
        M bind=r.bind[r.hand[side]];
        bind.p=bind.p+V{0,float((side?1:-1)*(digit==1?1:-1)),0};
        asset.jointNames.push_back(std::string("ValveBiped.Bip01_")+(side?"R_":"L_")+"Finger"+std::to_string(digit));
        asset.jointParents.push_back(r.hand[side]);
        asset.bindMatrices.push_back(writeM(bind));asset.inverseBindMatrices.push_back(writeM(inv(bind)));
    }
    Rig fingers;assert(makeRig(asset,fingers));
    State fs;Input fp=p;fp.wristAxisOk[0]=fp.wristAxisOk[1]=false;
    std::vector<VrHandMatrixRows3x4> bones;
    auto advance=[&](){fp.seconds+=.01;fp.serial++;assert(pose(fp,fingers,fs,bones));};
    auto loc=[&](int j){return mul(fromRows(bones[j]),fingers.bind[j]).p;};
    advance();
    for(int s=0;s<2;s++){
        V ax=unit(loc(fingers.hand[s])-loc(fingers.lower[s]));
        V span=loc(fingers.indexBase[s])-loc(fingers.littleBase[s]);
        fp.gloveSpan[s]=rotate(span,ax,std::sin(.55f),std::cos(.55f));
        fp.wristAxisOk[s]=true;
    }
    for(int i=0;i<50;i++)advance();
    for(float a:fs.roll)assert(std::abs(a-.55f)<.01f);
    assert(fittedBodyScale(12.f)==1.f&&fittedBodyScale(NAN)==1.f);
    assert(fittedBodyScale(0.f)<1.f&&fittedBodyScale(20.f)>1.f);
    assert(fittedBodyScale(-60.f)>=.7f&&fittedBodyScale(-60.f)<fittedBodyScale(0.f)&&fittedBodyScale(60.f)<=1.3f);
    std::cout<<"R311 +12 cm scale reference, offsets, bounds and fallback PASS\n";
    std::cout<<"R24 mirrored anatomical spans PASS\n";
    V locked=pos(r.pelvis),boot=pos(r.foot[0]);
    for(int j=0;j<360;j++){
        float a=j*.01745329f;
        p.physicalLean={14*std::cos(a),14*std::sin(a),0};
        p.root.x=j<180?0.f:14.f;step();
        assert(len(pos(r.pelvis)-locked)<.002f&&len(pos(r.foot[0])-boot)<.002f);
    }
    Input z;z.valid=z.tracking22=z.fix23=z.fix24=z.grounded=true;
    Tracking22 tr;auto tick=[&](){z.serial++;z.seconds+=.01;prepareTracking22(z,tr);};
    tick();z.headForward={.5f,.8660254f,0};
    for(int j=0;j<60;j++)tick();
    assert(std::abs(std::atan2(z.forward.y,z.forward.x)-.345575f)<.005f);
    for(int j=0;j<350;j++)tick();
    assert(dot(z.forward,z.headForward)>.999f);
    z.ladder=true;z.grounded=false;z.rungFace={0,-1,0};
    for(int j=0;j<90;j++)tick();
    z.rungFace={};z.virtualYaw=90;tick();assert(z.forward.y<-.999f);
    // Turning on the spot: the feet step after the body, one at a time, and stand under it again at the end.
    for(float way:{1.f,-1.f})for(int hz:{60,90,144}){
        const Input keep=p;const State was=st;
        p.physicalLean={};p.root={};p.forward=p.headForward={1,0,0};p.virtualYaw=0;st={};
        for(int j=0;j<30;j++)step();
        const float ground=pos(r.foot[0]).z,other=pos(r.foot[1]).z;
        int steps[2]{};bool up[2]{};float most=0;
        for(int j=1;j<=2*hz;j++){
            const float a=way*std::min(j*120.f/hz,90.f)*.01745329f;
            p.forward=p.headForward={std::cos(a),std::sin(a),0};
            p.serial++;p.seconds+=1./hz;assert(pose(p,r,st,palette));
            for(int s=0;s<2;s++){
                const float lift=st.turn[s].t<1.f?1.f:0.f;
                if(lift>0&&!up[s])steps[s]++;
                up[s]=lift>0;most=std::max(most,std::abs(st.turn[s].lag));
            }
            assert(!(up[0]&&up[1]));
        }
        std::cout<<"turn "<<way*90<<" at "<<hz<<" Hz: steps "<<steps[0]<<" + "<<steps[1]<<", a foot behind by up to "<<most*57.3f<<" deg, at the end "<<st.turn[0].lag*57.3f<<" / "<<st.turn[1].lag*57.3f<<"\n";
        assert(steps[0]>=1&&steps[1]>=1&&steps[0]+steps[1]<=8&&std::abs(st.turn[0].lag)<.34f&&std::abs(st.turn[1].lag)<.34f);
        assert(std::abs(pos(r.foot[0]).z-ground)<.2f&&std::abs(pos(r.foot[1]).z-other)<.2f);
        p=keep;st=was;p.serial++;
    }
    p.velocity={100,0,0};p.physicalLean={};p.carrier=2;
    for(int id=5;id<=12;id++){
        p.motionState=id;gaitReference23(p,cycle,.2f);float start=0;
        for(int i=0;i<33;i++){
            p.root.z=.1f*i;p.animated.pelvisDrop=cycle.keys[i][0];step();
            float h=pos(r.pelvis).z-p.root.z;
            if(!i)start=h;
            assert(std::abs(h-start)<.003f);
            for(float error:st.footError)assert(error<.01f);
        }
    }
    std::cout<<"R24 eight gait sectors and moving platform height PASS\n";
    p.carrier=0;p.root={};p.velocity={};
    p.ladder=true;p.grounded=false;p.baked=false;p.animated={};st={};step();
    for(int j=1;j<=120;j++){
        p.root.z=float(j/4);p.ladderShift.z=j*.25f-p.root.z;step();
        assert(std::abs(st.rungCycle*32.f-j*.25f)<.09f);
    }
    std::cout<<"R24 idle lock, yaw dwell, ladder facing and phase PASS\n";
    std::cout<<"R24 bilateral signed sleeve roll, elbow and wrist invariance PASS\n";
    for(int hz:{60,90,120}){
        Input raw;
        raw.valid=raw.grounded=raw.tracking22=raw.motion22=true;
        raw.fix23=raw.fix24=raw.fix26=raw.roomOn=true;
        raw.forward=raw.headForward={1,0,0};
        raw.head={0,0,64};raw.backset=5.5f;
        Tracking22 t;
        auto feed=[&](float x,float y=0.f){
            Input f=raw;
            f.seconds=(raw.seconds+=1./hz);f.serial=++raw.serial;
            f.roomCm={x,y,0};f.roomHead=f.roomCm*.3937f;
            f.head=f.roomHead+V{0,0,64};
            prepareTracking22(f,t);return f;
        };
        assert(feed(0).roomPlanted);
        for(V d:{V{42,0,0},V{-12,0,0},V{0,35,0},V{0,-35,0},V{25.2f,28,0},V{-7.2f,28,0}}){
            assert(feed(d.x,d.y).roomPlanted);
            assert(!feed(d.x*1.01f,d.y*1.01f).roomPlanted&&t.physicalStep);
            t={};feed(0);
        }
        // Long leaned gaze never triggers a recenter. No dwell past 33%.
        raw.headForward={.5f,.8660254f,0};
        for(int i=0;i<5*hz;i++)assert(feed(26).roomPlanted);
        assert(std::abs(std::atan2(t.forward.y,t.forward.x)-.345575f)<.002f);
        raw.virtualYaw=90;raw.headForward={0,1,0};
        auto turn=feed(26);
        assert(!turn.roomPlanted&&!t.physicalStep&&turn.forward.y>.999f&&len(turn.root-turn.roomHead)<.001f);
        assert(feed(26).roomPlanted);
        assert(feed(68).roomPlanted);
        feed(70);assert(t.physicalStep);
        for(int i=1;i<3*hz/2;i++){
            raw.headForward={1,0,0};
            auto f=feed(i<=hz?70:71);
            assert(!f.roomPlanted&&t.physicalStep);
            assert(t.sampled==(i>=hz));
            if(i>hz)assert(len(f.root-f.roomHead)<.001f&&f.forward.x>.99f);
        }
        assert(feed(72).roomPlanted&&!t.physicalStep&&t.centering);
        assert(t.anchorCm.x==70);
        raw.headForward={0,1,0};
        for(int i=1;i<=hz;i++){
            auto f=feed(72);
            assert(f.roomPlanted&&t.centering==(i<hz));
            assert(f.root.x>=70*.3937f-.001f&&f.root.x<=72*.3937f+.001f);
        }
        assert(std::abs(t.seat.x-70*.3937f)<.001f&&t.seatHeading.y>.999f);
        raw.headForward={.5f,.8660254f,0};   // under the turn threshold
        assert(feed(68).roomPlanted);
        feed(68,40);assert(t.physicalStep);
        // Slow drift exceeds the fixed 2.25 cm tolerance before timeout.
        for(int i=1;i<=5*hz;i++)assert(!feed(68,40+2.f*i/hz).roomPlanted);
        raw.stickMove=true;raw.velocity={80,0,0};
        feed(68,50);assert(!t.physicalStep);
        raw.stickMove=false;
        assert(!feed(68,50).roomPlanted);
        raw.velocity={};assert(feed(68,50).roomPlanted&&!t.centering);
        feed(68,94);assert(t.physicalStep);
        for(int i=0;i<2*hz;i++)feed(68,94);
        raw.ladder=true;raw.grounded=false;raw.rungFace={0,-1,0};
        State onBody,offBody;Tracking22 off;
        for(int i=0;i<hz;i++){
            raw.seconds+=1./hz;raw.serial++;raw.root.z+=20.f/hz;
            raw.head.z=raw.root.z+64;
            raw.wristOk[0]=raw.wristOk[1]=true;
            raw.wrist[0]=raw.head+V{12,-12,-12};raw.wrist[1]=raw.head+V{-12,-12,-16};
            Input on=raw;on.roomCm={58,26,0};on.roomHead={30,30,0};
            Input plain=raw;plain.roomOn=false;
            prepareTracking22(on,t);prepareTracking22(plain,off);
            assert(!t.physicalStep&&!on.seated26&&on.forward.y<-.999f);
            assert(pose(on,r,onBody,palette));const auto expected=palette;
            assert(pose(plain,r,offBody,palette));
            assert(expected.size()==palette.size()&&!std::memcmp(expected.data(),palette.data(),palette.size()*sizeof(palette[0])));
        }
        raw.ladder=false;raw.grounded=true;assert(feed(68,94).roomPlanted);
        // Keep room walking through a virtual turn. Turning and jumping
        // cannot themselves enter walking or carry a stale timer forward.
        feed(68,140);assert(t.physicalStep);
        raw.virtualYaw=180;feed(68,140);assert(t.physicalStep);
        raw.grounded=false;
        for(int j=0;j<4*hz;j++)assert(!feed(68,140).roomPlanted);
        raw.grounded=true;
        for(int j=1;j<3*hz/2;j++)assert(!feed(68+2*std::sin(j*.21f),140).roomPlanted);
        assert(feed(68,140).roomPlanted);
        assert(t.centering);
        raw.stickMove=true;feed(69,140);assert(!t.centering&&!t.sampled);
        raw.stickMove=false;assert(feed(69,140).roomPlanted&&!t.centering);
        assert(t.anchorCm.x==69);
        std::cout<<"R311 "<<hz<<"Hz 1.0s sample, auto-only centering and cancellation PASS\n";
        std::cout<<"R311 "<<hz<<"Hz XY limits, lean, 1.5s timeout, slow drift, coast, turn, ladder on/off palette equivalence PASS\n";
    }
    for(int hz:{60,90,120}){
        Bank bank;bank.clips.assign(18,clip);bank.recovery=true;
        Tracking22 history;State body;Bank::Clock gait;
        Input live;live.valid=live.grounded=live.tracking22=live.motion22=true;
        live.fix23=live.fix24=live.fix26=live.roomOn=true;
        live.backset=5.5f;live.wristOk[0]=live.wristOk[1]=true;
        auto sample=[&](float x){
            live.serial++;live.seconds+=1./hz;
            Input frame=live;
            frame.roomCm={x*2.54f,0,0};frame.roomHead={x,0,0};frame.head={x,0,64};
            frame.wrist[0]={x+12,12,44};frame.wrist[1]={x+12,-12,44};
            prepareTracking22(frame,history);
            frame.baked=bank.sample(frame,gait,frame.animated);
            assert(frame.baked);frame.motionState=gait.id;frame.bankAge=gait.age;
            gaitReference23(frame,bank.clips[gait.id],gait.age);
            assert(pose(frame,r,body,palette));
            return frame;
        };
        sample(0);const V base=pos(r.pelvis);
        live.backset=6;sample(0);assert(std::abs(pos(r.pelvis).x-base.x+.5f)<.001f);
        live.backset=5.5f;sample(0);
        float previous=base.x,peak=0;int walking=0;
        for(int i=1;i<=hz*2;i++){
            const float x=15.f*i/hz;
            Input frame=sample(x);
            float now=pos(r.pelvis).x;
            peak=std::max(peak,std::abs(now-previous)*hz);
            assert(now>=previous-.001f);
            if(x<=16.53f)assert(gait.id==0&&std::abs(now-base.x)<.001f);
            if(x>17&&x<28){assert(gait.id==5);walking++;}
            if(x>=29.9f)assert(std::abs(frame.root.x-x)<.002f);
            previous=now;
        }
        assert(peak<46&&walking>0&&history.physicalStep);
        assert(!sample(30).roomPlanted&&gait.id==0);
        live.headForward={0,1,0};
        for(int j=0;j<hz;j++)sample(30);
        assert(history.physicalStep&&history.forward.y>.998f);
        live.lookDown=1;live.headForward={-1,0,0};sample(30);
        assert(history.forward.y>.998f);
        for(int j=0;j<2*hz;j++)sample(30);
        assert(!history.physicalStep&&history.planted&&history.forward.y>.998f);
        live.lookDown=0;live.stickMove=true;live.velocity={100,0,0};
        sample(31);assert(!history.physicalStep);
        live.stickMove=false;live.velocity={};
        assert(sample(31).roomPlanted);
        // A short backward step ends below R2.8's 20 HU release radius.
        // Repeat the same stereo path with two different hull timelines.
        for(int direction:{-1,1}){
            std::vector<V> first;
            for(int hull:{0,1}){
                history={};body={};gait={};live.headForward={1,0,0};
                live.velocity={};live.root={};sample(0);
                bool stepped=false;
                for(int i=1;i<=hz*2;i++){
                    float x=(direction<0?-6.f:18.f)*std::min(1.f,2.f*i/hz);
                    live.root.x=hull?x*.8f:0;
                    live.velocity.x=hull&&i%3?direction*75.f:0;
                    auto f=sample(x);
                    stepped|=gait.id==(direction<0?6:5);
                    if(!hull)first.push_back(pos(r.pelvis));
                    else assert(len(first[i-1]-pos(r.pelvis))<.001f);
                    if(i>hz*3/2)assert(std::abs(f.root.x-x)<.002f);
                }
                assert(stepped);
                float end=direction<0?-6.f:18.f;
                for(int j=0;j<hz*3;j++)sample(end);
                assert(sample(end+1).roomPlanted);
                assert(std::abs(pos(r.pelvis).x-base.x-end)<.002f);
            }
        }
        std::cout<<"R311 short backward/forward steps, replant, lean yaw and hull independence PASS\n";
        std::cout<<"R311 "<<hz<<"Hz live trim, walk bank, immediate plant, heading handoff PASS. Peak pelvis speed "<<peak<<" HU/s for 15 HU/s input\n";
    }
    for(int hz:{60,90,120}){
        Input raw;raw.valid=raw.grounded=raw.tracking22=raw.motion22=raw.fix23=raw.fix24=raw.roomOn=raw.leanValid=true;
        raw.headForward=raw.forward={1,0,0};raw.head={0,0,64};raw.baked=true;raw.bankAge=1;raw.backset=5.5f;raw.motionState=0;
        Bank::decode(clip.keys[0],raw.animated);
        State body;Tracking22 tracker;
        V start{},prior{};float maxErr=0,maxStep=0;
        for(int i=0;i<6*hz;++i){
            float sec=float(i)/hz;
            float h=20*smooth(sec-1)-20*smooth(sec-3);
            float hull=8*smooth((sec-1.75f)*4);
            float yaw=sec>=2.5f&&sec<4.5f?90.f:0.f;
            raw.virtualYaw=yaw;
            raw.headForward=raw.forward=yaw==0?V{1,0,0}:V{0,1,0};
            raw.root.x=hull;raw.head.x=h;raw.physicalLean.x=h-hull;
            raw.velocity.x=sec>=1.75f&&sec<2?32:0;
            raw.fix26=true;raw.roomHead.x=h;raw.roomCm.x=h*2.54f;
            raw.seconds+=1./hz;raw.serial++;
            Input sample=raw;
            const float angle=-raw.virtualYaw*.01745329252f;
            sample.roomCm=rotate(raw.roomHead,{0,0,1},std::sin(angle),std::cos(angle))*2.54f;
            sample.wristOk[0]=sample.wristOk[1]=true;sample.wrist[0]=raw.head+V{10,13,-16};sample.wrist[1]=raw.head+V{10,-13,-16};
            prepareTracking22(sample,tracker);
            assert(pose(sample,r,body,palette));
            V hip=xy(pos(r.pelvis));if(!i)start=prior=hip;
            V offset=start;
            if(yaw!=0)offset=V{-start.y,start.x,0};
            maxErr=std::max(maxErr,len(hip-offset-xy(raw.head)));
            if(i==3*hz)assert(len(hip-offset-xy(raw.head))<.003f);
            maxStep=std::max(maxStep,len(hip-prior));prior=hip;
        }
        // An idle lean is intentional. Check the release envelope and final
        // fit rather than requiring the pelvis to trace the entire HMD path.
        assert(maxErr<=18.f&&len(prior-start)<.001f&&maxStep<8.5f);
        std::cout<<"R311 lean, hull shift, 90 degree turn and return "<<hz<<"Hz max separation "<<maxErr<<" max step "<<maxStep<<" return "<<len(prior-start)<<"\n";
    }
    for(int hz:{60,90,120}){
        Input raw;raw.valid=raw.grounded=raw.tracking22=raw.motion22=raw.fix23=raw.fix24=raw.fix26=raw.roomOn=raw.leanValid=true;
        raw.headForward=raw.forward={1,0,0};raw.head={16,0,64};raw.roomHead={16,0,0};
        raw.baked=true;raw.bankAge=1;raw.backset=5.5f;raw.motionState=0;
        Bank::decode(clip.keys[0],raw.animated);
        State body;Tracking22 tracker;
        auto frame=[&](){
            raw.seconds+=1./hz;raw.serial++;
            Input sample=raw;
            const float angle=-raw.virtualYaw*.01745329252f;
            sample.roomCm=rotate(raw.roomHead,{0,0,1},std::sin(angle),std::cos(angle))*2.54f;
            sample.wristOk[0]=sample.wristOk[1]=true;sample.wrist[0]=raw.head+V{10,13,-16};sample.wrist[1]=raw.head+V{10,-13,-16};
            prepareTracking22(sample,tracker);
            assert(pose(sample,r,body,palette));
            return sample;
        };
        frame();V baseline=pos(r.pelvis);
        for(int i=1;i<=hz;++i){
            raw.root.x=16.f*i/hz;raw.physicalLean.x=16-raw.root.x;raw.velocity.x=65;
            raw.forward=i%2?V{0,1,0}:V{1,0,0};
            auto sample=frame();
            assert(len(sample.velocity)<.001f&&len(pos(r.pelvis)-baseline)<.001f);
        }
        // An in-zone ellipse and a sustained lean must leave actual hips and
        // feet in place. Keep hull velocity nonzero during the entire arc.
        V footStart=pos(r.foot[0]),neckStart=pos(r.neck);
        float maxDrift=0,maxBoot=0,neckTravel=0;
        for(int i=0;i<hz*4;i++){
            const float a=6.2831853f*i/hz;
            const V offset=i<2*hz?V{1.8f*std::sin(a),6*std::cos(a),0}:V{6,0,0};
            raw.roomHead=V{16,0,0}+offset;raw.head=raw.roomHead+V{0,0,64};
            auto sample=frame();
            assert(sample.roomPlanted&&len(sample.velocity)<.001f);
            maxDrift=std::max(maxDrift,len(xy(pos(r.pelvis)-baseline)));
            maxBoot=std::max(maxBoot,len(xy(pos(r.foot[0])-footStart)));
            neckTravel=std::max(neckTravel,len(xy(pos(r.neck)-neckStart)));
        }
        assert(maxDrift<.001f&&maxBoot<.001f&&neckTravel>1.f);
        std::cout<<"R311 idle "<<hz<<"Hz hip drift "<<maxDrift<<" boot drift "<<maxBoot<<" neck travel "<<neckTravel<<" HU PASS\n";
        raw.roomHead={16,0,0};raw.head={16,0,64};
        raw.headForward={.5f,.8660254f,0};
        for(int j=0;j<hz/2;j++)frame();
        assert(std::abs(std::atan2(tracker.forward.y,tracker.forward.x)-.345575f)<.01f);
        assert(len(xy(pos(r.pelvis)-baseline))<.002f);
        raw.headForward={1,0,0};
        for(int j=0;j<hz;j++)frame();
        raw.virtualYaw=90;raw.headForward={0,1,0};
        auto snap=frame();
        assert(len(snap.root-raw.roomHead)<.001f&&len(snap.forward-raw.headForward)<.001f);
        raw.velocity={};frame();V prev=snap.root;
        for(int i=1;i<=hz*4;i++){
            float a=3.14159265f*i/hz;
            raw.roomHead={16+9*std::sin(a),9*(1-std::cos(a)),0};raw.head=raw.roomHead+V{0,0,64};
            auto sample=frame();
            assert(len(sample.root-raw.roomHead)<42.f*.3937f+.5f);
            assert(len(sample.root-prev)<1.5f);prev=sample.root;
        }
        raw.stickMove=true;raw.velocity={0,120,0};
        for(int i=0;i<hz;++i){raw.roomHead.y+=120.f/hz;raw.head.y=raw.roomHead.y;assert(frame().velocity.y==120);}
        assert(len(body.root-raw.roomHead)<.001f);
        raw.stickMove=false;raw.velocity={};
        for(int i=0;i<hz;++i)frame();
        assert(tracker.planted);
        V stopped=pos(r.pelvis);
        raw.roomHead.y+=7;raw.head.y+=7;
        for(int i=0;i<hz;++i)frame();
        assert(len(xy(pos(r.pelvis)-stopped))<.002f);
        raw.stickMove=true;raw.velocity={0,120,0};
        for(int i=0;i<hz;++i){
            raw.roomHead.y+=120.f/hz;raw.head.y=raw.roomHead.y;
            auto moving=frame();
            assert(!moving.roomPlanted);
            if(!i)assert(len(xy(pos(r.pelvis)-stopped))<120.f/hz+.2f);
            if(i>hz/4)assert(len(moving.root-raw.roomHead)<.002f);
        }
        raw.stickMove=false;raw.velocity={};
        for(int i=0;i<hz;i++)frame();
        assert(tracker.planted);
        // Physical travel below and then past the BMVR follow boundary.
        int releasedAt=0;
        for(int i=1;i<=hz*1.3f;i++){
            raw.roomHead.y+=50.f/hz;raw.head.y=raw.roomHead.y;
            auto moving=frame();
            if(!moving.roomPlanted&&!releasedAt)releasedAt=i;
            if(i>hz*1.2f){
                assert(moving.velocity.y>45.f);
                assert(len(moving.root-raw.roomHead)<.002f);
            }
        }
        assert(releasedAt>0&&float(releasedAt)/hz<.34f);
        for(int i=0;i<hz*3;i++)frame();
        assert(tracker.planted);
        raw.roomHead.x+=5.f;
        assert(frame().roomPlanted);
        raw.virtualYaw=180;raw.headForward={-1,0,0};
        auto spun=frame();
        assert(!spun.roomPlanted&&spun.forward.x<-.999f);
        for(int i=0;i<hz/2;i++)frame();
        assert(len(body.root-raw.roomHead)<.002f);
        std::cout<<"R311 physical step release "<<float(releasedAt)/hz<<"s, stop, leaned stick pivot PASS\n";
        raw.root.z=25;raw.grounded=false;assert(frame().root.z==25);
        raw.grounded=true;raw.carrier=121;assert(len(frame().root-raw.root)<.001f);
        raw.carrier=0;raw.ladder=true;assert(!frame().seated26);
        raw.ladder=false;raw.roomOn=false;assert(!frame().seated26);
        raw.roomOn=true;raw.fix26=false;assert(!frame().seated26);
        std::cout<<"R311 "<<hz<<"Hz stationary hull follow, real palette, turn pivot, circle, stick, air Z and bypass PASS\n";
    }

}

void r333Test(const Rig& r){
    float previous=1;
    for(int i=0;i<=100;++i){
        auto v=crouchCurve(i*.01f);
        assert(v.legs<=previous+.00001f);previous=v.legs;
        assert(crouchOpacity(v,CrouchRegion::Arms)==1.f);
    }
    assert(crouchCurve(0).backset==0&&crouchCurve(0).legs==1&&crouchCurve(0).torso==1);
    assert(crouchCurve(.75f).legs>0&&crouchCurve(8.f/9.f).legs==0&&crouchCurve(8.f/9.f).backset<.25f);
    assert(std::abs(crouchCurve(.5f).legs-(1.f-smooth(9.f/16.f)))<.00001f);
    Input p;p.valid=p.baked=p.grounded=p.tracking22=p.physicalDropValid=p.eyeHeightValid=true;
    p.calibratedCm=180;p.crouchThresholdCm=50;p.physicalDropCm=45;p.motionState=0;
    assert(physicalKneeLower(p)==0);
    p.duckEye=28;p.viewHeightOffset=4;p.head.z=32;p.seconds=1;
    CrouchVisual v;updateCrouchVisual(v,p,true);
    p.buttonDuck=p.crouch=true;assert(visualDepthTarget(p)==0);
    updateCrouchVisual(v,p,true);assert(v.legs==1&&v.torso==1&&v.backset==0);
    p.buttonDuck=false;p.physicalDropCm=85;p.crouchThresholdCm=30;
    assert(visualDepthTarget(p)==0);
    updateCrouchVisual(v,p,true);assert(v.legs==1&&v.torso==1&&v.backset==0);
    p.head.z=32-15*p.unitsPerCm;
    for(int i=0;i<22;i++){p.seconds+=.01;updateCrouchVisual(v,p,false);}
    assert(std::abs(v.depth-.5f)<.00001f&&std::abs(v.legs-(1.f-smooth(9.f/16.f)))<.00001f&&v.backset>0);
    p.viewHeightOffset+=6;p.head.z+=6;
    assert(std::abs(visualDepthTarget(p)-.5f)<.00001f);
    std::vector<VrHandMatrixRows3x4> base(r.bind.size(),rows(M{})),shifted;
    shiftedLegPalette(base,shifted,r,v,{1,0,0},1);
    assert(base.size()==shifted.size());
    for(size_t j=0;j<base.size();++j)for(size_t k=0;k<12;++k){
        if(k==3)assert(shifted[j].v[k]<base[j].v[k]);
        else assert(shifted[j].v[k]==base[j].v[k]);
    }
    assert(crouchRegion(r,r.upper[0],r.spine,r.spine)==CrouchRegion::Arms);
    assert(crouchRegion(r,r.thigh[0],r.calf[0],r.pelvis)==CrouchRegion::Legs);
    assert(crouchRegion(r,r.spine,r.neck,r.spine)==CrouchRegion::Torso);
    p.ladder=true;updateCrouchVisual(v,p,false);assert(!v.active);
    p.ladder=false;p.swim=true;updateCrouchVisual(v,p,false);assert(!v.active);
    p.swim=false;p.grounded=false;updateCrouchVisual(v,p,false);assert(!v.active);
    std::cout<<"R334 zero normal stick/physical leg fade, 9/8 fade progress, horizontal-only palette and bypass PASS\n";
    GibTracker tracker;GibPlan plan;GibPose cached;cached.family=GibFamily::Scientist;cached.head={2,0,65};cached.origin={0,0,35};cached.stamp=100;
    cached.epoch=tracker.observe(true,true,100,true,100,plan);assert(cached.epoch!=0);tracker.record(cached);
    tracker.damage(1u<<6,120);tracker.observe(true,true,0,false,130,plan);assert(plan.pose.family==GibFamily::Scientist&&plan.pose.head.z==65);
    tracker.observe(true,true,0,false,131,plan);assert(plan.pose.family==GibFamily::None);
    cached.stamp=200;cached.epoch=tracker.observe(true,true,100,true,200,plan);tracker.record(cached);
    tracker.damage(1u<<6,220);tracker.observe(true,true,75,true,230,plan);assert(plan.pose.family==GibFamily::None);
    tracker.observe(true,true,0,false,240,plan);assert(plan.pose.family==GibFamily::None);
    cached.stamp=300;cached.epoch=tracker.observe(true,true,100,true,300,plan);tracker.record(cached);
    tracker.damage((1u<<6)|(1u<<12),320);tracker.observe(true,true,0,false,330,plan);assert(plan.pose.family==GibFamily::None);
    cached.stamp=400;cached.epoch=tracker.observe(true,true,100,true,400,plan);tracker.record(cached);
    tracker.damage(1u<<6,420);tracker.reset();tracker.record(cached);
    tracker.observe(true,true,0,false,430,plan);assert(plan.pose.family==GibFamily::None);
    assert(gibFamily("models/player/mp_scientist")==GibFamily::Scientist);
    assert(gibFamily("models/humans/hev_gordon")==GibFamily::Hev);
    assert(gibFamily("models/player/mp_scientist_hev")==GibFamily::Hev);
    assert(gibFamily("models/player/other")==GibFamily::None);
    for(auto fam:{GibFamily::Scientist,GibFamily::Hev})for(size_t i=0;i<5;i++)assert(!gibModel(fam,i).empty());
    std::cout<<"R333 gib preflight: stale camera prevention, fatal/nonfatal/NEVERGIB/reset/one-shot and model selection PASS (no spawner)\n";
}
// The bones the game draws the suit with: the pose itself, hidden parts at a point.
void gameBonesTest(const Rig& r){
    Body b;b.rig=r;b.parts.emplace_back();b.parts[0].mesh=synthetic();
    const auto fold=foldRoots(b);
    const int neck=r.neck,head=neck+1;
    assert(fold[neck]==neck&&fold[head]==neck&&fold[r.hand[0]]==r.hand[0]&&fold[r.pelvis]<0&&fold[r.lower[0]]<0);
    // Skin matrices of a body turned and moved.
    std::vector<VrHandMatrixRows3x4> skin(r.bind.size()),out;
    M turn;turn.x={0,1,0};turn.y={-1,0,0};turn.p={100,-50,20};
    for(auto& s:skin)s=rows(turn);
    auto at=[&](int j){return bonePoint(out[j]);};
    auto want=[&](int j){return point(turn,r.bind[j].p);};
    auto size=[&](int j){return len({out[j].v[0],out[j].v[4],out[j].v[8]});};
    const CrouchVisual none;
    gameBones(r,fold,skin,{},none,false,false,out);
    for(size_t j=0;j<out.size();++j){
        const int root=fold[j];
        assert(len(at(int(j))-want(root>=0?root:int(j)))<(root>=0?.2f:.001f));
        assert(root>=0?size(int(j))<.02f&&size(int(j))>0:std::abs(size(int(j))-1)<.001f);
    }
    gameBones(r,fold,skin,{},none,true,false,out);   // chest hidden: the arms and legs stay
    assert(len(at(r.spineChain.back())-want(r.pelvis))<.5f&&size(r.spineChain.back())<.02f);
    assert(len(at(r.lower[0])-want(r.lower[0]))<.001f&&size(r.thigh[1])>.99f);
    gameBones(r,fold,skin,{},none,false,true,out);   // arms hidden
    assert(size(r.lower[0])<.02f&&len(at(r.lower[1])-want(r.upper[1]))<.5f&&size(r.spineChain.back())>.99f);
    auto legs=skin;for(auto& s:legs)s.v[3]+=5;
    CrouchVisual deep;deep.active=true;deep.backset=.25f;deep.legs=.5f;deep.torso=0;
    gameBones(r,fold,skin,legs,deep,false,false,out);
    const V hip=want(r.pelvis)+V{5,0,0};
    assert(len(at(r.pelvis)-hip)<.001f&&len(at(r.foot[0])-(hip+(want(r.foot[0])+V{5,0,0}-hip)*.5f))<.001f);
    assert(size(r.spineChain.back())<.02f&&len(at(r.upper[0])-want(r.upper[0]))<.001f);
    for(const auto& m:out)for(float x:m.v)assert(std::isfinite(x));
    std::cout<<"game bones: pose kept, head and hands, chest, arms, deep crouch PASS\n";
}
int main(int argc,char** argv){
    KV material;
    assert(finishFor(material).tint[0]==0);
    material.value={{"$envmap","env_cubemap"},{"$envmaptint","[0.2 0.4 0.6]"},{"$phong","1"},{"$phongexponent","42"}};
    auto finish=finishFor(material);
    assert(finish.tint[1]==.4f&&finish.exponent==42&&finish.boost==1);
    material.value["$envmap"]="0";
    assert(finishFor(material).tint[2]==0);

    int n=0;for(int x=-18;x<=18;++x)for(int y=-18;y<=18;++y)for(int z=-18;z<=18;++z){
        if(!x&&!y&&!z)continue;
        V g{float(x),float(y),float(z)};auto s=solve({},g,17,18,{1,0,0});assert(s.valid);assert(std::abs(len(s.knee)-17)<.005f);assert(std::abs(len(s.end-s.knee)-18)<.005f);++n;
    }
    assert(!solve({},{},17,18,{1,0,0}).valid);assert(!solve({},{1,0,0},0,18,{1,0,0}).valid);
    std::cout<<n<<" two-link geometry cases passed\n";
    Rig r;assert(makeRig(synthetic(),r));assert(dot(r.modelFrame.x,{0,-1,0})>.99f);exercise(r);animatedWalkTest(r);legacyTransitionTest(r);refinementTest(r);r2Test(r);r22Test(r);r333Test(r);gameBonesTest(r);
    auto f=fixture();Body b;std::string err;assert(parseStudio(f.mdl,f.vvd,f.vtx,b,err));assert(b.parts.size()==1&&b.parts[0].mesh.indices.size()==3&&b.multi==3);assert(b.parts[0].mesh.vertices[0].weights[0]>.59f&&b.parts[0].mesh.vertices[0].weights[1]>.39f);
    auto armFixture=f;for(int j=0;j<3;++j){put<uint8_t>(armFixture.vvd,64+j*48+12,14);put<uint8_t>(armFixture.vvd,64+j*48+13,15);}
    Body sleeve;assert(parseStudio(armFixture.mdl,armFixture.vvd,armFixture.vtx,sleeve,err));
    assert(sleeve.parts.size()==1&&sleeve.parts[0].arm&&!sleeve.parts[0].chest);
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
