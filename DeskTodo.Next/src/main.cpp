#include <Windows.h>
#include <shellapi.h>
#include <filesystem>
#include <string_view>
#include <objbase.h>
#include <cstring>
#include "App/AppCore.h"
#include "App/AppCommand.h"
#include "Services/WidgetHost.h"

#include "Components/BlackHole/BlackHoleRenderer.h"

// Short-lived shell verb. Never start another desktop host for a folder.
// Explorer remains available if the owning WinUI process has already gone.
static int ForwardFolder() {
    int count = 0;
    auto argv = CommandLineToArgvW(GetCommandLineW(), &count);
    if (!argv) return -1;
    const bool folder = count >= 2 && std::wstring_view(argv[1]) == L"--desk-folder";
    std::wstring id = count == 4 ? argv[2] : L"";
    std::wstring path = count == 4 ? argv[3] : L"";
    LocalFree(argv);
    if (!folder) return -1;
    if (id.size() != 32 || id.find_first_not_of(L"0123456789abcdef") != std::wstring::npos ||
        path.empty() || path.find_first_of(L"\"\r\n") != std::wstring::npos ||
        !std::filesystem::path(path).is_absolute()) return 2;
    std::wstring pipe = L"\\\\.\\pipe\\DeskTodo.Folder." + id;
    HANDLE h = CreateFileW(pipe.c_str(), GENERIC_WRITE | GENERIC_READ, 0, nullptr,
        OPEN_EXISTING, SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, nullptr);
    if (h != INVALID_HANDLE_VALUE) {
        ULONG pid = 0;
        if (GetNamedPipeServerProcessId(h, &pid)) AllowSetForegroundWindow(pid);
        auto data = path + L"\n";
        DWORD bytes = static_cast<DWORD>(data.size() * sizeof(wchar_t)), sent = 0;
        bool ok = WriteFile(h, data.data(), bytes, &sent, nullptr) && sent == bytes;
        CloseHandle(h);
        if (ok) return 0;
    }
    wchar_t windows[MAX_PATH]{};
    if (!GetWindowsDirectoryW(windows, MAX_PATH)) return 3;
    std::wstring exe = std::wstring(windows) + L"\\explorer.exe";
    auto args = L"/n,\"" + path + L"\"";
    return reinterpret_cast<INT_PTR>(ShellExecuteW(nullptr, L"open", exe.c_str(),
        args.c_str(), nullptr, SW_SHOWNORMAL)) > 32 ? 0 : 3;
}

int TrayAccess(const std::wstring& command);

int WINAPI WinMain(HINSTANCE hInstance, HINSTANCE, LPSTR, int nCmdShow) {
    if (int result = ForwardFolder(); result >= 0) return result;
    const std::wstring command = AppCommand::ParseCommandLine();
    if (command.rfind(L"tray-", 0) == 0) return TrayAccess(command);
    if (command == L"shell-check") return WidgetHost::Available() ? 0 : 4;
    if (command == L"blackhole-render" || command == L"render") {
        return RunBlackHoleRenderer();
    }
    if (command == L"blackhole-monitor") {
        return RunBlackHoleRenderer();
    }
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    const std::wstring singleInstanceMutexName =
        AppCommand::SingleInstanceMutexName();
    HANDLE singleInstance = CreateMutexW(
        nullptr, TRUE, singleInstanceMutexName.c_str());
    if (!singleInstance) return 1;
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        const bool delivered =
            AppCommand::SendToRunningInstance(command);
        if (!delivered) {
            MessageBoxW(
                nullptr,
                L"DeskTodo 已在运行，但窗口暂时无法响应。\n"
                L"请稍后重试；如果问题持续，请在任务管理器中结束旧实例。",
                L"DeskTodo 启动失败",
                MB_OK | MB_ICONERROR | MB_SETFOREGROUND);
        }
        CloseHandle(singleInstance);
        return delivered ? 0 : 2;
    }
    const std::wstring showEventName = AppCommand::ShowEventName();
    HANDLE showRunningInstanceEvent = CreateEventW(
        nullptr, FALSE, FALSE, showEventName.c_str());

    HRESULT hr = OleInitialize(nullptr);
    if (FAILED(hr)) {
        if (showRunningInstanceEvent) CloseHandle(showRunningInstanceEvent);
        ReleaseMutex(singleInstance);
        CloseHandle(singleInstance);
        return 1;
    }

    const bool login = command == L"desktop-shell" && !GetShellWindow();
    WidgetHost::loginShell = login;
    AppCore app;
    bool ok = app.Initialize(hInstance);
    if (ok) {
        // "show" is a real user-facing launch action. Executing it on the
        // first instance as well as forwarding it to an existing instance
        // prevents a normal double-click from appearing to do nothing.
        if (!WidgetHost::loginShell) app.ExecuteCommand(command);
    } else {
        WidgetHost::RestoreExplorer();
        MessageBoxW(
            nullptr,
            L"DeskTodo 初始化失败，无法创建桌面窗口。\n"
            L"请确认资源管理器正在运行，然后重新启动 DeskTodo。",
            L"DeskTodo 启动失败",
            MB_OK | MB_ICONERROR | MB_SETFOREGROUND);
    }
    if (ok) app.Run();
    app.Shutdown();
    WidgetHost::RestoreExplorer();

    OleUninitialize();
    if (showRunningInstanceEvent) CloseHandle(showRunningInstanceEvent);
    ReleaseMutex(singleInstance);
    CloseHandle(singleInstance);
    // Tell Shell Launcher to leave a successfully restored desktop alone.
    return ok || (login && !WidgetHost::loginShell) ? 0 : 1;
}
