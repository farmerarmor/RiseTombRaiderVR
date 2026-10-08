#pragma once
#include <windows.h>
#include <cstdint>
#include <cwchar>
namespace Transport {
inline constexpr uint32_t Magic=0x52565254, Version=5;
struct Quaternion {float x,y,z,w;};
struct Vector {float x,y,z;};
struct Pose {Quaternion orientation;Vector position;};
struct Eye {Pose pose;float left,right,up,down;};
struct Controller {Pose aim;uint32_t valid;};
struct Gamepad {
    uint32_t valid;
    uint16_t buttons;uint8_t leftTrigger,rightTrigger;
    int16_t leftX,leftY,rightX,rightY;
};
static_assert(sizeof(Gamepad)==16);
struct alignas(8) Tracking {
    uint64_t id,tick;
    Pose head;
    Eye eyes[2];
    uint32_t valid;
    Controller rightController;
    Gamepad gamepad;
};
struct RenderInfo {Tracking tracking;uint32_t mode,eyeMask;};
static_assert(sizeof(Tracking)==184 && sizeof(RenderInfo)==192);
// Identical ABI in game and companion. DX11 uses a keyed mutex; DX12 uses
// CPU publication ownership plus GPU fences. generation publishes resources.
struct alignas(8) Header {
    uint32_t magic,version,pid,reserved;
    volatile LONG generation;
    uint32_t width,height,format;
    uint64_t sharedHandle;
    LUID adapter;
    uint64_t frameId;
    uint32_t swapEyes;volatile LONG cameraHistoryStatus; // Former reserved2; optional display-only state.
    volatile LONG trackingLock;
    volatile LONG depthStatus; // Former reserved3; optional display-only state.
    Tracking tracking;
    RenderInfo rendered;
    // DX12 uses NT handles and two shared GPU fences. pairState protects the
    // CPU metadata; ready/done fences protect the texture on both GPU queues.
    uint32_t transportKind; // 0 = DX11 keyed mutex, 1 = DX12 NT texture/fences.
    volatile LONG pairState; // 0 free, 1 published, 2 consumer, 3 producer.
    uint64_t readyHandle,doneHandle,fenceValue;
};
static_assert(sizeof(Header)==480);
// Bit 0: rendered-camera history enabled. Remaining bits: transition serial.
// Kept in a formerly reserved word; independent of pair/tracking ownership.
inline void WriteCameraHistoryStatus(Header* h,uint32_t status) {
    if(h)InterlockedExchange(&h->cameraHistoryStatus,LONG(status));
}
inline uint32_t ReadCameraHistoryStatus(Header* h) {
    return h?uint32_t(InterlockedCompareExchange(&h->cameraHistoryStatus,0,0)):0;
}
inline void WriteDepthStatus(Header* h,uint32_t status) {
    if(h)InterlockedExchange(&h->depthStatus,LONG(status));
}
inline uint32_t ReadDepthStatus(Header* h) {
    return h?uint32_t(InterlockedCompareExchange(&h->depthStatus,0,0)):0;
}
inline bool ReadTracking(Header* h,Tracking& result) {
    if(!h || InterlockedCompareExchange(&h->trackingLock,1,0))return false;
    result=h->tracking;InterlockedExchange(&h->trackingLock,0);return true;
}
inline void WriteTracking(Header* h,const Tracking& value) {
    if(!h || InterlockedCompareExchange(&h->trackingLock,1,0))return;
    h->tracking=value;InterlockedExchange(&h->trackingLock,0);
}
// A contended nonblocking mailbox read is not loss of tracking. Preserve the
// last sample briefly, but honour newly received invalid data and sample age.
struct TrackingReader {
    Tracking latest{};
    uint64_t reused{},rejected{};
    bool Read(Header* h,Tracking& result,uint64_t now) {
        if(!h){latest={};++rejected;return false;}
        Tracking incoming{};
        if(ReadTracking(h,incoming))latest=incoming;
        else ++reused;
        if(!latest.valid || !latest.tick || now<latest.tick || now-latest.tick>=250){++rejected;return false;}
        result=latest;return true;
    }
};
inline void Name(wchar_t (&name)[96],DWORD pid) {swprintf_s(name,L"Local\\RiseTombRaiderVR-%lu",pid);}
inline void FrameEventName(wchar_t (&name)[96],DWORD pid) {swprintf_s(name,L"Local\\RiseTombRaiderVR-frame-%lu",pid);}
}
