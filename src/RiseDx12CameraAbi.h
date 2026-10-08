#pragma once
#include <windows.h>
#include <cstdint>
#include <cstring>
namespace RiseCamera {
inline bool Dx12Abi(const unsigned char* base) {
    auto dos=reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    if(dos->e_magic!=IMAGE_DOS_SIGNATURE)return false;
    auto nt=reinterpret_cast<const IMAGE_NT_HEADERS64*>(base+dos->e_lfanew);
    if(nt->Signature!=IMAGE_NT_SIGNATURE || nt->FileHeader.Machine!=IMAGE_FILE_MACHINE_AMD64 ||
       nt->FileHeader.TimeDateStamp!=0x632d2d99 || nt->OptionalHeader.SizeOfImage!=0x37f0000)return false;
    // PCDX12RenderDevice uses the common scene constructor and supplies its
    // thread-local render state through the same slot consumed by DrawHook.
    auto table=reinterpret_cast<const uintptr_t*>(base+0xd33b00);
    if(table[0xb8/8]!=uintptr_t(base+0x297970) || table[0x3c8/8]!=uintptr_t(base+0x2b4e10))return false;
    const unsigned char getter[]={0x8b,0x0d,0x32,0x22,0xbc,0x02,0x65,0x48,0x8b,0x04,0x25,0x58,0,0,0,
        0xba,0x68,0x81,0,0,0x48,0x8b,0x04,0xc8,0x48,0x8b,0x04,0x02,0xc3};
    const unsigned char setter[]={0x0f,0x28,0x91,0x60,0x0d,0,0,0x0f,0xc2,0x52,0x10,0x04};
    const unsigned char eyeCopy[]={0x0f,0xb6,0x83,0xc1,0x13,0,0,0x88,0x86,0xc1,0x13,0,0,
        0x0f,0xb6,0x83,0xc2,0x13,0,0,0x88,0x86,0xc2,0x13,0,0};
    auto stateTable=reinterpret_cast<const uintptr_t*>(base+0xd341b0);
    return !memcmp(base+0x2b4e10,getter,sizeof(getter)) &&
        stateTable[1]==uintptr_t(base+0x273bf0) &&
        !memcmp(base+0x280f70,setter,sizeof(setter)) && !memcmp(base+0x2740f4,eyeCopy,sizeof(eyeCopy));
}
}
