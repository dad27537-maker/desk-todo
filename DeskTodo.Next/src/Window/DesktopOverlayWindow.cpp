#include "DesktopOverlayWindow.h"
#include "Rendering/OverlayBounds.h"
#include <dwmapi.h>
#include "OrganizationDialog.h"
#include "App/AppCommand.h"
#include "Managers/FenceManager.h"
#include "Services/MonitorService.h"
#include "Services/TooltipService.h"
#include "Services/FileService.h"
#include "Services/FileMoveService.h"
#include "Services/GridLayoutService.h"
#include "Services/DesktopPathService.h"
#include "Services/DesktopShellService.h"
#include "Services/DesktopIconLayoutService.h"
#include "Services/IconCache.h"
#include "Services/OleFileMoveCompletion.h"
#include "Services/LayoutBackupDialog.h"
#include "Services/ShellIntegrationService.h"
#include "Window/SettingsWindow.h"
#include "Window/AppWindowMessages.h"
#include "Window/PomodoroWidgetWindow.h"
#include "Window/TodoWidgetWindow.h"
#include "Window/LanTransferWindow.h"
#include "Components/BlackHole/BlackHoleBackground.h"
#include "Window/BlackHoleSettingsWindow.h"
#include "Window/ScreenshotTool.h"
#include "Window/TranslationWindow.h"
#include <windowsx.h>
#include <dbt.h>
#include <filesystem>
#include <shobjidl.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shldisp.h>
#include <commctrl.h>
#include <algorithm>
#include <cstring>
#include <new>

static const wchar_t WINDOW_CLASS[] = L"DeskTodoNext_Overlay";
static constexpr int DRAG_START_THRESHOLD = 4;
static constexpr int ITEM_DRAG_START_THRESHOLD = 4;
static constexpr UINT_PTR LOGICAL_ICON_SYNC_TIMER_ID = 1006;
static constexpr UINT_PTR DESKTOP_LAYER_TIMER_ID = 1104;
static constexpr UINT_PTR CAPTURE_START_TIMER_ID = 1008;
static constexpr UINT_PTR DISPLAY_TOPOLOGY_TIMER_ID = 1009;
static constexpr UINT WM_DESKTODO_DESKTOP_VIEW_EVENT = WM_APP + 70;
static constexpr UINT WM_DESKTODO_ASYNC_SHOW = WM_APP + 71;
static constexpr UINT WM_DESKTODO_ASYNC_SETTINGS = WM_APP + 72;
static HWND desktopViewEventOverlay = nullptr;
static HWND desktopViewEventListView = nullptr;
static bool desktopEventQueued = false;

static void CALLBACK DesktopViewWinEventProc(
    HWINEVENTHOOK, DWORD event, HWND eventWindow,
    LONG objectId, LONG, DWORD, DWORD) {
    if ((event != EVENT_OBJECT_CREATE &&
         event != EVENT_OBJECT_SHOW &&
         event != EVENT_OBJECT_REORDER) ||
        !desktopViewEventOverlay ||
        !IsWindow(desktopViewEventOverlay) ||
        (objectId != OBJID_CLIENT && objectId != OBJID_WINDOW)) {
        return;
    }
    // Other ListViews (including Explorer windows) can share the shell
    // thread. Only a verified desktop view may request reconciliation.
    if (eventWindow != desktopViewEventListView || desktopEventQueued) return;
    desktopEventQueued = PostMessageW(desktopViewEventOverlay,
        WM_DESKTODO_DESKTOP_VIEW_EVENT, 0, 0) != FALSE;
}

