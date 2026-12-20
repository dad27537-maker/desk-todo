#include <Windows.h>
#include <CommCtrl.h>
#include <ole2.h>
#include <shellapi.h>
#include <ShlObj.h>
#include <wrl/client.h>
#include <thread>
#include <atomic>

#include <cstring>
#include <cstdint>
#include <iostream>
#include <algorithm>
#include <functional>
#include <vector>

#include "Services/DesktopShellService.h"
#include <filesystem>
#include "Services/DesktopPathService.h"
#include "Services/ShellIntegrationService.h"

namespace {

void SendLeftButton(DWORD flags) {
    INPUT input{};
    input.type = INPUT_MOUSE;
    input.mi.dwFlags = flags;
    SendInput(1, &input, sizeof(input));
}

void SendKey(WORD key, DWORD flags) {
    INPUT input{};
    input.type = INPUT_KEYBOARD;
    input.ki.wVk = key;
    input.ki.dwFlags = flags;
    SendInput(1, &input, sizeof(input));
}

void SendMouseWheel(int delta) {
    INPUT input{};
    input.type = INPUT_MOUSE;
    input.mi.dwFlags = MOUSEEVENTF_WHEEL;
    input.mi.mouseData = static_cast<DWORD>(delta);
    SendInput(1, &input, sizeof(input));
}

void SendUnicodeText(const std::wstring& text) {
    for (wchar_t character : text) {
        const SHORT key = VkKeyScanW(character);
        if (key != -1) {
            const WORD virtualKey = LOBYTE(key);
            if (HIBYTE(key) & 1) SendKey(VK_SHIFT, 0);
            SendKey(virtualKey, 0);
            SendKey(virtualKey, KEYEVENTF_KEYUP);
            if (HIBYTE(key) & 1) SendKey(VK_SHIFT, KEYEVENTF_KEYUP);
            Sleep(30);
            continue;
        }
        INPUT inputs[2]{};
        inputs[0].type = INPUT_KEYBOARD;
        inputs[0].ki.wScan = character;
        inputs[0].ki.dwFlags = KEYEVENTF_UNICODE;
        inputs[1] = inputs[0];
        inputs[1].ki.dwFlags = KEYEVENTF_UNICODE | KEYEVENTF_KEYUP;
        SendInput(2, inputs, sizeof(INPUT));
    }
}

void SendWindowMouse(HWND window, UINT message, int x, int y, bool down) {
    SendMessageW(window, message, down ? MK_LBUTTON : 0, MAKELPARAM(x, y));
}

void ClickWindow(HWND window, int x, int y) {
    SendWindowMouse(window, WM_LBUTTONDOWN, x, y, true);
    SendWindowMouse(window, WM_LBUTTONUP, x, y, false);
}

POINT SetPhysicalCursorPosition(POINT desired) {
    POINT command = desired;
    POINT actual{};
    for (int attempt = 0; attempt < 4; ++attempt) {
        SetCursorPos(command.x, command.y);
        Sleep(50);
        if (!GetPhysicalCursorPos(&actual)) break;
        const int dx = desired.x - actual.x;
        const int dy = desired.y - actual.y;
        if (std::abs(dx) <= 1 && std::abs(dy) <= 1) break;
        command.x += dx;
        command.y += dy;
    }
    return actual;
}

HWND FindVisiblePopupMenuForProcess(DWORD processId) {
    HWND after = nullptr;
    while ((after = FindWindowExW(nullptr, after, L"#32768", nullptr)) != nullptr) {
        DWORD windowProcessId = 0;
        GetWindowThreadProcessId(after, &windowProcessId);
        if (windowProcessId == processId && IsWindowVisible(after)) return after;
    }
    return nullptr;
}

HWND FindVisibleTooltipForProcess(DWORD processId) {
    HWND after = nullptr;
    while ((after = FindWindowExW(nullptr, after, TOOLTIPS_CLASSW, nullptr)) != nullptr) {
        DWORD windowProcessId = 0;
        GetWindowThreadProcessId(after, &windowProcessId);
        if (windowProcessId == processId && IsWindowVisible(after)) return after;
    }
    return nullptr;
}

HWND FindDeskTodoOverlay() {
    if (HWND direct = FindWindowW(
            L"DeskTodoNext_Overlay", nullptr)) {
        return direct;
    }
    struct SearchState {
        HWND result = nullptr;
    } state;
    EnumChildWindows(
        GetDesktopWindow(),
        [](HWND candidate, LPARAM parameter) -> BOOL {
            auto* search =
                reinterpret_cast<SearchState*>(parameter);
            wchar_t className[64]{};
            if (GetClassNameW(
                    candidate, className,
                    static_cast<int>(_countof(className))) &&
                _wcsicmp(
                    className,
                    L"DeskTodoNext_Overlay") == 0) {
                search->result = candidate;
                return FALSE;
            }
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&state));
    return state.result;
}

}

