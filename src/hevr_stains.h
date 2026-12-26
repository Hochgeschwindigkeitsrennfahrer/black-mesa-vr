#pragma once
#include <atomic>
#include <cstdint>
struct IDirect3DTexture9;
namespace hevr {
struct Surface {
    float tint[3]={0,0,0};
    float boost=0, exponent=16;
};
inline thread_local Surface surface;
inline thread_local float bodyOpacity=1.f;
inline constexpr bool bodyMaterialEffects=false;
struct Coating {
    std::atomic<uint64_t> stamp{0};
    void hit(int type,uint64_t ms){if(type>=0&&type<3)stamp.store(ms*4+type+1);}
    // Existing TakeDamage mask before the HUD groups acid with nerve gas.
    void damage(uint32_t bits,uint64_t ms){if(bits&0x100000u)hit(2,ms);}
    int read(uint64_t ms,float& strength)const{
        auto value=stamp.load(),when=value/4;
        strength=0;
        if(!value||ms<when||ms-when>=60000)return -1;
        strength=ms-when<=55000?1.f:float(60000-(ms-when))/5000.f;
        return int(value%4)-1;
    }
};
inline Coating coat;
inline thread_local IDirect3DTexture9* stainMap=nullptr;
inline thread_local float stainAmount=0;
}
