#include "Window/OcrResultWindow.h"
#include <Windows.h>
#include <atomic>
#include <chrono>
#include <iostream>
#include <thread>

int main() {
    const DWORD uiThread = GetCurrentThreadId();
    for (bool quit : {false, true}) {
        HWND result = nullptr;
        std::thread driver([&] {
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
            while (!result && std::chrono::steady_clock::now() < deadline) {
                EnumThreadWindows(uiThread, [](HWND window, LPARAM data) -> BOOL {
                    if (GetDlgItem(window, 5101) && IsWindowVisible(window)) {
                        *reinterpret_cast<HWND*>(data) = window; return FALSE;
                    }
                    return TRUE;
                }, reinterpret_cast<LPARAM>(&result));
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
            // Wait for the test window to dispatch messages after ShowWindow.
            // Activation may briefly enter a nested system message loop.
            if (result) {
                DWORD_PTR ignored{};
                SendMessageTimeoutW(result, WM_NULL, 0, 0, SMTO_ABORTIFHUNG, 2000, &ignored);
            }
            if (quit || !result) PostThreadMessageW(uiThread, WM_QUIT, 7, 0);
            else PostMessageW(result, WM_CLOSE, 0, 0);
        });
        OcrResultWindow::Show(nullptr, L"DESKTODO OCR 12345\r\n文字识别测试");
        driver.join();
        if (!result || IsWindow(result)) {
            std::cerr << "OCR test window not opened or not destroyed, quit=" << quit << "\n";
            return 1;
        }
        if (quit) {
            MSG message{};
            // PostQuitMessage generates WM_QUIT once pending posted messages
            // have drained. Exercise the real outer loop, including any
            // activation/IME messages left behind by DestroyWindow.
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
            while (std::chrono::steady_clock::now() < deadline) {
                if (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
                    if (message.message == WM_QUIT) break;
                    TranslateMessage(&message);
                    DispatchMessageW(&message);
                } else {
                    MsgWaitForMultipleObjectsEx(0, nullptr, 25, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
                }
            }
            if (message.message != WM_QUIT || message.wParam != 7) {
                std::cerr << "Expected forwarded WM_QUIT(7), received " << message.message << "/" << message.wParam << "\n";
                return 1;
            }
        }
    }
    std::cout << "OCR result window: normal close and process quit preserve window lifetime and quit message.\n";
    return 0;
}
