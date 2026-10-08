#include "DlssStereo.h"
#include "DlssEyeSlots.h"
#include <windows.h>
#include <MinHook.h>
#include <atomic>
#include <cstdio>
#include <cstring>
namespace DlssStereo {
namespace {
using Ensure=void(*)(void*,void*,unsigned,unsigned,unsigned,unsigned,bool,unsigned);
using Create=bool(*)(void*,void*,unsigned,unsigned,unsigned,unsigned,bool,unsigned);
using Evaluate=void(*)(void*,void*,void*,void*,void*,void*,void*,unsigned,unsigned,float,float,bool);
using EvaluateDx12=void(*)(void*,void*,void*,void*,void*,void*,void*,unsigned,unsigned,float,float,bool,unsigned);
using EyeQuery=int(*)();
Ensure originalEnsure{};Create originalCreate{};Evaluate originalEvaluate{};
EvaluateDx12 originalEvaluateDx12{};
uintptr_t executableBase{};
std::atomic<EyeQuery> eyeQuery{};
std::atomic<EyeQuery> temporalQuery{};
int previousMode[2]={-1,-1};
struct Lock {
    CRITICAL_SECTION* section;
    explicit Lock(void* self):section(reinterpret_cast<CRITICAL_SECTION*>(static_cast<unsigned char*>(self)+0x70)) {EnterCriticalSection(section);}
    ~Lock(){LeaveCriticalSection(section);}
};
int CurrentEye() {
    auto query=eyeQuery.load();
    if(!query) {
        // The AMD bridge owns the native draw scope. It may not be loaded
        // yet during initial mono DLSS setup, so resolve lazily without loading it.
        auto bridge=GetModuleHandleW(L"atidxx64.dll");
        if(bridge)query=reinterpret_cast<EyeQuery>(GetProcAddress(bridge,"RiseStereoEye"));
        if(query)eyeQuery.store(query);
    }
    return query?query():-1;
}
bool SingleGpuDx12(void* self,unsigned index,int eye) {
    if(!Dx12(self) || index!=0 || eye<0 || eye>1)return false;
    // This is the same native renderer/GPU-count query used by feature
    // creation. An eye must never become a second GPU-node index.
    using Renderer=void*(*)();
    using Count=unsigned(*)(void*);
    auto renderer=reinterpret_cast<Renderer>(executableBase+0xc5fd60)();
    return renderer && reinterpret_cast<Count>((*static_cast<void***>(renderer))[0xc0/sizeof(void*)])(renderer)==1;
}
int TemporalState() {
    auto query=temporalQuery.load();
    if(!query) {
        auto bridge=GetModuleHandleW(L"atidxx64.dll");
        if(bridge)query=reinterpret_cast<EyeQuery>(GetProcAddress(bridge,"RiseTemporalState"));
        if(query)temporalQuery.store(query);
    }
    return query?query():-1;
}

void EnsureHook(void* self,void* context,unsigned width,unsigned height,unsigned outputWidth,unsigned outputHeight,bool hdr,unsigned index) {
    if(Dx12(self)) {
        int eye=CurrentEye();Lock lock(self);
        Dx12HistorySelection selected(self,eye==1 && SingleGpuDx12(self,index,eye));
        originalEnsure(self,context,width,height,outputWidth,outputHeight,hdr,index);
        return;
    }
    originalEnsure(self,context,width,height,outputWidth,outputHeight,hdr,ContextIndex(Dx12(self),index,CurrentEye()));
}
bool CreateHook(void* self,void* context,unsigned width,unsigned height,unsigned outputWidth,unsigned outputHeight,bool hdr,unsigned index) {
    Lock lock(self);bool result;
    {
        HandleSelection selected(self,index);
        result=originalCreate(self,context,width,height,outputWidth,outputHeight,hdr,index);
    }
    return result;
}
void EvaluateDx12Hook(void* self,void* context,void* color,void* output,void* depth,void* velocity,void* exposure,unsigned width,unsigned height,float jitterX,float jitterY,bool reset,unsigned index) {
    int eye=CurrentEye();Lock lock(self);
    const bool independent=SingleGpuDx12(self,index,eye);
    Dx12HistorySelection selected(self,independent && eye==1);
    if(independent) {
        int temporal=TemporalState();
        if(temporal>=0) {
            int mode=temporal&1;
            if(previousMode[eye]!=mode || (temporal&2)){reset=true;}
            previousMode[eye]=mode;
        }
    }

    // The native indexed routine still receives GPU zero, its original
    // command list, resources, dimensions and jitter. No DX11 timing calls.
    originalEvaluateDx12(self,context,color,output,depth,velocity,exposure,width,height,jitterX,jitterY,reset,index);
}
void EvaluateHook(void* self,void* context,void* color,void* output,void* depth,void* velocity,void* exposure,unsigned width,unsigned height,float jitterX,float jitterY,bool reset) {
    int eye=CurrentEye();
    // Both eyes keep their native textures, jitter and dimensions.
    // Only feature ownership changes; NGX parameters remain serialized by the
    // engine's recursive critical section, also covering the handle exchange.
    Lock lock(self);HandleSelection selected(self,eye==1?1:0);
    if(eye>=0 && eye<2) {
        auto temporal=TemporalState();
        if(temporal>=0) {
            auto mode=temporal&1;
            if(previousMode[eye]!=mode || (temporal&2)){reset=true;}
            previousMode[eye]=mode;
        }
    }

    originalEvaluate(self,context,color,output,depth,velocity,exposure,width,height,jitterX,jitterY,reset);
}
}
// The executable probe replaces only the eye query; native feature/context
// routines still execute from the mapped supported game image.
#ifdef RISE_DLSS_PROBE
void SetProbeEyeQuery(int(*query)()){eyeQuery.store(query);}
void SetProbeTemporalQuery(int(*query)()){temporalQuery.store(query);}
#endif
bool Install(void* executable,void(*log)(const char*)) {
    auto base=static_cast<unsigned char*>(executable);
    if(!base)return false;
    auto dos=reinterpret_cast<IMAGE_DOS_HEADER*>(base);
    if(dos->e_magic!=IMAGE_DOS_SIGNATURE)return false;
    auto nt=reinterpret_cast<IMAGE_NT_HEADERS64*>(base+dos->e_lfanew);
    if(nt->Signature!=IMAGE_NT_SIGNATURE || nt->FileHeader.Machine!=IMAGE_FILE_MACHINE_AMD64 || nt->FileHeader.TimeDateStamp!=0x632d2d99 || nt->OptionalHeader.SizeOfImage!=0x37f0000)return false;
    const unsigned char ensurePrefix[]={0x44,0x89,0x4c,0x24,0x20,0x44,0x89,0x44,0x24,0x18,0x48,0x89,0x54,0x24,0x10};
    const unsigned char createPrefix[]={0x48,0x8b,0xc4,0x48,0x89,0x78,0x20,0x41,0x54,0x41,0x56,0x41,0x57,0x48,0x83,0xec,0x50};
    const unsigned char evaluatePrefix[]={0x48,0x89,0x5c,0x24,0x08,0x48,0x89,0x6c,0x24,0x10,0x48,0x89,0x74,0x24,0x18};
    const unsigned char stereoGate[]={0x39,0x65,0x18,0x74,0x24,0x44,0x89,0x65,0x10};
    const unsigned char indexedHandle[]={0x48,0x8b,0x54,0xd6,0x28};
    const unsigned char gpuCount[]={0xff,0x92,0xc0,0,0,0};
    if(memcmp(base+0xcb592f,indexedHandle,sizeof(indexedHandle)) ||
       memcmp(base+0xcb5a54,gpuCount,sizeof(gpuCount)))return false;
    struct Hook {unsigned rva;void* detour;void** original;const unsigned char* prefix;size_t size;};
    Hook hooks[]={
        {0xcb7140,reinterpret_cast<void*>(&EnsureHook),reinterpret_cast<void**>(&originalEnsure),ensurePrefix,sizeof(ensurePrefix)},
        {0xcb59c0,reinterpret_cast<void*>(&CreateHook),reinterpret_cast<void**>(&originalCreate),createPrefix,sizeof(createPrefix)},
        {0xcb5700,reinterpret_cast<void*>(&EvaluateHook),reinterpret_cast<void**>(&originalEvaluate),evaluatePrefix,sizeof(evaluatePrefix)},
        {0xcb5860,reinterpret_cast<void*>(&EvaluateDx12Hook),reinterpret_cast<void**>(&originalEvaluateDx12),evaluatePrefix,sizeof(evaluatePrefix)}};
    // Keep real NVIDIA identity and NGX hardware capability checks intact.
    // Only the explicit stereo-mode rejection is removed, after all four
    // history hooks have been validated and enabled. No on-disk EXE edits.
    if(memcmp(base+0xc86918,stereoGate,sizeof(stereoGate)))return false;
    for(auto& h:hooks)if(memcmp(base+h.rva,h.prefix,h.size))return false;
    unsigned created=0;executableBase=reinterpret_cast<uintptr_t>(base);
    for(auto& h:hooks){if(MH_CreateHook(base+h.rva,h.detour,h.original)!=MH_OK)break;++created;}
    bool enabled=created==4;
    if(enabled)for(auto& h:hooks)if(MH_QueueEnableHook(base+h.rva)!=MH_OK)enabled=false;
    if(enabled)enabled=MH_ApplyQueued()==MH_OK;
    DWORD previous{};
    if(enabled)enabled=VirtualProtect(base+0xc8691b,1,PAGE_EXECUTE_READWRITE,&previous)!=0;
    if(!enabled) {
        for(unsigned i=0;i<created;i++){MH_DisableHook(base+hooks[i].rva);MH_RemoveHook(base+hooks[i].rva);}
        if(log)log("[RiseDLSS] Stereo compatibility not enabled: native hooks or memory protection failed\n");
        return false;
    }
    base[0xc8691b]=0xeb;FlushInstructionCache(GetCurrentProcess(),base+0xc8691b,1);
    DWORD unused{};VirtualProtect(base+0xc8691b,1,previous,&unused);
    if(log)log("[RiseDLSS] Stereo compatibility enabled: DX11 histories and DX12 single-GPU eye histories; native GPU masks/hardware checks preserved\n");
    return true;
}

}
