#pragma once
#include <Windows.h>
#include "Services/TranslationService.h"
namespace TranslationOverlayWindow {
struct Anchor {
    RECT bounds{}, client{};
    HWND source=nullptr;
    DWORD thread=0, process=0;
    UINT dpi=0;
};
Anchor CaptureAnchor(RECT selection);
bool Render(HBITMAP original, const std::vector<TranslationService::Region>& regions,
            HBITMAP& translated, std::wstring& error, size_t* retained=nullptr);
bool Show(HWND owner, HBITMAP original, const std::vector<TranslationService::Region>& regions,
          const Anchor& anchor, std::wstring& error, size_t* retained=nullptr, bool* openComparison=nullptr);
}
