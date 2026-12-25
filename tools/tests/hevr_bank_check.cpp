#include "hevr_bank.h"
#include <iostream>
#include <sstream>
int main(int argc,char** argv){
    if(argc!=2)return 2;
    std::ifstream input(argv[1],std::ios::binary);
    constexpr int size=14889*4;
    for(int model=0;model<3;++model){
        std::string bytes(size,0);
        if(!input.read(bytes.data(),size)){std::cerr<<"Missing or truncated bank\n";return 1;}
        if(model==2&&bytes.find_first_not_of(char(0))==std::string::npos){
            std::cout<<"MP HEV backup absent, legacy fallback only for this model\n";continue;
        }
        std::istringstream file(bytes);
        hevr::Bank b;
        if(!b.load(file,model)){std::cerr<<"Bank rejected for model "<<model<<"\n";return 1;}
        for(size_t id=0;id<b.clips.size();++id){
            auto& c=b.clips[id];
            for(int i=1;i<=32;i++)for(int k=1;k<4;k++){
                hevr::Bank::Frame v{};
                for(int j=0;j<25;j++)v[j]=c.keys[i-1][j]+k*.25f*(c.keys[i][j]-c.keys[i-1][j]);
                hevr::AnimatedLegs a;
                if(!b.decode(v,a)){std::cerr<<"Unstable blend model "<<model<<" clip "<<id<<" frame "<<i<<"\n";return 1;}
            }
        }
        std::cout<<"Model "<<model<<" passed 18 clips. Landing "<<(b.recovery?"procedural":"Source")<<"\n";
    }
    if(input.peek()!=EOF){std::cerr<<"Trailing data\n";return 1;}
    return 0;
}
