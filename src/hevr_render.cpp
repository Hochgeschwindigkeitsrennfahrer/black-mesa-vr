#include "hevr_render.h"
#include "hevr_material.h"
#include "bmvr_gamefiles.h"
#include "bmvr_flags.h"
#include "game.h"
#include "vr_hand_math.h"
#include <filesystem>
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
bool NativeBody::load(bool suit){
    int i=suit?1:0;if(status_[i])return status_[i]>0;
    status_[i]=-1;
    try{
        StockFiles files;if(!files.open()){Game::logMsg("HEVR native: stock VPKs unavailable");return false;}
        const Fetch fetch=[&](const std::string& p,Bytes& b){return files.get(p,b);};
        const char* models[2]={suit?"models/humans/hev_gordon":"models/player/mp_scientist",suit?"models/player/mp_scientist_hev":nullptr};
        for(auto name:models){
            if(!name)continue;
            Bytes mdl,vvd,vtx;Body b;std::string err;
            if(!files.get(std::string(name)+".mdl",mdl)||!files.get(std::string(name)+".vvd",vvd)||!files.get(std::string(name)+".dx90.vtx",vtx)){
                Game::logMsg("HEVR native: %s files unavailable",name);continue;}
            if(!parseStudio(mdl,vvd,vtx,b,err)){Game::logMsg("HEVR native: %s rejected: %s",name,err.c_str());continue;}
            // Resolve every visible material. No untextured white body on
            // failure; a failed preferred model may fall back to MP HEV.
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
                            if(decodeVtf(vtf,bmp,err))break;
                        }catch(const std::exception& e){err=e.what();}
                    }
                    if(bmp.empty()){Game::logMsg("HEVR native: %s material %s rejected: %s",name,part.material.c_str(),err.c_str());ok=false;break;}
                    it=cache.emplace(part.material,std::move(bmp)).first;
                }
                mesh.baseColorTextureBytes=it->second;
                mesh.sourcePath=std::string("hevr_native:")+name+":"+std::to_string(k);
                mesh.fallbackColorArgb=0xffffffffu;
            }
            if(!ok)continue;
            b.model=name;Game::logMsg("HEVR native: model %s, %zu batches, %zu bones, %zu multi-weight vertices",name,b.parts.size(),b.rig.bind.size(),b.multi);
            body_[i]=std::move(b);status_[i]=1;return true;
        }
    }catch(const std::exception& e){Game::logMsg("HEVR native: model load failed: %s",e.what());}
    return false;
}
void NativeBody::deviceLost(){
    renderer_.OnDeviceLost();gpuReady_=poseReady_=false;selected_=-1;state_={};
}
void NativeBody::warmup(IDirect3DDevice9* device,const Input& input){
    if(failed_||!input.valid)return;
    const int sel=input.suit?1:0;if(!load(input.suit)){state_={};gpuReady_=false;return;}
    if(selected_!=sel){selected_=sel;state_={};gpuReady_=false;}
    if(gpuReady_)return;
    std::string error;auto& b=body_[sel];
    for(size_t k=0;k<b.parts.size();++k)if(!renderer_.EnsureHandMesh(device,int(k),b.parts[k].mesh,error)){
        if(!failed_)Game::logMsg("HEVR native: GPU upload failed, disabled this session: %s",error.c_str());
        failed_=true;return;
    }
    gpuReady_=true;Game::logMsg("HEVR native: GPU mesh ready");
}
void NativeBody::draw(IDirect3DDevice9* device,int eye,const Input& input,bool sceneDepth,
        const VrHandMatrix4& vp,const Vector& eyeOrigin,const Vector& light,float exposure){
    if(eye==1){
        serial_=input.serial;poseReady_=false;
        if(!sceneDepth){if(!depthWarned_){Game::logMsg("HEVR native: matching scene eye depth unavailable; body skipped");depthWarned_=true;}state_={};return;}
        if(!input.valid||!gpuReady_||failed_||selected_!=(input.suit?1:0)){state_={};return;}
        try{
            poseReady_=pose(input,body_[selected_].rig,state_,palette_);
        }catch(const std::exception& e){Game::logMsg("HEVR native: pose failed: %s",e.what());failed_=true;return;}
        if(!poseReady_){state_={};return;}
        light_=light;exposure_=exposure;
        // Only hide chest in close crouch/air states, never normal standing.
        hideChest_=(input.crouch||!input.grounded)&&input.head.z-input.root.z<45.f;
    }
    if(!sceneDepth||eye<1||eye>2||!poseReady_||failed_||serial_!=input.serial||selected_<0)return;
    auto& b=body_[selected_];std::string error;
    for(size_t k=0;k<b.parts.size();++k){
        if(hideChest_&&b.parts[k].chest)continue;
        if(!renderer_.Draw(device,int(k),b.parts[k].mesh,palette_,VrHandMath::Identity(),vp,
                VrHandDrawPass::WorldDepth,light_,eyeOrigin,exposure_,nullptr,error)){
            Game::logMsg("HEVR native: draw failed, disabled this session: %s",error.c_str());failed_=true;poseReady_=false;return;}
    }
    if(eye==2&&++pairs_<=3)Game::logMsg("HEVR native: stereo pair %llu model %s pose bones %zu foot residual %.2f/%.2f HU wrist residual %.2f/%.2f HU",
        static_cast<unsigned long long>(serial_),b.model.c_str(),palette_.size(),state_.footError[0],state_.footError[1],state_.wristError[0],state_.wristError[1]);
}
}