class DesktopOverlayWindow::DropTarget final : public IDropTarget {
public:
    explicit DropTarget(DesktopOverlayWindow* owner) : owner_(owner) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(
        REFIID iid, void** object) override {
        if (!object) return E_POINTER;
        *object = nullptr;
        if (IsEqualIID(iid, IID_IUnknown) ||
            IsEqualIID(iid, IID_IDropTarget)) {
            *object = static_cast<IDropTarget*>(this);
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override {
        return static_cast<ULONG>(InterlockedIncrement(&references_));
    }

    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG remaining =
            static_cast<ULONG>(InterlockedDecrement(&references_));
        if (remaining == 0) delete this;
        return remaining;
    }

    HRESULT STDMETHODCALLTYPE DragEnter(
        IDataObject* dataObject, DWORD keys, POINTL point,
        DWORD* effect) override {
        acceptsFiles_ = HasFileDrop(dataObject);
        return DragOver(keys, point, effect);
    }

    HRESULT STDMETHODCALLTYPE DragOver(
        DWORD keys, POINTL point, DWORD* effect) override {
        if (effect) {
            *effect = acceptsFiles_
                ? ResolveEffect(*effect, ToPoint(point), keys)
                : DROPEFFECT_NONE;
            UpdateHint(*effect != DROPEFFECT_NONE, ToPoint(point));
        }
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE DragLeave() override {
        UpdateHint(false, {});
        acceptsFiles_ = false;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE Drop(
        IDataObject* dataObject, DWORD keys, POINTL point,
        DWORD* effect) override {
        if (inDrop_) {
            if (effect) *effect = DROPEFFECT_NONE;
            return S_FALSE;
        }
        struct DropGuard {
            bool& active;
            explicit DropGuard(bool& value) : active(value) { active = true; }
            ~DropGuard() { active = false; }
        } guard(inDrop_);
        UpdateHint(false, {});
        const POINT screenPoint = ToPoint(point);
        const DWORD requested = effect ? *effect : DROPEFFECT_COPY;
        const DWORD resolved = ResolveEffect(requested, screenPoint, keys);
        if (resolved == DROPEFFECT_NONE) {
            if (effect) *effect = DROPEFFECT_NONE;
            return S_FALSE;
        }
        std::vector<std::wstring> paths =
            ExtractDroppedPaths(dataObject);

        const bool mapped = [&] {
            const auto hit = owner_->fenceManager->HitTest(screenPoint);
            const Fence* target = owner_->fenceManager->GetFenceById(hit.fenceId);
            return target && target->UsesDirectory();
        }();
        if (mapped && resolved == DROPEFFECT_COPY) {
            acceptsFiles_ = false;
            const auto hit = owner_->fenceManager->HitTest(screenPoint);
            const auto folder = owner_->fenceManager->GetFenceById(hit.fenceId)->folderPath;
            return ExplorerDesktopDrop::CopyToFolder(folder, dataObject, point, effect);
        }
        auto completion = mapped
            ? OleFileMoveCompletion::Begin(dataObject, paths.size()) : nullptr;
        bool handled = owner_ && !paths.empty() &&
            owner_->HandleDroppedPaths(paths, screenPoint, completion);
        if (completion && !handled) completion->Finish(false);
        if (completion && !completion->async) {
            // Keep the source's synchronous Drop alive, but perform all file
            // I/O on the same worker queue and continue dispatching UI input.
            // No fence/item pointer crosses this reentrant message pump.
            handled = completion->WaitWithMessagePump() && handled;
        }
        if (effect) {
            // This target already moves filesystem objects itself. Returning
            // MOVE asks conventional sources to delete them a second time.
            *effect = handled && !mapped
                ? resolved
                : DROPEFFECT_NONE;
        }
        acceptsFiles_ = false;
        return handled ? S_OK : S_FALSE;
    }

private:
    static POINT ToPoint(POINTL point) {
        return {
            static_cast<LONG>(point.x),
            static_cast<LONG>(point.y)
        };
    }

    static bool HasFileDrop(IDataObject* dataObject) {
        if (!dataObject) return false;
        FORMATETC fileDrop{
            static_cast<CLIPFORMAT>(CF_HDROP), nullptr,
            DVASPECT_CONTENT, -1, TYMED_HGLOBAL
        };
        if (SUCCEEDED(dataObject->QueryGetData(&fileDrop))) {
            return true;
        }
        FORMATETC shellItems{
            static_cast<CLIPFORMAT>(
                RegisterClipboardFormatW(CFSTR_SHELLIDLIST)),
            nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL
        };
        return SUCCEEDED(
            dataObject->QueryGetData(&shellItems));
    }

    static std::vector<std::wstring> ExtractDroppedPaths(
        IDataObject* dataObject) {
        std::vector<std::wstring> paths;
        if (!dataObject) return paths;

        FORMATETC fileDrop{
            static_cast<CLIPFORMAT>(CF_HDROP), nullptr,
            DVASPECT_CONTENT, -1, TYMED_HGLOBAL
        };
        STGMEDIUM medium{};
        if (SUCCEEDED(
                dataObject->GetData(&fileDrop, &medium))) {
            HDROP drop =
                reinterpret_cast<HDROP>(medium.hGlobal);
            const UINT count =
                DragQueryFileW(
                    drop, 0xFFFFFFFF, nullptr, 0);
            paths.reserve(count);
            for (UINT index = 0; index < count; ++index) {
                const UINT length =
                    DragQueryFileW(
                        drop, index, nullptr, 0);
                if (!length) continue;
                std::vector<wchar_t> buffer(length + 1);
                if (DragQueryFileW(
                        drop, index, buffer.data(),
                        static_cast<UINT>(buffer.size()))) {
                    paths.emplace_back(buffer.data());
                }
            }
            ReleaseStgMedium(&medium);
            if (!paths.empty()) return paths;
        }

        FORMATETC shellItems{
            static_cast<CLIPFORMAT>(
                RegisterClipboardFormatW(CFSTR_SHELLIDLIST)),
            nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL
        };
        medium = {};
        if (FAILED(
                dataObject->GetData(&shellItems, &medium))) {
            return paths;
        }

        const SIZE_T byteCount =
            GlobalSize(medium.hGlobal);
        const auto* ida = static_cast<const CIDA*>(
            GlobalLock(medium.hGlobal));
        if (ida && byteCount >= sizeof(CIDA) &&
            ida->cidl <= 65535) {
            const SIZE_T offsetCount =
                static_cast<SIZE_T>(ida->cidl) + 1;
            const SIZE_T headerSize =
                sizeof(UINT) + offsetCount * sizeof(UINT);
            if (headerSize <= byteCount) {
                const auto* bytes =
                    reinterpret_cast<const BYTE*>(ida);
                const UINT parentOffset = ida->aoffset[0];
                if (parentOffset < byteCount) {
                    const auto* parent =
                        reinterpret_cast<PCIDLIST_ABSOLUTE>(
                            bytes + parentOffset);
                    paths.reserve(ida->cidl);
                    for (UINT index = 0;
                         index < ida->cidl; ++index) {
                        const UINT childOffset =
                            ida->aoffset[index + 1];
                        if (childOffset >= byteCount) continue;
                        const auto* child =
                            reinterpret_cast<PCUIDLIST_RELATIVE>(
                                bytes + childOffset);
                        PIDLIST_ABSOLUTE absolute =
                            ILCombine(parent, child);
                        if (!absolute) continue;
                        IShellItem* item = nullptr;
                        PWSTR filesystemPath = nullptr;
                        if (SUCCEEDED(
                                SHCreateItemFromIDList(
                                    absolute,
                                    IID_PPV_ARGS(&item))) &&
                            item &&
                            SUCCEEDED(item->GetDisplayName(
                                SIGDN_FILESYSPATH,
                                &filesystemPath)) &&
                            filesystemPath) {
                            paths.emplace_back(filesystemPath);
                        }
                        if (filesystemPath) {
                            CoTaskMemFree(filesystemPath);
                        }
                        if (item) item->Release();
                        CoTaskMemFree(absolute);
                    }
                }
            }
        }
        if (ida) GlobalUnlock(medium.hGlobal);
        ReleaseStgMedium(&medium);
        return paths;
    }

    void UpdateHint(bool accepted, POINT point) {
        if (!owner_) return;
        auto& id = owner_->externalDropFenceId;
        const auto next = accepted ? owner_->fenceManager->HitTest(point).fenceId : std::wstring{};
        if (next == id && (id.empty() ||
            (owner_->externalDropPoint.x == point.x && owner_->externalDropPoint.y == point.y))) return;
        id = next;
        owner_->externalDropPoint = point;
        owner_->RequestRedraw();
    }

    DWORD ResolveEffect(DWORD allowed, POINT screenPoint, DWORD keys) const {
        if (!owner_ || owner_->displayTopologyDirty) return DROPEFFECT_NONE;
        const auto hit = owner_->fenceManager->HitTest(screenPoint);
        if (!hit.hit || hit.area != FenceHitArea::Content) {
            return DROPEFFECT_NONE;
        }
        const Fence* fence =
            owner_->fenceManager->GetFenceById(hit.fenceId);
        if (!fence || fence->collapsed) return DROPEFFECT_NONE;
        if (fence->kind == FenceKind::Clock) return DROPEFFECT_NONE;

        if (fence->UsesDirectory()) {
            if (keys & MK_CONTROL) return allowed & DROPEFFECT_COPY;
            return allowed & DROPEFFECT_MOVE;
        }
        // Logical grouping preserves the source.
        if (allowed & DROPEFFECT_COPY) return DROPEFFECT_COPY;
        if (allowed & DROPEFFECT_LINK) return DROPEFFECT_LINK;
        return DROPEFFECT_NONE;
    }

    ~DropTarget() = default;
    LONG references_ = 1;
    DesktopOverlayWindow* owner_ = nullptr;
    bool acceptsFiles_ = false;
    bool inDrop_ = false;
};

static bool TryGetOverlayPointer(HWND, POINT& point) {
    return GetPhysicalCursorPos(&point) == TRUE;
}

static const wchar_t POPUP_MENU_HOST_CLASS[] =
    L"DeskTodoNext_PopupMenuHost";

static LRESULT CALLBACK PopupMenuHostWndProc(
    HWND window, UINT message, WPARAM wp, LPARAM lp) {
    return DefWindowProcW(window, message, wp, lp);
}

static HWND CreatePopupMenuHost(HWND owner) {
    static ATOM registered = 0;
    if (!registered) {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = PopupMenuHostWndProc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = POPUP_MENU_HOST_CLASS;
        registered = RegisterClassExW(&wc);
        if (!registered && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
            return nullptr;
        }
    }

    // This window is intentionally a 1x1 tool window outside the visible
    // desktop. It is used only as the foreground owner required by the
    // Win32 popup-menu loop; the full-screen desktop overlay never becomes
    // the active/foreground window.
    return CreateWindowExW(
        WS_EX_TOOLWINDOW,
        POPUP_MENU_HOST_CLASS, L"",
        WS_POPUP,
        -32000, -32000, 1, 1,
        nullptr, nullptr, GetModuleHandleW(nullptr), owner);
}

static UINT TrackForegroundPopupMenu(HWND owner, HMENU menu, UINT flags,
                                     POINT point) {
    if (!owner || !menu) return 0;
    const HWND previousForeground = GetForegroundWindow();
    HWND menuOwner = CreatePopupMenuHost(owner);
    const bool hasMenuHost = menuOwner && IsWindow(menuOwner);
    if (!hasMenuHost) menuOwner = owner;

    if (hasMenuHost) {
        SetWindowPos(
            menuOwner, HWND_TOP, -32000, -32000, 1, 1,
            SWP_SHOWWINDOW);
        SetForegroundWindow(menuOwner);
    } else {
        // Last-resort fallback for a failed host creation. This path is only
        // used during unusual shell/resource failures.
        const HWND foregroundRoot = previousForeground &&
            previousForeground != owner && IsWindow(previousForeground)
            ? GetAncestor(previousForeground, GA_ROOT)
            : owner;
        if (foregroundRoot && IsWindow(foregroundRoot)) {
            menuOwner = foregroundRoot;
            SetForegroundWindow(menuOwner);
        }
    }

    const UINT selected = TrackPopupMenuEx(
        menu, flags | TPM_RETURNCMD | TPM_NOANIMATION, point.x, point.y, menuOwner, nullptr);

    // Required for popup menus: without the benign message, Windows can keep
    // the menu loop attached to the temporary owner after the menu closes.
    PostMessageW(menuOwner, WM_NULL, 0, 0);

    if (hasMenuHost) {
        ShowWindow(menuOwner, SW_HIDE);
    }
    // Re-activating the notification overflow flyout can leave it in the
    // captured frame even after the highlighted menu row has faded away.
    const bool trayCapture = selected == 3010 && (flags & TPM_BOTTOMALIGN);
    if (!trayCapture && previousForeground && previousForeground != menuOwner &&
        IsWindow(previousForeground)) {
        const DWORD menuThread = GetWindowThreadProcessId(menuOwner, nullptr);
        const DWORD restoreThread = GetWindowThreadProcessId(previousForeground, nullptr);
        const bool restoreAttached = restoreThread && restoreThread != menuThread &&
            AttachThreadInput(menuThread, restoreThread, TRUE) == TRUE;
        SetForegroundWindow(previousForeground);
        if (restoreAttached) AttachThreadInput(menuThread, restoreThread, FALSE);
    }
    if (hasMenuHost) {
        DestroyWindow(menuOwner);
    }
    return selected;
}

DesktopOverlayWindow::DesktopOverlayWindow(FenceManager* mgr)
    : fenceManager(mgr) {}

DesktopOverlayWindow::~DesktopOverlayWindow() { Destroy(); }

bool DesktopOverlayWindow::Create(HINSTANCE hInst) {
    const auto initialTopology = MonitorService::CaptureTopology();
    // During a dock transition monitor enumeration can fail. A temporary
    // window size is safe; treating it as a real one-monitor layout is not.
    RECT virtualScreen = initialTopology.signature.empty()
        ? MonitorService::GetVirtualScreen() : initialTopology.virtualScreen;
    displayTopologySignature = initialTopology.signature;
    displayTopologySnapshot = initialTopology;
    topologyGeneration = 1;
    topologyReady = false;
    const RECT surface = OverlayBounds(virtualScreen, fenceManager->GetAllFencesRef(),
                                       fenceManager->IsAllVisible(), false);
    const int w = surface.right - surface.left;
    const int h = surface.bottom - surface.top;

    static bool classRegistered = false;
    if (!classRegistered) {
        WNDCLASSEXW wc = {};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = StaticWndProc;
        wc.hInstance = hInst;
        wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
        wc.hbrBackground = nullptr;
        wc.lpszClassName = WINDOW_CLASS;
        wc.style = CS_DBLCLKS;
        if (!RegisterClassExW(&wc)) return false;
        classRegistered = true;
    }

    if (!FenceRenderer::EnsureFactories()) return false;

    hwnd = CreateWindowExW(
        WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
        WINDOW_CLASS, L"DeskTodo.Next", WS_POPUP,
        surface.left, surface.top, w, h,
        nullptr, nullptr, hInst, this);
    if (!hwnd) { FenceRenderer::ReleaseFactories(); return false; }

    desktopLayer.Bind(hwnd, DesktopShellService::GetNativeDesktopIconWindow());
    if (!EnsureBackbuffer(w, h)) { Destroy(); return false; }

    tooltipService = std::make_unique<TooltipService>();
    tooltipService->Create(hwnd);

    fileMoveService = std::make_unique<FileMoveService>();
    desktopIconLayoutService =
        std::make_unique<DesktopIconLayoutService>();
    desktopIconLayoutService->Load();
    pomodoroWidget = std::make_unique<PomodoroWidgetWindow>(hInst);
    todoWidget = std::make_unique<TodoWidgetWindow>(hInst);
    lanTransferWidget = std::make_unique<LanTransferWindow>(hInst);
    blackHoleBackground = std::make_unique<BlackHoleBackground>();
    screenshotTool = std::make_unique<ScreenshotTool>(hInst);

    renderer.SetIconCache(fenceManager->GetIconCache());

    // Passive raw mouse input observes native Explorer drags even while our
    // transparent overlay is not the input target. Never consume legacy input.
    RAWINPUTDEVICE nativeMouse{ 0x01, 0x02, RIDEV_INPUTSINK, hwnd };
    nativeDesktopInputRegistered = RegisterRawInputDevices(
        &nativeMouse, 1, sizeof(nativeMouse)) != FALSE;
    DragAcceptFiles(hwnd, TRUE);
    dropTarget = new (std::nothrow) DropTarget(this);
    if (dropTarget) {
        dropTargetRegistered =
            SUCCEEDED(RegisterDragDrop(hwnd, dropTarget));
        if (!dropTargetRegistered) {
            dropTarget->Release();
            dropTarget = nullptr;
        }
    }

    Render();
    topologyReady = !initialTopology.signature.empty() &&
        backbufferHasCompleteFrame &&
        !forceFullRedraw &&
        completeFrameGeneration == backbufferGeneration;
    ShowWindow(hwnd, SW_SHOWNOACTIVATE);
    PlaceInDesktopLayer();
    SetTimer(hwnd, DESKTOP_LAYER_TIMER_ID, 150, nullptr);
    DesktopShellService::ReconcileSuppressedDesktopPaths();
    EnsureDesktopViewEventHook();

    RegisterHotKey(hwnd, 1001, MOD_CONTROL | MOD_SHIFT, 'Q');
    RegisterHotKey(hwnd, 1002, MOD_CONTROL | MOD_SHIFT, VK_F5);
    RegisterHotKey(hwnd, 1003, MOD_CONTROL | MOD_SHIFT, 'N');
    RegisterHotKey(hwnd, 1004, MOD_CONTROL | MOD_SHIFT, 'L');
    RegisterScreenshotHotkey();
    const bool directKey=RegisterHotKey(hwnd,1006,MOD_CONTROL|MOD_ALT|MOD_NOREPEAT,'T')==TRUE;
    SetPropW(hwnd,L"DeskTodoQuickTranslateKey",reinterpret_cast<HANDLE>(static_cast<INT_PTR>(directKey)));
    CreateTrayIcon(hInst);
    if (!widgetHost.Restore(hwnd)) return false;
    pomodoroWidget->RestoreIfVisible();
    todoWidget->RestoreIfVisible();
    if (!initialTopology.signature.empty()) {
        const auto grouped = CollectLogicalMemberPaths();
        if (desktopIconLayoutService->Anchors().empty())
            desktopIconLayoutService->CaptureStable(initialTopology, grouped);
        // Only screens that actually lost desktop members need hole filling.
        // Mapped folders, external files and disconnected origins do not count.
        std::vector<std::wstring> affected;
        for (const auto& fence : fenceManager->GetAllFencesRef()) {
            if (fence.isMappedFolder) continue;
            for (const auto& item : fence.items) {
                const auto& path = item.fullPath;
                const bool stored = fence.IsManaged() && !fenceManager->IsLogicalItem(fence.id, path);
                if (!stored && !IsDesktopFilesystemPath(path)) continue;
                POINT point{};
                const auto origin = fenceManager->ResolveItemDesktopOrigin(
                    fence.id, path, initialTopology, point);
                if (stored && origin == DesktopOriginResolution::Missing) continue;
                if (origin == DesktopOriginResolution::Offline) continue;
                const auto* owner = origin == DesktopOriginResolution::Online
                    ? MonitorService::FindMonitorForPoint(initialTopology, point) : nullptr;
                for (const auto& monitor : initialTopology.monitors) {
                    if ((owner ? &monitor == owner : monitor.primary) &&
                        std::find(affected.begin(), affected.end(), monitor.stableId) == affected.end())
                        affected.push_back(monitor.stableId);
                }
            }
        }
        desktopIconLayoutService->BeginTopologyRecovery(initialTopology, grouped, affected);
    }
    if (initialTopology.signature.empty()) ScheduleDisplayTopologyRefresh();
    // Explorer can rebuild its desktop view after F5 or option changes. Batch
    // reconciliation is cheap enough to run promptly, but is suspended during
    // direct manipulation so Shell COM never stalls a fence drag.
    SetTimer(hwnd, LOGICAL_ICON_SYNC_TIMER_ID, 750, nullptr);
    const std::wstring showEventName = AppCommand::ShowEventName();
    showRunningInstanceEvent = OpenEventW(
        SYNCHRONIZE, FALSE, showEventName.c_str());
    if (showRunningInstanceEvent) {
        // The event is auto-reset. Marshal back to the overlay thread and
        // fall back to polling only if the thread-pool wait is unavailable.
        HANDLE registration = nullptr;
        if (RegisterWaitForSingleObject(&registration, showRunningInstanceEvent,
                [](PVOID context, BOOLEAN) {
                    PostMessageW(static_cast<HWND>(context), WM_DESKTODO_ASYNC_SHOW, 0, 0);
                }, hwnd, INFINITE, WT_EXECUTEDEFAULT)) {
            showInstanceWait = registration;
        } else {
            SetTimer(hwnd, SHOW_INSTANCE_TIMER_ID, 350, nullptr);
        }
    }

    return true;
}

bool DesktopOverlayWindow::PlaceInDesktopLayer() {
    if (!hwnd || !IsWindow(hwnd) || exitInProgress) return false;
    if (explorerDrop.Active()) return true;
    if (!desktopLayer.Bound())
        desktopLayer.Bind(hwnd, DesktopShellService::GetNativeDesktopIconWindow());
    return desktopLayer.Observe(hwnd, topologyReady && !displayTopologyDirty);
}

void DesktopOverlayWindow::Destroy() {
    explorerDrop.Reset();
    KillTimer(hwnd, NATIVE_DESKTOP_CAPTURE_TIMER_ID);
    if (nativeDesktopInputRegistered) {
        RAWINPUTDEVICE nativeMouse{ 0x01, 0x02, RIDEV_REMOVE, nullptr };
        RegisterRawInputDevices(&nativeMouse, 1, sizeof(nativeMouse));
        nativeDesktopInputRegistered = false;
    }
    KillTimer(hwnd, FILE_MOVE_TIMER_ID);
    // Do not let a filesystem operation outlive the application. Normal close
    // defers to ProcessFileMoves and keeps pumping messages until it finishes.
    asyncFileMoves.Wait();
    for (auto& move : pendingFileMoves) {
        if (move.oleCompletion) move.oleCompletion->CompleteOne(false);
    }
    pendingFileMoves.clear();
    CancelTooltipTimer();
    KillTimer(hwnd, TOOLTIP_GUARD_TIMER_ID);
    CancelItemDrag();
    KillTimer(hwnd, CARET_TIMER_ID);
    KillTimer(hwnd, ANIM_TIMER_ID);
    KillTimer(hwnd, LOGICAL_ICON_SYNC_TIMER_ID);
    KillTimer(hwnd, DESKTOP_LAYER_TIMER_ID);
    KillTimer(hwnd, CLOCK_TIMER_ID);
    clockTimerActive = false;
    KillTimer(hwnd, SURFACE_RETRY_TIMER_ID);
    KillTimer(hwnd, CAPTURE_START_TIMER_ID);
    KillTimer(hwnd, DISPLAY_TOPOLOGY_TIMER_ID);
    KillTimer(hwnd, INTERACTIVE_REDRAW_TIMER_ID);
    KillTimer(hwnd, DESKTOP_RECONCILE_TIMER_ID);
    KillTimer(hwnd, SHOW_INSTANCE_TIMER_ID);
    if (showInstanceWait) {
        UnregisterWaitEx(showInstanceWait, INVALID_HANDLE_VALUE);
        showInstanceWait = nullptr;
    }
    if (showRunningInstanceEvent) {
        CloseHandle(showRunningInstanceEvent);
        showRunningInstanceEvent = nullptr;
    }
    RemoveDesktopViewEventHook();
    interactiveRedrawTimerArmed = false;
    interactiveRedrawPending = false;
    if (dropTargetRegistered && hwnd) {
        RevokeDragDrop(hwnd);
        dropTargetRegistered = false;
    }
    if (dropTarget) {
        dropTarget->Release();
        dropTarget = nullptr;
    }
    DragAcceptFiles(hwnd, FALSE);
    DestroyTrayIcon();
    if (hwnd) {
        UnregisterHotKey(hwnd, 1001);
        UnregisterHotKey(hwnd, 1002);
        UnregisterHotKey(hwnd, 1003);
        UnregisterHotKey(hwnd, 1004);
        UnregisterScreenshotHotkey();
        UnregisterHotKey(hwnd,1006);
        RemovePropW(hwnd,L"DeskTodoQuickTranslateKey");
    }
    if (tooltipService) tooltipService->Destroy();
    if (pomodoroWidget) {
        pomodoroWidget->Destroy();
        pomodoroWidget.reset();
    }
    if (todoWidget) {
        todoWidget->Destroy();
        todoWidget.reset();
    }
    if (lanTransferWidget) {
        lanTransferWidget->Destroy();
        lanTransferWidget.reset();
    }
    if (blackHoleBackground) {
        blackHoleBackground->Stop();
        blackHoleBackground.reset();
    }
    if (screenshotTool) {
        screenshotTool->Destroy();
        screenshotTool.reset();
    }
    desktopIconLayoutService.reset();
    ResetRenderResources();
    ReleaseOverlayBuffer();
    if (hwnd) { DestroyWindow(hwnd); hwnd = nullptr; }
    FenceRenderer::ReleaseFactories();
}

void DesktopOverlayWindow::EnsureDesktopViewEventHook() {
    const HWND listView =
        DesktopShellService::GetNativeDesktopIconWindow();
    if (desktopViewEventHook &&
        listView == watchedDesktopIconWindow &&
        listView && IsWindow(listView)) {
        return;
    }

    if (watchedDesktopIconWindow && watchedDesktopIconWindow != listView)
        desktopViewReplaced = true;
    RemoveDesktopViewEventHook();
    if (!listView || !IsWindow(listView) || !hwnd) return;

    DWORD processId = 0;
    const DWORD threadId =
        GetWindowThreadProcessId(listView, &processId);
    if (!threadId || !processId) return;

    desktopViewEventOverlay = hwnd;
    desktopViewEventListView = listView;
    desktopViewEventHook = SetWinEventHook(
        EVENT_OBJECT_CREATE, EVENT_OBJECT_REORDER,
        nullptr, DesktopViewWinEventProc,
        processId, threadId,
        WINEVENT_OUTOFCONTEXT);
    if (desktopViewEventHook) {
        watchedDesktopIconWindow = listView;
        desktopLayer.Bind(hwnd, listView);
    } else {
        desktopViewEventOverlay = nullptr;
        desktopViewEventListView = nullptr;
    }
}

void DesktopOverlayWindow::RemoveDesktopViewEventHook() {
    if (desktopViewEventOverlay == hwnd) {
        desktopEventQueued = false;
        desktopViewEventOverlay = nullptr;
        desktopViewEventListView = nullptr;
    }
    if (desktopViewEventHook) {
        UnhookWinEvent(desktopViewEventHook);
        desktopViewEventHook = nullptr;
    }
    watchedDesktopIconWindow = nullptr;
}

void DesktopOverlayWindow::ScheduleDesktopReconcile() {
    if (!hwnd || desktopReconcileScheduled) return;
    // Coalesce a burst from the first event, without postponing the deadline
    // for every additional item that Explorer exposes.
    desktopReconcileScheduled = SetTimer(hwnd, DESKTOP_RECONCILE_TIMER_ID, 15, nullptr) != 0;
}

void DesktopOverlayWindow::RequestRedraw() {
    clockOnlyFrame = false;
    if (!hwnd) return;
    const bool directManipulation =
        interactionState == FenceInteractionState::MovingFence ||
        interactionState == FenceInteractionState::ResizingFence ||
        interactionState == FenceInteractionState::DraggingItem;
    if (directManipulation && lastRenderTick != 0) {
        const ULONGLONG elapsed = GetTickCount64() - lastRenderTick;
        if (elapsed < INTERACTIVE_FRAME_MS) {
            interactiveRedrawPending = true;
            if (!interactiveRedrawTimerArmed) {
                const UINT wait = static_cast<UINT>(
                    (std::max)(
                        1ULL,
                        static_cast<ULONGLONG>(
                            INTERACTIVE_FRAME_MS) - elapsed));
                SetTimer(
                    hwnd, INTERACTIVE_REDRAW_TIMER_ID, wait, nullptr);
                interactiveRedrawTimerArmed = true;
            }
            return;
        }
    }
    InvalidateRect(hwnd, nullptr, FALSE);
}

void DesktopOverlayWindow::ExecuteCommand(const std::wstring& command) {
    if (command == AppCommand::Refresh) {
        widgetHost.Send(hwnd, 17);
        fenceManager->RefreshAllFenceItems();
        RequestRedraw();
        return;
    }
    if (command == AppCommand::Show) {
        // Keep the desktop interactive after launch. A modal Settings window
        // disables the overlay and makes Explorer-to-fence drag/drop appear
        // broken until that dialog is closed.
        fenceManager->SetAllVisible(true);
        widgetHost.Send(hwnd, 18);
        DesktopShellService::ReconcileSuppressedDesktopPaths();
        ShowWindow(hwnd, SW_SHOWNOACTIVATE);
        PlaceInDesktopLayer();
        RequestRedraw();
        nid.uFlags = NIF_INFO;
        wcscpy_s(
            nid.szInfoTitle,
            L"DeskTodo");
        wcscpy_s(
            nid.szInfo,
            L"DeskTodo \u5df2\u8fd0\u884c\uff0c"
            L"\u683c\u5b50\u5df2\u6062\u590d\u3002");
        nid.dwInfoFlags = NIIF_INFO;
        Shell_NotifyIconW(NIM_MODIFY, &nid);
        return;
    }
    POINT pt{};
    GetPhysicalCursorPos(&pt);
    if (command == AppCommand::NewFence) {
        widgetHost.Send(hwnd, 10);
        return;
    }
    if (command == AppCommand::NewGameFence) {
        Fence* fence = fenceManager->CreateGameFenceAt(pt);
        if (fence) activeFenceId = fence->id;
        RequestRedraw();
        return;
    }
    if (command == AppCommand::NewClockFence) {
        Fence* fence = fenceManager->CreateClockFenceAt(pt);
        if (fence) activeFenceId = fence->id;
        RequestRedraw();
        return;
    }
    if (command == AppCommand::MapFolder) {
        widgetHost.Send(hwnd, 16);
        return;
    }
    if (command.rfind(L"map-folder=", 0) == 0) {
        widgetHost.Map(hwnd, command.substr(11));
        return;
    }
    if (command == AppCommand::Arrange) {
        widgetHost.Send(hwnd, 25);
        fenceManager->ArrangeAllItems();
        RequestRedraw();
        return;
    }
    if (command == AppCommand::AutoOrganize) {
        OrganizeDesktop(false);
        return;
    }
    if (command == AppCommand::ToggleVisibility) {
        fenceManager->ToggleAllVisibility();
        widgetHost.Send(hwnd, fenceManager->IsAllVisible() ? 18 : 19);
        RequestRedraw();
        return;
    }
    if (command == AppCommand::ToggleLock) {
        const auto& tools = fenceManager->GetAllFencesRef();
        const bool unlocked = std::any_of(tools.begin(), tools.end(),
            [](const Fence& f) { return !f.locked; });
        widgetHost.Send(hwnd, unlocked ? 21 : 20);
        return;
    }
    if (command == AppCommand::Settings) {
        widgetHost.Send(hwnd, 12);
        return;
    }
    if (command == AppCommand::Screenshot) {
        StartScreenshotCaptureSoon();
        return;
    }
    if (command == AppCommand::LanTransfer) {
        if (lanTransferWidget) lanTransferWidget->ShowOrCreate();
        return;
    }
    if (command == AppCommand::ToggleBlackHoleBg) {
        ToggleBlackHoleBackground();
        return;
    }
    if (command == AppCommand::BackupLayout) {
        BackupLayout();
        return;
    }
    if (command.rfind(L"backup-layout=", 0) == 0) {
        const std::wstring path = command.substr(std::wstring(L"backup-layout=").size());
        widgetHost.Layout(hwnd, path, false, *fenceManager);
        return;
    }
    if (command == AppCommand::RestoreLayout) {
        RestoreLayout();
        return;
    }
    if (command.rfind(L"restore-layout=", 0) == 0) {
        const std::wstring path = command.substr(std::wstring(L"restore-layout=").size());
        widgetHost.Layout(hwnd, path, true, *fenceManager);
        RequestRedraw();
        return;
    }
    if (command == AppCommand::OpenStorage) {
        widgetHost.Send(hwnd, 23);
        return;
    }
    if (command == AppCommand::Version) {
        MessageBoxW(nullptr, L"DeskTodo.Next 1.7\n\n桌面刷新持久化、多屏稳定布局、游戏容器与增强 Todo 已启用。",
                    L"DeskTodo 版本信息",
                    MB_OK | MB_ICONINFORMATION | MB_SETFOREGROUND | MB_TOPMOST);
        return;
    }
    if (command == AppCommand::Exit) {
        RequestExit();
    }
}


// Title-bar button hit test.
FenceTitleControl DesktopOverlayWindow::HitTestTitleControl(const Fence& fence, POINT pt) const {
    if (pt.y < fence.rect.top || pt.y >= fence.rect.top + FENCE_TITLE_BAR_HEIGHT) return FenceTitleControl::None;
    const int x = pt.x - fence.rect.left;
    const int width = fence.rect.right - fence.rect.left;
    if (x >= 4 && x < 30) return FenceTitleControl::Collapse;
    if (fence.kind == FenceKind::Game || fence.kind == FenceKind::Clock) {
        if (x >= 32 && x < 64) return FenceTitleControl::Lock;
        if (x >= width - 36 && x < width) return FenceTitleControl::Menu;
        return FenceTitleControl::None;
    }
    if (width < 240) {
        if (x >= width - 70 && x < width - 36) return FenceTitleControl::Search;
        if (x >= width - 36 && x < width) return FenceTitleControl::Menu;
        return FenceTitleControl::None;
    }
    if (x >= 32 && x < 64) return FenceTitleControl::Lock;
    if (x >= width - 104 && x < width - 70) return FenceTitleControl::View;
    if (x >= width - 70 && x < width - 36) return FenceTitleControl::Search;
    if (x >= width - 36 && x < width) return FenceTitleControl::Menu;
    return FenceTitleControl::None;
}

// 拉伸边缘命中测试
ResizeEdge DesktopOverlayWindow::HitTestResizeEdge(const Fence& fence, POINT pt) const {
    // Game containers are fixed-size launch cards. They keep the normal
    // title-bar movement path, but never expose resize handles.
    if (fence.locked || fence.kind == FenceKind::Game) return ResizeEdge::None;
    if (!PtInRect(&fence.rect, pt)) return ResizeEdge::None;
    const RECT handle = FenceDragHandleBounds(fence);
    if (PtInRect(&handle, pt)) return ResizeEdge::None;

    const RECT& r = fence.rect;
    const int edgeHot = GridLayoutService::RESIZE_EDGE_HOT;
    const int cornerHot = GridLayoutService::RESIZE_CORNER_HOT;

    ResizeEdge edge = ResizeEdge::None;

    // Prefer larger corner hit zones.
    bool nearLeft = (pt.x >= r.left && pt.x < r.left + cornerHot);
    bool nearRight = (pt.x < r.right && pt.x >= r.right - cornerHot);
    bool nearTop = (pt.y >= r.top && pt.y < r.top + cornerHot);
    bool nearBottom = (pt.y < r.bottom && pt.y >= r.bottom - cornerHot);

    if (nearLeft && nearTop) return ResizeEdge::Left | ResizeEdge::Top;
    if (nearRight && nearTop) return ResizeEdge::Right | ResizeEdge::Top;
    if (nearLeft && nearBottom) return ResizeEdge::Left | ResizeEdge::Bottom;
    if (nearRight && nearBottom) return ResizeEdge::Right | ResizeEdge::Bottom;

    // Edge hit test.
    if (pt.x >= r.left && pt.x < r.left + edgeHot) edge = edge | ResizeEdge::Left;
    if (pt.x < r.right && pt.x >= r.right - edgeHot) edge = edge | ResizeEdge::Right;
    if (pt.y >= r.top && pt.y < r.top + edgeHot) edge = edge | ResizeEdge::Top;
    if (pt.y < r.bottom && pt.y >= r.bottom - edgeHot) edge = edge | ResizeEdge::Bottom;

    return edge;
}

void DesktopOverlayWindow::OrganizeDesktop(bool preview) {
    widgetHost.Send(hwnd, preview ? 11 : 29);
}

bool DesktopOverlayWindow::CanOrganize() const {
    return pendingFileMoves.empty() && !displayTopologyDirty && !displayTopologyRefreshPending &&
        interactionState == FenceInteractionState::None && IsWindowEnabled(hwnd);
}

void DesktopOverlayWindow::UndoOrganization() {
    widgetHost.Send(hwnd, 22);
}

void DesktopOverlayWindow::ShowFenceMenu(std::wstring fenceId, POINT pt) {
    Fence* fence = fenceManager->GetFenceById(fenceId);
    if (!fence) return;
    const bool mappedFolder = fence->isMappedFolder;
    const bool gameFence = fence->kind == FenceKind::Game;
    const std::wstring folderPath = fence->folderPath;
    const std::vector<std::wstring> logicalMembers = fence->memberPaths;
    const bool hasLogicalMembers = !fence->UsesDirectory() && !logicalMembers.empty();
    HMENU menu = CreatePopupMenu();
    AppendMenuW(menu, MF_STRING | (mappedFolder ? MF_GRAYED : 0), 2101, L"\u91cd\u547d\u540d\u683c\u5b50");
    AppendMenuW(menu, MF_STRING, 2102, fence->collapsed ? L"展开格子" : L"折叠格子");
    AppendMenuW(menu, MF_STRING, 2103, fence->locked ? L"解锁格子" : L"锁定格子");
    HMENU snapMenu = CreatePopupMenu();
    const wchar_t* modes[] = { L"留白吸附（5 个逻辑像素）", L"紧贴吸附", L"经典吸附（含中心线）", L"自由拖动" };
    for (int i = 0; i < static_cast<int>(std::size(modes)); ++i)
        AppendMenuW(snapMenu, MF_STRING, 2120 + i, modes[i]);
    CheckMenuRadioItem(snapMenu, 2120, 2123, 2120 + static_cast<int>(fence->snapMode), MF_BYCOMMAND);
    AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(snapMenu), L"拖动与吸附");
    constexpr float opacities[] = {0.35f, 0.56f, 0.75f};
    if (fence->kind == FenceKind::Standard) {
        HMENU appearance = CreatePopupMenu();
        const wchar_t* labels[] = {L"轻透 · 35%", L"标准 · 56%", L"浓郁 · 75%"};
        for (int i = 0; i < static_cast<int>(std::size(labels)); ++i) {
            AppendMenuW(appearance, MF_STRING, 2130 + i, labels[i]);
            if (fence->opacity == opacities[i])
                CheckMenuRadioItem(appearance, 2130, 2132, 2130 + i, MF_BYCOMMAND);
        }
        AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(appearance), L"背景不透明度");
        if (!mappedFolder) {
            HMENU routing = CreatePopupMenu();
            AppendMenuW(routing, MF_STRING, 2140, L"不按类型收纳");
            UINT checked = 2140;
            for (UINT i = 0; i < std::size(DesktopOrganizeCategories); ++i) {
                AppendMenuW(routing, MF_STRING, 2141 + i, DesktopOrganizeCategories[i]);
                if (fence->organizeCategory == DesktopOrganizeCategories[i]) checked = 2141 + i;
            }
            AppendMenuW(routing, MF_SEPARATOR, 0, nullptr);
            for (UINT i = 0; i < std::size(DesktopOrganization::Subtypes); ++i) {
                AppendMenuW(routing, MF_STRING, 2150 + i, DesktopOrganization::Subtypes[i]);
                if (fence->organizeCategory == DesktopOrganization::Subtypes[i]) checked = 2150 + i;
            }
            CheckMenuRadioItem(routing, 2140, 2156, checked, MF_BYCOMMAND);
            AppendMenuW(routing, MF_SEPARATOR, 0, nullptr);
            AppendMenuW(routing, MF_STRING | (fence->organizeExtensions.empty() ? 0 : MF_CHECKED),
                2160, L"按扩展名收纳…");
            AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(routing), L"一键整理时接收");
        }
    }
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    if (!gameFence) {
        AppendMenuW(menu, MF_STRING, 2104, fence->viewMode == FenceViewMode::List ? L"\u5207\u6362\u4e3a\u56fe\u6807\u663e\u793a" : L"\u5207\u6362\u4e3a\u5217\u8868\u663e\u793a");
        AppendMenuW(menu, MF_STRING, 2105, L"自动排列（整齐网格）");
        AppendMenuW(menu, MF_STRING, 2106, fence->sortByExtension ? L"\u6309\u540d\u79f0\u6392\u5e8f" : L"\u6309\u7c7b\u578b\u6392\u5e8f");
    }
    AppendMenuW(menu, MF_STRING, 2107, L"刷新格子");
    AppendMenuW(menu, MF_STRING, 2108, gameFence
        ? L"\u542f\u52a8\u6e38\u620f"
        : (hasLogicalMembers
            ? L"\u6253\u5f00\u6210\u5458\u539f\u8def\u5f84"
            : L"\u6253\u5f00\u683c\u5b50\u6587\u4ef6\u5939"));
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, 2109, L"新建格子");
    AppendMenuW(menu, MF_STRING, 2115, L"新建独立目录映射…");
    if (hasLogicalMembers && !fence->IsManaged() && fence->kind == FenceKind::Standard && !fence->locked)
        AppendMenuW(menu, MF_STRING, 2116, L"将桌面成员移入新实体格子…");
    AppendMenuW(menu, MF_STRING, 2110, L"\u65b0\u5efa\u6587\u4ef6\u5939\u6620\u5c04");
    AppendMenuW(menu, MF_STRING, 2114, L"\u65b0\u5efa\u6e38\u620f\u5bb9\u5668");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, 2112, L"备份桌面布局");
    AppendMenuW(menu, MF_STRING, 2113, L"还原桌面布局");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, 2111, mappedFolder ? L"\u89e3\u9664\u6587\u4ef6\u5939\u6620\u5c04" : L"\u89e3\u6563\u683c\u5b50");
    const UINT selected = TrackForegroundPopupMenu(
        hwnd, menu, TPM_RIGHTBUTTON, pt);
    DestroyMenu(menu);
    PlaceInDesktopLayer();
    // A display event can arrive while TrackPopupMenu runs its nested message
    // loop. Do not execute a stale placement-changing command after that event.
    if (displayTopologyDirty) return;
    if (selected == 2160) {
        OrganizationDialog::EditExtensions(hwnd, *fenceManager, fenceId);
        return;
    }
    if ((selected >= 2140 && selected <= 2140 + std::size(DesktopOrganizeCategories)) ||
        (selected >= 2150 && selected < 2150 + std::size(DesktopOrganization::Subtypes))) {
        const auto* category = selected >= 2150 ? DesktopOrganization::Subtypes[selected - 2150] :
            selected == 2140 ? L"" : DesktopOrganizeCategories[selected - 2141];
        if (!fenceManager->SetOrganizeCategory(fenceId, category))
            MessageBoxW(hwnd, L"无法保存收纳规则。", L"桌面整理", MB_ICONERROR);
        return;
    }
    switch (selected) {
    case 2120: case 2121: case 2122: case 2123:
        if (auto* current = fenceManager->GetFenceById(fenceId)) {
            current->snapMode = static_cast<FenceSnapMode>(selected - 2120);
            fenceManager->SaveConfig();
        }
        break;
    case 2130: case 2131: case 2132:
        if (auto* current = fenceManager->GetFenceById(fenceId)) {
            current->opacity = opacities[selected - 2130];
            fenceManager->SaveConfig();
        }
        break;
    case 2101: if (!mappedFolder) EnterTextInputMode(TextInputMode::Rename, fenceId); break;
    case 2102: fenceManager->ToggleFenceCollapsed(fenceId); break;
    case 2103:
        fenceManager->ToggleFenceLocked(fenceId);
        fenceManager->TriggerLockAnimation(fenceId);
        break;
    case 2104:
        fenceManager->ToggleViewMode(fenceId);
        fenceManager->SyncLogicalDesktopPositions(fenceId);
        break;
    case 2105:
        fenceManager->ArrangeFenceItems(fenceId);
        fenceManager->SaveConfig();
        fenceManager->SyncLogicalDesktopPositions(fenceId);
        break;
    case 2106:
        fenceManager->SortFenceItems(fenceId);
        fenceManager->SyncLogicalDesktopPositions(fenceId);
        break;
    case 2107:
        fenceManager->RefreshFenceItems(fenceId);
        fenceManager->SaveConfig();
        fenceManager->SyncLogicalDesktopPositions(fenceId);
        break;
    case 2108:
        if (gameFence && !logicalMembers.empty()) {
            FileService::ShellOpenFile(logicalMembers.front());
        } else if (hasLogicalMembers) {
            const std::wstring parent =
                std::filesystem::path(logicalMembers.front()).parent_path().wstring();
            FileService::ShellOpenFile(parent.empty() ? logicalMembers.front() : parent);
        } else {
            FileService::ShellOpenFile(folderPath);
        }
        break;
    case 2109: ExecuteCommand(AppCommand::NewFence); break;
    case 2110: ExecuteCommand(AppCommand::MapFolder); break;
    case 2111: DissolveFence(fenceId); break;
    case 2112: BackupLayout(); break;
    case 2113: RestoreLayout(); break;
    case 2114: ExecuteCommand(AppCommand::NewGameFence); break;
    case 2115:
    case 2116: ExecuteCommand(AppCommand::MapFolder); break;
    default: break;
    }
    RequestRedraw();
}

