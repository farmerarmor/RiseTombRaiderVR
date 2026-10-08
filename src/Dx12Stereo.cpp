#include "Dx12Stereo.h"
#include "SharedPair.h"
#include "DisplaySettings.h"
#include <d3d12.h>
#include <wrl/client.h>
#include <vector>
#include <string>
#include <atomic>
#include <cstdio>
#include <cstdarg>
#include <mutex>
using Microsoft::WRL::ComPtr;
namespace Dx12Stereo {
namespace {
using CameraChannel=BOOL(*)(Transport::Header*);
using CameraPresent=void(*)(uint64_t,BOOL,Transport::RenderInfo*);
#ifdef RISE_DX12_PROBE
HeadsetDisplay::Settings probeDisplay{};
CameraChannel probeChannel{};CameraPresent probePresent{};
#endif
void HeadsetSize(UINT& width,UINT& height) {
#ifdef RISE_DX12_PROBE
    auto settings=probeDisplay;
#else
    auto settings=HeadsetDisplay::Current();
#endif
    if(HeadsetDisplay::Valid(settings)){width=settings.width;height=settings.height;}
}
void Log(const char* fmt,...) {
    char line[512];va_list args;va_start(args,fmt);vsnprintf_s(line,sizeof(line),_TRUNCATE,fmt,args);va_end(args);
    FILE* f{};if(!fopen_s(&f,"RiseTombRaiderVR-dx12.log","a")){fprintf(f,"[%llu] %s\n",GetTickCount64(),line);fclose(f);}
}
bool Supported() {
#ifdef RISE_DX12_PROBE
    return true; // Only the standalone GPU test permits another executable.
#endif
    auto base=reinterpret_cast<unsigned char*>(GetModuleHandleW(nullptr));
    auto dos=reinterpret_cast<IMAGE_DOS_HEADER*>(base);if(dos->e_magic!=IMAGE_DOS_SIGNATURE)return false;
    auto nt=reinterpret_cast<IMAGE_NT_HEADERS64*>(base+dos->e_lfanew);
    return nt->Signature==IMAGE_NT_SIGNATURE && nt->FileHeader.Machine==IMAGE_FILE_MACHINE_AMD64 &&
        nt->FileHeader.TimeDateStamp==0x632d2d99 && nt->OptionalHeader.SizeOfImage==0x37f0000;
}
D3D12_RESOURCE_BARRIER Transition(ID3D12Resource* r,D3D12_RESOURCE_STATES from,D3D12_RESOURCE_STATES to) {
    D3D12_RESOURCE_BARRIER b{};b.Type=D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition={r,D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,from,to};return b;
}
struct Publication {
    HANDLE mapping{},textureHandle{},readyHandle{},doneHandle{},host{},frameEvent{};Transport::Header* header{};
    ComPtr<ID3D12Resource> texture;ComPtr<ID3D12Fence> ready,done;
    uint64_t value{},frames{},published{};UINT width{},height{};
    HMODULE cameraModule{};CameraChannel setCamera{};CameraPresent cameraPresent{};
    bool cameraAttached{},cameraAttempted{};
    ~Publication(){if(cameraAttached)setCamera(nullptr);Clear();if(header)UnmapViewOfFile(header);if(mapping)CloseHandle(mapping);if(host)CloseHandle(host);if(frameEvent)CloseHandle(frameEvent);if(cameraModule)FreeLibrary(cameraModule);}
    Transport::RenderInfo CameraFrame() {
        if(!cameraAttempted && header) {
            cameraAttempted=true;
#ifdef RISE_DX12_PROBE
            setCamera=probeChannel;cameraPresent=probePresent;
#else
            // Reuse the camera instance already owned by our AMD bridge. Load
            // only the adjacent mod DLL, outside the loader lock, if necessary.
            wchar_t path[MAX_PATH]{};HMODULE self{};
            GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,reinterpret_cast<LPCWSTR>(&Log),&self);
            GetModuleFileNameW(self,path,MAX_PATH);auto slash=wcsrchr(path,L'\\');
            if(slash){wcscpy_s(slash+1,MAX_PATH-size_t(slash+1-path),L"atidxx64.dll");cameraModule=LoadLibraryExW(path,nullptr,LOAD_WITH_ALTERED_SEARCH_PATH);}
            if(cameraModule){setCamera=reinterpret_cast<CameraChannel>(GetProcAddress(cameraModule,"RiseCameraSetDx12Channel"));cameraPresent=reinterpret_cast<CameraPresent>(GetProcAddress(cameraModule,"RiseCameraPresent"));}
#endif
            cameraAttached=setCamera && cameraPresent && setCamera(header);
            Log("DX12 camera bridge attached=%d; native renderer ABI required",cameraAttached);
        }
        Transport::RenderInfo result{};
        if(cameraAttached)cameraPresent(frames+1,FALSE,&result);
        return result;
    }
    HRESULT Clear(bool replacing=false) {
        if(header) {
            InterlockedExchange(&header->generation,0);
            if(replacing) {
                // A host already consuming the old generation still owns its
                // metadata. Claim it before publishing replacement handles;
                // otherwise its delayed release could unlock a new pair.
                auto deadline=GetTickCount64()+2000;
                for(;;) {
                    LONG state=InterlockedCompareExchange(&header->pairState,3,0);
                    if(state==0 || (state==1 && InterlockedCompareExchange(&header->pairState,3,1)==1))break;
                    if(host && WaitForSingleObject(host,0)==WAIT_OBJECT_0){InterlockedExchange(&header->pairState,3);break;}
                    if(GetTickCount64()>=deadline)return HRESULT_FROM_WIN32(ERROR_TIMEOUT);
                    Sleep(1);
                }
            }
        }
        texture.Reset();ready.Reset();done.Reset();
        for(auto h:{textureHandle,readyHandle,doneHandle})if(h)CloseHandle(h);
        textureHandle=readyHandle=doneHandle=nullptr;value=0;width=height=0;
        return S_OK;
    }
    HRESULT Init(ID3D12Device* device,UINT w,UINT h,DXGI_FORMAT format) {
        auto retired=Clear(true);if(FAILED(retired))return retired;
        if(!mapping) {
            wchar_t name[96];Transport::Name(name,GetCurrentProcessId());
            mapping=CreateFileMappingW(INVALID_HANDLE_VALUE,nullptr,PAGE_READWRITE,0,sizeof(Transport::Header),name);
            if(!mapping)return HRESULT_FROM_WIN32(GetLastError());
            if(GetLastError()==ERROR_ALREADY_EXISTS){CloseHandle(mapping);mapping=nullptr;return E_UNEXPECTED;}
            header=static_cast<Transport::Header*>(MapViewOfFile(mapping,FILE_MAP_ALL_ACCESS,0,0,sizeof(Transport::Header)));
            if(!header)return HRESULT_FROM_WIN32(GetLastError());
            header->magic=Transport::Magic;header->version=Transport::Version;header->pid=GetCurrentProcessId();
            Transport::FrameEventName(name,GetCurrentProcessId());frameEvent=CreateEventW(nullptr,FALSE,FALSE,name);
        }
        D3D12_HEAP_PROPERTIES heap{};heap.Type=D3D12_HEAP_TYPE_DEFAULT;heap.CreationNodeMask=heap.VisibleNodeMask=1;
        D3D12_RESOURCE_DESC desc{};desc.Dimension=D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        desc.Width=w;desc.Height=h*2;desc.DepthOrArraySize=desc.MipLevels=1;desc.Format=format;desc.SampleDesc.Count=1;
        desc.Flags=D3D12_RESOURCE_FLAG_ALLOW_SIMULTANEOUS_ACCESS|D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
        HRESULT hr=device->CreateCommittedResource(&heap,D3D12_HEAP_FLAG_SHARED,&desc,D3D12_RESOURCE_STATE_COMMON,nullptr,IID_PPV_ARGS(&texture));
        if(SUCCEEDED(hr))hr=device->CreateFence(0,D3D12_FENCE_FLAG_SHARED,IID_PPV_ARGS(&ready));
        if(SUCCEEDED(hr))hr=device->CreateFence(0,D3D12_FENCE_FLAG_SHARED,IID_PPV_ARGS(&done));
        if(SUCCEEDED(hr))hr=device->CreateSharedHandle(texture.Get(),nullptr,GENERIC_ALL,nullptr,&textureHandle);
        if(SUCCEEDED(hr))hr=device->CreateSharedHandle(ready.Get(),nullptr,GENERIC_ALL,nullptr,&readyHandle);
        if(SUCCEEDED(hr))hr=device->CreateSharedHandle(done.Get(),nullptr,GENERIC_ALL,nullptr,&doneHandle);
        if(FAILED(hr)){Clear();return hr;}
        width=w;height=h;
        header->width=w;header->height=h;header->format=format;header->adapter=device->GetAdapterLuid();
        header->sharedHandle=uint64_t(uintptr_t(textureHandle));header->readyHandle=uint64_t(uintptr_t(readyHandle));
        header->doneHandle=uint64_t(uintptr_t(doneHandle));header->transportKind=1;
        header->frameId=header->fenceValue=0;header->swapEyes=0;header->rendered={};
        InterlockedExchange(&header->pairState,0);MemoryBarrier();
        static LONG generation{};InterlockedExchange(&header->generation,InterlockedIncrement(&generation));
        Log("DX12 native stereo transport protocol=%u eye=%ux%u format=%u generation=%ld",Transport::Version,w,h,format,header->generation);
        return S_OK;
    }
    bool Launch() {
#ifdef RISE_DX12_PROBE
        return true; // Standalone test consumes the GPU publication itself.
#endif
        if(host)return WaitForSingleObject(host,0)==WAIT_TIMEOUT;
        wchar_t path[MAX_PATH]{};HMODULE module{};
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,reinterpret_cast<LPCWSTR>(&Log),&module);
        GetModuleFileNameW(module,path,MAX_PATH);auto slash=wcsrchr(path,L'\\');if(!slash)return false;slash[1]=0;
        std::wstring dir=path,exe=dir+L"RiseTombRaiderVR\\RiseTombRaiderVRHost.exe";
        wchar_t command[1024];swprintf_s(command,L"\"%s\" --game-pid %lu",exe.c_str(),GetCurrentProcessId());
        STARTUPINFOW startup{};startup.cb=sizeof(startup);PROCESS_INFORMATION process{};
        if(!CreateProcessW(exe.c_str(),command,nullptr,nullptr,FALSE,CREATE_NO_WINDOW,nullptr,dir.c_str(),&startup,&process))return false;
        CloseHandle(process.hThread);host=process.hProcess;Log("DX12 companion launched pid=%lu; initial mode=virtual screen",process.dwProcessId);return true;
    }
    void Pace() {
        Transport::Tracking tracking{};
        if(host && frameEvent && Transport::ReadTracking(header,tracking) && tracking.valid && tracking.tick && GetTickCount64()-tracking.tick<250) {
            HANDLE waits[]={frameEvent,host};WaitForMultipleObjects(2,waits,FALSE,100);
        }
    }
};
// The desktop chain is mono. The game sees stable two-slice back buffers and
// renders its native left/right views into those slices in the same frame.
// Only the completed pair is packed top/bottom for the existing XR compositor.
class StereoChain final:public IDXGISwapChain3 {
    std::atomic<ULONG> refs{1};ComPtr<IDXGISwapChain3> real;
    ComPtr<ID3D12Device> device;ComPtr<ID3D12CommandQueue> queue;
    struct Buffer {ComPtr<ID3D12Resource> eyes;ComPtr<ID3D12CommandAllocator> allocator;ComPtr<ID3D12GraphicsCommandList> list;uint64_t submitted{};};
    std::vector<Buffer> buffers;ComPtr<ID3D12Fence> completed;HANDLE event{};uint64_t submission{};
    Publication publication;std::mutex guard;UINT tearingFlag{};
    UINT PresentFlags(UINT flags) const {
        flags&=~(DXGI_PRESENT_STEREO_PREFER_RIGHT|DXGI_PRESENT_STEREO_TEMPORARY_MONO|DXGI_PRESENT_ALLOW_TEARING);
        if(tearingFlag)flags|=DXGI_PRESENT_ALLOW_TEARING;return flags;
    }
    HRESULT Wait(uint64_t value) {
        if(!value || completed->GetCompletedValue()>=value)return S_OK;
        HRESULT hr=completed->SetEventOnCompletion(value,event);if(FAILED(hr))return hr;
        auto result=WaitForSingleObject(event,2000);return result==WAIT_OBJECT_0?S_OK:HRESULT_FROM_WIN32(result==WAIT_TIMEOUT?ERROR_TIMEOUT:GetLastError());
    }
    HRESULT Drain() {
        // Present itself enqueues DXGI work after CopyPair's allocator fence.
        // Resize/destruction must also retire that work before buffers die.
        if(!completed)return S_OK;
        auto value=++submission;auto hr=queue->Signal(completed.Get(),value);return SUCCEEDED(hr)?Wait(value):hr;
    }
    HRESULT Allocate() {
        DXGI_SWAP_CHAIN_DESC1 desc{};HRESULT hr=real->GetDesc1(&desc);if(FAILED(hr))return hr;
        tearingFlag=desc.Flags&DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING;
        if(!desc.Width || !desc.Height || desc.Width>16384 || desc.Height>8192 || desc.SampleDesc.Count!=1 ||
           !(desc.Format==DXGI_FORMAT_R8G8B8A8_UNORM || desc.Format==DXGI_FORMAT_B8G8R8A8_UNORM))return DXGI_ERROR_UNSUPPORTED;
        buffers.clear();buffers.resize(desc.BufferCount);
        D3D12_HEAP_PROPERTIES heap{};heap.Type=D3D12_HEAP_TYPE_DEFAULT;heap.CreationNodeMask=heap.VisibleNodeMask=1;
        D3D12_RESOURCE_DESC target{};target.Dimension=D3D12_RESOURCE_DIMENSION_TEXTURE2D;target.Width=desc.Width;target.Height=desc.Height;
        target.DepthOrArraySize=2;target.MipLevels=1;target.Format=desc.Format;target.SampleDesc.Count=1;target.Flags=D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
        for(auto& buffer:buffers) {
            hr=device->CreateCommittedResource(&heap,D3D12_HEAP_FLAG_NONE,&target,D3D12_RESOURCE_STATE_PRESENT,nullptr,IID_PPV_ARGS(&buffer.eyes));
            if(SUCCEEDED(hr))hr=device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT,IID_PPV_ARGS(&buffer.allocator));
            if(SUCCEEDED(hr))hr=device->CreateCommandList(0,D3D12_COMMAND_LIST_TYPE_DIRECT,buffer.allocator.Get(),nullptr,IID_PPV_ARGS(&buffer.list));
            if(SUCCEEDED(hr))hr=buffer.list->Close();if(FAILED(hr))return hr;
        }
        hr=publication.Init(device.Get(),desc.Width,desc.Height,desc.Format);
        if(FAILED(hr))Log("DX12 shared transport initialization failed hr=%08lx",hr);
        return hr;
    }
    HRESULT CopyPair() {
        // Snapshot the camera that rendered THIS native pair and update the
        // next frame even when the consumer is busy and this pair is dropped.
        auto rendered=publication.CameraFrame();
        UINT index=real->GetCurrentBackBufferIndex();if(index>=buffers.size())return E_UNEXPECTED;
        auto& buffer=buffers[index];HRESULT hr=Wait(buffer.submitted);if(FAILED(hr))return hr;
        ComPtr<ID3D12Resource> desktop;hr=real->GetBuffer(index,IID_PPV_ARGS(&desktop));if(FAILED(hr))return hr;
        bool publish=publication.header && publication.Launch() && InterlockedCompareExchange(&publication.header->pairState,3,0)==0;
        if(publish && publication.value) {
            hr=queue->Wait(publication.done.Get(),publication.value);
            if(FAILED(hr)){InterlockedExchange(&publication.header->pairState,0);return hr;}
        }
        hr=buffer.allocator->Reset();if(SUCCEEDED(hr))hr=buffer.list->Reset(buffer.allocator.Get(),nullptr);
        if(FAILED(hr)){if(publish)InterlockedExchange(&publication.header->pairState,0);return hr;}
        auto list=buffer.list.Get();
        D3D12_RESOURCE_BARRIER barriers[]={Transition(buffer.eyes.Get(),D3D12_RESOURCE_STATE_PRESENT,D3D12_RESOURCE_STATE_COPY_SOURCE),Transition(desktop.Get(),D3D12_RESOURCE_STATE_PRESENT,D3D12_RESOURCE_STATE_COPY_DEST)};
        list->ResourceBarrier(2,barriers);
        D3D12_TEXTURE_COPY_LOCATION src{};src.pResource=buffer.eyes.Get();src.Type=D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        D3D12_TEXTURE_COPY_LOCATION dst{};dst.pResource=desktop.Get();dst.Type=D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        list->CopyTextureRegion(&dst,0,0,0,&src,nullptr);
        if(publish) {
            auto before=Transition(publication.texture.Get(),D3D12_RESOURCE_STATE_COMMON,D3D12_RESOURCE_STATE_COPY_DEST);list->ResourceBarrier(1,&before);
            dst.pResource=publication.texture.Get();
            for(UINT eye=0;eye<2;eye++){src.SubresourceIndex=eye;list->CopyTextureRegion(&dst,0,eye*publication.height,0,&src,nullptr);}
            auto after=Transition(publication.texture.Get(),D3D12_RESOURCE_STATE_COPY_DEST,D3D12_RESOURCE_STATE_COMMON);list->ResourceBarrier(1,&after);
        }
        for(auto& b:barriers)std::swap(b.Transition.StateBefore,b.Transition.StateAfter);list->ResourceBarrier(2,barriers);
        hr=list->Close();if(FAILED(hr)){if(publish)InterlockedExchange(&publication.header->pairState,0);return hr;}
        ID3D12CommandList* lists[]={list};queue->ExecuteCommandLists(1,lists);
        buffer.submitted=++submission;hr=queue->Signal(completed.Get(),submission);
        ++publication.frames;
        if(publish) {
            if(SUCCEEDED(hr))hr=queue->Signal(publication.ready.Get(),++publication.value);
            if(SUCCEEDED(hr)) {
                publication.header->frameId=publication.frames;publication.header->fenceValue=publication.value;
                publication.header->rendered=rendered;MemoryBarrier();InterlockedExchange(&publication.header->pairState,1);++publication.published;
            }else InterlockedExchange(&publication.header->pairState,0);
        }
        return hr;
    }
