#pragma once
#include <Windows.h>
#include <oleidl.h>
#include <filesystem>
#include <string>
#include <vector>

// DeskBox FileDropIntentPolicy, restricted to direct children of mapped
// folders. Leave mixed drags, explicit modifiers and protected sources alone.
namespace DesktopTransfer {
inline bool SameDirectory(const std::wstring& left, const std::wstring& right) {
    auto normalized = [](const std::wstring& value) {
        auto path = std::filesystem::path(value).lexically_normal();
        return path.filename().empty() ? path.parent_path() : path;
    };
    return !left.empty() && !right.empty() &&
        _wcsicmp(normalized(left).c_str(), normalized(right).c_str()) == 0;
}
inline bool FromMappedFolder(const std::vector<std::wstring>& roots,
                             const std::vector<std::wstring>& sources) {
    if (sources.empty()) return false;
    for (const auto& source : sources) {
        const auto file = std::filesystem::path(source).lexically_normal();
        if (!file.is_absolute() || file.filename().empty()) return false;
        const auto parent = file.parent_path();
        bool match = false;
        for (const auto& root : roots) {
            if (SameDirectory(root, parent.native())) { match = true; break; }
        }
        if (!match) return false;
    }
    return true;
}

inline DWORD ResolveKeys(bool mapped, DWORD keys, DWORD allowed) {
    constexpr DWORD modifiers = MK_CONTROL | MK_SHIFT | MK_ALT | MK_RBUTTON;
    return mapped && (allowed & DROPEFFECT_MOVE) && !(keys & modifiers)
        ? keys | MK_SHIFT : keys;
}
}

// Temporary OLE surface behind the fences, with holes for desktop icons.
// Explorer's native target performs the operation, including conflict UI.
class ExplorerDesktopDrop {
    HWND surface_ = nullptr;
    POINT start_{};
    bool candidate_ = false;
    bool registering_ = false;
    bool fromDesktop_ = false;
    HWND sourceView_ = nullptr;
    HWND pendingView_ = nullptr;
    ULONGLONG nextLookup_ = 0;
    ULONGLONG nextHit_ = 0;
    HWND resolvedView_ = nullptr;
    std::wstring resolvedPath_;
    ULONGLONG releaseTime_ = 0;
    std::vector<std::wstring> roots_;
    void Disarm();
    void ArmFolder(HWND view, POINT cursor);
    void Arm(HWND overlay, const std::vector<std::wstring>& roots);
public:
    ~ExplorerDesktopDrop() { Reset(); }
    void Reset();
    void Observe(HWND overlay, HWND desktop, const RAWMOUSE& mouse, POINT cursor,
                 const std::vector<std::wstring>& roots);
    void Tick(HWND overlay, HWND desktop);
    static HRESULT CopyToFolder(const std::wstring& folder, IDataObject* data,
                                POINTL cursor, DWORD* effect);
    bool Active() const { return surface_ != nullptr; }
    bool Tracking() const { return candidate_ || Active(); }
};
