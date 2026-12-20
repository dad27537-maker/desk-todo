#include "ScreenshotTool.h"
#include "DeskBoxChrome.h"

#include "Models/CaptureRegion.h"
#include "Services/DesktopPathService.h"
#include "Services/OcrService.h"
#include "Window/OcrResultWindow.h"
#include "Window/TranslationWindow.h"

#include <ShlObj.h>
#include <dwmapi.h>
#include <algorithm>
#include <commdlg.h>
#include <cmath>
#include <cstring>
#include <fstream>
#include <filesystem>
#include <sstream>
#include <wincodec.h>
#include <windowsx.h>
#include <shellapi.h>
#include <objidl.h>
#include <gdiplus.h>
#include <type_traits>

namespace {

constexpr wchar_t CaptureClass[] = L"DeskTodoCaptureOverlay";
constexpr wchar_t PinClass[] = L"DeskTodoPinnedCapture";
constexpr UINT_PTR OcrTimerId = 0x4F43;

RECT ToClientRect(const RECT& screenRect, const RECT& virtualScreen) {
    return { screenRect.left - virtualScreen.left, screenRect.top - virtualScreen.top,
             screenRect.right - virtualScreen.left, screenRect.bottom - virtualScreen.top };
}

void FillArea(HDC dc, const RECT& rect, COLORREF color) {
    if (rect.right <= rect.left || rect.bottom <= rect.top) return;
    const auto previous = SetDCBrushColor(dc, color);
    FillRect(dc, &rect, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
    SetDCBrushColor(dc, previous);
}

void ShadeArea(HDC dc, RECT rect, BYTE opacity) {
    RECT clip{};
    if (GetClipBox(dc, &clip) != ERROR && !IntersectRect(&rect, &rect, &clip)) return;
    const int width = rect.right - rect.left;
    const int height = rect.bottom - rect.top;
    if (width <= 0 || height <= 0) return;
    HDC layer = CreateCompatibleDC(dc);
    HBITMAP bitmap = CreateCompatibleBitmap(dc, width, height);
    if (!layer || !bitmap) {
        if (bitmap) DeleteObject(bitmap);
        if (layer) DeleteDC(layer);
        return;
    }
    HGDIOBJ old = SelectObject(layer, bitmap);
    RECT area{ 0, 0, width, height };
    FillArea(layer, area, RGB(16, 20, 28));
    BLENDFUNCTION blend{ AC_SRC_OVER, 0, opacity, 0 };
    AlphaBlend(dc, rect.left, rect.top, width, height,
               layer, 0, 0, width, height, blend);
    SelectObject(layer, old);
    DeleteObject(bitmap);
    DeleteDC(layer);
}

RECT MonitorBounds(POINT point, RECT desktop) {
    MONITORINFO info{sizeof(info)};
    RECT screen{};
    if (GetMonitorInfoW(MonitorFromPoint(point, MONITOR_DEFAULTTONEAREST), &info) &&
        IntersectRect(&screen, &info.rcMonitor, &desktop)) return screen;
    return desktop;
}

constexpr int panelWidth = 220;
constexpr int panelHeight = 156;
RECT MagnifierBounds(POINT cursor, RECT desktop) {
    const RECT screen = MonitorBounds(cursor, desktop);
    LONG x = cursor.x + 28, y = cursor.y - panelHeight - 28;
    if (x + panelWidth > screen.right) x = cursor.x - panelWidth - 28;
    if (y < screen.top) y = cursor.y + 28;
    x = (std::clamp)(x, screen.left + 2, (std::max)(screen.left + 2, screen.right - panelWidth - 2));
    y = (std::clamp)(y, screen.top + 2, (std::max)(screen.top + 2, screen.bottom - panelHeight - 2));
    return ToClientRect({x, y, x + panelWidth, y + panelHeight}, desktop);
}

void CaptureDiag(const wchar_t* message) {
    wchar_t path[32768]{};
    const DWORD length = GetEnvironmentVariableW(
        L"DESKTODO_CAPTURE_DIAG", path, static_cast<DWORD>(std::size(path)));
    if (length == 0 || length >= std::size(path)) return;
    std::wofstream stream(path, std::ios::app);
    if (stream) stream << message << L"\n";
}

void CaptureDiag(const std::wstring& message) {
    CaptureDiag(message.c_str());
}

bool IsControlPressed() {
    return (GetKeyState(VK_CONTROL) & 0x8000) != 0;
}

constexpr COLORREF AnnotationColors[] = {
    RGB(234, 82, 92), RGB(220, 55, 55), RGB(236, 181, 48),
    RGB(59, 166, 97), RGB(55, 145, 220), RGB(39, 51, 67), RGB(250, 250, 250)
};
constexpr int AnnotationWidths[] = { 2, 4, 6, 8, 12 };
constexpr int AnnotationTextSizes[] = { 14, 18, 24, 32, 48 };
constexpr const wchar_t* AnnotationFonts[] = {
    L"Microsoft YaHei UI", L"SimSun", L"Arial", L"Consolas"
};
constexpr UINT CaptureHintTimerId = 0xD710;
constexpr wchar_t ScreenshotHotkeyRegistryPath[] = L"Software\\DeskTodo\\Screenshot";
constexpr wchar_t ScreenshotHotkeyKeyValue[] = L"virtualKey";
constexpr wchar_t ScreenshotHotkeyFlagsValue[] = L"flags";



const wchar_t* CaptureActionHint(CaptureAction action) {
    switch (action) {
    case CaptureAction::Cancel: return L"取消";
    case CaptureAction::Pin: return L"贴图";
    case CaptureAction::Save: return L"保存";
    case CaptureAction::Copy: return L"完成并复制";
    case CaptureAction::Undo: return L"撤销  Ctrl+Z";
    case CaptureAction::Redo: return L"重做  Ctrl+Y";
    case CaptureAction::Ocr: return L"文字识别";
    case CaptureAction::LatexOcr: return L"LaTeX 识别";
    case CaptureAction::Translate: return L"翻译 · T 贴译";
    case CaptureAction::Move: return L"移动选区";
    case CaptureAction::Pen: return L"画笔";
    case CaptureAction::Arrow: return L"箭头";
    case CaptureAction::Text: return L"文字";
    case CaptureAction::Rectangle: return L"矩形";
    case CaptureAction::Clear: return L"清除标注";
    default: return L"";
    }
}

void DrawCaptureIcon(HDC dc, RECT area, CaptureAction action, COLORREF color) {
    const int centerX = (area.left + area.right) / 2;
    const int centerY = (area.top + area.bottom) / 2;
    const int left = centerX - 10;
    const int top = centerY - 10;
    const int right = centerX + 10;
    const int bottom = centerY + 10;
    HPEN pen = CreatePen(PS_SOLID, 2, color);
    HGDIOBJ oldPen = SelectObject(dc, pen);
    HGDIOBJ oldBrush = SelectObject(dc, GetStockObject(HOLLOW_BRUSH));
    auto line = [&](int x1, int y1, int x2, int y2) {
        MoveToEx(dc, x1, y1, nullptr);
        LineTo(dc, x2, y2);
    };
    switch (action) {
    case CaptureAction::Cancel:
        line(left + 3, top + 3, right - 3, bottom - 3);
        line(right - 3, top + 3, left + 3, bottom - 3);
        break;
    case CaptureAction::Pin:
        Ellipse(dc, centerX - 5, top + 1, centerX + 6, top + 9);
        line(centerX, top + 9, centerX, bottom - 2);
        line(centerX - 4, bottom - 2, centerX + 4, bottom - 2);
        line(centerX, bottom - 2, centerX - 3, bottom + 3);
        break;
    case CaptureAction::Save:
        Rectangle(dc, left + 2, top + 1, right - 2, bottom - 1);
        Rectangle(dc, left + 6, top + 2, right - 6, top + 8);
        Rectangle(dc, left + 6, centerY + 2, right - 6, bottom - 2);
        break;
    case CaptureAction::Copy:
        line(left, centerY, centerX - 3, bottom - 3);
        line(centerX - 3, bottom - 3, right, top + 3);
        break;
    case CaptureAction::Undo:
    case CaptureAction::Redo: {
        const int side = action == CaptureAction::Undo ? -1 : 1;
        const int end = centerX + side * 9;
        POINT points[] = {{centerX-side*5,bottom-2},{centerX-side*14,top+4},
                          {centerX-side*2,top+6},{end,top+6}};
        PolyBezier(dc, points, 4);
        line(end,top+6,end-side*6,top);
        line(end,top+6,end-side*6,top+12);
        break;
    }
    case CaptureAction::Ocr:
        line(left, top + 6, left, top); line(left, top, left + 6, top);
        line(right - 6, top, right, top); line(right, top, right, top + 6);
        line(left, bottom - 6, left, bottom); line(left, bottom, left + 6, bottom);
        line(right - 6, bottom, right, bottom); line(right, bottom, right, bottom - 6);
        line(centerX - 4, centerY + 5, centerX, centerY - 5);
        line(centerX, centerY - 5, centerX + 4, centerY + 5);
        line(centerX - 2, centerY + 1, centerX + 2, centerY + 1);
        break;
    case CaptureAction::LatexOcr: {
        HFONT symbol = CreateFontW(-23, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE,
            FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
            CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Cambria Math");
        HGDIOBJ oldFont = SelectObject(dc, symbol);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, color);
        DrawTextW(dc, L"∑", -1, &area, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        SelectObject(dc, oldFont);
        DeleteObject(symbol);
        break;
    }
    case CaptureAction::Translate: {
        HFONT symbol = CreateFontW(-17, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE,
            FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
            CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Microsoft YaHei UI");
        HGDIOBJ previous = SelectObject(dc, symbol);
        SetTextColor(dc, color);
        DrawTextW(dc, L"文A", -1, &area, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        SelectObject(dc, previous);
        DeleteObject(symbol);
        break;
    }
    case CaptureAction::Move:
        line(centerX, top, centerX, bottom);
        line(left, centerY, right, centerY);
        line(centerX, top, centerX - 3, top + 4);
        line(centerX, top, centerX + 3, top + 4);
        line(centerX, bottom, centerX - 3, bottom - 4);
        line(centerX, bottom, centerX + 3, bottom - 4);
        line(left, centerY, left + 4, centerY - 3);
        line(left, centerY, left + 4, centerY + 3);
        line(right, centerY, right - 4, centerY - 3);
        line(right, centerY, right - 4, centerY + 3);
        break;
    case CaptureAction::Pen:
        line(left + 2, bottom - 2, right - 4, top + 4);
        line(left + 2, bottom - 2, left + 7, bottom - 3);
        line(right - 4, top + 4, right - 1, top + 1);
        line(right - 1, top + 1, right + 2, top + 4);
        line(right + 2, top + 4, right - 1, top + 7);
        break;
    case CaptureAction::Arrow:
        line(left + 1, bottom - 1, right - 2, top + 2);
        line(right - 2, top + 2, right - 3, top + 9);
        line(right - 2, top + 2, right - 9, top + 3);
        break;
    case CaptureAction::Text:
        line(left + 2, top + 2, right - 2, top + 2);
        line(centerX, top + 2, centerX, bottom - 2);
        line(centerX - 5, bottom - 2, centerX + 5, bottom - 2);
        break;
    case CaptureAction::Rectangle:
        Rectangle(dc, left + 1, top + 2, right - 1, bottom - 2);
        break;
    case CaptureAction::Clear:
        line(left + 4, top + 5, right - 4, top + 5);
        line(left + 7, top + 2, right - 7, top + 2);
        Rectangle(dc, left + 6, top + 7, right - 6, bottom - 1);
        line(centerX - 2, top + 9, centerX - 2, bottom - 3);
        line(centerX + 2, top + 9, centerX + 2, bottom - 3);
        break;
    default:
        break;
    }
    SelectObject(dc, oldBrush);
    SelectObject(dc, oldPen);
    DeleteObject(pen);
}

bool IsValidScreenshotHotkey(const ScreenshotHotkeyConfig& config) {
    return config.virtualKey != 0 &&
        (config.flags & ~(HOTKEYF_SHIFT | HOTKEYF_CONTROL | HOTKEYF_ALT)) == 0;
}

}

ScreenshotHotkeyConfig LoadScreenshotHotkeyConfig() {
    ScreenshotHotkeyConfig config;
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, ScreenshotHotkeyRegistryPath, 0,
                      KEY_QUERY_VALUE, &key) != ERROR_SUCCESS) {
        return config;
    }

    DWORD value = 0;
    DWORD type = 0;
    DWORD bytes = sizeof(value);
    if (RegQueryValueExW(key, ScreenshotHotkeyKeyValue, nullptr, &type,
                         reinterpret_cast<BYTE*>(&value), &bytes) == ERROR_SUCCESS &&
        type == REG_DWORD) {
        config.virtualKey = value;
    }
    value = 0;
    bytes = sizeof(value);
    if (RegQueryValueExW(key, ScreenshotHotkeyFlagsValue, nullptr, &type,
                         reinterpret_cast<BYTE*>(&value), &bytes) == ERROR_SUCCESS &&
        type == REG_DWORD) {
        config.flags = static_cast<BYTE>(value);
    }
    RegCloseKey(key);
    if (!IsValidScreenshotHotkey(config)) return ScreenshotHotkeyConfig{};
    return config;
}

bool SaveScreenshotHotkeyConfig(const ScreenshotHotkeyConfig& config) {
    if (!IsValidScreenshotHotkey(config)) return false;
    HKEY key = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, ScreenshotHotkeyRegistryPath, 0,
                        nullptr, 0, KEY_SET_VALUE, nullptr, &key, nullptr) != ERROR_SUCCESS) {
        return false;
    }
    DWORD virtualKey = config.virtualKey;
    DWORD flags = config.flags;
    const LONG keyResult = RegSetValueExW(
        key, ScreenshotHotkeyKeyValue, 0, REG_DWORD,
        reinterpret_cast<const BYTE*>(&virtualKey), sizeof(virtualKey));
    const LONG flagsResult = RegSetValueExW(
        key, ScreenshotHotkeyFlagsValue, 0, REG_DWORD,
        reinterpret_cast<const BYTE*>(&flags), sizeof(flags));
    RegCloseKey(key);
    return keyResult == ERROR_SUCCESS && flagsResult == ERROR_SUCCESS;
}

