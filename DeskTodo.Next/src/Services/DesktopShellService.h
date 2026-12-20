#pragma once

#include <Windows.h>
#include <string>
#include <utility>
#include <vector>

struct IDropTarget;

enum class ItemContextMenuResult {
    Cancelled,
    ShellCommand,
    BackupLayout,
    RestoreLayout
};

class DesktopShellService {
public:
    static bool PositionPathOnDesktop(const std::wstring& path, POINT physicalScreenPoint,
                                      bool snapToGrid = true);
    // Preserve the exact origin when free, otherwise use a free cell on the same screen.
    static bool RestorePathToDesktopPosition(const std::wstring& path,
                                             POINT physicalScreenPoint);
    // Performs one non-blocking positioning attempt. Topology recovery uses
    // this in small timer-driven batches so Explorer retries never stall the
    // overlay's pointer-message loop.
    static bool TryRestorePathToDesktopPosition(
        const std::wstring& path, POINT physicalScreenPoint);
    // Submit a complete layout in one Shell transaction so occupied cells in
    // the previous layout cannot push an earlier restored icon to another row.
    static bool TryRestoreDesktopPositions(
        const std::vector<std::pair<std::wstring, POINT>>& positions);
    static bool GetPathPositionOnDesktop(const std::wstring& path, POINT& physicalScreenPoint);
    static bool ReadDesktopPositions(std::vector<std::pair<std::wstring, POINT>>& positions);
    static std::vector<std::wstring> GetSelectedDesktopPaths();
    static bool ReadDesktopGrid(POINT& spacing, std::vector<POINT>& occupied, bool forHitTest = false);
    static bool GetDesktopDropTarget(IDropTarget** target);
    static POINT SnapToCell(POINT point, POINT origin, POINT spacing);
    static bool FindFreeCell(RECT work, POINT desired, POINT spacing, int iconSize,
                             const std::vector<POINT>& occupied, POINT& result);
    // Removes/restores only the desktop IShellView representation. The real
    // path and its attributes are never changed.
    static bool SetPathSuppressedOnDesktop(const std::wstring& path, bool suppressed);
    static bool IsPathSuppressedOnDesktop(const std::wstring& path);
    // Replaces the set of ordinary desktop paths whose saved monitor is
    // currently offline. This reason is independent from logical-fence
    // suppression, so reconnecting a monitor cannot expose fence members.
    static bool SetOfflineMonitorDesktopPaths(
        const std::vector<std::wstring>& paths);
    // Rebinds the view-scoped filter once and reconciles queued logical
    // members using exact Shell children only. The real filesystem paths remain
    // untouched and visible in ordinary Explorer folder windows.
    static bool ReconcileSuppressedDesktopPaths();
    // Groups nested logical membership/filter transactions while preserving
    // Explorer's native icon layer. Calls may nest.
    static bool BeginNativeDesktopUpdate();
    static void EndNativeDesktopUpdate();
    static bool RestoreNativeDesktopView();
    // Returns the actual SysListView32 used for native desktop icons, or null
    // when the current Explorer generation has not exposed one yet.
    static HWND GetNativeDesktopIconWindow();
    // Returns the WorkerW/Progman host that owns the native desktop view.
    static HWND GetNativeDesktopHostWindow();
    static void ForgetPathSuppression(const std::wstring& path);
    static void ClearSuppressionState();
    // Returns stable, human-readable shell discovery/PIDL diagnostics for the
    // interactive probe. This never changes the desktop view.
    static std::wstring DiagnoseDesktopView(const std::wstring& path);
    static void RefreshDesktop();
    static bool IsPointOnDesktop(POINT physicalScreenPoint);
    static ItemContextMenuResult ShowItemContextMenu(
        HWND owner, const std::wstring& path, POINT screenPoint);

    // Snaps a physical screen point to the actual desktop icon grid.
    // Uses IFolderView::GetSpacing() and the listview client origin — the same
    // grid Windows uses for native desktop icon placement.  Cached internally
    // with a short TTL so it is safe to call on every mouse-move.
    static POINT SnapPointToDesktopGrid(POINT pt);
};