public:
    StereoChain(IDXGISwapChain3* swap,ID3D12CommandQueue* q):real(swap),queue(q){}
    ~StereoChain(){Drain();if(event)CloseHandle(event);}
    HRESULT Init() {
        HRESULT hr=queue->GetDevice(IID_PPV_ARGS(&device));if(FAILED(hr))return hr;
        if(device->GetNodeCount()!=1 || queue->GetDesc().Type!=D3D12_COMMAND_LIST_TYPE_DIRECT)return DXGI_ERROR_UNSUPPORTED;
        event=CreateEventW(nullptr,FALSE,FALSE,nullptr);if(!event)return HRESULT_FROM_WIN32(GetLastError());
        hr=device->CreateFence(0,D3D12_FENCE_FLAG_NONE,IID_PPV_ARGS(&completed));return SUCCEEDED(hr)?Allocate():hr;
    }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid,void** result) override {
        if(!result)return E_POINTER;*result=nullptr;
        if(iid==__uuidof(IUnknown)||iid==__uuidof(IDXGIObject)||iid==__uuidof(IDXGIDeviceSubObject)||iid==__uuidof(IDXGISwapChain)||iid==__uuidof(IDXGISwapChain1)||iid==__uuidof(IDXGISwapChain2)||iid==__uuidof(IDXGISwapChain3)){*result=static_cast<IDXGISwapChain3*>(this);AddRef();return S_OK;}return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override{return ++refs;}
    ULONG STDMETHODCALLTYPE Release() override{auto count=--refs;if(!count)delete this;return count;}
    HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID a,UINT b,const void* c) override{return real->SetPrivateData(a,b,c);}
    HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID a,const IUnknown* b) override{return real->SetPrivateDataInterface(a,b);}
    HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID a,UINT* b,void* c) override{return real->GetPrivateData(a,b,c);}
    HRESULT STDMETHODCALLTYPE GetParent(REFIID a,void** b) override{return real->GetParent(a,b);}
    HRESULT STDMETHODCALLTYPE GetDevice(REFIID a,void** b) override{return real->GetDevice(a,b);}
    HRESULT STDMETHODCALLTYPE Present(UINT interval,UINT flags) override {
        if(flags&DXGI_PRESENT_TEST)return real->Present(interval,flags);
        std::lock_guard lock(guard);auto hr=CopyPair();if(FAILED(hr)){Log("DX12 pair copy failed hr=%08lx",hr);return hr;}
        // OpenXR controls VR cadence; monitor VSync must not cap the game.
        hr=real->Present(0,PresentFlags(flags));if(SUCCEEDED(hr))publication.Pace();return hr;
    }
    HRESULT STDMETHODCALLTYPE GetBuffer(UINT index,REFIID iid,void** result) override {
        std::lock_guard lock(guard);if(!result)return E_POINTER;*result=nullptr;if(index>=buffers.size())return DXGI_ERROR_INVALID_CALL;
        return buffers[index].eyes->QueryInterface(iid,result);
    }
    HRESULT STDMETHODCALLTYPE SetFullscreenState(BOOL enabled,IDXGIOutput* output) override{return enabled?DXGI_ERROR_UNSUPPORTED:real->SetFullscreenState(FALSE,output);}
    HRESULT STDMETHODCALLTYPE GetFullscreenState(BOOL* a,IDXGIOutput** b) override{return real->GetFullscreenState(a,b);}
    HRESULT STDMETHODCALLTYPE GetDesc(DXGI_SWAP_CHAIN_DESC* desc) override{return real->GetDesc(desc);}
    HRESULT STDMETHODCALLTYPE ResizeBuffers(UINT count,UINT w,UINT h,DXGI_FORMAT format,UINT flags) override {
        HeadsetSize(w,h);flags=(flags&~DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING)|tearingFlag;
        Log("DX12 ResizeBuffers begins count=%u eye=%ux%u lastSubmission=%llu completed=%llu",count,w,h,submission,completed->GetCompletedValue());
        std::lock_guard lock(guard);auto hr=Drain();if(FAILED(hr))return hr;
        buffers.clear();Log("DX12 ResizeBuffers drained GPU and released targets");hr=real->ResizeBuffers(count,w,h,format,flags);Log("DX12 desktop ResizeBuffers hr=%08lx",hr);if(FAILED(hr))return hr;return Allocate();
    }
    HRESULT STDMETHODCALLTYPE ResizeTarget(const DXGI_MODE_DESC* a) override{return real->ResizeTarget(a);}
    HRESULT STDMETHODCALLTYPE GetContainingOutput(IDXGIOutput** a) override{return real->GetContainingOutput(a);}
    HRESULT STDMETHODCALLTYPE GetFrameStatistics(DXGI_FRAME_STATISTICS* a) override{return real->GetFrameStatistics(a);}
    HRESULT STDMETHODCALLTYPE GetLastPresentCount(UINT* a) override{return real->GetLastPresentCount(a);}
    HRESULT STDMETHODCALLTYPE GetDesc1(DXGI_SWAP_CHAIN_DESC1* desc) override{auto hr=real->GetDesc1(desc);if(SUCCEEDED(hr))desc->Stereo=TRUE;return hr;}
    HRESULT STDMETHODCALLTYPE GetFullscreenDesc(DXGI_SWAP_CHAIN_FULLSCREEN_DESC* a) override{return real->GetFullscreenDesc(a);}
    HRESULT STDMETHODCALLTYPE GetHwnd(HWND* a) override{return real->GetHwnd(a);}
    HRESULT STDMETHODCALLTYPE GetCoreWindow(REFIID a,void** b) override{return real->GetCoreWindow(a,b);}
    HRESULT STDMETHODCALLTYPE Present1(UINT interval,UINT flags,const DXGI_PRESENT_PARAMETERS* p) override {
        if(flags&DXGI_PRESENT_TEST)return real->Present1(interval,flags,p);
        std::lock_guard lock(guard);auto hr=CopyPair();if(FAILED(hr))return hr;
        hr=real->Present1(0,PresentFlags(flags),p);if(SUCCEEDED(hr))publication.Pace();return hr;
    }
    BOOL STDMETHODCALLTYPE IsTemporaryMonoSupported() override{return TRUE;}
    HRESULT STDMETHODCALLTYPE GetRestrictToOutput(IDXGIOutput** a) override{return real->GetRestrictToOutput(a);}
    HRESULT STDMETHODCALLTYPE SetBackgroundColor(const DXGI_RGBA* a) override{return real->SetBackgroundColor(a);}
    HRESULT STDMETHODCALLTYPE GetBackgroundColor(DXGI_RGBA* a) override{return real->GetBackgroundColor(a);}
    HRESULT STDMETHODCALLTYPE SetRotation(DXGI_MODE_ROTATION a) override{return real->SetRotation(a);}
    HRESULT STDMETHODCALLTYPE GetRotation(DXGI_MODE_ROTATION* a) override{return real->GetRotation(a);}
    HRESULT STDMETHODCALLTYPE SetSourceSize(UINT a,UINT b) override{return real->SetSourceSize(a,b);}
    HRESULT STDMETHODCALLTYPE GetSourceSize(UINT* a,UINT* b) override{return real->GetSourceSize(a,b);}
    HRESULT STDMETHODCALLTYPE SetMaximumFrameLatency(UINT a) override{return real->SetMaximumFrameLatency(a);}
    HRESULT STDMETHODCALLTYPE GetMaximumFrameLatency(UINT* a) override{return real->GetMaximumFrameLatency(a);}
    HANDLE STDMETHODCALLTYPE GetFrameLatencyWaitableObject() override{return real->GetFrameLatencyWaitableObject();}
    HRESULT STDMETHODCALLTYPE SetMatrixTransform(const DXGI_MATRIX_3X2_F* a) override{return real->SetMatrixTransform(a);}
    HRESULT STDMETHODCALLTYPE GetMatrixTransform(DXGI_MATRIX_3X2_F* a) override{return real->GetMatrixTransform(a);}
    UINT STDMETHODCALLTYPE GetCurrentBackBufferIndex() override{return real->GetCurrentBackBufferIndex();}
    HRESULT STDMETHODCALLTYPE CheckColorSpaceSupport(DXGI_COLOR_SPACE_TYPE a,UINT* b) override{return real->CheckColorSpaceSupport(a,b);}
    HRESULT STDMETHODCALLTYPE SetColorSpace1(DXGI_COLOR_SPACE_TYPE a) override{return real->SetColorSpace1(a);}
    HRESULT STDMETHODCALLTYPE ResizeBuffers1(UINT count,UINT w,UINT h,DXGI_FORMAT format,UINT flags,const UINT* masks,IUnknown* const* queues) override {
        // This first bridge supports one physical GPU and one presentation queue.
        if(queues || masks)return DXGI_ERROR_UNSUPPORTED;return ResizeBuffers(count,w,h,format,flags);
    }
};
}
#ifdef RISE_DX12_PROBE
void SetProbeDisplay(HeadsetDisplay::Settings settings){probeDisplay=settings;}
void SetProbeCamera(CameraChannel channel,CameraPresent present){probeChannel=channel;probePresent=present;}
#endif
HRESULT Create(CreateForHwnd native,IDXGIFactory2* factory,IUnknown* opaque,HWND window,const DXGI_SWAP_CHAIN_DESC1* desc,const DXGI_SWAP_CHAIN_FULLSCREEN_DESC* fullscreen,IDXGIOutput* output,IDXGISwapChain1** result) {
    ComPtr<ID3D12CommandQueue> queue;
    if(!desc || !opaque || FAILED(opaque->QueryInterface(IID_PPV_ARGS(&queue))))return native(factory,opaque,window,desc,fullscreen,output,result);
    Log("Game DX12 swapchain requested eye=%ux%u format=%u stereo=%d buffers=%u fullscreen=%d",desc->Width,desc->Height,desc->Format,desc->Stereo,desc->BufferCount,fullscreen?!fullscreen->Windowed:0);
    if(!desc->Stereo || !Supported())return native(factory,opaque,window,desc,fullscreen,output,result);
    if(!result)return E_POINTER;*result=nullptr;
    auto mono=*desc;mono.Stereo=FALSE;HeadsetSize(mono.Width,mono.Height);mono.Scaling=DXGI_SCALING_STRETCH;
    ComPtr<IDXGIFactory5> factory5;BOOL tearing{};
    if(SUCCEEDED(factory->QueryInterface(IID_PPV_ARGS(&factory5))) && SUCCEEDED(factory5->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING,&tearing,sizeof(tearing))) && tearing)mono.Flags|=DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING;
    else mono.Flags&=~DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING;
    Log("DX12 actual eye targets=%ux%u desktop asynchronous=%d",mono.Width,mono.Height,tearing);
    DXGI_SWAP_CHAIN_FULLSCREEN_DESC windowed{};if(fullscreen)windowed=*fullscreen;windowed.Windowed=TRUE;
    ComPtr<IDXGISwapChain1> real;HRESULT hr=native(factory,opaque,window,&mono,&windowed,output,&real);
    ComPtr<IDXGISwapChain3> real3;if(SUCCEEDED(hr))hr=real.As(&real3);
    if(FAILED(hr)){Log("DX12 desktop chain creation failed hr=%08lx",hr);return hr;}
    auto wrapper=new(std::nothrow) StereoChain(real3.Get(),queue.Get());if(!wrapper)return E_OUTOFMEMORY;
    hr=wrapper->Init();if(FAILED(hr)){wrapper->Release();Log("DX12 native stereo back buffers failed hr=%08lx",hr);return hr;}
    *result=wrapper;Log("DX12 native two-slice back buffers installed; desktop mirrors eye 0");return S_OK;
}
}
