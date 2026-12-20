#pragma once
#include "DesktopPathService.h"
#include "FileMoveService.h"
#include <filesystem>
#include <fstream>
#include <array>

// Storage selection and automatic migrations never merge two trees. A
// same-volume rename fails closed. For a different disk, publish a complete
// verified tree and retain the original off the desktop as a recovery copy.
namespace ManagedStorage {
namespace fs = std::filesystem;
inline bool Within(const fs::path& path, const fs::path& root) {
    if (root.empty()) return false;
    auto it = path.begin();
    for (const auto& component : root) {
        if (component.empty()) continue;
        if (it == path.end() || _wcsicmp(component.c_str(), it->c_str())) return false;
        ++it;
    }
    return true;
}
inline bool Directory(const fs::path& path) {
    const DWORD attr = GetFileAttributesW(path.c_str());
    return attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) &&
        !(attr & FILE_ATTRIBUTE_REPARSE_POINT);
}
inline bool Eligible(const fs::path& path) {
    const auto attr = GetFileAttributesW(path.c_str());
    if (attr == INVALID_FILE_ATTRIBUTES || (attr & (FILE_ATTRIBUTE_REPARSE_POINT |
        FILE_ATTRIBUTE_SYSTEM | FILE_ATTRIBUTE_OFFLINE | FILE_ATTRIBUTE_HIDDEN))) return false;
    wchar_t module[32768]{};
    if (!GetModuleFileNameW(nullptr, module, 32768)) return false;
    return !Within(module, path) && !Within(NormalizePathIdentity(GetAppDataPath()), path);
}
inline bool Identical(const fs::path& a, const fs::path& b) {
    std::ifstream left(a, std::ios::binary), right(b, std::ios::binary);
    if (!left || !right) return false;
    std::array<char, 32768> x, y;
    do {
        left.read(x.data(), x.size());
        right.read(y.data(), y.size());
        if (left.bad() || right.bad() || left.gcount() != right.gcount() ||
            memcmp(x.data(), y.data(), static_cast<size_t>(left.gcount()))) return false;
    } while (left && right);
    return left.eof() && right.eof();
}
// Prefix both sides before recursing. A short desktop path can exceed
// MAX_PATH only after adding the destination's staging directory.
inline fs::path ExtendedPath(const fs::path& path) {
    auto s = fs::absolute(path).lexically_normal().make_preferred().wstring();
    if (s.rfind(L"\\\\?\\", 0) == 0) return s;
    if (s.rfind(L"\\\\", 0) == 0) return L"\\\\?\\UNC\\" + s.substr(2);
    return L"\\\\?\\" + s;
}
inline bool CopyChecked(const fs::path& src, const fs::path& dst) {
    const DWORD attr = GetFileAttributesW(src.c_str());
    if (attr == INVALID_FILE_ATTRIBUTES || (attr & (FILE_ATTRIBUTE_REPARSE_POINT |
        FILE_ATTRIBUTE_OFFLINE | FILE_ATTRIBUTE_ENCRYPTED))) return false;
    if (!(attr & FILE_ATTRIBUTE_DIRECTORY))
        return CopyFileW(src.c_str(), dst.c_str(), TRUE) && Identical(src, dst);
    if (!CreateDirectoryW(dst.c_str(), nullptr)) return false;
    for (const auto& child : fs::directory_iterator(src)) {
        if (!CopyChecked(child.path(), dst / child.path().filename())) return false;
    }
    const auto flags = attr & (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM |
        FILE_ATTRIBUTE_READONLY | FILE_ATTRIBUTE_ARCHIVE);
    return SetFileAttributesW(dst.c_str(), flags ? flags : FILE_ATTRIBUTE_NORMAL) != FALSE;
}
inline bool Transfer(const fs::path& source, const fs::path& destination, const fs::path& recovery) {
    try {
        if (!Directory(destination.parent_path()) || !Eligible(source) ||
            Within(destination, source) || Within(recovery, source) ||
            fs::exists(destination)) return false;
        if (MoveFileExW(source.c_str(), destination.c_str(), MOVEFILE_WRITE_THROUGH)) return true;
        if (GetLastError() != ERROR_NOT_SAME_DEVICE &&
            FileMoveService().IsSameVolume(source.wstring(), destination.parent_path().wstring())) return false;
        // Failure or interruption must never cause the original to be deleted.
        static LONG sequence = 0;
        if (fs::exists(recovery) && !Directory(recovery)) return false;
        const fs::path backup = recovery / (std::to_wstring(GetTickCount64()) + L"-" +
            std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(InterlockedIncrement(&sequence)));
        if (!fs::create_directories(backup) || !Directory(backup)) return false;
        auto staging = destination.parent_path() / (L".DeskTodo-stage-" + backup.filename().wstring());
        if (!CreateDirectoryW(staging.c_str(), nullptr)) return false;
        SetFileAttributesW(staging.c_str(), FILE_ATTRIBUTE_HIDDEN);
        const auto payload = staging / L"data";
        if (!CopyChecked(ExtendedPath(source), ExtendedPath(payload)) ||
            !MoveFileExW(payload.c_str(), destination.c_str(), MOVEFILE_WRITE_THROUGH)) return false;
        if (!MoveFileExW(source.c_str(), (backup / source.filename()).c_str(), MOVEFILE_WRITE_THROUGH)) {
            // Source lock changed during the copy. Keep it authoritative and
            // withdraw only our newly published payload, without deleting it.
            MoveFileExW(destination.c_str(), payload.c_str(), MOVEFILE_WRITE_THROUGH);
            return false;
        }
        RemoveDirectoryW(staging.c_str());
        return true;
    } catch (const fs::filesystem_error&) { return false; }
}
}