UINT ScreenshotHotkeyModifiers(const ScreenshotHotkeyConfig& config) {
    UINT modifiers = 0;
    if (config.flags & HOTKEYF_SHIFT) modifiers |= MOD_SHIFT;
    if (config.flags & HOTKEYF_CONTROL) modifiers |= MOD_CONTROL;
    if (config.flags & HOTKEYF_ALT) modifiers |= MOD_ALT;
    return modifiers;
}

ScreenshotTool::ScreenshotTool(HINSTANCE instance) : instance_(instance) {
    Gdiplus::GdiplusStartupInput input;
    Gdiplus::GdiplusStartup(&graphicsToken_, &input, nullptr);
}
ScreenshotTool::~ScreenshotTool() {
    Destroy();
    if (graphicsToken_) Gdiplus::GdiplusShutdown(graphicsToken_);
}

bool ScreenshotTool::RegisterClasses() {
    static bool registered = false;
    if (registered) return true;
    WNDCLASSEXW capture{ sizeof(capture) };
    capture.lpfnWndProc = CaptureWindowProc;
    capture.style = CS_DBLCLKS;
    capture.hInstance = instance_;
    capture.hCursor = LoadCursorW(nullptr, IDC_CROSS);
    capture.hbrBackground = nullptr;
    capture.lpszClassName = CaptureClass;
    registered = RegisterClassExW(&capture) != 0 || GetLastError() == ERROR_CLASS_ALREADY_EXISTS;
    if (!registered) return false;
    WNDCLASSEXW pin{ sizeof(pin) };
    pin.lpfnWndProc = PinWindowProc;
    pin.hInstance = instance_;
    pin.hCursor = LoadCursorW(nullptr, IDC_SIZEALL);
    pin.hbrBackground = nullptr;
    pin.lpszClassName = PinClass;
    pin.style = CS_DBLCLKS;
    return RegisterClassExW(&pin) != 0 || GetLastError() == ERROR_CLASS_ALREADY_EXISTS;
}

bool ScreenshotTool::CaptureVirtualScreen() {
    CaptureDiag(L"CaptureVirtualScreen: begin");
    if (screenBitmap_) { DeleteObject(screenBitmap_); screenBitmap_ = nullptr; }
    virtualScreen_ = { GetSystemMetrics(SM_XVIRTUALSCREEN), GetSystemMetrics(SM_YVIRTUALSCREEN),
        GetSystemMetrics(SM_XVIRTUALSCREEN) + GetSystemMetrics(SM_CXVIRTUALSCREEN),
        GetSystemMetrics(SM_YVIRTUALSCREEN) + GetSystemMetrics(SM_CYVIRTUALSCREEN) };
    const int width = virtualScreen_.right - virtualScreen_.left;
    const int height = virtualScreen_.bottom - virtualScreen_.top;
    if (width <= 0 || height <= 0) return false;
    HDC screen = GetDC(nullptr);
    if (!screen) return false;
    HDC memory = CreateCompatibleDC(screen);
    screenBitmap_ = CreateCompatibleBitmap(screen, width, height);
    if (!memory || !screenBitmap_) {
        if (memory) DeleteDC(memory);
        if (screenBitmap_) DeleteObject(screenBitmap_);
        screenBitmap_ = nullptr;
        ReleaseDC(nullptr, screen);
        return false;
    }
    HGDIOBJ old = SelectObject(memory, screenBitmap_);
    // CAPTUREBLT includes DeskTodo's full-screen layered overlay and can turn the
    // composed result black on some GPU/driver combinations. SRCCOPY captures
    // the visible desktop below that overlay reliably.
    const bool ok = BitBlt(memory, 0, 0, width, height, screen,
                           virtualScreen_.left, virtualScreen_.top, SRCCOPY) == TRUE;
    SelectObject(memory, old);
    DeleteDC(memory);
    ReleaseDC(nullptr, screen);
    if (!ok) { DeleteObject(screenBitmap_); screenBitmap_ = nullptr; }
    CaptureDiag(ok ? L"CaptureVirtualScreen: ok" : L"CaptureVirtualScreen: BitBlt failed");
    return ok;
}

bool ScreenshotTool::StartCapture(bool directTranslation) {
    if (ocrThread_.joinable()) {
        if (ocrWork_ && !ocrWork_->complete.load()) {
            if (captureWindow_) SetForegroundWindow(captureWindow_);
            return false;
        }
        ocrThread_.join();
        ocrWork_.reset();
    }
    CaptureDiag(L"StartCapture: begin");
    SetCursor(LoadCursorW(nullptr, IDC_CROSS));
    GdiFlush();
    if (!RegisterClasses()) {
        CaptureDiag(L"StartCapture: RegisterClasses failed");
        return false;
    }
    if (captureWindow_) CancelCapture();
    directTranslation_=directTranslation;
    if (directTranslation_) {
        hiddenEditor_=FindWindowW(L"DeskTodoTranslation",nullptr);
        DWORD pid=0;
        GetWindowThreadProcessId(hiddenEditor_,&pid);
        if (pid!=GetCurrentProcessId() || !IsWindowVisible(hiddenEditor_)) hiddenEditor_=nullptr;
        if (hiddenEditor_) { ShowWindow(hiddenEditor_,SW_HIDE); GdiFlush(); DwmFlush(); }
    }
    if (!CaptureVirtualScreen()) {
        CaptureDiag(L"StartCapture: CaptureVirtualScreen failed");
        CancelCapture();
        return false;
    }
    if (captureWindow_) DestroyWindow(captureWindow_);
    selection_ = {};
    GetPhysicalCursorPos(&cursorPosition_);
    cursorPositionValid_ = true;
    selecting_ = false;
    selectionReady_ = false;
    movingSelection_ = false;
    annotating_ = false;
    resizingEdges_ = CaptureRegion::None;
    activeTool_ = CaptureAction::Move;
    marks_.clear();
    redo_.clear();
    editingText_ = false;
    pendingText_.clear();
    clickedHintAction_ = CaptureAction::None;
    hoveredHintAction_ = CaptureAction::None;
    captureWindow_ = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW,
        CaptureClass, L"DeskTodo 截图", WS_POPUP,
        virtualScreen_.left, virtualScreen_.top,
        virtualScreen_.right - virtualScreen_.left,
        virtualScreen_.bottom - virtualScreen_.top,
        nullptr, nullptr, instance_, this);
    if (!captureWindow_) { CancelCapture(); return false; }
    SetWindowPos(captureWindow_, HWND_TOPMOST, virtualScreen_.left, virtualScreen_.top,
        virtualScreen_.right - virtualScreen_.left, virtualScreen_.bottom - virtualScreen_.top, SWP_SHOWWINDOW);
    SetForegroundWindow(captureWindow_);
    SetCapture(captureWindow_);
    CaptureDiag(L"StartCapture: window shown");
    return true;
}

bool ScreenshotTool::EnsureCaptureBuffer(HDC reference, int width, int height) {
    if (captureBufferDc_ && captureBufferBitmap_ &&
        captureBufferSize_.cx == width && captureBufferSize_.cy == height) return true;
    DestroyCaptureBuffer();
    captureBufferDc_ = CreateCompatibleDC(reference);
    captureBufferBitmap_ = CreateCompatibleBitmap(reference, width, height);
    if (!captureBufferDc_ || !captureBufferBitmap_) {
        DestroyCaptureBuffer();
        return false;
    }
    captureBufferOld_ = SelectObject(captureBufferDc_, captureBufferBitmap_);
    captureBufferSize_ = { width, height };
    return true;
}

void ScreenshotTool::DestroyCaptureBuffer() {
    if (captureBufferDc_ && captureBufferOld_) {
        SelectObject(captureBufferDc_, captureBufferOld_);
    }
    if (captureBufferBitmap_) DeleteObject(captureBufferBitmap_);
    if (captureBufferDc_) DeleteDC(captureBufferDc_);
    captureBufferDc_ = nullptr;
    captureBufferBitmap_ = nullptr;
    captureBufferOld_ = nullptr;
    captureBufferSize_ = {};
}

void ScreenshotTool::Destroy() {
    CancelCapture();
    if (ocrThread_.joinable()) ocrThread_.join();
    ocrWork_.reset();
    for (auto& pin : pins_) if (pin->window) DestroyWindow(pin->window);
    pins_.clear();
}

