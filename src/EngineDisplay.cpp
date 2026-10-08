#include "DisplaySettings.h"
#include "RiseDisplayConfig.h"
#include <MinHook.h>
#include <mutex>
#include <string>
#include <atomic>
#include <cstdio>
namespace HeadsetDisplay {
namespace {
Settings settings{};
std::once_flag installOnce,queryOnce;
bool installed{};
using Validate=unsigned char*(*)(void*,unsigned char*,const unsigned char*);
Validate originalValidate{};
std::atomic<unsigned> logged{};
void Log(const char* line){FILE* f{};if(!fopen_s(&f,"RiseTombRaiderVR-display.log","a")){fprintf(f,"[%llu] %s\n",GetTickCount64(),line);fclose(f);}}
void Query() {
    // Same bounded x64 OpenXR settings query used by the 2013 mod. The
    // graphics process never creates a competing OpenXR session itself.
    wchar_t name[96];Name(name,GetCurrentProcessId());
    HANDLE mapping=CreateFileMappingW(INVALID_HANDLE_VALUE,nullptr,PAGE_READWRITE,0,sizeof(Settings),name);
    if(!mapping)return;
    auto* shared=static_cast<Settings*>(MapViewOfFile(mapping,FILE_MAP_ALL_ACCESS,0,0,sizeof(Settings)));
    if(!shared){CloseHandle(mapping);return;}
    wchar_t module[MAX_PATH]{};HMODULE self{};
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,reinterpret_cast<LPCWSTR>(&Query),&self);
    GetModuleFileNameW(self,module,MAX_PATH);auto slash=wcsrchr(module,L'\\');
    if(slash) {
        slash[1]=0;std::wstring dir=module,exe=dir+L"RiseTombRaiderVR\\RiseTombRaiderVRHost.exe";
        wchar_t cmd[1024];swprintf_s(cmd,L"\"%s\" --display-query %lu",exe.c_str(),GetCurrentProcessId());
        STARTUPINFOW si{};si.cb=sizeof(si);PROCESS_INFORMATION pi{};
        if(CreateProcessW(exe.c_str(),cmd,nullptr,nullptr,FALSE,CREATE_NO_WINDOW,nullptr,dir.c_str(),&si,&pi)) {
            DWORD wait=WaitForSingleObject(pi.hProcess,10000),code=1;
            if(wait==WAIT_OBJECT_0 && GetExitCodeProcess(pi.hProcess,&code) && code==0 && Valid(*shared))settings=*shared;
            if(wait==WAIT_TIMEOUT)TerminateProcess(pi.hProcess,1);
            CloseHandle(pi.hThread);CloseHandle(pi.hProcess);
        }
    }
    UnmapViewOfFile(shared);CloseHandle(mapping);
    char line[200];sprintf_s(line,"Headset settings valid=%d eye=%ux%u refresh=%.3f Hz (0=runtime frame timing)",Valid(settings),settings.width,settings.height,settings.refreshHz);Log(line);
}
unsigned char* ValidateHook(void* self,unsigned char* output,const unsigned char* input) {
    std::call_once(queryOnce,Query);
    alignas(16) unsigned char adjusted[0xb0];
    bool active=input && Valid(settings) && *reinterpret_cast<const uint32_t*>(input+0x98)!=0;
    if(active){
        memcpy(adjusted,input,sizeof(adjusted));
        // Keep the renderer's own settings in windowed/borderless stereo mode,
        // even if the launcher leaves the previous DX11 exclusive flag set.
        if(adjusted[0x8c] && *reinterpret_cast<uint32_t*>(adjusted+0x98)==2)adjusted[1]=0;
        Apply(adjusted,settings);input=adjusted;
    }
    auto result=originalValidate(self,output,input);
    if(active && result) {
        uint32_t nativeStereo=*reinterpret_cast<uint32_t*>(result+0x98);
        bool restored=RestoreDx12Stereo(result,input,settings);
        // Keep every render-target allocation source consistent, including
        // resize/graphics-menu paths, while retaining native DLSS validation.
        Apply(result,settings);
        if(logged.fetch_add(1)<8) {
            char line[360];sprintf_s(line,"Applied headset display eye=%ux%u refresh=%u stereo=%u DLSS=%u requestedDX12=%u nativeDX12=%u fullscreen=%u exclusive=%u nativeStereo=%u restoredDX12Stereo=%d logicalAspect=%.5f",settings.width,settings.height,*reinterpret_cast<uint32_t*>(result+0x30),*reinterpret_cast<uint32_t*>(result+0x98),*reinterpret_cast<uint32_t*>(result+0x90),unsigned(input[0x8c]),unsigned(result[0x8c]),unsigned(input[0]),unsigned(input[1]),nativeStereo,restored,*reinterpret_cast<float*>(result+0x24));Log(line);
        }
    }
    return result;
}
void InstallAt(unsigned char* base) {
    auto dos=reinterpret_cast<IMAGE_DOS_HEADER*>(base);auto nt=reinterpret_cast<IMAGE_NT_HEADERS64*>(base+dos->e_lfanew);
    if(nt->FileHeader.Machine!=IMAGE_FILE_MACHINE_AMD64 || nt->FileHeader.TimeDateStamp!=0x632d2d99 || nt->OptionalHeader.SizeOfImage!=0x37f0000)return;
    const unsigned char prefix[]={0x48,0x8b,0xc4,0x55,0x56,0x57,0x41,0x54,0x41,0x55,0x41,0x56,0x41,0x57};
    const unsigned char dimensions[]={0x8b,0x45,0xb0,0x89,0x44,0x24,0x28,0x8b,0x45,0xac,0x89,0x44,0x24,0x20,0x44,0x8b,0x4d,0xa8};
    const unsigned char stereoValidation[]={0x48,0x8d,0x4d,0x80,0x44,0x38,0x65,0x0c,0x74,0x22,0xe8,0x8c,0xcd,0xfd,0xff};
    const unsigned char aspectOverride[]={0xf3,0x41,0x0f,0x10,0x4f,0x24,0x0f,0x57,0xc0,0x0f,0x2e,0xc8,0x74,0x05,0xf3,0x0f,0x11,0x4e,0x10};
    if(memcmp(base+0xc86530,prefix,sizeof(prefix)) || memcmp(base+0xc86ac5,dimensions,sizeof(dimensions)) || memcmp(base+0xc86705,stereoValidation,sizeof(stereoValidation)) || memcmp(base+0xcb30e7,aspectOverride,sizeof(aspectOverride)))return;
    auto init=MH_Initialize();if(init!=MH_OK && init!=MH_ERROR_ALREADY_INITIALIZED)return;
    if(MH_CreateHook(base+0xc86530,&ValidateHook,reinterpret_cast<void**>(&originalValidate))==MH_OK) {
        installed=MH_EnableHook(base+0xc86530)==MH_OK;
        if(!installed)MH_RemoveHook(base+0xc86530);
    }
    Log(installed?"Headset display validation hook installed":"Headset display validation hook failed");
}
void InstallOnce(){InstallAt(reinterpret_cast<unsigned char*>(GetModuleHandleW(nullptr)));}
}
void Install(){std::call_once(installOnce,InstallOnce);}
bool Active(){return installed && Valid(settings);}
Settings Current(){if(installed)std::call_once(queryOnce,Query);return settings;}
#ifdef RISE_DISPLAY_PROBE
bool InstallProbe(void* executable){InstallAt(static_cast<unsigned char*>(executable));return installed;}
void SetProbe(Settings value,Validate validate){settings=value;originalValidate=validate;std::call_once(queryOnce,[]{});}
unsigned char* ValidateProbe(void* self,unsigned char* output,const unsigned char* input){return ValidateHook(self,output,input);}
#endif
}
extern "C" __declspec(dllexport) BOOL RiseDisplaySettings(HeadsetDisplay::Settings* output) {
    if(!output)return FALSE;
    *output=HeadsetDisplay::Current();return HeadsetDisplay::Active();
}
