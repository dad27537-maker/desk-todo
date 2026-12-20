#include "ExplorerDesktopDrop.h"
#include "DesktopShellService.h"
#include "MonitorService.h"
#include "DesktopPathService.h"
#include <exdisp.h>
#include <ShlObj.h>
#include <oleacc.h>
#include <algorithm>
#pragma comment(lib, "oleacc.lib")
#include <shellapi.h>
#include <wrl/client.h>
#include <new>

namespace {
using Microsoft::WRL::ComPtr;

HWND ExplorerView(HWND child) {
    wchar_t name[64]{};
    const HWND root = GetAncestor(child, GA_ROOT);
    if (!GetClassNameW(root, name, 64) || (_wcsicmp(name, L"CabinetWClass") &&
        _wcsicmp(name, L"ExploreWClass"))) return nullptr;
    for (HWND w = child; w && w != root; w = GetParent(w)) {
        if (GetClassNameW(w, name, 64) && !_wcsicmp(name, L"SHELLDLL_DefView")) return w;
    }
    return nullptr;
}

// Match the active tab by view HWND. Window titles and file names are
// ambiguous, especially with two tabs pointing at equally named folders.
std::wstring FolderForView(HWND expected) {
    if (!expected || !IsWindowVisible(expected)) return {};
    ComPtr<IShellWindows> windows;
    long count = 0;
    if (FAILED(CoCreateInstance(CLSID_ShellWindows, nullptr, CLSCTX_ALL,
        IID_PPV_ARGS(&windows))) || FAILED(windows->get_Count(&count))) return {};
    for (long i = 0; i < count; ++i) {
        VARIANT index{};
        index.vt = VT_I4;
        index.lVal = i;
        ComPtr<IDispatch> dispatch;
        ComPtr<IServiceProvider> provider;
        ComPtr<IShellBrowser> browser;
        ComPtr<IShellView> view;
        ComPtr<IFolderView> folder;
        ComPtr<IPersistFolder2> persist;
        HWND hwnd{};
        PIDLIST_ABSOLUTE pidl{};
        if (FAILED(windows->Item(index, &dispatch)) || !dispatch ||
            FAILED(dispatch.As(&provider)) ||
            FAILED(provider->QueryService(SID_STopLevelBrowser, IID_PPV_ARGS(&browser))) ||
            FAILED(browser->QueryActiveShellView(&view)) || !view ||
            FAILED(view->GetWindow(&hwnd)) || hwnd != expected ||
            FAILED(view.As(&folder)) || FAILED(folder->GetFolder(IID_PPV_ARGS(&persist))) ||
            FAILED(persist->GetCurFolder(&pidl)) || !pidl) continue;
        PWSTR path{};
        SHGetNameFromIDList(pidl, SIGDN_FILESYSPATH, &path);
        CoTaskMemFree(pidl);
        std::wstring result = path ? path : L"";
        CoTaskMemFree(path);
        return result;
    }
    return {};
}

bool IsBackground(HWND view, POINT point) {
    if (!view || ExplorerView(WindowFromPoint(point)) != view) return false;
    ComPtr<IAccessible> hit;
    VARIANT child{}, role{};
    bool blank = SUCCEEDED(AccessibleObjectFromPoint(point, &hit, &child)) && hit &&
        SUCCEEDED(hit->get_accRole(child, &role)) && role.vt == VT_I4 &&
        (role.lVal == ROLE_SYSTEM_LIST || role.lVal == ROLE_SYSTEM_PANE ||
         role.lVal == ROLE_SYSTEM_TABLE || role.lVal == ROLE_SYSTEM_CLIENT);
    VariantClear(&role);
    VariantClear(&child);
    return blank;
}

class DesktopDelegate final : public IDropTarget {
    LONG references_ = 1;
    ComPtr<IDropTarget> shell_;
    std::vector<std::wstring> roots_;
    bool mapped_ = false;
    HWND targetView_ = nullptr;
    HWND surface_ = nullptr;
    std::wstring destination_;
    bool Matches(IDataObject* data) const {
        FORMATETC format{CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
        STGMEDIUM medium{};
        if (!data || FAILED(data->GetData(&format, &medium))) return false;
        HDROP files = reinterpret_cast<HDROP>(medium.hGlobal);
        const UINT count = DragQueryFileW(files, 0xffffffff, nullptr, 0);
        std::vector<std::wstring> sources;
        for (UINT i = 0; i < count; ++i) {
            const UINT length = DragQueryFileW(files, i, nullptr, 0);
            if (!length) break;
            std::wstring path(length + 1, L'\0');
            if (DragQueryFileW(files, i, path.data(), length + 1) != length) break;
            path.resize(length);
            sources.push_back(std::move(path));
        }
        ReleaseStgMedium(&medium);
        return sources.size() == count && DesktopTransfer::FromMappedFolder(roots_, sources);
    }
    DWORD Keys(DWORD keys, DWORD* effect) const {
        return DesktopTransfer::ResolveKeys(mapped_, keys, effect ? *effect : 0);
    }
public:
    DesktopDelegate(IDropTarget* shell, const std::vector<std::wstring>& roots)
        : shell_(shell), roots_(roots) {}
    DesktopDelegate(IDropTarget* shell, HWND view, HWND surface, std::wstring destination)
        : shell_(shell), roots_{GetUserDesktopPath()}, targetView_(view), surface_(surface),
          destination_(std::move(destination)) {}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** out) override {
        if (!out) return E_POINTER;
        *out = nullptr;
        if (iid != IID_IUnknown && iid != IID_IDropTarget) return E_NOINTERFACE;
        *out = static_cast<IDropTarget*>(this);
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return InterlockedIncrement(&references_); }
    ULONG STDMETHODCALLTYPE Release() override {
        const auto n = InterlockedDecrement(&references_);
        if (!n) delete this;
        return n;
    }
    HRESULT STDMETHODCALLTYPE DragEnter(IDataObject* data, DWORD keys, POINTL p, DWORD* effect) override {
        mapped_ = Matches(data);
        return shell_->DragEnter(data, Keys(keys, effect), p, effect);
    }
    HRESULT STDMETHODCALLTYPE DragOver(DWORD keys, POINTL p, DWORD* effect) override {
        return shell_->DragOver(Keys(keys, effect), p, effect);
    }
    HRESULT STDMETHODCALLTYPE DragLeave() override {
        mapped_ = false;
        return shell_->DragLeave();
    }
    HRESULT STDMETHODCALLTYPE Drop(IDataObject* data, DWORD keys, POINTL p, DWORD* effect) override {
        // Shell conflict dialogs may pump the overlay timer and revoke the
        // temporary window before this method returns.
        ComPtr<IDropTarget> keepAlive(this);
        if (targetView_) {
            // Navigation, scrolling and switching tabs during a drag must
            // never redirect files into a previously active directory.
            ShowWindow(surface_, SW_HIDE);
            if (!mapped_ || !Matches(data) || !IsBackground(targetView_, {p.x, p.y}) ||
                !DesktopTransfer::SameDirectory(destination_, FolderForView(targetView_))) {
                shell_->DragLeave();
                if (effect) *effect = DROPEFFECT_NONE;
                return S_FALSE;
            }
        }
        const DWORD resolved = Keys(keys, effect);
        mapped_ = false;
        return shell_->Drop(data, resolved, p, effect);
    }
};
}