void ScreenshotTool::CancelCapture() {
    if (captureWindow_) KillTimer(captureWindow_, OcrTimerId);
    if (captureWindow_) KillTimer(captureWindow_, CaptureHintTimerId);
    if (GetCapture() == captureWindow_) ReleaseCapture();
    if (captureWindow_) { DestroyWindow(captureWindow_); captureWindow_ = nullptr; }
    if (screenBitmap_) { DeleteObject(screenBitmap_); screenBitmap_ = nullptr; }
    DestroyCaptureBuffer();
    selecting_ = false;
    selectionReady_ = false;
    movingSelection_ = false;
    annotating_ = false;
    resizingEdges_ = CaptureRegion::None;
    directTranslation_=false;
    if (hiddenEditor_ && IsWindow(hiddenEditor_)) ShowWindow(hiddenEditor_,SW_SHOW);
    hiddenEditor_=nullptr;
}

void ScreenshotTool::PaintCapture(HDC dc) {
    RECT client{};
    GetClientRect(captureWindow_, &client);
    HDC output = dc;
    int savedBuffer = 0;
    if (EnsureCaptureBuffer(dc, client.right, client.bottom)) {
        dc = captureBufferDc_;
        RECT dirty{};
        if (GetClipBox(output, &dirty) != ERROR && !EqualRect(&dirty, &client)) {
            savedBuffer = SaveDC(dc);
            if (savedBuffer) IntersectClipRect(dc, dirty.left, dirty.top, dirty.right, dirty.bottom);
        }
    }
    HDC source = CreateCompatibleDC(dc);
    HGDIOBJ old = SelectObject(source, screenBitmap_);
    BitBlt(dc, 0, 0, client.right, client.bottom, source, 0, 0, SRCCOPY);
    RECT selected = ToClientRect(selection_, virtualScreen_);
    if (CaptureRegion::IsValid(selection_)) {
        ShadeArea(dc, { 0, 0, client.right, selected.top }, 150);
        ShadeArea(dc, { 0, selected.bottom, client.right, client.bottom }, 150);
        ShadeArea(dc, { 0, selected.top, selected.left, selected.bottom }, 150);
        ShadeArea(dc, { selected.right, selected.top, client.right, selected.bottom }, 150);
        // Only the four outside strips were shaded. The selection is already intact.
        const int savedDc = SaveDC(dc);
        IntersectClipRect(dc, selected.left, selected.top, selected.right, selected.bottom);
        PaintAnnotations(dc, { virtualScreen_.left, virtualScreen_.top });
        RestoreDC(dc, savedDc);
        HPEN pen = CreatePen(PS_SOLID, 2, RGB(65, 203, 231));
        HGDIOBJ oldPen = SelectObject(dc, pen);
        HGDIOBJ oldBrush = SelectObject(dc, GetStockObject(HOLLOW_BRUSH));
        Rectangle(dc, selected.left, selected.top, selected.right, selected.bottom);
        SelectObject(dc, oldBrush);
        SelectObject(dc, oldPen);
        DeleteObject(pen);
        if (selectionReady_) {
            const LONG middleX = (selected.left + selected.right) / 2;
            const LONG middleY = (selected.top + selected.bottom) / 2;
            const POINT handles[] = {
                {selected.left, selected.top}, {middleX, selected.top}, {selected.right, selected.top},
                {selected.left, middleY}, {selected.right, middleY},
                {selected.left, selected.bottom}, {middleX, selected.bottom}, {selected.right, selected.bottom}
            };
            for (const POINT point : handles) {
                FillArea(dc, {point.x - 4, point.y - 4, point.x + 5, point.y + 5}, RGB(65, 203, 231));
                FillArea(dc, {point.x - 2, point.y - 2, point.x + 3, point.y + 3}, RGB(250, 250, 250));
            }
        }
        wchar_t dimensions[64]{};
        swprintf_s(dimensions, L"%ld × %ld", selection_.right - selection_.left,
                   selection_.bottom - selection_.top);
        const RECT screen = ToClientRect(MonitorBounds({selection_.left, selection_.top}, virtualScreen_), virtualScreen_);
        const LONG left = (std::clamp)(selected.left, screen.left, (std::max)(screen.left, screen.right - 130));
        const LONG y = selected.top >= screen.top + 36 ? selected.top - 36 : screen.top + 8;
        RECT label{left, y, left + 130, y + 28};
        DeskBoxChrome::Tile(dc, label, DeskBoxChrome::Ink, DeskBoxChrome::Ink);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, RGB(235, 239, 244));
        DrawTextW(dc, dimensions, -1, &label, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    } else {
        ShadeArea(dc, client, 105);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, RGB(240, 242, 246));
        POINT cursor = cursorPosition_;
        if (!cursorPositionValid_) GetPhysicalCursorPos(&cursor);
        const RECT screen = ToClientRect(MonitorBounds(cursor, virtualScreen_), virtualScreen_);
        const LONG center = (screen.left + screen.right) / 2;
        RECT hint{ center - 158, screen.top + 20, center + 158, screen.top + 58 };
        DeskBoxChrome::Tile(dc, hint, DeskBoxChrome::Ink, DeskBoxChrome::Ink, 8);
        DrawTextW(dc, L"拖动选择截图区域 · Esc 或右键取消", -1, &hint,
                  DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }
    SelectObject(source, old);
    DeleteDC(source);
    PaintMagnifier(dc);
    if (selectionReady_) PaintCaptureToolbar(dc);
    if (savedBuffer) RestoreDC(dc, savedBuffer);
    if (dc != output) {
        BitBlt(output, 0, 0, client.right, client.bottom, dc, 0, 0, SRCCOPY);
    }
}

void ScreenshotTool::PaintMagnifier(HDC dc) {
    if (!cursorPositionValid_ || !screenBitmap_) return;

    constexpr int footerHeight = 28;
    constexpr int zoom = 5;
    const int screenWidth = virtualScreen_.right - virtualScreen_.left;
    const int screenHeight = virtualScreen_.bottom - virtualScreen_.top;
    const int imageWidth = panelWidth - 4;
    const int imageHeight = panelHeight - footerHeight - 4;
    const int sourceWidth = imageWidth / zoom;
    const int sourceHeight = imageHeight / zoom;
    if (screenWidth <= sourceWidth || screenHeight <= sourceHeight) return;

    POINT cursor{
        cursorPosition_.x - virtualScreen_.left,
        cursorPosition_.y - virtualScreen_.top
    };
    cursor.x = (std::clamp<LONG>)(cursor.x, 0L, static_cast<LONG>(screenWidth - 1));
    cursor.y = (std::clamp<LONG>)(cursor.y, 0L, static_cast<LONG>(screenHeight - 1));

    const RECT panel = MagnifierBounds(cursorPosition_, virtualScreen_);
    RECT image{ panel.left + 2, panel.top + 2,
                panel.right - 2, panel.bottom - footerHeight - 2 };
    const int sourceLeft = static_cast<int>((std::clamp<LONG>)
        (cursor.x - sourceWidth / 2, 0L, static_cast<LONG>(screenWidth - sourceWidth)));
    const int sourceTop = static_cast<int>((std::clamp<LONG>)
        (cursor.y - sourceHeight / 2, 0L, static_cast<LONG>(screenHeight - sourceHeight)));

    HDC source = CreateCompatibleDC(dc);
    COLORREF pixel = RGB(0, 0, 0);
    if (source) {
        HGDIOBJ oldSource = SelectObject(source, screenBitmap_);
        pixel = GetPixel(source, cursor.x, cursor.y);
        FillArea(dc, panel, RGB(245, 246, 248));
        SetStretchBltMode(dc, HALFTONE);
        SetBrushOrgEx(dc, 0, 0, nullptr);
        StretchBlt(dc, image.left, image.top,
                   image.right - image.left, image.bottom - image.top,
                   source, sourceLeft, sourceTop, sourceWidth, sourceHeight,
                   SRCCOPY);
        SelectObject(source, oldSource);
        DeleteDC(source);
    } else {
        FillArea(dc, panel, RGB(245, 246, 248));
    }

    const int centerX = (image.left + image.right) / 2;
    const int centerY = (image.top + image.bottom) / 2;
    HPEN crosshair = CreatePen(PS_SOLID, 1, RGB(45, 160, 230));
    HGDIOBJ oldPen = SelectObject(dc, crosshair);
    MoveToEx(dc, centerX - 14, centerY, nullptr);
    LineTo(dc, centerX + 14, centerY);
    MoveToEx(dc, centerX, centerY - 14, nullptr);
    LineTo(dc, centerX, centerY + 14);
    SelectObject(dc, oldPen);
    DeleteObject(crosshair);

    RECT footer{ panel.left + 2, panel.bottom - footerHeight - 2,
                 panel.right - 2, panel.bottom - 2 };
    FillArea(dc, footer, DeskBoxChrome::Ink);
    wchar_t details[128]{};
    swprintf_s(details, L"%ld,%ld  RGB(%u,%u,%u)  %dx",
        cursorPosition_.x, cursorPosition_.y,
        static_cast<unsigned>(GetRValue(pixel)),
        static_cast<unsigned>(GetGValue(pixel)),
        static_cast<unsigned>(GetBValue(pixel)), zoom);
    HFONT font = CreateFontW(-12, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
        CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
    HGDIOBJ oldFont = SelectObject(dc, font);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, RGB(250, 251, 252));
    DrawTextW(dc,directTranslation_?L"拖动框选，松开贴译 · Esc 取消":details,-1,&footer,DT_CENTER|DT_VCENTER|DT_SINGLELINE);
    SelectObject(dc, oldFont);
    DeleteObject(font);

    HPEN border = CreatePen(PS_SOLID, 2, RGB(45, 160, 230));
    oldPen = SelectObject(dc, border);
    HGDIOBJ oldBrush = SelectObject(dc, GetStockObject(HOLLOW_BRUSH));
    Rectangle(dc, panel.left, panel.top, panel.right, panel.bottom);
    SelectObject(dc, oldBrush);
    SelectObject(dc, oldPen);
    DeleteObject(border);
}

RECT ScreenshotTool::ToolbarScreen() const {
    MONITORINFO info{sizeof(info)};
    RECT screen{};
    if (GetMonitorInfoW(MonitorFromRect(&selection_, MONITOR_DEFAULTTONEAREST), &info) &&
        IntersectRect(&screen, &info.rcMonitor, &virtualScreen_)) return screen;
    return virtualScreen_;
}

