#pragma once
#include <Windows.h>

// Adapted from DeskBox's ShowDesktopLayerSession and WidgetLayerService.
// Native widgets share one layered popup. An owner relationship
// preserves its screen coordinates, unlike turning it into a child window.
class DesktopLayerSession {
    HWND view_ = nullptr;
    HWND host_ = nullptr;
    bool placing_ = false;
    bool promoted_ = false;
    static constexpr UINT Flags = SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER;
    static bool TopMost(HWND w) {
        return w && (GetWindowLongPtrW(w, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0;
    }
public:
    HWND Host() const { return host_; }
    bool Bound() const {
        return IsWindow(view_) && IsWindow(host_) && GetAncestor(view_, GA_ROOT) == host_;
    }
    void Bind(HWND popup, HWND list) {
        HWND view = list ? GetParent(list) : nullptr;
        HWND root = view ? GetAncestor(view, GA_ROOT) : nullptr;
        wchar_t name[64]{};
        if (!root || root == popup || root == GetDesktopWindow() ||
            !GetClassNameW(view, name, 64) || _wcsicmp(name, L"SHELLDLL_DefView") != 0) return;
        view_ = view;
        host_ = root;
        if (reinterpret_cast<HWND>(GetWindowLongPtrW(popup, GWLP_HWNDPARENT)) != view)
            SetWindowLongPtrW(popup, GWLP_HWNDPARENT, reinterpret_cast<LONG_PTR>(view));
    }

    // hWndInsertAfter names the window ABOVE us. Using the desktop host
    // itself as that argument hides every monitor's fences behind Explorer.
    static HWND InsertionAnchor(HWND predecessor, bool predecessorTop, bool hostTop) {
        if (hostTop) return predecessor && predecessorTop ? predecessor : HWND_TOPMOST;
        return predecessorTop ? HWND_TOP : predecessor;
    }
    bool Observe(HWND popup, bool repairMinimized) {
        if (!IsWindow(popup) || placing_) return false;
        struct Guard { bool& flag; ~Guard() { flag = false; } } guard{placing_};
        placing_ = true;
        const bool bound = Bound();
        const bool raised = bound && TopMost(host_);
        if (!raised && TopMost(popup))
            SetWindowPos(popup, HWND_NOTOPMOST, 0, 0, 0, 0, Flags);
        if (!bound) return false;
        if (repairMinimized && (IsIconic(popup) || !IsWindowVisible(popup)))
            ShowWindow(popup, SW_SHOWNOACTIVATE);
        HWND above = GetWindow(host_, GW_HWNDPREV);
        if (above == popup && TopMost(popup) == raised) {
            promoted_ = raised;
            return true;
        }
        if (above == popup) above = GetWindow(popup, GW_HWNDPREV);
        const HWND anchor = InsertionAnchor(above, TopMost(above), raised);
        const bool ok = SetWindowPos(popup, anchor, 0, 0, 0, 0, Flags) != FALSE;
        promoted_ = raised && TopMost(popup);
        if (promoted_ && !TopMost(host_)) {
            SetWindowPos(popup, HWND_NOTOPMOST, 0, 0, 0, 0, Flags);
            promoted_ = false;
        }
        return ok;
    }
    bool NeedsObservation(HWND popup, DWORD widgetProcess) const {
        if (!Bound() || IsIconic(popup) || !IsWindowVisible(popup) || promoted_ != TopMost(host_) ||
            TopMost(popup) != TopMost(host_)) return true;
        // Desktop widgets may legitimately share this layer. Don't fight
        // another widget for the same Z-order slot every timer tick.
        for (HWND w = GetWindow(host_, GW_HWNDPREV); w; w = GetWindow(w, GW_HWNDPREV)) {
            if (w == popup) return false;
            if (widgetProcess) {
                DWORD pid{};
                GetWindowThreadProcessId(w, &pid);
                // The WinUI file widgets share the desktop band with clocks
                // and games. Reordering them against each other causes flashes.
                if (pid == widgetProcess && GetWindow(w, GW_OWNER) == host_) continue;
            }
            if (IsWindowVisible(w) && !IsIconic(w) &&
                !(GetWindowLongPtrW(w, GWL_EXSTYLE) & WS_EX_TOOLWINDOW)) break;
        }
        return true;
    }
};
