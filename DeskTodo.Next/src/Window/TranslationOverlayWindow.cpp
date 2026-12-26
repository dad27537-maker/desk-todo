#include "TranslationOverlayWindow.h"
#include <objidl.h>
#include <gdiplus.h>
#include <dwmapi.h>
#include <algorithm>
#include <vector>
#include <cmath>
#undef min
#undef max

namespace {
struct GraphicsSession {
    ULONG_PTR token = 0;
    GraphicsSession() { Gdiplus::GdiplusStartupInput input; Gdiplus::GdiplusStartup(&token,&input,nullptr); }
    ~GraphicsSession() { if (token) Gdiplus::GdiplusShutdown(token); }
};
struct Context {
    HBITMAP original=nullptr, translated=nullptr;
    bool showOriginal=false, dragging=false, moved=false, detached=false, invalidated=false;
    TranslationOverlayWindow::Anchor anchor;
    HWND readingText=nullptr;
    HFONT readingFont=nullptr;
    bool comparison=false;
    size_t retained=0;
    POINT start{}, location{};
    ~Context() { if (original) DeleteObject(original); if (translated) DeleteObject(translated); if (readingFont) DeleteObject(readingFont); }
};
bool ScreenClient(HWND source, RECT& rect) {
    POINT origin{};
    if (!GetClientRect(source,&rect) || !ClientToScreen(source,&origin)) return false;
    OffsetRect(&rect,origin.x,origin.y); return true;
}
bool Resolve(const TranslationOverlayWindow::Anchor& anchor, RECT& screen) {
    screen=anchor.bounds;
    if (!anchor.source) return true;
    RECT client{}; DWORD pid=0;
    if (GetWindowThreadProcessId(anchor.source,&pid)!=anchor.thread || pid!=anchor.process ||
        !IsWindowVisible(anchor.source) || IsIconic(anchor.source) || GetDpiForWindow(anchor.source)!=anchor.dpi ||
        !ScreenClient(anchor.source,client) || client.right-client.left!=anchor.client.right-anchor.client.left ||
        client.bottom-client.top!=anchor.client.bottom-anchor.client.top) return false;
    OffsetRect(&screen,client.left-anchor.client.left,client.top-anchor.client.top); return true;
}
// Moving a window preserves client coordinates; scrolling a document may not.
// Compare a few original text patches after the editor is out of the way.
bool SourceStillMatches(HBITMAP original,const RECT& screenBounds,const std::vector<TranslationService::Region>& regions) {
    constexpr int width=96,height=24;
    BITMAPINFO info{}; info.bmiHeader={sizeof(BITMAPINFOHEADER),width*2,-height,1,32,BI_RGB};
    BYTE* pixels=nullptr;
    HDC screen=GetDC(nullptr), source=CreateCompatibleDC(screen), samples=CreateCompatibleDC(screen);
    HBITMAP bitmap=CreateDIBSection(samples,&info,DIB_RGB_COLORS,reinterpret_cast<void**>(&pixels),nullptr,0);
    auto oldSource=SelectObject(source,original),oldSamples=SelectObject(samples,bitmap);
    bool matches=screen && source && samples && bitmap && oldSource && oldSamples;
    SetStretchBltMode(samples,HALFTONE);
    SetBrushOrgEx(samples,0,0,nullptr);
    BITMAP image{}; GetObjectW(original,sizeof(image),&image);
    RECT page{0,0,image.bmWidth,image.bmHeight};
    const size_t step=(regions.size()+7)/8;
    for (size_t n=0; matches && n<regions.size(); n+=step) {
        RECT r{};
        if (!IntersectRect(&r,&regions[n].bounds,&page)) continue;
        const int w=r.right-r.left,h=r.bottom-r.top;
        matches=StretchBlt(samples,0,0,width,height,source,r.left,r.top,w,h,SRCCOPY) &&
            StretchBlt(samples,width,0,width,height,screen,screenBounds.left+r.left,screenBounds.top+r.top,w,h,SRCCOPY);
        if (!matches) break;
        GdiFlush();
        double sum=0, squared=0, difference=0;
        for (int y=0;y<height;++y) for (int x=0;x<width;++x) {
            auto p=pixels+(y*2*width+x)*4;
            auto grey=[](const BYTE* c){ return (c[0]*29+c[1]*150+c[2]*77)/256; };
            const int a=grey(p), delta=a-grey(p+width*4);
            sum+=a; squared+=a*a; difference+=delta*delta;
        }
        constexpr int count=width*height;
        const double variance=squared-sum*sum/count;
        matches=difference<=variance*.5+count*100;
    }
    if (oldSource) SelectObject(source,oldSource);
    if (oldSamples) SelectObject(samples,oldSamples);
    if (bitmap) DeleteObject(bitmap);
    if (source) DeleteDC(source);
    if (samples) DeleteDC(samples);
    if (screen) ReleaseDC(nullptr,screen);
    return matches;
}
RECT DisplayBounds(const Context& context,RECT r) {
    if (context.readingText && !context.showOriginal) {
        MONITORINFO mi{sizeof(mi)};
        GetMonitorInfoW(MonitorFromRect(&r,MONITOR_DEFAULTTONEAREST),&mi);
        int dpi=GetDpiForWindow(context.readingText);
        const int w=std::min<LONG>(mi.rcWork.right-mi.rcWork.left,std::clamp<LONG>(r.right-r.left,MulDiv(300,dpi,96),MulDiv(680,dpi,96)));
        const int h=std::min<LONG>(mi.rcWork.bottom-mi.rcWork.top,std::clamp<LONG>(r.bottom-r.top,MulDiv(108,dpi,96),MulDiv(320,dpi,96)));
        r.left=std::clamp<LONG>(r.left,mi.rcWork.left,mi.rcWork.right-w);
        r.top=std::clamp<LONG>(r.top,mi.rcWork.top,mi.rcWork.bottom-h);
        r.right=r.left+w; r.bottom=r.top+h;
    }
    return r;
}
void Toggle(HWND window,Context& context) {
    context.showOriginal=!context.showOriginal;
    if (context.readingText) {
        ShowWindow(context.readingText,context.showOriginal?SW_HIDE:SW_SHOWNA);
        RECT anchor{};
        if (Resolve(context.anchor,anchor)) {
            RECT r=DisplayBounds(context,anchor);
            SetWindowPos(window,nullptr,r.left,r.top,r.right-r.left,r.bottom-r.top,SWP_NOZORDER|SWP_NOACTIVATE);
        }
    }
    InvalidateRect(window,nullptr,TRUE);
}
LRESULT CALLBACK Proc(HWND window,UINT message,WPARAM wp,LPARAM lp) {
    auto* context=reinterpret_cast<Context*>(GetWindowLongPtrW(window,GWLP_USERDATA));
    if (message==WM_NCCREATE) { context=static_cast<Context*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams); SetWindowLongPtrW(window,GWLP_USERDATA,reinterpret_cast<LONG_PTR>(context)); }
    switch (message) {
    case WM_PAINT: {
        PAINTSTRUCT paint{}; HDC dc=BeginPaint(window,&paint),source=CreateCompatibleDC(dc);
        HBITMAP bitmap=context->showOriginal?context->original:context->translated;
        if (bitmap) {
            auto old=SelectObject(source,bitmap); BITMAP info{}; GetObjectW(bitmap,sizeof(info),&info);
            BitBlt(dc,0,0,info.bmWidth,info.bmHeight,source,0,0,SRCCOPY);
            SelectObject(source,old);
        } else {
            RECT rect{}; GetClientRect(window,&rect); FillRect(dc,&rect,GetSysColorBrush(COLOR_WINDOW));
            auto old=SelectObject(dc,context->readingFont);
            SetTextColor(dc,RGB(22,99,91)); SetBkMode(dc,TRANSPARENT);
            rect.left+=8; rect.bottom=MulDiv(32,GetDpiForWindow(window),96);
            DrawTextW(dc,L"选区译文   ·   空格对照原图",-1,&rect,DT_SINGLELINE|DT_VCENTER|DT_END_ELLIPSIS); SelectObject(dc,old);
        }
        DeleteDC(source); EndPaint(window,&paint); return 0;
    }
    case WM_SIZE:
        if (context && context->readingText) {
            int header=MulDiv(32,GetDpiForWindow(window),96);
            MoveWindow(context->readingText,8,header,std::max(1,LOWORD(lp)-16),std::max(1,HIWORD(lp)-header-6),TRUE);
        }
        return 0;
    case WM_LBUTTONDOWN: {
        context->dragging=true; context->moved=false; GetCursorPos(&context->start);
        RECT rect{}; GetWindowRect(window,&rect); context->location={rect.left,rect.top}; SetCapture(window); return 0;
    }
    case WM_MOUSEMOVE:
        if (context->dragging) { POINT point{}; GetCursorPos(&point);
            if (std::abs(point.x-context->start.x)>3||std::abs(point.y-context->start.y)>3) context->moved=true;
            if (context->moved) {
                context->detached=true;
                SetWindowPos(window,nullptr,context->location.x+point.x-context->start.x,context->location.y+point.y-context->start.y,0,0,SWP_NOSIZE|SWP_NOZORDER|SWP_NOACTIVATE);
            }
        } return 0;
    case WM_LBUTTONUP:
        if (context->dragging) { context->dragging=false; ReleaseCapture(); if (!context->moved) Toggle(window,*context); } return 0;
    case WM_RBUTTONUP: {
        HMENU menu=CreatePopupMenu();
        if (context->retained) {
            std::wstring status=std::to_wstring(context->retained)+L" 处保留原文，可在对照窗口查看";
            AppendMenuW(menu,MF_STRING|MF_GRAYED,0,status.c_str());
        }
        AppendMenuW(menu,MF_STRING,1,context->showOriginal?L"显示译图":L"查看原图");
        AppendMenuW(menu,MF_STRING,2,context->readingText?L"复制译文":L"复制译图");
        AppendMenuW(menu,MF_STRING,4,L"回到原文位置"); AppendMenuW(menu,MF_STRING,5,L"打开翻译对照");
        AppendMenuW(menu,MF_STRING,3,L"关闭贴译（Esc）");
        POINT p{}; GetCursorPos(&p); const auto action=TrackPopupMenu(menu,TPM_RETURNCMD|TPM_RIGHTBUTTON,p.x,p.y,0,window,nullptr); DestroyMenu(menu);
        if (action==1) Toggle(window,*context);
        if (action==2 && context->readingText) {
            SendMessageW(context->readingText,EM_SETSEL,0,-1); SendMessageW(context->readingText,WM_COPY,0,0);
        } else if (action==2) { HBITMAP copy=static_cast<HBITMAP>(CopyImage(context->translated,IMAGE_BITMAP,0,0,LR_CREATEDIBSECTION));
            if (copy && OpenClipboard(window)) { EmptyClipboard(); if (!SetClipboardData(CF_BITMAP,copy)) DeleteObject(copy); CloseClipboard(); } else if (copy) DeleteObject(copy);
        }
        if (action==4) { context->detached=false; SendMessageW(window,WM_TIMER,1,0); }
        if (action==5) { context->comparison=true; DestroyWindow(window); }
        if (action==3) DestroyWindow(window); return 0;
    }
    case WM_CAPTURECHANGED: context->dragging=false; return 0;
    case WM_TIMER:
        if (!context->detached && !context->dragging) {
            RECT desired{},current{};
            if (!Resolve(context->anchor,desired)) {
                context->invalidated=true; DestroyWindow(window); return 0;
            }
            GetWindowRect(window,&current);
            desired=DisplayBounds(*context,desired);
            if (!EqualRect(&desired,&current)) SetWindowPos(window,nullptr,desired.left,desired.top,
                desired.right-desired.left,desired.bottom-desired.top,SWP_NOZORDER|SWP_NOACTIVATE);
        }
        return 0;
    case WM_KEYDOWN:
        if (wp==VK_SPACE) { if (!(lp & (1LL<<30))) Toggle(window,*context); return 0; }
        if (wp==VK_ESCAPE) { DestroyWindow(window); return 0; } break;
    case WM_ERASEBKGND: return 1;
    case WM_CLOSE: DestroyWindow(window); return 0;
    }
    return DefWindowProcW(window,message,wp,lp);
}
}
namespace {
struct LineLayout {
    RECT ink{};
    RECT available{};
    COLORREF background = RGB(255,255,255), foreground = RGB(24,30,28);
    bool paint = false;
};

LineLayout LocateInk(const RECT& r, int width, int height, const BYTE* pixels) {
    LineLayout line;
    auto pixel = [&](int x, int y) {
        auto p = pixels + 4 * (static_cast<size_t>(y) * width + x);
        return RGB(p[2],p[1],p[0]);
    };
    std::vector<int> channels[3];
    auto sample = [&](int x, int y) {
        auto c = pixel(std::clamp(x,0,width-1),std::clamp(y,0,height-1));
        channels[0].push_back(GetRValue(c)); channels[1].push_back(GetGValue(c)); channels[2].push_back(GetBValue(c));
    };
    for (int x=r.left; x<r.right; x+=std::max(1L,(r.right-r.left)/32)) { sample(x,r.top-1); sample(x,r.bottom); }
    for (int y=r.top; y<r.bottom; y+=std::max(1L,(r.bottom-r.top)/16)) { sample(r.left-1,y); sample(r.right,y); }
    auto median = [](std::vector<int> values) {
        auto mid = values.begin()+values.size()/2;
        std::nth_element(values.begin(),mid,values.end()); return *mid;
    };
    line.background = RGB(median(channels[0]),median(channels[1]),median(channels[2]));
    auto distance = [&](COLORREF c) {
        return std::max({std::abs(GetRValue(c)-GetRValue(line.background)),std::abs(GetGValue(c)-GetGValue(line.background)),
            std::abs(GetBValue(c)-GetBValue(line.background))});
    };
    size_t consistent = 0;
    for (size_t i=0;i<channels[0].size();++i)
        if (distance(RGB(channels[0][i],channels[1][i],channels[2][i])) <= 28) ++consistent;
    line.ink = r; // Occupied even when this line cannot safely be replaced.
    if (consistent * 4 < channels[0].size() * 3) return line;

    // The detector pads its crop for recognition. Anchor the displayed glyphs
    // to the ink inside that crop, not the padding or the font's line box.
    RECT ink{r.right,r.bottom,r.left,r.top};
    int contrast = 0;
    for (int y=r.top;y<r.bottom;++y) for (int x=r.left;x<r.right;++x) {
        auto c = pixel(x,y);
        int d = distance(c);
        if (d < 18) continue;
        ink.left = std::min<LONG>(ink.left,x); ink.right = std::max<LONG>(ink.right,x+1);
        ink.top = std::min<LONG>(ink.top,y); ink.bottom = std::max<LONG>(ink.bottom,y+1);
        if (d > contrast) { contrast = d; line.foreground = c; }
    }
    if (contrast < 24 || IsRectEmpty(&ink)) return line;
    line.ink = ink;
    line.paint = true;
    return line;
}

bool DrawLine(Gdiplus::Graphics& graphics, const Gdiplus::FontFamily& family,
              const TranslationService::Region& region, const LineLayout& line) {
    const RECT r = line.ink;
    Gdiplus::GraphicsPath glyphs;
    Gdiplus::StringFormat format(Gdiplus::StringFormat::GenericTypographic());
    // Derive side bearing and baseline from the actual shaped glyphs.
    if (glyphs.AddString(region.translated.c_str(),static_cast<INT>(region.translated.size()),&family,
            Gdiplus::FontStyleRegular,32.f,Gdiplus::PointF(0,0),&format) != Gdiplus::Ok) return false;
    Gdiplus::RectF bounds;
    if (glyphs.GetBounds(&bounds)!=Gdiplus::Ok || bounds.Width<=0 || bounds.Height<=0) return false;
    const float w=static_cast<float>(line.available.right-r.left), h=static_cast<float>(r.bottom-r.top);
    const float scale=std::min(w/bounds.Width,h/bounds.Height);
    if (32.f*scale < std::min(7.f,h)) return false;
    WORD direction = 0;
    for (wchar_t c : region.translated) {
        if (GetStringTypeW(CT_CTYPE2,&c,1,&direction) && (direction==C2_LEFTTORIGHT || direction==C2_RIGHTTOLEFT)) break;
    }
    float x=static_cast<float>(r.left);
    if (direction==C2_RIGHTTOLEFT) x=std::max(x,static_cast<float>(r.right)-bounds.Width*scale);
    const float y=r.top+(h-bounds.Height*scale)*.5f;
    Gdiplus::Matrix transform(scale,0,0,scale,x-bounds.X*scale,y-bounds.Y*scale);
    if (glyphs.Transform(&transform)!=Gdiplus::Ok) return false;
    auto saved=graphics.Save();
    graphics.SetClip(Gdiplus::Rect(r.left,r.top,line.available.right-r.left,r.bottom-r.top));
    Gdiplus::SolidBrush background(Gdiplus::Color(GetRValue(line.background),GetGValue(line.background),GetBValue(line.background)));
    Gdiplus::SolidBrush foreground(Gdiplus::Color(GetRValue(line.foreground),GetGValue(line.foreground),GetBValue(line.foreground)));
    graphics.FillRectangle(&background,r.left,r.top,r.right-r.left,r.bottom-r.top);
    auto status=graphics.FillPath(&foreground,&glyphs);
    graphics.Restore(saved);
    return status==Gdiplus::Ok;
}
}
bool TranslationOverlayWindow::Render(HBITMAP original,const std::vector<TranslationService::Region>& regions,
    HBITMAP& translated,std::wstring& error,size_t* retained) {
    translated=nullptr; error.clear();
    if (retained) *retained=0;
    GraphicsSession session;
    BITMAP info{};
    if (!original || !GetObjectW(original,sizeof(info),&info) || info.bmWidth<=0 || info.bmHeight<=0 || regions.empty() ||
        static_cast<unsigned long long>(info.bmWidth)*info.bmHeight>64ull*1024*1024) { error=L"没有可用于贴译的截图和文字坐标。"; return false; }
    RECT image{0,0,info.bmWidth,info.bmHeight};
    BITMAPINFO dib{}; dib.bmiHeader.biSize=sizeof(BITMAPINFOHEADER); dib.bmiHeader.biWidth=info.bmWidth;
    dib.bmiHeader.biHeight=-info.bmHeight; dib.bmiHeader.biPlanes=1; dib.bmiHeader.biBitCount=32;
    void* bits=nullptr;
    translated=CreateDIBSection(nullptr,&dib,DIB_RGB_COLORS,&bits,nullptr,0);
    HDC dc=CreateCompatibleDC(nullptr);
    if (!translated || !dc || GetDIBits(dc,original,0,info.bmHeight,bits,&dib,DIB_RGB_COLORS)!=info.bmHeight) {
        if (dc) DeleteDC(dc);
        if (translated) DeleteObject(translated);
        translated=nullptr; error=L"无法读取截图像素。"; return false;
    }
    std::vector<RECT> envelopes;
    for (const auto& region:regions) envelopes.push_back(region.bounds);
    // Detection padding can include ink from the next row. Split only on a
    // blank scanline shared by both envelopes, keeping actual strokes intact.
    const auto* pixels=static_cast<const BYTE*>(bits);
    for (size_t i=0;i<envelopes.size();++i) for (size_t j=0;j<i;++j) {
        auto* upper=&envelopes[j]; auto* lower=&envelopes[i];
        if (upper->top>lower->top) std::swap(upper,lower);
        RECT overlap{},inImage{};
        if (!IntersectRect(&overlap,upper,lower) || !IntersectRect(&inImage,&overlap,&image) ||
            upper->top==lower->top || upper->bottom>=lower->bottom ||
            inImage.right-inImage.left < .6*std::min(upper->right-upper->left,lower->right-lower->left)) continue;
        const int middle=(inImage.top+inImage.bottom)/2;
        int split=-1;
        for (int y=inImage.top;y<inImage.bottom;++y) {
            const auto* row=pixels+4*(static_cast<size_t>(y)*info.bmWidth+inImage.left);
            bool blank=true;
            for (int x=1;x<inImage.right-inImage.left && blank;++x) for (int c=0;c<3;++c) {
                if (std::abs(row[x*4+c]-row[c])>12) { blank=false; break; }
            }
            if (blank && (split<0 || std::abs(y-middle)<std::abs(split-middle))) split=y;
        }
        if (split>=0) { upper->bottom=split; lower->top=split; }
    }
    std::vector<LineLayout> layout;
    for (size_t i=0;i<regions.size();++i) {
        const auto& region=regions[i];
        RECT clipped{};
        LineLayout line;
        if (IntersectRect(&clipped,&envelopes[i],&image))
            line = LocateInk(clipped,info.bmWidth,info.bmHeight,static_cast<const BYTE*>(bits));
        line.available=line.ink;
        line.available.right=clipped.right;
        if (!EqualRect(&envelopes[i],&clipped) || region.needsReview || region.confidence<.75f || region.translated.empty())
            line.paint=false;
        layout.push_back(line);
    }
    for (size_t i=0;i<layout.size();++i) for (size_t j=0;j<i;++j) {
        RECT overlap{};
        if (IntersectRect(&overlap,&layout[i].ink,&layout[j].ink)) layout[i].paint=layout[j].paint=false;
        for (auto pair : {std::make_pair(i,j),std::make_pair(j,i)}) {
            auto& row=layout[pair.first]; const auto& neighbor=layout[pair.second].ink;
            if (neighbor.left>=row.ink.right && neighbor.bottom>row.ink.top && neighbor.top<row.ink.bottom)
                row.available.right=std::min(row.available.right,neighbor.left);
        }
    }
    auto old=SelectObject(dc,translated);
    size_t placed=0;
    {
        Gdiplus::Graphics graphics(dc);
        graphics.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
        graphics.SetPageUnit(Gdiplus::UnitPixel);
        Gdiplus::FontFamily family(L"Microsoft YaHei UI");
        for (size_t i=0;i<regions.size();++i) {
            if (!layout[i].paint) continue;
            if (regions[i].original==regions[i].translated || DrawLine(graphics,family,regions[i],layout[i])) ++placed;
        }
    }
    GdiFlush(); SelectObject(dc,old); DeleteDC(dc);
    if (retained) *retained=regions.size()-placed;
    if (!placed) {
        DeleteObject(translated); translated=nullptr;
        error=L"这些文字无法可靠地原位覆盖，可在对照窗口查看完整译文。"; return false;
    }
    return true;
}
TranslationOverlayWindow::Anchor TranslationOverlayWindow::CaptureAnchor(RECT selection) {
    Anchor anchor; anchor.bounds=selection;
    if (IsRectEmpty(&selection)) return anchor;
    POINT corners[]={{selection.left,selection.top},{selection.right-1,selection.top},
        {selection.left,selection.bottom-1},{selection.right-1,selection.bottom-1},
        {selection.left+(selection.right-selection.left)/2,selection.top+(selection.bottom-selection.top)/2}};
    HWND root=GetAncestor(WindowFromPoint(corners[0]),GA_ROOT);
    if (!root || !ScreenClient(root,anchor.client)) return anchor;
    for (POINT p : corners) {
        if (!PtInRect(&anchor.client,p) || GetAncestor(WindowFromPoint(p),GA_ROOT)!=root) return anchor;
    }
    anchor.source=root;
    anchor.thread=GetWindowThreadProcessId(root,&anchor.process);
    anchor.dpi=GetDpiForWindow(root);
    return anchor;
}
bool TranslationOverlayWindow::Show(HWND owner,HBITMAP original,const std::vector<TranslationService::Region>& regions,
    const Anchor& anchor,std::wstring& error,size_t* retained,bool* openComparison) {
    Context context;
    context.anchor=anchor;
    RECT screenBounds{};
    BITMAP info{};
    if (!GetObjectW(original,sizeof(info),&info) || !Resolve(anchor,screenBounds) ||
        screenBounds.right-screenBounds.left!=info.bmWidth || screenBounds.bottom-screenBounds.top!=info.bmHeight ||
        !MonitorFromRect(&screenBounds,MONITOR_DEFAULTTONULL)) {
        error=L"原窗口位置或缩放已改变，请重新截图后贴译。"; return false;
    }
    if (openComparison) *openComparison=false;
    const bool placed=Render(original,regions,context.translated,error,&context.retained);
    if (!placed && (regions.empty() || context.retained!=regions.size())) return false;
    if (retained) *retained=context.retained;
    context.original=static_cast<HBITMAP>(CopyImage(original,IMAGE_BITMAP,0,0,LR_CREATEDIBSECTION));
    if (!context.original) { error=L"无法创建原图对照。"; return false; }
    WNDCLASSEXW wc{sizeof(wc)}; wc.hInstance=GetModuleHandleW(nullptr); wc.lpfnWndProc=Proc;
    wc.lpszClassName=L"DeskTodoTranslationOverlay"; wc.hCursor=LoadCursorW(nullptr,IDC_SIZEALL);
    if (!RegisterClassExW(&wc)&&GetLastError()!=ERROR_CLASS_ALREADY_EXISTS) { error=L"无法注册贴译窗口。"; return false; }
    HWND window=CreateWindowExW(WS_EX_TOPMOST|WS_EX_TOOLWINDOW,wc.lpszClassName,L"原位贴译 · 单击切换原图，右键更多，Esc 关闭",WS_POPUP,
        screenBounds.left,screenBounds.top,info.bmWidth,info.bmHeight,owner,nullptr,wc.hInstance,&context);
    if (!window) { error=L"无法创建贴译窗口。"; return false; }
    if (!placed) {
        std::wstring text;
        for (const auto& region:regions) { if (!text.empty()) text+=L"\r\n"; text+=region.translated; }
        context.readingText=CreateWindowExW(0,L"EDIT",text.c_str(),WS_CHILD|WS_VISIBLE|ES_MULTILINE|ES_READONLY|WS_VSCROLL,
            0,0,0,0,window,nullptr,wc.hInstance,nullptr);
        if (!context.readingText) { DestroyWindow(window); error=L"无法显示选区译文。"; return false; }
        context.readingFont=CreateFontW(-MulDiv(16,GetDpiForWindow(window),96),0,0,0,FW_NORMAL,FALSE,FALSE,FALSE,
            DEFAULT_CHARSET,OUT_DEFAULT_PRECIS,CLIP_DEFAULT_PRECIS,CLEARTYPE_QUALITY,DEFAULT_PITCH,L"Microsoft YaHei UI");
        SendMessageW(context.readingText,WM_SETFONT,reinterpret_cast<WPARAM>(context.readingFont),TRUE);
        error.clear();
    }
    bool restore=owner && IsWindowVisible(owner);
    if (restore) ShowWindow(owner,SW_HIDE);
    DwmFlush();
    if (!Resolve(anchor,screenBounds) || !SourceStillMatches(original,screenBounds,regions)) {
        DestroyWindow(window);
        if (restore && IsWindow(owner)) { ShowWindow(owner,SW_SHOW); SetForegroundWindow(owner); }
        error=L"屏幕上的原文已移动、滚动或被遮挡，请重新截图后贴译。"; return false;
    }
    RECT display=DisplayBounds(context,screenBounds);
    SetWindowPos(window,HWND_TOPMOST,display.left,display.top,display.right-display.left,display.bottom-display.top,SWP_SHOWWINDOW);
    if (context.readingText) SendMessageW(window,WM_SIZE,0,MAKELPARAM(display.right-display.left,display.bottom-display.top));
    SetForegroundWindow(window);
    if (anchor.source) SetTimer(window,1,125,nullptr);
    MSG message{}; int status=0;
    while (IsWindow(window)&&(status=GetMessageW(&message,nullptr,0,0))>0) {
        if (context.readingText && message.hwnd==context.readingText && message.message==WM_KEYDOWN &&
            (message.wParam==VK_ESCAPE || message.wParam==VK_SPACE)) { SendMessageW(window,WM_KEYDOWN,message.wParam,message.lParam); continue; }
        TranslateMessage(&message); DispatchMessageW(&message);
    }
    if (IsWindow(window)) DestroyWindow(window);
    if (restore && IsWindow(owner)) { ShowWindow(owner,SW_SHOW); SetForegroundWindow(owner); }
    if (status==0&&message.message==WM_QUIT) PostQuitMessage(static_cast<int>(message.wParam));
    if (context.invalidated) { error=L"原窗口布局已改变，请重新截图后贴译。"; return false; }
    if (openComparison) *openComparison=context.comparison;
    return true;
}
