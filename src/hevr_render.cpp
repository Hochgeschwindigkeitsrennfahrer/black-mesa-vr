#include "hevr_stock_motion.h"
#include "hevr_gibs.h"
#include "hevr_render.h"
#include "hevr_material.h"
#include "bmvr_gamefiles.h"
#include "bmvr_flags.h"
#include "game.h"
#include "vr_hand_math.h"
#include <filesystem>
#ifdef _WIN32
#include <d3d9.h>
#endif
namespace hevr {
namespace {
using bmvr::gamefiles::Vpk;
struct StockFiles {
    std::vector<Vpk> archives;
    bool open(){
        std::filesystem::path dir(bmvr::StockGameDirPath());
        for(const char* n:{"bms_models_dir.vpk","bms_textures_dir.vpk","bms_misc_dir.vpk","bms_materials_dir.vpk"}){
            Vpk v;if(v.Open(dir/n))archives.push_back(std::move(v));
        }
        return !archives.empty();
    }
    bool get(const std::string& p,Bytes& out)const{
        for(auto& a:archives){auto it=a.entries.find(p);if(it!=a.entries.end()&&it->second.length<64u*1024u*1024u&&a.Get(p,out))return true;}
        return false;
    }
};
}
bool NativeBody::load(int i){
    if(status_[i])return status_[i]>0;
    status_[i]=-1;
    try{
        StockFiles files;if(!files.open()){Game::logMsg("HEVR native: stock VPKs unavailable");return false;}
        const Fetch fetch=[&](const std::string& p,Bytes& b){return files.get(p,b);};
        const char *gordon="models/humans/hev_gordon",*multi="models/player/mp_scientist_hev";
        const char* models[2]={!i?"models/player/mp_scientist":i==1?gordon:multi,!i?nullptr:i==1?multi:gordon};
        for(auto name:models){
            if(!name)continue;
            Bytes mdl,vvd,vtx;Body b;std::string err;
            if(!files.get(std::string(name)+".mdl",mdl)||!files.get(std::string(name)+".vvd",vvd)||!files.get(std::string(name)+".dx90.vtx",vtx)){
                Game::logMsg("HEVR native: %s files unavailable",name);continue;}
            if(!parseStudio(mdl,vvd,vtx,b,err)){Game::logMsg("HEVR native: %s rejected: %s",name,err.c_str());continue;}
            if(!forGame_){
            // Resolve every visible material. No untextured white body on
            // failure; a failed preferred model may fall back to the other suit.
            std::map<std::string,Surface> finishes;
            std::map<std::string,Bytes> cache;bool ok=true;
            for(size_t k=0;k<b.parts.size();++k){
                auto& part=b.parts[k];auto& mesh=part.mesh;
                auto it=cache.find(part.material);
                if(it==cache.end()){
                    Bytes bmp;std::vector<std::string> candidates;
                    for(auto dir:b.dirs){for(char& c:dir)if(c=='\\')c='/';if(!dir.empty()&&dir.back()!='/')dir+='/';candidates.push_back(path(dir+part.material));}
                    candidates.push_back(path(part.material));
                    for(auto& candidate:candidates){
                        if(candidate.empty())continue;
                        try{
                            KV kv=resolve(fetch,candidate);if(!opaque(kv)){err="nonopaque body material "+candidate;continue;}
                            std::string base=path(kv.value["$basetexture"]);Bytes vtf;
                            if(base.empty()||!files.get("materials/"+base+".vtf",vtf)){err="missing basetexture "+base;continue;}
                            if(decodeVtf(vtf,bmp,err)){finishes[part.material]=finishFor(kv);break;}
                        }catch(const std::exception& e){err=e.what();}
                    }
                    if(bmp.empty()){Game::logMsg("HEVR native: %s material %s rejected: %s",name,part.material.c_str(),err.c_str());ok=false;break;}
                    it=cache.emplace(part.material,std::move(bmp)).first;
                }
                part.finish=finishes.at(part.material);
                mesh.baseColorTextureBytes=it->second;
                mesh.sourcePath=std::string("hevr_native:")+name+":"+std::to_string(k);
                mesh.fallbackColorArgb=0xffffffffu;
            }
            if(!ok)continue;
            }
            foldRoot_[i]=foldRoots(b);
            b.model=name;Game::logMsg("HEVR native: model %s, %zu batches, %zu bones, %zu multi-weight vertices",name,b.parts.size(),b.rig.bind.size(),b.multi);
            body_[i]=std::move(b);status_[i]=1;return true;
        }
    }catch(const std::exception& e){Game::logMsg("HEVR native: model load failed: %s",e.what());}
    return false;
}
NativeBody::~NativeBody(){
#ifdef _WIN32
    for(auto* tex:stains_)if(tex)tex->Release();
#endif
}
void NativeBody::deviceLost(){
#ifdef _WIN32
    for(auto& tex:stains_){if(tex)tex->Release();tex=nullptr;}
#endif
    checkedStains_=false;coatType_=-1;clock_={};
    renderer_.OnDeviceLost();gpuReady_=poseReady_=false;selected_=-1;state_={};tracking_={};
}
void NativeBody::prepareWalking(const Input& input){
    if(!input.engineWalk.requested||!input.engineWalk.captured)return;
    std::string model=path(input.engineWalk.model);
    if(model==walkModel_)return;
    walkModel_=model;walkRigReady_=false;walkRig_={};walkMotion_={};motionStatus_=0;
    if(model.size()<5||model.size()>127||model.substr(model.size()-4)!=".mdl"||
        (model!="models/player.mdl"&&model.rfind("models/player/",0)!=0&&model.rfind("models/humans/",0)!=0)){
        Game::logMsg("HEVR playable: unsupported animation source %s",model.c_str());return;
    }
    try{
        StockFiles files;Bytes mdl;
        walkRigReady_=files.open()&&files.get(model,mdl)&&readWalkRig(mdl,walkRig_);
    }catch(const std::exception&){walkRigReady_=false;}
    Game::logMsg("HEVR playable: animation source %s %s",model.c_str(),walkRigReady_?"mapped":"unavailable");
}
bool NativeBody::prepare(const Input& input){
    const int sel=slot(input);if(!load(sel)){state_={};gpuReady_=false;return false;}
    if(input.bank&&!tried_[sel]){
        tried_[sel]=true;
        std::string err;bool ok=false;
        try{
            StockFiles files;Bytes mdl;
            if(files.open()&&files.get("models/player/bmdm_male_anims.mdl",mdl))
                ok=stockmotion::build(mdl,body_[sel],banks_[sel],err);
            else err="stock animation MDL unavailable";
        }catch(const std::exception& e){err=e.what();}
        Game::logMsg("HEVR stock motion: %s (%s)",ok?"ready; runtime cache, procedural landing":"unavailable - regular leg path",err.c_str());
    }
    if(!input.bank||banks_[sel].clips.empty())prepareWalking(input);
    if(selected_!=sel){clock_={};selected_=sel;state_={};tracking_={};gpuReady_=false;}
    return true;
}
void NativeBody::warmup(IDirect3DDevice9* device,const Input& input){
    if(failed_||!input.valid||!prepare(input))return;
    const int sel=selected_;
#ifdef _WIN32
    if(input.stains&&!checkedStains_){
        checkedStains_=true;
        try{
            StockFiles files;files.open();
            const char* names[]={"bms_modelfx_red","bms_modelfx_yellow","slime_splat_02"};
            for(int i=0;i<3;i++){
                Bytes b;
                if(!files.get(std::string("materials/decals/")+names[i]+".vtf",b)||b.size()<80)continue;
                Read v{b};int w=v.get<uint16_t>(16),h=v.get<uint16_t>(18);
                if(v.get<uint32_t>(0)!=0x00465456||v.get<int>(52)!=15||w<16||h<16||
                    w>4096||h>4096||w%4||h%4||b.size()<80+size_t(w)*h)continue;
                IDirect3DTexture9* tex=nullptr;
                if(FAILED(device->CreateTexture(w,h,1,0,D3DFMT_DXT5,D3DPOOL_SYSTEMMEM,&tex,nullptr))||!tex)continue;
                D3DLOCKED_RECT lock{};
                if(FAILED(tex->LockRect(0,&lock,nullptr,0))){tex->Release();continue;}
                bool ok=lock.pBits&&lock.Pitch>=w*4;
                if(ok)for(int y=0;y<h/4;y++)std::memcpy(static_cast<uint8_t*>(lock.pBits)+y*lock.Pitch,
                    b.data()+b.size()-size_t(w)*h+y*w*4,w*4);
                if(FAILED(tex->UnlockRect(0))||!ok){tex->Release();continue;}
                IDirect3DTexture9* gpu=nullptr;
                if(SUCCEEDED(device->CreateTexture(w,h,1,0,D3DFMT_DXT5,D3DPOOL_DEFAULT,&gpu,nullptr))&&gpu){
                    if(SUCCEEDED(device->UpdateTexture(tex,gpu)))stains_[i]=gpu;
                    else gpu->Release();
                }
                tex->Release();
            }
        }catch(const std::exception&){Game::logMsg("HEVR stain lookup failed");}
    }
#endif
    if(gpuReady_)return;
    std::string error;auto& b=body_[sel];
    for(size_t k=0;k<b.parts.size();++k)if(!renderer_.EnsureHandMesh(device,int(k),b.parts[k].mesh,error)){
        if(!failed_)Game::logMsg("HEVR native: GPU upload failed, disabled this session: %s",error.c_str());
        failed_=true;return;
    }
    gpuReady_=true;Game::logMsg("HEVR native: GPU mesh ready");
}
// One pose per stereo pair: palette_, what is hidden, poseReady_.
void NativeBody::solve(const Input& input){
    Input processed=input;
    try{
        if(!state_.valid){tracking_={};visual_={};}
        prepareTracking22(processed,tracking_);
        processed.animated={};
        if((!input.bank||banks_[selected_].clips.empty())&&input.engineWalk.requested&&!input.ladder&&!input.swim&&walkRigReady_&&walkModel_==path(input.engineWalk.model))
            sampleAnimatedLegs(input.engineWalk,walkRig_,body_[selected_].rig,input.root,processed.animated);
        if(!input.bank||!state_.valid)clock_={};
        if(input.bank){
            if(input.tracking22&&input.grounded&&!input.ladder&&input.crouch){
                Input motion=processed;
                motion.crouch=false;
                motion.velocity=clampLen(motion.velocity,60.f);
                processed.baked=banks_[selected_].sample(motion,clock_,processed.animated);
            }else{
                processed.baked=banks_[selected_].sample(processed,clock_,processed.animated);
            }
        }
        if(processed.baked){
            processed.motionState=clock_.id;processed.bankAge=clock_.age;
            gaitReference23(processed,banks_[selected_].clips[clock_.id],clock_.age);
        }
        const int motion=processed.baked?0:walkMotion_.sample(input,processed.animated);
        if(motion&&motion!=motionStatus_){
            if(motionReports_++<24)Game::logMsg("HEVR engine leg motion: %s source=%s speed=%.1f HU/s",
                motion>0?"CHANGING":"STATIC WHILE MOVING (verify source animation)",input.engineWalk.model,len(xy(input.velocity)));
            motionStatus_=motion;
        }
        const bool strictMissing=input.engineWalk.required&&input.engineWalk.requested&&!input.ladder&&!input.swim&&!processed.animated.valid;
        const int mode=processed.baked?(input.swim?7:5):strictMissing?4:input.swim&&!input.ladder?6:input.ladder&&input.engineWalk.requested?3:input.engineWalk.requested?(processed.animated.valid?1:0):2;
        if(mode!=walkStatus_){
            if(walkChanges_++<24)
                Game::logMsg("HEVR playable: legs=%s source=%s captured=%d",mode==7?"NATIVE STOCK SWIM":mode==5?"NATIVE STOCK MOTION":mode==1?"ENGINE ANIMATION ACTIVE":mode==0?"RC1 FALLBACK (game animation unavailable)":mode==3?"LEGACY DISTANCE-DRIVEN LADDER":mode==4?"ENGINE ANIMATION REQUIRED - body skipped":mode==6?"SWIMMING":"RC1 PROCEDURAL (legacy animation not selected)",input.engineWalk.model,int(input.engineWalk.captured));
            walkStatus_=mode;
        }
        if(strictMissing){state_={};return;}
        poseReady_=pose(processed,body_[selected_].rig,state_,palette_);
    }catch(const std::exception& e){Game::logMsg("HEVR native: pose failed: %s",e.what());failed_=true;return;}
    if(!poseReady_){state_={};return;}
    if(processed.gibEpoch)deathGibs.record(gibPose(processed,body_[selected_].rig,palette_,body_[selected_].model));
    if(bmvr::g_HevrTrace>0){
        --bmvr::g_HevrTrace;
        const auto& r=body_[selected_].rig;
        auto at=[&](int j){const auto& m=palette_[j].v;const V p=r.bind[j].p;
            return V{m[0]*p.x+m[1]*p.y+m[2]*p.z+m[3],m[4]*p.x+m[5]*p.y+m[6]*p.z+m[7],m[8]*p.x+m[9]*p.y+m[10]*p.z+m[11]};};
        const V hip=at(r.pelvis),fl=at(r.foot[0]),fr=at(r.foot[1]);
        Game::logMsg("HEVR trace: t %.4f head (%.2f %.2f %.2f) hull (%.2f %.2f %.2f) hip (%.2f %.2f %.2f) hullspeed %.1f planted %d follow %d swim %d mode %d feet (%.2f %.2f %.2f) (%.2f %.2f %.2f)",
            input.seconds,input.head.x,input.head.y,input.head.z,input.root.x,input.root.y,input.root.z,hip.x,hip.y,hip.z,
            len(xy(input.velocity)),int(processed.roomPlanted),int(input.roomFollow),int(input.swim),walkStatus_,
            fl.x,fl.y,fl.z,fr.x,fr.y,fr.z);
    }
    const int trackingMode=(input.fix26?1:0)|(input.roomOn?2:0)|(input.bank?4:0);
    if(trackingMode!=trackingMode_){
        Game::logMsg("HEVR R3.3.4 tracking=%d roomscale=%d bank=%d",
            int(input.fix26),int(input.roomOn),int(input.bank));
        trackingMode_=trackingMode;
    }
    coatType_=input.stains?coat.read(input.stainMs?input.stainMs:uint64_t(input.seconds*1000+.5),amount_):-1;
    // Only hide chest in close crouch/air states, never normal standing.
    hideChest_=(input.legacyCrouch?state_.legacy.chestHidden:
        (input.chestClearance&&(input.crouch||(!input.grounded&&!input.swim))&&input.head.z-input.root.z<45.f))
        ||(input.ladder&&input.ladderClearance);
    updateCrouchVisual(visual_,processed,false,&input);
    if(visual_.active){
        hideChest_=false;
        if(visual_.backset>0.f&&visual_.legs>0.f)
            shiftedLegPalette(palette_,legPalette_,body_[selected_].rig,visual_,processed.forward,processed.scale);
    }
    if(input.fix24&&input.ladder)hideChest_=false;
    if(input.showChestInAir&&!input.grounded&&!input.ladder)hideChest_=false;
    hideArms_=!input.showArms;
}
void NativeBody::draw(IDirect3DDevice9* device,int eye,const Input& input,bool sceneDepth,
        const VrHandMatrix4& vp,const Vector& eyeOrigin,const Vector& light,float exposure,IDirect3DBaseTexture9* cube){
    if(eye==1&&!(input.tracking22&&input.valid&&sceneDepth&&gpuReady_&&poseReady_&&!failed_&&selected_==slot(input)&&serial_==input.serial)){
        serial_=input.serial;poseReady_=false;
        if(!sceneDepth){if(!depthWarned_){Game::logMsg("HEVR native: matching scene eye depth unavailable; body skipped");depthWarned_=true;}state_={};return;}
        if(!input.valid||!gpuReady_||failed_||selected_!=slot(input)){state_={};return;}
        light_=light;exposure_=exposure;
        solve(input);
        if(!poseReady_)return;
    }
    if(!sceneDepth||eye<1||eye>2||!poseReady_||failed_||serial_!=input.serial||selected_<0)return;
    struct ResetCoat { ~ResetCoat(){stainMap=nullptr;stainAmount=0;surface={};bodyOpacity=1.f;} } resetCoat;
    stainMap=coatType_>=0?stains_[coatType_]:nullptr;stainAmount=amount_;
    auto& b=body_[selected_];std::string error;
    for(size_t k=0;k<b.parts.size();++k){
        if((hideChest_&&b.parts[k].chest)||(hideArms_&&(b.parts[k].arm||(visual_.active&&b.parts[k].region==CrouchRegion::Arms))))continue;
        // Material extension retained but disabled for movement validation.
        surface=bodyMaterialEffects?b.parts[k].finish:Surface{};
        if(visual_.active)bodyOpacity=crouchOpacity(visual_,b.parts[k].region);
        else bodyOpacity=1.f;
        if(bodyOpacity<=0.f)continue;
        const auto& drawPalette=visual_.active&&visual_.backset>0.f&&b.parts[k].region==CrouchRegion::Legs?legPalette_:palette_;
        if(!renderer_.Draw(device,int(k),b.parts[k].mesh,drawPalette,VrHandMath::Identity(),vp,
                VrHandDrawPass::WorldDepth,light_,eyeOrigin,exposure_,bodyMaterialEffects?cube:nullptr,error)){
            Game::logMsg("HEVR native: draw failed, disabled this session: %s",error.c_str());failed_=true;poseReady_=false;return;}
    }
    if(eye==2&&++pairs_<=3)Game::logMsg("HEVR native: stereo pair %llu model %s pose bones %zu foot residual %.2f/%.2f HU wrist residual %.2f/%.2f HU",
        static_cast<unsigned long long>(serial_),b.model.c_str(),palette_.size(),state_.footError[0],state_.footError[1],state_.wristError[0],state_.wristError[1]);
}
const Body* NativeBody::modelFor(const Input& input){
    if(failed_||!input.valid||!prepare(input))return nullptr;
    return &body_[selected_];
}
bool NativeBody::bonesFor(const Input& input,std::vector<VrHandMatrixRows3x4>& bones){
    if(failed_||!input.valid||selected_!=slot(input))return false;
    serial_=input.serial;poseReady_=false;
    solve(input);
    if(!poseReady_)return false;
    const auto& b=body_[selected_];
    gameBones(b.rig,foldRoot_[selected_],palette_,legPalette_,visual_,hideChest_,hideArms_,bones);
    return true;
}
}
