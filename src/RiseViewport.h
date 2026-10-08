#pragma once
#include "CameraMath.h"
#include <algorithm>
#include <cstddef>
namespace RiseCamera {
// Build 9575745: viewport copied through +150 at 292780, world matrix +60.
struct alignas(16) Viewport {float parameters[24]{};CameraMath::Matrix world;unsigned char tail[0xc0]{};};
static_assert(offsetof(Viewport,world)==0x60 && sizeof(Viewport)==0x160);
inline bool Perspective(const Viewport& v) {
    auto p=v.parameters;
    if(!std::isfinite(p[12]) || p[12]<=.1f || p[12]>=3.1f || !std::isfinite(p[13]) || p[13]<=.1f || p[13]>=8.f ||
       !std::isfinite(p[8]) || !std::isfinite(p[9]) || p[8]<=0 || p[9]<=1000.f)return false;
    for(float x:v.world.m)if(!std::isfinite(x))return false;
    return std::abs(v.world.m[15]-1.f)<.01f;
}
inline CameraMath::Matrix TrackWorld(CameraMath::Matrix world,const Transport::Pose& reference,const Transport::Tracking& tracking,float unitsPerMetre) {
    // RenderViewport is right/up/forward; HeadWorld uses right/down/forward.
    for(int i=4;i<7;i++)world.m[i]=-world.m[i];
    world=CameraMath::HeadWorld(world,reference,tracking.head,unitsPerMetre);
    for(int i=4;i<7;i++)world.m[i]=-world.m[i];
    return world;
}
inline bool Track(Viewport& v,const Transport::Pose& reference,const Transport::Tracking& tracking,float unitsPerMetre) {
    float x=0,y=0;
    for(auto& e:tracking.eyes) {
        x=std::max(x,std::max(std::abs(std::tan(e.left)),std::abs(std::tan(e.right))));
        y=std::max(y,std::max(std::abs(std::tan(e.up)),std::abs(std::tan(e.down))));
    }
    if(!std::isfinite(x) || !std::isfinite(y) || x<=0 || y<=0)return false;
    v.world=TrackWorld(v.world,reference,tracking,unitsPerMetre);
    // Both native projection variants and their culling frustum use this FOV.
    v.parameters[12]=v.parameters[14]=2*std::atan(y);v.parameters[13]=v.parameters[15]=x/y;
    return true;
}
}
