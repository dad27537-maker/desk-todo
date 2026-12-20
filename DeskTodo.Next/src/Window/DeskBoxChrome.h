#pragma once
#include <Windows.h>

namespace DeskBoxChrome {
inline constexpr COLORREF Surface = RGB(255, 255, 255);
inline constexpr COLORREF Canvas = RGB(243, 245, 248);
inline constexpr COLORREF Edge = RGB(218, 224, 232);
inline constexpr COLORREF Ink = RGB(32, 42, 57);
inline constexpr COLORREF Secondary = RGB(83, 99, 119);
inline constexpr COLORREF Accent = RGB(0, 103, 192);
inline constexpr COLORREF Pressed = RGB(0, 80, 154);
inline constexpr COLORREF Selected = RGB(225, 239, 253);
inline constexpr COLORREF Hover = RGB(237, 241, 246);

// The capture buffer DC lives across paints. Leave its objects and colors intact.
inline void Tile(HDC dc, RECT bounds, COLORREF fill, COLORREF border, int radius = 6) {
    auto brush = SelectObject(dc, GetStockObject(DC_BRUSH));
    auto pen = SelectObject(dc, GetStockObject(DC_PEN));
    auto previousFill = SetDCBrushColor(dc, fill);
    auto previousBorder = SetDCPenColor(dc, border);
    RoundRect(dc, bounds.left, bounds.top, bounds.right, bounds.bottom, radius * 2, radius * 2);
    SetDCPenColor(dc, previousBorder);
    SetDCBrushColor(dc, previousFill);
    SelectObject(dc, pen);
    SelectObject(dc, brush);
}
}