void DesktopOverlayWindow::BackupLayout() {
    const std::wstring path = LayoutBackupDialog::SelectSavePath(hwnd);
    if (path.empty()) return;
    widgetHost.Layout(hwnd, path, false, *fenceManager);
}

void DesktopOverlayWindow::RestoreLayout() {
    if (!pendingFileMoves.empty()) {
        MessageBoxW(hwnd, L"文件移动完成后即可还原布局。", L"DeskTodo", MB_OK);
        return;
    }
    const std::wstring path = LayoutBackupDialog::SelectOpenPath(hwnd);
    if (path.empty()) return;
    const int answer = MessageBoxW(hwnd, L"还原所选备份中的桌面图标、时钟、游戏和格子位置？文件格子界面会重新加载，文件不会移动。",
        L"还原桌面布局", MB_YESNO | MB_ICONQUESTION | MB_TOPMOST);
    if (answer != IDYES) return;
    widgetHost.Layout(hwnd, path, true, *fenceManager);
}

bool DesktopOverlayWindow::RequestExit() {
    if (exitInProgress) return true;
    if (!pendingFileMoves.empty() || fileMoveCompletionActive) {
        exitAfterFileMoves = true;
        return false;
    }
    exitInProgress = true;
    if (!ReleaseAllManagedFilesToDesktop()) {
        exitInProgress = false;
        MessageBoxW(hwnd,
                    L"\u9000\u51fa\u5df2\u53d6\u6d88\uff1a\u6709\u683c\u5b50\u6587\u4ef6\u672a\u80fd\u79fb\u56de\u684c\u9762\u3002",
                    L"DeskTodo",
                    MB_OK | MB_ICONWARNING | MB_TOPMOST);
        RequestRedraw();
        return false;
    }
    desktopItemsReleased = true;
    DestroyWindow(hwnd);
    hwnd = nullptr;
    return true;
}

void DesktopOverlayWindow::StartScreenshotCaptureSoon(bool directTranslation, bool fromTray) {
    if (!hwnd || !screenshotTool) return;
    directTranslationCapture=directTranslation;
    // Starting on the next composition frame prevents the destroyed settings
    // button from being copied into the screen bitmap. An arrow is forced now
    // so the user never sees the previous button's busy cursor while waiting.
    SetCursor(LoadCursorW(nullptr, IDC_ARROW));
    KillTimer(hwnd, CAPTURE_START_TIMER_ID);
    // The selected menu row has its own fade, independent of menu opening.
    // Allow the notification overflow flyout to dismiss before sampling DWM.
    SetTimer(hwnd, CAPTURE_START_TIMER_ID, fromTray ? 480 : 80, nullptr);
}

bool DesktopOverlayWindow::RegisterScreenshotHotkey() {
    if (!hwnd) return false;
    const ScreenshotHotkeyConfig config = LoadScreenshotHotkeyConfig();
    screenshotHotkeyModifiers = ScreenshotHotkeyModifiers(config);
    screenshotHotkeyVirtualKey = config.virtualKey;
    screenshotHotkeyRegistered = screenshotHotkeyVirtualKey != 0 &&
        RegisterHotKey(hwnd, 1005, screenshotHotkeyModifiers, screenshotHotkeyVirtualKey) == TRUE;
    return screenshotHotkeyRegistered;
}

void DesktopOverlayWindow::UnregisterScreenshotHotkey() {
    if (hwnd && screenshotHotkeyRegistered) UnregisterHotKey(hwnd, 1005);
    screenshotHotkeyRegistered = false;
}

bool DesktopOverlayWindow::ReloadScreenshotHotkey() {
    UnregisterScreenshotHotkey();
    return RegisterScreenshotHotkey();
}

bool DesktopOverlayWindow::ReleaseAllManagedFilesToDesktop() {
    // Only remaining references (games, protected or unavailable entries)
    // participate in Explorer suppression. Never unpack real folders on exit.
    return !fenceManager || fenceManager->ReleaseFenceItemsToDesktop();
}

void DesktopOverlayWindow::DissolveFence(const std::wstring& fenceId) {
    for (const auto& move : pendingFileMoves) {
        if (move.sourceFenceId == fenceId || move.targetFenceId == fenceId) {
            MessageBoxW(hwnd, L"文件移动完成后即可解除此格子。", L"DeskTodo", MB_OK);
            return;
        }
    }
    Fence* source = fenceManager ? fenceManager->GetFenceById(fenceId) : nullptr;
    if (!source) return;
    Fence snapshot = *source;
    const wchar_t* question = snapshot.isMappedFolder
        ? L"\u786e\u5b9a\u89e3\u9664\u8fd9\u4e2a\u6587\u4ef6\u5939\u6620\u5c04\u5417\uff1f\u539f\u6587\u4ef6\u5939\u53ca\u5185\u5bb9\u4e0d\u4f1a\u88ab\u79fb\u52a8\u3002"
        : L"\u786e\u5b9a\u89e3\u6563\u8fd9\u4e2a\u683c\u5b50\u5417\uff1f\u684c\u9762\u6765\u6e90\u9879\u76ee\u5c06\u6062\u590d\u663e\u793a\uff0c\u5176\u4ed6\u8def\u5f84\u6587\u4ef6\u4fdd\u6301\u539f\u4f4d\u3002";
    if (snapshot.IsManaged())
        question = L"将实体格子内的文件移回桌面并解散格子？外部引用保持原位。";
    if (MessageBoxW(hwnd, question, L"解散格子",
                    MB_YESNO | MB_ICONQUESTION | MB_TOPMOST) != IDYES) return;

    if (!snapshot.isMappedFolder) {
        if (displayTopologyDirty) {
            MessageBoxW(hwnd,
                        L"显示器配置正在更新，暂时无法安全解散格子。请稍后再试。",
                        L"DeskTodo",
                        MB_OK | MB_ICONWARNING | MB_TOPMOST);
            return;
        }
        const std::wstring desktop = GetUserDesktopPath();
        if (desktop.empty()) return;

        fenceManager->RefreshFenceItems(fenceId);
        source = fenceManager->GetFenceById(fenceId);
        if (!source) return;
        snapshot = *source;

        // Resolve every member against the same topology up front. In
        // particular, Offline is not Missing: the saved target belongs to a
        // monitor that must return before this fence can be dissolved.
        const auto topology = MonitorService::CaptureTopology();
        const bool snapshotMonitorOnline =
            snapshot.monitorPlacement.valid
            ? MonitorService::FindMonitorById(
                  topology,
                  snapshot.monitorPlacement.monitorId) != nullptr
            : snapshot.monitorOnline;
        for (const auto& item : snapshot.items) {
            std::error_code existsError;
            if (item.fullPath.empty() ||
                !std::filesystem::exists(item.fullPath, existsError) ||
                existsError) {
                continue;
            }
            POINT targetPoint{};
            const auto originResolution =
                fenceManager->ResolveItemDesktopOrigin(
                    fenceId, item.fullPath, topology, targetPoint);
            const bool logicalItem =
                fenceManager->IsLogicalItem(fenceId, item.fullPath);
            if (originResolution == DesktopOriginResolution::Offline ||
                (!logicalItem &&
                 originResolution == DesktopOriginResolution::Missing &&
                 !snapshotMonitorOnline)) {
                MessageBoxW(
                    hwnd,
                    L"该格子中有文件的目标显示器当前离线。为避免桌面图标错位，"
                    L"已保留格子；请重新连接显示器后再试。",
                    L"DeskTodo",
                    MB_OK | MB_ICONWARNING | MB_TOPMOST);
                return;
            }
        }

        struct MovedItemRollback {
            std::wstring movedPath;
            std::wstring originalDirectory;
        };
        std::vector<MovedItemRollback> rollbackItems;
        auto preserveFence = [&]() -> bool {
            bool rollbackSucceeded = true;
            for (auto item = rollbackItems.rbegin();
                 item != rollbackItems.rend(); ++item) {
                if (item->movedPath.empty() ||
                    item->originalDirectory.empty()) {
                    continue;
                }
                std::error_code existsError;
                if (!std::filesystem::exists(item->movedPath, existsError) ||
                    existsError) {
                    const std::wstring originalPath =
                        (std::filesystem::path(item->originalDirectory) /
                         std::filesystem::path(item->movedPath).filename()).wstring();
                    std::error_code originalExistsError;
                    if (!std::filesystem::exists(
                            originalPath, originalExistsError) ||
                        originalExistsError) {
                        rollbackSucceeded = false;
                    }
                    continue;
                }
                std::wstring rolledBackPath;
                if (!MovePathWithConflictPrompt(
                        item->movedPath, item->originalDirectory,
                        &rolledBackPath, false)) {
                    rollbackSucceeded = false;
                }
            }
            fenceManager->RefreshFenceItems(fenceId);
            fenceManager->SyncLogicalDesktopPositions(fenceId);
            DesktopShellService::RefreshDesktop();
            RequestRedraw();
            return rollbackSucceeded;
        };
        auto warnRollbackFailure = [&]() {
            MessageBoxW(
                hwnd,
                L"格子配置已保留，但部分文件未能退回格子存储目录。"
                L"请检查桌面与格子中的文件后重试。",
                L"DeskTodo",
                MB_OK | MB_ICONWARNING | MB_TOPMOST);
        };

        for (const auto& item : snapshot.items) {
            if (fenceManager->IsLogicalItem(fenceId, item.fullPath)) continue;
            std::error_code existsError;
            if (item.fullPath.empty() ||
                !std::filesystem::exists(item.fullPath, existsError) ||
                existsError) {
                continue;
            }
            POINT targetPoint{};
            const auto originResolution = fenceManager->ResolveItemDesktopOrigin(
                fenceId, item.fullPath, topology, targetPoint);
            if (originResolution == DesktopOriginResolution::Offline ||
                (originResolution == DesktopOriginResolution::Missing &&
                 !snapshotMonitorOnline)) {
                if (!preserveFence()) warnRollbackFailure();
                return;
            }
            if (originResolution == DesktopOriginResolution::Missing) {
                targetPoint = DesktopShellService::SnapPointToDesktopGrid(
                    { item.iconRect.left, item.iconRect.top });
            }

            std::wstring movedPath;
            if (displayTopologyDirty) {
                if (!preserveFence()) warnRollbackFailure();
                return;
            }
            if (!MovePathWithConflictPrompt(item.fullPath, desktop, &movedPath)) {
                if (!preserveFence()) warnRollbackFailure();
                return;
            }
            if (movedPath.empty()) {
                if (!preserveFence()) warnRollbackFailure();
                return;
            }

            rollbackItems.push_back({
                movedPath,
                std::filesystem::path(item.fullPath).parent_path().wstring()
            });
            if (displayTopologyDirty) {
                const bool rolledBack = preserveFence();
                MessageBoxW(
                    hwnd,
                    rolledBack
                        ? L"显示器配置已变化，解散已取消，文件已退回格子。"
                        : L"显示器配置已变化，解散已取消；部分文件未能退回"
                          L"格子存储目录，请检查桌面与格子中的文件。",
                    L"DeskTodo",
                    MB_OK | MB_ICONWARNING | MB_TOPMOST);
                return;
            }
            const bool positioned =
                originResolution == DesktopOriginResolution::Online
                ? DesktopShellService::RestorePathToDesktopPosition(
                    movedPath, targetPoint)
                : DesktopShellService::PositionPathOnDesktop(
                    movedPath, targetPoint);
            if (!positioned) {
                const bool rolledBack = preserveFence();
                MessageBoxW(
                    hwnd,
                    rolledBack
                        ? L"无法将格子文件安全恢复到桌面位置，"
                          L"文件已退回格子，格子已保留。请稍后重试。"
                        : L"无法安全恢复桌面位置，且部分文件未能退回"
                          L"格子存储目录。格子配置已保留，请检查文件。",
                    L"DeskTodo",
                    MB_OK | MB_ICONWARNING | MB_TOPMOST);
                return;
            }
            if (displayTopologyDirty) {
                const bool rolledBack = preserveFence();
                MessageBoxW(
                    hwnd,
                    rolledBack
                        ? L"显示器配置已变化，解散已取消，文件已退回格子。"
                        : L"显示器配置已变化，解散已取消；部分文件未能退回"
                          L"格子存储目录，请检查桌面与格子中的文件。",
                    L"DeskTodo",
                    MB_OK | MB_ICONWARNING | MB_TOPMOST);
                return;
            }
        }

        if (displayTopologyDirty) {
            const bool rolledBack = preserveFence();
            MessageBoxW(
                hwnd,
                rolledBack
                    ? L"显示器配置已变化，解散已取消，文件已退回格子。"
                    : L"显示器配置已变化，解散已取消；部分文件未能退回"
                      L"格子存储目录，请检查桌面与格子中的文件。",
                L"DeskTodo",
                MB_OK | MB_ICONWARNING | MB_TOPMOST);
            return;
        }
        if (!fenceManager->RemoveFence(fenceId)) {
            const bool rolledBack = preserveFence();
            MessageBoxW(
                hwnd,
                rolledBack
                    ? L"无法将格子内容安全恢复到桌面，"
                      L"文件已退回格子，格子已保留。请稍后重试。"
                    : L"无法安全恢复格子内容，且部分文件未能退回"
                      L"格子存储目录。格子配置已保留，请检查文件。",
                L"DeskTodo",
                MB_OK | MB_ICONWARNING | MB_TOPMOST);
            return;
        }
        DesktopShellService::RefreshDesktop();
    } else if (!fenceManager->RemoveFence(fenceId)) {
        return;
    }
    activeFenceId.clear();
    hoverFenceId.clear();
    RequestRedraw();
}

bool DesktopOverlayWindow::EnsureBackbuffer(int w, int h) {
    if (memBitmap && width == w && height == h)
        return true;

    // The D2D DC target is bound to the old DIB/DC. Release all D2D
    // resources before replacing either GDI object.
    ResetRenderResources();
    ReleaseOverlayBuffer();

    // The old DIB and its Direct2D target no longer describe the same
    // virtual desktop after a resize/reconnect. Any previous dirty rectangle
    // is invalid until a complete frame has been uploaded.
    forceFullRedraw = true;
    backbufferHasCompleteFrame = false;
    completeFrameGeneration = 0;
    previousInteractiveDirtyValid = false;

    if (w <= 0 || h <= 0) return false;
    HDC screenDC = GetDC(nullptr);
    if (!screenDC) return false;
    memDC = CreateCompatibleDC(screenDC);
    if (!memDC) {
        ReleaseDC(nullptr, screenDC);
        return false;
    }

    BITMAPV5HEADER bi = {};
    bi.bV5Size = sizeof(BITMAPV5HEADER);
    bi.bV5Width = w;
    bi.bV5Height = -h;
    bi.bV5Planes = 1;
    bi.bV5BitCount = 32;
    bi.bV5Compression = BI_BITFIELDS;
    bi.bV5RedMask = 0x00FF0000;
    bi.bV5GreenMask = 0x0000FF00;
    bi.bV5BlueMask = 0x000000FF;
    bi.bV5AlphaMask = 0xFF000000;

    memBitmap = CreateDIBSection(screenDC, (BITMAPINFO*)&bi, DIB_RGB_COLORS,
                                 &bitmapBits, nullptr, 0);
    ReleaseDC(nullptr, screenDC);
    if (!memBitmap || !bitmapBits || !SelectObject(memDC, memBitmap)) {
        ReleaseOverlayBuffer();
        return false;
    }

    width = w;
    height = h;
    ++backbufferGeneration;
    return true;
}

void DesktopOverlayWindow::ReleaseOverlayBuffer() {
    // A bitmap selected into a live DC cannot be reliably deleted.
    if (memDC) { DeleteDC(memDC); memDC = nullptr; }
    if (memBitmap) { DeleteObject(memBitmap); memBitmap = nullptr; }
    bitmapBits = nullptr;
}

void DesktopOverlayWindow::ResetRenderResources() {
    // Snap brushes are created from FenceRenderer's target and must be
    // released first. Otherwise a reconnect can leave a brush from the old
    // target cached and make EndDraw fail on every frame with snap lines.
    snapRenderer.DestroyResources();
    renderer.DestroyRenderTarget();
}

void DesktopOverlayWindow::ClearBackbufferRect(
    const RECT& requestedRect) {
    if (!bitmapBits || width <= 0 || height <= 0) return;
    RECT rect{
        (std::clamp)(requestedRect.left, 0L,
                     static_cast<LONG>(width)),
        (std::clamp)(requestedRect.top, 0L,
                     static_cast<LONG>(height)),
        (std::clamp)(requestedRect.right, 0L,
                     static_cast<LONG>(width)),
        (std::clamp)(requestedRect.bottom, 0L,
                     static_cast<LONG>(height))
    };
    if (rect.right <= rect.left ||
        rect.bottom <= rect.top) {
        return;
    }
    auto* pixels = static_cast<BYTE*>(bitmapBits);
    const size_t rowBytes =
        static_cast<size_t>(rect.right - rect.left) * 4;
    for (LONG y = rect.top; y < rect.bottom; ++y) {
        memset(
            pixels +
                (static_cast<size_t>(y) *
                 static_cast<size_t>(width) +
                 static_cast<size_t>(rect.left)) * 4,
            0, rowBytes);
    }
}

