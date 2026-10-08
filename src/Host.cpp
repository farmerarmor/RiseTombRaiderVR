#include "NativeBridge.h"
#include "SharedPair.h"
#include <d3d11_4.h>
#include <wrl/client.h>
#include <cstdio>
#include <cstdlib>
using Microsoft::WRL::ComPtr;
int wmain(int argc,wchar_t** argv) {
    if(argc>=2 && !wcscmp(argv[1],L"--display-query")) {
        HeadsetDisplay::Settings display{};
        if(!NativeBridge::QueryDisplaySettings(display))return 10;
        if(argc==2){printf("{\"width\":%u,\"height\":%u,\"refreshHz\":%.3f}\n",display.width,display.height,display.refreshHz);return 0;}
        if(argc!=3)return 1;
        DWORD pid=wcstoul(argv[2],nullptr,10);if(!pid)return 1;
        wchar_t name[96];HeadsetDisplay::Name(name,pid);
        HANDLE mapping=OpenFileMappingW(FILE_MAP_ALL_ACCESS,FALSE,name);if(!mapping)return 11;
        auto* shared=static_cast<HeadsetDisplay::Settings*>(MapViewOfFile(mapping,FILE_MAP_ALL_ACCESS,0,0,sizeof(display)));
        if(!shared){CloseHandle(mapping);return 12;}
        *shared=display;UnmapViewOfFile(shared);CloseHandle(mapping);return 0;
    }
    if(argc!=3||wcscmp(argv[1],L"--game-pid"))return 1;
    DWORD pid=wcstoul(argv[2],nullptr,10);if(!pid)return 1;
    HANDLE game=OpenProcess(SYNCHRONIZE|PROCESS_DUP_HANDLE,FALSE,pid);if(!game)return 2;
    wchar_t name[96];Transport::Name(name,pid);
    HANDLE mapping=OpenFileMappingW(FILE_MAP_ALL_ACCESS,FALSE,name);if(!mapping){CloseHandle(game);return 3;}
    auto* header=static_cast<Transport::Header*>(MapViewOfFile(mapping,FILE_MAP_ALL_ACCESS,0,0,sizeof(Transport::Header)));
    if(!header||header->magic!=Transport::Magic||header->version!=Transport::Version||header->pid!=pid)return 4;
    ComPtr<IDXGIFactory1> factory;if(FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))))return 5;
    ComPtr<ID3D11Device> dev;ComPtr<ID3D11DeviceContext> ctx;ComPtr<ID3D11Texture2D> shared,pair;
    ComPtr<IDXGIKeyedMutex> keyed;LONG generation=0;UINT height=0;bool fatal=false;
    ComPtr<ID3D11Device5> device5;ComPtr<ID3D11DeviceContext4> context4;
    ComPtr<ID3D11Fence> ready,done;bool dx12=false;
    auto log=[](const char* message,HRESULT hr){FILE* f{};if(!fopen_s(&f,"RiseTombRaiderVR-dx12.log","a")){fprintf(f,"[%llu] Host %s hr=%08lx\n",GetTickCount64(),message,hr);fclose(f);}};
    NativeBridge::SetTrackingChannel(header);
    while(WaitForSingleObject(game,0)==WAIT_TIMEOUT&&!fatal) {
        LONG next=header->generation;MemoryBarrier();
        if(next && next!=generation) {
            Transport::Header desc{};memcpy(&desc,header,sizeof(desc));MemoryBarrier();
            if(header->generation!=next)continue;
            NativeBridge::Shutdown();keyed.Reset();ready.Reset();done.Reset();context4.Reset();device5.Reset();shared.Reset();pair.Reset();ctx.Reset();dev.Reset();
            ComPtr<IDXGIAdapter1> selected;
            for(UINT i=0;;i++) {
                ComPtr<IDXGIAdapter1> a;if(factory->EnumAdapters1(i,&a)==DXGI_ERROR_NOT_FOUND)break;
                DXGI_ADAPTER_DESC1 ad{};if(a&&SUCCEEDED(a->GetDesc1(&ad))&&!memcmp(&ad.AdapterLuid,&desc.adapter,sizeof(LUID))){selected=a;break;}
            }
            if(!selected)break;
            D3D_FEATURE_LEVEL fl;
            if(FAILED(D3D11CreateDevice(selected.Get(),D3D_DRIVER_TYPE_UNKNOWN,nullptr,0,nullptr,0,D3D11_SDK_VERSION,&dev,&fl,&ctx)))break;
            dx12=desc.transportKind==1;
            if(dx12) {
                HRESULT hr=dev.As(&device5);if(SUCCEEDED(hr))hr=ctx.As(&context4);
                auto open=[&](uint64_t remote,auto operation) {
                    HANDLE local{};if(!DuplicateHandle(game,reinterpret_cast<HANDLE>(uintptr_t(remote)),GetCurrentProcess(),&local,0,FALSE,DUPLICATE_SAME_ACCESS))return HRESULT_FROM_WIN32(GetLastError());
                    auto result=operation(local);CloseHandle(local);return result;
                };
                if(SUCCEEDED(hr))hr=open(desc.sharedHandle,[&](HANDLE h){return device5->OpenSharedResource1(h,IID_PPV_ARGS(&shared));});
                if(SUCCEEDED(hr))hr=open(desc.readyHandle,[&](HANDLE h){return device5->OpenSharedFence(h,IID_PPV_ARGS(&ready));});
                if(SUCCEEDED(hr))hr=open(desc.doneHandle,[&](HANDLE h){return device5->OpenSharedFence(h,IID_PPV_ARGS(&done));});
                log("opened DX12 native pair and GPU fences",hr);if(FAILED(hr))break;
            } else if(desc.transportKind!=0 || FAILED(dev->OpenSharedResource(reinterpret_cast<HANDLE>(uintptr_t(desc.sharedHandle)),IID_PPV_ARGS(&shared)))||FAILED(shared.As(&keyed)))break;
            D3D11_TEXTURE2D_DESC td{};shared->GetDesc(&td);
            if(td.Width!=desc.width||td.Height!=desc.height*2||td.Format!=desc.format||!NativeBridge::ValidatePair(td,desc.height))break;
            td.MiscFlags=0;if(FAILED(dev->CreateTexture2D(&td,nullptr,&pair)))break;
            height=desc.height;generation=next;
        }
        if(!shared){Sleep(2);continue;}
        if(dx12) {
            if(InterlockedCompareExchange(&header->pairState,2,1)!=1){Sleep(1);continue;}
            if(header->generation!=generation){InterlockedExchange(&header->pairState,0);continue;}
            uint64_t frame=header->frameId,value=header->fenceValue;bool swap=header->swapEyes!=0;auto rendered=header->rendered;
            HRESULT hr=context4->Wait(ready.Get(),value);
            if(SUCCEEDED(hr)){ctx->CopyResource(pair.Get(),shared.Get());hr=context4->Signal(done.Get(),value);ctx->Flush();}
            if(FAILED(hr)){log("DX12 fence copy failed",hr);break;}
            MemoryBarrier();InterlockedExchange(&header->pairState,0);
            NativeBridge::SetSourceFrame(frame);NativeBridge::SetRenderInfo(rendered);NativeBridge::Present(nullptr,pair.Get(),height,swap);continue;
        }
        HRESULT hr=keyed->AcquireSync(1,10);
        if(hr==WAIT_TIMEOUT)continue;
        if(hr!=S_OK)break;
        if(header->generation!=generation){keyed->ReleaseSync(0);continue;}
        uint64_t frame=header->frameId;bool swap=header->swapEyes!=0;
        auto rendered=header->rendered;
        ctx->CopyResource(pair.Get(),shared.Get());ctx->Flush();
        if(FAILED(keyed->ReleaseSync(0)))break;
        // Private snapshot remains stable even while producer writes the next pair.
        NativeBridge::SetSourceFrame(frame);
        NativeBridge::SetRenderInfo(rendered);
        NativeBridge::Present(nullptr,pair.Get(),height,swap);
    }
    NativeBridge::Shutdown();NativeBridge::SetTrackingChannel(nullptr);UnmapViewOfFile(header);CloseHandle(mapping);CloseHandle(game);return 0;
}
