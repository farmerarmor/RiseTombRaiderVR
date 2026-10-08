#pragma once
#include "RiseViewport.h"
namespace RiseCamera {
struct TemporalSample {Transport::Tracking tracking{};Transport::Pose reference{};};
// Native renderers can retain either a game camera or an already tracked
// camera as their "previous viewport". Preserve the actual rendered camera
// instead of applying the previous headset transform to that ambiguous input.
struct RenderedViews {
    CameraMath::Matrix world[2],projection[2];unsigned eyes{};
};
struct PreviousSample {TemporalSample sample;bool reset;RenderedViews rendered;};
// Serialized by EngineCamera's camera mutex. A mailbox pose is not a rendered
// pose: advance history only after a complete, coherent tracked stereo pair.
class TemporalHistory {
    TemporalSample previous{};RenderedViews rendered{};uint64_t completedFrame{};bool valid{};
public:
    PreviousSample Select(uint64_t frame,const TemporalSample& current) const {
        return valid && completedFrame==frame?PreviousSample{previous,false,rendered}:PreviousSample{current,true,{}};
    }
    void Complete(uint64_t frame,const Transport::RenderInfo& pair,const Transport::Pose& reference,const RenderedViews& views={}) {
        valid=pair.mode==1 && pair.eyeMask==3 && pair.tracking.valid;
        completedFrame=frame;previous={pair.tracking,reference};rendered=views;
    }
    void Reset(){valid=false;}
};
inline bool RigidWorld(const CameraMath::Matrix& world) {
    for(float v:world.m)if(!std::isfinite(v))return false;
    if(std::abs(world.m[15]-1.f)>.01f)return false;
    for(unsigned row=0;row<3;row++)for(unsigned other=0;other<3;other++) {
        float dot=0;for(unsigned col=0;col<3;col++)dot+=world.m[row*4+col]*world.m[other*4+col];
        if(std::abs(dot-(row==other?1.f:0.f))>.01f)return false;
    }
    return true;
}
// Match the native velocity convention: unjittered alternate previous VP,
// and previous eye view with CURRENT clip-space jitter for the stereo VP.
// Eye pose/frustum and world come from the same completed rendered pair.
inline bool RenderedPreviousMatrices(const PreviousSample& previous,unsigned eye,
                                     const CameraMath::Matrix& currentProjection,float scale,
                                     CameraMath::Matrix& unjittered,CameraMath::Matrix& stereo) {
    if(eye>1 || previous.reset || !(previous.rendered.eyes&(1u<<eye)) ||
       !RigidWorld(previous.rendered.world[eye]))return false;
    auto projection=previous.rendered.projection[eye];projection.m[8]=projection.m[9]=0;
    auto view=CameraMath::InverseRigid(previous.rendered.world[eye]);
    unjittered=CameraMath::Multiply(view,CameraMath::EyeProjection(projection,previous.sample.tracking,eye,scale));
    stereo=CameraMath::Multiply(view,CameraMath::EyeProjection(currentProjection,previous.sample.tracking,eye,scale));
    return true;
}
inline bool PreviousEyeViewProjection(const CameraMath::Matrix& nativeWorld,const CameraMath::Matrix& nativeVP,
                                     const TemporalSample& sample,unsigned eye,float scale,CameraMath::Matrix& result) {
    if(!RigidWorld(nativeWorld))return false;
    // Build 9575745 stores inverse(previous viewport world) * UNJITTERED
    // alternate projection at scene+5f0. Recover only its native depth range;
    // replace its view/FOV with the previous rendered XR pose and SAME eye.
    // Double accumulation limits cancellation at Rise's large world positions.
    CameraMath::Matrix depth;
    double z=0,w=0,offset=nativeVP.m[14];
    for(unsigned k=0;k<3;k++) {
        z+=double(nativeWorld.m[8+k])*nativeVP.m[k*4+2];
        w+=double(nativeWorld.m[8+k])*nativeVP.m[k*4+3];
        offset+=double(nativeWorld.m[12+k])*nativeVP.m[k*4+2];
    }
    if(!std::isfinite(z)||!std::isfinite(offset)||std::abs(w-1)>.01||offset>=0)return false;
    depth.m[10]=float(z);depth.m[11]=1;depth.m[14]=float(offset);
    auto world=TrackWorld(nativeWorld,sample.reference,sample.tracking,scale);
    result=CameraMath::Multiply(CameraMath::InverseRigid(world),CameraMath::EyeProjection(depth,sample.tracking,eye,scale));
    return true;
}
}
