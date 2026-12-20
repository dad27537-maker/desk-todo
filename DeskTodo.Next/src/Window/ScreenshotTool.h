#pragma once

#include <Windows.h>
#include <commctrl.h>
#include <string>
#include <vector>
#include <atomic>
#include <memory>
#include <thread>
#include <variant>

#include "Models/CaptureToolbar.h"

struct ScreenshotHotkeyConfig {
    UINT virtualKey = 'A';
    BYTE flags = HOTKEYF_CONTROL | HOTKEYF_SHIFT;
};

ScreenshotHotkeyConfig LoadScreenshotHotkeyConfig();
bool SaveScreenshotHotkeyConfig(const ScreenshotHotkeyConfig& config);
UINT ScreenshotHotkeyModifiers(const ScreenshotHotkeyConfig& config);

class ScreenshotTool {
public:
    explicit ScreenshotTool(HINSTANCE instance);
    ~ScreenshotTool();

    bool StartCapture(bool directTranslation=false);
    void Destroy();

private:
    friend struct ScreenshotOcrTestAccess;
    struct OcrWork {
        std::atomic<bool> complete{false};
        bool latex = false;
        bool success = false;
        std::wstring text, error;
    };
    std::unique_ptr<OcrWork> ocrWork_;
    std::thread ocrThread_;
    void FinishOcr();
    struct Stroke { std::vector<POINT> points; COLORREF color{}; int width = 3; };
    struct ArrowMark { POINT start{}; POINT end{}; COLORREF color{}; int width = 3; };
    struct TextMark {
        POINT position{};
        std::wstring text;
        std::wstring fontName = L"Microsoft YaHei UI";
        COLORREF color{};
        int size = 24;
    };
    struct RectangleMark { POINT start{}; POINT end{}; COLORREF color{}; int width = 3; };
    HINSTANCE instance_ = nullptr;
    HWND captureWindow_ = nullptr;
    struct Pin {
        ScreenshotTool* owner = nullptr;
        HWND window = nullptr;
        HBITMAP bitmap = nullptr;
        bool dragging = false;
        bool hovered = false;
        POINT start{};
        RECT bounds{};
        SIZE size{};
        double scale = 1.0;
        ~Pin() { if (bitmap) DeleteObject(bitmap); }
    };
    std::vector<std::unique_ptr<Pin>> pins_;
    HBITMAP screenBitmap_ = nullptr;
    HDC captureBufferDc_ = nullptr;
    HBITMAP captureBufferBitmap_ = nullptr;
    HGDIOBJ captureBufferOld_ = nullptr;
    SIZE captureBufferSize_{};
    RECT virtualScreen_{};
    RECT selection_{};
    POINT selectionStart_{};
    POINT cursorPosition_{};
    bool cursorPositionValid_ = false;
    bool selecting_ = false;
    bool directTranslation_=false;
    HWND hiddenEditor_=nullptr;
    bool selectionReady_ = false;
    std::wstring lastSavedPath_;
    bool lastSaveSucceeded_ = false;
    bool saving_ = false;
    std::wstring lastSaveDirectory_;
    CaptureAction activeTool_ = CaptureAction::Move;
    using Mark = std::variant<Stroke, ArrowMark, RectangleMark, TextMark>;
    std::vector<Mark> marks_;
    std::vector<Mark> redo_;
    bool editingText_ = false;
    ULONG_PTR graphicsToken_ = 0;
    void CommitText();
    RECT ToolbarScreen() const;
    bool annotating_ = false;
    bool movingSelection_ = false;
    unsigned resizingEdges_ = 0;
    POINT actionStart_{};
    RECT moveStartSelection_{};
    std::wstring pendingText_;
    POINT pendingTextPosition_{};
    COLORREF penColor_ = RGB(234, 82, 92);
    int penWidth_ = 4;
    COLORREF arrowColor_ = RGB(234, 82, 92);
    int arrowWidth_ = 4;
    COLORREF rectangleColor_ = RGB(234, 82, 92);
    int rectangleWidth_ = 4;
    COLORREF textColor_ = RGB(234, 82, 92);
    int textSize_ = 24;
    int textFontIndex_ = 0;
    CaptureAction clickedHintAction_ = CaptureAction::None;
    CaptureAction hoveredHintAction_ = CaptureAction::None;

    bool RegisterClasses();
    bool CaptureVirtualScreen();
    bool EnsureCaptureBuffer(HDC reference, int width, int height);
    void DestroyCaptureBuffer();
    void CancelCapture();
    void CompleteCapture();
    void PaintCapture(HDC dc);
    void PaintCaptureToolbar(HDC dc);
    void PaintCaptureProperties(HDC dc, const CapturePropertyLayout& layout);
    void PaintCaptureHint(HDC dc, const CaptureToolbarLayout& toolbar, RECT stack, RECT screen);
    void PaintMagnifier(HDC dc);
    void PaintAnnotations(HDC dc, POINT origin = {});
    void PaintPin(Pin& pin, HDC dc);
    HBITMAP CreateSelectionBitmap();
    void ExecuteCaptureAction(CaptureAction action);
    bool HandlePropertyClick(POINT screenPoint);
    bool IsStyleToolActive() const;
    void UpdateCaptureCursor(POINT screenPoint);
    bool CopyToClipboard(HBITMAP bitmap, HWND owner = nullptr);
    bool SavePng(HBITMAP bitmap, const std::wstring& path);
    bool SaveBitmapAs(HBITMAP bitmap, HWND owner);
    bool SavePinnedAs(Pin& pin);
    std::wstring CreateSavePath() const;
    void ShowPinnedBitmap(HBITMAP bitmap, const RECT& sourceRegion);
    void ResizePin(Pin& pin, double scale);

    static LRESULT CALLBACK CaptureWindowProc(HWND, UINT, WPARAM, LPARAM);
    static LRESULT CALLBACK PinWindowProc(HWND, UINT, WPARAM, LPARAM);
    LRESULT OnCaptureMessage(UINT, WPARAM, LPARAM);
    LRESULT OnPinMessage(Pin& pin, UINT, WPARAM, LPARAM);
};