void DesktopOverlayWindow::Render() {
    if (!hwnd) return;
    // DWM retains our transparent upload. With only WinUI widgets there is
    // no reason to keep a virtual-desktop-sized CPU and D2D surface resident.
    const auto& fences = fenceManager->GetAllFencesRef();
    // Creation, visibility changes and topology recovery all request a frame.
    // No clock wakeups are needed with only WinUI widgets or offline clocks.
    if (!clockOnlyFrame && interactionState == FenceInteractionState::None) {
        const bool needClock = fenceManager->IsAllVisible() &&
            std::any_of(fences.begin(), fences.end(), [](const Fence& fence) {
                return fence.kind == FenceKind::Clock && fence.monitorOnline;
            });
        if (needClock && !clockTimerActive)
            clockTimerActive = SetTimer(hwnd, CLOCK_TIMER_ID, 1000, nullptr) != 0;
        else if (!needClock && clockTimerActive) {
            KillTimer(hwnd, CLOCK_TIMER_ID);
            clockTimerActive = false;
        }
    }
    const bool empty = fences.empty() &&
        interactionState == FenceInteractionState::None && !dragContext.active;
    if (!memBitmap && empty && backbufferHasCompleteFrame && !forceFullRedraw &&
        !topologyFramePending && !displayTopologyDirty) return;
    const bool manipulating = interactionState == FenceInteractionState::MovingFence ||
        interactionState == FenceInteractionState::ResizingFence ||
        interactionState == FenceInteractionState::DraggingItem;
    const RECT desktop = displayTopologySnapshot.signature.empty()
        ? MonitorService::GetVirtualScreen() : displayTopologySnapshot.virtualScreen;
    const RECT wr = OverlayBounds(desktop, fences, fenceManager->IsAllVisible(), manipulating);
    RECT current{};
    const bool reposition = !GetWindowRect(hwnd, &current) || !EqualRect(&current, &wr);
    if (reposition) {
        // Even an origin-only move invalidates every local dirty rectangle.
        forceFullRedraw = true;
        backbufferHasCompleteFrame = false;
        completeFrameGeneration = 0;
        previousInteractiveDirtyValid = false;
    }
    if (!EnsureBackbuffer(wr.right - wr.left, wr.bottom - wr.top)) {
        SetTimer(hwnd, SURFACE_RETRY_TIMER_ID, 500, nullptr);
        return;
    }
    const bool clockTick = clockOnlyFrame;
    clockOnlyFrame = false;

    if (!renderer.CreateRenderTarget(memDC, width, height)) {
        ResetRenderResources();
        forceFullRedraw = true;
        backbufferHasCompleteFrame = false;
        previousInteractiveDirtyValid = false;
        SetTimer(hwnd, SURFACE_RETRY_TIMER_ID, 500, nullptr);
        return;
    }

    POINT windowOrigin = { wr.left, wr.top };

    bool isMoving = (interactionState == FenceInteractionState::MovingFence);
    bool isDragging = (interactionState == FenceInteractionState::DraggingItem);
    // A press is still a selection until it crosses the drag threshold.
    // Keep the source visible until the ghost is actually being drawn.
    bool hasLiftedItem = isDragging;

    const auto unionRect = [](RECT first, const RECT& second) {
        if (first.right <= first.left ||
            first.bottom <= first.top) {
            return second;
        }
        RECT result{};
        UnionRect(&result, &first, &second);
        return result;
    };
    RECT currentInteractiveRect{};
    bool interactiveFrame = false;
    if (isMoving) {
        if (const Fence* movingFence =
                fenceManager->GetFenceById(
                    moveContext.fenceId)) {
            currentInteractiveRect = movingFence->rect;
            interactiveFrame = true;
        }
        for (const auto& line : currentSnapLines) {
            if (!line.visible) continue;
            RECT lineRect{
                (std::min)(line.start.x, line.end.x),
                (std::min)(line.start.y, line.end.y),
                (std::max)(line.start.x, line.end.x) + 1,
                (std::max)(line.start.y, line.end.y) + 1
            };
            currentInteractiveRect =
                unionRect(currentInteractiveRect, lineRect);
        }
    } else if (isDragging) {
        interactiveFrame = true;
        RECT ghostRect{
            ghostIcon.position.x - 12,
            ghostIcon.position.y - 12,
            ghostIcon.position.x +
                (std::max)(ghostIcon.iconSize, 100) + 12,
            ghostIcon.position.y +
                ghostIcon.iconSize + 72
        };
        currentInteractiveRect = ghostRect;
        if (const Fence* source =
                fenceManager->GetFenceById(
                    dragContext.sourceFenceId)) {
            currentInteractiveRect =
                unionRect(
                    currentInteractiveRect, source->rect);
        }
        if (dragContext.currentTarget.type ==
            DropTargetType::Fence) {
            if (const Fence* target =
                    fenceManager->GetFenceById(
                        dragContext.currentTarget.fenceId)) {
                currentInteractiveRect =
                    unionRect(
                        currentInteractiveRect,
                        target->rect);
            }
        }
    }

    RECT dirtyScreenRect = currentInteractiveRect;
    bool clockFrame = false;
    if (clockTick && !interactiveFrame && !previousInteractiveDirtyValid &&
        interactionState == FenceInteractionState::None && fenceManager->IsAllVisible()) {
        for (const auto& fence : fences) {
            if (fence.kind != FenceKind::Clock || !fence.monitorOnline) continue;
            dirtyScreenRect = unionRect(dirtyScreenRect, fence.rect);
            clockFrame = true;
        }
    }
    const bool completeFrameReady =
        backbufferHasCompleteFrame &&
        !forceFullRedraw &&
        completeFrameGeneration == backbufferGeneration &&
        !displayTopologyDirty;
    bool useDirtyRender = completeFrameReady &&
        (interactiveFrame || previousInteractiveDirtyValid || clockFrame);
    if (previousInteractiveDirtyValid) {
        dirtyScreenRect = unionRect(
            dirtyScreenRect,
            previousInteractiveDirtyRect);
    } else if (isMoving) {
        dirtyScreenRect = unionRect(
            dirtyScreenRect, moveContext.startRect);
    }
    RECT dirtyLocalRect{};
    if (useDirtyRender) {
        InflateRect(&dirtyScreenRect, 16, 16);
        dirtyLocalRect = dirtyScreenRect;
        OffsetRect(
            &dirtyLocalRect,
            -windowOrigin.x, -windowOrigin.y);
        RECT backbufferBounds{
            0, 0,
            static_cast<LONG>(width),
            static_cast<LONG>(height)
        };
        RECT clipped{};
        if (!IntersectRect(
                &clipped, &dirtyLocalRect,
                &backbufferBounds)) {
            useDirtyRender = false;
        } else {
            dirtyLocalRect = clipped;
            ClearBackbufferRect(dirtyLocalRect);
        }
    }

    renderer.BeginFrame(
        useDirtyRender ? &dirtyLocalRect : nullptr);

    if (fenceManager->IsAllVisible()) {
        for (size_t i = 0; i < fences.size(); ++i) {
            if (!fences[i].monitorOnline) continue;
            if (clockFrame && useDirtyRender) {
                RECT overlap{};
                if (!IntersectRect(&overlap, &dirtyScreenRect, &fences[i].rect)) continue;
            }
            bool isHovered = (fences[i].id == hoverFenceId);
            bool isActive = (fences[i].id == activeFenceId);
            bool thisMoving = (isMoving && fences[i].id == moveContext.fenceId);
            bool thisDragSource = (hasLiftedItem && dragContext.sourceType == DragSourceType::FenceItem
                                   && fences[i].id == dragContext.sourceFenceId);
            renderer.DrawFence(fences[i], isActive, isHovered || thisMoving, thisMoving,
                               thisDragSource, dragContext.sourceItemIndex, windowOrigin);
            if (isDragging && dragContext.currentTarget.type == DropTargetType::Fence &&
                fences[i].id == dragContext.currentTarget.fenceId)
                renderer.DrawInsertionMarker(fences[i], dragContext.currentMouse, windowOrigin);
            if (!externalDropFenceId.empty() && fences[i].id == externalDropFenceId) {
                renderer.DrawDropTargetHighlight(fences[i], windowOrigin);
                renderer.DrawInsertionMarker(fences[i], externalDropPoint, windowOrigin);
            }
        }
    }

    if (isDragging && dragContext.sourceType == DragSourceType::FenceItem) {
        DesktopItem* item = fenceManager->GetItem(dragContext.sourceFenceId, dragContext.sourceItemIndex);
        if (item) {
            ID2D1Bitmap* iconBmp = fenceManager->GetIconCache()
                ? fenceManager->GetIconCache()->GetOrCreateBitmap(*item, renderer.GetRenderTarget())
                : nullptr;
            renderer.DrawGhostIcon(ghostIcon, iconBmp, windowOrigin);
        }
    }

    if ((isMoving || interactionState == FenceInteractionState::ResizingFence) && !currentSnapLines.empty()) {
        snapRenderer.DrawSnapLines(renderer.GetRenderTarget(), currentSnapLines, windowOrigin);
    }

    // 绘制重命名输入框
    if (textInputMode == TextInputMode::Rename && !textInputFenceId.empty()) {
        Fence* fence = fenceManager->GetFenceById(textInputFenceId);
        if (fence) {
            TextInputState state;
            state.active = true;
            state.text = textInputText;
            state.caretPos = textInputCaret;
            state.caretBlinkOn = caretBlinkOn;
            state.rect = GetRenameInputRect(*fence);
            renderer.DrawRenameInput(state, windowOrigin);
        }
    }

    // Draw search input.
    if (textInputMode == TextInputMode::Search && !textInputFenceId.empty()) {
        Fence* fence = fenceManager->GetFenceById(textInputFenceId);
        if (fence) {
            TextInputState state;
            state.active = true;
            state.text = textInputText;
            state.caretPos = textInputCaret;
            state.caretBlinkOn = caretBlinkOn;
            state.rect = GetSearchInputRect(*fence);
            renderer.DrawSearchInput(*fence, state, windowOrigin);
        }
    }

    const auto invalidateIncompleteFrame = [&]() {
        forceFullRedraw = true;
        backbufferHasCompleteFrame = false;
        completeFrameGeneration = 0;
        previousInteractiveDirtyValid = false;
    };
    if (!renderer.EndFrame()) {
        // Direct2D can lose a DC target during a display mode switch. The
        // dirty region has already been cleared, so publishing this bitmap
        // would make unrelated fences disappear. Keep the old compositor
        // frame and retry with a complete redraw instead.
        ResetRenderResources();
        invalidateIncompleteFrame();
        SetTimer(hwnd, SURFACE_RETRY_TIMER_ID, 100, nullptr);
        return;
    }

    HDC screenDC = GetDC(nullptr);
    if (!screenDC) {
        invalidateIncompleteFrame();
        SetTimer(hwnd, SURFACE_RETRY_TIMER_ID, 100, nullptr);
        return;
    }

    BLENDFUNCTION blend = {};
    blend.BlendOp = AC_SRC_OVER;
    blend.SourceConstantAlpha = 255;
    blend.AlphaFormat = AC_SRC_ALPHA;
    POINT ptSrc = { 0, 0 };
    POINT winPos = { wr.left, wr.top };
    SIZE winSize = { width, height };
    bool uploaded = false;
    if (useDirtyRender) {
        UPDATELAYEREDWINDOWINFO update{
            sizeof(UPDATELAYEREDWINDOWINFO)
        };
        update.hdcDst = screenDC;
        update.pptDst = &winPos;
        update.psize = &winSize;
        update.hdcSrc = memDC;
        update.pptSrc = &ptSrc;
        update.pblend = &blend;
        update.dwFlags = ULW_ALPHA;
        update.prcDirty = &dirtyLocalRect;
        uploaded = UpdateLayeredWindowIndirect(hwnd, &update) != FALSE;
    } else {
        // A full frame is the only safe fallback after a buffer/target
        // invalidation. Never upload a partially rendered bitmap as a full
        // layered-window update.
        // Publish position, size and pixels atomically. Moving this popup
        // between monitors can synchronously send WM_DPICHANGED.
        changingSurfaceBounds = reposition;
        uploaded = UpdateLayeredWindow(
            hwnd, screenDC, &winPos, &winSize,
            memDC, &ptSrc, 0, &blend, ULW_ALPHA) != FALSE;
        changingSurfaceBounds = false;
    }
    ReleaseDC(nullptr, screenDC);
    if (!uploaded) {
        invalidateIncompleteFrame();
        SetTimer(hwnd, SURFACE_RETRY_TIMER_ID, 100, nullptr);
        return;
    }

    if (!useDirtyRender) {
        forceFullRedraw = false;
        backbufferHasCompleteFrame = true;
        completeFrameGeneration = backbufferGeneration;
        // A topology transaction is not interactive until its replacement
        // backbuffer has actually made it through the layered-window upload.
        // This prevents a user drag from starting in the small gap where the
        // fences are already repositioned but the compositor still contains
        // the old/incomplete frame.
        if (topologyFramePending) {
            topologyFramePending = false;
            topologyReady = true;
            if (topologyRefreshSerial == topologyFrameSerial) {
                displayTopologyRefreshPending = false;
            }
        } else if (!displayTopologyRefreshPending && !displayTopologyDirty) {
            topologyReady = true;
        }
    }
    if (interactiveFrame) {
        previousInteractiveDirtyRect =
            currentInteractiveRect;
        previousInteractiveDirtyValid = true;
    } else {
        previousInteractiveDirtyRect = {};
        previousInteractiveDirtyValid = false;
    }
    lastRenderTick = GetTickCount64();
    if (empty && !interactiveFrame && !useDirtyRender && !HasActiveAnimation()) {
        ResetRenderResources();
        ReleaseOverlayBuffer();
    }

    // 动画期间持续重绘
    if (HasActiveAnimation()) {
        SetTimer(hwnd, ANIM_TIMER_ID, ANIM_FRAME_MS, nullptr);
    }
}

bool DesktopOverlayWindow::CreateTrayIcon(HINSTANCE hInst) {
    nid = {};
    nid.cbSize = sizeof(NOTIFYICONDATAW);
    nid.hWnd = hwnd;
    nid.uID = 1;
    nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    nid.uCallbackMessage = WM_TRAY_ICON;
    nid.hIcon = LoadIconW(hInst, L"IDI_DESKTODO_ICON");
    if (!nid.hIcon) nid.hIcon = LoadIcon(nullptr, IDI_APPLICATION);
    wcscpy_s(nid.szTip, L"DeskTodo.Next");
    return Shell_NotifyIconW(NIM_ADD, &nid) == TRUE;
}

void DesktopOverlayWindow::DestroyTrayIcon() {
    Shell_NotifyIconW(NIM_DELETE, &nid);
}

void DesktopOverlayWindow::ShowTrayMenu() {
    widgetHost.Send(hwnd, 13);
}

void DesktopOverlayWindow::UpdateMovingFence(POINT pt) {
    if (displayTopologyDirty ||
        interactionState != FenceInteractionState::MovingFence) return;
    if (interactionTopologyGeneration != topologyGeneration) {
        CancelMove();
        return;
    }

    Fence* fence = fenceManager->GetFenceById(moveContext.fenceId);
    if (!fence) return;

    int dx = pt.x - moveContext.startMouse.x;
    int dy = pt.y - moveContext.startMouse.y;

    RECT proposedRect = moveContext.startRect;
    OffsetRect(&proposedRect, dx, dy);

    const auto* topology = interactionTopology.signature.empty()
        ? nullptr : &interactionTopology;

    SnapResult snap = snapManager.ApplySnap(
        moveContext.fenceId,
        proposedRect,
        fenceManager->GetAllFencesRef(),
        topology ? *topology : displayTopologySnapshot, fence->snapMode
    );

    RECT finalRect = snap.snappedRect;
    if (topology) {
        MonitorService::ApplyFenceBounds(finalRect, *topology);
    } else {
        MonitorService::ApplyFenceBounds(finalRect);
    }

    const LONG offsetX = finalRect.left - fence->rect.left;
    const LONG offsetY = finalRect.top - fence->rect.top;
    fence->rect = finalRect;

    currentSnapLines = EqualRect(&finalRect, &snap.snappedRect) ? std::move(snap.lines) : std::vector<SnapLine>{};

    // A pure fence move does not change its content geometry. Translating the
    // cached item rectangles is substantially cheaper than recomputing the
    // complete grid for every high-frequency WM_MOUSEMOVE.
    if (offsetX != 0 || offsetY != 0) {
        for (auto& item : fence->items) {
            OffsetRect(&item.iconRect, offsetX, offsetY);
            OffsetRect(&item.textRect, offsetX, offsetY);
            OffsetRect(&item.hitRect, offsetX, offsetY);
        }
    }

    RequestRedraw();
}

void DesktopOverlayWindow::CancelMove() {
    if (interactionState == FenceInteractionState::MovingFence ||
        interactionState == FenceInteractionState::PressedTitleBar) {
        if (moveContext.active) {
            if (Fence* fence =
                    fenceManager->GetFenceById(moveContext.fenceId)) {
                fence->rect = moveContext.startRect;
                fenceManager->LayoutFenceItems(fence->id);
            }
        }
        currentSnapLines.clear();
        interactionState = FenceInteractionState::None;
        moveContext = {};
        interactionTopology = {};
        interactionTopologyGeneration = 0;
        if (GetCapture() == hwnd) ReleaseCapture();
        RequestRedraw();
    }
}

void DesktopOverlayWindow::CancelItemDrag() {
    if (interactionState == FenceInteractionState::PressedItem ||
        interactionState == FenceInteractionState::DraggingItem) {
        RestoreDraggedItemVisualState();
        ClearDragContext();
        interactionState = FenceInteractionState::None;
        if (GetCapture() == hwnd) ReleaseCapture();
        HideTooltip();
        RequestRedraw();
    }
}

void DesktopOverlayWindow::ClearDragContext() {
    dragContext = DragContext{};
    ghostIcon = GhostIcon{};
    currentDropFenceId = L"";
    fenceManager->ClearDropTargetState();
}

void DesktopOverlayWindow::RestoreDraggedItemVisualState() {
    DesktopItem* item = fenceManager->GetItem(dragContext.sourceFenceId, dragContext.sourceItemIndex);
    if (item) {
        item->hovered = false;
        item->selected = true;
    }
    dragContext.hideOriginalIcon = true;
    dragContext.dimOriginalIcon = false;
}

void DesktopOverlayWindow::StartTooltipTimer(const std::wstring& fenceId, int itemIndex) {
    CancelTooltipTimer();
    tooltipFenceId = fenceId;
    tooltipItemIndex = itemIndex;
    tooltipTimerActive = true;
    SetTimer(hwnd, TOOLTIP_TIMER_ID, TOOLTIP_DELAY_MS, nullptr);
}

void DesktopOverlayWindow::CancelTooltipTimer() {
    if (tooltipTimerActive) {
        KillTimer(hwnd, TOOLTIP_TIMER_ID);
        tooltipTimerActive = false;
    }
    tooltipFenceId = L"";
    tooltipItemIndex = -1;
}

void DesktopOverlayWindow::ShowItemTooltip(const std::wstring& fenceId, int itemIndex) {
    Fence* fence = fenceManager->GetFenceById(fenceId);
    if (!fence) return;
    if (itemIndex < 0 || itemIndex >= (int)fence->items.size()) return;
    if (IsPendingFileMovePath(fence->items[itemIndex].fullPath)) return;

    if (!tooltipService) return;

    POINT pt{};
    if (!GetPhysicalCursorPos(&pt)) return;
    std::wstring currentFenceId;
    const int currentItemIndex = fenceManager->HitTestItem(pt, currentFenceId);
    if (currentItemIndex != itemIndex || currentFenceId != fenceId) {
        HideTooltip();
        return;
    }

    const DesktopItem& item = fence->items[itemIndex];
    tooltipService->Show(hwnd, item.name, pt.x, pt.y);
    visibleTooltipFenceId = fenceId;
    visibleTooltipItemIndex = itemIndex;
    SetTimer(hwnd, TOOLTIP_GUARD_TIMER_ID, TOOLTIP_GUARD_INTERVAL_MS, nullptr);
}

void DesktopOverlayWindow::ShowControlTooltip(const std::wstring& text, POINT pt) {
    if (tooltipService) {
        tooltipService->Show(hwnd, text, pt.x, pt.y);
    }
}

void DesktopOverlayWindow::HideTooltip() {
    KillTimer(hwnd, TOOLTIP_GUARD_TIMER_ID);
    visibleTooltipFenceId.clear();
    visibleTooltipItemIndex = -1;
    if (tooltipService) tooltipService->Hide();
}

// ===== 拉伸相关 =====

void DesktopOverlayWindow::StartResize(const std::wstring& fenceId, ResizeEdge edge, POINT pt) {
    if (displayTopologyDirty) return;
    Fence* fence = fenceManager->GetFenceById(fenceId);
    if (!fence || fence->locked) return;

    snapManager.Clear();
    resizeContext.active = true;
    resizeContext.fenceId = fenceId;
    resizeContext.startMouse = pt;
    resizeContext.startRect = fence->rect;
    resizeContext.startExpandedHeight = fence->expandedHeight;
    resizeContext.edge = edge;
    interactionTopology = displayTopologySnapshot;
    interactionTopologyGeneration = topologyGeneration;
    if (interactionTopology.signature.empty()) {
        interactionTopology = MonitorService::CaptureTopology();
    }

    interactionState = FenceInteractionState::ResizingFence;
    SetCapture(hwnd);
    RequestRedraw();
}

void DesktopOverlayWindow::UpdateResize(POINT pt) {
    if (displayTopologyDirty ||
        interactionState != FenceInteractionState::ResizingFence) return;
    if (interactionTopologyGeneration != topologyGeneration) {
        CancelResize();
        return;
    }
    Fence* fence = fenceManager->GetFenceById(resizeContext.fenceId);
    if (!fence) return;

    RECT newRect = resizeContext.startRect;
    int dx = pt.x - resizeContext.startMouse.x;
    int dy = pt.y - resizeContext.startMouse.y;

    if (HasResizeEdge(resizeContext.edge, ResizeEdge::Left))
        newRect.left = resizeContext.startRect.left + dx;
    if (HasResizeEdge(resizeContext.edge, ResizeEdge::Right))
        newRect.right = resizeContext.startRect.right + dx;
    if (HasResizeEdge(resizeContext.edge, ResizeEdge::Top))
        newRect.top = resizeContext.startRect.top + dy;
    if (HasResizeEdge(resizeContext.edge, ResizeEdge::Bottom))
        newRect.bottom = resizeContext.startRect.bottom + dy;

    const auto* topology = interactionTopology.signature.empty()
        ? nullptr : &interactionTopology;
    const auto snap = snapManager.ApplySnap(fence->id, newRect,
        fenceManager->GetAllFencesRef(), interactionTopology, fence->snapMode, resizeContext.edge);
    newRect = snap.snappedRect;
    if (HasResizeEdge(resizeContext.edge, ResizeEdge::Left))
        newRect.left = (std::min)(newRect.left, newRect.right - GridLayoutService::MIN_FENCE_WIDTH);
    if (HasResizeEdge(resizeContext.edge, ResizeEdge::Top))
        newRect.top = (std::min)(newRect.top, newRect.bottom - GridLayoutService::MIN_FENCE_HEIGHT);
    fenceManager->ResizeFence(resizeContext.fenceId, newRect, topology);
    currentSnapLines = EqualRect(&fence->rect, &snap.snappedRect) ? snap.lines : std::vector<SnapLine>{};
    RequestRedraw();
}

void DesktopOverlayWindow::EndResize() {
    if (interactionState != FenceInteractionState::ResizingFence) return;
    if (displayTopologyDirty) {
        CancelResize();
        return;
    }
    currentSnapLines.clear();
    const std::wstring resizedFenceId = resizeContext.fenceId;
    const auto placementTopology = interactionTopology;
    const auto* topology = placementTopology.signature.empty()
        ? nullptr : &placementTopology;
    interactionState = FenceInteractionState::None;
    if (GetCapture() == hwnd) ReleaseCapture();
    fenceManager->CommitFencePlacement(resizedFenceId, topology);
    fenceManager->SaveConfig();
    DesktopShellService::ReconcileSuppressedDesktopPaths();
    resizeContext = {};
    interactionTopology = {};
    interactionTopologyGeneration = 0;
    RequestRedraw();
}

