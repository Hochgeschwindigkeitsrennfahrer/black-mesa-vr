#pragma once
#include <cstdio>
#include <cstdarg>
struct Game {
    static void logMsg(const char* fmt,...){va_list v;va_start(v,fmt);std::vprintf(fmt,v);va_end(v);std::puts("");}
};
