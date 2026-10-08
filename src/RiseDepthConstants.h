#pragma once
#include "CameraMath.h"
namespace RiseCamera {
// Captured shaders use two paths: view lighting subtracts
// (StereoOffset.x*z + .y)*.z from X; world lighting subtracts half that
// numerator from U*z before DepthToWorld. Both use the centre-camera frame.
inline void UpdateStereoDepth(void* data,const CameraMath::Matrix& world,
                              const CameraMath::Matrix& projection) {
    auto bytes=static_cast<unsigned char*>(data);
    float ix=1/projection.m[0],iy=1/projection.m[5];
    float uv[4]={2*ix,-2*iy,-ix,(1-projection.m[9])*iy};
    float inverse[4]={1/uv[0],1/uv[1],0,0};
    CameraMath::Matrix rays;
    rays.m[0]=uv[0];rays.m[5]=uv[1];rays.m[8]=uv[2];rays.m[9]=uv[3];rays.m[10]=rays.m[15]=1;
    rays=CameraMath::Multiply(rays,world);
    float columns[12];
    for(unsigned col=0;col<3;col++)for(unsigned row=0;row<4;row++)columns[col*4+row]=rays.m[row*4+col];
    std::memcpy(bytes+0xf0,columns,sizeof(columns));
    std::memcpy(bytes+0x120,uv,sizeof(uv));
    std::memcpy(bytes+0x130,inverse,sizeof(inverse));
    // Keep .w, the native near plane, intact. ViewInv and tiled light data
    // remain in their original coordinate frame; .xy encode the eye offset.
    float stereo[3]={projection.m[8],projection.m[12],ix};
    std::memcpy(bytes+0x550,stereo,sizeof(stereo));
}
}