void DesktopOverlayWindow::CancelResize() {
    currentSnapLines.clear();
    if (!resizeContext.active &&
        interactionState != FenceInteractionState::ResizingFence) return;

    if (resizeContext.active) {
        if (Fence* fence = fenceManager->GetFenceById(resizeContext.fenceId)) {
            fence->rect = resizeContext.startRect;
            fence->expandedHeight = resizeContext.startExpandedHeight;
            fenceManager->LayoutFenceItems(fence->id);
        }
    }

        resizeContext = {};
        interactionTopology = {};
        interactionTopologyGeneration = 0;
        if (interactionState == FenceInteractionState::ResizingFence) {
        interactionState = FenceInteractionState::None;
    }
    if (GetCapture() == hwnd) ReleaseCapture();
    RequestRedraw();
}

// ===== 文本输入相关 =====

RECT DesktopOverlayWindow::GetRenameInputRect(const Fence& fence) const {
    // 覆盖标题文字区域
    RECT r;
    const int width = fence.rect.right - fence.rect.left;
    r.left = fence.rect.left + (width < 240 ? 32 : 70);
    r.right = fence.rect.right - (width < 240 ? 70 : 110);
    r.top = fence.rect.top + 4;
    r.bottom = fence.rect.top + FENCE_TITLE_BAR_HEIGHT - 4;
    return r;
}

RECT DesktopOverlayWindow::GetSearchInputRect(const Fence& fence) const {
    // Search box in the content area.
    RECT r;
    r.left = fence.rect.left + 10;
    r.right = fence.rect.right - 10;
    r.top = fence.rect.top + FENCE_TITLE_BAR_HEIGHT + 6;
    r.bottom = r.top + 26;
    return r;
}

bool DesktopOverlayWindow::IsPointInSearchClearButton(POINT pt) const {
    if (textInputMode != TextInputMode::Search || textInputFenceId.empty()) return false;
    Fence* fence = fenceManager->GetFenceById(textInputFenceId);
    if (!fence) return false;
    RECT sr = GetSearchInputRect(*fence);
    // Clear button is the right-side hit area.
    RECT clearRect{ sr.right - 22, sr.top, sr.right - 2, sr.bottom };
    return PtInRect(&clearRect, pt) == TRUE;
}

bool DesktopOverlayWindow::IsPointInTextInput(POINT pt) const {
    if (textInputMode == TextInputMode::None || textInputFenceId.empty()) return false;
    Fence* fence = fenceManager->GetFenceById(textInputFenceId);
    if (!fence) return false;
    RECT ir = (textInputMode == TextInputMode::Rename) ? GetRenameInputRect(*fence) : GetSearchInputRect(*fence);
    return PtInRect(&ir, pt) == TRUE;
}

void DesktopOverlayWindow::EnterTextInputMode(TextInputMode mode, const std::wstring& fenceId) {
    Fence* fence = fenceManager->GetFenceById(fenceId);
    if (!fence) return;
    if (mode == TextInputMode::Rename && fence->isMappedFolder) return;

    // 退出之前的输入模式
    if (textInputMode != TextInputMode::None) {
        ExitTextInputMode(true);
    }

    textInputMode = mode;
    textInputFenceId = fenceId;
    textInputCaret = 0;
    caretBlinkOn = true;

    if (mode == TextInputMode::Rename) {
        textInputText = fence->title;
        textInputCaret = (int)fence->title.size();
    } else if (mode == TextInputMode::Search) {
        textInputText = fence->searchQuery;
        textInputCaret = (int)fence->searchQuery.size();
        fence->searchActive = true;
    }

    // Temporarily remove WS_EX_NOACTIVATE to receive keyboard input.
    LONG_PTR exStyle = GetWindowLongPtr(hwnd, GWL_EXSTYLE);
    textInputHadNoActivate = (exStyle & WS_EX_NOACTIVATE) != 0;
    if (textInputHadNoActivate) {
        SetWindowLongPtr(hwnd, GWL_EXSTYLE, exStyle & ~WS_EX_NOACTIVATE);
        SetWindowPos(hwnd, nullptr, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_FRAMECHANGED | SWP_NOACTIVATE);
    }
    HWND foreground = GetForegroundWindow();
    const DWORD foregroundThread = foreground
        ? GetWindowThreadProcessId(foreground, nullptr) : 0;
    const DWORD currentThread = GetCurrentThreadId();
    const bool attached = foregroundThread != 0 && foregroundThread != currentThread &&
                          AttachThreadInput(currentThread, foregroundThread, TRUE);
    SetActiveWindow(hwnd);
    SetFocus(hwnd);
    if (attached) AttachThreadInput(currentThread, foregroundThread, FALSE);

    interactionState = FenceInteractionState::TextInput;
    SetTimer(hwnd, CARET_TIMER_ID, CARET_BLINK_MS, nullptr);
    RequestRedraw();
}

void DesktopOverlayWindow::ExitTextInputMode(bool commit) {
    if (textInputMode == TextInputMode::None) return;

    KillTimer(hwnd, CARET_TIMER_ID);

    std::wstring fenceId = textInputFenceId;
    TextInputMode mode = textInputMode;
    std::wstring text = textInputText;

    textInputMode = TextInputMode::None;
    textInputFenceId.clear();
    textInputText.clear();
    textInputCaret = 0;
    interactionState = FenceInteractionState::None;

    // 恢复 WS_EX_NOACTIVATE
    if (textInputHadNoActivate) {
        LONG_PTR exStyle = GetWindowLongPtr(hwnd, GWL_EXSTYLE);
        SetWindowLongPtr(hwnd, GWL_EXSTYLE, exStyle | WS_EX_NOACTIVATE);
        SetWindowPos(hwnd, nullptr, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_FRAMECHANGED | SWP_NOACTIVATE);
    }

    if (commit) {
        if (mode == TextInputMode::Rename) {
            // Empty names are not committed.
            Fence* fence = fenceManager->GetFenceById(fenceId);
            if (fence) {
                std::wstring trimmed = text;
                while (!trimmed.empty() && (trimmed.front() == L' ' || trimmed.front() == L'\t')) trimmed.erase(trimmed.begin());
                while (!trimmed.empty() && (trimmed.back() == L' ' || trimmed.back() == L'\t')) trimmed.pop_back();
                if (!trimmed.empty()) {
                    fenceManager->RenameFence(fenceId, text);
                }
            }
        } else if (mode == TextInputMode::Search) {
            if (text.empty()) fenceManager->ClearFenceSearch(fenceId);
            else fenceManager->SetFenceSearch(fenceId, text);
        }
    } else {
        // 取消：搜索则清空
        if (mode == TextInputMode::Search) {
            Fence* fence = fenceManager->GetFenceById(fenceId);
            if (fence && text.empty()) {
                fenceManager->ClearFenceSearch(fenceId);
            }
        }
    }

    RequestRedraw();
}

void DesktopOverlayWindow::CommitRename() {
    ExitTextInputMode(true);
}

void DesktopOverlayWindow::CommitSearchText(const std::wstring& text) {
    if (textInputFenceId.empty()) return;
    if (text.empty()) {
        fenceManager->ClearFenceSearch(textInputFenceId);
    } else {
        fenceManager->SetFenceSearch(textInputFenceId, text);
    }
}

void DesktopOverlayWindow::HandleCharInput(wchar_t ch) {
    if (textInputMode == TextInputMode::None) return;

    // Printable characters.
    if (ch >= 0x20 && ch != 0x7F) {
        textInputText.insert(textInputText.begin() + textInputCaret, ch);
        ++textInputCaret;
        caretBlinkOn = true;

        if (textInputMode == TextInputMode::Search) {
            CommitSearchText(textInputText);
        }
        RequestRedraw();
    }
}

void DesktopOverlayWindow::HandleKeyDownInput(WPARAM vk) {
    if (textInputMode == TextInputMode::None) return;

    switch (vk) {
    case VK_RETURN:
        ExitTextInputMode(true);
        break;
    case VK_ESCAPE:
        ExitTextInputMode(false);
        break;
    case VK_BACK:
        if (textInputCaret > 0) {
            textInputText.erase(textInputText.begin() + textInputCaret - 1);
            --textInputCaret;
            caretBlinkOn = true;
            if (textInputMode == TextInputMode::Search) {
                CommitSearchText(textInputText);
            }
            RequestRedraw();
        }
        break;
    case VK_DELETE:
        if (textInputCaret < (int)textInputText.size()) {
            textInputText.erase(textInputText.begin() + textInputCaret);
            caretBlinkOn = true;
            if (textInputMode == TextInputMode::Search) {
                CommitSearchText(textInputText);
            }
            RequestRedraw();
        }
        break;
    case VK_LEFT:
        if (textInputCaret > 0) --textInputCaret;
        caretBlinkOn = true;
        RequestRedraw();
        break;
    case VK_RIGHT:
        if (textInputCaret < (int)textInputText.size()) ++textInputCaret;
        caretBlinkOn = true;
        RequestRedraw();
        break;
    case VK_HOME:
        textInputCaret = 0;
        caretBlinkOn = true;
        RequestRedraw();
        break;
    case VK_END:
        textInputCaret = (int)textInputText.size();
        caretBlinkOn = true;
        RequestRedraw();
        break;
    default:
        break;
    }
}

void DesktopOverlayWindow::UpdateCaretBlink() {
    caretBlinkOn = !caretBlinkOn;
    RequestRedraw();
}

bool DesktopOverlayWindow::HasActiveAnimation() const {
    for (const auto& fence : fenceManager->GetAllFencesRef()) {
        if (fence.lockAnimActive) return true;
    }
    return false;
}

// ===== 项目拖拽相关 =====

void DesktopOverlayWindow::BeginPressedItem(const std::wstring& fenceId, int itemIndex, POINT pt) {
    Fence* fence = fenceManager->GetFenceById(fenceId);
    if (!fence) return;
    if (itemIndex < 0 || itemIndex >= (int)fence->items.size()) return;

    DesktopItem* item = &fence->items[itemIndex];

    interactionState = FenceInteractionState::PressedItem;

    dragContext = DragContext{};
    dragContext.active = true;
    dragContext.hasMoved = false;
    dragContext.sourceType = DragSourceType::FenceItem;
    dragContext.sourceFenceId = fenceId;
    dragContext.sourceItemIndex = itemIndex;
    dragContext.sourcePath = item->fullPath;
    dragContext.originalPath = item->fullPath;
    dragContext.startMouse = pt;
    dragContext.currentMouse = pt;
    dragContext.originalIconRect = item->iconRect;
    dragContext.originalTextRect = item->textRect;
    dragContext.originalHitRect = item->hitRect;
    dragContext.hideOriginalIcon = false;
    dragContext.dimOriginalIcon = false;

    fenceManager->ClearItemSelection(fenceId);
    item->selected = true;

    activeFenceId = fenceId;
    fenceManager->BringToFront(fenceId);

    HideTooltip();
    CancelTooltipTimer();

    SetCapture(hwnd);
    RequestRedraw();
}

void DesktopOverlayWindow::UpdatePressedItem(POINT pt) {
    if (interactionState != FenceInteractionState::PressedItem) return;
    if (!dragContext.active) return;

    int dx = pt.x - dragContext.startMouse.x;
    int dy = pt.y - dragContext.startMouse.y;
    if (std::abs(dx) < ITEM_DRAG_START_THRESHOLD &&
        std::abs(dy) < ITEM_DRAG_START_THRESHOLD) return;

    interactionState = FenceInteractionState::DraggingItem;
    dragContext.hasMoved = true;
    dragContext.hideOriginalIcon = true;
    dragContext.dimOriginalIcon = false;
    dragContext.currentMouse = pt;
    dragContext.currentTarget = DetectDropTarget(pt);
    UpdateItemDragVisual(pt);
    ghostIcon.opacity = 0.75f;

    DesktopItem* item = fenceManager->GetItem(dragContext.sourceFenceId, dragContext.sourceItemIndex);
    if (item) {
        ghostIcon.name = item->name;
    }

    HideTooltip();
    CancelTooltipTimer();

    RequestRedraw();
}

void DesktopOverlayWindow::EndPressedItemWithoutDrag(POINT pt) {
    fenceManager->ClearItemSelection(dragContext.sourceFenceId);
    DesktopItem* item = fenceManager->GetItem(dragContext.sourceFenceId, dragContext.sourceItemIndex);
    if (item) item->selected = true;
    ClearDragContext();
    interactionState = FenceInteractionState::None;
    if (GetCapture() == hwnd) ReleaseCapture();
    RequestRedraw();
}

void DesktopOverlayWindow::UpdateDraggingItem(POINT pt) {
    if (interactionState != FenceInteractionState::DraggingItem) return;

    dragContext.currentMouse = pt;
    dragContext.currentTarget = DetectDropTarget(pt);
    UpdateItemDragVisual(pt);

    fenceManager->ClearDropTargetState();
    if (dragContext.currentTarget.type == DropTargetType::Fence) {
        Fence* target = fenceManager->GetFenceById(dragContext.currentTarget.fenceId);
        if (target) {
            target->dropTarget = true;
            currentDropFenceId = target->id;
        }
    } else {
        currentDropFenceId = L"";
    }

    RequestRedraw();
}

void DesktopOverlayWindow::UpdateItemDragVisual(POINT pt) {
    const bool droppingToDesktop =
        dragContext.currentTarget.type == DropTargetType::Desktop;
    const bool droppingToFence =
        dragContext.currentTarget.type == DropTargetType::Fence;
    ghostIcon.visible = droppingToDesktop || droppingToFence;
    dragContext.hasSnappedPoint = false;

    if (!ghostIcon.visible) return;

    ghostIcon.iconSize = droppingToDesktop
        ? (std::max)(1, GridLayoutService::GetRawDesktopIconSize(pt))
        : (std::max)(1L,
            dragContext.originalIconRect.right - dragContext.originalIconRect.left);

    // Native desktop dragging follows the pointer continuously. Grid snapping
    // is intentionally deferred until mouse-up so mixed-DPI monitor crossings
    // do not turn smooth mouse movement into visible cell-by-cell jumps.
    ghostIcon.position = GridLayoutService::GetDraggedDesktopIconTopLeft(
        dragContext.startMouse, dragContext.originalIconRect, pt, ghostIcon.iconSize);
}

void DesktopOverlayWindow::EndDraggingItem(POINT pt) {
    DropTargetInfo target = DetectDropTarget(pt);

    interactionState = FenceInteractionState::None;
    if (GetCapture() == hwnd) ReleaseCapture();

    bool ok = false;

    if (target.type == DropTargetType::Fence) {
        ok = DropItemToFence(target.fenceId, pt);
    } else if (target.type == DropTargetType::Desktop) {
        ok = DropItemToDesktop(pt);
    }

    if (!ok) {
        RestoreDraggedItemVisualState();
    }

    desktopDragQuietUntil = GetTickCount64() + 750;
    ClearDragContext();
    if (ok && target.type == DropTargetType::Desktop) ScheduleDesktopReconcile();
    RequestRedraw();
}

DropTargetInfo DesktopOverlayWindow::DetectDropTarget(POINT pt) const {
    auto fenceHit = fenceManager->HitTest(pt);

    if (fenceHit.hit) {
        if (fenceHit.area == FenceHitArea::Content) {
            const Fence* fence = fenceManager->GetFenceById(fenceHit.fenceId);
            if (fence && fence->kind == FenceKind::Clock) {
                return { DropTargetType::Invalid, L"" };
            }
            return { DropTargetType::Fence, fenceHit.fenceId };
        }
        return { DropTargetType::Invalid, L"" };
    }

    if (DesktopShellService::IsPointOnDesktop(pt)) {
        return { DropTargetType::Desktop, L"" };
    }

    return { DropTargetType::Invalid, L"" };
}

bool DesktopOverlayWindow::DropItemToFence(const std::wstring& targetFenceId, POINT pt) {
    Fence* targetFence = fenceManager->GetFenceById(targetFenceId);
    if (!targetFence) return false;

    DesktopItem* item = fenceManager->GetItem(dragContext.sourceFenceId, dragContext.sourceItemIndex);
    if (!item) return false;
    POINT desktopOrigin{};
    const bool hasDesktopOrigin = fenceManager->GetItemDesktopOrigin(
        dragContext.sourceFenceId, item->fullPath, desktopOrigin);

    if (targetFenceId == dragContext.sourceFenceId) {
        if (targetFence->kind == FenceKind::Game) return false;
        // Reorder inside the same fence without saving desktop coordinates.
        const bool reordered = fenceManager->ReorderItemAtPoint(targetFenceId, item->fullPath, pt);
        if (reordered) {
            fenceManager->SaveConfig();
        }
        return reordered;
    }

    if (targetFence->kind == FenceKind::Game) {
        const std::wstring path = item->fullPath;
        return fenceManager->AddLogicalItem(
            targetFenceId, path,
            hasDesktopOrigin ? desktopOrigin : POINT{ LONG_MIN, LONG_MIN });
    }

    if (!targetFence->UsesDirectory()) {
        const std::wstring path = item->fullPath;
        const bool moved = fenceManager->IsLogicalItem(dragContext.sourceFenceId, path)
            ? fenceManager->MoveLogicalItem(dragContext.sourceFenceId, targetFenceId, path)
            : fenceManager->AddLogicalItem(targetFenceId, path,
                hasDesktopOrigin ? desktopOrigin : POINT{ LONG_MIN, LONG_MIN });
        if (moved) {
            fenceManager->ReorderItemAtPoint(targetFenceId, path, pt);
            fenceManager->SaveConfig();
        }
        return moved;
    }

    PendingFileMove move;
    move.request.sourcePath = item->fullPath;
    move.request.targetDirectory = targetFence->folderPath;
    move.sourceFenceId = dragContext.sourceFenceId;
    move.targetFenceId = targetFenceId;
    move.dropPoint = pt;
    move.desktopOrigin = desktopOrigin;
    move.hasDesktopOrigin = hasDesktopOrigin;
    return QueueFileMove(std::move(move));
}

bool DesktopOverlayWindow::DropItemToDesktop(POINT pt) {
    DesktopItem* item = fenceManager->GetItem(dragContext.sourceFenceId, dragContext.sourceItemIndex);
    if (!item) return false;

    const std::wstring itemPath = item->fullPath;
    std::wstring desktopPath = GetUserDesktopPath();
    if (desktopPath.empty()) return false;

    if (!fileMoveService) return false;

    const int iconSize = (std::max)(1, GridLayoutService::GetRawDesktopIconSize(pt));
    POINT desiredTopLeft = GridLayoutService::GetDraggedDesktopIconTopLeft(
        dragContext.startMouse, dragContext.originalIconRect, pt, iconSize);
    // At the left/top seam the icon can straddle two monitors. The pointer
    // determines which screen owns the drop, including asynchronous moves.
    if (const auto* monitor = MonitorService::FindMonitorForPoint(displayTopologySnapshot, pt)) {
        const auto& work = monitor->workArea;
        desiredTopLeft.x = (std::clamp)(desiredTopLeft.x, work.left, work.right - 1);
        desiredTopLeft.y = (std::clamp)(desiredTopLeft.y, work.top, work.bottom - 1);
    }
    if (fenceManager->IsLogicalItem(dragContext.sourceFenceId, itemPath)) {
        const bool removed = fenceManager->RemoveLogicalItem(
            dragContext.sourceFenceId, itemPath,
            &desiredTopLeft);
        if (!removed) return false;
        POINT actual{};
        if (desktopIconLayoutService &&
            DesktopShellService::GetPathPositionOnDesktop(itemPath, actual)) {
            desktopIconLayoutService->RecordUserPlacement(
                displayTopologySnapshot, itemPath, actual);
        }
        return true;
    }

    PendingFileMove move;
    move.request.sourcePath = itemPath;
    move.request.targetDirectory = desktopPath;
    move.sourceFenceId = dragContext.sourceFenceId;
    move.positionOnDesktop = true;
    move.dropPoint = desiredTopLeft;
    return QueueFileMove(std::move(move));
}

bool DesktopOverlayWindow::IsPendingFileMovePath(const std::wstring& path) const {
    auto keyFor = [](const std::wstring& value) {
        std::wstring key = std::filesystem::path(value).lexically_normal().wstring();
        while (key.size() > 3 && (key.back() == L'\\' || key.back() == L'/')) key.pop_back();
        return key;
    };
    const std::wstring key = keyFor(path);
    for (const auto& pending : pendingFileMoves) {
        const std::wstring source = keyFor(pending.request.sourcePath);
        const size_t common = (std::min)(key.size(), source.size());
        if (_wcsnicmp(key.c_str(), source.c_str(), common) == 0 &&
            (key.size() == source.size() ||
             (key.size() > common && key[common] == L'\\') ||
             (source.size() > common && source[common] == L'\\'))) return true;
    }
    return false;
}

bool DesktopOverlayWindow::QueueFileMove(PendingFileMove move) {
    if (!hwnd || exitAfterFileMoves || move.request.sourcePath.empty() ||
        move.request.targetDirectory.empty()) return false;
    // The Shell already supplied absolute paths. Do not resolve file handles
    // here: a disconnected mapped share can block the UI just to deduplicate.
    if (IsPendingFileMovePath(move.request.sourcePath)) return false;
    if (!move.targetFenceId.empty()) {
        const auto* target = fenceManager->GetFenceById(move.targetFenceId);
        if (!target || !target->UsesDirectory()) return false;
        move.targetRect = target->rect;
        move.targetViewMode = target->viewMode;
        move.targetScrollOffset = target->scrollOffset;
        move.targetSearchQuery = target->searchQuery;
    }
    move.topologyGeneration = topologyGeneration;
    if (move.positionOnDesktop) {
        if (const auto* monitor = MonitorService::FindMonitorForPoint(
                displayTopologySnapshot, move.dropPoint)) {
            move.desktopPlacement = MonitorService::CapturePoint96(
                move.dropPoint, *monitor);
        }
    }
    pendingFileMoves.push_back(std::move(move));
    if (!SetTimer(hwnd, FILE_MOVE_TIMER_ID, 50, nullptr)) {
        pendingFileMoves.pop_back();
        return false;
    }
    // Start on the next event-loop turn so the mouse-up/drop callback returns
    // immediately and releases its drag visual before filesystem work begins.
    return true;
}

