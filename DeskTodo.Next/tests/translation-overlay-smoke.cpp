#include "Window/TranslationOverlayWindow.h"
#include <iostream>
#include <stdexcept>
#include <thread>
#include <atomic>
namespace {
LRESULT CALLBACK FixtureProc(HWND window,UINT msg,WPARAM wp,LPARAM lp) {
    if (msg==WM_PAINT) {
        PAINTSTRUCT paint{}; HDC dc=BeginPaint(window,&paint);
        FillRect(dc,&paint.rcPaint,GetSysColorBrush(COLOR_WINDOW));
        auto image=reinterpret_cast<HBITMAP>(GetWindowLongPtrW(window,GWLP_USERDATA));
        if (image) {
            HDC src=CreateCompatibleDC(dc); auto old=SelectObject(src,image);
            BitBlt(dc,17,16,600,240,src,0,0,SRCCOPY); SelectObject(src,old); DeleteDC(src);
        }
        EndPaint(window,&paint); return 0;
    }
    return DefWindowProcW(window,msg,wp,lp);
}
RECT InkBounds(HDC dc, RECT area, COLORREF background) {
    RECT ink{area.right,area.bottom,area.left,area.top};
    for (int y=area.top;y<area.bottom;++y) for (int x=area.left;x<area.right;++x) {
        COLORREF c=GetPixel(dc,x,y);
        if (std::abs(GetRValue(c)-GetRValue(background))<45) continue;
        ink.left=(std::min<LONG>)(ink.left,x); ink.right=(std::max<LONG>)(ink.right,x+1);
        ink.top=(std::min<LONG>)(ink.top,y); ink.bottom=(std::max<LONG>)(ink.bottom,y+1);
    }
    return ink;
}
bool ScaleFixture(int dpi) {
    HDC screen=GetDC(nullptr),dc=CreateCompatibleDC(screen);
    HBITMAP image=CreateCompatibleBitmap(screen,600,150);
    ReleaseDC(nullptr,screen);
    auto old=SelectObject(dc,image);
    RECT page{0,0,600,150}, label{16,8,290,85}, neighbor{280,8,550,85};
    HBRUSH brush=CreateSolidBrush(RGB(27,32,37)); FillRect(dc,&page,brush); DeleteObject(brush);
    auto font=CreateFontW(-MulDiv(21,dpi,96),0,0,0,FW_NORMAL,FALSE,FALSE,FALSE,DEFAULT_CHARSET,
        OUT_DEFAULT_PRECIS,CLIP_DEFAULT_PRECIS,ANTIALIASED_QUALITY,DEFAULT_PITCH,L"Segoe UI");
    auto oldFont=SelectObject(dc,font);
    SetTextColor(dc,RGB(235,245,240)); SetBkMode(dc,TRANSPARENT);
    TextOutW(dc,42,19,L"Save file",9); TextOutW(dc,323,19,L"Settings",8);
    GdiFlush();
    RECT before=InkBounds(dc,label,RGB(27,32,37));
    SelectObject(dc,oldFont); SelectObject(dc,old); DeleteObject(font);
    std::vector<TranslationService::Region> lines{{label,L"Save file",L"保存",1},{neighbor,L"Settings",std::wstring(200,L'字'),1}};
    std::wstring error; HBITMAP output=nullptr; size_t retained=0;
    bool ok=TranslationOverlayWindow::Render(image,lines,output,error,&retained);
    if (ok) {
        SelectObject(dc,output); RECT after=InkBounds(dc,label,RGB(27,32,37));
        HDC source=CreateCompatibleDC(nullptr); auto previous=SelectObject(source,image);
        ok=retained==1 && std::abs(after.left-before.left)<=1 && std::abs(after.top-before.top)<=1 &&
            std::abs(after.bottom-before.bottom)<=1 && after.right<before.right;
        for (int y=neighbor.top;y<neighbor.bottom && ok;++y) for (int x=neighbor.left;x<neighbor.right;++x)
            if (GetPixel(dc,x,y)!=GetPixel(source,x,y)) { ok=false; break; }
        SelectObject(source,previous); DeleteDC(source); SelectObject(dc,old); DeleteObject(output);
    }
    DeleteDC(dc); DeleteObject(image); return ok;
}
}
int main(int argc,char** argv) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    for (const int dpi : {96,120,144,192}) if (!ScaleFixture(dpi)) { std::cerr<<"Ink alignment failure at "<<dpi<<" DPI\n"; return 6; }
    HDC screen=GetDC(nullptr),dc=CreateCompatibleDC(screen);
    HBITMAP bitmap=CreateCompatibleBitmap(screen,600,240); ReleaseDC(nullptr,screen);
    auto old=SelectObject(dc,bitmap); RECT background{0,0,600,240};
    FillRect(dc,&background,GetSysColorBrush(COLOR_WINDOW));
    SetTextColor(dc,RGB(0,0,0)); TextOutW(dc,30,30,L"Hello world!",12); TextOutW(dc,330,30,L"Keep layout",11);
    SelectObject(dc,old); DeleteDC(dc); GdiFlush();
    std::vector<TranslationService::Region> regions{{{20,20,260,80},L"Hello world!",L"你好，世界！",1},
        {{320,20,570,80},L"Keep layout",L"保持排版",1}};
    HBITMAP translated=nullptr; std::wstring error;
    if (!TranslationOverlayWindow::Render(bitmap,regions,translated,error)) { std::wcerr<<error; return 1; }
    HDC originalDc=CreateCompatibleDC(nullptr),translatedDc=CreateCompatibleDC(nullptr);
    auto a=SelectObject(originalDc,bitmap),b=SelectObject(translatedDc,translated);
    int checked=0;
    for (int y=0;y<240;y+=3) for (int x=0;x<600;x+=3) {
        POINT p{x,y}; bool inside=false; for (const auto& r:regions) inside=inside||PtInRect(&r.bounds,p);
        if (!inside) { ++checked; if (GetPixel(originalDc,x,y)!=GetPixel(translatedDc,x,y)) return 2; }
    }
    SelectObject(originalDc,a); SelectObject(translatedDc,b); DeleteDC(originalDc); DeleteDC(translatedDc); DeleteObject(translated);
    regions[1].bounds=regions[0].bounds;
    if (TranslationOverlayWindow::Render(bitmap,regions,translated,error)) return 3;
    regions.resize(1); regions[0].translated=std::wstring(2000,L'长'); regions[0].bounds={10,10,30,20};
    if (TranslationOverlayWindow::Render(bitmap,regions,translated,error)) return 4;
    if(argc>1&&std::string(argv[1])=="--window") {
        regions={{{20,20,260,80},L"Hello world!",L"你好，世界！",1},{{320,20,570,80},L"Keep layout",L"保持排版",1}};
        WNDCLASSW fixture{};
        fixture.lpfnWndProc=FixtureProc; fixture.hInstance=GetModuleHandleW(nullptr);
        fixture.lpszClassName=L"DeskTodoOverlaySourceFixture"; RegisterClassW(&fixture);
        HWND source=CreateWindowExW(WS_EX_TOPMOST,fixture.lpszClassName,L"Placement fixture",WS_POPUP|WS_VISIBLE,
            20,45,635,275,nullptr,nullptr,fixture.hInstance,nullptr);
        SetWindowLongPtrW(source,GWLP_USERDATA,reinterpret_cast<LONG_PTR>(bitmap));
        RedrawWindow(source,nullptr,nullptr,RDW_INVALIDATE|RDW_UPDATENOW);
        auto anchor=TranslationOverlayWindow::CaptureAnchor({37,61,637,301});
        if (anchor.source!=source) return 7;
        HWND owner=CreateWindowExW(0,L"STATIC",L"Editor fixture",WS_POPUP|WS_VISIBLE,30,50,640,300,nullptr,nullptr,nullptr,nullptr);
        const DWORD uiThread=GetCurrentThreadId();std::atomic<bool> aligned{false};
        std::thread driver([&]{
            for(int attempt=0;attempt<300;++attempt){
                HWND window=FindWindowW(L"DeskTodoTranslationOverlay",nullptr);DWORD pid=0;
                if(window)GetWindowThreadProcessId(window,&pid);
                if(window&&pid==GetCurrentProcessId()&&IsWindowVisible(window)) {
                    RECT rect{};GetWindowRect(window,&rect);
                    bool initial=rect.left==37&&rect.top==61&&rect.right-rect.left==600&&rect.bottom-rect.top==240&&!IsWindowVisible(owner);
                    SetWindowPos(source,nullptr,61,78,0,0,SWP_NOSIZE|SWP_NOZORDER|SWP_NOACTIVATE);
                    SendMessageW(window,WM_TIMER,1,0); GetWindowRect(window,&rect);
                    aligned=initial&&rect.left==78&&rect.top==94&&rect.right-rect.left==600&&rect.bottom-rect.top==240;
                    PostMessageW(window,WM_KEYDOWN,VK_ESCAPE,0);return;
                }
                Sleep(10);
            }
            PostThreadMessageW(uiThread,WM_QUIT,1,0);
        });
        const bool shown=TranslationOverlayWindow::Show(owner,bitmap,regions,anchor,error);
        driver.join(); if(!shown||!aligned||!IsWindowVisible(owner)){std::wcerr<<error;return 5;}
        auto uncertain=regions;
        for (auto& r:uncertain) r.needsReview=true;
        bool readFull=false;
        std::thread reader([&] {
            for (int i=0;i<200;++i) {
                HWND w=FindWindowW(L"DeskTodoTranslationOverlay",nullptr);
                DWORD pid=0; GetWindowThreadProcessId(w,&pid);
                HWND edit=w ? FindWindowExW(w,nullptr,L"EDIT",nullptr) : nullptr;
                if (pid==GetCurrentProcessId() && edit && IsWindowVisible(edit)) {
                    wchar_t text[128]{}; GetWindowTextW(edit,text,128);
                    SendMessageW(w,WM_KEYDOWN,VK_SPACE,0);
                    bool original=!IsWindowVisible(edit);
                    SendMessageW(w,WM_KEYDOWN,VK_SPACE,0);
                    readFull=original && IsWindowVisible(edit) && wcsstr(text,L"保持排版");
                    PostMessageW(w,WM_KEYDOWN,VK_ESCAPE,0); return;
                }
                Sleep(10);
            }
            PostThreadMessageW(uiThread,WM_QUIT,1,0);
        });
        size_t retained=0;
        bool fallback=TranslationOverlayWindow::Show(owner,bitmap,uncertain,anchor,error,&retained);
        reader.join();
        if (!fallback || retained!=2 || !readFull) return 10;
        SetWindowLongPtrW(source,GWLP_USERDATA,0);
        RedrawWindow(source,nullptr,nullptr,RDW_INVALIDATE|RDW_UPDATENOW);
        auto closeUnexpected=std::thread([]{
            for(int attempt=0;attempt<50;++attempt){
                HWND overlay=FindWindowW(L"DeskTodoTranslationOverlay",nullptr);
                DWORD pid=0; GetWindowThreadProcessId(overlay,&pid);
                if(pid==GetCurrentProcessId() && IsWindowVisible(overlay)) {PostMessageW(overlay,WM_CLOSE,0,0);return;}
                Sleep(10);
            }
        });
        bool stale=TranslationOverlayWindow::Show(owner,bitmap,regions,anchor,error);
        closeUnexpected.join();
        if(stale || error.empty() || !IsWindowVisible(owner)) return 9;
        SetWindowPos(source,nullptr,61,78,620,272,SWP_NOZORDER|SWP_NOACTIVATE);
        if(TranslationOverlayWindow::Show(owner,bitmap,regions,anchor,error) || error.empty()) return 8;
        DestroyWindow(owner); DestroyWindow(source);
        std::cout<<"Overlay follows source movement, hides/restores editor and rejects changed content and resized sources.\n";
    }
    DeleteObject(bitmap);
    std::cout<<"Overlay: glyph alignment at 96/120/144/192 DPI, partial placement and "<<checked<<" unchanged outside pixels passed.\n";
    return 0;
}
