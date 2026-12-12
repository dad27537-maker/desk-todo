#include "SnapManager.h"
#include <algorithm>
#include <tuple>

namespace {

long long IntersectionArea(const RECT& first, const RECT& second) {
    const LONG left = (std::max)(first.left, second.left);
    const LONG top = (std::max)(first.top, second.top);
    const LONG right = (std::min)(first.right, second.right);
    const LONG bottom = (std::min)(first.bottom, second.bottom);
    if (right <= left || bottom <= top) return 0;
    return static_cast<long long>(right - left) * (bottom - top);
}

const MonitorService::MonitorSnapshot* FindFenceMonitor(
    const MonitorService::DisplayTopologySnapshot& topology,
    const RECT& rect) {
    const MonitorService::MonitorSnapshot* best = nullptr;
    long long bestArea = 0;
    for (const auto& monitor : topology.monitors) {
        const long long area = IntersectionArea(rect, monitor.monitorRect);
        if (area > bestArea) {
            best = &monitor;
            bestArea = area;
        }
    }
    return bestArea > 0 ? best : nullptr;
}

// Evaluate each axis from the unsnapped pointer position. Retaining the
// previous match only while it remains a candidate also handles lost targets.
struct AxisMatch {
    std::optional<SnapCandidate> best;
    std::tuple<int, int, int, int, int> score{};
};

std::optional<SnapCandidate> ResolveAxis(
    bool x, const RECT& rect, const std::wstring& movingId,
    const std::vector<Fence>& fences, const MonitorService::DisplayTopologySnapshot& topology,
    const MonitorService::MonitorSnapshot* monitor, FenceSnapMode mode, ResizeEdge resize,
    const std::optional<SnapCandidate>& previous) {
    const bool classic = mode == FenceSnapMode::Classic;
    const UINT dpi = monitor ? (x ? monitor->dpiX : monitor->dpiY) : 96;
    const int spacing = mode == FenceSnapMode::Spaced ? MulDiv(5, dpi, 96) : 0;
    const int engage = classic ? SNAP_THRESHOLD - 1 : MulDiv(8, dpi, 96);
    const int release = MulDiv(12, dpi, 96);
    const bool move = resize == ResizeEdge::None;
    const bool nearEdge = move || HasResizeEdge(resize, x ? ResizeEdge::Left : ResizeEdge::Top);
    const bool farEdge = move || HasResizeEdge(resize, x ? ResizeEdge::Right : ResizeEdge::Bottom);
    if (!nearEdge && !farEdge) return {};
    const int start = x ? rect.left : rect.top, end = x ? rect.right : rect.bottom;
    AxisMatch match;
    auto consider = [&](SnapType type, int from, int to, const std::wstring& id,
                        const RECT& target, int priority) {
        const int distance = std::abs(to - from);
        const bool held = move && !classic && previous && previous->type == type &&
            previous->targetFenceId == id && previous->targetValue == to;
        if (distance > (held ? release : engage)) return;
        const int a = x ? rect.top : rect.left, b = x ? rect.bottom : rect.right;
        const int c = x ? target.top : target.left, d = x ? target.bottom : target.right;
        const auto score = std::make_tuple(held ? 0 : 1, distance, classic ? 0 : priority,
            classic ? 0 : (std::max)({0, a - d, c - b}),
            classic ? 0 : std::abs((a + (b-a)/2) - (c + (d-c)/2)));
        if (match.best && score >= match.score) return;
        match.score = score;
        match.best = SnapCandidate{x ? SnapAxis::Vertical : SnapAxis::Horizontal,
            type, from, to, distance, id, target};
    };
    for (const auto& fence : fences) {
        if (fence.id == movingId) continue;
        if (monitor) {
            if (FindFenceMonitor(topology, fence.rect) != monitor) continue;
            if (!fence.monitorOnline && fence.monitorPlacement.valid &&
                !MonitorService::FindMonitorById(topology, fence.monitorPlacement.monitorId)) continue;
        } else if (!topology.monitors.empty() || !fence.monitorOnline) continue;

        const int first = x ? fence.rect.left : fence.rect.top;
        const int last = x ? fence.rect.right : fence.rect.bottom;
        if (nearEdge) {
            consider(x ? SnapType::LeftToLeft : SnapType::TopToTop, start, first, fence.id, fence.rect, 2);
            consider(x ? SnapType::LeftToRight : SnapType::TopToBottom, start, last + spacing, fence.id, fence.rect, 1);
        }
        if (farEdge) {
            consider(x ? SnapType::RightToLeft : SnapType::BottomToTop, end, first - spacing, fence.id, fence.rect, 1);
            consider(x ? SnapType::RightToRight : SnapType::BottomToBottom, end, last, fence.id, fence.rect, 2);
        }
        if (classic) consider(x ? SnapType::CenterXToCenterX : SnapType::CenterYToCenterY,
            start + (end-start)/2, first + (last-first)/2, fence.id, fence.rect, 3);
    }
    if (!classic && monitor) {
        const RECT& work = monitor->workArea;
        // Screen edge guides are only as long as the moving card.
        if (nearEdge) consider(x ? SnapType::DesktopLeft : SnapType::DesktopTop,
            start, x ? work.left : work.top, L"", rect, 0);
        if (farEdge) consider(x ? SnapType::DesktopRight : SnapType::DesktopBottom,
            end, x ? work.right : work.bottom, L"", rect, 0);
    }
    return match.best;
}

SnapLine BuildSnapLine(
    const SnapCandidate& candidate,
    const RECT& snappedRect)
{
    SnapLine line;
    line.visible = true;
    line.axis = candidate.axis;
    line.type = candidate.type;
    line.targetFenceId = candidate.targetFenceId;

    const RECT& target = candidate.targetFenceId.empty() ? snappedRect : candidate.targetRect;
    if (candidate.axis == SnapAxis::Vertical) {
        int x = candidate.targetValue;
        line.start = {
            x,
            (std::min)(snappedRect.top, target.top)
        };
        line.end = {
            x,
            (std::max)(snappedRect.bottom, target.bottom)
        };
    } else if (candidate.axis == SnapAxis::Horizontal) {
        int y = candidate.targetValue;
        line.start = {
            (std::min)(snappedRect.left, target.left),
            y
        };
        line.end = {
            (std::max)(snappedRect.right, target.right),
            y
        };
    }

    return line;
}

} // namespace