void DesktopOverlayWindow::ProcessFileMoves() {
    if (fileMoveCompletionActive || pendingFileMoves.empty()) return;
    // Completion may rebuild item arrays or show a conflict dialog. Never do
    // that while another drag still references an item index or old geometry.
    if (interactionState != FenceInteractionState::None || moveContext.active ||
        resizeContext.active || displayTopologyDirty ||
        displayTopologyRefreshPending || !IsWindowEnabled(hwnd)) return;
    GUITHREADINFO gui{ sizeof(gui) };
    if (GetGUIThreadInfo(0, &gui) &&
        (gui.flags & (GUI_INMENUMODE | GUI_POPUPMENUMODE))) return;

    AsyncFileMoveOutcome outcome;
    if (!asyncFileMoves.IsBusy()) {
        const auto& next = pendingFileMoves.front();
        bool targetValid = true;
        if (!next.targetFenceId.empty()) {
            const auto* target = fenceManager->GetFenceById(next.targetFenceId);
            targetValid = target && target->UsesDirectory() &&
                _wcsicmp(std::filesystem::path(target->folderPath).lexically_normal().c_str(),
                    std::filesystem::path(next.request.targetDirectory).lexically_normal().c_str()) == 0;
        }
        if (targetValid && asyncFileMoves.Start(next.request)) return;
    } else if (!asyncFileMoves.TryTakeResult(outcome)) {
        return;
    }

    fileMoveCompletionActive = true;
    // Copy metadata before any modal dialog: message pumping can append moves.
    PendingFileMove move = pendingFileMoves.front();
    if (outcome.result == FileMoveResult::Conflict) {
        const std::wstring targetPath = (std::filesystem::path(
            move.request.targetDirectory) /
            std::filesystem::path(move.request.sourcePath).filename()).wstring();
        const std::wstring message = L"目标位置已存在同名文件：\n\n" +
            targetPath + L"\n\n选择“是”覆盖，选择“否”跳过。";
        const int choice = MessageBoxW(hwnd, message.c_str(),
            L"DeskTodo - 文件冲突", MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2);
        if (choice == IDYES) {
            pendingFileMoves.front().request.overwrite = true;
            fileMoveCompletionActive = false;
            return;
        }
    } else if (outcome.result == FileMoveResult::Success ||
               outcome.result == FileMoveResult::SameLocation) {
        if (outcome.result == FileMoveResult::Success) {
            DesktopShellService::ForgetPathSuppression(move.request.sourcePath);
            fenceManager->CommitMappedMove(move.request.sourcePath, outcome.movedPath);
            forceFullRedraw = true;
        }
        if (move.positionOnDesktop && !outcome.movedPath.empty()) {
            POINT position = move.dropPoint;
            bool canPosition = !displayTopologyRefreshPending &&
                move.topologyGeneration == topologyGeneration;
            if (!displayTopologyRefreshPending && move.desktopPlacement.valid) {
                const auto* monitor = MonitorService::FindMonitorById(
                    displayTopologySnapshot, move.desktopPlacement.monitorId);
                canPosition = monitor != nullptr;
                if (monitor) position = MonitorService::MaterializePoint96(
                    move.desktopPlacement, *monitor);
            }
            // If the drop monitor went offline during the copy, leave the
            // new file to Explorer; never apply stale pixels to another panel.
            if (canPosition && DesktopShellService::PositionPathOnDesktop(
                    outcome.movedPath, position)) {
                POINT actual{};
                if (desktopIconLayoutService &&
                    DesktopShellService::GetPathPositionOnDesktop(outcome.movedPath, actual)) {
                    desktopIconLayoutService->RecordUserPlacement(
                        displayTopologySnapshot, outcome.movedPath, actual);
                }
            }
        }
        std::vector<std::wstring> sourceGroups;
        for (const auto& fence : fenceManager->GetAllFencesRef()) {
            if (fenceManager->IsLogicalItem(fence.id, move.request.sourcePath)) {
                sourceGroups.push_back(fence.id);
            }
        }
        for (const auto& sourceId : sourceGroups) {
            // Settings or a restored layout can replace a source fence during
            // a copy. Clear membership by the completed path, never by an old
            // item index or only the original fence ID.
            fenceManager->RemoveLogicalItem(sourceId, move.request.sourcePath);
        }
        const Fence* target = move.targetFenceId.empty() ? nullptr :
            fenceManager->GetFenceById(move.targetFenceId);
        const bool sameTarget = target && target->UsesDirectory() &&
            _wcsicmp(std::filesystem::path(target->folderPath).lexically_normal().c_str(),
                std::filesystem::path(move.request.targetDirectory).lexically_normal().c_str()) == 0;
        // Queue coordinates describe the old content viewport. If it changed
        // during a long copy, append using the current order instead of
        // inserting at an unrelated old screen coordinate.
        const bool sameViewport = sameTarget &&
            EqualRect(&target->rect, &move.targetRect) &&
            target->viewMode == move.targetViewMode &&
            target->scrollOffset == move.targetScrollOffset &&
            target->searchQuery == move.targetSearchQuery;
        if (outcome.result == FileMoveResult::SameLocation)
            RefreshFenceAfterMove(move.sourceFenceId, sameTarget ? move.targetFenceId : L"");
        if (sameViewport &&
            move.topologyGeneration == topologyGeneration &&
            !displayTopologyRefreshPending) {
            if (move.previousDropPath) {
                fenceManager->InsertMappedDrop(move.targetFenceId, outcome.movedPath,
                    move.dropPoint, *move.previousDropPath);
            } else {
                fenceManager->ReorderItemAtPoint(move.targetFenceId, outcome.movedPath, move.dropPoint);
            }
            if (move.hasDesktopOrigin) fenceManager->SetItemDesktopOrigin(
                move.targetFenceId, outcome.movedPath, move.desktopOrigin);
        }
        fenceManager->SaveConfig();
    } else if (outcome.result == FileMoveResult::CopyCompletedSourceRetained) {
        RefreshFenceAfterMove(move.sourceFenceId, move.targetFenceId);
        const std::wstring message = L"目标已保留完整副本：\n" + outcome.movedPath +
            L"\n\n原目录有文件未能删除，可能仍被程序占用。请检查原目录和目标目录后再整理；如覆盖了同名目录，旧目录备份也已保留。";
        MessageBoxW(hwnd, message.c_str(), L"DeskTodo", MB_OK | MB_ICONWARNING);
    } else {
        const std::wstring message = L"未能移动：\n" + move.request.sourcePath +
            L"\n\n请检查目标目录、可用空间或文件占用情况。";
        MessageBoxW(hwnd, message.c_str(), L"DeskTodo", MB_OK | MB_ICONWARNING);
    }
    if (move.oleCompletion) {
        move.oleCompletion->CompleteOne(
            outcome.result == FileMoveResult::Success ||
            outcome.result == FileMoveResult::SameLocation);
    }
    desktopDragQuietUntil = GetTickCount64() + 750;
    pendingFileMoves.pop_front();
    fileMoveCompletionActive = false;
    if (move.positionOnDesktop) ScheduleDesktopReconcile();
    RequestRedraw();
    if (pendingFileMoves.empty()) {
        KillTimer(hwnd, FILE_MOVE_TIMER_ID);
        if (exitAfterFileMoves) {
            exitAfterFileMoves = false;
            RequestExit();
        }
    }
}

bool DesktopOverlayWindow::MovePathWithConflictPrompt(const std::wstring& sourcePath,
                                                      const std::wstring& targetDirectory,
                                                      std::wstring* movedPath,
                                                      bool reserveDesktopName) {
    if (!fileMoveService) return false;

    FileMoveResult result = fileMoveService->MoveToDirectory(
        sourcePath, targetDirectory, false, movedPath, reserveDesktopName);
    if (result == FileMoveResult::Conflict) {
        const std::wstring targetPath =
            (std::filesystem::path(targetDirectory) /
             std::filesystem::path(sourcePath).filename()).wstring();
        const std::wstring message =
            L"目标位置已存在同名文件：\n\n" + targetPath +
            L"\n\n\u9009\u62e9\u201c\u662f\u201d\u8986\u76d6\uff0c\u9009\u62e9\u201c\u5426\u201d\u8df3\u8fc7\u3002";
        const int choice = MessageBoxW(hwnd, message.c_str(),
                                       L"DeskTodo - 文件冲突",
                                       MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2);
        if (choice != IDYES) return false;
        // The modal conflict dialog pumps display-change messages. Never
        // perform the overwrite after the topology guard has been dirtied;
        // callers will retry against a fresh monitor snapshot.
        if (displayTopologyDirty) return false;
        result = fileMoveService->MoveToDirectory(
            sourcePath, targetDirectory, true, movedPath, reserveDesktopName);
    }

    return result == FileMoveResult::Success || result == FileMoveResult::SameLocation;
}

void DesktopOverlayWindow::RefreshFenceAfterMove(const std::wstring& sourceFenceId, const std::wstring& targetFenceId) {
    if (!sourceFenceId.empty()) {
        fenceManager->RefreshFenceItems(sourceFenceId);
    }
    if (!targetFenceId.empty() && targetFenceId != sourceFenceId) {
        fenceManager->RefreshFenceItems(targetFenceId);
    }
    forceFullRedraw = true;
    RequestRedraw();
}

std::wstring DesktopOverlayWindow::QueryDropFilePath(HDROP hDrop, UINT index) {
    UINT length = DragQueryFileW(hDrop, index, nullptr, 0);
    if (length == 0) return L"";
    std::vector<wchar_t> buf(length + 1);
    DragQueryFileW(hDrop, index, buf.data(), (UINT)buf.size());
    return buf.data();
}

void DesktopOverlayWindow::OnDropFiles(HDROP hDrop) {
    POINT pt{};
    POINT dropClient{};
    if (DragQueryPoint(hDrop, &dropClient)) {
        pt = dropClient;
        ClientToScreen(hwnd, &pt);
        LogicalToPhysicalPointForPerMonitorDPI(
            hwnd, &pt);
    } else if (!TryGetOverlayPointer(hwnd, pt)) {
        DragFinish(hDrop);
        return;
    }

    const UINT count = DragQueryFileW(
        hDrop, 0xFFFFFFFF, nullptr, 0);
    std::vector<std::wstring> paths;
    paths.reserve(count);
    for (UINT index = 0; index < count; ++index) {
        std::wstring path = QueryDropFilePath(hDrop, index);
        if (!path.empty()) paths.push_back(std::move(path));
    }
    DragFinish(hDrop);
    HandleDroppedPaths(paths, pt);
}

bool DesktopOverlayWindow::HandleDroppedPaths(
    const std::vector<std::wstring>& paths, POINT pt,
    std::shared_ptr<OleFileMoveCompletion> oleCompletion) {
    if (displayTopologyDirty || paths.empty()) return false;

    auto hit = fenceManager->HitTest(pt);
    if (!hit.hit || hit.area != FenceHitArea::Content) {
        return false;
    }

    Fence* targetFence = fenceManager->GetFenceById(hit.fenceId);
    if (!targetFence || targetFence->collapsed ||
        targetFence->kind == FenceKind::Clock) return false;
    const std::wstring targetFenceId = targetFence->id;
    const bool mappedFolder = targetFence->UsesDirectory();
    const bool managed = targetFence->IsManaged();
    const FenceKind targetKind = targetFence->kind;
    const std::wstring mappedFolderPath = targetFence->folderPath;

    if (mappedFolder) {
        bool queued = false;
        auto previous = std::make_shared<std::wstring>();
        for (const auto& sourcePath : paths) {
            PendingFileMove move;
            if (managed && IsDesktopFilesystemPath(sourcePath)) {
                move.hasDesktopOrigin = DesktopShellService::GetPathPositionOnDesktop(sourcePath, move.desktopOrigin);
            }
            move.previousDropPath = previous;
            move.request.sourcePath = sourcePath;
            move.request.targetDirectory = mappedFolderPath;
            move.targetFenceId = targetFenceId;
            move.dropPoint = pt;
            move.oleCompletion = oleCompletion;
            const bool accepted = QueueFileMove(std::move(move));
            if (!accepted && oleCompletion) oleCompletion->CompleteOne(false);
            queued = accepted || queued;
        }
        return queued;
    }

    desktopDragQuietUntil = GetTickCount64() + 750;
    std::vector<std::wstring> addedPaths;
    const int insertion = GridLayoutService::GetItemInsertionIndex(
        pt, targetFence->items, targetFence->viewMode);
    std::vector<std::wstring> sources;
    for (const auto& fence : fenceManager->GetAllFencesRef()) {
        if (fence.isMappedFolder || fence.id == targetFenceId) continue;
        if (std::any_of(paths.begin(), paths.end(), [&](const auto& path) {
            return fenceManager->IsLogicalItem(fence.id, path);
        })) sources.push_back(fence.id);
    }
    int failedCount = 0;
    for (const auto& sourcePath : paths) {
        if (sourcePath.empty()) continue;
        if (IsPendingFileMovePath(sourcePath)) {
            ++failedCount;
            continue;
        }
        POINT originalPosition{};
        const bool fromDesktop =
            IsDesktopFilesystemPath(sourcePath) &&
            DesktopShellService::GetPathPositionOnDesktop(
                sourcePath, originalPosition);
        bool added = false;
        // A normal fence groups files without copying directory trees.
        added = fenceManager->AddLogicalItem(
            targetFenceId, sourcePath,
            fromDesktop ? originalPosition : POINT{ LONG_MIN, LONG_MIN }, true);
        if (added) {
            addedPaths.push_back(sourcePath);
        } else {
            ++failedCount;
        }
    }

    if (!addedPaths.empty()) {
        for (const auto& source : sources) fenceManager->RefreshFenceItems(source, false);
        fenceManager->RefreshFenceItems(targetFenceId, false);
        fenceManager->InsertItemsAt(targetFenceId, addedPaths, insertion);
        fenceManager->SaveConfig();
        forceFullRedraw = true;
    }
    desktopDragQuietUntil = GetTickCount64() + 750;

    if (failedCount > 0) {
        const std::wstring message = targetKind == FenceKind::Game
            ? L"\u6e38\u620f\u5bb9\u5668\u53ea\u80fd\u6536\u7eb3\u4e00\u4e2a .lnk\u3001.url \u6216 .exe \u542f\u52a8\u9879\u3002"
            : (L"本次拖入成功 " + std::to_wstring(addedPaths.size()) +
               L" 项，失败 " + std::to_wstring(failedCount) +
               (mappedFolder
                    ? L" 项。\n失败项可能被其他程序占用。"
                    : L" 项。\n失败项的源路径不存在，或桌面图标未能可靠收纳。"));
        MessageBoxW(hwnd, message.c_str(), L"DeskTodo",
                    MB_OK | MB_ICONWARNING | MB_TOPMOST);
    }

    targetFence = fenceManager->GetFenceById(targetFenceId);
    if (fenceManager->GetIconCache()) {
        if (targetFence) {
            fenceManager->GetIconCache()->PreloadIconsForFence(*targetFence);
        }
    }
    RequestRedraw();
    return !addedPaths.empty();
}

void DesktopOverlayWindow::ShowItemContextMenu(POINT pt) {
    std::wstring itemFenceId;
    int itemIdx = fenceManager->HitTestItem(pt, itemFenceId);
    if (itemIdx < 0) return;

    Fence* fence = fenceManager->GetFenceById(itemFenceId);
    if (!fence || itemIdx >= (int)fence->items.size()) return;
    if (IsPendingFileMovePath(fence->items[itemIdx].fullPath)) return;

    const auto itemPath = fence->items[itemIdx].fullPath;
    const ItemContextMenuResult result = DesktopShellService::ShowItemContextMenu(hwnd, itemPath, pt);
    if (result == ItemContextMenuResult::BackupLayout) {
        BackupLayout();
    } else if (result == ItemContextMenuResult::RestoreLayout) {
        RestoreLayout();
    } else if (result == ItemContextMenuResult::ShellCommand) {
        ScheduleDesktopReconcile();
        fenceManager->RefreshFenceItems(itemFenceId);
        RequestRedraw();
    }
}

// ===== 设置对话�?=====

static INT_PTR CALLBACK SettingsDlgProc(HWND hDlg, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_INITDIALOG:
        return TRUE;
    case WM_COMMAND:
        if (LOWORD(wp) == IDOK || LOWORD(wp) == IDCANCEL) {
            EndDialog(hDlg, LOWORD(wp));
            return TRUE;
        }
        break;
    case WM_CLOSE:
        EndDialog(hDlg, IDCANCEL);
        return TRUE;
    }
    return FALSE;
}

void DesktopOverlayWindow::ShowSettingsDialog() {
    SettingsWindow::Show(hwnd, fenceManager);
    return;
}

// ===== 黑洞背景层 =====

void DesktopOverlayWindow::ToggleBlackHoleBackground() {
    if (!blackHoleBackground) return;
    if (blackHoleBackground->IsRunning()) {
        SetBlackHoleBackgroundEnabled(false);
    } else {
        SetBlackHoleBackgroundEnabled(true);
    }
}

void DesktopOverlayWindow::SetBlackHoleBackgroundEnabled(bool enabled) {
    if (!blackHoleBackground) return;
    if (enabled) {
        if (!blackHoleBackground->IsRunning()) {
            blackHoleBackground->Start(0, 0, 1.0f);
        }
    } else {
        blackHoleBackground->Stop();
    }
    RequestRedraw();
}

void DesktopOverlayWindow::UpdateBlackHoleBackgroundSize() {
    // The ghostty renderer owns a virtual-screen topmost window.
}

void DesktopOverlayWindow::CancelInteractionsForTopology() {
    const bool itemInteraction =
        interactionState == FenceInteractionState::PressedItem ||
        interactionState == FenceInteractionState::DraggingItem;
    const bool placementInteraction =
        moveContext.active || resizeContext.active ||
        interactionState == FenceInteractionState::PressedTitleBar ||
        interactionState == FenceInteractionState::MovingFence ||
        interactionState == FenceInteractionState::ResizingFence;
    if (!itemInteraction && !placementInteraction) return;

    // Restore the pre-interaction runtime geometry before clearing the
    // contexts. Persisted monitor-relative placement is deliberately untouched.
    if (moveContext.active) {
        if (Fence* fence = fenceManager->GetFenceById(moveContext.fenceId)) {
            fence->rect = moveContext.startRect;
            fenceManager->LayoutFenceItems(fence->id);
        }
    }
    if (resizeContext.active) {
        if (Fence* fence = fenceManager->GetFenceById(resizeContext.fenceId)) {
            fence->rect = resizeContext.startRect;
            fence->expandedHeight = resizeContext.startExpandedHeight;
            fenceManager->LayoutFenceItems(fence->id);
        }
    }
    if (itemInteraction) {
        RestoreDraggedItemVisualState();
        ClearDragContext();
        HideTooltip();
    }

    currentSnapLines.clear();
    moveContext = {};
    resizeContext = {};
    interactionTopology = {};
    interactionTopologyGeneration = 0;
    interactionState = FenceInteractionState::None;
    if (GetCapture() == hwnd) ReleaseCapture();
    RequestRedraw();
}

void DesktopOverlayWindow::ArmDisplayTopologyRefreshTimer() {
    if (!hwnd) return;
    KillTimer(hwnd, DISPLAY_TOPOLOGY_TIMER_ID);
    SetTimer(hwnd, DISPLAY_TOPOLOGY_TIMER_ID,
             DISPLAY_TOPOLOGY_SAMPLE_MS, nullptr);
}

std::vector<std::wstring>
DesktopOverlayWindow::CollectLogicalMemberPaths() const {
    std::vector<std::wstring> excludedPaths;
    if (!fenceManager) return excludedPaths;

    const auto& fences = fenceManager->GetAllFencesRef();
    size_t pathCount = 0;
    for (const auto& fence : fences) {
        pathCount += fence.memberPaths.size();
    }
    excludedPaths.reserve(pathCount);
    for (const auto& fence : fences) {
        excludedPaths.insert(
            excludedPaths.end(),
            fence.memberPaths.begin(),
            fence.memberPaths.end());
    }
    return excludedPaths;
}

void DesktopOverlayWindow::RestoreDesktopIconsAfterTopology(
    const MonitorService::DisplayTopologySnapshot& topology) {
    if (!desktopIconLayoutService || topology.signature.empty()) return;
    desktopViewReplaced = false;
    desktopIconLayoutService->BeginTopologyRecovery(
        topology, CollectLogicalMemberPaths());
}

bool DesktopOverlayWindow::DesktopSyncAllowed() const {
    return !exitInProgress && !displayTopologyDirty && !dragContext.active &&
        interactionState == FenceInteractionState::None && !fileMoveCompletionActive &&
        !nativeDesktopMouseDown && !nativeDesktopCapturePending &&
        !(GetAsyncKeyState(VK_LBUTTON) & 0x8000) && GetTickCount64() >= desktopDragQuietUntil;
}

