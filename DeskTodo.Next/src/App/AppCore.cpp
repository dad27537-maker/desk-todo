#include "AppCore.h"
#include "Managers/FenceManager.h"
#include "Window/DesktopOverlayWindow.h"
#include "Services/ShellIntegrationService.h"
#include "Services/DesktopShellService.h"
#include "Services/WidgetHost.h"

AppCore::AppCore() {}
AppCore::~AppCore() {}

bool AppCore::Initialize(HINSTANCE hInst) {
    this->hInst = hInst;
    if (!WidgetHost::Available()) {
        MessageBoxW(nullptr, L"缺少格子界面，请使用完整发行目录并保留 Widgets 子目录。", L"DeskTodo", MB_ICONERROR);
        return false;
    }

    // Recover Explorer if an older build was terminated while its native
    // desktop icon view was temporarily hidden.
    DesktopShellService::RestoreNativeDesktopView();
    DesktopShellService::BeginNativeDesktopUpdate();

    // Always remove legacy desktop context-menu entries before any UI or
    // storage initialization that could fail or return early.
    ShellIntegrationService::EnsureDesktopContextMenu(L"");

    fenceManager = std::make_unique<FenceManager>();
    if (!fenceManager->Initialize(hInst, true)) {
        DesktopShellService::EndNativeDesktopUpdate();
        return false;
    }

    overlayWindow = std::make_unique<DesktopOverlayWindow>(fenceManager.get());
    if (!overlayWindow->Create(hInst)) {
        DesktopShellService::EndNativeDesktopUpdate();
        return false;
    }

    // Commit every path-filter change before allowing Explorer to repaint.
    for (const auto& fence : fenceManager->GetAllFencesRef()) {
        fenceManager->SyncLogicalDesktopPositions(fence.id);
    }
    DesktopShellService::ReconcileSuppressedDesktopPaths();
    DesktopShellService::EndNativeDesktopUpdate();

    // Keep the desktop launcher pointed at the current executable so Windows
    // refreshes the bundled DeskTodo icon after an upgrade.
    wchar_t executablePath[32768]{};
    const DWORD executableLength = GetModuleFileNameW(
        hInst, executablePath, static_cast<DWORD>(std::size(executablePath)));
    if (executableLength > 0 &&
        executableLength < std::size(executablePath)) {
        ShellIntegrationService::EnsureDesktopShortcut(
            std::wstring(executablePath, executableLength));
    }

    return true;
}

void AppCore::ExecuteCommand(const std::wstring& command) {
    if (overlayWindow) overlayWindow->ExecuteCommand(command);
}

void AppCore::Run() {
    MSG msg = {};
    while (GetMessage(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessage(&msg);
    }
}

void AppCore::Shutdown() {
    // WM_QUIT/session teardown can bypass RequestExit's deferred close. Wait
    // for the owned operation before restoring members from the same paths.
    if (overlayWindow) overlayWindow->WaitForFileMoves();
    // 退出前恢复逻辑桌面成员的原生图标显示；真实文件路径保持不变。
    const bool released = overlayWindow && overlayWindow->ReleasedDesktopItems();
    if (fenceManager && !released) {
        fenceManager->ReleaseFenceItemsToDesktop();
    }
    if (overlayWindow) overlayWindow.reset();
    if (fenceManager) {
        fenceManager->SaveConfig();
        fenceManager.reset();
    }
    // RequestExit already restored and refreshed the desktop. Keep the
    // fallback only for WM_QUIT/session shutdown that bypassed that path.
    if (!released) DesktopShellService::RefreshDesktop();
}