void ScreenshotTool::PaintCaptureToolbar(HDC dc) {
    using namespace DeskBoxChrome;
    const RECT screen = ToolbarScreen();
    const auto layout = CaptureToolbar::Build(selection_, screen);
    // The property strip and hint can extend 54 + 38 px past either edge.
    // Avoid creating fonts and icon pens for magnifier-only paints elsewhere.
    RECT area = ToClientRect(layout.bounds, virtualScreen_);
    InflateRect(&area, 0, 92);
    area.left = screen.left - virtualScreen_.left;
    area.right = screen.right - virtualScreen_.left;
    if (!RectVisible(dc, &area)) return;
    Tile(dc, ToClientRect(layout.bounds, virtualScreen_), Surface, Edge, 9);
    SetBkMode(dc, TRANSPARENT);
    for (size_t index = 0; index < layout.buttons.size(); ++index) {
        const RECT button = ToClientRect(layout.buttons[index], virtualScreen_);
        const auto action = ToolbarActions[index];
        const bool disabled = (action == CaptureAction::Undo && marks_.empty() && !editingText_) ||
            (action == CaptureAction::Redo && redo_.empty());
        const bool selected = action == activeTool_;
        const bool hovered = action == hoveredHintAction_ && !disabled;
        const bool done = action == CaptureAction::Copy;
        const bool cancel = action == CaptureAction::Cancel;
        if (done || selected || hovered) {
            RECT highlight = button;
            InflateRect(&highlight, -5, -5);
            const auto fill = done ? (hovered ? Pressed : Accent) : selected ? Selected :
                cancel ? RGB(255, 235, 237) : Hover;
            Tile(dc, highlight, fill, fill);
        }
        if (action == CaptureAction::Undo || action == CaptureAction::Ocr ||
            action == CaptureAction::Pin || cancel) {
            FillArea(dc, {button.left, button.top + 12, button.left + 1, button.bottom - 12}, Edge);
        }
        DrawCaptureIcon(dc, button, action, disabled ? RGB(166, 176, 190) :
            done ? Surface : cancel ? RGB(196, 43, 56) : selected ? Accent : Ink);
    }
    RECT stack = layout.bounds;
    if (IsStyleToolActive()) {
        const auto props = CaptureToolbar::BuildProperty(layout, screen, activeTool_ == CaptureAction::Text);
        PaintCaptureProperties(dc, props);
        UnionRect(&stack, &layout.bounds, &props.bounds);
    }
    PaintCaptureHint(dc, layout, stack, screen);
}

void ScreenshotTool::PaintCaptureHint(HDC dc, const CaptureToolbarLayout& toolbar, RECT stack, RECT screen) {
    const bool recognizing = ocrWork_ && !ocrWork_->complete.load();
    const CaptureAction hintAction = recognizing ? CaptureAction::Ocr :
        (hoveredHintAction_ != CaptureAction::None ? hoveredHintAction_ : clickedHintAction_);
    if (hintAction == CaptureAction::None) return;
    size_t index = 0;
    for (; index < std::size(ToolbarActions); ++index) {
        if (ToolbarActions[index] == hintAction) break;
    }
    if (index == std::size(ToolbarActions)) return;

    const RECT button = toolbar.buttons[index];
    const wchar_t* label = recognizing ? L"正在识别，Esc 取消" : CaptureActionHint(hintAction);
    HFONT font = CreateFontW(-14, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
        CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Microsoft YaHei UI");
    HGDIOBJ oldFont = SelectObject(dc, font);
    SIZE size{};
    GetTextExtentPoint32W(dc, label, lstrlenW(label), &size);
    RECT hint = CaptureToolbar::HintBounds(button, stack, screen, size.cx + 24);
    if (!IsRectEmpty(&hint)) {
        hint = ToClientRect(hint, virtualScreen_);
        DeskBoxChrome::Tile(dc, hint, DeskBoxChrome::Ink, DeskBoxChrome::Ink);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, DeskBoxChrome::Surface);
        DrawTextW(dc, label, -1, &hint, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }
    SelectObject(dc, oldFont);
    DeleteObject(font);
}

bool ScreenshotTool::IsStyleToolActive() const {
    return activeTool_ == CaptureAction::Pen ||
           activeTool_ == CaptureAction::Arrow ||
           activeTool_ == CaptureAction::Text ||
           activeTool_ == CaptureAction::Rectangle;
}

void ScreenshotTool::PaintCaptureProperties(HDC dc, const CapturePropertyLayout& layout) {
    using namespace DeskBoxChrome;
    const bool textMode = activeTool_ == CaptureAction::Text;
    Tile(dc, ToClientRect(layout.bounds, virtualScreen_), Surface, Edge, 9);

    SetBkMode(dc, TRANSPARENT);
    HFONT font = CreateFontW(-14, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
        CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Microsoft YaHei UI");
    HGDIOBJ oldFont = SelectObject(dc, font);

    if (textMode) {
        RECT fontButton = ToClientRect(layout.fontButton, virtualScreen_);
        Tile(dc, fontButton, Canvas, Edge);
        SetTextColor(dc, Ink);
        constexpr const wchar_t* labels[] = { L"微软雅黑 UI", L"宋体", L"Arial", L"Consolas" };
        static_assert(std::size(labels) == std::size(AnnotationFonts));
        const LONG x = fontButton.right - 16, y = (fontButton.top + fontButton.bottom) / 2;
        const POINT chevron[] = {{x-4, y-2}, {x, y+2}, {x+4, y-2}};
        auto pen = SelectObject(dc, GetStockObject(DC_PEN));
        auto color = SetDCPenColor(dc, Secondary);
        Polyline(dc, chevron, 3);
        SetDCPenColor(dc, color);
        SelectObject(dc, pen);
        fontButton.right -= 16;
        DrawTextW(dc, labels[textFontIndex_ % std::size(labels)], -1, &fontButton,
                  DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    }

    int activeWidth = penWidth_;
    if (activeTool_ == CaptureAction::Arrow) activeWidth = arrowWidth_;
    if (activeTool_ == CaptureAction::Rectangle) activeWidth = rectangleWidth_;
    if (textMode) activeWidth = textSize_;
    for (size_t index = 0; index < layout.widthButtons.size(); ++index) {
        RECT button = ToClientRect(layout.widthButtons[index], virtualScreen_);
        const int value = textMode ? AnnotationTextSizes[index] : AnnotationWidths[index];
        const bool selected = value == activeWidth;
        if (selected) Tile(dc, button, Selected, Selected);
        SetTextColor(dc, selected ? Accent : Ink);
        if (!textMode) {
            auto before = SelectObject(dc, GetStockObject(DC_BRUSH));
            auto original = SetDCBrushColor(dc, GetTextColor(dc));
            auto outline = SelectObject(dc, GetStockObject(NULL_PEN));
            const LONG x = (button.left + button.right)/2, y = (button.top + button.bottom)/2;
            const int r = value/2 + 1;
            Ellipse(dc, x-r, y-r, x+r+1, y+r+1);
            SelectObject(dc, outline); SelectObject(dc, before); SetDCBrushColor(dc, original);
            continue;
        }
        const std::wstring valueText = std::to_wstring(value);
        DrawTextW(dc, valueText.c_str(), -1, &button,
                  DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }

    COLORREF activeColor = penColor_;
    if (activeTool_ == CaptureAction::Arrow) activeColor = arrowColor_;
    if (activeTool_ == CaptureAction::Rectangle) activeColor = rectangleColor_;
    if (textMode) activeColor = textColor_;
    auto brush = SelectObject(dc, GetStockObject(DC_BRUSH));
    auto pen = SelectObject(dc, GetStockObject(DC_PEN));
    const auto oldFill = GetDCBrushColor(dc);
    const auto oldEdge = GetDCPenColor(dc);
    for (size_t index = 0; index < layout.colorButtons.size(); ++index) {
        RECT swatch = ToClientRect(layout.colorButtons[index], virtualScreen_);
        const int radius = (std::min)(14L, (swatch.right - swatch.left) / 2);
        const LONG x = (swatch.left + swatch.right)/2, y = (swatch.top + swatch.bottom)/2;
        if (AnnotationColors[index] == activeColor) {
            SetDCBrushColor(dc, Accent);
            SetDCPenColor(dc, Accent);
            Ellipse(dc, x-radius, y-radius, x+radius, y+radius);
            SetDCBrushColor(dc, Surface);
            SetDCPenColor(dc, Surface);
            Ellipse(dc, x-radius+2, y-radius+2, x+radius-2, y+radius-2);
        }
        SetDCBrushColor(dc, AnnotationColors[index]);
        SetDCPenColor(dc, AnnotationColors[index] == RGB(250,250,250) ? Edge : AnnotationColors[index]);
        const int r = (std::max)(1, radius - 4);
        Ellipse(dc, x-r, y-r, x+r, y+r);
    }
    SetDCBrushColor(dc, oldFill);
    SetDCPenColor(dc, oldEdge);
    SelectObject(dc, pen);
    SelectObject(dc, brush);
    SelectObject(dc, oldFont);
    DeleteObject(font);
}

bool ScreenshotTool::HandlePropertyClick(POINT screenPoint) {
    if (!IsStyleToolActive()) return false;
    const bool textMode = activeTool_ == CaptureAction::Text;
    const RECT screen = ToolbarScreen();
    const auto toolbar = CaptureToolbar::Build(selection_, screen);
    const auto layout = CaptureToolbar::BuildProperty(toolbar, screen, textMode);
    if (!PtInRect(&layout.bounds, screenPoint)) return false;

    if (textMode && PtInRect(&layout.fontButton, screenPoint)) {
        textFontIndex_ = (textFontIndex_ + 1) % static_cast<int>(std::size(AnnotationFonts));
        InvalidateRect(captureWindow_, nullptr, FALSE);
        return true;
    }
    for (size_t index = 0; index < layout.widthButtons.size(); ++index) {
        if (!PtInRect(&layout.widthButtons[index], screenPoint)) continue;
        const int value = textMode ? AnnotationTextSizes[index] : AnnotationWidths[index];
        if (textMode) textSize_ = value;
        else if (activeTool_ == CaptureAction::Pen) penWidth_ = value;
        else if (activeTool_ == CaptureAction::Arrow) arrowWidth_ = value;
        else rectangleWidth_ = value;
        InvalidateRect(captureWindow_, nullptr, FALSE);
        return true;
    }
    for (size_t index = 0; index < layout.colorButtons.size(); ++index) {
        if (!PtInRect(&layout.colorButtons[index], screenPoint)) continue;
        const COLORREF value = AnnotationColors[index];
        if (textMode) textColor_ = value;
        else if (activeTool_ == CaptureAction::Pen) penColor_ = value;
        else if (activeTool_ == CaptureAction::Arrow) arrowColor_ = value;
        else rectangleColor_ = value;
        InvalidateRect(captureWindow_, nullptr, FALSE);
        return true;
    }
    return true;
}

bool CopyText(HWND owner, const std::wstring& text) {
    if (text.empty() || !OpenClipboard(owner)) return false;
    EmptyClipboard();
    const SIZE_T bytes = (text.size() + 1) * sizeof(wchar_t);
    HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (!memory) { CloseClipboard(); return false; }
    void* target = GlobalLock(memory);
    if (!target) { GlobalFree(memory); CloseClipboard(); return false; }
    memcpy(target, text.c_str(), bytes);
    GlobalUnlock(memory);
    const bool ok = SetClipboardData(CF_UNICODETEXT, memory) != nullptr;
    if (!ok) GlobalFree(memory);
    CloseClipboard();
    return ok;
}

void ScreenshotTool::CommitText() {
    if (!editingText_) return;
    if (!pendingText_.empty()) {
        marks_.emplace_back(TextMark{pendingTextPosition_, pendingText_,
            AnnotationFonts[textFontIndex_ % std::size(AnnotationFonts)], textColor_, textSize_});
        redo_.clear();
    }
    pendingText_.clear();
    editingText_ = false;
}

void ScreenshotTool::PaintAnnotations(HDC dc, POINT origin) {
    const int state = SaveDC(dc);
    IntersectClipRect(dc, selection_.left - origin.x, selection_.top - origin.y,
                      selection_.right - origin.x, selection_.bottom - origin.y);
    auto text = [&](const TextMark& mark) {
        HFONT font = CreateFontW(-mark.size, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY,
            DEFAULT_PITCH, mark.fontName.c_str());
        auto old = SelectObject(dc, font);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, mark.color);
        RECT bounds{mark.position.x - origin.x, mark.position.y - origin.y,
                    selection_.right - origin.x, selection_.bottom - origin.y};
        DrawTextW(dc, mark.text.c_str(), -1, &bounds, DT_LEFT | DT_TOP | DT_WORDBREAK | DT_NOPREFIX);
        SelectObject(dc, old);
        DeleteObject(font);
    };
    auto paintShape = [&](const auto& shape) {
        using namespace Gdiplus;
        Graphics g(dc);
        g.SetSmoothingMode(SmoothingModeAntiAlias);
        g.TranslateTransform(static_cast<float>(-origin.x), static_cast<float>(-origin.y));
        const Color color(GetRValue(shape.color), GetGValue(shape.color), GetBValue(shape.color));
        const float width = static_cast<float>(shape.width);
        Pen pen(color, width);
        pen.SetLineCap(LineCapRound, LineCapRound, DashCapRound);
        pen.SetLineJoin(LineJoinRound);
        SolidBrush fill(color);
        using T = std::decay_t<decltype(shape)>;
        if constexpr (std::is_same_v<T, Stroke>) {
            std::vector<Point> points;
            points.reserve(shape.points.size());
            for (auto p : shape.points) points.emplace_back(p.x, p.y);
            if (points.size() > 1) g.DrawLines(&pen, points.data(), static_cast<int>(points.size()));
            else if (!points.empty()) g.FillEllipse(&fill, points[0].X - width/2, points[0].Y - width/2, width, width);
        } else {
            const float x = static_cast<float>(shape.start.x), y = static_cast<float>(shape.start.y);
            const float dx = shape.end.x - x, dy = shape.end.y - y;
            if constexpr (std::is_same_v<T, RectangleMark>) {
                pen.SetLineJoin(LineJoinMiter);
                g.DrawRectangle(&pen, (std::min)(x, x + dx), (std::min)(y, y + dy),
                                std::abs(dx), std::abs(dy));
            } else {
                const float length = std::hypot(dx, dy);
                if (length < 1) return;
                const float head = (std::min)(length * 0.5f, 9.f + width * 3.f);
                auto point = [&](float along, float across) {
                    return PointF(x + (dx*along - dy*across)/length, y + (dy*along + dx*across)/length);
                };
                PointF polygon[]{point(0,0), point(length-head*0.75f, width*0.65f),
                    point(length-head, head*0.43f), point(length,0),
                    point(length-head, -head*0.43f), point(length-head*0.75f,-width*0.65f)};
                g.FillPolygon(&fill, polygon, 6);
            }
        }
    };
    for (const auto& mark : marks_) std::visit([&](const auto& value) {
        if constexpr (std::is_same_v<std::decay_t<decltype(value)>, TextMark>) text(value);
        else paintShape(value);
    }, mark);
    if (editingText_) text({pendingTextPosition_, pendingText_ + L"|",
        AnnotationFonts[textFontIndex_ % std::size(AnnotationFonts)], textColor_, textSize_});
    RestoreDC(dc, state);
}

std::wstring ScreenshotTool::CreateSavePath() const {
    wchar_t overridePath[32768]{};
    DWORD length = GetEnvironmentVariableW(L"DESKTODO_CAPTURE_ROOT", overridePath,
                                             static_cast<DWORD>(std::size(overridePath)));
    std::filesystem::path folder;
    if (length > 0 && length < std::size(overridePath)) {
        folder = overridePath;
    } else {
        PWSTR pictures = nullptr;
        if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Pictures, 0, nullptr, &pictures))) {
            folder = pictures;
            CoTaskMemFree(pictures);
        } else {
            folder = GetAppDataPath();
        }
        folder /= L"DeskTodo Screenshots";
    }
    auto ensureFolder = [](const std::filesystem::path& candidate) {
        std::error_code error;
        std::filesystem::create_directories(candidate, error);
        return !error && std::filesystem::is_directory(candidate, error) && !error;
    };
    if (!ensureFolder(folder)) {
        folder = std::filesystem::path(GetAppDataPath()) / L"Screenshots";
    }
    if (!ensureFolder(folder)) {
        wchar_t temporary[MAX_PATH]{};
        GetTempPathW(MAX_PATH, temporary);
        folder = std::filesystem::path(temporary) / L"DeskTodo Screenshots";
        ensureFolder(folder);
    }
    SYSTEMTIME time{};
    GetLocalTime(&time);
    wchar_t name[128]{};
    swprintf_s(name, L"Screenshot_%04u%02u%02u_%02u%02u%02u_%03u.png",
        time.wYear, time.wMonth, time.wDay, time.wHour, time.wMinute,
        time.wSecond, time.wMilliseconds);
    return (folder / name).wstring();
}