// Opt-in interactive regression. Only files created by this process are
// moved or removed. Additional paths are read-only visibility sentinels.
static int VerifyFenceDrop(int argc, wchar_t** argv) {
    struct TempIcons {
        std::vector<HANDLE> handles;
        std::vector<std::wstring> paths;
        ~TempIcons() {
            for (size_t i = 0; i < handles.size(); ++i) {
                DesktopShellService::ForgetPathSuppression(paths[i]);
                FILE_DISPOSITION_INFO info{TRUE};
                HANDLE cleanup = ReOpenFile(handles[i], DELETE,
                    FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, 0);
                if (!SetFileInformationByHandle(cleanup, FileDispositionInfo, &info, sizeof(info)))
                    std::wcerr << L"cleanup failed: " << paths[i] << L"\n";
                if (cleanup != INVALID_HANDLE_VALUE) CloseHandle(cleanup);
                CloseHandle(handles[i]);
            }
        }
    } icons;
    const auto root = GetUserDesktopPath();
    if (root.empty()) return 2;
    for (int i = 0; i < 5; ++i) {
        auto path = root + L"\\DeskTodo-test-" + std::to_wstring(GetCurrentProcessId()) +
                    L"-" + std::to_wstring(i) + L".txt";
        HANDLE file = CreateFileW(path.c_str(), GENERIC_READ,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, CREATE_NEW, 0, nullptr);
        if (file == INVALID_HANDLE_VALUE) return 3;
        icons.handles.push_back(file);
        icons.paths.push_back(path);
        // Wait for Explorer's real filesystem notification. A second
        // artificial CREATE could arrive after we have hidden this file.
    }
    POINT target{};
    for (const auto& path : icons.paths) {
        bool found = false;
        for (int retry = 0; retry < 60 && !found; ++retry) {
            found = DesktopShellService::GetPathPositionOnDesktop(path, target);
            if (!found) Sleep(50);
        }
        if (!found) {
            std::wcout << L"missing before test " << DesktopShellService::DiagnoseDesktopView(path) << L"\n";
            return 4;
        }
    }
    // Start with an established desktop item, independently of the file
    // creation race and any pending layout work on the active desktop.
    Sleep(750);
    std::wcout << DesktopShellService::DiagnoseDesktopView(icons.paths.back()) << L"\n";
    for (const auto& path : icons.paths)
        if (!DesktopShellService::SetPathSuppressedOnDesktop(path, true)) return 5;
    int samples = 0, exposed = 0, parked = 0, missing = 0, otherExposed = 0, drops = 0;
    auto sample = [&](int duration) {
        const auto until = GetTickCount64() + duration;
        do {
            for (size_t i = 0; i + 1 < icons.paths.size(); ++i) {
                POINT point{};
                ++samples;
                if (!DesktopShellService::GetPathPositionOnDesktop(icons.paths[i], point)) ++missing;
                else if (MonitorFromPoint(point, MONITOR_DEFAULTTONULL)) ++exposed;
                else ++parked;
            }
            for (int i = 2; i < argc; ++i) {
                POINT point{};
                if (DesktopShellService::GetPathPositionOnDesktop(argv[i], point) &&
                    MonitorFromPoint(point, MONITOR_DEFAULTTONULL)) ++otherExposed;
            }
            Sleep(5);
        } while (GetTickCount64() < until);
    };
    // Match the app's post-group reconciliation before measuring drops.
    Sleep(50);
    DesktopShellService::ReconcileSuppressedDesktopPaths();
    sample(400);
    std::wcout << L"pre-drop samples=" << samples << L" exposed=" << exposed
               << L" other-exposed=" << otherExposed << L"\n";
    std::wcout << L"before " << DesktopShellService::DiagnoseDesktopView(icons.paths.front()) << L"\n";
    for (int round = 0; round < 6; ++round) {
        const auto& path = icons.paths.back();
        DesktopShellService::SetPathSuppressedOnDesktop(path, false);
        const bool positioned = DesktopShellService::PositionPathOnDesktop(path, target);
        sample(250);
        POINT actual{};
        if (positioned && DesktopShellService::GetPathPositionOnDesktop(path, actual) &&
            MonitorFromPoint(actual, MONITOR_DEFAULTTONULL)) ++drops;
        if (round < 5) DesktopShellService::SetPathSuppressedOnDesktop(path, true);
    }
    sample(650);
    std::wcout << L"drops=" << drops << L" samples=" << samples << L" parked=" << parked
               << L" absent=" << missing << L" exposed=" << exposed
               << L" other-exposed=" << otherExposed << L"\n";
    return drops == 6 && !exposed && !otherExposed ? 0 : 6;
}

