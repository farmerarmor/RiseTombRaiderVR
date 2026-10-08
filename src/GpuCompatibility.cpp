#include "GpuCompatibility.h"
#include "GpuStereoRouting.h"
#include <windows.h>
#include <MinHook.h>
#include <intrin.h>
#include <cstring>
#include <cstdio>
namespace GpuCompatibility {
namespace {
uintptr_t imageBase{};
using Vendor=int(*)(void*);
using Getter=void*(*)();
Vendor originalVendor{};
Getter originalAmd{};
void(*writeLog)(const char*){};
volatile LONG loggedQueries{};
int VendorHook(void* gpu) {
    auto caller=reinterpret_cast<uintptr_t>(_ReturnAddress())-imageBase;
    int actual=originalVendor(gpu),result=RouteVendor(actual,caller);
    for(unsigned i=0;i<sizeof(stereoQueries)/sizeof(stereoQueries[0]);i++)if(caller==stereoQueries[i]) {
        LONG bit=1L<<i;
        if(!(InterlockedOr(&loggedQueries,bit)&bit) && writeLog) {
            char message[160];sprintf_s(message,"[RiseGPU] Stereo selection caller=%x physicalClass=%d -> HD3D class=%d\n",stereoQueries[i],actual,result);
            writeLog(message);
        }
        break;
    }
    return result;
}
void* AmdHook() {
    auto amd=originalAmd();
    // With the real NVIDIA identity, the game's adapter setup initializes
    // only its NVIDIA interface. Initialize our ADL bridge on first use.
    // The native method owns its retry/initialized state at +8.
    if(amd && !static_cast<unsigned char*>(amd)[8]) {
        auto table=*static_cast<void***>(amd);
        reinterpret_cast<bool(*)(void*)>(table[1])(amd);
        if(writeLog)writeLog("[RiseGPU] HD3D interface initialized with real GPU identity\n");
    }
    return amd;
}
bool NvidiaStereoHook(void* self) {
    auto bytes=static_cast<unsigned char*>(self);
    bytes[8]=1;bytes[9]=0;
    // Disable only the engine's legacy 3D Vision interface. NVAPI itself
    // remains available to NGX/DLSS and other NVIDIA features.
    if(writeLog)writeLog("[RiseGPU] Legacy 3D Vision disabled; NVIDIA API remains available\n");
    return false;
}
}
bool Install(void* executable,void(*log)(const char*)) {
    auto base=static_cast<unsigned char*>(executable);
    if(!base)return false;
    auto dos=reinterpret_cast<IMAGE_DOS_HEADER*>(base);
    if(dos->e_magic!=IMAGE_DOS_SIGNATURE)return false;
    auto nt=reinterpret_cast<IMAGE_NT_HEADERS64*>(base+dos->e_lfanew);
    if(nt->Signature!=IMAGE_NT_SIGNATURE || nt->FileHeader.Machine!=IMAGE_FILE_MACHINE_AMD64 ||
       nt->FileHeader.TimeDateStamp!=0x632d2d99 || nt->OptionalHeader.SizeOfImage!=0x37f0000)return false;
    const unsigned char vendorPrefix[]={0x48,0x83,0xec,0x28,0x48,0x8b,0x01,0xff,0x90,0x80,0,0,0,0x2d,0x02,0x10,0,0};
    const unsigned char amdPrefix[]={0x48,0x8b,0x05,0x69,0xc2,0x20,0x02,0x48,0x8b,0x40,0x58,0xc3};
    const unsigned char initPrefix[]={0x48,0x89,0x4c,0x24,0x08,0x53,0x48,0x83,0xec,0x20,0x48,0x8b,0xd9,0x80,0x79,0x08,0};
    const unsigned char nvPrefix[]={0x40,0x53,0x48,0x83,0xec,0x20,0x80,0x79,0x08,0,0x48,0x8b,0xd9};
    if(memcmp(base+0xc955d0,vendorPrefix,sizeof(vendorPrefix)) ||
       memcmp(base+0xc5fd00,amdPrefix,sizeof(amdPrefix)) ||
       memcmp(base+0xc7f4a0,initPrefix,sizeof(initPrefix)) ||
       memcmp(base+0xcac320,nvPrefix,sizeof(nvPrefix)))return false;
    for(auto site:stereoQueries) {
        // All listed calls are GPU class queries followed by cmp eax, 1/3.
        if(base[site-3]!=0xff || (base[site-2]&0xf8)!=0x50 || base[site-1]!=0x78 ||
           base[site]!=0x83 || base[site+1]!=0xf8 ||
           (base[site+2]!=1 && base[site+2]!=3))return false;
    }
    imageBase=reinterpret_cast<uintptr_t>(base);writeLog=log;
    struct Hook {unsigned rva;void* detour;void** original;};
    void* ignored{};
    Hook hooks[]={
        {0xc955d0,reinterpret_cast<void*>(&VendorHook),reinterpret_cast<void**>(&originalVendor)},
        {0xc5fd00,reinterpret_cast<void*>(&AmdHook),reinterpret_cast<void**>(&originalAmd)},
        {0xcac320,reinterpret_cast<void*>(&NvidiaStereoHook),&ignored}
    };
    unsigned created=0;
    for(auto& hook:hooks) {
        if(MH_CreateHook(base+hook.rva,hook.detour,hook.original)!=MH_OK)break;
        ++created;
    }
    if(created!=3) {
        for(unsigned i=0;i<created;i++)MH_RemoveHook(base+hooks[i].rva);
        return false;
    }
    bool queued=true;
    for(auto& hook:hooks)if(MH_QueueEnableHook(base+hook.rva)!=MH_OK)queued=false;
    if(!queued || MH_ApplyQueued()!=MH_OK) {
        for(auto& hook:hooks){MH_DisableHook(base+hook.rva);MH_RemoveHook(base+hook.rva);}
        return false;
    }
    if(log)log("[RiseGPU] Native stereo routing installed; real DXGI GPU identity, registry and NVAPI preserved\n");
    return true;
}
}