bool ScreenshotTool::SavePng(HBITMAP bitmap, const std::wstring& path) {
    IWICImagingFactory* factory = nullptr;
    IWICBitmap* source = nullptr;
    IWICStream* stream = nullptr;
    IWICBitmapEncoder* encoder = nullptr;
    IWICBitmapFrameEncode* frame = nullptr;
    IPropertyBag2* properties = nullptr;
    HRESULT result = CoCreateInstance(CLSID_WICImagingFactory, nullptr,
        CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory));
    if (SUCCEEDED(result)) result = factory->CreateBitmapFromHBITMAP(bitmap, nullptr,
        WICBitmapIgnoreAlpha, &source);
    if (SUCCEEDED(result)) result = factory->CreateStream(&stream);
    if (SUCCEEDED(result)) result = stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE);
    if (SUCCEEDED(result)) result = factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder);
    if (SUCCEEDED(result)) result = encoder->Initialize(stream, WICBitmapEncoderNoCache);
    if (SUCCEEDED(result)) result = encoder->CreateNewFrame(&frame, &properties);
    if (SUCCEEDED(result)) result = frame->Initialize(properties);
    if (SUCCEEDED(result)) result = frame->WriteSource(source, nullptr);
    if (SUCCEEDED(result)) result = frame->Commit();
    if (SUCCEEDED(result)) result = encoder->Commit();
    if (properties) properties->Release();
    if (frame) frame->Release();
    if (encoder) encoder->Release();
    if (stream) stream->Release();
    if (source) source->Release();
    if (factory) factory->Release();
    return SUCCEEDED(result);
}

bool ScreenshotTool::CopyToClipboard(HBITMAP bitmap, HWND owner) {
    HBITMAP copy = static_cast<HBITMAP>(CopyImage(bitmap, IMAGE_BITMAP, 0, 0,
                                                  LR_CREATEDIBSECTION));
    if (!owner) owner = captureWindow_;
    if (!copy || !OpenClipboard(owner)) {
        if (copy) DeleteObject(copy);
        return false;
    }
    EmptyClipboard();
    const bool bitmapSet = SetClipboardData(CF_BITMAP, copy) != nullptr;
    HGLOBAL dibData = nullptr;
    BITMAP details{};
    if (GetObjectW(bitmap, sizeof(details), &details) &&
        details.bmWidth > 0 && details.bmHeight > 0) {
        BITMAPINFOHEADER header{};
        header.biSize = sizeof(header);
        header.biWidth = details.bmWidth;
        header.biHeight = details.bmHeight;
        header.biPlanes = 1;
        header.biBitCount = 32;
        header.biCompression = BI_RGB;
        const DWORD stride = static_cast<DWORD>(details.bmWidth) * 4;
        const DWORD imageSize = stride * static_cast<DWORD>(details.bmHeight);
        header.biSizeImage = imageSize;
        dibData = GlobalAlloc(GMEM_MOVEABLE, sizeof(BITMAPINFOHEADER) + imageSize);
        if (dibData) {
            void* memory = GlobalLock(dibData);
            if (memory) {
                memcpy(memory, &header, sizeof(header));
                BITMAPINFO info{};
                info.bmiHeader = header;
                HDC dc = GetDC(nullptr);
                const int copied = dc ? GetDIBits(dc, bitmap, 0,
                    static_cast<UINT>(details.bmHeight),
                    static_cast<BYTE*>(memory) + sizeof(BITMAPINFOHEADER),
                    &info, DIB_RGB_COLORS) : 0;
                if (dc) ReleaseDC(nullptr, dc);
                GlobalUnlock(dibData);
                if (copied != details.bmHeight) {
                    GlobalFree(dibData);
                    dibData = nullptr;
                }
            } else {
                GlobalFree(dibData);
                dibData = nullptr;
            }
        }
    }
    if (dibData) {
        const bool dibSet = SetClipboardData(CF_DIB, dibData) != nullptr;
        if (!dibSet) GlobalFree(dibData);
        CloseClipboard();
        if (!bitmapSet) DeleteObject(copy);
        return bitmapSet || dibSet;
    }
    CloseClipboard();
    if (!bitmapSet) DeleteObject(copy);
    return bitmapSet;
}

bool ScreenshotTool::SavePinnedAs(Pin& pin) {
    if (!pin.bitmap) return false;
    if (!SaveBitmapAs(pin.bitmap, pin.window)) return false;
    SetWindowTextW(pin.window, lastSavedPath_.c_str());
    return true;
}

bool ScreenshotTool::SaveBitmapAs(HBITMAP bitmap, HWND owner) {
    if (!bitmap) return false;
    std::filesystem::path suggested = CreateSavePath();
    if (!lastSaveDirectory_.empty()) suggested = std::filesystem::path(lastSaveDirectory_) / suggested.filename();
    wchar_t path[32768]{};
    wcsncpy_s(path, suggested.c_str(), _TRUNCATE);
    OPENFILENAMEW dialog{ sizeof(dialog) };
    dialog.hwndOwner = owner;
    dialog.lpstrFilter = L"PNG 图像 (*.png)\0*.png\0所有文件 (*.*)\0*.*\0\0";
    dialog.lpstrFile = path;
    dialog.nMaxFile = static_cast<DWORD>(std::size(path));
    dialog.lpstrDefExt = L"png";
    dialog.lpstrTitle = L"保存截图";
    dialog.Flags = OFN_EXPLORER | OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (!GetSaveFileNameW(&dialog)) {
        if (CommDlgExtendedError() != 0) {
            MessageBoxW(owner, L"无法打开保存窗口，请重试。", L"DeskTodo 截图", MB_OK | MB_ICONERROR);
        }
        return false;
    }
    if (!SavePng(bitmap, path)) {
        MessageBoxW(owner, L"无法保存截图，请选择其他文件夹后重试。",
                    L"DeskTodo 截图", MB_OK | MB_ICONERROR);
        return false;
    }
    lastSavedPath_ = path;
    lastSaveSucceeded_ = true;
    lastSaveDirectory_ = std::filesystem::path(path).parent_path().wstring();
    return true;
}

