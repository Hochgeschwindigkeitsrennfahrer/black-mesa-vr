// Host test: the HEVR body with roomscale on (hull walking after the head, lifts, pushes) and in water.
#include "hevr_math.h"
#include <cassert>
#include <iostream>
using namespace hevr;
static VrHandMeshAsset synthetic(){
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
static Input base(){
    Input in;
    in.valid=in.grounded=in.tracking22=in.motion22=in.fix23=in.fix24=in.fix26=in.roomOn=in.roomOriginOk=true;
    in.legacyCrouch=true;in.forward=in.headForward={1,0,0};in.head={0,0,64};
    in.eyeHeight=64;in.eyeHeightValid=true;
    in.wristOk[0]=in.wristOk[1]=true;
    return in;
}
// Head at `room` (units) in a room whose zero is at `origin`.
static Input at(Input& in,V room,V origin,int hz){
    in.seconds+=1./hz;++in.serial;
    Input f=in;f.roomCm=room*2.54f;f.roomOrigin=origin;f.roomHead=room+origin;
    f.head=f.roomHead+V{0,0,in.root.z+64};
    f.wrist[0]=f.head+V{10,12,-18};f.wrist[1]=f.head+V{10,-12,-18};
    return f;
}
int main(){
    Rig rig;assert(makeRig(synthetic(),rig));
    for(int hz:{60,90,120}){
        {   // A lean: the hull catches up at 90 u/s. Hips and feet stay where they are.
            Input in=base();Tracking22 t;State st;std::vector<VrHandMatrixRows3x4> out;
            auto pos=[&](int j){const auto& v=out[j].v;const V p=rig.bind[j].p;
                return V{v[0]*p.x+v[1]*p.y+v[2]*p.z+v[3],v[4]*p.x+v[5]*p.y+v[6]*p.z+v[7],v[8]*p.x+v[9]*p.y+v[10]*p.z+v[11]};};
            V start[3]{};float slide=0;
            for(int i=0;i<2*hz;++i){
                const bool lean=i>=hz;
                in.velocity=lean?V{90,0,0}:V{};in.roomFollow=lean;in.root.x=lean?std::min(8.f,90.f*(i-hz)/hz):0;
                Input f=at(in,{lean?9.f:0.f,0,0},{},hz);prepareTracking22(f,t);
                assert(f.roomPlanted&&pose(f,rig,st,out));
                const int j[3]={rig.pelvis,rig.foot[0],rig.foot[1]};
                for(int k=0;k<3;++k){if(!i)start[k]=pos(j[k]);slide=std::max(slide,len(pos(j[k])-start[k]));}
            }
            assert(slide<.01f);
            std::cout<<hz<<" Hz lean: hips and feet moved "<<slide<<" u PASS\n";
        }
        {   // Stick let go while the hull goes on after the head: standing at once, not "coasting".
            Input in=base();Tracking22 t;in.stickMove=true;in.velocity={120,0,0};
            for(int i=0;i<hz;++i){Input f=at(in,{8,0,0},{120.f*i/hz,0,0},hz);prepareTracking22(f,t);}
            const V o{120.f*(hz-1)/hz,0,0};
            in.stickMove=false;in.velocity={70,0,0};
            Input f=at(in,{8,0,0},o,hz);prepareTracking22(f,t);assert(!t.planted);
            in.roomFollow=true;f=at(in,{8,0,0},o,hz);prepareTracking22(f,t);
            assert(f.roomPlanted&&len(f.velocity)<.001f);
        }
        {   // A lift, a tram or a push takes the standing body along, lean kept.
            Input in=base();Tracking22 t;Input f;
            for(int i=0;i<hz;++i){f=at(in,{i?5.f:0.f,0,0},{},hz);prepareTracking22(f,t);}
            const V lean=f.seatDelta;assert(std::abs(lean.x-5)<.01f);
            in.carrier=77;
            for(int i=1;i<=hz;++i){
                f=at(in,{5,0,0},{0,200.f*i/hz,0},hz);prepareTracking22(f,t);
                assert(f.seated26&&f.roomPlanted&&len(f.seatDelta-lean)<.01f&&len(f.velocity)<.001f);
            }
            in.velocity={0,200,0};in.stickMove=true;
            f=at(in,{5,0,0},{0,201,0},hz);prepareTracking22(f,t);
            assert(!f.roomPlanted);
            in.stickMove=false;
            f=at(in,{5,0,0},{0,202,0},hz);prepareTracking22(f,t);
            assert(f.roomPlanted);
            std::cout<<hz<<" Hz moving floor PASS\n";
        }
        {   // Height-dependent turn thresholds and limited, live-head recenter.
            Input in=base();Tracking22 t;Input f;
            in.physicalDropValid=true;in.calibratedCm=180;
            constexpr float rad=.01745329252f;
            auto gaze=[&](float degrees){in.headForward={std::cos(degrees*rad),std::sin(degrees*rad),0};};
            for(float frac:{1.f,.75f,.5f,.25f}){
                in.physicalDropCm=(1.f-frac)*in.calibratedCm;
                const float expected=65.f+45.f*sat((frac-.25f)/.5f);
                assert(std::abs(anchorTurnThreshold(in)/rad-expected)<.001f);
                t={};in.crouch=false;gaze(0);
                f=at(in,{0,0,0},{},hz);prepareTracking22(f,t);assert(f.roomPlanted);
                gaze(expected-1.f);
                for(int i=0;i<hz;++i){f=at(in,{3,0,0},{},hz);prepareTracking22(f,t);assert(f.roomPlanted&&!t.turnReplant);}
                V previous=t.forward;V root=f.root;
                gaze(expected+1.f);
                f=at(in,{3,0,0},{},hz);prepareTracking22(f,t);
                assert(t.turnReplant&&!f.roomPlanted);
                assert(std::abs(signedAngle(previous,t.forward,{0,0,1}))<=120.f*rad/hz+.001f);
                previous=t.forward;root=f.root;
                for(int i=0;i<2*hz;++i){
                    f=at(in,{3,0,0},{},hz);prepareTracking22(f,t);
                    assert(std::abs(signedAngle(previous,t.forward,{0,0,1}))<=120.f*rad/hz+.001f);
                    assert(len(f.root-root)<1.f);root=f.root;previous=t.forward;
                }
                assert(f.roomPlanted&&!t.turnReplant&&len(f.root-f.roomHead)<.001f);
                assert(len(t.anchorCm-f.roomCm)<.001f&&len(t.seatHeading-in.headForward)<.001f);
            }
            // Interrupt an active pivot: no deferred replant can leak into
            // stick motion, ladder, or crouching. Re-enter at current head.
            in.physicalDropCm=0;
            for(int mode=0;mode<3;++mode){
                t={};in.stickMove=in.crouch=in.ladder=false;in.grounded=true;
                gaze(0);f=at(in,{0,0,0},{},hz);prepareTracking22(f,t);
                gaze(-135);f=at(in,{3,0,0},{},hz);prepareTracking22(f,t);
                assert(t.turnReplant&&!f.roomPlanted);
                in.stickMove=mode==0;in.ladder=mode==1;in.crouch=mode==2;
                f=at(in,{3,0,0},{},hz);prepareTracking22(f,t);
                assert(!t.turnReplant&&!f.roomPlanted&&!t.centering);
            }
            // No turn anchor or auto replant while crouched, even after 2 seconds.
            in.crouch=true;gaze(-90);
            for(int i=0;i<3*hz;++i){
                f=at(in,{5,0,0},{},hz);prepareTracking22(f,t);
                assert(!f.roomPlanted&&!t.turnReplant&&!t.centering);
                assert(len(f.root-f.roomHead)<.001f||i<hz/3);
            }
            std::cout<<hz<<" Hz height-dependent anchor turns, recenter, crouch bypass PASS\n";
        }
        {   // Crouched and still: the hull's pulses are not steps.
            Input in=base();Tracking22 t;in.crouch=true;Input f;
            for(int i=0;i<hz;++i){in.velocity=i%7<4?V{80,0,0}:V{};in.roomFollow=true;f=at(in,{9,0,0},{},hz);prepareTracking22(f,t);}
            assert(len(f.velocity)<.001f);
        }
        {   // Afloat: chest stays, legs trail behind, wrists reach, nothing jumps getting in or out.
            Input in=base();Tracking22 t;State st;std::vector<VrHandMatrixRows3x4> out;
            auto pos=[&](int j){const auto& v=out[j].v;const V p=rig.bind[j].p;
                return V{v[0]*p.x+v[1]*p.y+v[2]*p.z+v[3],v[4]*p.x+v[5]*p.y+v[6]*p.z+v[7],v[8]*p.x+v[9]*p.y+v[10]*p.z+v[11]};};
            for(int i=0;i<2*hz;++i){
                in.swim=i>hz/2;in.grounded=!in.swim;
                Input f=at(in,{0,0,0},{},hz);prepareTracking22(f,t);
                assert(pose(f,rig,st,out)&&!st.legacy.chestHidden);
                assert(st.wristError[0]<.1f&&st.wristError[1]<.1f);
            }
            for(int s=0;s<2;++s)assert(pos(rig.foot[s]).x<pos(rig.pelvis).x);
            assert(pos(rig.pelvis).z>30);
        }
        std::cout<<hz<<" Hz stick stop, crouch, swimming PASS\n";
    }
}