HRESULT ExplorerDesktopDrop::CopyToFolder(const std::wstring& path, IDataObject* data,
                                         POINTL cursor, DWORD* effect) {
    if (!effect || !data) return E_INVALIDARG;
    *effect = DROPEFFECT_NONE;
    ComPtr<IShellItem> folder;
    ComPtr<IDropTarget> shell;
    if (FAILED(SHCreateItemFromParsingName(path.c_str(), nullptr, IID_PPV_ARGS(&folder))) ||
        FAILED(folder->BindToHandler(nullptr, BHID_SFUIObject, IID_PPV_ARGS(&shell))) || !shell)
        return S_FALSE;
    DWORD allowed = DROPEFFECT_COPY;
    HRESULT hr = shell->DragEnter(data, MK_CONTROL | MK_LBUTTON, cursor, &allowed);
    if (FAILED(hr)) return hr;
    if (!(allowed & DROPEFFECT_COPY)) {
        shell->DragLeave();
        return S_FALSE;
    }
    allowed = DROPEFFECT_COPY;
    hr = shell->Drop(data, MK_CONTROL, cursor, &allowed);
    if (SUCCEEDED(hr)) *effect = allowed & DROPEFFECT_COPY;
    return hr;
}

void ExplorerDesktopDrop::Reset() {
    candidate_ = false;
    roots_.clear();
    pendingView_ = sourceView_ = nullptr;
    resolvedView_ = nullptr;
    resolvedPath_.clear();
    releaseTime_ = nextLookup_ = nextHit_ = 0;
    Disarm();
}