HBITMAP ScreenshotTool::CreateSelectionBitmap() {
    CommitText();
    if (!CaptureRegion::IsValid(selection_) || !screenBitmap_) return nullptr;
    const RECT region = ToClientRect(selection_, virtualScreen_);
    const int width = region.right - region.left;
    const int height = region.bottom - region.top;
    HDC screen = GetDC(nullptr);
    HDC source = screen ? CreateCompatibleDC(screen) : nullptr;
    HDC target = screen ? CreateCompatibleDC(screen) : nullptr;
    HBITMAP bitmap = screen ? CreateCompatibleBitmap(screen, width, height) : nullptr;
    if (!screen || !source || !target || !bitmap) {
        if (bitmap) DeleteObject(bitmap);
        if (source) DeleteDC(source);
        if (target) DeleteDC(target);
        if (screen) ReleaseDC(nullptr, screen);
        return nullptr;
    }
    HGDIOBJ oldSource = SelectObject(source, screenBitmap_);
    HGDIOBJ oldTarget = SelectObject(target, bitmap);
    const bool copied = BitBlt(target, 0, 0, width, height, source,
        region.left, region.top, SRCCOPY) == TRUE;
    if (copied) PaintAnnotations(target, { selection_.left, selection_.top });
    SelectObject(source, oldSource);
    SelectObject(target, oldTarget);
    DeleteDC(source);
    DeleteDC(target);
    ReleaseDC(nullptr, screen);
    if (!copied) { DeleteObject(bitmap); return nullptr; }
    return bitmap;
}

void ScreenshotTool::ExecuteCaptureAction(CaptureAction action) {
    if (action == CaptureAction::None) return;
    if (action == CaptureAction::Cancel) { CancelCapture(); return; }
    if (ocrWork_) return;
    if ((annotating_ || movingSelection_ || resizingEdges_) && GetCapture() == captureWindow_)
        ReleaseCapture(); // WM_CAPTURECHANGED commits the latest pointer position.
    if (annotating_ || movingSelection_ || resizingEdges_) return;
    CommitText();
    if (action == CaptureAction::Move || action == CaptureAction::Arrow || action == CaptureAction::Pen ||
        action == CaptureAction::Text || action == CaptureAction::Rectangle) {
        activeTool_ = activeTool_ == action ? CaptureAction::Move : action;
        InvalidateRect(captureWindow_, nullptr, FALSE);
        return;
    }
    if (action == CaptureAction::Undo || action == CaptureAction::Redo || action == CaptureAction::Clear) {
        auto& from = action == CaptureAction::Redo ? redo_ : marks_;
        auto& to = action == CaptureAction::Redo ? marks_ : redo_;
        while (!from.empty()) {
            to.push_back(std::move(from.back()));
            from.pop_back();
            if (action != CaptureAction::Clear) break;
        }
        InvalidateRect(captureWindow_, nullptr, FALSE);
        return;
    }
    // Finish manipulation before exporting, including the annotation offsets.
    // WM_CAPTURECHANGED must run before the save dialog blocks mouse messages.
    if (GetCapture() == captureWindow_) ReleaseCapture();
    HBITMAP bitmap = CreateSelectionBitmap();
    if (!bitmap) {
        MessageBoxW(captureWindow_, L"无法读取选区内容，请重新选择。",
                    L"DeskTodo 截图", MB_OK | MB_ICONERROR);
        return;
    }
    const RECT sourceRegion = selection_;
    if (action == CaptureAction::Pin) {
        lastSavedPath_.clear();
        lastSaveSucceeded_ = false;
        CancelCapture();
        ShowPinnedBitmap(bitmap, sourceRegion);
        return;
    }
    if (action == CaptureAction::Save) {
        saving_ = true;
        if (GetCapture() == captureWindow_) ReleaseCapture();
        const bool saved = SaveBitmapAs(bitmap, captureWindow_);
        saving_ = false;
        DeleteObject(bitmap);
        if (saved) CancelCapture();
        else {
            SetForegroundWindow(captureWindow_);
            InvalidateRect(captureWindow_, nullptr, FALSE);
        }
        return;
    }
    if (action == CaptureAction::Copy) {
        const bool copied = CopyToClipboard(bitmap);
        DeleteObject(bitmap);
        if (copied) CancelCapture();
        else MessageBoxW(captureWindow_, L"无法复制截图到剪贴板。",
                         L"DeskTodo 截图", MB_OK | MB_ICONERROR);
        return;
    }
    if (action == CaptureAction::Translate) {
        GdiFlush();
        bool direct=directTranslation_;
        hiddenEditor_=nullptr;
        CancelCapture();
        TranslationWindow::Show(nullptr,bitmap,sourceRegion,direct);
        return;
    }
    if (action == CaptureAction::Ocr || action == CaptureAction::LatexOcr) {
        GdiFlush(); // Finish UI-thread drawing before the worker reads this bitmap.
        ocrWork_ = std::make_unique<OcrWork>();
        ocrWork_->latex = action == CaptureAction::LatexOcr;
        OcrWork* work = ocrWork_.get();
        try {
            ocrThread_ = std::thread([work, bitmap] {
                try {
                    work->success = work->latex
                        ? OcrService::RecognizeLatexBitmap(bitmap, work->text, work->error)
                        : OcrService::RecognizeBitmap(bitmap, work->text, work->error);
                } catch (...) {
                    work->error = L"文字识别失败，请重新截取后重试。";
                }
                DeleteObject(bitmap);
                work->complete = true;
            });
        } catch (...) {
            DeleteObject(bitmap);
            ocrWork_.reset();
            MessageBoxW(captureWindow_, L"无法启动文字识别，请稍后重试。", L"DeskTodo OCR", MB_OK | MB_ICONERROR);
            return;
        }
        SetTimer(captureWindow_, OcrTimerId, 50, nullptr);
        InvalidateRect(captureWindow_, nullptr, FALSE);
    }
}

void ScreenshotTool::FinishOcr() {
    if (!ocrWork_ || !ocrWork_->complete.load()) return;
    KillTimer(captureWindow_, OcrTimerId);
    ocrThread_.join();
    auto work = std::move(ocrWork_);
    if (!work->success) {
        InvalidateRect(captureWindow_, nullptr, FALSE);
        MessageBoxW(captureWindow_, work->error.c_str(), L"DeskTodo OCR", MB_OK | MB_ICONINFORMATION);
        return;
    }
    CopyText(captureWindow_, work->text);
    CancelCapture();
    OcrResultWindow::Show(nullptr, work->text, work->latex ? L"LaTeX 识别结果" : L"OCR 识别结果");
}

void ScreenshotTool::CompleteCapture() {
    if (!CaptureRegion::IsValid(selection_)) { CancelCapture(); return; }
    const RECT clientRegion = ToClientRect(selection_, virtualScreen_);
    const int width = clientRegion.right - clientRegion.left;
    const int height = clientRegion.bottom - clientRegion.top;
    HDC screen = GetDC(nullptr);
    HDC source = CreateCompatibleDC(screen);
    HDC target = CreateCompatibleDC(screen);
    HBITMAP cropped = CreateCompatibleBitmap(screen, width, height);
    if (!screen || !source || !target || !cropped) {
        if (cropped) DeleteObject(cropped);
        if (source) DeleteDC(source);
        if (target) DeleteDC(target);
        if (screen) ReleaseDC(nullptr, screen);
        CancelCapture();
        MessageBoxW(nullptr, L"无法创建截图位图，请重试。", L"DeskTodo 截图",
                    MB_OK | MB_ICONERROR);
        return;
    }
    HGDIOBJ oldSource = SelectObject(source, screenBitmap_);
    HGDIOBJ oldTarget = SelectObject(target, cropped);
    const bool copied = BitBlt(target, 0, 0, width, height, source,
        clientRegion.left, clientRegion.top, SRCCOPY) == TRUE;
    SelectObject(source, oldSource);
    SelectObject(target, oldTarget);
    DeleteDC(source);
    DeleteDC(target);
    ReleaseDC(nullptr, screen);
    if (!copied) {
        DeleteObject(cropped);
        CancelCapture();
        MessageBoxW(nullptr, L"读取屏幕内容失败，请重试。", L"DeskTodo 截图",
                    MB_OK | MB_ICONERROR);
        return;
    }
    CopyToClipboard(cropped);
    lastSavedPath_ = CreateSavePath();
    lastSaveSucceeded_ = SavePng(cropped, lastSavedPath_);
    const RECT sourceRegion = selection_;
    CancelCapture();
    ShowPinnedBitmap(cropped, sourceRegion);
    if (!lastSaveSucceeded_) {
        MessageBoxW(pins_.empty() ? nullptr : pins_.back()->window, L"自动保存失败，截图仍保留在贴图中。\n右键贴图可选择“另存为”。",
                    L"DeskTodo 截图", MB_OK | MB_ICONWARNING);
    }
}

void ScreenshotTool::ShowPinnedBitmap(HBITMAP bitmap, const RECT& sourceRegion) {
    pins_.erase(std::remove_if(pins_.begin(), pins_.end(),
        [](const auto& p) { return !p->window; }), pins_.end());
    auto& pin = *pins_.emplace_back(std::make_unique<Pin>());
    pin.owner = this;
    pin.bitmap = bitmap;
    BITMAP details{};
    GetObjectW(bitmap, sizeof(details), &details);
    pin.size = { details.bmWidth, details.bmHeight };
    const SIZE preview = CaptureRegion::FitPreview(
        { 0, 0, details.bmWidth, details.bmHeight });
    pin.scale = static_cast<double>(preview.cx) / details.bmWidth;
    const wchar_t* title = lastSaveSucceeded_
        ? lastSavedPath_.c_str() : L"截图贴图（未保存，右键另存为）";
    pin.window = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW,
        PinClass, title, WS_POPUP,
        sourceRegion.left, sourceRegion.top, preview.cx, preview.cy,
        nullptr, nullptr, instance_, &pin);
    if (pin.window) {
        ShowWindow(pin.window, SW_SHOW);
        SetForegroundWindow(pin.window);
    }
}

void ScreenshotTool::PaintPin(Pin& pin, HDC dc) {
    RECT client{};
    GetClientRect(pin.window, &client);
    HDC source = CreateCompatibleDC(dc);
    HGDIOBJ old = SelectObject(source, pin.bitmap);
    SetStretchBltMode(dc, HALFTONE);
    StretchBlt(dc, 0, 0, client.right, client.bottom, source,
               0, 0, pin.size.cx, pin.size.cy, SRCCOPY);
    SelectObject(source, old);
    DeleteDC(source);
    if (!pin.hovered) return;
    RECT close{ client.right - 26, 6, client.right - 6, 26 };
    FillArea(dc, close, RGB(30, 33, 41));
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, RGB(245, 246, 248));
    DrawTextW(dc, L"×", -1, &close, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
}

void ScreenshotTool::ResizePin(Pin& pin, double scale) {
    if (!pin.window || !pin.bitmap || pin.size.cx <= 0 ||
        pin.size.cy <= 0) {
        return;
    }
    pin.scale = (std::clamp)(scale, 0.2, 3.0);
    const int width = (std::max)(1, static_cast<int>(pin.size.cx * pin.scale));
    const int height = (std::max)(1, static_cast<int>(pin.size.cy * pin.scale));
    SetWindowPos(pin.window, HWND_TOPMOST, 0, 0, width, height,
                 SWP_NOMOVE | SWP_NOACTIVATE);
    InvalidateRect(pin.window, nullptr, FALSE);
}

LRESULT CALLBACK ScreenshotTool::CaptureWindowProc(HWND window, UINT message,
                                                    WPARAM wp, LPARAM lp) {
    auto* self = reinterpret_cast<ScreenshotTool*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (message == WM_NCCREATE) {
        self = static_cast<ScreenshotTool*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
        self->captureWindow_ = window;
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    }
    return self ? self->OnCaptureMessage(message, wp, lp) : DefWindowProcW(window, message, wp, lp);
}

