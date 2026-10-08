#include "DisplaySettings.h"
#include <mutex>
namespace HeadsetDisplay {
namespace {Settings settings{};std::once_flag once;}
void Install() {
    std::call_once(once,[]{
        // Called from AMD interface creation, outside DllMain, before mode
        // enumeration and swapchain allocation. The proxy owns the one query.
        auto proxy=GetModuleHandleW(L"d3d11.dll");
        if(proxy) {
            auto query=reinterpret_cast<BOOL(*)(Settings*)>(GetProcAddress(proxy,"RiseDisplaySettings"));
            if(!query || !query(&settings))settings={};
        }
    });
}
bool Active(){return Valid(settings);}
Settings Current(){return settings;}
}