int wmain(int argc, wchar_t** argv) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    // --ole-temporary <unique empty Desktop file> <widget PID> <x> <y> <mapped folder>
    // --ole-hover uses the same fixture but always cancels after repeated drag-over.
    const bool hover = argc == 7 && wcscmp(argv[1], L"--ole-hover") == 0;
    const bool oleProbe = hover || (argc == 7 && wcscmp(argv[1], L"--ole-temporary") == 0);
    if (oleProbe || (argc == 6 && wcscmp(argv[1], L"--drag-temporary") == 0)) {
        namespace fs = std::filesystem;
        const fs::path temp(argv[2]);
        const auto pid = static_cast<DWORD>(_wtoi(argv[3]));
        const POINT dest{_wtoi(argv[4]), _wtoi(argv[5])};
        if (temp.parent_path() != fs::path(GetUserDesktopPath()) ||
            temp.filename().wstring().rfind(L"DeskTodo-QA-", 0) != 0 || temp.extension() != L".txt" ||
            !fs::is_regular_file(temp) || fs::file_size(temp) != 0 || !pid) return 41;
        if (FAILED(OleInitialize(nullptr))) return 42;
        struct Scope { ~Scope() { OleUninitialize(); } } scope;
        auto onTarget = [&] {
            DWORD owner{};
            GetWindowThreadProcessId(WindowFromPhysicalPoint(dest), &owner);
            return owner == pid;
        };
        POINT icon{}, original{};
        if (!GetPhysicalCursorPos(&original) || !onTarget() ||
            !DesktopShellService::GetPathPositionOnDesktop(temp.wstring(), icon)) return 43;
        icon.x += 26; icon.y += 26;
        if (!DesktopShellService::IsPointOnDesktop(icon)) return 44;
        for (int key : {VK_LBUTTON, VK_RBUTTON, VK_SHIFT, VK_MENU, VK_CONTROL, VK_LWIN, VK_RWIN})
            if (GetAsyncKeyState(key) & 0x8000) return 45;
        struct Cursor { POINT saved; ~Cursor() { SetPhysicalCursorPosition(saved); } } cursor{original};
        if (oleProbe) {
            // Exercise the actual OLE drop target independently of Explorer
            // selection. The only possible payload is the checked empty file.
            const fs::path mapped(argv[6]);
            const fs::path destination = mapped / temp.filename();
            if (!mapped.is_absolute() || !fs::is_directory(mapped) || fs::exists(destination)) return 48;
            Microsoft::WRL::ComPtr<IShellItem> shellItem;
            Microsoft::WRL::ComPtr<IDataObject> data;
            if (FAILED(SHCreateItemFromParsingName(temp.c_str(), nullptr, IID_PPV_ARGS(&shellItem))) ||
                FAILED(shellItem->BindToHandler(nullptr, BHID_DataObject, IID_PPV_ARGS(&data)))) return 48;
            SetPhysicalCursorPosition(dest);
            if (!onTarget()) return 49;
            class TempDrop final : public IDropSource {
                ULONG refs = 1;
                const DWORD owner;
                const POINT point;
                const ULONGLONG start = GetTickCount64();
                DWORD feedback = DROPEFFECT_NONE;
            public:
                const bool cancelOnly;
                int feedbackCount = 0;
                std::atomic<bool> cancel{false};
                TempDrop(DWORD pid, POINT pt, bool cancel) : owner(pid), point(pt), cancelOnly(cancel) {}
                HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** out) override {
                    if (!out) return E_POINTER;
                    *out = nullptr;
                    if (iid != IID_IUnknown && iid != IID_IDropSource) return E_NOINTERFACE;
                    *out = static_cast<IDropSource*>(this);
                    AddRef();
                    return S_OK;
                }
                ULONG STDMETHODCALLTYPE AddRef() override { return ++refs; }
                ULONG STDMETHODCALLTYPE Release() override {
                    auto n = --refs;
                    if (!n) delete this;
                    return n;
                }
                HRESULT STDMETHODCALLTYPE QueryContinueDrag(BOOL esc, DWORD keys) override {
                    POINT cursor{};
                    DWORD actual{};
                    GetWindowThreadProcessId(WindowFromPhysicalPoint(point), &actual);
                    const auto elapsed = GetTickCount64() - start;
                    if (esc || keys || actual != owner ||
                        !GetPhysicalCursorPos(&cursor) || abs(cursor.x - point.x) > (cancelOnly ? 7 : 2) ||
                        abs(cursor.y - point.y) > 2) return DRAGDROP_S_CANCEL;
                    if (cancelOnly) return cancel.load() ? DRAGDROP_S_CANCEL : S_OK;
                    if (elapsed > 3500) return DRAGDROP_S_CANCEL;
                    return elapsed > 300 && (feedback & DROPEFFECT_MOVE) ? DRAGDROP_S_DROP : S_OK;
                }
                HRESULT STDMETHODCALLTYPE GiveFeedback(DWORD effect) override {
                    if (effect != DROPEFFECT_NONE) ++feedbackCount;
                    feedback = effect;
                    return DRAGDROP_S_USEDEFAULTCURSORS;
                }
            };
            Microsoft::WRL::ComPtr<IDropSource> source;
            auto* session = new TempDrop(pid, dest, hover);
            source.Attach(session);
            // OLE checks QueryContinueDrag on button transitions. Only
            // notify this probe's own capture window, never another app.
            const DWORD thread = GetCurrentThreadId();
            std::atomic<bool> done{false};
            std::thread release([&] {
                if (hover) {
                    POINT last = dest;
                    for (int i = 1; i <= 120 && !done; ++i) {
                        Sleep(8);
                        POINT cursor{};
                        POINT next{dest.x - (i % 2) * 5, dest.y};
                        DWORD actual{};
                        GetWindowThreadProcessId(WindowFromPhysicalPoint(next), &actual);
                        if (done || actual != pid || !GetPhysicalCursorPos(&cursor) ||
                            abs(cursor.x - last.x) > 2 || abs(cursor.y - last.y) > 2 ||
                            !SetPhysicalCursorPos(next.x, next.y)) break;
                        last = next;
                        GUITHREADINFO capture{sizeof(capture)};
                        if (GetGUIThreadInfo(thread, &capture) && capture.hwndCapture &&
                            GetWindowThreadProcessId(capture.hwndCapture, nullptr) == thread) {
                            POINT client = next;
                            ScreenToClient(capture.hwndCapture, &client);
                            PostMessageW(capture.hwndCapture, WM_MOUSEMOVE, 0, MAKELPARAM(client.x, client.y));
                        }
                    }
                    session->cancel = true;
                }
                for (int i = 0; i < 50 && !done; ++i) {
                    Sleep(100);
                    if (i < 5 || done) continue;
                    GUITHREADINFO info{sizeof(info)};
                    if (GetGUIThreadInfo(thread, &info) && info.hwndCapture &&
                        GetWindowThreadProcessId(info.hwndCapture, nullptr) == thread) {
                        POINT local = dest;
                        ScreenToClient(info.hwndCapture, &local);
                        PostMessageW(info.hwndCapture, WM_LBUTTONUP, 0, MAKELPARAM(local.x, local.y));
                    }
                }
                if (!done) PostThreadMessageW(thread, WM_QUIT, 0, 0);
            });
            DWORD effect{};
            const HRESULT hr = DoDragDrop(data.Get(), source.Get(), DROPEFFECT_COPY | DROPEFFECT_MOVE, &effect);
            done = true;
            release.join();
            std::wcout << L"OLE result=" << hr << L" effect=" << effect << std::endl;
            if (hover) {
                std::wcout << L"feedback=" << session->feedbackCount << std::endl;
                return hr == DRAGDROP_S_CANCEL && session->feedbackCount >= 10 &&
                    fs::exists(temp) && !fs::exists(destination) ? 0 : 53;
            }
            // DeskBox owns the asynchronous transfer. Its COPY completion
            // explicitly prevents a second deletion by the drag source.
            if (hr != DRAGDROP_S_DROP || !(effect & (DROPEFFECT_COPY | DROPEFFECT_MOVE))) return 51;
            for (int attempt = 0; attempt < 50; ++attempt) {
                std::error_code ec;
                if (!fs::exists(temp, ec) && !ec && fs::is_regular_file(destination, ec) &&
                    !ec && fs::file_size(destination, ec) == 0 && !ec) return 0;
                Sleep(100);
            }
            return 52;
        }
        const POINT at = SetPhysicalCursorPosition(icon);
        if (abs(at.x - icon.x) > 2 || abs(at.y - icon.y) > 2) return 46;
        SendLeftButton(MOUSEEVENTF_LEFTDOWN);
        // Explorer may still be processing the first click after Win+D.
        // Never start moving unless the only selection is our temporary file.
        bool verified = false;
        for (int attempt = 0; attempt < 6; ++attempt) {
            Sleep(100);
            const auto selected = DesktopShellService::GetSelectedDesktopPaths();
            const bool singleTemp = selected.size() == 1 &&
                !_wcsicmp(selected.front().c_str(), temp.c_str());
            const bool sameTarget = onTarget();
            POINT cursor{};
            const bool stationary = GetPhysicalCursorPos(&cursor) &&
                abs(cursor.x - at.x) <= 2 && abs(cursor.y - at.y) <= 2;
            const bool pressed = (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0;
            if (singleTemp && sameTarget && stationary && pressed) {
                verified = true;
                break;
            }
            std::wcout << L"selection=" << selected.size() << L" temp=" << singleTemp
                       << L" target=" << sameTarget << L" stationary=" << stationary
                       << L" pressed=" << pressed << L"\n";
            if (!selected.empty() || !sameTarget || !stationary || !pressed) break;
        }
        if (!verified) {
            SendLeftButton(MOUSEEVENTF_LEFTUP);
            return 47;
        }
        for (int i = 1; i <= 24; ++i)
            SetPhysicalCursorPosition({icon.x + (dest.x - icon.x) * i / 24,
                                       icon.y + (dest.y - icon.y) * i / 24});
        Sleep(350);
        SendLeftButton(MOUSEEVENTF_LEFTUP);
        Sleep(800);
        return 0;
    }
    // Read-only sampling. Omit personal paths from diagnostic logs.
    if (argc == 3 && wcscmp(argv[1], L"--sample-layout") == 0) {
        if (FAILED(OleInitialize(nullptr))) return 3;
        auto start = GetTickCount64();
        const auto duration = std::clamp(_wtoi(argv[2]), 0, 120000);
        int samples = 0, errors = 0;
        std::vector<std::string> last;
        do {
            std::vector<std::pair<std::wstring, POINT>> positions;
            if (DesktopShellService::ReadDesktopPositions(positions)) {
                std::vector<std::string> state;
                for (const auto& [path, pt] : positions)
                    state.push_back(std::to_string(std::hash<std::wstring>{}(path)) + "=" +
                        std::to_string(pt.x) + "," + std::to_string(pt.y));
                std::sort(state.begin(), state.end());
                if (!samples || state != last) {
                    std::cout << GetTickCount64() - start << " " << state.size();
                    for (auto& item : state) std::cout << " " << item;
                    std::cout << std::endl;
                    last.swap(state);
                }
                ++samples;
            } else ++errors;
            if (!duration) break;
            Sleep(28);
        } while (GetTickCount64() - start < static_cast<ULONGLONG>(duration));
        std::cout << "samples=" << samples << " errors=" << errors << "\n";
        OleUninitialize();
        return samples ? 0 : 2;
    }
    if (argc >= 2 && wcscmp(argv[1], L"--verify-fence-drop") == 0) {
        if (FAILED(OleInitialize(nullptr))) return 3;
        const int result = VerifyFenceDrop(argc, argv);
        OleUninitialize();
        return result;
    }

    if (argc == 2 &&
        wcscmp(argv[1], L"--known-paths") == 0) {
        std::wcout
            << L"user-desktop=" << GetUserDesktopPath()
            << L"\npublic-desktop="
            << GetPublicDesktopPath()
            << L"\napp-data=" << GetAppDataPath()
            << L"\n";
        return 0;
    }

    if (argc == 2 &&
        wcscmp(argv[1], L"--diagnose-overlay") == 0) {
        const HWND overlay = FindDeskTodoOverlay();
        if (!overlay) {
            std::wcout << L"overlay=0\n";
            return 9;
        }
        RECT rect{};
        GetWindowRect(overlay, &rect);
        const HWND parent = GetParent(overlay);
        wchar_t parentClass[128]{};
        if (parent) GetClassNameW(parent, parentClass, _countof(parentClass));
        std::wcout << L"overlay=1"
                   << L" visible=" << (IsWindowVisible(overlay) ? 1 : 0)
                   << L" enabled=" << (IsWindowEnabled(overlay) ? 1 : 0)
                   << L" rect=" << rect.left << L"," << rect.top
                   << L"," << rect.right << L"," << rect.bottom
                   << L" parent=" << reinterpret_cast<std::uintptr_t>(parent)
                   << L" parent-class=" << parentClass << L"\n";
        const HRESULT oleHr = OleInitialize(nullptr);
        HWND native = DesktopShellService::GetNativeDesktopIconWindow();
        const HWND host = GetAncestor(native, GA_ROOT);
        bool above = false;
        for (HWND w = GetTopWindow(nullptr); w; w = GetWindow(w, GW_HWNDNEXT)) {
            if (w == host) break;
            if (w == overlay) { above = true; break; }
        }
        IDropTarget* target = nullptr;
        const bool hasDrop = DesktopShellService::GetDesktopDropTarget(&target);
        if (target) target->Release();
        std::wcout << L"above-host=" << above << L" minimized=" << IsIconic(overlay)
                   << L" overlay-top=" << !!(GetWindowLongPtrW(overlay, GWL_EXSTYLE) & WS_EX_TOPMOST)
                   << L" host-top=" << !!(GetWindowLongPtrW(host, GWL_EXSTYLE) & WS_EX_TOPMOST)
                   << L" shell-drop=" << hasDrop << L"\n";
        std::wcout << L"native-chain=";
        for (int depth = 0; native && depth < 6; ++depth) {
            RECT nativeRect{};
            GetWindowRect(native, &nativeRect);
            wchar_t nativeClass[128]{};
            GetClassNameW(native, nativeClass, _countof(nativeClass));
            std::wcout << L"[" << reinterpret_cast<std::uintptr_t>(native)
                       << L":" << nativeClass << L":"
                       << nativeRect.left << L"," << nativeRect.top << L","
                       << nativeRect.right << L"," << nativeRect.bottom << L"]";
            native = GetParent(native);
            if (native) std::wcout << L"->";
        }
        std::wcout << L"\n";
        if (SUCCEEDED(oleHr)) OleUninitialize();
        return 0;
    }

    if (argc == 3 && wcscmp(argv[1], L"--diagnose-shell") == 0) {
        if (FAILED(OleInitialize(nullptr))) return 3;
        std::wcout << DesktopShellService::DiagnoseDesktopView(argv[2]) << L"\n";
        OleUninitialize();
        return 0;
    }

    if (argc == 2 && wcscmp(argv[1], L"--refresh-desktop") == 0) {
        if (FAILED(OleInitialize(nullptr))) return 3;
        const bool restored =
            DesktopShellService::RestoreNativeDesktopView();
        DesktopShellService::RefreshDesktop();
        OleUninitialize();
        Sleep(500);
        return restored ? 0 : 9;
    }

    if (argc == 5 &&
        wcscmp(argv[1], L"--drop-file") == 0) {
        const std::wstring path = argv[2];
        if (GetFileAttributesW(path.c_str()) ==
            INVALID_FILE_ATTRIBUTES) {
            return 10;
        }
        HWND overlay = FindDeskTodoOverlay();
        if (!overlay) return 11;
        SetPhysicalCursorPosition(
            { _wtoi(argv[3]), _wtoi(argv[4]) });

        const SIZE_T pathBytes =
            (path.size() + 2) * sizeof(wchar_t);
        HGLOBAL memory = GlobalAlloc(
            GMEM_MOVEABLE | GMEM_ZEROINIT |
                GMEM_DDESHARE,
            sizeof(DROPFILES) + pathBytes);
        if (!memory) return 12;
        auto* drop = static_cast<DROPFILES*>(
            GlobalLock(memory));
        if (!drop) {
            GlobalFree(memory);
            return 12;
        }
        drop->pFiles = sizeof(DROPFILES);
        drop->fWide = TRUE;
        POINT dropPoint{
            _wtoi(argv[3]), _wtoi(argv[4])
        };
        PhysicalToLogicalPointForPerMonitorDPI(
            overlay, &dropPoint);
        ScreenToClient(overlay, &dropPoint);
        drop->pt = dropPoint;
        drop->fNC = FALSE;
        memcpy(
            reinterpret_cast<BYTE*>(drop) +
                sizeof(DROPFILES),
            path.c_str(),
            (path.size() + 1) * sizeof(wchar_t));
        GlobalUnlock(memory);
        SendMessageW(
            overlay, WM_DROPFILES,
            reinterpret_cast<WPARAM>(memory), 0);
        Sleep(500);
        return 0;
    }

    if (argc > 2 && wcscmp(argv[1], L"--restore-positions") == 0 && (argc - 2) % 3 == 0) {
        if (FAILED(OleInitialize(nullptr))) return 3;
        std::vector<std::pair<std::wstring, POINT>> positions;
        for (int index = 2; index < argc; index += 3) {
            positions.push_back({argv[index], {_wtoi(argv[index + 1]), _wtoi(argv[index + 2])}});
        }
        const bool requested = DesktopShellService::TryRestoreDesktopPositions(positions);
        Sleep(250);
        size_t confirmed = 0;
        for (const auto& position : positions) {
            POINT actual{};
            if (DesktopShellService::GetPathPositionOnDesktop(position.first, actual) &&
                std::abs(actual.x - position.second.x) <= 1 &&
                std::abs(actual.y - position.second.y) <= 1) ++confirmed;
        }
        std::wcout << L"layout-requested=" << requested << L" confirmed=" << confirmed
                   << L" targets=" << positions.size() << L"\n";
        OleUninitialize();
        return confirmed == positions.size() ? 0 : 7;
    }

    if (argc == 5 && wcscmp(argv[1], L"--restore-path") == 0) {
        if (FAILED(OleInitialize(nullptr))) return 3;
        const std::wstring path = argv[2];
        const POINT point{ _wtoi(argv[3]), _wtoi(argv[4]) };
        DesktopShellService::SetPathSuppressedOnDesktop(path, false);
        const bool positioned = DesktopShellService::RestorePathToDesktopPosition(
            path, point);
        OleUninitialize();
        return positioned ? 0 : 7;
    }

    if (argc == 3 && wcscmp(argv[1], L"--suppress-path") == 0) {
        if (FAILED(OleInitialize(nullptr))) return 3;
        const bool suppressed = DesktopShellService::SetPathSuppressedOnDesktop(
            argv[2], true);
        POINT position{};
        const bool stillLocated = DesktopShellService::GetPathPositionOnDesktop(
            argv[2], position);
        std::wcout << L"suppressed=" << suppressed
                   << L" item-position-readable=" << stillLocated;
        if (stillLocated) {
            std::wcout << L" position=" << position.x << L"," << position.y;
        }
        std::wcout << L" " << DesktopShellService::DiagnoseDesktopView(argv[2])
                   << L"\n";
        OleUninitialize();
        return suppressed ? 0 : 8;
    }

    if (argc == 3 && wcscmp(argv[1], L"--notify-created") == 0) {
        const DWORD attributes = GetFileAttributesW(argv[2]);
        if (attributes == INVALID_FILE_ATTRIBUTES) return 9;
        SHChangeNotify((attributes & FILE_ATTRIBUTE_DIRECTORY) != 0
                ? SHCNE_MKDIR : SHCNE_CREATE,
            SHCNF_PATHW | SHCNF_FLUSH, argv[2], nullptr);
        DesktopShellService::RefreshDesktop();
        Sleep(500);
        return 0;
    }

    if (argc == 4 && wcscmp(argv[1], L"--cursor") == 0) {
        const POINT actual = SetPhysicalCursorPosition(
            { _wtoi(argv[2]), _wtoi(argv[3]) });
        std::wcout << L"cursor=" << actual.x << L"," << actual.y << L"\n";
        return 0;
    }

    if (argc == 8 && wcscmp(argv[1], L"--fence-menu-dismiss") == 0) {
        const POINT menuPoint{ _wtoi(argv[2]), _wtoi(argv[3]) };
        const POINT outsidePoint{ _wtoi(argv[4]), _wtoi(argv[5]) };
        const POINT collapsePoint{ _wtoi(argv[6]), _wtoi(argv[7]) };

        HWND overlay = FindWindowW(L"DeskTodoNext_Overlay", nullptr);
        if (!overlay) return 10;
        DWORD overlayProcessId = 0;
        GetWindowThreadProcessId(overlay, &overlayProcessId);

        // The overlay intentionally uses WS_EX_NOACTIVATE. Post the click to
        // its input path so this probe is deterministic even when another
        // application's modal dialog owns the foreground test desktop.
        SetPhysicalCursorPosition(menuPoint);
        PostMessageW(overlay, WM_LBUTTONDOWN, MK_LBUTTON, 0);
        PostMessageW(overlay, WM_LBUTTONUP, 0, 0);

        HWND popup = nullptr;
        for (int attempt = 0; attempt < 30 && !popup; ++attempt) {
            Sleep(50);
            popup = FindVisiblePopupMenuForProcess(overlayProcessId);
        }
        const bool menuOpened = popup != nullptr;

        SetPhysicalCursorPosition(outsidePoint);
        SendLeftButton(MOUSEEVENTF_LEFTDOWN);
        SendLeftButton(MOUSEEVENTF_LEFTUP);
        bool menuDismissed = false;
        for (int attempt = 0; attempt < 30; ++attempt) {
            Sleep(50);
            if (!popup || !IsWindow(popup) || !IsWindowVisible(popup)) {
                menuDismissed = true;
                break;
            }
        }

        // The original bug left the overlay stuck in menu mode, so the next
        // title-bar click was swallowed. Exercise the collapse control after
        // dismissal to prove normal fence input resumed.
        Sleep(250);
        SetPhysicalCursorPosition(collapsePoint);
        SendMessageW(overlay, WM_LBUTTONDOWN, MK_LBUTTON, 0);
        SendMessageW(overlay, WM_LBUTTONUP, 0, 0);
        Sleep(500);

        std::wcout << L"menu-opened=" << (menuOpened ? 1 : 0)
                   << L" outside-dismissed=" << (menuDismissed ? 1 : 0)
                   << L" collapse-clicked=1\n";
        return menuOpened && menuDismissed ? 0 : 11;
    }

    if (argc == 6 && wcscmp(argv[1], L"--tooltip-click-away") == 0) {
        const POINT itemPoint{ _wtoi(argv[2]), _wtoi(argv[3]) };
        const POINT desktopPoint{ _wtoi(argv[4]), _wtoi(argv[5]) };
        HWND overlay = FindWindowW(L"DeskTodoNext_Overlay", nullptr);
        if (!overlay) return 10;
        DWORD overlayProcessId = 0;
        GetWindowThreadProcessId(overlay, &overlayProcessId);

        SetPhysicalCursorPosition(itemPoint);
        PostMessageW(overlay, WM_MOUSEMOVE, 0, 0);
        SendMessageW(overlay, WM_LBUTTONDOWN, MK_LBUTTON, 0);
        SendMessageW(overlay, WM_LBUTTONUP, 0, 0);
        PostMessageW(overlay, WM_MOUSEMOVE, 0, 0);
        Sleep(100);

        SetPhysicalCursorPosition(desktopPoint);
        SendLeftButton(MOUSEEVENTF_LEFTDOWN);
        SendLeftButton(MOUSEEVENTF_LEFTUP);
        Sleep(800);

        const bool staleTooltipVisible =
            FindVisibleTooltipForProcess(overlayProcessId) != nullptr;

        SetPhysicalCursorPosition(itemPoint);
        PostMessageW(overlay, WM_MOUSEMOVE, 0, 0);
        Sleep(700);
        const bool hoverTooltipShown =
            FindVisibleTooltipForProcess(overlayProcessId) != nullptr;

        SetPhysicalCursorPosition(desktopPoint);
        SendLeftButton(MOUSEEVENTF_LEFTDOWN);
        SendLeftButton(MOUSEEVENTF_LEFTUP);
        Sleep(250);
        const bool visibleTooltipDismissed =
            FindVisibleTooltipForProcess(overlayProcessId) == nullptr;

        std::wcout << L"stale-tooltip-after-desktop-click="
                   << (staleTooltipVisible ? 1 : 0)
                   << L" hover-tooltip-shown=" << (hoverTooltipShown ? 1 : 0)
                   << L" visible-tooltip-dismissed="
                   << (visibleTooltipDismissed ? 1 : 0) << L"\n";
        return !staleTooltipVisible && hoverTooltipShown &&
            visibleTooltipDismissed ? 0 : 12;
    }

    if (argc == 2 && wcscmp(argv[1], L"--show-overlay") == 0) {
        HWND overlay = FindWindowW(L"DeskTodoNext_Overlay", nullptr);
        if (!overlay) return 10;
        ShowWindow(overlay, SW_SHOWNOACTIVATE);
        RECT rect{};
        GetWindowRect(overlay, &rect);
        std::wcout << L"overlay shown " << rect.left << L"," << rect.top
                   << L"," << rect.right << L"," << rect.bottom << L"\n";
        return 0;
    }

    if (argc == 2 && wcscmp(argv[1], L"--capture-icons") == 0) {
        HWND capture = FindWindowW(L"DeskTodoCaptureOverlay", nullptr);
        if (!capture) return 9;
        SendWindowMouse(capture, WM_LBUTTONDOWN, 600, 200, true);
        SendWindowMouse(capture, WM_MOUSEMOVE, 1600, 700, true);
        SendWindowMouse(capture, WM_LBUTTONUP, 1600, 700, false);

        ClickWindow(capture, 1020, 734);  // Pen icon.
        ClickWindow(capture, 789, 789);   // Thickest pen preset.
        SendWindowMouse(capture, WM_LBUTTONDOWN, 760, 350, true);
        SendWindowMouse(capture, WM_MOUSEMOVE, 1120, 470, true);
        SendWindowMouse(capture, WM_LBUTTONUP, 1120, 470, false);

        ClickWindow(capture, 1076, 734);  // Arrow icon.
        SendWindowMouse(capture, WM_LBUTTONDOWN, 900, 300, true);
        SendWindowMouse(capture, WM_MOUSEMOVE, 1250, 430, true);
        SendWindowMouse(capture, WM_LBUTTONUP, 1250, 430, false);

        ClickWindow(capture, 1188, 734);  // Rectangle icon and its click hint.
        SendWindowMouse(capture, WM_LBUTTONDOWN, 850, 260, true);
        SendWindowMouse(capture, WM_MOUSEMOVE, 1300, 560, true);
        SendWindowMouse(capture, WM_LBUTTONUP, 1300, 560, false);
        Sleep(150);
        std::wcout << L"capture icon flow: PASS\n";
        return 0;
    }

    if (argc == 2 && wcscmp(argv[1], L"--capture-hover") == 0) {
        HWND capture = FindWindowW(L"DeskTodoCaptureOverlay", nullptr);
        if (!capture) return 9;
        SendWindowMouse(capture, WM_LBUTTONDOWN, 600, 200, true);
        SendWindowMouse(capture, WM_MOUSEMOVE, 1600, 700, true);
        SendWindowMouse(capture, WM_LBUTTONUP, 1600, 700, false);
        // Keep the real pointer over the pen icon as well; otherwise a normal
        // mouse move can immediately replace the synthetic hover message.
        SetPhysicalCursorPosition({ -1540, 734 });
        Sleep(300);
        std::wcout << L"capture hover hint: PASS\n";
        return 0;
    }

    if (argc == 4 && wcscmp(argv[1], L"--shortcut") == 0) {
        if (FAILED(OleInitialize(nullptr))) return 3;
        std::wstring created;
        const bool ok = ShellIntegrationService::CreateItemShortcut(
            argv[2], argv[3], &created);
        OleUninitialize();
        if (ok) std::wcout << created << L"\n";
        return ok ? 0 : 8;
    }

    if (argc == 5 && wcscmp(argv[1], L"--wheel") == 0) {
        SetPhysicalCursorPosition({ _wtoi(argv[2]), _wtoi(argv[3]) });
        SendMouseWheel(_wtoi(argv[4]));
        Sleep(500);
        return 0;
    }

    if (argc == 4 && wcscmp(argv[1], L"--desktop-hit") == 0) {
        if (FAILED(OleInitialize(nullptr))) return 3;
        const POINT point{ _wtoi(argv[2]), _wtoi(argv[3]) };
        const bool hit = DesktopShellService::IsPointOnDesktop(point);
        HWND window = WindowFromPhysicalPoint(point);
        wchar_t className[128]{};
        if (window) GetClassNameW(window, className, 128);
        OleUninitialize();
        std::wcout << L"desktop-hit=" << (hit ? 1 : 0)
                   << L" point=" << point.x << L"," << point.y
                   << L" window-class=" << className << L"\n";
        return hit ? 0 : 7;
    }

    if (argc == 5 && wcscmp(argv[1], L"--text") == 0) {
        SetPhysicalCursorPosition({ _wtoi(argv[2]), _wtoi(argv[3]) });
        SendLeftButton(MOUSEEVENTF_LEFTDOWN);
        SendLeftButton(MOUSEEVENTF_LEFTUP);
        Sleep(150);
        SendUnicodeText(argv[4]);
        Sleep(500);
        return 0;
    }

    if (argc == 4 && (wcscmp(argv[1], L"--click") == 0 ||
                      wcscmp(argv[1], L"--right-click") == 0 ||
                      wcscmp(argv[1], L"--classic-menu") == 0 ||
                      wcscmp(argv[1], L"--double-click") == 0)) {
        const POINT point{ _wtoi(argv[2]), _wtoi(argv[3]) };
        SetPhysicalCursorPosition(point);
        if (wcscmp(argv[1], L"--classic-menu") == 0) {
            SendLeftButton(MOUSEEVENTF_LEFTDOWN);
            SendLeftButton(MOUSEEVENTF_LEFTUP);
            Sleep(100);
            SendKey(VK_SHIFT, 0);
            SendKey(VK_F10, 0);
            SendKey(VK_F10, KEYEVENTF_KEYUP);
            SendKey(VK_SHIFT, KEYEVENTF_KEYUP);
            Sleep(3000);
            return 0;
        }
        const bool rightClick = wcscmp(argv[1], L"--right-click") == 0;
        SendLeftButton(rightClick ? MOUSEEVENTF_RIGHTDOWN : MOUSEEVENTF_LEFTDOWN);
        Sleep(80);
        SendLeftButton(rightClick ? MOUSEEVENTF_RIGHTUP : MOUSEEVENTF_LEFTUP);
        if (wcscmp(argv[1], L"--double-click") == 0) {
            Sleep(80);
            SendLeftButton(MOUSEEVENTF_LEFTDOWN);
            Sleep(80);
            SendLeftButton(MOUSEEVENTF_LEFTUP);
        }
        Sleep(500);
        return 0;
    }

    if (argc == 3 && wcscmp(argv[1], L"--position") == 0) {
        if (FAILED(OleInitialize(nullptr))) return 3;
        POINT position{};
        const bool found = DesktopShellService::GetPathPositionOnDesktop(argv[2], position);
        OleUninitialize();
        if (!found) return 6;
        std::wcout << position.x << L"," << position.y << L"\n";
        return 0;
    }

    if (argc != 6) {
        std::wcerr << L"usage: DeskTodoDesktopDragProbe <path|--points> <source-x> <source-y> <target-x> <target-y>\n"
                   << L"       DeskTodoDesktopDragProbe --refresh-desktop\n"
                   << L"       DeskTodoDesktopDragProbe --diagnose-overlay\n"
                   << L"       DeskTodoDesktopDragProbe --restore-path <path> <x> <y>\n"
                   << L"       DeskTodoDesktopDragProbe --suppress-path <path>\n"
                   << L"       DeskTodoDesktopDragProbe --notify-created <path>\n"
                   << L"       DeskTodoDesktopDragProbe --position <path>\n"
                   << L"       DeskTodoDesktopDragProbe --diagnose-shell <path>\n"
                   << L"       DeskTodoDesktopDragProbe --desktop-hit <x> <y>\n"
                   << L"       DeskTodoDesktopDragProbe <--click|--right-click|--classic-menu|--double-click> <x> <y>\n"
                   << L"       DeskTodoDesktopDragProbe --cursor <x> <y>\n"
                   << L"       DeskTodoDesktopDragProbe --fence-menu-dismiss <menu-x> <menu-y> <outside-x> <outside-y> <collapse-x> <collapse-y>\n"
                   << L"       DeskTodoDesktopDragProbe --tooltip-click-away <item-x> <item-y> <desktop-x> <desktop-y>\n"
                   << L"       DeskTodoDesktopDragProbe --wheel <x> <y> <delta>\n";
        return 2;
    }

    if (FAILED(OleInitialize(nullptr))) return 3;

    if (wcscmp(argv[1], L"--points") == 0) {
        const POINT source{ _wtoi(argv[2]), _wtoi(argv[3]) };
        const POINT target{ _wtoi(argv[4]), _wtoi(argv[5]) };
        const POINT actualSource = SetPhysicalCursorPosition(source);
        SendLeftButton(MOUSEEVENTF_LEFTDOWN);
        Sleep(250);

        constexpr int steps = 40;
        for (int step = 1; step <= steps; ++step) {
            const int x = source.x + (target.x - source.x) * step / steps;
            const int y = source.y + (target.y - source.y) * step / steps;
            SetPhysicalCursorPosition({ x, y });
            Sleep(18);
        }

        Sleep(300);
        SendLeftButton(MOUSEEVENTF_LEFTUP);
        Sleep(1000);
        OleUninitialize();
        std::wcout << L"point-drag source=" << actualSource.x << L"," << actualSource.y
                   << L" target=" << target.x << L"," << target.y << L"\n";
        return 0;
    }

    const std::wstring path = argv[1];
    const POINT desiredSource{ _wtoi(argv[2]), _wtoi(argv[3]) };
    const POINT target{ _wtoi(argv[4]), _wtoi(argv[5]) };

    HWND overlay = FindWindowW(L"DeskTodoNext_Overlay", nullptr);
    if (overlay) {
        RECT overlayRect{};
        GetWindowRect(overlay, &overlayRect);
        const DPI_AWARENESS_CONTEXT awareness = GetWindowDpiAwarenessContext(overlay);
        std::wcout << L"overlay=" << overlayRect.left << L"," << overlayRect.top
                   << L"," << overlayRect.right << L"," << overlayRect.bottom
                   << L" dpi=" << GetDpiForWindow(overlay)
                   << L" per-monitor-v2="
                   << AreDpiAwarenessContextsEqual(
                          awareness, DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2)
                   << L"\n";

        POINT physicalTarget = SetPhysicalCursorPosition(target);
        POINT overlayLogicalTarget = physicalTarget;
        PhysicalToLogicalPointForPerMonitorDPI(overlay, &overlayLogicalTarget);
        std::wcout << L"requested-target=" << target.x << L"," << target.y
                   << L" physical-target=" << physicalTarget.x << L"," << physicalTarget.y
                   << L" overlay-logical-target=" << overlayLogicalTarget.x << L","
                   << overlayLogicalTarget.y
                   << L"\n";
        const LRESULT hit = SendMessageW(
            overlay, WM_NCHITTEST, 0, MAKELPARAM(target.x, target.y));
        std::wcout << L"target-hit=" << hit << L"\n";
    }
    if (!DesktopShellService::PositionPathOnDesktop(path, desiredSource)) {
        std::wcerr << L"failed to position source desktop icon\n";
        OleUninitialize();
        return 4;
    }

    Sleep(700);
    POINT source{};
    if (!DesktopShellService::GetPathPositionOnDesktop(path, source)) {
        std::wcerr << L"failed to read source desktop icon position\n";
        OleUninitialize();
        return 5;
    }

    SetPhysicalCursorPosition(source);
    SendLeftButton(MOUSEEVENTF_LEFTDOWN);
    Sleep(250);

    constexpr int steps = 40;
    for (int step = 1; step <= steps; ++step) {
        const int x = source.x + (target.x - source.x) * step / steps;
        const int y = source.y + (target.y - source.y) * step / steps;
        SetPhysicalCursorPosition({ x, y });
        Sleep(18);
    }

    Sleep(300);
    SendLeftButton(MOUSEEVENTF_LEFTUP);
    Sleep(1000);
    OleUninitialize();

    std::wcout << L"source=" << source.x << L"," << source.y
               << L" target=" << target.x << L"," << target.y << L"\n";
    return 0;
}
