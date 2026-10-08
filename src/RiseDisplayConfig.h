#pragma once
#include "DisplaySettings.h"
#include <cmath>
#include <cstring>
#include <initializer_list>
#include <dxgi.h>
namespace HeadsetDisplay {
inline uint32_t Refresh(const Settings& s,uint32_t fallback) {
    return std::isfinite(s.refreshHz) && s.refreshHz>=20 && s.refreshHz<=1000 ? uint32_t(std::lround(s.refreshHz)) : fallback;
}
inline void Apply(unsigned char* config,const Settings& s) {
    if(!config || !Valid(s) || !*reinterpret_cast<const uint32_t*>(config+0x98))return;
    // C86530: fullscreen dimensions +10/+14, window dimensions +18/+1c,
    // active dimensions +28/+2c and integer display frequency +30.
    for(auto offset:{0x10,0x18,0x28}) {
        memcpy(config+offset,&s.width,4);memcpy(config+offset+4,&s.height,4);
    }
    auto frequency=Refresh(s,*reinterpret_cast<uint32_t*>(config+0x30));memcpy(config+0x30,&frequency,4);
    if(config[0x8c] && *reinterpret_cast<const uint32_t*>(config+0x98)==2) {
        // NxSwapChainImpl::CalculateRect (CB2E20) consumes +24 as the
        // logical aspect before its 5:4 minimum clamp. Tall eye textures have
        // non-square logical pixels: preserve the game's 16:9 canvas while
        // filling the complete runtime-sized resource, including screen mode.
        float logicalAspect=16.f/9.f;memcpy(config+0x24,&logicalAspect,4);
    }
}
inline bool RestoreDx12Stereo(unsigned char* output,const unsigned char* requested,const Settings& s) {
    if(!output || !requested || !Valid(s) || !requested[0x8c] || requested[1] ||
       *reinterpret_cast<const uint32_t*>(requested+0x98)!=2)return false;
    // Native settings target physical 3D displays. Our DX12 swapchain bridge
    // supplies the two-slice render targets without a stereo desktop monitor.
    bool restored=*reinterpret_cast<const uint32_t*>(output+0x98)!=2;
    uint32_t stereo=2;memcpy(output+0x98,&stereo,4);Apply(output,s);return restored;
}
inline DXGI_MODE_DESC VirtualMode(const Settings& s,DXGI_FORMAT format,const DXGI_MODE_DESC* fallback=nullptr) {
    DXGI_MODE_DESC mode=fallback?*fallback:DXGI_MODE_DESC{};
    mode.Width=s.width;mode.Height=s.height;mode.Format=format;
    mode.ScanlineOrdering=DXGI_MODE_SCANLINE_ORDER_PROGRESSIVE;mode.Scaling=DXGI_MODE_SCALING_UNSPECIFIED;
    if(std::isfinite(s.refreshHz) && s.refreshHz>=20 && s.refreshHz<=1000)mode.RefreshRate={uint32_t(std::lround(s.refreshHz*1000)),1000};
    else if(!mode.RefreshRate.Numerator || !mode.RefreshRate.Denominator)mode.RefreshRate={60,1};
    return mode;
}
}
