#pragma once
#include <cstdint>
namespace GpuCompatibility {
// Return addresses of the exact build's HD3D/3D Vision selection queries.
// GPU identification and all other vendor queries keep their original result.
inline constexpr uint32_t stereoQueries[]={
    0xc6ddb3,0xc6de1f,0xc81d14,0xc826b7,0xc826e8,
    0xc82f83,0xc9a8d5,0xcb3c2c,0xcb3c82
};
inline bool IsStereoQuery(uintptr_t rva) {
    for(auto site:stereoQueries)if(rva==site)return true;
    return false;
}
inline int RouteVendor(int actual,uintptr_t callerRva) {
    return IsStereoQuery(callerRva)?1:actual; // Native GPU class 1 = AMD HD3D.
}
}
