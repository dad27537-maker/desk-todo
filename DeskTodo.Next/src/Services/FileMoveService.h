#pragma once

#include <Windows.h>
#include <string>

enum class FileMoveResult {
    Success,
    SameLocation,
    Conflict,
    // A complete destination copy is retained because recursive source
    // cleanup failed and may already have removed some source children.
    CopyCompletedSourceRetained,
    Failed
};

class FileMoveService {
public:
    using ShellNotify = void (WINAPI*)(LONG, UINT, const void*, const void*);
    explicit FileMoveService(ShellNotify notify = nullptr);
    FileMoveResult MoveToDirectory(const std::wstring& sourcePath,
                                   const std::wstring& targetDirectory,
                                   bool overwrite,
                                   std::wstring* movedPath = nullptr,
                                   bool reserveDesktopName = false,
                                   bool renameOnly = false);
    bool EnsureDesktopNameReserved(const std::wstring& managedPath);
    bool RemoveDesktopNameReservation(const std::wstring& managedPath);
    bool IsSamePath(const std::wstring& path1, const std::wstring& path2) const;
    bool IsSameVolume(const std::wstring& path1, const std::wstring& path2) const;

private:
    ShellNotify notify_;
    bool CopyPath(const std::wstring& sourcePath, const std::wstring& targetPath) const;
    bool RemovePath(const std::wstring& path) const;
    bool CreateNameReservation(const std::wstring& path, bool directory) const;
    bool IsNameReservation(const std::wstring& path) const;
    void NotifyShellMove(const std::wstring& sourcePath,
                         const std::wstring& targetPath,
                         DWORD sourceAttributes) const;
};