void ScreenshotTool::UpdateCaptureCursor(POINT screenPoint) {
    LPCWSTR cursor = IDC_CROSS;
    if (ocrWork_ || saving_) cursor = IDC_APPSTARTING;
    else if (selectionReady_ && !selecting_) {
        const RECT screen = ToolbarScreen();
        const auto toolbar = CaptureToolbar::Build(selection_, screen);
        const auto properties = CaptureToolbar::BuildProperty(toolbar, screen, activeTool_ == CaptureAction::Text);
        const bool overControls = PtInRect(&toolbar.bounds, screenPoint) ||
            (IsStyleToolActive() && PtInRect(&properties.bounds, screenPoint));
        const unsigned edges = resizingEdges_ ? resizingEdges_ :
            (overControls || annotating_ || movingSelection_ ? CaptureRegion::None :
             CaptureRegion::HitTestResize(selection_, screenPoint));
        if (edges == (CaptureRegion::Left | CaptureRegion::Top) ||
            edges == (CaptureRegion::Right | CaptureRegion::Bottom)) cursor = IDC_SIZENWSE;
        else if (edges == (CaptureRegion::Right | CaptureRegion::Top) ||
                 edges == (CaptureRegion::Left | CaptureRegion::Bottom)) cursor = IDC_SIZENESW;
        else if (edges & (CaptureRegion::Left | CaptureRegion::Right)) cursor = IDC_SIZEWE;
        else if (edges & (CaptureRegion::Top | CaptureRegion::Bottom)) cursor = IDC_SIZENS;
        else if (movingSelection_ || (!overControls && activeTool_ == CaptureAction::Move &&
                                     PtInRect(&selection_, screenPoint))) cursor = IDC_SIZEALL;
        else if (overControls) cursor = IDC_HAND;
        else if (activeTool_ == CaptureAction::Text && PtInRect(&selection_, screenPoint)) cursor = IDC_IBEAM;
    }
    SetCursor(LoadCursorW(nullptr, cursor));
}

LRESULT ScreenshotTool::OnCaptureMessage(UINT message, WPARAM wp, LPARAM lp) {
    if (saving_ && (message == WM_LBUTTONDOWN || message == WM_LBUTTONDBLCLK || message == WM_LBUTTONUP ||
        message == WM_MOUSEMOVE || message == WM_RBUTTONUP || message == WM_KEYDOWN ||
        message == WM_CHAR || message == WM_CLOSE)) return 0;
    if (ocrWork_ && ((message == WM_LBUTTONDOWN || message == WM_LBUTTONDBLCLK || message == WM_LBUTTONUP ||
                     message == WM_MOUSEMOVE || message == WM_CHAR) ||
                    (message == WM_KEYDOWN && wp != VK_ESCAPE))) return 0;
    switch (message) {
    case WM_SETCURSOR: {
        POINT point{};
        GetPhysicalCursorPos(&point);
        UpdateCaptureCursor(point);
        return TRUE;
    }
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: {
        PAINTSTRUCT paint{};
        HDC dc = BeginPaint(captureWindow_, &paint);
        PaintCapture(dc);
        EndPaint(captureWindow_, &paint);
        return 0;
    }
    case WM_LBUTTONDBLCLK: {
        POINT point{GET_X_LPARAM(lp) + virtualScreen_.left, GET_Y_LPARAM(lp) + virtualScreen_.top};
        const auto bar = CaptureToolbar::Build(selection_, ToolbarScreen());
        if (selectionReady_ && activeTool_ == CaptureAction::Move && PtInRect(&selection_, point) &&
            !PtInRect(&bar.bounds, point)) {
            ExecuteCaptureAction(CaptureAction::Copy);
            return 0;
        }
        return OnCaptureMessage(WM_LBUTTONDOWN, wp, lp);
    }
    case WM_LBUTTONDOWN: {
        POINT screenPoint{ GET_X_LPARAM(lp) + virtualScreen_.left,
                           GET_Y_LPARAM(lp) + virtualScreen_.top };
        cursorPosition_ = screenPoint;
        cursorPositionValid_ = true;
        {
            std::wstringstream stream;
            stream << L"CaptureMouseDown: x=" << screenPoint.x << L" y=" << screenPoint.y
                   << L" ready=" << (selectionReady_ ? 1 : 0);
            CaptureDiag(stream.str());
        }
        if (selectionReady_) {
            if (HandlePropertyClick(screenPoint)) return 0;
            const CaptureAction action = CaptureToolbar::HitTest(
                CaptureToolbar::Build(selection_, ToolbarScreen()), screenPoint);
            {
                std::wstringstream stream;
                stream << L"CaptureToolbarHit: action=" << static_cast<int>(action);
                CaptureDiag(stream.str());
            }
            if (action != CaptureAction::None) {
                clickedHintAction_ = action;
                KillTimer(captureWindow_, CaptureHintTimerId);
                SetTimer(captureWindow_, CaptureHintTimerId, 1400, nullptr);
                InvalidateRect(captureWindow_, nullptr, FALSE);
                ExecuteCaptureAction(action);
                return 0;
            }
            CommitText();
            resizingEdges_ = CaptureRegion::HitTestResize(selection_, screenPoint);
            if (resizingEdges_ != CaptureRegion::None) {
                actionStart_ = screenPoint;
                moveStartSelection_ = selection_;
                hoveredHintAction_ = CaptureAction::None;
                SetCapture(captureWindow_);
                UpdateCaptureCursor(screenPoint);
                return 0;
            }
            if (PtInRect(&selection_, screenPoint)) {
                actionStart_ = screenPoint;
                if (activeTool_ == CaptureAction::Move) {
                    movingSelection_ = true;
                    moveStartSelection_ = selection_;
                    SetCapture(captureWindow_);
                    return 0;
                }
                if (activeTool_ == CaptureAction::Pen) {
                    redo_.clear();
                    marks_.emplace_back(Stroke{{screenPoint}, penColor_, penWidth_});
                    annotating_ = true; SetCapture(captureWindow_); return 0;
                }
                if (activeTool_ == CaptureAction::Arrow) {
                    redo_.clear();
                    marks_.emplace_back(ArrowMark{screenPoint, screenPoint, arrowColor_, arrowWidth_});
                    annotating_ = true; SetCapture(captureWindow_); return 0;
                }
                if (activeTool_ == CaptureAction::Rectangle) {
                    redo_.clear();
                    marks_.emplace_back(RectangleMark{ screenPoint, screenPoint,
                                            rectangleColor_, rectangleWidth_ });
                    annotating_ = true; SetCapture(captureWindow_); return 0;
                }
                if (activeTool_ == CaptureAction::Text) {
                    pendingTextPosition_ = screenPoint;
                    pendingText_.clear();
                    editingText_ = true;
                    InvalidateRect(captureWindow_, nullptr, FALSE);
                    SetFocus(captureWindow_);
                    return 0;
                }
            }
        }
        marks_.clear();
        redo_.clear();
        selecting_ = true;
        selectionReady_ = false;
        selectionStart_ = CaptureRegion::ClampPoint(screenPoint, virtualScreen_);
        selection_ = { selectionStart_.x, selectionStart_.y,
                       selectionStart_.x, selectionStart_.y };
        SetCursor(LoadCursorW(nullptr, IDC_CROSS));
        SetCapture(captureWindow_);
        return 0;
    }
    case WM_MOUSEMOVE: {
        POINT hoverPoint{ GET_X_LPARAM(lp) + virtualScreen_.left,
                           GET_Y_LPARAM(lp) + virtualScreen_.top };
        const POINT previous = cursorPosition_;
        const bool wasVisible = cursorPositionValid_;
        cursorPosition_ = hoverPoint;
        cursorPositionValid_ = true;
        CaptureAction hoverAction = CaptureAction::None;
        if (selectionReady_ && !selecting_ && !movingSelection_ && !annotating_ && !resizingEdges_) {
            hoverAction = CaptureToolbar::HitTest(
                CaptureToolbar::Build(selection_, ToolbarScreen()), hoverPoint);
            if (hoverAction == hoveredHintAction_ && wasVisible) {
                UpdateCaptureCursor(hoverPoint);
                if (previous.x != hoverPoint.x || previous.y != hoverPoint.y) {
                    for (POINT point : {previous, hoverPoint}) {
                        auto dirty = MagnifierBounds(point, virtualScreen_);
                        InflateRect(&dirty, 2, 2);
                        InvalidateRect(captureWindow_, &dirty, FALSE);
                    }
                }
                return 0;
            }
        }
        if (hoverAction != hoveredHintAction_) hoveredHintAction_ = hoverAction;
        UpdateCaptureCursor(hoverPoint);
        InvalidateRect(captureWindow_, nullptr, FALSE);
        if (resizingEdges_) {
            selection_ = CaptureRegion::Resize(moveStartSelection_, resizingEdges_,
                {hoverPoint.x - actionStart_.x, hoverPoint.y - actionStart_.y}, virtualScreen_);
            return 0;
        }
        if (movingSelection_) {
            POINT current{ GET_X_LPARAM(lp) + virtualScreen_.left,
                           GET_Y_LPARAM(lp) + virtualScreen_.top };
            const LONG dx = current.x - actionStart_.x;
            const LONG dy = current.y - actionStart_.y;
            selection_ = moveStartSelection_;
            OffsetRect(&selection_, dx, dy);
            const LONG fixX = selection_.left < virtualScreen_.left ? virtualScreen_.left - selection_.left :
                (selection_.right > virtualScreen_.right ? virtualScreen_.right - selection_.right : 0);
            const LONG fixY = selection_.top < virtualScreen_.top ? virtualScreen_.top - selection_.top :
                (selection_.bottom > virtualScreen_.bottom ? virtualScreen_.bottom - selection_.bottom : 0);
            OffsetRect(&selection_, fixX, fixY);
            InvalidateRect(captureWindow_, nullptr, FALSE);
            return 0;
        }
        if (annotating_) {
            POINT current{ GET_X_LPARAM(lp) + virtualScreen_.left,
                           GET_Y_LPARAM(lp) + virtualScreen_.top };
            current.x = (std::clamp)(current.x, selection_.left, selection_.right - 1);
            current.y = (std::clamp)(current.y, selection_.top, selection_.bottom - 1);
            const bool constrain = GetKeyState(VK_SHIFT) & 0x8000;
            LONG dx = current.x - actionStart_.x, dy = current.y - actionStart_.y;
            if (auto* stroke = std::get_if<Stroke>(&marks_.back())) {
                if (constrain) {
                    stroke->points.resize(1);
                    if (std::abs(dx) >= std::abs(dy)) current.y = actionStart_.y; else current.x = actionStart_.x;
                }
                if (stroke->points.back().x != current.x || stroke->points.back().y != current.y) stroke->points.push_back(current);
            } else if (auto* arrow = std::get_if<ArrowMark>(&marks_.back())) {
                if (constrain) {
                    if (std::abs(dx) >= std::abs(dy)) current.y = actionStart_.y; else current.x = actionStart_.x;
                }
                arrow->end = current;
            } else if (auto* rect = std::get_if<RectangleMark>(&marks_.back())) {
                if (constrain) {
                    LONG side = (std::min)(std::abs(dx), std::abs(dy));
                    current = {actionStart_.x + (dx < 0 ? -side : side), actionStart_.y + (dy < 0 ? -side : side)};
                }
                rect->end = current;
            }
            InvalidateRect(captureWindow_, nullptr, FALSE);
            return 0;
        }
        if (selecting_) {
            POINT current{ GET_X_LPARAM(lp) + virtualScreen_.left,
                           GET_Y_LPARAM(lp) + virtualScreen_.top };
            selection_ = CaptureRegion::Normalize(selectionStart_, CaptureRegion::ClampPoint(current, virtualScreen_));
            InvalidateRect(captureWindow_, nullptr, FALSE);
        }
        return 0;
    }
    case WM_LBUTTONUP:
        // The release can arrive at a newer point than the final mouse move.
        if (movingSelection_ || annotating_) OnCaptureMessage(WM_MOUSEMOVE, 0, lp);
        if (resizingEdges_) {
            POINT current{GET_X_LPARAM(lp) + virtualScreen_.left, GET_Y_LPARAM(lp) + virtualScreen_.top};
            selection_ = CaptureRegion::Resize(moveStartSelection_, resizingEdges_,
                {current.x - actionStart_.x, current.y - actionStart_.y}, virtualScreen_);
            resizingEdges_ = CaptureRegion::None;
            if (GetCapture() == captureWindow_) ReleaseCapture();
            UpdateCaptureCursor(current);
            InvalidateRect(captureWindow_, nullptr, FALSE);
            return 0;
        }
        if (movingSelection_ || annotating_) {
            if (movingSelection_) {
                const LONG dx = selection_.left - moveStartSelection_.left;
                const LONG dy = selection_.top - moveStartSelection_.top;
                auto shift = [&](POINT& p) { p.x += dx; p.y += dy; };
                for (auto* history : {&marks_, &redo_}) for (auto& mark : *history) {
                    std::visit([&](auto& value) {
                        using T = std::decay_t<decltype(value)>;
                        if constexpr (std::is_same_v<T, Stroke>) for (auto& p : value.points) shift(p);
                        else if constexpr (std::is_same_v<T, TextMark>) shift(value.position);
                        else { shift(value.start); shift(value.end); }
                    }, mark);
                }
            }
            movingSelection_ = false;
            annotating_ = false;
            if (GetCapture() == captureWindow_) ReleaseCapture();
            InvalidateRect(captureWindow_, nullptr, FALSE);
            return 0;
        }
        if (selecting_) {
            selecting_ = false;
            if (GetCapture() == captureWindow_) ReleaseCapture();
            POINT current{ GET_X_LPARAM(lp) + virtualScreen_.left,
                           GET_Y_LPARAM(lp) + virtualScreen_.top };
            selection_ = CaptureRegion::Normalize(selectionStart_, CaptureRegion::ClampPoint(current, virtualScreen_));
            selectionReady_ = CaptureRegion::IsValid(selection_);
            if (selectionReady_ && directTranslation_) { ExecuteCaptureAction(CaptureAction::Translate); return 0; }
            if (selectionReady_) SetCursor(LoadCursorW(nullptr, IDC_ARROW));
            {
                std::wstringstream stream;
                stream << L"CaptureMouseUp: left=" << selection_.left
                       << L" top=" << selection_.top
                       << L" right=" << selection_.right
                       << L" bottom=" << selection_.bottom
                       << L" ready=" << (selectionReady_ ? 1 : 0);
                CaptureDiag(stream.str());
            }
            InvalidateRect(captureWindow_, nullptr, FALSE);
        }
        return 0;
    case WM_KEYDOWN:
        if (wp == VK_ESCAPE) { CancelCapture(); return 0; }
        if (wp == VK_RETURN && selectionReady_ && !editingText_) {
            ExecuteCaptureAction(CaptureAction::Copy);
            return 0;
        }
        if (wp=='T' && selectionReady_ && activeTool_!=CaptureAction::Text && !IsControlPressed()) {
            directTranslation_=true; ExecuteCaptureAction(CaptureAction::Translate); return 0;
        }
        if (selectionReady_ && IsControlPressed()) {
            if (wp == 'Z' || wp == 'Y') {
                ExecuteCaptureAction(wp == 'Y' || (GetKeyState(VK_SHIFT) & 0x8000)
                    ? CaptureAction::Redo : CaptureAction::Undo);
                return 0;
            }
            if (wp == 'V' && editingText_) {
                if (OpenClipboard(captureWindow_)) {
                    if (HANDLE handle = GetClipboardData(CF_UNICODETEXT)) {
                        if (auto* value = static_cast<const wchar_t*>(GlobalLock(handle))) {
                            pendingText_.append(value, wcsnlen_s(value, GlobalSize(handle) / sizeof(wchar_t)));
                            GlobalUnlock(handle);
                        }
                    }
                    CloseClipboard();
                    InvalidateRect(captureWindow_, nullptr, FALSE);
                }
                return 0;
            }
            if (wp == 'C') { ExecuteCaptureAction(CaptureAction::Copy); return 0; }
            if (wp == 'V') { ExecuteCaptureAction(CaptureAction::Pin); return 0; }
            if (wp == 'S') { ExecuteCaptureAction(CaptureAction::Save); return 0; }
        }
        break;
    case WM_CAPTURECHANGED:
        // SetCapture can notify us even when capture remains on this window.
        // Only finish a drag when capture actually transfers away.
        if (reinterpret_cast<HWND>(lp) == captureWindow_) return 0;
        if (directTranslation_ && selecting_) { selecting_=false; CancelCapture(); return 0; }
        if (selecting_ || resizingEdges_ || movingSelection_ || annotating_) {
            OnCaptureMessage(WM_LBUTTONUP, 0, MAKELPARAM(
                cursorPosition_.x - virtualScreen_.left, cursorPosition_.y - virtualScreen_.top));
        }
        return 0;
    case WM_CHAR:
        if (editingText_ && selectionReady_) {
            if (wp == VK_RETURN) {
                if (GetKeyState(VK_SHIFT) & 0x8000) pendingText_ += L"\n";
                else CommitText();
            } else if (wp == VK_BACK) {
                if (pendingText_.size() > 1 && IS_LOW_SURROGATE(pendingText_.back()) &&
                    IS_HIGH_SURROGATE(pendingText_[pendingText_.size()-2])) pendingText_.pop_back();
                if (!pendingText_.empty()) pendingText_.pop_back();
            } else if (wp >= 32) {
                pendingText_.push_back(static_cast<wchar_t>(wp));
            }
            InvalidateRect(captureWindow_, nullptr, FALSE);
            return 0;
        }
        break;
    case WM_RBUTTONUP:
        CancelCapture();
        return 0;
    case WM_TIMER:
        if (wp == OcrTimerId) { FinishOcr(); return 0; }
        if (wp == CaptureHintTimerId) {
            KillTimer(captureWindow_, CaptureHintTimerId);
            clickedHintAction_ = CaptureAction::None;
            InvalidateRect(captureWindow_, nullptr, FALSE);
            return 0;
        }
        break;
    case WM_CLOSE:
        CancelCapture();
        return 0;
    case WM_DESTROY:
        captureWindow_ = nullptr;
        cursorPositionValid_ = false;
        return 0;
    }
    return DefWindowProcW(captureWindow_, message, wp, lp);
}

