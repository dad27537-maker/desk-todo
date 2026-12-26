#pragma once

#include <Windows.h>
#include <array>
#include <algorithm>

enum class CaptureAction {
    None,
    Cancel,
    Pin,
    Save,
    Copy,
    Ocr,
    LatexOcr,
    Move,
    Pen,
    Arrow,
    Text,
    Rectangle,
    Clear,
    Translate,
    Undo,
    Redo
};

inline constexpr std::array<CaptureAction, 15> ToolbarActions{
    CaptureAction::Rectangle, CaptureAction::Arrow, CaptureAction::Pen, CaptureAction::Text,
    CaptureAction::Move, CaptureAction::Undo, CaptureAction::Redo, CaptureAction::Clear,
    CaptureAction::Ocr, CaptureAction::LatexOcr, CaptureAction::Translate,
    CaptureAction::Pin, CaptureAction::Save, CaptureAction::Cancel, CaptureAction::Copy
};

struct CaptureToolbarLayout {
    RECT bounds{};
    bool above = false;
    std::array<RECT, ToolbarActions.size()> buttons{};
};

struct CapturePropertyLayout {
    RECT bounds{};
    RECT fontButton{};
    std::array<RECT, 5> widthButtons{};
    std::array<RECT, 7> colorButtons{};
};

namespace CaptureToolbar {

inline CaptureToolbarLayout Build(const RECT& selection, const RECT& screen,
                                  int width = 660, int height = 44, int gap = 8) {
    CaptureToolbarLayout layout;
    width = (std::min<LONG>)(width, (std::max)(1L, screen.right - screen.left - 2 * gap));
    LONG left = selection.right - width;
    LONG top = selection.bottom + gap;
    if (top + height > screen.bottom) top = selection.top - gap - height;
    if (top < screen.top) top = (std::max)(screen.top, screen.bottom - height - gap);
    if (left + width > screen.right) left = screen.right - width - gap;
    if (left < screen.left) left = screen.left + gap;
    layout.bounds = { left, top, left + width, top + height };
    layout.above = layout.bounds.bottom <= selection.top;
    const LONG buttonWidth = width / static_cast<LONG>(layout.buttons.size());
    for (size_t index = 0; index < layout.buttons.size(); ++index) {
        layout.buttons[index] = {
            left + static_cast<LONG>(index) * buttonWidth,
            top,
            index + 1 == layout.buttons.size() ? left + width
                                               : left + static_cast<LONG>(index + 1) * buttonWidth,
            top + height
        };
    }
    return layout;
}

inline CaptureAction HitTest(const CaptureToolbarLayout& layout, POINT point) {
    for (size_t index = 0; index < layout.buttons.size(); ++index) {
        if (PtInRect(&layout.buttons[index], point)) return ToolbarActions[index];
    }
    return CaptureAction::None;
}

inline CapturePropertyLayout BuildProperty(const CaptureToolbarLayout& toolbar,
                                           const RECT& screen,
                                           bool showFont,
                                           int height = 46,
                                           int gap = 8) {
    CapturePropertyLayout layout;
    const LONG ideal = showFont ? 600L : 440L;
    const LONG width = (std::min)(ideal, (std::max)(1L, screen.right - screen.left - 2 * gap));
    LONG left = (toolbar.bounds.left + toolbar.bounds.right - width) / 2;
    LONG top = toolbar.bounds.bottom + gap;
    if (toolbar.above && toolbar.bounds.top >= screen.top + height + gap)
        top = toolbar.bounds.top - gap - height;
    if (top + height > screen.bottom) top = toolbar.bounds.top - gap - height;
    if (top < screen.top) top = screen.top + gap;
    if (left + width > screen.right) left = screen.right - width - gap;
    if (left < screen.left) left = screen.left + gap;
    layout.bounds = { left, top, left + width, top + height };

    LONG cursor = left + 10;
    if (showFont) {
        layout.fontButton = { cursor, top + 7, cursor + 152, top + height - 7 };
        cursor += 160;
    }
    for (size_t index = 0; index < layout.widthButtons.size(); ++index) {
        layout.widthButtons[index] = { cursor, top + 7, cursor + 38, top + height - 7 };
        cursor += 40;
    }
    cursor += 8;
    for (size_t index = 0; index < layout.colorButtons.size(); ++index) {
        layout.colorButtons[index] = { cursor, top + 9, cursor + 28, top + height - 9 };
        cursor += 30;
    }
    if (width < ideal) {
        auto fit = [&](RECT& r) {
            r.left = left + MulDiv(r.left - left, width, ideal);
            r.right = left + MulDiv(r.right - left, width, ideal);
        };
        if (showFont) fit(layout.fontButton);
        for (auto& r : layout.widthButtons) fit(r);
        for (auto& r : layout.colorButtons) fit(r);
    }
    return layout;
}

inline RECT HintBounds(const RECT& button, RECT stack, const RECT& screen, LONG width) {
    width = (std::min)(width, (std::max)(1L, screen.right - screen.left - 8));
    const LONG left = (std::clamp)((button.left + button.right - width) / 2, screen.left + 4,
        (std::max)(screen.left + 4, screen.right - width - 4));
    LONG top = stack.top - 38;
    if (top < screen.top + 4) top = stack.bottom + 8;
    if (top + 30 > screen.bottom) return {};
    return {left, top, left + width, top + 30};
}

}
