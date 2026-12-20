#pragma once

#include "Models/Fence.h"

// Keep all model/input coordinates in physical screen pixels. Only the
// layered popup and its backing stores use the compact local coordinate space.
inline RECT OverlayBounds(const RECT& desktop, const std::vector<Fence>& fences,
                          bool visible, bool manipulating) {
    // Snap lines and drag ghosts can cross the entire desktop. Use one
    // stable buffer for the gesture instead of reallocating on every move.
    if (manipulating) return desktop;
    RECT content{};
    if (visible) {
        for (const auto& fence : fences) {
            RECT clipped{};
            if (!fence.monitorOnline ||
                !IntersectRect(&clipped, &desktop, &fence.rect)) continue;
            UnionRect(&content, &content, &clipped);
        }
    }
    // Retain the message/owner HWND even if only managed widgets are visible.
    if (IsRectEmpty(&content)) return {0, 0, 1, 1};
    InflateRect(&content, 16, 16); // same margin as the dirty-frame path
    RECT surface{};
    IntersectRect(&surface, &desktop, &content);
    return surface;
}
