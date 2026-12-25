#pragma once
#include <string>
namespace bmvr {
inline std::string VrFilePath(const char* leaf){return leaf;}
inline std::wstring mockGameDir;
inline std::wstring StockGameDirPath(){return mockGameDir;}
}