void DesktopOverlayWindow::SyncStableDesktopIconLayout(
    const MonitorService::DisplayTopologySnapshot& topology) {
    if (!desktopIconLayoutService || displayTopologyDirty || displayTopologyRefreshPending ||
        topologyFramePending || !topologyReady || !watchedDesktopIconWindow ||
        !pendingFileMoves.empty() || !IsWindowEnabled(hwnd) ||
        nativeDesktopMouseDown || nativeDesktopCapturePending ||
        (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0 ||
        topology.signature.empty() ||
        topology.signature != displayTopologySignature) {
        return;
    }

    const auto excludedPaths = CollectLogicalMemberPaths();
    if (fenceManager->HasRestoredLayout()) {
        if (desktopIconLayoutService->CaptureStable(topology, excludedPaths, true)) {
            fenceManager->AcknowledgeRestoredLayout();
            desktopViewReplaced = false;
        }
        return;
    }
    if (desktopViewReplaced) RestoreDesktopIconsAfterTopology(topology);
    if (desktopIconLayoutService->HasPendingTopologyRecovery()) {
        auto fences = widgetHost.Occupied();
        for (const auto& fence : fenceManager->GetAllFencesRef())
            if (fence.monitorOnline) fences.push_back(fence.rect);
        if (!desktopIconLayoutService->PrepareRecovery(topology, excludedPaths, fences) ||
            !DesktopSyncAllowed()) return;
        desktopIconLayoutService->ProcessTopologyRecoveryBatch(6, excludedPaths);
        return;
    }
    const auto now = GetTickCount64();
    if (desktopViewDirty || desktopIconLayoutService->NeedsLayoutConfirmation() ||
        now - lastPassiveCapture >= 30000) {
        desktopViewDirty = false;
        lastPassiveCapture = now;
        desktopIconLayoutService->CaptureStable(topology, excludedPaths);
    }
}

void DesktopOverlayWindow::ObserveNativeDesktopMouse(const RAWMOUSE& mouse) {
    if (!(mouse.usButtonFlags & (RI_MOUSE_LEFT_BUTTON_DOWN | RI_MOUSE_LEFT_BUTTON_UP)) &&
        !explorerDrop.Tracking() && (!nativeDesktopMouseDown || nativeDesktopMouseMoved)) return;
    POINT point{};
    if (!GetPhysicalCursorPos(&point)) return;
    if (!exitInProgress && !displayTopologyDirty && topologyReady &&
        (explorerDrop.Tracking() || (mouse.usButtonFlags & RI_MOUSE_LEFT_BUTTON_DOWN))) {
        explorerDrop.Observe(hwnd, watchedDesktopIconWindow, mouse, point, widgetHost.Roots());
        if (slowLayerTimer && explorerDrop.Tracking()) {
            slowLayerTimer = false;
            SetTimer(hwnd, DESKTOP_LAYER_TIMER_ID, 150, nullptr);
        }
    }
    if (mouse.usButtonFlags & RI_MOUSE_LEFT_BUTTON_DOWN) {
        const HWND target = WindowFromPoint(point);
        nativeDesktopMouseDown = watchedDesktopIconWindow &&
            (target == watchedDesktopIconWindow || IsChild(watchedDesktopIconWindow, target));
        nativeDesktopMouseMoved = false;
        if (nativeDesktopMouseDown) {
            nativeDesktopMouseStart = point;
            nativeDesktopDragTopology = displayTopologySignature;
        }
    }
    if (nativeDesktopMouseDown &&
        (std::abs(point.x - nativeDesktopMouseStart.x) >= DRAG_START_THRESHOLD ||
         std::abs(point.y - nativeDesktopMouseStart.y) >= DRAG_START_THRESHOLD)) {
        nativeDesktopMouseMoved = true;
    }
    if (mouse.usButtonFlags & RI_MOUSE_LEFT_BUTTON_UP) {
        if (nativeDesktopMouseDown && nativeDesktopMouseMoved) {
            desktopDragQuietUntil = GetTickCount64() + 750;
            nativeDesktopCapturePending = true;
            nativeDesktopCaptureAttempts = 0;
            // Explorer commits its item coordinates after mouse-up. Persist
            // those actual positions promptly, before a subsequent power-off.
            SetTimer(hwnd, NATIVE_DESKTOP_CAPTURE_TIMER_ID, 100, nullptr);
        }
        nativeDesktopMouseDown = false;
        nativeDesktopMouseMoved = false;
    }
}

void DesktopOverlayWindow::CaptureNativeDesktopDrop() {
    KillTimer(hwnd, NATIVE_DESKTOP_CAPTURE_TIMER_ID);
    if (!nativeDesktopCapturePending) return;
    if (nativeDesktopMouseDown || (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0 ||
        interactionState != FenceInteractionState::None || displayTopologyDirty) {
        SetTimer(hwnd, NATIVE_DESKTOP_CAPTURE_TIMER_ID, 100, nullptr);
        return;
    }
    nativeDesktopCapturePending = false;
    const auto topology = MonitorService::CaptureTopology();
    // A projected position after unplugging a monitor is not a user drop.
    if (!desktopIconLayoutService || topology.signature.empty() ||
        topology.signature != nativeDesktopDragTopology ||
        topology.signature != displayTopologySignature) return;
    const auto paths = DesktopShellService::GetSelectedDesktopPaths();
    bool retry = paths.empty();
    for (const auto& path : paths) {
        POINT point{};
        if (DesktopShellService::IsPathSuppressedOnDesktop(path)) continue;
        if (!DesktopShellService::GetPathPositionOnDesktop(path, point) ||
            !desktopIconLayoutService->RecordUserPlacement(topology, path, point)) {
            retry = true;
        }
    }
    if (retry && ++nativeDesktopCaptureAttempts < 6) {
        nativeDesktopCapturePending = true;
        SetTimer(hwnd, NATIVE_DESKTOP_CAPTURE_TIMER_ID, 100, nullptr);
    }
}

void DesktopOverlayWindow::ScheduleDisplayTopologyRefresh(bool forceRecovery) {
    // A reconnect produces a burst of display/device/settings notifications.
    // Treat them as a hint to sample the topology later; do not cancel an
    // active drag here.  The old implementation reset the fence geometry on
    // the first notification, which caused the visible flash/jump after a
    // second monitor was turned back on.
    ++topologyRefreshSerial;
    displayTopologyRefreshPending = true;
    displayRecoveryPending = displayRecoveryPending || forceRecovery;
    ArmDisplayTopologyRefreshTimer();
}

void DesktopOverlayWindow::RefreshDisplayTopology() {
    if (!hwnd || !fenceManager) return;
    KillTimer(hwnd, DISPLAY_TOPOLOGY_TIMER_ID);

    // QueryDisplayConfig and monitor enumeration can block on the UI thread
    // while Windows is rebuilding a USB-C display path.  Never perform that
    // work in the middle of a pointer interaction; the active drag keeps its
    // immutable interactionTopology snapshot and the topology transaction is
    // committed after the button is released.
    const bool pointerInteraction =
        nativeDesktopMouseDown || nativeDesktopCapturePending ||
        moveContext.active || resizeContext.active ||
        interactionState == FenceInteractionState::PressedTitleBar ||
        interactionState == FenceInteractionState::MovingFence ||
        interactionState == FenceInteractionState::PressedItem ||
        interactionState == FenceInteractionState::DraggingItem ||
        interactionState == FenceInteractionState::ResizingFence;
    if (pointerInteraction) {
        displayTopologyRefreshPending = true;
        ArmDisplayTopologyRefreshTimer();
        return;
    }

    const auto topology = MonitorService::CaptureTopology();
    if (topology.signature.empty()) {
        topologyCandidate = {};
        topologyCandidateSamples = 0;
        topologyReady = false;
        ArmDisplayTopologyRefreshTimer();
        return;
    }
    if (topology.signature == displayTopologySignature) {
        // Notifications such as WM_SETTINGCHANGE and power broadcasts are
        // often unrelated to the monitor layout.  A stable signature normally
        // means there is nothing to re-layout.  A power-cycle is different:
        // Windows can tear down and recreate the DWM/D2D path while returning
        // the exact same monitor signature, so force one compositor recovery
        // transaction for explicit display/device notifications.
        topologyCandidate = {};
        topologyCandidateSamples = 0;
        if (displayRecoveryPending) {
            const RECT virtualScreen = topology.virtualScreen;
            const int newWidth = virtualScreen.right - virtualScreen.left;
            const int newHeight = virtualScreen.bottom - virtualScreen.top;
            if (newWidth <= 0 || newHeight <= 0) {
                topologyReady = false;
                ArmDisplayTopologyRefreshTimer();
                return;
            }

            // Render publishes a complete replacement at the content bounds.
            // Never grow the HWND to desktop size between two valid frames.
            displayTopologyDirty = true;
            ResetRenderResources();
            PlaceInDesktopLayer();

            forceFullRedraw = true;
            backbufferHasCompleteFrame = false;
            completeFrameGeneration = 0;
            previousInteractiveDirtyValid = false;
            topologyReady = false;
            topologyFramePending = true;
            topologyFrameSerial = topologyRefreshSerial;
            // Rebuild the compositor only. Replaying old icon or fence anchors
            // on a duplicate broadcast can undo a just-completed user drag.
            currentSnapLines.clear();
            displayTopologySnapshot = topology;
            displayRecoveryPending = false;
            displayTopologyDirty = false;
            displayTopologyRefreshPending = true;
            UpdateBlackHoleBackgroundSize();
            RequestRedraw();
            return;
        }

        // No explicit display recovery is pending. This is an unrelated
        // settings/layout notification, so do not repaint or invalidate the
        // interactive frame.
        displayTopologyDirty = false;
        displayTopologyRefreshPending = false;
        topologyReady = backbufferHasCompleteFrame &&
            !forceFullRedraw &&
            completeFrameGeneration == backbufferGeneration;
        return;
    }

    // A Type-C reconnect commonly reports several intermediate layouts
    // (offline, fallback mode, final mode).  Do not commit the first changed
    // sample. Require the same candidate topology three times; the timer is
    // re-armed after every sample, so a new notification naturally postpones
    // the next sample and acts as a quiet-period debounce.
    if (topologyCandidate.signature != topology.signature) {
        topologyCandidate = topology;
        topologyCandidateSamples = 1;
    } else {
        ++topologyCandidateSamples;
    }
    if (topologyCandidateSamples < DISPLAY_TOPOLOGY_STABLE_SAMPLES) {
        ArmDisplayTopologyRefreshTimer();
        return;
    }

    // If a real topology change arrives while the user is moving/resizing a
    // fence or dragging an item, defer the layout transaction until the
    // pointer interaction has finished.  This preserves the in-progress
    // visual state and lets WM_CAPTURECHANGED handle a genuine capture loss
    // (for example, a display being physically removed).
    const RECT virtualScreen = topology.virtualScreen;
    const int newWidth = virtualScreen.right - virtualScreen.left;
    const int newHeight = virtualScreen.bottom - virtualScreen.top;
    if (newWidth <= 0 || newHeight <= 0) {
        ArmDisplayTopologyRefreshTimer();
        return;
    }

    // Mark the short, synchronous layout transaction as dirty only after the
    // topology is proven to differ.  This keeps ordinary duplicate broadcasts
    // from blocking input or cancelling a drag.
    displayTopologyDirty = true;
    // Force a fresh D2D target even when the virtual desktop keeps the same
    // size: the display path/DWM surface may have been recreated underneath.
    ResetRenderResources();
    // Wait for ApplyDisplayTopology before calculating the new surface.
    PlaceInDesktopLayer();
    // Even when the virtual rectangle keeps the same size, monitor work areas
    // or DPI may have changed. The existing local DIB is not a valid complete
    // frame for the new topology.
    forceFullRedraw = true;
    backbufferHasCompleteFrame = false;
    completeFrameGeneration = 0;
    previousInteractiveDirtyValid = false;
    topologyReady = false;
    // A reconnect can replace the CCD target path while keeping the same
    // physical work area.  FenceManager may recover those fences by geometry
    // and update their persisted monitor identity; save that migration once
    // the topology has been stable so the next reconnect starts with the new
    // identity instead of being treated as an offline fence again.
    const bool fenceTopologyChanged = fenceManager->ApplyDisplayTopology(topology);
    if (fenceTopologyChanged) fenceManager->SaveConfig();
    ++topologyGeneration;
    topologyFramePending = true;
    topologyFrameSerial = topologyRefreshSerial;
    currentSnapLines.clear();
    displayTopologySignature = topology.signature;
    displayTopologySnapshot = topology;
    displayRecoveryPending = false;
    topologyCandidate = {};
    topologyCandidateSamples = 0;
    displayTopologyDirty = false;
    RestoreDesktopIconsAfterTopology(topology);
    UpdateBlackHoleBackgroundSize();
    RequestRedraw();
}

// ===== 窗口过程 =====

LRESULT CALLBACK DesktopOverlayWindow::StaticWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    DesktopOverlayWindow* self = nullptr;
    if (msg == WM_CREATE) {
        auto* cs = (CREATESTRUCT*)lp;
        self = (DesktopOverlayWindow*)cs->lpCreateParams;
        SetWindowLongPtr(hwnd, GWLP_USERDATA, (LONG_PTR)self);
    } else {
        self = (DesktopOverlayWindow*)GetWindowLongPtr(hwnd, GWLP_USERDATA);
    }
    if (self) return self->WndProc(msg, wp, lp);
    return DefWindowProc(hwnd, msg, wp, lp);
}

LRESULT DesktopOverlayWindow::WndProc(UINT msg, WPARAM wp, LPARAM lp) {
    static const UINT taskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
    if (taskbarCreated && msg == taskbarCreated && !exitInProgress && nid.hWnd) {
        CreateTrayIcon(GetModuleHandleW(nullptr));
        return 0;
    }
    switch (msg) {
    case WM_INPUT: {
        RAWINPUT input{};
        UINT bytes = sizeof(input);
        const UINT received = GetRawInputData(reinterpret_cast<HRAWINPUT>(lp),
            RID_INPUT, &input, &bytes, sizeof(RAWINPUTHEADER));
        if (received != static_cast<UINT>(-1) && input.header.dwType == RIM_TYPEMOUSE) {
            ObserveNativeDesktopMouse(input.data.mouse);
        }
        return DefWindowProc(hwnd, msg, wp, lp);
    }
    case WM_PAINT: {
        PAINTSTRUCT ps;
        BeginPaint(hwnd, &ps);
        Render();
        EndPaint(hwnd, &ps);
        return 0;
    }

    case WM_ERASEBKGND:
        return 1;

    case WM_MOUSEACTIVATE:
        // A desktop overlay must never become the foreground application just
        // because a fence or one of its items was clicked.
        return MA_NOACTIVATE;

    case WM_NCHITTEST: {
        POINT pt{};
        if (!TryGetOverlayPointer(hwnd, pt)) return HTTRANSPARENT;
        auto hit = fenceManager->HitTest(pt);

        // The overlay is click-through outside fences, so it will not receive
        // WM_MOUSEMOVE after the pointer reaches the desktop. Cancel pending
        // and visible hints during hit testing before a stale timer can place
        // the previous item name at the desktop cursor position.
        if (!hit.hit) {
            CancelTooltipTimer();
            HideTooltip();
        }

        std::wstring newHover = hit.hit ? hit.fenceId : L"";
        if (newHover != hoverFenceId) {
            if (!hoverFenceId.empty()) fenceManager->ClearItemHover(hoverFenceId);
            hoverFenceId = newHover;
            RequestRedraw();
        }

        if (hit.hit) return HTCLIENT;
        return HTTRANSPARENT;
    }

    case WM_LBUTTONDOWN: {
        POINT pt{};
        if (!TryGetOverlayPointer(hwnd, pt)) return 0;
        // Do not start a new interaction while a display topology is being
        // debounced/applied or while the replacement frame is incomplete.
        // Existing drags continue on their captured snapshot and are
        // reconciled after release; new drags must never mix old and new
        // monitor coordinate spaces.
        if (displayTopologyDirty || displayTopologyRefreshPending ||
            topologyFramePending || !topologyReady ||
            !backbufferHasCompleteFrame ||
            completeFrameGeneration != backbufferGeneration) return 0;

        if (textInputMode != TextInputMode::None) {
            if (IsPointInSearchClearButton(pt)) {
                textInputText.clear();
                textInputCaret = 0;
                if (textInputMode == TextInputMode::Search) {
                    CommitSearchText(L"");
                }
                caretBlinkOn = true;
                RequestRedraw();
                return 0;
            }
            if (!IsPointInTextInput(pt)) {
                ExitTextInputMode(true);
            } else {
                return 0;
            }
        }

        CancelTooltipTimer();
        HideTooltip();

        auto fenceHit = fenceManager->HitTest(pt);
        if (fenceHit.hit && fenceHit.area == FenceHitArea::TitleBar) {
            Fence* fence = fenceManager->GetFenceById(fenceHit.fenceId);
            if (fence) {
                switch (HitTestTitleControl(*fence, pt)) {
                case FenceTitleControl::Collapse: fenceManager->ToggleFenceCollapsed(fence->id); RequestRedraw(); return 0;
                case FenceTitleControl::Lock:
                    fenceManager->ToggleFenceLocked(fence->id);
                    fenceManager->TriggerLockAnimation(fence->id);
                    RequestRedraw();
                    return 0;
                case FenceTitleControl::View: fenceManager->ToggleViewMode(fence->id); RequestRedraw(); return 0;
                case FenceTitleControl::Search:
                    if (fence->searchActive) {
                        fenceManager->ClearFenceSearch(fence->id);
                        RequestRedraw();
                    } else {
                        EnterTextInputMode(TextInputMode::Search, fence->id);
                    }
                    return 0;
                case FenceTitleControl::Menu: ShowFenceMenu(fence->id, pt); return 0;
                default: break;
                }
            }
        }

        if (fenceHit.hit) {
            Fence* fence = fenceManager->GetFenceById(fenceHit.fenceId);
            if (fence && !fence->locked) {
                if (!(fence->searchActive && PtInRect(&GetSearchInputRect(*fence), pt))) {
                    ResizeEdge edge = HitTestResizeEdge(*fence, pt);
                    if (edge != ResizeEdge::None &&
                        HitTestTitleControl(*fence, pt) == FenceTitleControl::None) {
                        StartResize(fenceHit.fenceId, edge, pt);
                        return 0;
                    }
                }
            }
        }

        std::wstring itemFenceId;
        int itemIdx = fenceManager->HitTestItem(pt, itemFenceId);
        if (itemIdx >= 0) {
            BeginPressedItem(itemFenceId, itemIdx, pt);
            return 0;
        }

        auto hit = fenceHit;
        if (!hit.hit) return 0;
        Fence* hitFence = fenceManager->GetFenceById(hit.fenceId);

        // A game card has no visible title bar. Allow dragging its empty
        // card body as a move gesture while keeping OLE file drops targeted
        // at the same content area.
        const bool gameCardMove =
            hit.area == FenceHitArea::Content &&
            hitFence && (hitFence->kind == FenceKind::Game ||
                         hitFence->kind == FenceKind::Clock);
        if (hit.area == FenceHitArea::TitleBar || gameCardMove) {
            Fence* fence = hitFence;
            if (fence && !fence->locked) {
                interactionState = FenceInteractionState::PressedTitleBar;
                snapManager.Clear();
                moveContext.active = true;
                moveContext.hasMoved = false;
                moveContext.fenceId = hit.fenceId;
                moveContext.startMouse = pt;
                moveContext.startRect = fence->rect;
                interactionTopology = displayTopologySnapshot;
                interactionTopologyGeneration = topologyGeneration;
                if (interactionTopology.signature.empty()) {
                    interactionTopology = MonitorService::CaptureTopology();
                }
                activeFenceId = hit.fenceId;
                fenceManager->BringToFront(hit.fenceId);
                SetCapture(hwnd);
                RequestRedraw();
            }
        } else {
            activeFenceId = hit.fenceId;
            RequestRedraw();
        }
        return 0;
    }

    case WM_LBUTTONDBLCLK: {
        POINT pt{};
        if (!TryGetOverlayPointer(hwnd, pt)) return 0;

        std::wstring itemFenceId;
        int itemIdx = fenceManager->HitTestItem(pt, itemFenceId);
        if (itemIdx >= 0) {
            Fence* fence = fenceManager->GetFenceById(itemFenceId);
            if (fence && itemIdx < (int)fence->items.size()) {
                FileService::ShellOpenFile(fence->items[itemIdx].fullPath);
            }
            PlaceInDesktopLayer();
            return 0;
        }

        auto fenceHit = fenceManager->HitTest(pt);
        if (fenceHit.hit && fenceHit.area == FenceHitArea::TitleBar) {
            Fence* fence = fenceManager->GetFenceById(fenceHit.fenceId);
            if (fence && !fence->isMappedFolder &&
                HitTestTitleControl(*fence, pt) == FenceTitleControl::None) {
                EnterTextInputMode(TextInputMode::Rename, fenceHit.fenceId);
                return 0;
            }
        }
        return 0;
    }
    case WM_CONTEXTMENU: {
        if (displayTopologyDirty) return 0;
        if (interactionState == FenceInteractionState::DraggingItem ||
            interactionState == FenceInteractionState::PressedItem ||
            interactionState == FenceInteractionState::MovingFence ||
            interactionState == FenceInteractionState::PressedTitleBar ||
            interactionState == FenceInteractionState::ResizingFence) {
            return 0;
        }

        POINT pt{};
        if (!TryGetOverlayPointer(hwnd, pt)) return 0;

        std::wstring itemFenceId;
        if (fenceManager->HitTestItem(pt, itemFenceId) >= 0) {
            ShowItemContextMenu(pt);
        } else {
            auto hit = fenceManager->HitTest(pt);
            if (hit.hit) ShowFenceMenu(hit.fenceId, pt);
        }
        return 0;
    }

    case WM_MOUSEWHEEL: {
        POINT pt{};
        if (!TryGetOverlayPointer(hwnd, pt)) return 0;
        auto hit = fenceManager->HitTest(pt);
        if (!hit.hit || hit.area != FenceHitArea::Content) return 0;
        Fence* fence = fenceManager->GetFenceById(hit.fenceId);
        if (!fence || fence->collapsed) return 0;

        int wheelDelta = GET_WHEEL_DELTA_WPARAM(wp);
        int steps = wheelDelta / WHEEL_DELTA;
        if (steps == 0 && wheelDelta != 0) steps = wheelDelta > 0 ? 1 : -1;
        const int pageStep = fence->viewMode == FenceViewMode::List
            ? GridLayoutService::LIST_ROW_HEIGHT * 3
            : GridLayoutService::GetIconItemHeight(fence->rect) +
              GridLayoutService::ITEM_SPACING;
        if (fenceManager->ScrollFence(fence->id, -steps * pageStep)) {
            fenceManager->SetItemHover(pt);
            RequestRedraw();
        }
        return 0;
    }

    case WM_MOUSELEAVE:
        trackingMouseLeave = false;
        if (interactionState == FenceInteractionState::None) {
            CancelTooltipTimer();
            HideTooltip();
            if (!hoverFenceId.empty()) {
                fenceManager->ClearItemHover(hoverFenceId);
                hoverFenceId.clear();
                RequestRedraw();
            }
        }
        return 0;

    case WM_MOUSEMOVE: {
        if (!trackingMouseLeave) {
            TRACKMOUSEEVENT track{sizeof(track), TME_LEAVE, hwnd, 0};
            trackingMouseLeave = TrackMouseEvent(&track) != FALSE;
        }
        POINT pt{};
        if (!TryGetOverlayPointer(hwnd, pt)) return 0;

        if (interactionState == FenceInteractionState::ResizingFence) {
            UpdateResize(pt);
            return 0;
        }

        if (interactionState == FenceInteractionState::PressedItem) {
            UpdatePressedItem(pt);
            return 0;
        }

        if (interactionState == FenceInteractionState::DraggingItem) {
            UpdateDraggingItem(pt);
            return 0;
        }

        if (interactionState == FenceInteractionState::PressedTitleBar) {
            int dx = pt.x - moveContext.startMouse.x;
            int dy = pt.y - moveContext.startMouse.y;
            if (std::abs(dx) >= DRAG_START_THRESHOLD ||
                std::abs(dy) >= DRAG_START_THRESHOLD) {
                interactionState = FenceInteractionState::MovingFence;
                moveContext.hasMoved = true;
            }
        }

        if (interactionState == FenceInteractionState::MovingFence) {
            UpdateMovingFence(pt);
            return 0;
        }

        auto hit = fenceManager->HitTest(pt);
        std::wstring newHover = hit.hit ? hit.fenceId : L"";
        if (newHover != hoverFenceId) {
            hoverFenceId = newHover;
            RequestRedraw();
        }

        std::wstring itemFenceId;
        int itemIdx = fenceManager->HitTestItem(pt, itemFenceId);
        if (itemIdx >= 0) {
            const auto* item = fenceManager->GetItem(itemFenceId, itemIdx);
            if (item && !item->hovered) {
                fenceManager->SetItemHover(pt);
                RequestRedraw();
            }

            if (!tooltipTimerActive || tooltipFenceId != itemFenceId || tooltipItemIndex != itemIdx) {
                StartTooltipTimer(itemFenceId, itemIdx);
            }
        } else {
            bool hadHover = false;
            for (const auto& f : fenceManager->GetAllFencesRef()) {
                for (const auto& item : f.items) {
                    if (item.hovered) { hadHover = true; break; }
                }
                if (hadHover) break;
            }
            if (hadHover) {
                fenceManager->SetItemHover(pt);
                RequestRedraw();
            }
            CancelTooltipTimer();
            HideTooltip();
        }
        return 0;
    }

    case WM_LBUTTONUP: {
        if (displayTopologyDirty || (displayTopologyRefreshPending &&
            interactionState != FenceInteractionState::None &&
            MonitorService::CaptureTopology().signature != displayTopologySignature)) {
            CancelInteractionsForTopology();
            return 0;
        }
        POINT pt{};
        if (!TryGetOverlayPointer(hwnd, pt)) {
            CancelMove();
            CancelItemDrag();
            if (interactionState == FenceInteractionState::ResizingFence) EndResize();
            return 0;
        }

        if (interactionState == FenceInteractionState::ResizingFence) {
            UpdateResize(pt);
            EndResize();
            return 0;
        }

        if (interactionState == FenceInteractionState::DraggingItem) {
            EndDraggingItem(pt);
            return 0;
        }

        if (interactionState == FenceInteractionState::PressedItem) {
            EndPressedItemWithoutDrag(pt);
            return 0;
        }

        if (interactionState == FenceInteractionState::MovingFence ||
            interactionState == FenceInteractionState::PressedTitleBar) {

            if (interactionState == FenceInteractionState::MovingFence) UpdateMovingFence(pt);
            bool shouldSave = moveContext.hasMoved;
            const std::wstring movedFenceId = moveContext.fenceId;
            const auto placementTopology = interactionTopology;
            const auto* topology = placementTopology.signature.empty()
                ? nullptr : &placementTopology;

            currentSnapLines.clear();
            interactionState = FenceInteractionState::None;
            moveContext = {};
            interactionTopology = {};
            interactionTopologyGeneration = 0;

            if (GetCapture() == hwnd) ReleaseCapture();

            if (shouldSave) {
                fenceManager->LayoutFenceItems(movedFenceId);
                fenceManager->CommitFencePlacement(movedFenceId, topology);
                fenceManager->SaveConfig();
            }

            RequestRedraw();
        }
        return 0;
    }

    case WM_CHAR: {
        if (textInputMode != TextInputMode::None) {
            HandleCharInput((wchar_t)wp);
            return 0;
        }
        break;
    }

    case WM_KEYDOWN: {
        if (textInputMode != TextInputMode::None) {
            HandleKeyDownInput(wp);
            return 0;
        }
        break;
    }

    case WM_DROPFILES: {
        OnDropFiles(reinterpret_cast<HDROP>(wp));
        return 0;
    }

    case WM_COPYDATA: {
        auto* data = reinterpret_cast<COPYDATASTRUCT*>(lp);
        if (!data || data->dwData != 1 || !data->lpData || data->cbData < sizeof(wchar_t)) {
            return FALSE;
        }
        std::wstring command;
        if (!AppCommand::DecodeForwardedCommand(data->lpData, data->cbData, command)) return FALSE;
        if (_wcsicmp(command.c_str(), AppCommand::Show) == 0) {
            PostMessageW(hwnd, WM_DESKTODO_ASYNC_SHOW, 0, 0);
            return TRUE;
        }
        if (_wcsicmp(command.c_str(), AppCommand::Settings) == 0) {
            PostMessageW(hwnd, WM_DESKTODO_ASYNC_SETTINGS, 0, 0);
            return TRUE;
        }
        ExecuteCommand(command);
        return TRUE;
    }

    case WM_DESKTODO_ASYNC_SHOW:
        ExecuteCommand(AppCommand::Show);
        return 0;

    case WM_DESKTODO_ASYNC_SETTINGS:
        ExecuteCommand(AppCommand::Settings);
        return 0;

    case WM_DESKTODO_DESKTOP_VIEW_EVENT:
        // A single drop may emit several Shell events. Coalesce them before
        // inspecting the view, including events posted during COM calls.
        desktopEventQueued = false;
        desktopViewDirty = true;
        ScheduleDesktopReconcile();
        return 0;

    case WM_SYSCOMMAND:
        if ((wp & 0xfff0) == SC_MINIMIZE && !exitInProgress) return 0;
        break;
    case WM_TIMER: {
        if (wp == DESKTOP_LAYER_TIMER_ID) {
            if (!exitInProgress) widgetHost.ResumeIfRequested(hwnd);
            // Leave the registered target alive through OLE's final Drop
            // callback. The timer also handles an interrupted mouse-up.
            if (displayTopologyDirty) explorerDrop.Reset();
            else explorerDrop.Tick(hwnd, watchedDesktopIconWindow);
            const bool toolWindows = !fenceManager->GetAllFencesRef().empty();
            const bool repair = !exitInProgress && toolWindows && !displayTopologyDirty &&
                desktopLayer.Bound() && desktopLayer.NeedsObservation(hwnd, widgetHost.ProcessId());
            if (repair) PlaceInDesktopLayer();
            const bool idle = !repair && !explorerDrop.Tracking() && !displayTopologyDirty &&
                (!toolWindows || (topologyReady && GetForegroundWindow() != desktopLayer.Host()));
            if (idle != slowLayerTimer) {
                slowLayerTimer = idle;
                SetTimer(hwnd, DESKTOP_LAYER_TIMER_ID, idle ? (toolWindows ? 350 : 650) : 150, nullptr);
            }
        } else if (wp == NATIVE_DESKTOP_CAPTURE_TIMER_ID) {
            CaptureNativeDesktopDrop();
        } else if (wp == FILE_MOVE_TIMER_ID) {
            ProcessFileMoves();
        } else if (wp == TOOLTIP_TIMER_ID) {
            const std::wstring pendingFenceId = tooltipFenceId;
            const int pendingItemIndex = tooltipItemIndex;
            CancelTooltipTimer();
            if (pendingItemIndex >= 0 && !pendingFenceId.empty()) {
                ShowItemTooltip(pendingFenceId, pendingItemIndex);
            }
        } else if (wp == TOOLTIP_GUARD_TIMER_ID) {
            if (!tooltipService || !tooltipService->IsVisible()) {
                HideTooltip();
            } else {
                POINT pt{};
                std::wstring currentFenceId;
                const int currentItemIndex = GetPhysicalCursorPos(&pt)
                    ? fenceManager->HitTestItem(pt, currentFenceId)
                    : -1;
                if (currentItemIndex != visibleTooltipItemIndex ||
                    currentFenceId != visibleTooltipFenceId) {
                    HideTooltip();
                }
            }
        } else if (wp == CARET_TIMER_ID) {
            UpdateCaretBlink();
        } else if (wp == ANIM_TIMER_ID) {
            if (!HasActiveAnimation()) {
                KillTimer(hwnd, ANIM_TIMER_ID);
            }
            RequestRedraw();
        } else if (wp == INTERACTIVE_REDRAW_TIMER_ID) {
            KillTimer(hwnd, INTERACTIVE_REDRAW_TIMER_ID);
            interactiveRedrawTimerArmed = false;
            if (interactiveRedrawPending) {
                interactiveRedrawPending = false;
                InvalidateRect(hwnd, nullptr, FALSE);
            }
        } else if (wp == DESKTOP_RECONCILE_TIMER_ID) {
            KillTimer(hwnd, DESKTOP_RECONCILE_TIMER_ID);
            desktopReconcileScheduled = false;
            // Visibility is independent from layout capture. If Explorer
            // re-enumerates children after a drop, hide only leaked members
            // promptly instead of waiting through the layout quiet period.
            if (!exitInProgress && !displayTopologyDirty && !dragContext.active &&
                interactionState == FenceInteractionState::None && !fileMoveCompletionActive &&
                !(GetAsyncKeyState(VK_LBUTTON) & 0x8000)) {
                DesktopShellService::ReconcileSuppressedDesktopPaths();
            } else if (!exitInProgress) {
                desktopReconcileScheduled = SetTimer(hwnd, DESKTOP_RECONCILE_TIMER_ID, 100, nullptr) != 0;
            }
        } else if (wp == LOGICAL_ICON_SYNC_TIMER_ID) {
            // A lost raw button-up (for example during device removal) must
            // not permanently block topology recovery and queued file moves.
            if (nativeDesktopMouseDown && !(GetAsyncKeyState(VK_LBUTTON) & 0x8000)) {
                nativeDesktopMouseDown = false;
                nativeDesktopMouseMoved = false;
            }
            // Shell enumeration and icon snapshots can block briefly. Never
            // run them in the middle of a pointer-driven move/resize/drag.
            if (DesktopSyncAllowed()) {
                if (auto* cache = fenceManager->GetIconCache()) {
                    if (cache->DrainCompletedIcons()) {
                        forceFullRedraw = true;
                        RequestRedraw();
                    }
                }
                const ULONGLONG now = GetTickCount64();
                if (!desktopViewEventHook || !desktopLayer.Bound() ||
                    !IsWindow(watchedDesktopIconWindow) || now - lastDesktopCheck >= 10000) {
                    EnsureDesktopViewEventHook();
                    lastDesktopCheck = now;
                    DesktopShellService::ReconcileSuppressedDesktopPaths();
                }
                if (now - lastDesktopLayoutSyncTick >=
                    DESKTOP_LAYOUT_SYNC_MS) {
                    lastDesktopLayoutSyncTick = now;
                    // Display notifications handle normal hotplug immediately.
                    // Bound the fallback enumeration when layout is quiescent.
                    const bool checkTopology = now - lastTopologyProbe >= 10000;
                    if (checkTopology) lastTopologyProbe = now;
                    if (checkTopology) {
                        const auto topology = MonitorService::CaptureTopology();
                        if (topology.signature.empty() || topology.signature != displayTopologySignature)
                            ScheduleDisplayTopologyRefresh();
                        else
                            SyncStableDesktopIconLayout(topology);
                    } else if (displayTopologySnapshot.signature.empty() ||
                               displayTopologySnapshot.signature != displayTopologySignature) {
                        ScheduleDisplayTopologyRefresh();
                    } else {
                        SyncStableDesktopIconLayout(displayTopologySnapshot);
                    }
                }
            }
        } else if (wp == SHOW_INSTANCE_TIMER_ID) {
            if (showRunningInstanceEvent &&
                WaitForSingleObject(showRunningInstanceEvent, 0) ==
                WAIT_OBJECT_0) {
                ExecuteCommand(AppCommand::Show);
            }
        } else if (wp == SURFACE_RETRY_TIMER_ID) {
            KillTimer(hwnd, SURFACE_RETRY_TIMER_ID);
            RequestRedraw();
        } else if (wp == CLOCK_TIMER_ID) {
            if (!fenceManager->IsAllVisible() || displayTopologyDirty ||
                interactionState != FenceInteractionState::None || GetUpdateRect(hwnd, nullptr, FALSE)) return 0;
            for (const auto& fence : fenceManager->GetAllFencesRef()) {
                if (fence.kind == FenceKind::Clock && fence.monitorOnline) {
                    clockOnlyFrame = true;
                    InvalidateRect(hwnd, nullptr, FALSE);
                    break;
                }
            }
        } else if (wp == DISPLAY_TOPOLOGY_TIMER_ID) {
            RefreshDisplayTopology();
        } else if (wp == CAPTURE_START_TIMER_ID) {
            KillTimer(hwnd, CAPTURE_START_TIMER_ID);
            GdiFlush();
            DwmFlush();
            SetCursor(LoadCursorW(nullptr, IDC_CROSS));
            if (screenshotTool) screenshotTool->StartCapture(directTranslationCapture);
        }
        return 0;
    }

    case WM_SETCURSOR: {
        if (LOWORD(lp) == HTCLIENT) {
            POINT pt{};
            if (!TryGetOverlayPointer(hwnd, pt)) return FALSE;
            auto hit = fenceManager->HitTest(pt);
            if (hit.hit) {
                Fence* f = fenceManager->GetFenceById(hit.fenceId);
                if (f) {
                    if (!f->locked && HitTestTitleControl(*f, pt) == FenceTitleControl::None) {
                        ResizeEdge edge = HitTestResizeEdge(*f, pt);
                        if (edge != ResizeEdge::None) {
                            bool hasH = HasResizeEdge(edge, ResizeEdge::Left) || HasResizeEdge(edge, ResizeEdge::Right);
                            bool hasV = HasResizeEdge(edge, ResizeEdge::Top) || HasResizeEdge(edge, ResizeEdge::Bottom);
                            if (hasH && hasV) {
                                if ((HasResizeEdge(edge, ResizeEdge::Left) && HasResizeEdge(edge, ResizeEdge::Top)) ||
                                    (HasResizeEdge(edge, ResizeEdge::Right) && HasResizeEdge(edge, ResizeEdge::Bottom))) {
                                    SetCursor(LoadCursor(nullptr, IDC_SIZENWSE));
                                } else {
                                    SetCursor(LoadCursor(nullptr, IDC_SIZENESW));
                                }
                            } else if (hasH) {
                                SetCursor(LoadCursor(nullptr, IDC_SIZEWE));
                            } else if (hasV) {
                                SetCursor(LoadCursor(nullptr, IDC_SIZENS));
                            }
                            return TRUE;
                        }
                    }
                    if ((hit.area == FenceHitArea::TitleBar ||
                         (hit.area == FenceHitArea::Content &&
                         (f->kind == FenceKind::Game ||
                          f->kind == FenceKind::Clock))) && !f->locked) {
                        if (HitTestTitleControl(*f, pt) == FenceTitleControl::None) {
                            SetCursor(LoadCursor(nullptr, IDC_SIZEALL));
                            return TRUE;
                        }
                    }
                }
            }
            SetCursor(LoadCursor(nullptr, IDC_ARROW));
            return TRUE;
        }
        break;
    }
    case WM_CAPTURECHANGED:
        // A display reconnect can transiently revoke mouse capture.  If the
        // button is still down, keep the in-progress placement alive and
        // reacquire capture instead of snapping the fence back to its start
        // rectangle.  A real button release still follows the normal cancel
        // path below.
        if (displayRecoveryPending && displayTopologyRefreshPending &&
            (moveContext.active || resizeContext.active ||
             interactionState == FenceInteractionState::PressedTitleBar ||
             interactionState == FenceInteractionState::MovingFence ||
             interactionState == FenceInteractionState::ResizingFence) &&
            (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0) {
            SetCapture(hwnd);
            return 0;
        }
        CancelMove();
        CancelItemDrag();
        // Capture loss is cancellation, never an affirmative placement commit.
        // In particular, display removal often causes this before the debounced
        // WM_DISPLAYCHANGE reconciliation has completed.
        if (interactionState == FenceInteractionState::ResizingFence) {
            CancelResize();
        }
        return 0;

    case WM_CANCELMODE:
        CancelMove();
        CancelItemDrag();
        // Capture loss is cancellation, never an affirmative placement commit.
        // In particular, display removal often causes this before the debounced
        // WM_DISPLAYCHANGE reconciliation has completed.
        if (interactionState == FenceInteractionState::ResizingFence) {
            CancelResize();
        }
        return 0;

    case WM_DPICHANGED:
        if (changingSurfaceBounds) return 0;
        [[fallthrough]];
    case WM_DISPLAYCHANGE:
        ScheduleDisplayTopologyRefresh(true);
        return 0;

    case WM_DEVICECHANGE:
        switch (wp) {
        case DBT_DEVNODES_CHANGED:
        case DBT_CONFIGCHANGED:
        case DBT_DEVICEARRIVAL:
        case DBT_DEVICEREMOVECOMPLETE:
            ScheduleDisplayTopologyRefresh();
            break;
        default:
            break;
        }
        return TRUE;

    case WM_SETTINGCHANGE:
        // Keep this as a cheap topology hint.  RefreshDisplayTopology() will
        // discard it without painting when the monitor signature is unchanged.
        ScheduleDisplayTopologyRefresh();
        return 0;

    case WM_POWERBROADCAST:
        if (wp == PBT_APMRESUMEAUTOMATIC ||
            wp == PBT_APMRESUMESUSPEND ||
            wp == PBT_APMRESUMECRITICAL) {
            ScheduleDisplayTopologyRefresh(true);
        }
        return TRUE;

    case WM_TRAY_ICON:
        if (lp == WM_LBUTTONUP) {
            widgetHost.Send(hwnd, 28);
        } else if (lp == WM_RBUTTONUP || lp == WM_CONTEXTMENU) {
            ShowTrayMenu();
        }
        return 0;

    case WM_DESKTODO_SHOW_POMODORO:
        if (pomodoroWidget) pomodoroWidget->ShowOrCreate();
        return 0;

    case WM_DESKTODO_SHOW_TODO:
        if (todoWidget) todoWidget->ShowOrCreate();
        return 0;

    case WM_DESKTODO_NEW_GAME_FENCE:
        ExecuteCommand(AppCommand::NewGameFence);
        return 0;

    case WM_DESKTODO_UNDO_ORGANIZE:
        UndoOrganization();
        return 0;
    case WM_DESKTODO_PREVIEW_ORGANIZE:
        OrganizeDesktop(true);
        return 0;
    case WM_DESKTODO_STORAGE:
        widgetHost.Send(hwnd, 15);
        return 0;
    case WidgetHost::StateChanged:
        widgetHost.ReadState(static_cast<DWORD>(wp));
        return 0;
    case WidgetHost::ApplyLayout:
        if (!widgetHost.Owns(static_cast<DWORD>(wp)) || exitInProgress || !pendingFileMoves.empty() ||
            displayTopologyDirty || !fenceManager->RestoreLayout(WidgetHost::NativeLayoutPath())) return 0;
        RequestRedraw();
        return 1;
    case WidgetHost::Relaunch:
        widgetHost.RequestRestart(static_cast<DWORD>(wp));
        return 0;
    case WM_DESKTODO_NEW_CLOCK_FENCE:
        ExecuteCommand(AppCommand::NewClockFence);
        return 0;

    case WM_DESKTODO_TOGGLE_BLACK_HOLE_BG:
        ToggleBlackHoleBackground();
        return 0;
    case WM_DESKTODO_APPLY_BLACK_HOLE_SETTINGS:
        SetBlackHoleBackgroundEnabled(false);
        SetBlackHoleBackgroundEnabled(true);
        return 0;

    case WM_DESKTODO_START_CAPTURE:
        StartScreenshotCaptureSoon();
        return 0;

    case WM_DESKTODO_RELOAD_SCREENSHOT_HOTKEY:
        return ReloadScreenshotHotkey() ? 1 : 0;

    case WM_DESKTODO_SHOW_LAN_TRANSFER:
        if (lanTransferWidget) lanTransferWidget->ShowOrCreate();
        return 0;

    case WM_COMMAND: {
        if (widgetHost.Dispatch(hwnd, LOWORD(wp))) return 0;
        switch (LOWORD(wp)) {
        case 1001: RequestExit(); break;
        case 3001: ExecuteCommand(AppCommand::Refresh); break;
        case 3020: ShowSettingsDialog(); break;
        case 3021: PostMessageW(hwnd, WM_DESKTODO_SHOW_POMODORO, 0, 0); break;
        case 3022: PostMessageW(hwnd, WM_DESKTODO_SHOW_TODO, 0, 0); break;
        case 3023: ExecuteCommand(AppCommand::NewClockFence); break;
        case 3024:
        case 3025:
            for (auto& f : fenceManager->GetAllFencesRef()) f.locked = LOWORD(wp) == 3024;
            fenceManager->SaveConfig();
            RequestRedraw();
            break;
        case 3002: ExecuteCommand(AppCommand::NewFence); break;
        case 3013: ExecuteCommand(AppCommand::NewGameFence); break;
        case 3003: ExecuteCommand(AppCommand::AutoOrganize); break;
        case 3014: OrganizeDesktop(true); break;
        case 3017: ExecuteCommand(AppCommand::MapFolder); break;
        case 3018: PostMessageW(hwnd, WM_DESKTODO_STORAGE, 0, 0); break;
        case 3015: UndoOrganization(); break;
        case 3004: ExecuteCommand(AppCommand::ToggleVisibility); break;
        case 3005: ExecuteCommand(AppCommand::ToggleLock); break;
        case 3006: ExecuteCommand(AppCommand::Settings); break;
        case 3010: StartScreenshotCaptureSoon(false, true); break;
        case 3016: {
            if (MessageBoxW(hwnd, L"将每块屏幕上的桌面文件和快捷方式按列排齐？格子和系统图标保持原位。",
                    L"分屏排齐", MB_YESNO | MB_DEFBUTTON2) != IDYES) break;
            auto occupied = widgetHost.Occupied();
            for (const auto& fence : fenceManager->GetAllFencesRef())
                if (fence.monitorOnline) occupied.push_back(fence.rect);
            if (!CanOrganize() || !desktopIconLayoutService ||
                !desktopIconLayoutService->Compact(displayTopologySnapshot, CollectLogicalMemberPaths(), occupied))
                MessageBoxW(hwnd, L"无法排齐，请检查桌面是否启用自动排列、屏幕是否稳定或空位是否足够。", L"桌面图标", MB_ICONWARNING);
            break;
        }
        case 3012: ExecuteCommand(AppCommand::LanTransfer); break;
        case 3008: ExecuteCommand(AppCommand::BackupLayout); break;
        case 3009: ExecuteCommand(AppCommand::RestoreLayout); break;
        case 3011: ExecuteCommand(AppCommand::ToggleBlackHoleBg); break;
        case 3007: RequestExit(); break;
        }
        return 0;
    }

    case WM_HOTKEY:
        if (wp == 1001) RequestExit();
        if (wp == 1002) ExecuteCommand(AppCommand::Refresh);
        if (wp == 1003) ExecuteCommand(AppCommand::NewFence);
        if (wp == 1004) ExecuteCommand(AppCommand::ToggleLock);
        if (wp == 1005) StartScreenshotCaptureSoon();
        if (wp == 1006 && !TranslationWindow::HandleQuickHotkey()) StartScreenshotCaptureSoon(true);
        return 0;

    case WM_CLOSE:
        RequestExit();
        return 0;

    case WM_DESTROY:
        if (showInstanceWait) {
            UnregisterWaitEx(showInstanceWait, INVALID_HANDLE_VALUE);
            showInstanceWait = nullptr;
        }
        PostQuitMessage(0);
        return 0;

    default:
        return DefWindowProc(hwnd, msg, wp, lp);
    }
    return DefWindowProc(hwnd, msg, wp, lp);
}
