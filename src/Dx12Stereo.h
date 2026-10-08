#pragma once
#include <dxgi1_5.h>
#ifdef RISE_DX12_PROBE
#include "DisplaySettings.h"
#include "SharedPair.h"
#endif
namespace Dx12Stereo {
using CreateForHwnd=HRESULT(WINAPI*)(IDXGIFactory2*,IUnknown*,HWND,const DXGI_SWAP_CHAIN_DESC1*,const DXGI_SWAP_CHAIN_FULLSCREEN_DESC*,IDXGIOutput*,IDXGISwapChain1**);
// Called only on the game's own factory/queue, never on a startup probe device.
HRESULT Create(CreateForHwnd native,IDXGIFactory2* factory,IUnknown* queue,HWND window,const DXGI_SWAP_CHAIN_DESC1* desc,const DXGI_SWAP_CHAIN_FULLSCREEN_DESC* fullscreen,IDXGIOutput* output,IDXGISwapChain1** result);
#ifdef RISE_DX12_PROBE
void SetProbeDisplay(HeadsetDisplay::Settings settings);
void SetProbeCamera(BOOL(*channel)(Transport::Header*),void(*present)(uint64_t,BOOL,Transport::RenderInfo*));
#endif
}