LRESULT CALLBACK ScreenshotTool::PinWindowProc(HWND window, UINT message,
                                                WPARAM wp, LPARAM lp) {
    auto* self = reinterpret_cast<Pin*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (message == WM_NCCREATE) {
        self = static_cast<Pin*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
        self->window = window;
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    }
    return self ? self->owner->OnPinMessage(*self, message, wp, lp) : DefWindowProcW(window, message, wp, lp);
}

LRESULT ScreenshotTool::OnPinMessage(Pin& pin, UINT message, WPARAM wp, LPARAM lp) {
    switch (message) {
    case WM_SETCURSOR:
        SetCursor(LoadCursorW(nullptr, IDC_ARROW));
        return TRUE;
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: {
        PAINTSTRUCT paint{};
        HDC dc = BeginPaint(pin.window, &paint);
        PaintPin(pin, dc);
        EndPaint(pin.window, &paint);
        return 0;
    }
    case WM_LBUTTONDOWN: {
        RECT client{};
        GetClientRect(pin.window, &client);
        POINT point{ GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        if (pin.hovered && point.x >= client.right - 30 && point.y <= 30) {
            DestroyWindow(pin.window);
            return 0;
        }
        pin.dragging = true;
        GetPhysicalCursorPos(&pin.start);
        GetWindowRect(pin.window, &pin.bounds);
        SetCapture(pin.window);
        return 0;
    }
    case WM_MOUSELEAVE:
        pin.hovered = false;
        InvalidateRect(pin.window, nullptr, FALSE);
        return 0;
    case WM_CAPTURECHANGED:
        pin.dragging = false;
        return 0;
    case WM_MOUSEMOVE:
        if (!pin.hovered) {
            TRACKMOUSEEVENT request{sizeof(request), TME_LEAVE, pin.window, 0};
            pin.hovered = TrackMouseEvent(&request) != FALSE;
            InvalidateRect(pin.window, nullptr, FALSE);
        }
        if (pin.dragging) {
            POINT cursor{};
            GetPhysicalCursorPos(&cursor);
            SetWindowPos(pin.window, HWND_TOPMOST,
                pin.bounds.left + cursor.x - pin.start.x,
                pin.bounds.top + cursor.y - pin.start.y,
                0, 0, SWP_NOSIZE);
        }
        return 0;
    case WM_LBUTTONUP:
        pin.dragging = false;
        if (GetCapture() == pin.window) ReleaseCapture();
        return 0;
    case WM_LBUTTONDBLCLK:
    case WM_CLOSE:
        DestroyWindow(pin.window);
        return 0;
    case WM_KEYDOWN:
        if (wp == VK_ESCAPE) { DestroyWindow(pin.window); return 0; }
        if (IsControlPressed()) {
            if (wp == 'C') { CopyToClipboard(pin.bitmap, pin.window); return 0; }
            if (wp == 'S') { SavePinnedAs(pin); return 0; }
        }
        break;
    case WM_RBUTTONUP: {
        HMENU menu = CreatePopupMenu();
        AppendMenuW(menu, MF_STRING, 1, L"另存为...");
        AppendMenuW(menu, MF_STRING, 2, L"复制到剪贴板");
        AppendMenuW(menu, MF_STRING, 4, L"恢复原始大小");
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, MF_STRING, 3, L"关闭贴图");
        POINT point{};
        GetPhysicalCursorPos(&point);
        const UINT command = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON,
                                             point.x, point.y, 0, pin.window, nullptr);
        DestroyMenu(menu);
        if (!pin.window) return 0;
        if (command == 4) ResizePin(pin, 1.0);
        else if (command == 1) SavePinnedAs(pin);
        else if (command == 2) CopyToClipboard(pin.bitmap, pin.window);
        else if (command == 3) DestroyWindow(pin.window);
        return 0;
    }
    case WM_MOUSEWHEEL:
        ResizePin(pin, pin.scale * (GET_WHEEL_DELTA_WPARAM(wp) > 0 ? 1.1 : 0.9));
        return 0;
    case WM_NCDESTROY: {
        HWND window = pin.window;
        SetWindowLongPtrW(window, GWLP_USERDATA, 0);
        pin.window = nullptr;
        if (pin.bitmap) { DeleteObject(pin.bitmap); pin.bitmap = nullptr; }
        return DefWindowProcW(window, message, wp, lp);
    }
    }
    return DefWindowProcW(pin.window, message, wp, lp);
}
