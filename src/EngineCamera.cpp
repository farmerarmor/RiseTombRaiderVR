#include "EngineCamera.h"
#include "RiseViewport.h"
#include "RiseTemporalCamera.h"
#include "RiseDepthConstants.h"
#include "RiseGameplayAbi.h"
#include "RiseAutoView.h"
#include "HeadAim.h"
#include "SceneCache.h"
#include <MinHook.h>
#include <mutex>
#include <atomic>
#include <cstdio>
#include <cstdarg>
#include <cstring>
#include <cwchar>
#include <intrin.h>
#ifdef RISE_TEMPORAL_PROBE
#include <thread>
#endif
namespace EngineCamera {
namespace {
std::once_flag installOnce;
std::mutex cameraMutex,logMutex;
std::atomic<uint64_t> frame{};
std::atomic<bool> dx12StateBindings{};
std::atomic<bool> correctDepth{true};
std::atomic<bool> correctTiledLights{true};
std::atomic<bool> useRenderedCameraHistory{true};
std::atomic<uint64_t> historyResetFrame{~uint64_t{0}};
uint32_t historyStatus{},depthStatus{};bool f7Down{},f8Down{};
#ifdef RISE_TEMPORAL_PROBE
std::atomic<uint64_t> stateClones{},workerProjections{},tiledProjections{},tiledBounds{},tiledViewTransforms{};
#define RISE_PROBE_COUNT(counter) (++counter)
#else
#define RISE_PROBE_COUNT(counter) ((void)0)
#endif
Transport::Header* channel{};
Transport::TrackingReader reader;
Transport::Tracking tracking{};
Transport::Pose reference{};
bool requested{},referenceValid{},f6Down{},f9Down{},installed{};
float worldScale=100.f,hudScale=1.f;
bool headAim{},autoSwitch=true,gameplayHooks{};
RiseAutoView autoView;
std::atomic<uint64_t> gameplayTickTime{},aimTickTime{};
uint64_t worldSceneTime{};
struct AimView {
    Transport::Tracking tracking{};
    CameraMath::Matrix world,headWorld;
    float fov{},aspect{};
    uint64_t time{};
} aimingView;
using CameraTick=void(*)(void*,float,void*);
using AimGet=float(*)(void*);
using AimSet=void(*)(void*,float,float,int);
CameraTick originalAim{},originalExploration{};
AimGet aimYaw{},aimPitch{};AimSet setAimYaw{},setAimPitch{};
struct Snapshot {Transport::Tracking tracking{};bool active{},ui{};Transport::Pose reference{};RiseCamera::PreviousSample previous{};bool aimUi{};AimView aim{};};
SceneCache<Snapshot> scenes;
SceneCache<Snapshot> stateCameras;
RiseCamera::TemporalHistory temporalHistory;
thread_local Snapshot drawing;
thread_local unsigned char* nativeDrawing{};
thread_local int nativeEye=-1;
thread_local unsigned eyeMask{};
thread_local bool temporalReset{};
thread_local bool previousReady{};
thread_local CameraMath::Matrix previousUnjittered,previousStereo;
Transport::RenderInfo completedPair{};
Transport::Pose completedReference{};
RiseCamera::RenderedViews completedViews{};
using Create=void*(*)(void*,RiseCamera::Viewport*,void*,void*,void*,void*,uint32_t);
using Draw=void(*)(void*);
using Stereo=void(*)(float*,bool,float,float);
using Upload=void(*)(void*,void*,uint32_t,uint32_t);
using MatrixUpdate=float*(*)(void*);
using DepthRays=void(*)(void*,float*,float,float,bool,void*);
using SetPrevious=void(*)(void*,const CameraMath::Matrix*);
using SetProjection=void(*)(void*,const CameraMath::Matrix*);
using CloneState=void(*)(void*,const void*);
using InvertMatrix=void(*)(float*,const float*);
using GetStereo=bool(*)(void*);
using MultiplyMatrix=void(*)(float*,const float*,const float*);
Create originalCreate{};Draw originalDraw{};Stereo originalStereo{};
Upload originalUpload{};MatrixUpdate originalMatrixUpdate{};
DepthRays originalDepthRays{};
SetPrevious originalSetPrevious{};
SetProjection originalSetProjection{};
CloneState originalCloneState{};
InvertMatrix originalInvertMatrix{};GetStereo originalGetStereo{};
MultiplyMatrix originalMultiplyMatrix{};
uintptr_t executableBase{};
bool MenuActive() {
    if(!gameplayHooks)return false;
    // Mirror the native current/pending menu ID reads. No game methods are
    // called on the Present thread; the manager outlives its menu instances.
    __try {
        auto manager=*reinterpret_cast<const unsigned char* const*>(executableBase+RiseGameplay::MenuSingleton);
        if(!manager || *reinterpret_cast<const uintptr_t*>(manager)!=executableBase+RiseGameplay::MenuVtable)return false;
        return RiseGameplay::MenuOpen(*reinterpret_cast<const int*>(manager+RiseGameplay::CurrentMenu),
                                     *reinterpret_cast<const int*>(manager+RiseGameplay::PendingMenu));
    } __except(EXCEPTION_EXECUTE_HANDLER) {return false;}
}
bool GameFocused() {
    DWORD pid{};GetWindowThreadProcessId(GetForegroundWindow(),&pid);return pid==GetCurrentProcessId();
}
void ResetView() {
    referenceValid=false;aimingView={};temporalHistory.Reset();historyResetFrame=frame.load();
}
void ExplorationHook(void* self,float dt,void* context) {
    if(dt>0 && dt<.25f)gameplayTickTime=GetTickCount64();
    originalExploration(self,dt,context);
}
void AimHook(void* self,float dt,void* context) {
    const auto now=GetTickCount64();
    if(dt>0 && dt<.25f) {gameplayTickTime=now;aimTickTime=now;}
    else aimTickTime=0;
    {
        std::lock_guard lock(cameraMutex);
        if(headAim && requested && tracking.valid && referenceValid && dt>0 && dt<.25f &&
           GameFocused() && !MenuActive()) {
            auto camera=static_cast<unsigned char*>(self);
            float yaw=aimYaw(self),pitch=aimPitch(self);
            float low=*reinterpret_cast<float*>(camera+RiseGameplay::PitchLow);
            float high=*reinterpret_cast<float*>(camera+RiseGameplay::PitchHigh);
            if(std::isfinite(yaw) && std::isfinite(pitch) && std::isfinite(low) && std::isfinite(high) &&
               low<=high && low>=-3.2f && high<=3.2f) {
                auto result=HeadAim::Steer(yaw,pitch,low,high,reference,tracking.head);
                // The native controller is also the game's weapon/shot aim.
                // Consume only yaw/pitch; rendering retains headset roll.
                setAimYaw(self,result.yaw,0,0);setAimPitch(self,result.pitch,0,0);
                reference=result.reference;
            }
        }
    }
    originalAim(self,dt,context);
}

#ifdef RISE_TEMPORAL_PROBE
thread_local unsigned char* workerProbeState{};
#endif
unsigned char* ThreadState() {
#ifdef RISE_TEMPORAL_PROBE
    if(workerProbeState)return workerProbeState;
#endif
    using GetState=void*(*)(void*);
    // Same exact-build TLS getter validated by RiseDx12CameraAbi.
    return static_cast<unsigned char*>(reinterpret_cast<GetState>(executableBase+0x2b4e10)(nullptr));
}
void SetProjectionHook(void* state,const CameraMath::Matrix* matrix) {
    if(dx12StateBindings.load(std::memory_order_relaxed)) {
        std::lock_guard lock(cameraMutex);
        // Native FrameConstants supplies scene+4b0 here. Resolve the camera
        // by scene identity, never by the latest headset mailbox or FOV alone.
        auto scene=reinterpret_cast<void*>(reinterpret_cast<uintptr_t>(matrix)-0x4b0);
        auto snap=scenes.Find(scene);
        if(snap.active)stateCameras.Store(state,snap,frame.load()+1);else stateCameras.Erase(state);
    }
    originalSetProjection(state,matrix);
}
void CloneStateHook(void* destination,const void* source) {
    // The native method copies its projection, view, stereo-enable and eye
    // into a worker render state. Keep its associated captured pose with it.
    if(dx12StateBindings.load(std::memory_order_relaxed)) {
        std::lock_guard lock(cameraMutex);
        auto snap=stateCameras.Find(const_cast<void*>(source));
        if(snap.active){stateCameras.Store(destination,snap,frame.load()+1);RISE_PROBE_COUNT(stateClones);}
        else stateCameras.Erase(destination);
    }
    originalCloneState(destination,source);
}

void Log(const char* format,...) {
    std::lock_guard lock(logMutex);FILE* f{};
    if(fopen_s(&f,"RiseTombRaiderVR-camera.log","a"))return;
    va_list args;va_start(args,format);vfprintf(f,format,args);va_end(args);fputc('\n',f);fclose(f);
}
Snapshot TiledCamera(unsigned char* state) {
    if(!correctTiledLights.load(std::memory_order_relaxed) || !dx12StateBindings.load(std::memory_order_relaxed))return {};
    if(drawing.active)return drawing;
    std::lock_guard lock(cameraMutex);return state?stateCameras.Find(state):Snapshot{};
}
void TiledInverseHook(float* destination,const float* source) {
    auto caller=reinterpret_cast<uintptr_t>(_ReturnAddress())-executableBase;
    // FrameConstants finishes cbTiledLighting by inverting its projection
    // into offset80. Fix BOTH matrices in this native per-eye allocation.
    // Other inverse callers and untracked/menu/screen cameras pass through.
    if(caller==0x2c2248 && destination && source && std::abs(source[11]-1.f)<.001f && std::abs(source[15])<.001f) {
        auto state=ThreadState();auto camera=TiledCamera(state);
        if(camera.active && state && state[0x13c1]) {
            unsigned eye=state[0x13c2]?0:1;
            // Native sphere tightening transforms tangent planes using a
            // projection inverse with no camera translation. Supply the
            // actual eye frustum; bounds are converted to eye space below.
            auto p=CameraMath::EyeFrustum(CameraMath::Load(source),camera.tracking,eye);
            p.m[8]+=source[8];p.m[9]+=source[9];
            memcpy(reinterpret_cast<unsigned char*>(destination)-64,p.m,64);
            originalInvertMatrix(destination,p.m);RISE_PROBE_COUNT(tiledProjections);

            return;
        }
    }
    originalInvertMatrix(destination,source);
}
void TiledMultiplyHook(float* destination,const float* a,const float* b) {
    auto caller=reinterpret_cast<uintptr_t>(_ReturnAddress())-executableBase;
    originalMultiplyMatrix(destination,a,b);
    // Only CPU LightBoundsBuilder's light-world * head-view product. Its
    // native box generation then transforms BOTH centre and all three axes
    // into eye space, preserving shape, radius and native clipping logic.
    if(caller!=0x2b7002 || !destination)return;
    auto state=ThreadState();auto camera=TiledCamera(state);
    if(!camera.active || !state || !state[0x13c1])return;
    auto eye=state[0x13c2]?0u:1u;
    auto inverseEye=CameraMath::InverseRigid(CameraMath::EyeWorld(camera.tracking,eye,worldScale));
    auto view=CameraMath::Multiply(CameraMath::Load(destination),inverseEye);
    memcpy(destination,view.m,64);RISE_PROBE_COUNT(tiledViewTransforms);
}
bool GetStereoHook(void* state) {
    auto caller=reinterpret_cast<uintptr_t>(_ReturnAddress())-executableBase;
    // Native tiled bounds manually shift only each box's centre for HD3D.
    // The boxes already contain the XR eye transform. Do not add a second
    // legacy centre-only bias; preserve every other stereo query.
    if(caller==0x2b70e6 && TiledCamera(static_cast<unsigned char*>(state)).active){RISE_PROBE_COUNT(tiledBounds);return false;}
    return originalGetStereo(state);
}
float ConfigFloat(const wchar_t* name,float fallback,float low,float high,const wchar_t* path) {
    wchar_t value[64]{},def[32]{};swprintf_s(def,L"%g",fallback);
    GetPrivateProfileStringW(L"VR",name,def,value,64,path);
    wchar_t* end{};float v=wcstof(value,&end);
    return end!=value && !*end && std::isfinite(v)?std::clamp(v,low,high):fallback;
}
void* CreateHook(void* self,RiseCamera::Viewport* viewport,void* target,void* depth,void* source,void* sourceDepth,uint32_t flags) {

    Snapshot snap;RiseCamera::Viewport adjusted;
    {
        std::lock_guard lock(cameraMutex);
        const auto now=GetTickCount64();
        if(viewport && !target && RiseCamera::Perspective(*viewport))worldSceneTime=now;
        if(viewport && requested && tracking.valid && !target) {
            if(RiseCamera::Perspective(*viewport)) {
                // Creation normalizes its input. Keep rendering changes in a
                // local copy so they cannot feed back into gameplay next frame.
                const auto gameWorld=viewport->world;
                const float aimFov=viewport->parameters[12],aimAspect=viewport->parameters[13];
                memcpy(&adjusted,viewport,0x154);
                if(!referenceValid){reference=tracking.head;referenceValid=true;}
                if(RiseCamera::Track(adjusted,reference,tracking,worldScale)) {
                    viewport=&adjusted;snap={tracking,true,false};snap.reference=reference;
                    snap.previous=temporalHistory.Select(frame.load(),{tracking,reference});
                    const auto aimTime=aimTickTime.load(std::memory_order_relaxed);
                    if(aimTime && now-aimTime<100 && !MenuActive())
                        aimingView={tracking,gameWorld,adjusted.world,aimFov,aimAspect,now};
                }
            } else if(viewport->parameters[12]<=0) {
                snap={tracking,false,true};
                const auto aimTime=aimTickTime.load(std::memory_order_relaxed);
                if(aimTime && now-aimTime<100 && aimingView.time && now-aimingView.time<100 && !MenuActive()) {
                    snap.aimUi=true;snap.aim=aimingView;snap.tracking=aimingView.tracking;
                }
            }
        }
    }

    auto scene=originalCreate(self,viewport,target,depth,source,sourceDepth,flags);

    {
        std::lock_guard lock(cameraMutex);
        if(scene && (snap.active||snap.ui))scenes.Store(scene,snap,frame.load()+1);else scenes.Erase(scene);
    }

    return scene;
}
void DrawHook(void* self) {

    auto saved=drawing;auto savedMask=eyeMask;auto savedNative=nativeDrawing;auto savedEye=nativeEye;
    auto savedReset=temporalReset;
    auto savedReady=previousReady;auto savedUnjittered=previousUnjittered;auto savedStereo=previousStereo;
    nativeDrawing=static_cast<unsigned char*>(self)-8;
    auto renderer=*reinterpret_cast<void**>(nativeDrawing+0x3d0);
    using GetState=void*(*)(void*);
    auto getter=reinterpret_cast<GetState>((*static_cast<void***>(renderer))[0x3c8/sizeof(void*)]);
    auto state=static_cast<unsigned char*>(getter(renderer));
    // Postprocessing can temporarily disable stereo transforms on the render
    // state. Capture the native eye at draw entry, before those state changes.
    nativeEye=state && state[0x13c1]? (state[0x13c2]?0:1) : -1;
    {std::lock_guard lock(cameraMutex);drawing=scenes.Find(static_cast<unsigned char*>(self)-8);}
    if(dx12StateBindings.load(std::memory_order_relaxed) && state) {
        std::lock_guard lock(cameraMutex);
        if(drawing.active)stateCameras.Store(state,drawing,frame.load()+1);else stateCameras.Erase(state);
    }
    bool switched=historyResetFrame.load(std::memory_order_relaxed)==frame.load();
    temporalReset=(drawing.active && drawing.previous.reset)||switched;
    previousReady=false;
    if(drawing.active && nativeEye>=0) {
        auto nativePreviousWorld=CameraMath::Load(nativeDrawing+0xc0);
        auto projection=CameraMath::Load(nativeDrawing+0x4b0);
        bool renderedHistory=useRenderedCameraHistory.load(std::memory_order_relaxed) && dx12StateBindings.load(std::memory_order_relaxed);
        if(!switched && renderedHistory && RiseCamera::RenderedPreviousMatrices(drawing.previous,nativeEye,projection,
                                                                  worldScale,previousUnjittered,previousStereo)) {
            // These cameras already include head tracking; never track them twice.
        } else if(!switched && !renderedHistory && RiseCamera::PreviousEyeViewProjection(nativePreviousWorld,CameraMath::Load(nativeDrawing+0x5f0),
                                               drawing.previous.sample,nativeEye,worldScale,previousUnjittered)) {
            auto previousWorld=RiseCamera::TrackWorld(nativePreviousWorld,drawing.previous.sample.reference,
                                                     drawing.previous.sample.tracking,worldScale);
            previousStereo=CameraMath::Multiply(CameraMath::InverseRigid(previousWorld),
                CameraMath::EyeProjection(projection,drawing.previous.sample.tracking,nativeEye,worldScale));

        } else {
            // Uninitialized native previous camera (e.g. a newly loaded scene).
            // Seed a matching unjittered current camera and reset NGX once.
            auto p=CameraMath::Load(nativeDrawing+0x530);p.m[8]=p.m[9]=0;
            previousUnjittered=CameraMath::Multiply(CameraMath::InverseRigid(CameraMath::Load(nativeDrawing+0x80)),
                                         CameraMath::EyeProjection(p,drawing.tracking,nativeEye,worldScale));
            previousStereo=CameraMath::Multiply(CameraMath::InverseRigid(CameraMath::Load(nativeDrawing+0x80)),
                                               CameraMath::EyeProjection(projection,drawing.tracking,nativeEye,worldScale));
            temporalReset=true;
        }
        previousReady=true;

    }
    eyeMask=0;originalDraw(self);
    if(drawing.active && eyeMask) {
        std::lock_guard lock(cameraMutex);
        if(!completedPair.mode){completedPair.mode=1;completedPair.tracking=drawing.tracking;completedReference=drawing.reference;}
        if(completedPair.tracking.id!=drawing.tracking.id)completedPair.mode=2;
        completedPair.eyeMask|=eyeMask;
        if(nativeEye>=0 && completedPair.tracking.id==drawing.tracking.id &&
           !(completedViews.eyes&(1u<<nativeEye))) {
            auto world=CameraMath::Load(nativeDrawing+0x80);
            if(RiseCamera::RigidWorld(world)) {
                completedViews.world[nativeEye]=world;
                completedViews.projection[nativeEye]=CameraMath::Load(nativeDrawing+0x4b0);
                completedViews.eyes|=1u<<nativeEye;
            }
        }
    }
    drawing=saved;eyeMask=savedMask;nativeDrawing=savedNative;nativeEye=savedEye;temporalReset=savedReset;
    previousReady=savedReady;previousUnjittered=savedUnjittered;previousStereo=savedStereo;

}
void SetPreviousHook(void* state,const CameraMath::Matrix* matrix) {

    auto caller=reinterpret_cast<uintptr_t>(_ReturnAddress())-executableBase;
    // FrameConstants first sets the unjittered alternate VP, then stereo
    // replaces it with CURRENT jittered projection * inverse(previous world).
    // Keep this native current-jitter convention: static geometry must produce
    // zero velocity when only sampling jitter changes. Previous XR pose/FOV
    // comes from the last completed pair, never from the current eye's pose.
    if(previousReady) {
        if(caller==0x2c19c0)matrix=&previousUnjittered;
        else if(caller==0x2c1ecc)matrix=&previousStereo;
    }
    originalSetPrevious(state,matrix);
}
void StereoHook(float* projection,bool firstEye,float separation,float convergence) {

    Snapshot worker;
    const Snapshot* camera=&drawing;
    const bool perspective=std::abs(projection[11]-1.f)<.001f && std::abs(projection[15])<.001f;
    if(!drawing.active && perspective && dx12StateBindings.load(std::memory_order_relaxed)) {
        auto state=ThreadState();
        if(state && state[0x13c1] && bool(state[0x13c2])==firstEye) {
            std::lock_guard lock(cameraMutex);worker=stateCameras.Find(state);
        }
        if(worker.active){camera=&worker;RISE_PROBE_COUNT(workerProjections);}
    }
    if(camera->active && perspective) {
        unsigned eye=firstEye?0:1;
        auto p=CameraMath::EyeProjection(CameraMath::Load(projection),camera->tracking,eye,worldScale);

        memcpy(projection,p.m,64);if(drawing.active)eyeMask|=1u<<eye;
    } else {originalStereo(projection,firstEye,separation,convergence);}
}
// Build 9575745: projection override +e90, fallback +d50, dirty bits
// +f54 (0x100 projection), stereo enable +13c1 / eye +13c2.
// CPU and GPU paths must construct matrices from the same UI source.
struct UiOverride {
    unsigned char* state;float* saved;unsigned char stereo;CameraMath::Matrix projected;
    explicit UiOverride(void* self):state(static_cast<unsigned char*>(self)) {

        auto& source=*reinterpret_cast<float**>(state+0xe90);saved=source;stereo=state[0x13c1];
        auto native=CameraMath::Load(saved?saved:reinterpret_cast<float*>(state+0xd50));auto eye=state[0x13c2]?0:1;
        auto ui=drawing.aimUi?
            CameraMath::AimClipTransform(drawing.tracking,eye,drawing.aim.world,drawing.aim.headWorld,drawing.aim.fov,drawing.aim.aspect):
            CameraMath::HudClipTransform(drawing.tracking,eye,hudScale);
        projected=CameraMath::Multiply(native,ui);
        source=projected.m;state[0x13c1]=0;*reinterpret_cast<uint32_t*>(state+0xf54)|=0x100;

    }
    ~UiOverride() {

        *reinterpret_cast<float**>(state+0xe90)=saved;state[0x13c1]=stereo;
        *reinterpret_cast<uint32_t*>(state+0xf54)|=0x100;

    }
};
void UploadHook(void* self,void* buffer,uint32_t a,uint32_t b) {
    if(!drawing.ui){originalUpload(self,buffer,a,b);return;}
    UiOverride override(self);originalUpload(self,buffer,a,b);
}
float* MatrixUpdateHook(void* self) {
    if(!drawing.ui){return originalMatrixUpdate(self);}
    UiOverride override(self);return originalMatrixUpdate(self);
}
void DepthRaysHook(void* scene,float* projection,float nearPlane,float farPlane,bool stereo,void* buffer) {

    const bool perspective=projection&&std::abs(projection[11]-1.f)<.001f&&std::abs(projection[15])<.001f;
    if(!perspective||!stereo||!buffer){originalDepthRays(scene,projection,nearPlane,farPlane,stereo,buffer);return;}
    auto sceneBytes=static_cast<unsigned char*>(scene);
    auto renderer=*reinterpret_cast<void**>(sceneBytes+0x3d0);
    using GetState=void*(*)(void*);
    auto getState=reinterpret_cast<GetState>((*reinterpret_cast<void***>(renderer))[0x3c8/sizeof(void*)]);
    auto state=static_cast<unsigned char*>(getState(renderer));
    if(!state){originalDepthRays(scene,projection,nearPlane,farPlane,stereo,buffer);return;}
    const bool enabled=correctDepth.load();
    auto corrected=CameraMath::Load(projection);
    if(enabled) {
        // FrameConstants applies stereo to its local geometry projection but
        // passes unadjusted scene+4f0 to depth reconstruction. Match helper
        // 27c150's eye/parameters; tracked draws use runtime EyeProjection.
        unsigned parameters=state[0x13c0]?0x13b8:0x13b0;
        float separation=*reinterpret_cast<float*>(state+parameters);
        if(drawing.active||separation!=0)StereoHook(corrected.m,state[0x13c2]!=0,separation,*reinterpret_cast<float*>(state+parameters+4));
        projection=corrected.m;
    }
    originalDepthRays(scene,projection,nearPlane,farPlane,stereo,buffer);
    auto data=*reinterpret_cast<unsigned char**>(static_cast<unsigned char*>(buffer)+0x28);
    if(!data){return;}
    if(enabled) {
        RiseCamera::UpdateStereoDepth(data,CameraMath::Load(sceneBytes+0x80),corrected);

    }

}
void Install() {
    wchar_t path[MAX_PATH]{};GetFullPathNameW(L"RiseTombRaiderVR.ini",MAX_PATH,path,nullptr);
    worldScale=ConfigFloat(L"WorldScale",100.f,1.f,1000.f,path);hudScale=ConfigFloat(L"HUDScale",1.f,.25f,2.f,path);
    requested=GetPrivateProfileIntW(L"VR",L"StartInVR",0,path)!=0;
    headAim=GetPrivateProfileIntW(L"VR",L"HeadAim",0,path)!=0;
    autoSwitch=GetPrivateProfileIntW(L"VR",L"AutoSwitchVR",1,path)!=0;
    correctDepth=GetPrivateProfileIntW(L"VR",L"CorrectDepthRays",1,path)!=0;
    correctTiledLights=GetPrivateProfileIntW(L"VR",L"CorrectTiledLighting",1,path)!=0;
    useRenderedCameraHistory=GetPrivateProfileIntW(L"VR",L"UseRenderedCameraHistory",1,path)!=0;
    historyStatus=2u|uint32_t(useRenderedCameraHistory.load());
    depthStatus=2u|uint32_t(correctDepth.load());
    auto base=reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));executableBase=base;
    auto dos=reinterpret_cast<IMAGE_DOS_HEADER*>(base);auto nt=reinterpret_cast<IMAGE_NT_HEADERS64*>(base+dos->e_lfanew);
    bool supported=nt->FileHeader.Machine==IMAGE_FILE_MACHINE_AMD64 && nt->FileHeader.TimeDateStamp==0x632d2d99 && nt->OptionalHeader.SizeOfImage==0x37f0000;
    const unsigned char createPrefix[]={0x48,0x8b,0xc4,0x48,0x89,0x58,0x10,0x48,0x89,0x68,0x18,0x48,0x89,0x70,0x20};
    const unsigned char drawPrefix[]={0x48,0x8b,0xc4,0x48,0x89,0x48,0x08,0x41,0x56,0x41,0x57,0x48,0x81,0xec,0xa8,0x01,0,0};
    const unsigned char stereoPrefix[]={0xf3,0x0f,0x58,0x1d,0x5c,0x6c,0xa5,0,0x84,0xd2};
    const unsigned char uploadPrefix[]={0x48,0x89,0x5c,0x24,0x08,0x48,0x89,0x74,0x24,0x10,0x48,0x89,0x7c,0x24,0x18,0x55,0x41,0x56,0x41,0x57};
    const unsigned char matrixPrefix[]={0x48,0x89,0x74,0x24,0x20,0x55,0x48,0x8d,0x6c,0x24,0xa9};
    const unsigned char depthPrefix[]={0x48,0x8b,0xc4,0x53,0x48,0x81,0xec,0x20,0x01,0,0};
    const unsigned char previousPrefix[]={0x0f,0x28,0x91,0xb0,0x0e,0,0,0x0f,0xc2,0x52,0x10,0x04};
    const unsigned char projectionPrefix[]={0x0f,0x28,0x91,0x60,0x0d,0,0,0x0f,0xc2,0x52,0x10,0x04};
    const unsigned char clonePrefix[]={0x48,0x89,0x5c,0x24,0x08,0x48,0x89,0x6c,0x24,0x18,0x48,0x89,0x74,0x24,0x20,0x48,0x89,0x54,0x24,0x10};
    const unsigned char inversePrefix[]={0x48,0x8b,0xc4,0x48,0x81,0xec,0xd8,0,0,0};
    const unsigned char getStereoPrefix[]={0x0f,0xb6,0x81,0xc1,0x13,0,0,0xc3};
    const unsigned char multiplyPrefix[]={0x48,0x8b,0xc4,0x48,0x83,0xec,0x58,0x41,0x0f,0x28,0x18};
    const unsigned char tiledInverseCall[]={0xe8,0x38,0x1f,0xf2,0xff};
    const unsigned char boundsStereoCall[]={0x48,0x8b,0xce,0xe8,0x4a,0x50,0xfc,0xff,0x84,0xc0};
    const unsigned char boundsMultiplyCall[]={0xe8,0xce,0xdf,0xf2,0xff};
    if(memcmp(reinterpret_cast<void*>(base+0x2c2243),tiledInverseCall,sizeof(tiledInverseCall)) ||
       memcmp(reinterpret_cast<void*>(base+0x2b70de),boundsStereoCall,sizeof(boundsStereoCall)) ||
       memcmp(reinterpret_cast<void*>(base+0x2b6ffd),boundsMultiplyCall,sizeof(boundsMultiplyCall)))supported=false;
    // Constructor inverts scene+c0, then builds scene+5f0; FrameConstants
    // feeds that matrix to the common previous-VP setter (CPU + GPU uploads).
    const unsigned char previousWorldRead[]={0x48,0x8d,0x96,0xc0,0,0,0,0x48,0x8d,0x4d,0x20,0xe8,0x92,0x35,0xec,0xff};
    const unsigned char previousVpRead[]={0x49,0x8d,0x97,0xf0,0x05,0,0};
    const unsigned char stereoPreviousCall[]={0x48,0x8d,0x55,0x80,0x49,0x8b,0xcc,0xe8,0x64,0xee,0xfb,0xff};
    if(memcmp(reinterpret_cast<void*>(base+0x2907ae),previousWorldRead,sizeof(previousWorldRead)) ||
       memcmp(reinterpret_cast<void*>(base+0x2c1994),previousVpRead,sizeof(previousVpRead)) ||
       memcmp(reinterpret_cast<void*>(base+0x2c1ec0),stereoPreviousCall,sizeof(stereoPreviousCall)))supported=false;
    struct Hook {uintptr_t rva;void* detour;void** original;const unsigned char* prefix;size_t size;};
    Hook hooks[]={
        {0x297970,reinterpret_cast<void*>(&CreateHook),reinterpret_cast<void**>(&originalCreate),createPrefix,sizeof(createPrefix)},
        {0x2a1e60,reinterpret_cast<void*>(&DrawHook),reinterpret_cast<void**>(&originalDraw),drawPrefix,sizeof(drawPrefix)},
        {0x2b3cd0,reinterpret_cast<void*>(&StereoHook),reinterpret_cast<void**>(&originalStereo),stereoPrefix,sizeof(stereoPrefix)},
        {0x288010,reinterpret_cast<void*>(&UploadHook),reinterpret_cast<void**>(&originalUpload),uploadPrefix,sizeof(uploadPrefix)},
        {0x27c4a0,reinterpret_cast<void*>(&MatrixUpdateHook),reinterpret_cast<void**>(&originalMatrixUpdate),matrixPrefix,sizeof(matrixPrefix)},
        {0x2c2390,reinterpret_cast<void*>(&DepthRaysHook),reinterpret_cast<void**>(&originalDepthRays),depthPrefix,sizeof(depthPrefix)},
        {0x280d30,reinterpret_cast<void*>(&SetPreviousHook),reinterpret_cast<void**>(&originalSetPrevious),previousPrefix,sizeof(previousPrefix)},
        {0x280f70,reinterpret_cast<void*>(&SetProjectionHook),reinterpret_cast<void**>(&originalSetProjection),projectionPrefix,sizeof(projectionPrefix)},
        {0x273bf0,reinterpret_cast<void*>(&CloneStateHook),reinterpret_cast<void**>(&originalCloneState),clonePrefix,sizeof(clonePrefix)},
        {0x1e4180,reinterpret_cast<void*>(&TiledInverseHook),reinterpret_cast<void**>(&originalInvertMatrix),inversePrefix,sizeof(inversePrefix)},
        {0x27c130,reinterpret_cast<void*>(&GetStereoHook),reinterpret_cast<void**>(&originalGetStereo),getStereoPrefix,sizeof(getStereoPrefix)},
        {0x1e4fd0,reinterpret_cast<void*>(&TiledMultiplyHook),reinterpret_cast<void**>(&originalMultiplyMatrix),multiplyPrefix,sizeof(multiplyPrefix)}};
    for(auto& h:hooks)if(memcmp(reinterpret_cast<void*>(base+h.rva),h.prefix,h.size))supported=false;
    if(supported) {
        auto init=MH_Initialize();
        if(init==MH_OK || init==MH_ERROR_ALREADY_INITIALIZED) {
            installed=true;
            for(auto& h:hooks) {
                auto status=MH_CreateHook(reinterpret_cast<void*>(base+h.rva),h.detour,h.original);
                if(status!=MH_OK){installed=false;Log("hook create rva=%llx status=%d",h.rva,int(status));break;}
            }
            if(installed) {
                for(auto& h:hooks)if(MH_QueueEnableHook(reinterpret_cast<void*>(base+h.rva))!=MH_OK)installed=false;
                if(installed)installed=MH_ApplyQueued()==MH_OK;
            }
            if(!installed)for(auto& h:hooks)if(*h.original){MH_DisableHook(reinterpret_cast<void*>(base+h.rva));MH_RemoveHook(reinterpret_cast<void*>(base+h.rva));}
        }
    }
    if(installed && RiseGameplay::Abi(reinterpret_cast<const unsigned char*>(base))) {
        aimYaw=reinterpret_cast<AimGet>(base+RiseGameplay::YawGet);
        aimPitch=reinterpret_cast<AimGet>(base+RiseGameplay::PitchGet);
        setAimYaw=reinterpret_cast<AimSet>(base+RiseGameplay::YawSet);
        setAimPitch=reinterpret_cast<AimSet>(base+RiseGameplay::PitchSet);
        bool a=MH_CreateHook(reinterpret_cast<void*>(base+RiseGameplay::AimTick),&AimHook,reinterpret_cast<void**>(&originalAim))==MH_OK;
        bool b=MH_CreateHook(reinterpret_cast<void*>(base+RiseGameplay::ExplorationTick),&ExplorationHook,reinterpret_cast<void**>(&originalExploration))==MH_OK;
        if(a && b) {
            gameplayHooks=MH_QueueEnableHook(reinterpret_cast<void*>(base+RiseGameplay::AimTick))==MH_OK &&
                MH_QueueEnableHook(reinterpret_cast<void*>(base+RiseGameplay::ExplorationTick))==MH_OK && MH_ApplyQueued()==MH_OK;
        }
        if(!gameplayHooks) {
            for(auto rva:{RiseGameplay::AimTick,RiseGameplay::ExplorationTick}) {
                MH_DisableHook(reinterpret_cast<void*>(base+rva));MH_RemoveHook(reinterpret_cast<void*>(base+rva));
            }
        }
    }
    Log("Rise gameplay controls supported=%d HeadAim=%d AutoSwitchVR=%d; reticle=native aim controller (mouse and gamepad)",
        gameplayHooks,headAim,autoSwitch);
    if(!installed)requested=false;
    Log("Rise full-VR prototype supported=%d hooks=%d WorldScale=%g HUDScale=%g StartInVR=%d; F6 screen/VR, F7 camera history, F8 depth reconstruction, F9 recenter",supported,installed,worldScale,hudScale,requested);
    Log("CorrectDepthRays=%d rayLayout=3 native-compatible",int(correctDepth.load()));
    Log("CorrectTiledLighting=%d layout=2 tracked DX12 eye-space light bounds, pure eye frustum and native bias correction",int(correctTiledLights.load()));
    Log("temporalLayout=2 UseRenderedCameraHistory=%d: actual previous rendered eye cameras, native jitter, mode/recenter history reset",int(useRenderedCameraHistory.load()));
}
}
void SetChannel(Transport::Header* value) {
    std::lock_guard lock(cameraMutex);channel=value;if(!value){tracking={};referenceValid=false;temporalHistory.Reset();stateCameras={};dx12StateBindings=false;}
}
void EnableDx12Bindings(bool enabled){dx12StateBindings=enabled;}
int StereoEye() {
    // Native eye state remains valid in virtual-screen mode and menu worlds.
    // Scope it to Draw so unrelated offscreen/mono work cannot pick an eye.
    return nativeEye;
}
int TemporalState(){return nativeEye<0?-1:(drawing.active?1:0)|(temporalReset?2:0);}
#ifdef RISE_TEMPORAL_PROBE
bool WorkerCameraProbe(void* image) {
    auto base=static_cast<unsigned char*>(image);executableBase=reinterpret_cast<uintptr_t>(base);
    auto setter=reinterpret_cast<SetProjection>(base+0x280f70);
    auto stereo=reinterpret_cast<Stereo>(base+0x2b3cd0);
    if(MH_CreateHook(reinterpret_cast<void*>(setter),reinterpret_cast<void*>(&SetProjectionHook),reinterpret_cast<void**>(&originalSetProjection))!=MH_OK ||
       MH_CreateHook(reinterpret_cast<void*>(stereo),reinterpret_cast<void*>(&StereoHook),reinterpret_cast<void**>(&originalStereo))!=MH_OK ||
       MH_EnableHook(reinterpret_cast<void*>(setter))!=MH_OK || MH_EnableHook(reinterpret_cast<void*>(stereo))!=MH_OK)return false;
    // Native clone's ABI and eye copy are checked against the actual image.
    // Mock its resource/refcount work only; execute production binding logic.
    originalCloneState=[](void* dst,const void* src){memcpy(dst,src,0x1400);};
    alignas(16) unsigned char scene[0x600]{},source[0x1400]{},copies[2][0x1400]{};
    CameraMath::Matrix p;p.m[0]=p.m[5]=1;p.m[10]=1.0001f;p.m[11]=1;p.m[14]=-5;
    memcpy(scene+0x4b0,p.m,64);
    Snapshot snap;snap.active=true;snap.tracking.valid=1;snap.tracking.id=501;snap.tracking.head.orientation.w=1;
    for(unsigned eye=0;eye<2;eye++) {
        auto& e=snap.tracking.eyes[eye];e.pose.orientation.w=1;e.pose.position.x=eye?.032f:-.032f;
        e.left=eye?-.9f:-.7f;e.right=eye?.7f:.9f;e.up=.9f;e.down=-.7f;
    }
    dx12StateBindings=true;frame=1;
    {std::lock_guard lock(cameraMutex);scenes.Store(scene,snap,2);tracking=snap.tracking;tracking.id=999;}
    setter(source,reinterpret_cast<const CameraMath::Matrix*>(scene+0x4b0));
    if(memcmp(source+0xd50,p.m,64))return false; // actual native setter ran
    source[0x13c1]=1;*reinterpret_cast<float*>(source+0x13b0)=.022f;
    CameraMath::Matrix results[2];bool workersOk=true;
    for(unsigned eye=0;eye<2;eye++) {
        source[0x13c2]=eye==0;
        CloneStateHook(copies[eye],source);
        std::thread worker([&,eye]{workerProbeState=copies[eye];results[eye]=p;stereo(results[eye].m,eye==0,.022f,4.881f);workerProbeState=nullptr;});
        worker.join();
        auto expected=CameraMath::EyeProjection(p,snap.tracking,eye,worldScale);
        for(unsigned i=0;i<16;i++)if(std::abs(results[eye].m[i]-expected.m[i])>.000001f)workersOk=false;
    }
    // An unrelated perspective camera must clear a reused state, and a mono
    // state must not acquire a camera just because the worker binding exists.
    setter(copies[0],&p);workerProbeState=copies[0];auto unbound=p;stereo(unbound.m,true,.022f,4.881f);
    auto native=p;originalStereo(native.m,true,.022f,4.881f);
    workersOk=workersOk&&!memcmp(unbound.m,native.m,64);
    copies[1][0x13c1]=0;workerProbeState=copies[1];auto mono=p;stereo(mono.m,false,.022f,4.881f);
    native=p;originalStereo(native.m,false,.022f,4.881f);workersOk=workersOk&&!memcmp(mono.m,native.m,64);
    workerProbeState=nullptr;
    {std::lock_guard lock(cameraMutex);stateCameras.Complete(5);}
    workerProbeState=source;auto expired=p;stereo(expired.m,true,.022f,4.881f);workerProbeState=nullptr;
    native=p;originalStereo(native.m,true,.022f,4.881f);workersOk=workersOk&&!memcmp(expired.m,native.m,64);
    dx12StateBindings=false;
    MH_DisableHook(reinterpret_cast<void*>(setter));MH_RemoveHook(reinterpret_cast<void*>(setter));
    MH_DisableHook(reinterpret_cast<void*>(stereo));MH_RemoveHook(reinterpret_cast<void*>(stereo));
    originalSetProjection=nullptr;originalStereo=nullptr;originalCloneState=nullptr;
    {std::lock_guard lock(cameraMutex);scenes={};stateCameras={};}
    return workersOk&&workerProjections.load()==2&&stateClones.load()==2;
}
bool SetPreviousProbe(void* base,const CameraMath::Matrix& unjittered,const CameraMath::Matrix& stereo,bool ready) {
    executableBase=reinterpret_cast<uintptr_t>(base);
    previousUnjittered=unjittered;previousStereo=stereo;previousReady=ready;
    if(originalSetPrevious)return true;
    if(MH_Initialize()!=MH_OK)return false;
    auto target=static_cast<unsigned char*>(base)+0x280d30;
    return MH_CreateHook(target,reinterpret_cast<void*>(&SetPreviousHook),reinterpret_cast<void**>(&originalSetPrevious))==MH_OK && MH_EnableHook(target)==MH_OK;
}
bool TiledLightingProbe(void* image) {
    auto base=static_cast<unsigned char*>(image);executableBase=reinterpret_cast<uintptr_t>(base);
    auto write=[](void* out,const void* data,size_t size){DWORD old{};if(!VirtualProtect(out,size,PAGE_EXECUTE_READWRITE,&old))return false;memcpy(out,data,size);FlushInstructionCache(GetCurrentProcess(),out,size);DWORD unused{};VirtualProtect(out,size,old,&unused);return true;};
    const unsigned char entry[]={0x48,0x83,0xec,0x28},exit[]={0x48,0x83,0xc4,0x28,0xc3};
    const unsigned char invCall[]={0xe8,0x38,0x1f,0xf2,0xff},stereoCall[]={0xe8,0x4a,0x50,0xfc,0xff},multiplyCall[]={0xe8,0xce,0xdf,0xf2,0xff};
    if(memcmp(base+0x2c2243,invCall,5) || memcmp(base+0x2b70e1,stereoCall,5) || memcmp(base+0x2b6ffd,multiplyCall,5))return false;
    for(unsigned call:{0x2c2243u,0x2b70e1u,0x2b6ffdu})if(!write(base+call-4,entry,4) || !write(base+call+5,exit,5))return false;
    auto inverse=reinterpret_cast<InvertMatrix>(base+0x1e4180);
    auto stereo=reinterpret_cast<GetStereo>(base+0x27c130);
    auto multiply=reinterpret_cast<MultiplyMatrix>(base+0x1e4fd0);
    auto invokeInverse=reinterpret_cast<InvertMatrix>(base+0x2c223f);
    auto invokeStereo=reinterpret_cast<GetStereo>(base+0x2b70dd);
    auto invokeMultiply=reinterpret_cast<MultiplyMatrix>(base+0x2b6ff9);
    if(MH_CreateHook(reinterpret_cast<void*>(inverse),reinterpret_cast<void*>(&TiledInverseHook),reinterpret_cast<void**>(&originalInvertMatrix))!=MH_OK ||
       MH_CreateHook(reinterpret_cast<void*>(stereo),reinterpret_cast<void*>(&GetStereoHook),reinterpret_cast<void**>(&originalGetStereo))!=MH_OK ||
       MH_CreateHook(reinterpret_cast<void*>(multiply),reinterpret_cast<void*>(&TiledMultiplyHook),reinterpret_cast<void**>(&originalMultiplyMatrix))!=MH_OK ||
       MH_EnableHook(reinterpret_cast<void*>(inverse))!=MH_OK || MH_EnableHook(reinterpret_cast<void*>(stereo))!=MH_OK || MH_EnableHook(reinterpret_cast<void*>(multiply))!=MH_OK)return false;
    Snapshot snap;snap.active=true;snap.tracking.valid=1;snap.tracking.id=601;snap.tracking.head.orientation.w=1;
    for(unsigned eye=0;eye<2;eye++){auto& e=snap.tracking.eyes[eye];e.pose.orientation={0,std::sin(.02f),0,std::cos(.02f)};e.pose.position={eye?.032f:-.032f,.002f,-.003f};e.left=eye?-.8f:-.7f;e.right=eye?.65f:.9f;e.up=.85f;e.down=-.7f;}
    alignas(16) unsigned char state[0x1400]{},data[160]{};
    state[0x13c1]=1;workerProbeState=state;dx12StateBindings=true;correctTiledLights=true;frame=1;
    CameraMath::Matrix p;p.m[0]=1.036349f;p.m[5]=.900151f;p.m[10]=1.00002f;p.m[11]=1;p.m[14]=-5.0001f;p.m[8]=.00013f;p.m[9]=-.0002f;
    auto lightWorld=CameraMath::Rotation({0,0,std::sin(.2f),std::cos(.2f)});lightWorld.m[12]=200;lightWorld.m[13]=-60;lightWorld.m[14]=500;
    auto headView=CameraMath::Rotation({std::sin(.1f),0,0,std::cos(.1f)});headView.m[12]=-100;headView.m[13]=20;headView.m[14]=-50;
    auto seed=[&](){memset(data,0x5a,sizeof(data));memcpy(data+16,p.m,64);};
    bool ok=true;
    for(unsigned eye=0;eye<2;eye++)for(bool worker:{false,true}) {
        drawing=worker?Snapshot{}:snap;{std::lock_guard lock(cameraMutex);stateCameras.Store(state,snap,2);}
        state[0x13c2]=eye==0;seed();auto input=p;invokeInverse(reinterpret_cast<float*>(data+80),input.m);
        auto expected=CameraMath::EyeFrustum(p,snap.tracking,eye);expected.m[8]+=p.m[8];expected.m[9]+=p.m[9];auto actual=CameraMath::Load(data+16);
        ok=ok && !memcmp(actual.m,expected.m,64) && !memcmp(input.m,p.m,64);
        auto identity=CameraMath::Multiply(actual,CameraMath::Load(data+80));
        for(unsigned i=0;i<16;i++)ok=ok && std::abs(identity.m[i]-(i%5==0?1.f:0.f))<.00001f;
        for(unsigned i=0;i<16;i++)ok=ok && data[i]==0x5a && data[144+i]==0x5a;
        ok=ok && !invokeStereo(state) && stereo(state) && state[0x13c1]==1;
        auto lightInput=lightWorld,viewInput=headView;CameraMath::Matrix eyeBounds;
        invokeMultiply(eyeBounds.m,viewInput.m,lightInput.m);
        auto expectedBounds=CameraMath::Multiply(CameraMath::Multiply(lightWorld,headView),CameraMath::InverseRigid(CameraMath::EyeWorld(snap.tracking,eye,worldScale)));
        for(unsigned i=0;i<16;i++)ok=ok && std::abs(eyeBounds.m[i]-expectedBounds.m[i])<.0001f;
        ok=ok && !memcmp(lightInput.m,lightWorld.m,64) && !memcmp(viewInput.m,headView.m,64);
        // Transforming the entire native box then applying a pure eye
        // projection must preserve the original geometry clip positions.
        auto clip=CameraMath::Multiply(eyeBounds,actual),geometry=CameraMath::Multiply(CameraMath::Multiply(lightWorld,headView),CameraMath::EyeProjection(p,snap.tracking,eye,worldScale));
        for(unsigned i=0;i<16;i++)ok=ok && std::abs(clip.m[i]-geometry.m[i])<.0002f;
        multiply(eyeBounds.m,headView.m,lightWorld.m);auto nativeBounds=CameraMath::Multiply(lightWorld,headView);
        for(unsigned i=0;i<16;i++)ok=ok && std::abs(eyeBounds.m[i]-nativeBounds.m[i])<.0001f;
        // An unrelated inverse call must never write backward into its
        // neighbouring allocation, even when a tracked camera is bound.
        seed();inverse(reinterpret_cast<float*>(data+80),p.m);ok=ok && !memcmp(data+16,p.m,64);
    }
    // F4/INI-off and F6/unbound paths retain exact native input/inverse.
    for(unsigned fallback=0;fallback<3;fallback++) {
        drawing={};correctTiledLights=fallback!=0;
        {std::lock_guard lock(cameraMutex);stateCameras={};if(fallback==0)stateCameras.Store(state,snap,2);}
        if(fallback==2)dx12StateBindings=false;
        seed();invokeInverse(reinterpret_cast<float*>(data+80),p.m);ok=ok && !memcmp(data+16,p.m,64) && invokeStereo(state);
        CameraMath::Matrix fallbackBounds;invokeMultiply(fallbackBounds.m,headView.m,lightWorld.m);auto expected=CameraMath::Multiply(lightWorld,headView);
        for(unsigned i=0;i<16;i++)ok=ok && std::abs(fallbackBounds.m[i]-expected.m[i])<.0001f;
    }
    workerProbeState=nullptr;drawing={};dx12StateBindings=false;correctTiledLights=true;
    MH_DisableHook(reinterpret_cast<void*>(inverse));MH_RemoveHook(reinterpret_cast<void*>(inverse));
    MH_DisableHook(reinterpret_cast<void*>(stereo));MH_RemoveHook(reinterpret_cast<void*>(stereo));
    MH_DisableHook(reinterpret_cast<void*>(multiply));MH_RemoveHook(reinterpret_cast<void*>(multiply));
    originalInvertMatrix=nullptr;originalGetStereo=nullptr;originalMultiplyMatrix=nullptr;
    {std::lock_guard lock(cameraMutex);stateCameras={};}
    return ok && tiledProjections.load()==4 && tiledBounds.load()==4 && tiledViewTransforms.load()==4;
}
#endif
Transport::RenderInfo OnPresent(uint64_t id,bool /*capture*/) {
    std::call_once(installOnce,Install);frame=id;Transport::RenderInfo result;
    {
        std::lock_guard lock(cameraMutex);result=completedPair;completedPair={};scenes.Complete(id);stateCameras.Complete(id);
        temporalHistory.Complete(id,result,completedReference,completedViews);completedViews={};
        bool f6=(GetAsyncKeyState(VK_F6)&0x8000)!=0,f7=(GetAsyncKeyState(VK_F7)&0x8000)!=0,f8=(GetAsyncKeyState(VK_F8)&0x8000)!=0,f9=(GetAsyncKeyState(VK_F9)&0x8000)!=0;

        const auto now=GetTickCount64();
        const auto tick=gameplayTickTime.load(std::memory_order_relaxed);
        const bool gameplay=tick && now-tick<250 && worldSceneTime && now-worldSceneTime<250;
        if(autoSwitch && gameplayHooks && autoView.Update(now,gameplay,MenuActive(),requested)) {
            ResetView();Log("AutoView tracking=%d frame=%llu",requested,id);
        }
        if(f6 && !f6Down && installed && GameFocused()){requested=!requested;ResetView();Log("F6 tracking=%d frame=%llu",requested,id);}
        if(f9 && !f9Down && GameFocused()){ResetView();Log("F9 recenter frame=%llu",id);}

        DWORD foregroundPid{};GetWindowThreadProcessId(GetForegroundWindow(),&foregroundPid);
        if(f7 && !f7Down && installed && foregroundPid==GetCurrentProcessId()) {
            bool enabled=!useRenderedCameraHistory.load(std::memory_order_relaxed);
            useRenderedCameraHistory.store(enabled,std::memory_order_relaxed);
            temporalHistory.Reset();historyResetFrame=id;
            historyStatus=(historyStatus+2u)^1u;
            Log("F7 UseRenderedCameraHistory=%d frame=%llu; temporal history reset",int(enabled),id);
        }
        if(f8 && !f8Down && installed && foregroundPid==GetCurrentProcessId()) {
            bool enabled=!correctDepth.load(std::memory_order_relaxed);
            correctDepth.store(enabled,std::memory_order_relaxed);
            depthStatus=(depthStatus+2u)^1u;
            temporalHistory.Reset();historyResetFrame=id;
            Log("F8 CorrectDepthRays=%d frame=%llu; comparison only, no capture",int(enabled),id);
        }
        Transport::WriteCameraHistoryStatus(channel,historyStatus);
        Transport::WriteDepthStatus(channel,depthStatus);
        f6Down=f6;f7Down=f7;f8Down=f8;f9Down=f9;
        if(!reader.Read(channel,tracking,GetTickCount64())){tracking={};referenceValid=false;temporalHistory.Reset();}
    }
    return result;
}
}
#include "RiseDx12CameraAbi.h"
extern "C" __declspec(dllexport) BOOL RiseCameraSetDx12Channel(Transport::Header* header) {
    if(header && !RiseCamera::Dx12Abi(reinterpret_cast<const unsigned char*>(GetModuleHandleW(nullptr))))return FALSE;
    EngineCamera::SetChannel(header);EngineCamera::EnableDx12Bindings(header!=nullptr);return TRUE;
}
extern "C" __declspec(dllexport) void RiseCameraPresent(uint64_t frame,BOOL capture,Transport::RenderInfo* output) {
    if(output)*output=EngineCamera::OnPresent(frame,capture!=FALSE);
}
extern "C" __declspec(dllexport) int RiseStereoEye(){return EngineCamera::StereoEye();}
extern "C" __declspec(dllexport) int RiseTemporalState(){return EngineCamera::TemporalState();}
