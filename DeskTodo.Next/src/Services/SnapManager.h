#pragma once
#include <string>
#include <vector>
#include <optional>
#include <Windows.h>
#include "Models/SnapCommon.h"
#include "Models/Fence.h"
#include "Services/MonitorService.h"

constexpr int SNAP_THRESHOLD = 10;

class SnapManager {
public:
    SnapResult ApplySnap(
        const std::wstring& movingFenceId,
        const RECT& proposedRect,
        const std::vector<Fence>& fences,
        const MonitorService::DisplayTopologySnapshot& topology,
        FenceSnapMode mode = FenceSnapMode::Spaced,
        ResizeEdge resize = ResizeEdge::None
    );

    void Clear();

private:
    std::optional<SnapCandidate> stickyX, stickyY;
    std::wstring sessionFenceId, sessionMonitorId;
};
