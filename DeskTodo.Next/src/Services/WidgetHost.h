#pragma once
#include "DesktopPathService.h"
#include "../Managers/FenceManager.h"
#include <filesystem>
#include <array>
#include <fstream>
#include <vector>
#include <sstream>
#include "AtomicFile.h"

// The desktop owns a single DeskBox UI for the lifetime of this session.
class WidgetHost {
    std::array<HANDLE, 30> events_{};
    HANDLE process_ = nullptr;
    ULONGLONG restartUntil_ = 0;
    std::vector<std::wstring> roots_;
    std::vector<RECT> occupied_;
    static std::wstring SessionPath() {
        return GetAppDataPath() + L"\\widgets-" + std::to_wstring(GetCurrentProcessId());
    }
    static std::wstring Executable() {
        wchar_t path[32768]{};
        if (!GetModuleFileNameW(nullptr, path, 32768)) return {};
        return (std::filesystem::path(path).parent_path() / L"Widgets" / L"DeskBox.exe").wstring();
    }
    bool Active() const { return process_ && WaitForSingleObject(process_, 0) == WAIT_TIMEOUT; }
    bool Start(HWND owner) {
        if (Active()) return true;
        if (process_) { CloseHandle(process_); process_ = nullptr; }
        auto pid = std::to_wstring(GetCurrentProcessId());
        for (unsigned i = 0; i < events_.size(); ++i) {
            if (!events_[i]) events_[i] = CreateEventW(nullptr, FALSE, FALSE,
                (L"Local\\DeskTodo.Widgets." + pid + L"." + std::to_wstring(i)).c_str());
            if (!events_[i]) return false;
            ResetEvent(events_[i]);
        }
        // Drop unfinished requests from an exited owner with a recycled PID.
        DeleteFileW((SessionPath() + L".layout").c_str());
        DeleteFileW(NativeLayoutPath().c_str());
        const auto executable = Executable();
        std::wstring arguments = L"\"" + executable + L"\" --desktodo-owner=" + pid +
            L" --desktodo-window=" + std::to_wstring(reinterpret_cast<UINT_PTR>(owner)) + L" --startup";
        if (loginShell) arguments += L" --desktop-shell";
        STARTUPINFOW startup{sizeof(startup)};
        PROCESS_INFORMATION process{};
        if (!CreateProcessW(executable.c_str(), arguments.data(), nullptr, nullptr, FALSE, 0,
            nullptr, std::filesystem::path(executable).parent_path().c_str(), &startup, &process)) {
            MessageBoxW(owner, L"无法启动组件，请保留发行目录中的 Widgets 子目录。", L"DeskTodo", MB_ICONERROR);
            return false;
        }
        CloseHandle(process.hThread);
        process_ = process.hProcess;
        return true;
    }
public:
    inline static bool loginShell = false;
    static void RestoreExplorer() {
        if (!loginShell || GetShellWindow()) return;
        wchar_t root[MAX_PATH]{};
        UINT length = GetWindowsDirectoryW(root, MAX_PATH);
        if (!length || length >= MAX_PATH) return;
        const std::wstring exe = std::wstring(root) + L"\\explorer.exe";
        STARTUPINFOW startup{sizeof(startup)};
        PROCESS_INFORMATION process{};
        if (CreateProcessW(exe.c_str(), nullptr, nullptr, nullptr, FALSE, 0,
                           nullptr, root, &startup, &process)) {
            CloseHandle(process.hThread);
            CloseHandle(process.hProcess);
            loginShell = false;
        }
    }
    static bool Available() {
        const auto folder = std::filesystem::path(Executable()).parent_path();
        if (folder.empty()) return false;
        for (auto name : { L"DeskBox.exe", L"DeskBox.dll", L"DeskBox.runtimeconfig.json",
                           L"DeskBox.deps.json", L"coreclr.dll", L"hostfxr.dll",
                           L"DeskBox.pri", L"deskbox_native.dll", L"deskbox_qjs.dll" }) {
            const auto attributes = GetFileAttributesW((folder / name).c_str());
            if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_DIRECTORY)) return false;
        }
        return true;
    }
    static constexpr UINT StateChanged = WM_APP + 83;
    static constexpr UINT Relaunch = WM_APP + 84;
    void RequestRestart(DWORD pid) {
        if (process_ && pid == GetProcessId(process_)) restartUntil_ = GetTickCount64() + 60000;
    }
    void ResumeIfRequested(HWND owner) {
        if (!restartUntil_) {
            if (loginShell && process_ && !Active()) {
                RestoreExplorer();
                PostMessageW(owner, WM_CLOSE, 0, 0);
            }
            return;
        }
        if (GetTickCount64() >= restartUntil_) { restartUntil_ = 0; return; }
        if (Active()) return;
        restartUntil_ = 0;
        if (!Start(owner) && loginShell) PostMessageW(owner, WM_CLOSE, 0, 0);
    }
    static constexpr UINT First = 3100;
    ~WidgetHost() {
        if (Active()) SetEvent(events_[14]);
        if (process_) CloseHandle(process_);
        for (HANDLE event : events_) if (event) CloseHandle(event);
        DeleteFileW((SessionPath() + L".state").c_str());
        DeleteFileW((SessionPath() + L".layout").c_str());
        DeleteFileW(NativeLayoutPath().c_str());
    }
    static constexpr UINT ApplyLayout = WM_APP + 85;
    DWORD ProcessId() const { return Active() ? GetProcessId(process_) : 0; }
    bool Owns(DWORD pid) const { return Active() && GetProcessId(process_) == pid; }
    static std::wstring NativeLayoutPath() { return SessionPath() + L".native"; }
    void Layout(HWND owner, const std::wstring& path, bool restore, FenceManager& manager) {
        if (path.empty() || !Start(owner)) return;
        const auto request = SessionPath() + L".layout";
        if (GetFileAttributesW(request.c_str()) != INVALID_FILE_ATTRIBUTES) {
            MessageBoxW(owner, L"请等待当前布局操作完成。", L"DeskTodo", MB_ICONINFORMATION);
            return;
        }
        if ((!restore && !manager.BackupLayout(NativeLayoutPath())) ||
            !AtomicFile::Write(request, std::string_view(reinterpret_cast<const char*>(path.data()), path.size()*2))) {
            MessageBoxW(owner, L"无法准备布局文件，请检查目录权限。", L"DeskTodo", MB_ICONERROR);
            return;
        }
        Send(owner, restore ? 27 : 26);
    }
    bool Restore(HWND owner) { return Start(owner); }
    const auto& Roots() const { return roots_; }
    const auto& Occupied() const { return occupied_; }
    void ReadState(DWORD pid) {
        if (!Active() || pid != GetProcessId(process_)) return;
        std::ifstream file(std::filesystem::path(SessionPath() + L".state"), std::ios::binary | std::ios::ate);
        if (!file || file.tellg() < 0 || file.tellg() > 4194304 || file.tellg() % 2) return;
        std::wstring data(static_cast<size_t>(file.tellg()) / 2, L'\0');
        file.seekg(0);
        if (!file.read(reinterpret_cast<char*>(data.data()), data.size() * 2)) return;
        std::wistringstream lines(data);
        roots_.clear();
        occupied_.clear();
        std::wstring line;
        while (std::getline(lines, line)) {
            if (line.rfind(L"P ", 0) == 0 && std::filesystem::path(line.substr(2)).is_absolute())
                roots_.push_back(line.substr(2));
            if (line.rfind(L"R ", 0) == 0) {
                RECT r{};
                std::wistringstream numbers(line.substr(2));
                if (numbers >> r.left >> r.top >> r.right >> r.bottom) occupied_.push_back(r);
            }
        }
    }
    void Map(HWND owner, const std::wstring& path) {
        if (path.empty() || !Start(owner)) return;
        const auto request = SessionPath() + L"-" + std::to_wstring(GetTickCount64()) + L".map";
        if (!AtomicFile::Write(request, std::string_view(reinterpret_cast<const char*>(path.data()), path.size() * 2))) {
            MessageBoxW(owner, L"无法提交目录映射请求。", L"DeskTodo", MB_ICONERROR);
            return;
        }
        Send(owner, 24);
    }
    void Send(HWND owner, unsigned index) {
        if (index >= events_.size() || !Start(owner)) return;
        AllowSetForegroundWindow(GetProcessId(process_));
        SetEvent(events_[index]);
    }
    bool Dispatch(HWND owner, UINT command) {
        if (command < First || command >= First + events_.size() || command == First + 14 || command == First + 26 || command == First + 27) return false;
        Send(owner, command - First);
        return true;
    }
};
