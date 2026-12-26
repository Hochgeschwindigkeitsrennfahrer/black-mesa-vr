#include "hevr_stock_motion.h"
#include "hevr_gibs.h"
#include <iostream>
#include <fstream>
using namespace hevr;
static Bytes bytes(const char* p){
    std::ifstream f(p,std::ios::binary);
    if(!f)throw std::runtime_error("missing test input");
    return Bytes(std::istreambuf_iterator<char>(f),{});
}
static Body rig(const Bytes& data){
    Read m{data};Body body;body.parts.resize(1);auto& s=body.parts[0].mesh;
    auto n=m.count(156,64),p=m.u(160);
    for(size_t i=0;i<n;++i){
        size_t o=p+i*216;
        s.jointNames.push_back(m.str(m.rel(o,o)));s.jointParents.push_back(m.get<int>(o+4));
        M a{{m.get<float>(o+96),m.get<float>(o+112),m.get<float>(o+128)},
            {m.get<float>(o+100),m.get<float>(o+116),m.get<float>(o+132)},
            {m.get<float>(o+104),m.get<float>(o+120),m.get<float>(o+136)},
            {m.get<float>(o+108),m.get<float>(o+124),m.get<float>(o+140)}};
        s.inverseBindMatrices.push_back(writeM(a));
    }
    if(!makeRig(s,body.rig))throw std::runtime_error("invalid target rig");
    return body;
}
int main(int argc,char** argv){
    if(argc!=5)return 2;
    try{
        auto b=bytes(argv[1]);
        for(int i=2;i<5;++i){
            auto body=rig(bytes(argv[i]));Bank bank;std::string err;
            if(!stockmotion::build(b,body,bank,err))throw std::runtime_error(err);
            if(bank.clips.size()!=28||!bank.recovery)throw std::runtime_error("wrong clip manifest");
            for(size_t c=0;c<bank.clips.size();++c){
                auto& clip=bank.clips[c];
                if(clip.duration<.05f||clip.duration>120||!std::isfinite(clip.stride))throw std::runtime_error("duration/stride");
                float lo=40,hi=-40;
                for(int j=0;j<=32;++j){
                    lo=std::min(lo,clip.keys[j][0]);hi=std::max(hi,clip.keys[j][0]);
                    for(int t=0;t<4;++t){
                        Bank::Frame f=clip.keys[j];
                        if(j<32)for(size_t k=0;k<f.size();++k)f[k]+=(clip.keys[j+1][k]-f[k])*t*.25f;
                        AnimatedLegs a;if(!Bank::decode(f,a))throw std::runtime_error("invalid interpolated clip");
                    }
                }
                // Reconstruct exactly the runtime leg palette geometry from
                // the decoded key, checking proxy sole contact on land.
                if(c<18&&c!=2&&c!=3){
                    const auto& r=body.rig;auto support=stockmotion::supports(body);
                    float maxResidual=0;
                    for(auto& key:clip.keys){
                        AnimatedLegs a;if(!Bank::decode(key,a))throw std::runtime_error("invalid key");
                        auto w=r.bind;stockmotion::shift(w,-a.pelvisDrop);
                        for(int k=0;k<2;++k){
                            int t=r.thigh[k],b=r.calf[k],f=r.foot[k];
                            stockmotion::setRotation(r,w,t,aim(w[t],w[b].p-w[t].p,dir(r.modelFrame,a.thighDir[k])));
                            stockmotion::setRotation(r,w,b,aim(w[b],w[f].p-w[b].p,dir(r.modelFrame,a.calfDir[k])));
                            M ankle=mul(mul(r.modelFrame,a.ankleDelta[k]),inv(r.modelFrame));
                            stockmotion::setRotation(r,w,f,mul(ankle,r.bind[f]));
                        }
                        maxResidual=std::max(maxResidual,std::abs(stockmotion::ground(r,support,w)-r.sole));
                    }
                    if(maxResidual>.03f)throw std::runtime_error("proxy sole contact residual");
                }
                std::cout<<argv[i]<<" clip "<<c<<" drop="<<lo<<".."<<hi<<" stride="<<clip.stride<<" duration="<<clip.duration<<"\n";
            }
            Input in;in.valid=true;in.motion22=true;in.grounded=true;Bank::Clock clock;AnimatedLegs a;
            for(int j=0;j<600;++j){
                in.seconds=j/90.;in.velocity={j<90?0.f:100.f,0,0};in.grounded=j<200||j>=240;
                in.velocity.z=in.grounded?0:j<220?100:-100;in.crouch=j>=360&&j<450;in.ladder=j>=500&&j<520;
                bool ok=bank.sample(in,clock,a);
                if(ok==in.ladder)throw std::runtime_error("state/ladder contract");
                if(j==241&&clock.id!=4)throw std::runtime_error("landing missing");
            }
            in.swim=true;in.grounded=false;in.forward={1,0,0};
            for(int row=0;row<3;row++)for(int col=0;col<3;col++){
                in.velocity={80.f*(1-row),80.f*(1-col),12.f};in.seconds+=.02;
                if(!bank.sample(in,clock,a)||clock.id!=19+row*3+col)throw std::runtime_error("swim routing");
            }
            in.velocity={};in.seconds+=.02;
            if(!bank.sample(in,clock,a)||clock.id!=18)throw std::runtime_error("swim idle");
            std::cout<<"all 28 states, interpolated keys, proxy ground contact, transitions and ladder bypass passed\n";
            { Input q; q.tracking22=q.grounded=q.eyeHeightValid=q.physicalDropValid=true;
              q.calibratedCm=180; q.physicalDropCm=45;
              if(physicalKneeLower(q)!=0)throw std::runtime_error("dead zone");
              q.physicalDropCm=50;
              if(std::abs(physicalKneeLower(q)-5.f/2.54f)>.001f)throw std::runtime_error("knee response");
              q.viewHeightOffset=5; q.head.z=33; q.eyeHeight=28; q.buttonDuck=true;
              if(deepCrouchBelow(q)!=0||std::abs(physicalKneeLower(q)-36.f)>.001f)throw std::runtime_error("duck alignment");
              q.head.z=28;
              if(deepCrouchBelow(q)!=5)throw std::runtime_error("deep clearance");
              q.ladder=true;if(deepCrouchBelow(q)!=0)throw std::runtime_error("ladder clearance"); }
            State st;clock={};in={};
            in.valid=in.grounded=in.motion22=in.tracking22=in.fix23=in.fix24=in.baked=true;
            in.wristOk[0]=in.wristOk[1]=in.physicalDropValid=true;
            in.forward=in.headForward={1,0,0};
            in.wrist[0]={22,12,43};in.wrist[1]={22,-12,43};
            std::vector<VrHandMatrixRows3x4> palette;
            auto pelvisZ=[&](){
                const int j=body.rig.pelvis;auto v=palette.at(j).v;V p=body.rig.bind[j].p;
                return v[8]*p.x+v[9]*p.y+v[10]*p.z+v[11];
            };
            float high=0,low=0;
            for(int j=0;j<1080;++j){
                in.seconds+=1./90;in.serial++;
                in.swim=j>=900;in.grounded=!in.swim;
                in.physicalDropCm=j>=90&&j<720?65.f:0.f;
                in.head={0,0,64.f-in.physicalDropCm/2.54f};
                float angle=j*.021f,speed=j<180?0:j<720?60:200;
                in.velocity={speed*std::cos(angle),speed*std::sin(angle),0};
                if(!bank.sample(in,clock,in.animated))throw std::runtime_error("motion sample");
                in.motionState=clock.id;in.bankAge=clock.age;
                gaitReference23(in,bank.clips.at(clock.id),clock.age);
                if(!pose(in,body.rig,st,palette))throw std::runtime_error("full pose failed at "+std::to_string(j));
                if(j==89)high=pelvisZ();
                if(j==179)low=pelvisZ();
                if(j>=180&&j<720&&std::abs(pelvisZ()-low)>.05f)throw std::runtime_error("crouch bob");
            }
            if(high-low<4)throw std::runtime_error("no knee response");
            std::cout<<"1080 pose frames including directional crouch and swim PASS, height "<<high<<" -> "<<low<<" HU\n";
            // The identical stock gait and unchanged upper solver are used
            // on each rig. Compare the arm matrices before/after clearance.
            const std::string names[]={"models/player/mp_scientist","models/humans/hev_gordon","models/player/mp_scientist_hev"};
            Input deep;deep.valid=deep.grounded=deep.motion22=deep.tracking22=deep.fix23=deep.fix24=deep.baked=true;
            deep.physicalDropValid=deep.eyeHeightValid=deep.buttonDuck=deep.crouch=true;
            deep.calibratedCm=170;deep.head={1,0,28};deep.eyeHeight=28;
            deep.wristOk[0]=deep.wristOk[1]=true;deep.wrist[0]={16,10,26};deep.wrist[1]={16,-10,26};
            deep.gibEpoch=1;deep.stainMs=100;deep.serial=1;deep.seconds=1;
            Bank::Clock dc;Input motion=deep;motion.crouch=false;
            if(!bank.sample(motion,dc,deep.animated))throw std::runtime_error("deep sample");
            deep.motionState=dc.id;deep.bankAge=dc.age;
            State ds,baseState;std::vector<VrHandMatrixRows3x4> compressed,uncompressed;
            if(!pose(deep,body.rig,ds,compressed))throw std::runtime_error("deep stick pose");
            CrouchVisual visual;updateCrouchVisual(visual,deep,true);
            if(visual.depth!=0||visual.torso!=1||visual.legs!=1||visual.backset!=0)throw std::runtime_error("stick coverage");
            Input un=deep;un.chestClearance=false;
            if(!pose(un,body.rig,baseState,uncompressed))throw std::runtime_error("comparison pose");
            for(size_t j=0;j<compressed.size();++j)
                if(compressed[j].v!=uncompressed[j].v)throw std::runtime_error("pose changed from clearance toggle");
            const auto checkLegs=[&](){
                const Rig& r=body.rig;
                auto joint=[&](int j){const auto& m=compressed.at(j).v;const V p=r.bind[j].p;
                    return V{m[0]*p.x+m[1]*p.y+m[2]*p.z+m[3],m[4]*p.x+m[5]*p.y+m[6]*p.z+m[7],m[8]*p.x+m[9]*p.y+m[10]*p.z+m[11]};};
                for(int side=0;side<2;++side){
                    if(std::abs(len(joint(r.calf[side])-joint(r.thigh[side]))-len(r.local[r.calf[side]].p))>.08f||
                       std::abs(len(joint(r.foot[side])-joint(r.calf[side]))-len(r.local[r.foot[side]].p))>.08f)
                        throw std::runtime_error("leg length altered");
                    if(joint(r.foot[side]).z<deep.root.z-.1f)throw std::runtime_error("ankle below floor");
                }
            };
            checkLegs();
            const auto planned=gibPose(deep,body.rig,compressed,names[i-2]);
            if(planned.family==GibFamily::None||planned.head.z!=deep.head.z||planned.epoch!=1)throw std::runtime_error("gib pose preflight");
            for(size_t part=0;part<5;++part)if(gibModel(planned.family,part).empty()||!finite(planned.anchor[part]))throw std::runtime_error("gib mapping");
            deep.physicalDropCm=85;deep.head.z=deep.duckEye-15*deep.unitsPerCm;
            for(size_t j=0;j<30;++j){
                deep.serial++;deep.seconds+=.01;un=deep;un.chestClearance=false;
                if(!pose(deep,body.rig,ds,compressed)||!pose(un,body.rig,baseState,uncompressed))throw std::runtime_error("deep physical pose");
                for(size_t k=0;k<compressed.size();++k)if(compressed[k].v!=uncompressed[k].v)throw std::runtime_error("deep visibility altered pose");
                checkLegs();updateCrouchVisual(visual,deep,false);
            }
            if(std::abs(visual.depth-.5f)>.00001f||std::abs(visual.legs-(1.f-smooth(9.f/16.f)))>.00001f)throw std::runtime_error("deep physical curve");
            std::vector<VrHandMatrixRows3x4> shifted;shiftedLegPalette(compressed,shifted,body.rig,visual,{1,0,0},1);
            for(size_t k=0;k<compressed.size();++k)for(int n=0;n<12;++n)
                if(n!=3&&shifted[k].v[n]!=compressed[k].v[n])throw std::runtime_error("rear shift modified rotation or Z");
            std::cout<<"R334 per-model stick/deep pose, leg length, ground, identical tracking/coverage-off and stock gib anchors PASS\n";
            auto truncated=b;truncated.resize(100);Bank rejected;
            if(stockmotion::build(truncated,body,rejected,err)||!rejected.clips.empty())throw std::runtime_error("accepted truncated MDL");
        }
    }catch(const std::exception& e){std::cerr<<e.what()<<"\n";return 1;}
}