void ExplorerDesktopDrop::Disarm() {
    const auto old = surface_;
    surface_ = nullptr;
    if (old) {
        RevokeDragDrop(old);
        DestroyWindow(old);
    }
}

void ExplorerDesktopDrop::Tick(HWND overlay, HWND desktop) {
    if (!Tracking() || registering_) return;
    if (GetAsyncKeyState(VK_LBUTTON) & 0x8000) {
        releaseTime_ = 0;
        POINT cursor{};
        if (candidate_ && !surface_ && GetPhysicalCursorPos(&cursor))
            Observe(overlay, desktop, RAWMOUSE{}, cursor, {});
        return;
    }
    if (!releaseTime_) releaseTime_ = GetTickCount64();
    if (GetTickCount64() - releaseTime_ >= 150) Reset();
}

void ExplorerDesktopDrop::Observe(HWND overlay, HWND desktop, const RAWMOUSE& mouse, POINT cursor,
                                  const std::vector<std::wstring>& roots) {
    if (registering_) return;
    if (mouse.usButtonFlags & RI_MOUSE_LEFT_BUTTON_DOWN) {
        Reset();
        if (roots.empty() || !desktop) return;
        const HWND source = WindowFromPoint(cursor);
        fromDesktop_ = source == desktop || IsChild(desktop, source);
        sourceView_ = fromDesktop_ ? desktop : ExplorerView(source);
        candidate_ = sourceView_ != nullptr;
        if (candidate_) roots_ = roots;
        start_ = cursor;
        return;
    }
    if (!candidate_ || (mouse.usButtonFlags & RI_MOUSE_LEFT_BUTTON_UP)) {
        candidate_ = false;
        return;
    }
    if (std::abs(cursor.x - start_.x) < GetSystemMetrics(SM_CXDRAG) &&
        std::abs(cursor.y - start_.y) < GetSystemMetrics(SM_CYDRAG)) return;
    if (!(GetAsyncKeyState(VK_LBUTTON) & 0x8000)) return;
    if (surface_ && !fromDesktop_) return;
    const auto tick = GetTickCount64();
    if (tick < nextHit_) return;
    nextHit_ = tick + 16;
    const HWND hit = WindowFromPoint(cursor);
    if (surface_ && hit == surface_) return;
    struct Guard { bool& value; ~Guard() { value = false; } } guard{registering_};
    registering_ = true;
    if (fromDesktop_) {
        if (surface_) Disarm();
        const HWND view = ExplorerView(hit);
        if (!view) return;
        const auto now = GetTickCount64();
        if (pendingView_ == view && now < nextLookup_) return;
        pendingView_ = view;
        nextLookup_ = now + 65;
        if (IsBackground(view, cursor)) ArmFolder(view, cursor);
    } else if (hit == desktop || IsChild(desktop, hit)) {
        candidate_ = false;
        const auto folder = FolderForView(sourceView_);
        if (std::any_of(roots_.begin(), roots_.end(), [&](const auto& root) {
                return DesktopTransfer::SameDirectory(folder, root);
            })) Arm(overlay, {folder});
    }
}

