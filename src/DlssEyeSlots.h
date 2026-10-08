#pragma once
#include <utility>
namespace DlssStereo {
// Native NGX owns four handle/state pairs at +28, stride 16. DX11 normally
// uses pair zero and exchanges handles only. DX12 selects both the state and
// GPU node by index, so its whole pair must be selected without changing the
// native GPU index. All pairs participate in native invalidation/destruction.
inline void*& Handle(void* self, unsigned index) {
    return *reinterpret_cast<void**>(static_cast<unsigned char*>(self)+0x28+index*16);
}
inline bool Dx12(void* self) {return static_cast<unsigned char*>(self)[0xa]!=0;}
struct Dx12HistorySelection {
    void* self;bool exchanged;
    Dx12HistorySelection(void* object,bool enabled):self(object),exchanged(enabled) {
        if(exchanged)Exchange();
    }
    void Exchange() {
        std::swap(Handle(self,0),Handle(self,1));
        auto bytes=static_cast<unsigned char*>(self);
        // Include the entire native state word and its padding.
        std::swap(*reinterpret_cast<unsigned long long*>(bytes+0x30),
                  *reinterpret_cast<unsigned long long*>(bytes+0x40));
    }
    ~Dx12HistorySelection(){if(exchanged)Exchange();}
    Dx12HistorySelection(const Dx12HistorySelection&)=delete;
    Dx12HistorySelection& operator=(const Dx12HistorySelection&)=delete;
};
inline unsigned ContextIndex(bool dx12, unsigned nativeIndex, int eye) {
    return !dx12 && nativeIndex==0 && eye>=0 && eye<2 ? unsigned(eye) : nativeIndex;
}
struct HandleSelection {
    void* self;bool exchanged;
    HandleSelection(void* object, unsigned index):self(object),exchanged(!Dx12(object) && index==1) {
        if(exchanged)std::swap(Handle(self,0),Handle(self,1));
    }
    ~HandleSelection(){if(exchanged)std::swap(Handle(self,0),Handle(self,1));}
    HandleSelection(const HandleSelection&)=delete;
    HandleSelection& operator=(const HandleSelection&)=delete;
};
}