SnapResult SnapManager::ApplySnap(const std::wstring& movingId, const RECT& rect,
    const std::vector<Fence>& fences, const MonitorService::DisplayTopologySnapshot& topology,
    FenceSnapMode mode, ResizeEdge resize) {
    SnapResult result;
    result.snappedRect = rect;
    if (mode == FenceSnapMode::Free || (mode == FenceSnapMode::Classic && resize != ResizeEdge::None)) {
        Clear();
        return result;
    }
    const auto* monitor = FindFenceMonitor(topology, rect);
    const std::wstring monitorId = monitor ? monitor->stableId : L"";
    if (sessionMonitorId != monitorId || sessionFenceId != movingId) {
        Clear();
        sessionMonitorId = monitorId;
        sessionFenceId = movingId;
    }
    stickyX = ResolveAxis(true, rect, movingId, fences, topology, monitor, mode, resize, stickyX);
    stickyY = ResolveAxis(false, rect, movingId, fences, topology, monitor, mode, resize, stickyY);
    result.snappedX = stickyX.has_value();
    result.snappedY = stickyY.has_value();
    if (stickyX) result.offsetX = stickyX->targetValue - stickyX->sourceValue;
    if (stickyY) result.offsetY = stickyY->targetValue - stickyY->sourceValue;
    if (resize == ResizeEdge::None) {
        OffsetRect(&result.snappedRect, result.offsetX, result.offsetY);
    } else {
        if (HasResizeEdge(resize, ResizeEdge::Left)) result.snappedRect.left += result.offsetX;
        if (HasResizeEdge(resize, ResizeEdge::Right)) result.snappedRect.right += result.offsetX;
        if (HasResizeEdge(resize, ResizeEdge::Top)) result.snappedRect.top += result.offsetY;
        if (HasResizeEdge(resize, ResizeEdge::Bottom)) result.snappedRect.bottom += result.offsetY;
    }
    if (stickyX) result.lines.push_back(BuildSnapLine(*stickyX, result.snappedRect));
    if (stickyY) result.lines.push_back(BuildSnapLine(*stickyY, result.snappedRect));
    return result;
}

void SnapManager::Clear() {
    stickyX.reset();
    stickyY.reset();
    sessionMonitorId.clear();
    sessionFenceId.clear();
}