void ExplorerDesktopDrop::ArmFolder(HWND view, POINT cursor) {
    if (resolvedView_ != view || resolvedPath_.empty()) {
        resolvedPath_ = FolderForView(view);
        resolvedView_ = view;
    }
    const auto path = resolvedPath_;
    const auto roots = roots_;
    if (path.empty() || !std::any_of(roots.begin(), roots.end(), [&](const auto& root) {
            return DesktopTransfer::SameDirectory(path, root);
        })) {
        nextLookup_ = GetTickCount64() + 750;
        resolvedView_ = nullptr;
        return;
    }
    ComPtr<IShellItem> folder;
    ComPtr<IDropTarget> shell;
    if (FAILED(SHCreateItemFromParsingName(path.c_str(), nullptr, IID_PPV_ARGS(&folder))) ||
        FAILED(folder->BindToHandler(nullptr, BHID_SFUIObject, IID_PPV_ARGS(&shell))) ||
        !shell || !candidate_ || !(GetAsyncKeyState(VK_LBUTTON) & 0x8000) ||
        !GetPhysicalCursorPos(&cursor) || !IsBackground(view, cursor)) return;
    RECT bounds{}, area{cursor.x - 32, cursor.y - 16, cursor.x + 32, cursor.y + 16};
    if (!GetWindowRect(view, &bounds) || !IntersectRect(&area, &bounds, &area)) return;
    const auto surface = CreateWindowExW(WS_EX_LAYERED | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW,
        L"STATIC", L"", WS_POPUP, area.left, area.top, area.right - area.left,
        area.bottom - area.top, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!surface) return;
    ComPtr<IDropTarget> target;
    target.Attach(new (std::nothrow) DesktopDelegate(shell.Get(), view, surface, path));
    if (!target || !SetLayeredWindowAttributes(surface, 0, 1, LWA_ALPHA) ||
        FAILED(RegisterDragDrop(surface, target.Get()))) {
        DestroyWindow(surface);
        return;
    }
    surface_ = surface;
    ShowWindow(surface, SW_SHOWNOACTIVATE);
}

void ExplorerDesktopDrop::Arm(HWND overlay, const std::vector<std::wstring>& roots) {
    ComPtr<IDropTarget> shell;
    POINT step{};
    std::vector<POINT> icons;
    // The idle overlay only covers native widgets. Explorer still accepts
    // desktop drops on any monitor, including negative screen coordinates.
    const RECT bounds = MonitorService::GetVirtualScreen();
    if (roots.empty() || !IsWindow(overlay) || IsRectEmpty(&bounds) ||
        !DesktopShellService::GetDesktopDropTarget(&shell) ||
        !DesktopShellService::ReadDesktopGrid(step, icons, true) ||
        !(GetAsyncKeyState(VK_LBUTTON) & 0x8000)) return;
    const int width = bounds.right - bounds.left, height = bounds.bottom - bounds.top;
    const auto surface = CreateWindowExW(WS_EX_LAYERED | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW,
        L"STATIC", L"", WS_POPUP, bounds.left, bounds.top, width, height,
        nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!surface) return;
    HRGN blank = CreateRectRgn(0, 0, width, height);
    for (auto p : icons) {
        const LONG x = p.x - bounds.left - step.x / 4, y = p.y - bounds.top - 4;
        HRGN cell = CreateRectRgn(x, y, x + step.x, y + step.y);
        CombineRgn(blank, blank, cell, RGN_DIFF);
        DeleteObject(cell);
    }
    if (!SetWindowRgn(surface, blank, FALSE)) {
        DeleteObject(blank);
        DestroyWindow(surface);
        return;
    }
    ComPtr<IDropTarget> target;
    target.Attach(new (std::nothrow) DesktopDelegate(shell.Get(), roots));
    if (!target || !SetLayeredWindowAttributes(surface, 0, 1, LWA_ALPHA) ||
        FAILED(RegisterDragDrop(surface, target.Get()))) {
        DestroyWindow(surface);
        return;
    }
    surface_ = surface;
    if (!SetWindowPos(surface, overlay, 0, 0, 0, 0,
        SWP_NOSIZE | SWP_NOMOVE | SWP_NOACTIVATE | SWP_NOOWNERZORDER | SWP_SHOWWINDOW)) Reset();
}
