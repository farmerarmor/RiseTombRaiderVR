#pragma once
#include <windows.h>
#include <vector>
#include <cstdint>
namespace CameraHistoryLabel {
inline constexpr unsigned Width=640,Height=80;
inline const wchar_t* Text(uint32_t status) {
    if(status&0x80000000u)return status&1?L"F8: Depth reconstruction ON":L"F8: Depth reconstruction OFF";
    return status&1?L"F7: Camera history ON (new)":L"F7: Camera history OFF (previous)";
}
// Only called when the user changes mode, never for ordinary game frames.
inline bool Pixels(uint32_t status,std::vector<uint32_t>& output) {
    HDC dc=CreateCompatibleDC(nullptr);if(!dc)return false;
    BITMAPINFO info{};info.bmiHeader.biSize=sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth=Width;info.bmiHeader.biHeight=-int(Height);
    info.bmiHeader.biPlanes=1;info.bmiHeader.biBitCount=32;info.bmiHeader.biCompression=BI_RGB;
    void* data{};HBITMAP bitmap=CreateDIBSection(dc,&info,DIB_RGB_COLORS,&data,nullptr,0);
    HFONT font=CreateFontW(29,0,0,0,FW_SEMIBOLD,FALSE,FALSE,FALSE,DEFAULT_CHARSET,
                         OUT_DEFAULT_PRECIS,CLIP_DEFAULT_PRECIS,ANTIALIASED_QUALITY,DEFAULT_PITCH,L"Segoe UI");
    if(!bitmap || !font){if(bitmap)DeleteObject(bitmap);if(font)DeleteObject(font);DeleteDC(dc);return false;}
    auto oldBitmap=SelectObject(dc,bitmap),oldFont=SelectObject(dc,font);
    RECT rect{0,0,int(Width),int(Height)};
    HBRUSH background=CreateSolidBrush(RGB(24,24,24));FillRect(dc,&rect,background);DeleteObject(background);
    SetBkMode(dc,TRANSPARENT);SetTextColor(dc,RGB(255,255,255));
    bool ok=DrawTextW(dc,Text(status),-1,&rect,DT_SINGLELINE|DT_CENTER|DT_VCENTER|DT_NOPREFIX)>0;
    GdiFlush();output.assign(static_cast<uint32_t*>(data),static_cast<uint32_t*>(data)+Width*Height);
    // The label is grayscale; GDI BGRA and the XR RGBA swapchain agree.
    for(auto& pixel:output)pixel|=0xff000000;
    SelectObject(dc,oldFont);SelectObject(dc,oldBitmap);DeleteObject(font);DeleteObject(bitmap);DeleteDC(dc);
    return ok;
}
}
