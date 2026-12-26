#include <Windows.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>
#include <unordered_map>

#include "Models/Fence.h"
#include "Rendering/OverlayBounds.h"
#include "Models/PomodoroTimer.h"
#include "Models/TodoList.h"
#include "Models/CaptureRegion.h"
#include "Models/CaptureToolbar.h"
#include "Components/BlackHole/BlackHoleComponent.h"
#include "Window/SettingsWindowLayout.h"
#include "Services/FileMoveService.h"
#include "Services/GridLayoutService.h"
#include "Services/ConfigService.h"
#include "Services/DesktopIconLayoutService.h"
#include "Services/DesktopShellService.h"
#include "Services/DesktopLayerSession.h"
#include "Services/ExplorerDesktopDrop.h"
#include "Services/DesktopOrganization.h"
#include "Services/MonitorService.h"
#include "Services/SnapManager.h"
#include "Services/ShellIntegrationService.h"
#include "Utils/JsonUtils.h"
#include "App/AppCommand.h"
#include "Models/WidgetPlacement.h"
#include "Services/AtomicFile.h"
#include "Utils/LaunchArguments.h"
#include <shellapi.h>
#include <ShlObj.h>

namespace fs = std::filesystem;

namespace {

int failures = 0;
int checks = 0;
std::unordered_map<std::wstring, POINT> recoveryPositions;
std::unordered_map<std::wstring, int> recoveryWrites;
std::wstring recoveryFailure;
std::vector<std::pair<std::wstring, POINT>> recoveryBatchPositions;
int recoveryBatchCalls = 0;
std::vector<std::pair<LONG, std::wstring>> shellEvents;

void WINAPI RecordShellEvent(LONG event, UINT, const void* path, const void*) {
    shellEvents.emplace_back(event, static_cast<const wchar_t*>(path));
}

bool ReadRecoveryGrid(POINT& spacing, std::vector<POINT>& occupied) {
    spacing = {100, 100};
    occupied = {{21, 102}, {21, 202}}; // This PC and Recycle Bin
    for (const auto& entry : recoveryPositions) occupied.push_back(entry.second);
    return true;
}

bool QueueRecoveryPositions(const std::vector<std::pair<std::wstring, POINT>>& positions) {
    ++recoveryBatchCalls;
    recoveryBatchPositions = positions;
    // Explorer can accept a positioning request before applying its layout.
    return true;
}

bool ReadRecoveryPosition(const std::wstring& path, POINT& point) {
    const auto found = recoveryPositions.find(path);
    if (found == recoveryPositions.end()) return false;
    point = found->second;
    return true;
}

bool WriteRecoveryPosition(const std::wstring& path, POINT point) {
    ++recoveryWrites[path];
    if (path == recoveryFailure) return false;
    recoveryPositions[path] = point;
    return true;
}

void Check(bool condition, const char* message) {
    ++checks;
    if (condition) return;
    ++failures;
    std::cerr << "FAIL: " << message << '\n';
}

void WriteText(const fs::path& path, const std::string& value) {
    std::ofstream stream(path, std::ios::binary);
    stream << value;
}

std::string ReadText(const fs::path& path) {
    std::ifstream stream(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(stream),
                       std::istreambuf_iterator<char>());
}

class FakeBlackHoleBackend final : public BlackHole::IBlackHoleRenderBackend {
public:
    bool Initialize(const BlackHole::SurfaceDescriptor&) override {
        initialized = true;
        return true;
    }
    bool Resize(uint32_t, uint32_t, float) override { return true; }
    bool Render(const BlackHole::Settings& value, const BlackHole::FrameContext&,
                BlackHole::FrameStats& stats) override {
        ++renderCount;
        lastSettings = value;
        stats.gpuMilliseconds = 4.0f;
        stats.effectiveRenderScale = value.renderScale;
        return true;
    }
    bool CopyFramePixels(std::vector<uint8_t>&, uint32_t&, uint32_t&) override {
        return false;
    }
    void Suspend() override { suspended = true; }
    void Resume() override { suspended = false; }
    void Shutdown() override { shutdown = true; }

    bool initialized = false;
    bool suspended = false;
    bool shutdown = false;
    int renderCount = 0;
    BlackHole::Settings lastSettings{};
};

struct SettingsMonitorCheck {
    int monitorCount = 0;
    bool allFit = true;
};

BOOL CALLBACK CheckSettingsOnMonitor(HMONITOR monitor, HDC, LPRECT, LPARAM data) {
    auto* check = reinterpret_cast<SettingsMonitorCheck*>(data);
    MONITORINFO info{ sizeof(info) };
    if (!check || !GetMonitorInfoW(monitor, &info)) return TRUE;
    ++check->monitorCount;
    const POINT center{ (info.rcWork.left + info.rcWork.right) / 2,
                        (info.rcWork.top + info.rcWork.bottom) / 2 };
    const auto placement = SettingsWindowLayout::FitToWorkArea(info.rcWork, center);
    check->allFit = check->allFit &&
        placement.rect.left >= info.rcWork.left &&
        placement.rect.right <= info.rcWork.right &&
        placement.rect.top >= info.rcWork.top &&
        placement.rect.bottom <= info.rcWork.bottom;
    return TRUE;
}

}

int main() {
    {
        const RECT screen{-2560, -200, 2560, 1440};
        std::vector<Fence> widgets(3);
        widgets[0].rect = {945, 29, 1486, 309};
        widgets[1].rect = {1650, 29, 1810, 412};
        widgets[2].rect = {-2580, -210, -2180, 250};
        widgets[2].monitorOnline = false;
        const RECT primarySurface{929, 13, 1826, 428};
        const RECT spanning{-2560, -200, 1826, 428};
        const RECT minimal{0, 0, 1, 1};
        auto matches = [&](const RECT& expected, bool visible, bool dragging) {
            const RECT actual = OverlayBounds(screen, widgets, visible, dragging);
            return EqualRect(&actual, &expected);
        };
        Check(matches(primarySurface, true, false), "idle surface ignores offline monitors");
        Check(matches(screen, true, true) && matches(primarySurface, true, false),
              "cross-screen gesture expands once and releases the large surface on drop");
        widgets[2].monitorOnline = true;
        Check(matches(spanning, true, false), "reconnected monitor clips to negative desktop bounds");
        Check(matches(minimal, false, false), "hidden widgets preserve a minimal message window");
        widgets.clear();
        Check(matches(minimal, true, false), "managed-only layout needs no full-screen buffer");
    }
    const HWND peer = reinterpret_cast<HWND>(static_cast<INT_PTR>(42));
    Check(DesktopLayerSession::InsertionAnchor(peer, false, false) == peer &&
          DesktopLayerSession::InsertionAnchor(peer, true, false) == HWND_TOP &&
          DesktopLayerSession::InsertionAnchor(nullptr, false, true) == HWND_TOPMOST &&
          DesktopLayerSession::InsertionAnchor(peer, true, true) == peer,
          "show-desktop follows the host band without covering applications after restore");
    const std::vector<std::wstring> roots{LR"(E:\Downloads\)"};
    Check(DesktopTransfer::FromMappedFolder(roots, {LR"(e:\downloads\Folder)", LR"(E:\Downloads\a.txt)"}) &&
          !DesktopTransfer::FromMappedFolder(roots, {LR"(E:\Downloads2\a.txt)"}) &&
          !DesktopTransfer::FromMappedFolder(roots, {LR"(E:\Downloads\sub\a.txt)"}) &&
          !DesktopTransfer::FromMappedFolder(roots, {LR"(E:\Downloads\a.txt)", LR"(C:\a.txt)"}) &&
          !DesktopTransfer::FromMappedFolder(roots, {}),
          "only an unmixed drag from the direct mapped directory can override Windows copy");
    constexpr DWORD both = DROPEFFECT_COPY | DROPEFFECT_MOVE;
    Check(DesktopTransfer::ResolveKeys(true, MK_LBUTTON, both) == (MK_LBUTTON | MK_SHIFT) &&
          DesktopTransfer::ResolveKeys(true, MK_CONTROL, both) == MK_CONTROL &&
          DesktopTransfer::ResolveKeys(true, MK_ALT, both) == MK_ALT &&
          DesktopTransfer::ResolveKeys(false, 0, both) == 0 &&
          DesktopTransfer::ResolveKeys(true, 0, DROPEFFECT_COPY) == 0,
          "mapped outbound defaults to move but preserves modifiers and allowed effects");
    const fs::path root = fs::current_path() / "DeskTodo.Next" / "build-current" / "runtime-native";
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::create_directories(root / "source", ec);
    fs::create_directories(root / "target", ec);
    Check(!ec, "test directories are created");
    const std::wstring search = L"\"中文 name\" C:\\folder\\ &more";
    const auto commandLine = L"app.exe " + LaunchArguments::Quote(search);
    int argumentCount = 0;
    auto arguments = CommandLineToArgvW(commandLine.c_str(), &argumentCount);
    Check(arguments && argumentCount == 2 && arguments[1] == search, "search quotes and backslashes roundtrip as one argument");
    if (arguments) LocalFree(arguments);
    Check(LaunchArguments::UriQuery(L"a&b#文") == L"a%26b%23%E6%96%87", "Windows search query cannot become URI parameters");

    Check(AppCommand::ParseCommandLine(L"\"C:\\--render folder\\DeskTodo.exe\" --settings") == L"settings",
          "renderer switch in executable path is not a command");
    std::wstring forwarded;
    const wchar_t validCommand[] = L"settings";
    Check(AppCommand::DecodeForwardedCommand(validCommand, sizeof(validCommand), forwarded) && forwarded == L"settings",
          "bounded IPC command roundtrip");
    Check(!AppCommand::DecodeForwardedCommand(validCommand, sizeof(validCommand) - sizeof(wchar_t), forwarded) &&
          !AppCommand::DecodeForwardedCommand(validCommand, 3, forwarded), "unterminated and misaligned IPC rejected");
    RECT restoredWidget = WidgetPlacement::Fit({3000, 10, 3500, 410}, {0, 0, 1920, 1080}, {440, 380}, {400, 340}, 250);
    Check(restoredWidget.right - restoredWidget.left == 500 && restoredWidget.bottom - restoredWidget.top == 400 &&
          restoredWidget.right <= 1920, "removed-monitor widget preserves size and stays visible");
    RECT corruptWidget = WidgetPlacement::Fit({LONG_MIN, LONG_MIN, LONG_MAX, LONG_MAX}, {0, 0, 800, 600}, {440, 380}, {400, 340}, 250);
    Check(corruptWidget.right == 800 && corruptWidget.bottom == 600 && corruptWidget.left == 0,
          "extreme widget bounds do not overflow or exceed work area");
    PomodoroTimerState delayedTimer; delayedTimer.running = true;
    Check(!PomodoroTimer::Advance(delayedTimer, 7) && delayedTimer.remainingSeconds == 1493,
          "timer advances by elapsed duration rather than message count");
    Check(PomodoroTimer::Advance(delayedTimer, 1800 * 100ULL + 1493) && !delayedTimer.focusPhase &&
          delayedTimer.remainingSeconds == 300 && delayedTimer.completedFocusSessions == 101,
          "timer catches up across sleep and phase boundaries");
    std::vector<TodoItem> overflowIds{{L"first", false, 1}, {L"last", false, UINT64_MAX}};
    Check(TodoList::Add(overflowIds, L"new") && overflowIds.back().id == 2, "Todo IDs remain unique after wraparound");
    std::vector<Fence> nestedFences;
    Check(!JsonDeserialize(L"{\"fences\":[],\"extra\":" + std::wstring(10000, L'[') + L"0" +
          std::wstring(10000, L']') + L"}", nestedFences), "deeply nested config rejected without stack exhaustion");
    const auto atomicPath = root / L"atomic.dat";
    WriteText(atomicPath, "old");
    WriteText(root / L"atomic.dat.tmp", "unrelated");
    Check(AtomicFile::Write(atomicPath.wstring(), "new") && ReadText(atomicPath) == "new" &&
          ReadText(root / L"atomic.dat.tmp") == "unrelated", "atomic save preserves unrelated temporary-looking files");
    HANDLE atomicLock = CreateFileW(atomicPath.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    Check(!AtomicFile::Write(atomicPath.wstring(), "lost") && ReadText(atomicPath) == "new",
          "failed atomic replacement preserves previous state");
    CloseHandle(atomicLock);

    FileMoveService mover(RecordShellEvent);
    const auto reservation = root / L"reservation";
    fs::create_directories(reservation);
    WriteText(reservation / L".desktodo-name-reservation", "DeskTodo.NameReservation.v1");
    SetEnvironmentVariableW(L"DESKTODO_DESKTOP_ROOT", root.c_str());
    Check(mover.RemoveDesktopNameReservation(reservation.wstring()) && !fs::exists(reservation),
          "empty legacy reservation is cleaned");
    Check(shellEvents.size() == 1 && shellEvents.front().first == SHCNE_RMDIR &&
          shellEvents.front().second == reservation.wstring(),
          "reservation cleanup never refreshes the desktop parent");
    fs::create_directories(reservation);
    WriteText(reservation / L".desktodo-name-reservation", "DeskTodo.NameReservation.v1");
    WriteText(reservation / L"user-document.txt", "keep");
    Check(!mover.RemoveDesktopNameReservation(reservation.wstring()) && ReadText(reservation / L"user-document.txt") == "keep",
          "reservation containing real user files is never disposable");
    SetEnvironmentVariableW(L"DESKTODO_DESKTOP_ROOT", nullptr);
    std::wstring movedPath;

    const fs::path sourceFile = root / "source" / "move.txt";
    shellEvents.clear();
    WriteText(sourceFile, "move-data");
    FileMoveResult result = mover.MoveToDirectory(
        sourceFile.wstring(), (root / "target").wstring(), false, &movedPath);
    Check(result == FileMoveResult::Success, "regular file move succeeds");
    Check(shellEvents.size() == 2 && shellEvents[0].first == SHCNE_DELETE &&
          shellEvents[0].second == sourceFile.wstring() && shellEvents[1].first == SHCNE_CREATE &&
          shellEvents[1].second == movedPath, "mapped drop only notifies the moved child at each end");
    Check(!fs::exists(sourceFile), "source disappears after successful move");
    Check(ReadText(root / "target" / "move.txt") == "move-data", "target content is preserved");

    result = mover.MoveToDirectory(
        (root / "target" / "move.txt").wstring(), (root / "target").wstring(), false, &movedPath);
    Check(result == FileMoveResult::SameLocation, "same-directory move performs no IO");
    Check(fs::exists(root / "target" / "move.txt"), "same-directory source remains intact");

    const fs::path conflictSource = root / "source" / "conflict.txt";
    const fs::path conflictTarget = root / "target" / "conflict.txt";
    WriteText(conflictSource, "new-content");
    WriteText(conflictTarget, "old-content");
    result = mover.MoveToDirectory(
        conflictSource.wstring(), (root / "target").wstring(), false, &movedPath);
    Check(result == FileMoveResult::Conflict, "same-name target returns conflict");
    Check(ReadText(conflictSource) == "new-content", "conflict keeps source unchanged");
    Check(ReadText(conflictTarget) == "old-content", "conflict never overwrites target");

    result = mover.MoveToDirectory(
        conflictSource.wstring(), (root / "target").wstring(), true, &movedPath);
    Check(result == FileMoveResult::Success, "explicit overwrite succeeds");
    Check(!fs::exists(conflictSource), "overwrite removes source only after success");
    Check(ReadText(conflictTarget) == "new-content", "overwrite installs source content");

    const fs::path shortcutSource = root / "source" / "sample.lnk";
    WriteText(shortcutSource, "shortcut-file-bytes");
    result = mover.MoveToDirectory(
        shortcutSource.wstring(), (root / "target").wstring(), false, &movedPath);
    Check(result == FileMoveResult::Success, "lnk file itself is moved");
    Check(ReadText(root / "target" / "sample.lnk") == "shortcut-file-bytes",
          "lnk contents are not dereferenced");

    const fs::path lockedSource = root / "source" / "locked.txt";
    WriteText(lockedSource, "locked-data");
    HANDLE lock = CreateFileW(lockedSource.c_str(), GENERIC_READ, FILE_SHARE_READ,
                              nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    result = mover.MoveToDirectory(
        lockedSource.wstring(), (root / "target").wstring(), false, &movedPath);
    Check(result == FileMoveResult::Failed, "IO failure is returned to caller");
    Check(fs::exists(lockedSource), "IO failure leaves source intact");
    if (lock != INVALID_HANDLE_VALUE) CloseHandle(lock);

    const fs::path desktopRoot = root / "desktop";
    const fs::path fenceRoot = root / "physical-fence";
    fs::create_directories(desktopRoot / "Project" / "nested", ec);
    fs::create_directories(fenceRoot, ec);
    WriteText(desktopRoot / "Project" / "nested" / "visible.txt", "path-visible");
    SetEnvironmentVariableW(L"DESKTODO_DESKTOP_ROOT", desktopRoot.c_str());
    result = mover.MoveToDirectory(
        (desktopRoot / "Project").wstring(), fenceRoot.wstring(), false, &movedPath);
    Check(result == FileMoveResult::Success,
          "desktop folder moves into the real fence directory");
    Check(!fs::exists(desktopRoot / "Project") &&
          fs::exists(fenceRoot / "Project" / "nested" / "visible.txt"),
          "fence path contains the real folder and desktop has no duplicate");
    shellEvents.clear();
    result = mover.MoveToDirectory(
        (fenceRoot / "Project").wstring(), desktopRoot.wstring(), false, &movedPath);
    Check(shellEvents.size() == 2 && shellEvents[0].first == SHCNE_RMDIR &&
          shellEvents[0].second == (fenceRoot / "Project").wstring() &&
          shellEvents[1].first == SHCNE_MKDIR && shellEvents[1].second == (desktopRoot / "Project").wstring(),
          "dragging out a directory does not re-enumerate the desktop or its other groups");
    Check(result == FileMoveResult::Success &&
          fs::exists(desktopRoot / "Project" / "nested" / "visible.txt") &&
          !fs::exists(fenceRoot / "Project"),
          "exit-style move restores the complete folder to desktop");
    SetEnvironmentVariableW(L"DESKTODO_DESKTOP_ROOT", nullptr);

    Fence fence;
    fence.id = L"test-fence";
    fence.title = L"Test";
    fence.rect = { 10, 20, 310, 260 };
    fence.folderPath = L"C:\\Fence";
    fence.itemOrder = { L"first.txt", L"shortcut.lnk", L"last.md" };
    fence.memberPaths = { L"C:\\Desktop\\DeskTodo", L"E:\\Projects\\locked.exe" };
    fence.itemDesktopOrigins = { POINT{ 120, 240 }, POINT{ 360, 240 }, POINT{ LONG_MIN, LONG_MIN } };
    fence.itemDesktopOriginPlacements = {
        { L"secondary-device", 100, 100, true },
        { L"primary-device", -32, 48, true }
    };
    fence.itemOffsets = { POINT{ 10, 12 }, POINT{ 94, 12 }, POINT{ 178, 108 } };
    fence.kind = FenceKind::Game;
    fence.monitorPlacement = {
        L"monitor-device-path", 12, 24, 300, 240, 240, true
    };
    const std::wstring json = JsonSerialize({ fence });
    std::vector<Fence> restored;
    int configVersion = 0;
    Check(JsonDeserialize(json, restored, &configVersion), "serialized layout can be parsed");
    Check(configVersion == 10, "physical storage layout uses config version ten");
    Check(restored.size() == 1, "one fence is restored");
    Check(restored.size() == 1 && restored[0].itemOrder == fence.itemOrder,
          "item grid order survives round trip");
    Check(restored.size() == 1 && restored[0].memberPaths == fence.memberPaths,
          "real logical member paths survive round trip");
    Check(restored.size() == 1 && restored[0].itemDesktopOrigins.size() == 3 &&
          restored[0].itemDesktopOrigins[1].x == 360 &&
          restored[0].itemDesktopOrigins[2].x == LONG_MIN,
          "original physical desktop positions survive round trip");
    Check(restored.size() == 1 &&
          restored[0].itemDesktopOriginPlacements.size() ==
              restored[0].itemOrder.size() &&
          restored[0].itemDesktopOriginPlacements[0].valid &&
          restored[0].itemDesktopOriginPlacements[0].monitorId ==
              L"secondary-device" &&
          restored[0].itemDesktopOriginPlacements[0].x96 == 100 &&
          restored[0].itemDesktopOriginPlacements[0].y96 == 100 &&
          restored[0].itemDesktopOriginPlacements[1].valid &&
          restored[0].itemDesktopOriginPlacements[1].monitorId ==
              L"primary-device" &&
          restored[0].itemDesktopOriginPlacements[1].x96 == -32 &&
          restored[0].itemDesktopOriginPlacements[1].y96 == 48 &&
          !restored[0].itemDesktopOriginPlacements[2].valid &&
          restored[0].itemDesktopOriginPlacements[2].monitorId.empty(),
          "per-item monitor-relative origins round-trip aligned with item order");
    std::vector<Fence> overlongPlacements;
    Check(JsonDeserialize(
              L"{\"version\":9,\"fences\":[{"
              L"\"itemOrder\":[\"only-item\"],"
              L"\"itemDesktopOriginMonitorIds\":[\"secondary\",\"surplus\"],"
              L"\"itemDesktopOriginX96\":[12,999],"
              L"\"itemDesktopOriginY96\":[34,999],"
              L"\"itemDesktopOriginPlacementValid\":[true,true]}]}",
              overlongPlacements, nullptr) &&
          overlongPlacements.size() == 1 &&
          overlongPlacements[0].itemDesktopOriginPlacements.size() == 1 &&
          overlongPlacements[0].itemDesktopOriginPlacements[0].monitorId ==
              L"secondary" &&
          overlongPlacements[0].itemDesktopOriginPlacements[0].x96 == 12 &&
          overlongPlacements[0].itemDesktopOriginPlacements[0].y96 == 34 &&
          overlongPlacements[0].itemDesktopOriginPlacements[0].valid,
          "surplus per-item origin placements are truncated to item order");
    std::vector<Fence> incompletePlacements;
    Check(JsonDeserialize(
              L"{\"version\":9,\"fences\":[{"
              L"\"itemOrder\":[\"item\"],"
              L"\"monitorPlacementValid\":true,"
              L"\"itemDesktopOriginPlacementValid\":[true]}]}",
              incompletePlacements, nullptr) &&
          incompletePlacements.size() == 1 &&
          !incompletePlacements[0].monitorPlacement.valid &&
          incompletePlacements[0].itemDesktopOriginPlacements.size() == 1 &&
          !incompletePlacements[0].itemDesktopOriginPlacements[0].valid,
          "monitor-relative placements without a stable monitor id are ignored");
    // 新行为：itemOffsets 不再持久化（只保存顺序），验证序列化后为空
    Check(restored.size() == 1 && restored[0].itemOffsets.empty(),
          "item offsets are no longer persisted - only order is saved");
    Check(restored.size() == 1 && restored[0].rect.left == 10 && restored[0].rect.top == 20,
          "fence coordinates survive round trip");
    Check(restored.size() == 1 && restored[0].kind == FenceKind::Game &&
          restored[0].monitorPlacement.valid &&
          restored[0].monitorPlacement.monitorId == L"monitor-device-path" &&
          restored[0].monitorPlacement.x96 == 12,
          "game kind and monitor-relative placement survive round trip");
    Fence preferences = fence;
    preferences.snapMode = FenceSnapMode::Free;
    preferences.organizeCategory = L"文档";
    std::vector<Fence> restoredPreferences;
    Check(JsonDeserialize(JsonSerialize({preferences}), restoredPreferences, nullptr) &&
          restoredPreferences.size() == 1 && restoredPreferences[0].snapMode == FenceSnapMode::Free &&
          restoredPreferences[0].organizeCategory == preferences.organizeCategory,
          "per-fence interaction settings and filing route survive reload");
    Check(incompletePlacements.size() == 1 && incompletePlacements[0].snapMode == FenceSnapMode::Spaced,
          "older layouts open with spaced snapping");
    Check(json.find(L"\"coordinateSpace\": \"monitorRelative96Dpi\"") != std::wstring::npos,
          "configuration declares monitor-relative 96-DPI coordinates");
    std::vector<Fence> rejectedFences{ fence };
    int rejectedVersion = 99;
    Check(!JsonDeserialize(
              L"{\"version\":8,\"fences\":[{\"id\":\"broken\","
              L"\"memberPaths\":oops}]}",
              rejectedFences, &rejectedVersion) &&
          rejectedFences.empty() && rejectedVersion == 0,
          "complete outer JSON rejects an invalid nested fence value");
    Check(!JsonDeserialize(json + L" trailing-data", rejectedFences, nullptr),
          "configuration rejects non-whitespace trailing data");
    Check(!JsonDeserialize(
              L"{\"version\":8,\"fences\":[{\"id\":\"broken\"}}",
              rejectedFences, nullptr),
          "configuration rejects an unclosed fences array");

    const fs::path configRoot = root / "layout-config";
    SetEnvironmentVariableW(L"DESKTODO_DATA_ROOT", configRoot.c_str());
    ConfigService configService;
    configService.SaveFences({ fence });
    const fs::path backupPath = configRoot / "chosen-layout.bak";
    std::vector<DesktopPositionRecord> desktopSnapshot{
        { L"C:\\Users\\Test\\Desktop\\loose.txt", POINT{ 640, 360 } }
    };
    Check(configService.BackupLayout({ fence }, desktopSnapshot, backupPath.wstring()),
          "layout backup file is created at the chosen bak path");
    Fence changedFence = fence;
    changedFence.rect = { 900, 800, 1200, 1040 };
    configService.SaveFences({ changedFence });
    WriteText(configRoot / "config.json", "{\"version\":8,\"fences\":[");
    ConfigService recoveredConfigService;
    const auto recoveredFromLastGood =
        recoveredConfigService.LoadFencesWithStatus();
    Check(recoveredFromLastGood.status == ConfigLoadStatus::Loaded &&
          recoveredFromLastGood.loadedFromLastGood &&
          recoveredFromLastGood.fences.size() == 1 &&
          recoveredFromLastGood.fences[0].rect.left == changedFence.rect.left &&
          recoveredFromLastGood.version == 10,
          "truncated primary config recovers the last complete atomic snapshot");
    WriteText(
        configRoot / "config.json",
        "{\"version\":8,\"fences\":[{\"id\":\"broken\","
        "\"memberPaths\":oops}]}");
    ConfigService nestedCorruptionService;
    const auto nestedCorruptionResult =
        nestedCorruptionService.LoadFencesWithStatus();
    Check(nestedCorruptionResult.status == ConfigLoadStatus::Loaded &&
          nestedCorruptionResult.loadedFromLastGood &&
          nestedCorruptionResult.fences.size() == 1 &&
          nestedCorruptionResult.fences[0].rect.left == changedFence.rect.left,
          "invalid nested primary config falls back to last-good");
    WriteText(
        configRoot / "config.json",
        "{\"version\":8,\"fences\":[]} trailing-data");
    ConfigService trailingGarbageService;
    const auto trailingGarbageResult =
        trailingGarbageService.LoadFencesWithStatus();
    Check(trailingGarbageResult.status == ConfigLoadStatus::Loaded &&
          trailingGarbageResult.loadedFromLastGood &&
          trailingGarbageResult.fences.size() == 1,
          "primary config with trailing garbage falls back to last-good");
    std::vector<Fence> restoredBackup;
    std::vector<DesktopPositionRecord> restoredDesktopSnapshot;
    Check(configService.RestoreLayout(
              backupPath.wstring(), restoredBackup, restoredDesktopSnapshot),
          "chosen layout backup can be restored");
    Check(restoredBackup.size() == 1 && restoredBackup[0].rect.left == fence.rect.left &&
          restoredBackup[0].rect.top == fence.rect.top,
          "restored layout matches the backed up coordinates");
    Check(restoredDesktopSnapshot.size() == 1 &&
          restoredDesktopSnapshot[0].position.x == 640 &&
          restoredDesktopSnapshot[0].path.find(L"loose.txt") != std::wstring::npos,
          "desktop file positions survive the bak round trip");
    const auto emptyBackup = root / L"empty-layout.bak";
    Check(configService.BackupLayout({}, {}, emptyBackup.wstring()) &&
          configService.RestoreLayout(emptyBackup.wstring(), restoredBackup, restoredDesktopSnapshot) &&
          restoredBackup.empty() && restoredDesktopSnapshot.empty(), "empty layout backup roundtrip");

    const fs::path missingConfigRoot = root / "missing-layout-config";
    SetEnvironmentVariableW(
        L"DESKTODO_DATA_ROOT", missingConfigRoot.c_str());
    ConfigService missingConfigService;
    const auto missingConfigResult =
        missingConfigService.LoadFencesWithStatus();
    Check(missingConfigResult.status == ConfigLoadStatus::Missing &&
          missingConfigResult.fences.empty(),
          "absent primary and last-good report Missing");
    WriteText(missingConfigRoot / "config.json", "{\"version\":9,\"fences\":[{\"id\":\"../outside\"}]}");
    Check(missingConfigService.LoadFencesWithStatus().status == ConfigLoadStatus::Corrupt,
          "configuration cannot escape fence storage through an identifier");

    const fs::path corruptConfigRoot = root / "corrupt-layout-config";
    SetEnvironmentVariableW(
        L"DESKTODO_DATA_ROOT", corruptConfigRoot.c_str());
    ConfigService corruptConfigService;
    WriteText(
        corruptConfigRoot / "config.json",
        "{\"version\":8,\"fences\":[{\"memberPaths\":oops}]}");
    const auto corruptConfigResult =
        corruptConfigService.LoadFencesWithStatus();
    Check(corruptConfigResult.status == ConfigLoadStatus::Corrupt &&
          corruptConfigResult.fences.empty(),
          "invalid primary without last-good reports Corrupt");

    const fs::path ioErrorConfigRoot = root / "io-error-layout-config";
    SetEnvironmentVariableW(
        L"DESKTODO_DATA_ROOT", ioErrorConfigRoot.c_str());
    ConfigService ioErrorConfigService;
    fs::create_directory(ioErrorConfigRoot / "config.json", ec);
    const auto ioErrorConfigResult =
        ioErrorConfigService.LoadFencesWithStatus();
    Check(ioErrorConfigResult.status == ConfigLoadStatus::IoError &&
          ioErrorConfigResult.fences.empty(),
          "inaccessible primary reports IoError instead of Missing");
    SetEnvironmentVariableW(L"DESKTODO_DATA_ROOT", nullptr);

    RECT content{ 100, 100, 500, 500 };
    Check(GridLayoutService::GetDesktopIconSize(content) == 40,
          "fence icon size remains compact and stable");
    Check(GridLayoutService::GetNearestItemIndex(content, { 112, 112 }, 4) == 0,
          "nearest grid index resolves first slot");
    const POINT snapped = GridLayoutService::SnapPointToDesktopGrid({ 347, 283 });
    Check(snapped.x != 347 || snapped.y != 283, "desktop ghost point is forced onto a grid");
    const RECT dragSourceIcon{ 100, 100, 150, 150 };
    POINT desktopTopLeft = GridLayoutService::GetDraggedDesktopIconTopLeft(
        { 125, 125 }, dragSourceIcon, { 400, 300 }, 40);
    Check(desktopTopLeft.x == 380 && desktopTopLeft.y == 280,
          "fence-to-desktop drag preserves the icon grab offset");
    POINT labelDragTopLeft = GridLayoutService::GetDraggedDesktopIconTopLeft(
        { 125, 170 }, dragSourceIcon, { 400, 300 }, 40);
    Check(labelDragTopLeft.x == 380 && labelDragTopLeft.y == 244,
          "dragging from a label keeps the cursor below the desktop icon");
    POINT negativeScreenTopLeft = GridLayoutService::GetDraggedDesktopIconTopLeft(
        { -1930, 225 }, { -1950, 200, -1900, 250 }, { -1500, 520 }, 40);
    Check(negativeScreenTopLeft.x == -1516 && negativeScreenTopLeft.y == 500,
          "fence-to-desktop drag offset works on negative-coordinate monitors");

    // 关键修复：即使设置了 hasPersistedOffset 和自由坐标，也必须强制对齐到网格
    DesktopItem freelyPlaced;
    freelyPlaced.name = L"free.txt";
    freelyPlaced.relativeOffset = { 137, 73 };
    freelyPlaced.hasPersistedOffset = true;
    std::vector<DesktopItem> freeItems{ freelyPlaced };
    GridLayoutService::LayoutItems({ 500, 300, 1000, 800 }, freeItems);
    // 期望：第一个项被放到网格起点 (510, 310)，而不是 (637, 373)
    Check(freeItems[0].hitRect.left == 510 && freeItems[0].hitRect.top == 310,
          "persisted offset is ignored - item snaps to grid start");
    Check(!freeItems[0].hasPersistedOffset,
          "hasPersistedOffset is cleared after layout to enforce grid alignment");

    // 验证两个文件也必须整齐排列（不错位）
    DesktopItem itemA, itemB;
    itemA.name = L"a.txt";
    itemB.name = L"b.txt";
    itemB.relativeOffset = { 200, 150 }; // 试图错位
    itemB.hasPersistedOffset = true;
    std::vector<DesktopItem> twoItems{ itemA, itemB };
    GridLayoutService::LayoutItems({ 500, 300, 1000, 800 }, twoItems);
    // 两个项应该在第一行相邻列，y 坐标相同
    Check(twoItems[0].hitRect.top == twoItems[1].hitRect.top,
          "two items share the same row - no vertical misalignment");
    const int enlargedCellWidth = twoItems[1].hitRect.left - twoItems[0].hitRect.left;
    Check(enlargedCellWidth >= 96 &&
          twoItems[0].hitRect.right - twoItems[0].hitRect.left == enlargedCellWidth,
          "desktop icons use evenly distributed cells");
    std::vector<DesktopItem> fullRowItems(8);
    GridLayoutService::LayoutItems({ 500, 300, 1000, 800 }, fullRowItems);
    int firstRowRight = 0;
    for (const auto& item : fullRowItems) {
        if (item.hitRect.top != fullRowItems.front().hitRect.top) break;
        firstRowRight = item.hitRect.right;
    }
    Check(firstRowRight == 990,
          "adaptive icon row fills the fence content width to the right padding");

    // 验证重排序功能（不涉及坐标，只改变顺序）
    std::vector<DesktopItem> overflowItems(5);
    RECT narrowContent{ 100, 140, 280, 300 };
    const int overflowHeight = GridLayoutService::GetContentHeight(
        narrowContent, overflowItems, FenceViewMode::Icon);
    Check(overflowHeight > narrowContent.bottom - narrowContent.top,
          "narrow fence reports overflowing icon content");
    GridLayoutService::LayoutByMode(
        narrowContent, overflowItems, FenceViewMode::Icon, 0);
    const int firstItemTop = overflowItems[0].hitRect.top;
    GridLayoutService::LayoutByMode(
        narrowContent, overflowItems, FenceViewMode::Icon, 96);
    Check(overflowItems[0].hitRect.top == firstItemTop - 96,
          "mouse wheel offset scrolls fence items as one viewport");

    std::vector<DesktopItem> listItems(2);
    GridLayoutService::LayoutItemsList({ 100, 100, 500, 300 }, listItems);
    Check(listItems[0].iconRect.right - listItems[0].iconRect.left == 20,
          "list mode uses the enlarged twenty pixel icon");
    Check(listItems[1].hitRect.top - listItems[0].hitRect.top == 34,
          "list mode uses the enlarged thirty-four pixel row height");

    std::vector<DesktopItem> reorderItems;
    std::vector<DesktopItem> filteredRows(4);
    filteredRows[0].filtered = filteredRows[2].filtered = true;
    GridLayoutService::LayoutItemsList(narrowContent, filteredRows, 17);
    const RECT lastRow = filteredRows.back().hitRect;
    RECT insertionMark{};
    Check(GridLayoutService::GetItemInsertionIndex({lastRow.left, lastRow.top}, filteredRows,
              FenceViewMode::List, &insertionMark) == 3 && insertionMark.top == lastRow.top,
          "filtered scrolled drop uses the underlying row shown by the insertion marker");
    Check(GridLayoutService::GetItemInsertionIndex({lastRow.left, lastRow.bottom}, filteredRows,
              FenceViewMode::List) == 4, "drop below the final visible row appends");
    DesktopItem r1; r1.name = L"first.txt";
    DesktopItem r2; r2.name = L"second.txt";
    DesktopItem r3; r3.name = L"third.txt";
    reorderItems = { r1, r2, r3 };
    Check(GridLayoutService::ReorderItemToIndex(reorderItems, L"third.txt", 0),
          "reorder moves item to target index");
    Check(reorderItems[0].name == L"third.txt" && reorderItems[1].name == L"first.txt",
          "reorder result is correct - only order changes, no coordinates");

    MonitorService::MonitorSnapshot secondary;
    secondary.stableId = L"secondary-device";
    secondary.gdiDeviceName = L"\\\\.\\DISPLAY2";
    secondary.monitorRect = { 1920, 0, 4480, 1440 };
    secondary.workArea = { 1920, 0, 4480, 1400 };
    secondary.dpiX = 144;
    secondary.dpiY = 144;
    RECT secondaryFence{ 2070, 150, 2520, 510 };
    const auto monitorPlacement = MonitorService::CapturePlacement96(
        secondaryFence, 360, secondary);
    int restoredExpandedHeight = 0;
    const RECT restoredSecondaryFence = MonitorService::MaterializePlacement96(
        monitorPlacement, secondary, &restoredExpandedHeight);
    Check(EqualRect(&secondaryFence, &restoredSecondaryFence) &&
          restoredExpandedHeight == 360,
          "monitor-relative placement round-trips on a mixed-DPI secondary display");
    MonitorService::DisplayTopologySnapshot secondaryTopology;
    secondaryTopology.virtualScreen = { 0, 0, 4480, 1440 };
    secondaryTopology.monitors.push_back(secondary);
    secondaryTopology.signature =
        MonitorService::BuildTopologySignature(secondaryTopology);
    auto renumberedSecondary = secondaryTopology;
    renumberedSecondary.monitors[0].gdiDeviceName = L"\\\\.\\DISPLAY7";
    Check(MonitorService::BuildTopologySignature(renumberedSecondary) ==
              secondaryTopology.signature,
          "GDI display renumbering does not create a false topology change");
    auto transientIdentitySecondary = secondaryTopology;
    transientIdentitySecondary.monitors[0].stableId =
        L"gdi-temporary-display2";
    Check(MonitorService::BuildTopologySignature(
              transientIdentitySecondary) == secondaryTopology.signature,
          "transient CCD/GDI identity changes do not rebuild the layout");
    Check(MonitorService::FindMonitorById(
              secondaryTopology, L"secondary-device") != nullptr &&
          MonitorService::FindMonitorById(
              secondaryTopology, L"offline-device") == nullptr,
          "offline monitor identity is not substituted with the primary display");
    Check(MonitorService::BuildTopologySignature({}).empty(),
          "an empty hot-plug sample is not a committable topology");
    auto leftMonitor = secondary;
    leftMonitor.monitorRect = { -2560, -200, 0, 1240 };
    leftMonitor.workArea = { -2560, -200, 0, 1200 };
    const POINT leftPoint{ -2410, -50 };
    const auto leftPlacement = MonitorService::CapturePoint96(leftPoint, leftMonitor);
    const POINT leftRoundTrip = MonitorService::MaterializePoint96(leftPlacement, leftMonitor);
    Check(leftRoundTrip.x == leftPoint.x && leftRoundTrip.y == leftPoint.y,
          "negative-coordinate mixed-DPI icon anchors round-trip");
    MonitorService::MonitorSnapshot boundaryLeft;
    boundaryLeft.stableId = L"a-left";
    boundaryLeft.monitorRect = boundaryLeft.workArea = { -1920, 0, 0, 1080 };
    MonitorService::MonitorSnapshot boundaryRight;
    boundaryRight.stableId = L"b-right";
    boundaryRight.monitorRect = boundaryRight.workArea = { 0, -500, 1920, 580 };
    MonitorService::DisplayTopologySnapshot boundaryTopology;
    boundaryTopology.virtualScreen = { -1920, -500, 1920, 1080 };
    boundaryTopology.monitors = { boundaryLeft, boundaryRight };
    RECT spanningFence{ -50, -100, 350, 200 };
    const RECT expectedSpanningFence = spanningFence;
    MonitorService::ApplyFenceBounds(spanningFence, boundaryTopology);
    Check(EqualRect(&spanningFence, &expectedSpanningFence),
          "cross-screen bounds use largest overlap across negative coordinates and unequal panel tops");
    std::reverse(boundaryTopology.monitors.begin(), boundaryTopology.monitors.end());
    spanningFence = expectedSpanningFence;
    MonitorService::ApplyFenceBounds(spanningFence, boundaryTopology);
    Check(EqualRect(&spanningFence, &expectedSpanningFence),
          "cross-screen bounds do not depend on monitor identity enumeration order");
    auto stacked = boundaryTopology;
    stacked.monitors[0].workArea = stacked.monitors[0].monitorRect = {0, -900, 1600, 0};
    stacked.monitors[1].workArea = stacked.monitors[1].monitorRect = {0, 0, 1600, 900};
    RECT acrossSeam{200, -20, 560, 220};
    MonitorService::ApplyFenceBounds(acrossSeam, stacked);
    Check(acrossSeam.top == -20 && MonitorService::SpansWorkAreas(acrossSeam, stacked),
          "drag into the upper display follows the pointer before most of the card crosses");
    stacked.monitors.erase(stacked.monitors.begin());
    MonitorService::ApplyFenceBounds(acrossSeam, stacked);
    Check(acrossSeam.top == 0, "once the upper monitor disconnects the reachable title is bounded again");

    const fs::path iconDesktopRoot = root / "desktop-icon-layout";
    fs::create_directories(iconDesktopRoot, ec);
    const fs::path primaryIcon = iconDesktopRoot / "Primary.txt";
    const fs::path secondaryIcon = iconDesktopRoot / "Secondary.txt";
    WriteText(primaryIcon, "primary");
    WriteText(secondaryIcon, "secondary");
    const fs::path iconStateRoot = root / "desktop-icon-state";
    SetEnvironmentVariableW(
        L"DESKTODO_DATA_ROOT", iconStateRoot.c_str());
    SetEnvironmentVariableW(
        L"DESKTODO_DESKTOP_ROOT", iconDesktopRoot.c_str());

    MonitorService::MonitorSnapshot primary;
    primary.stableId = L"primary-device";
    primary.gdiDeviceName = L"\\\\.\\DISPLAY1";
    primary.monitorRect = { 0, 0, 1920, 1080 };
    primary.workArea = { 0, 0, 1920, 1040 };
    primary.primary = true;
    MonitorService::DisplayTopologySnapshot dualTopology;
    dualTopology.virtualScreen = { 0, 0, 4480, 1440 };
    dualTopology.monitors = { primary, secondary };
    dualTopology.signature =
        MonitorService::BuildTopologySignature(dualTopology);

    DesktopIconLayoutService iconLayout;
    Check(iconLayout.Load(), "missing desktop icon snapshot starts cleanly");
    Check(iconLayout.UpdateFromPositions(
              dualTopology,
              { { primaryIcon.wstring(), POINT{ 120, 160 } },
                { secondaryIcon.wstring(), POINT{ 2070, 150 } } }) &&
          iconLayout.Anchors().size() == 2,
          "desktop files capture stable monitor-relative icon anchors");

    MonitorService::DisplayTopologySnapshot primaryOnly;
    primaryOnly.virtualScreen = primary.monitorRect;
    primaryOnly.monitors = { primary };
    primaryOnly.signature =
        MonitorService::BuildTopologySignature(primaryOnly);
    POINT offlinePoint{};
    const auto secondaryAnchor = std::find_if(
        iconLayout.Anchors().begin(), iconLayout.Anchors().end(),
        [&](const DesktopIconAnchor& anchor) {
            return _wcsicmp(
                anchor.path.c_str(), secondaryIcon.c_str()) == 0;
        });
    Check(secondaryAnchor != iconLayout.Anchors().end() &&
          !DesktopIconLayoutService::ResolveOnlinePoint(
              *secondaryAnchor, primaryOnly, offlinePoint),
          "a disconnected monitor icon is never projected onto primary");
    Check(iconLayout.UpdateFromPositions(
              primaryOnly,
              { { primaryIcon.wstring(), POINT{ 180, 220 } },
                { secondaryIcon.wstring(), POINT{ 420, 300 } } }),
          "temporary primary projections can be evaluated safely");
    const auto projectedSecondaryAnchor = std::find_if(
        iconLayout.Anchors().begin(), iconLayout.Anchors().end(),
        [&](const DesktopIconAnchor& anchor) {
            return _wcsicmp(
                anchor.path.c_str(), secondaryIcon.c_str()) == 0;
        });
    Check(projectedSecondaryAnchor != iconLayout.Anchors().end() &&
          projectedSecondaryAnchor->placement.valid &&
          projectedSecondaryAnchor->placement.monitorId ==
              L"secondary-device",
          "Explorer's temporary primary projection does not overwrite an offline secondary anchor");

    // Removing the old primary can move an identical surviving panel into its
    // exact rectangle and give it the primary flag. This must not migrate the
    // removed panel's saved icon onto the survivor by geometric fallback.
    auto survivingMonitor = primary;
    survivingMonitor.stableId = secondary.stableId;
    MonitorService::DisplayTopologySnapshot survivorOnly = primaryOnly;
    survivorOnly.monitors = { survivingMonitor };
    survivorOnly.signature = MonitorService::BuildTopologySignature(survivorOnly);
    Check(iconLayout.UpdateFromPositions(
              survivorOnly,
              { { primaryIcon.wstring(), POINT{ 520, 300 } } }),
          "a remaining monitor taking the primary slot can be sampled safely");
    const auto removedPrimaryAnchor = std::find_if(
        iconLayout.Anchors().begin(), iconLayout.Anchors().end(),
        [&](const DesktopIconAnchor& anchor) {
            return _wcsicmp(anchor.path.c_str(), primaryIcon.c_str()) == 0;
        });
    POINT removedPrimaryPoint{};
    Check(removedPrimaryAnchor != iconLayout.Anchors().end() &&
          removedPrimaryAnchor->placement.monitorId == primary.stableId &&
          removedPrimaryAnchor->placement.x96 == 180 &&
          !DesktopIconLayoutService::ResolveOnlinePoint(
              *removedPrimaryAnchor, survivorOnly, removedPrimaryPoint),
          "removing primary preserves its icon anchor when the survivor takes (0,0)");

    DesktopIconLayoutService reloadedIconLayout;
    Check(reloadedIconLayout.Load() &&
          reloadedIconLayout.Anchors().size() == 2,
          "desktop icon anchors persist atomically across restarts");
    const auto reloadedSecondaryAnchor = std::find_if(
        reloadedIconLayout.Anchors().begin(),
        reloadedIconLayout.Anchors().end(),
        [&](const DesktopIconAnchor& anchor) {
            return _wcsicmp(
                anchor.path.c_str(), secondaryIcon.c_str()) == 0;
        });
    POINT reconnectedIconPoint{};
    Check(reloadedSecondaryAnchor !=
              reloadedIconLayout.Anchors().end() &&
          DesktopIconLayoutService::ResolveOnlinePoint(
              *reloadedSecondaryAnchor, dualTopology,
              reconnectedIconPoint) &&
          reconnectedIconPoint.x == 2070 &&
          reconnectedIconPoint.y == 150,
          "reconnected mixed-DPI monitor restores the saved icon position");
    auto replacementSecondary = secondary;
    replacementSecondary.stableId = L"secondary-device-after-dock-reconnect";
    MonitorService::DisplayTopologySnapshot replacementIconTopology;
    replacementIconTopology.virtualScreen = dualTopology.virtualScreen;
    replacementIconTopology.monitors = { primary, replacementSecondary };
    replacementIconTopology.signature =
        MonitorService::BuildTopologySignature(replacementIconTopology);
    POINT replacementIdentityPoint{};
    Check(reloadedSecondaryAnchor !=
              reloadedIconLayout.Anchors().end() &&
          DesktopIconLayoutService::ResolveOnlinePoint(
              *reloadedSecondaryAnchor, replacementIconTopology,
              replacementIdentityPoint) &&
          replacementIdentityPoint.x == 2070 &&
          replacementIdentityPoint.y == 150,
          "desktop icon anchor survives a unique monitor identity replacement");

    // These isolated desktop paths are absent from the real Explorer view,
    // so restoration fails without touching the user's actual desktop files.
    reloadedIconLayout.BeginTopologyRecovery(dualTopology);
    int recoveryTicks = 0;
    while (reloadedIconLayout.HasPendingTopologyRecovery() && recoveryTicks < 8) {
        reloadedIconLayout.ProcessTopologyRecoveryBatch(32);
        ++recoveryTicks;
    }
    Check(!reloadedIconLayout.HasPendingTopologyRecovery() && recoveryTicks <= 8,
          "failed Explorer restoration stops after bounded retry rounds");
    const fs::path newlyCreatedIcon = iconDesktopRoot / "NewAfterRecovery.txt";
    WriteText(newlyCreatedIcon, "new");
    Check(reloadedIconLayout.UpdateFromPositions(
              dualTopology,
              { { secondaryIcon.wstring(), POINT{ 500, 300 } },
                { newlyCreatedIcon.wstring(), POINT{ 700, 300 } } }),
          "capture continues for unrelated paths after a failed recovery");
    POINT protectedSecondaryPoint{};
    const auto protectedSecondaryAnchor = std::find_if(
        reloadedIconLayout.Anchors().begin(), reloadedIconLayout.Anchors().end(),
        [&](const DesktopIconAnchor& anchor) {
            return _wcsicmp(anchor.path.c_str(), secondaryIcon.c_str()) == 0;
        });
    Check(reloadedIconLayout.Anchors().size() == 3 &&
          protectedSecondaryAnchor != reloadedIconLayout.Anchors().end() &&
          DesktopIconLayoutService::ResolveOnlinePoint(
              *protectedSecondaryAnchor, dualTopology, protectedSecondaryPoint) &&
          protectedSecondaryPoint.x == 2070 && protectedSecondaryPoint.y == 150,
          "failed restoration cannot overwrite the saved anchor with a primary projection");
    Check(reloadedIconLayout.UpdateFromPositions(
              dualTopology,
              { { secondaryIcon.wstring(), POINT{ 2070, 150 } } }) &&
          reloadedIconLayout.UpdateFromPositions(
              dualTopology,
              { { secondaryIcon.wstring(), POINT{ 2220, 300 } } }),
          "a verified recovered path resumes ordinary position capture");
    const auto resumedAnchor = std::find_if(
        reloadedIconLayout.Anchors().begin(), reloadedIconLayout.Anchors().end(),
        [&](const DesktopIconAnchor& anchor) {
            return _wcsicmp(anchor.path.c_str(), secondaryIcon.c_str()) == 0;
        });
    POINT resumedPoint{};
    Check(resumedAnchor != reloadedIconLayout.Anchors().end() &&
          DesktopIconLayoutService::ResolveOnlinePoint(
              *resumedAnchor, dualTopology, resumedPoint) &&
          resumedPoint.x == 2220 && resumedPoint.y == 300,
          "verified recovery releases capture protection for later user moves");
    DesktopIconLayoutService batchRecovery(ReadRecoveryPosition, nullptr, QueueRecoveryPositions);
    recoveryPositions = {{primaryIcon.wstring(), {2070, 150}},
                         {secondaryIcon.wstring(), {120, 160}}};
    recoveryBatchCalls = 0;
    Check(batchRecovery.UpdateFromPositions(dualTopology,
        {{primaryIcon.wstring(), {120, 160}}, {secondaryIcon.wstring(), {2070, 150}}}),
        "seed startup layout with occupied destination cells");
    batchRecovery.BeginTopologyRecovery(dualTopology);
    batchRecovery.ProcessTopologyRecoveryBatch(1);
    Check(recoveryBatchCalls == 1 && recoveryBatchPositions.size() == 2 &&
          batchRecovery.HasPendingTopologyRecovery(),
          "restoration submits the complete layout even when verification is limited to one item");
    batchRecovery.CaptureStable(dualTopology);
    POINT protectedStartupPoint{};
    Check(DesktopIconLayoutService::ResolveOnlinePoint(batchRecovery.Anchors().front(), dualTopology,
          protectedStartupPoint) && protectedStartupPoint.x == 120 && protectedStartupPoint.y == 160,
          "accepted but unapplied startup recovery cannot overwrite saved anchors");
    for (const auto& position : recoveryBatchPositions) recoveryPositions[position.first] = position.second;
    batchRecovery.ProcessTopologyRecoveryBatch(1);
    recoveryPositions[primaryIcon.wstring()] = {350, 250};
    Check(batchRecovery.RecordUserPlacement(dualTopology, primaryIcon.wstring(), {350, 250}),
          "a native user drop supersedes a batch recovery target");
    batchRecovery.ProcessTopologyRecoveryBatch(1);
    Check(!batchRecovery.HasPendingTopologyRecovery() && recoveryBatchCalls == 1 &&
          recoveryPositions[primaryIcon.wstring()].x == 350 && recoveryPositions[primaryIcon.wstring()].y == 250 &&
          recoveryPositions[secondaryIcon.wstring()].x == 2070 && recoveryPositions[secondaryIcon.wstring()].y == 150,
          "later verification does not reapply old positions or displace an already restored icon");
    batchRecovery.BeginTopologyRecovery(dualTopology);
    batchRecovery.ProcessTopologyRecoveryBatch(32);
    batchRecovery.ProcessTopologyRecoveryBatch(32);
    Check(recoveryBatchCalls == 1 && !batchRecovery.HasPendingTopologyRecovery(),
          "already aligned desktop does not receive a redundant shell write");
    batchRecovery.BeginTopologyRecovery(dualTopology);
    recoveryPositions[secondaryIcon.wstring()] = {450, 600};
    batchRecovery.ProcessTopologyRecoveryBatch(32, {secondaryIcon.wstring()});
    batchRecovery.ProcessTopologyRecoveryBatch(32);
    Check(recoveryBatchCalls == 1 && !batchRecovery.HasPendingTopologyRecovery(),
          "newly grouped icons are excluded during pending recovery");
    // One icon's delayed recovery must not undo a successful icon's later
    // native move to the negative-coordinate second monitor.
    auto leftTopology = dualTopology;
    leftTopology.monitors = { primary, leftMonitor };
    leftTopology.virtualScreen = { -2560, -200, 1920, 1240 };
    leftTopology.signature = MonitorService::BuildTopologySignature(leftTopology);
    DesktopIconLayoutService successfulRecovery(ReadRecoveryPosition, WriteRecoveryPosition);
    recoveryPositions = {{ primaryIcon.wstring(), { 400, 300 } },
                         { secondaryIcon.wstring(), { 500, 300 } }};
    recoveryWrites.clear();
    recoveryFailure = primaryIcon.wstring();
    Check(successfulRecovery.UpdateFromPositions(leftTopology,
        {{ primaryIcon.wstring(), {120, 160} },
         { secondaryIcon.wstring(), leftPoint }}), "seed recovery with left-screen anchors");
    successfulRecovery.BeginTopologyRecovery(leftTopology);
    successfulRecovery.ProcessTopologyRecoveryBatch(32);
    Check(recoveryWrites[secondaryIcon.wstring()] == 1 &&
          successfulRecovery.HasPendingTopologyRecovery(),
          "successful icon is restored once while another icon keeps retrying");
    const POINT userMovedPoint{ -2110, 250 };
    recoveryPositions[secondaryIcon.wstring()] = userMovedPoint;
    Check(successfulRecovery.CaptureStable(leftTopology),
          "user moves can be captured while unrelated restoration is pending");
    for (int tick = 0; tick < 5; ++tick) successfulRecovery.ProcessTopologyRecoveryBatch(32);
    POINT movedAnchor{};
    const auto movedIcon = std::find_if(successfulRecovery.Anchors().begin(),
        successfulRecovery.Anchors().end(), [&](const DesktopIconAnchor& anchor) {
            return anchor.path == secondaryIcon.wstring();
        });
    Check(recoveryWrites[secondaryIcon.wstring()] == 1 &&
          recoveryPositions[secondaryIcon.wstring()].x == userMovedPoint.x &&
          movedIcon != successfulRecovery.Anchors().end() &&
          DesktopIconLayoutService::ResolveOnlinePoint(*movedIcon, leftTopology, movedAnchor) &&
          movedAnchor.x == userMovedPoint.x && movedAnchor.y == userMovedPoint.y,
          "later retry rounds never pull a user-moved icon back to its old screen");

    const fs::path draggedFolder = iconDesktopRoot / "DraggedFolder";
    const fs::path draggedShortcut = iconDesktopRoot / "DraggedShortcut.lnk";
    fs::create_directories(draggedFolder, ec);
    WriteText(draggedShortcut, "shortcut");
    DesktopIconLayoutService nativeDrop(ReadRecoveryPosition, WriteRecoveryPosition);
    Check(nativeDrop.UpdateFromPositions(leftTopology,
        {{ draggedFolder.wstring(), {120, 160} },
         { draggedShortcut.wstring(), {240, 160} }}), "seed native folder and shortcut on primary");
    recoveryPositions[draggedFolder.wstring()] = {400, 300};
    recoveryPositions[draggedShortcut.wstring()] = {500, 300};
    recoveryWrites.clear();
    nativeDrop.BeginTopologyRecovery(leftTopology);
    Check(nativeDrop.RecordUserPlacement(leftTopology, draggedFolder.wstring(), {-2110, 250}) &&
          nativeDrop.RecordUserPlacement(leftTopology, draggedShortcut.wstring(), {-1960, 250}),
          "confirmed native folder and shortcut drops supersede queued primary positions");
    nativeDrop.ProcessTopologyRecoveryBatch(32);
    Check(recoveryWrites[draggedFolder.wstring()] == 0 &&
          recoveryWrites[draggedShortcut.wstring()] == 0,
          "cancelled old targets cannot snap newly dropped folders or shortcuts back");
    DesktopIconLayoutService persistedDrop;
    Check(persistedDrop.Load(), "native drop anchors are saved immediately");
    Check(persistedDrop.Anchors().size() == 2 && persistedDrop.Anchors()[0].userPlaced &&
          persistedDrop.Anchors()[1].userPlaced, "explicit drops remain protected after restart");
    Check(persistedDrop.UpdateFromPositions(primaryOnly,
        {{ draggedFolder.wstring(), {400, 300} },
         { draggedShortcut.wstring(), {500, 300} }}),
          "power-off projections do not replace native second-screen drops");
    bool folderReturned = false, shortcutReturned = false;
    for (const auto& anchor : persistedDrop.Anchors()) {
        POINT restored{};
        if (!DesktopIconLayoutService::ResolveOnlinePoint(anchor, leftTopology, restored)) continue;
        if (anchor.path == draggedFolder.wstring())
            folderReturned = restored.x == -2110 && restored.y == 250;
        if (anchor.path == draggedShortcut.wstring())
            shortcutReturned = restored.x == -1960 && restored.y == 250;
    }
    Check(folderReturned && shortcutReturned,
          "screen power cycle restores folder and shortcut to their new second-screen locations");
    DesktopIconLayoutService passive(ReadRecoveryPosition, nullptr, QueueRecoveryPositions);
    Check(passive.UpdateFromPositions(dualTopology, {{primaryIcon.wstring(), {100, 100}},
        {secondaryIcon.wstring(), {200, 100}}, {draggedFolder.wstring(), {300, 100}}}),
        "seed layout before an Explorer reshuffle");
    recoveryPositions = {{primaryIcon.wstring(), {100, 500}}, {secondaryIcon.wstring(), {200, 500}},
        {draggedFolder.wstring(), {300, 500}}};
    POINT sampled{};
    Check(passive.CaptureStable(dualTopology) &&
        DesktopIconLayoutService::ResolveOnlinePoint(passive.Anchors().front(), dualTopology, sampled) &&
        sampled.y == 100, "one mass rearrangement sample does not overwrite stable coordinates");
    Check(passive.CaptureStable(dualTopology) &&
        DesktopIconLayoutService::ResolveOnlinePoint(passive.Anchors().front(), dualTopology, sampled) &&
        sampled.y == 100 && passive.HasPendingTopologyRecovery(),
        "repeated passive shifts trigger recovery instead of replacing saved positions");
    recoveryBatchPositions.clear();
    passive.ProcessTopologyRecoveryBatch(6);
    Check(recoveryBatchPositions.size() == 3 && recoveryBatchPositions[0].second.y == 100,
          "mass displacement submits the original layout for recovery");
    Check(passive.CaptureStable(dualTopology, {}, true) && !passive.HasPendingTopologyRecovery() &&
        DesktopIconLayoutService::ResolveOnlinePoint(passive.Anchors().front(), dualTopology, sampled) &&
        sampled.y == 500, "an explicit layout restore cancels passive recovery");
    std::vector<std::pair<std::wstring, POINT>> slots{{L"B", {-670, 211}}, {L"A", {-770, 111}}};
    Check(DesktopIconLayoutService::PlanColumnSlots({-800,0,0,500}, {100,100},
        {{-770,11},{-770,111},{-670,211}}, {{-800,211,-700,300}}, slots) &&
        slots.front().first == L"A" && slots.front().second.y == 111 &&
        slots.back().second.x == -770 && slots.back().second.y == 311,
        "column repair retains the real grid offset and skips system icons and fences");
    Check(!DesktopIconLayoutService::PlanColumnSlots({-800,0,-700,90}, {100,100},
        {}, {}, slots) && slots.back().second.y == 311, "insufficient space keeps the previous plan intact");
    using Slot = DesktopIconLayoutService::RecoverySlot;
    std::vector<Slot> automatic{
        {{-679,302}, {-779,202}}, {{-779,402}, {-779,402}},
        {{-779,502}, {-779,402}}, {{-279,202}, {-279,202}, true}};
    Check(DesktopIconLayoutService::PlanRecoverySlots({-800,0,0,700}, {100,100},
        {{-779,102},{-779,202},{-679,302},{-779,402},{-779,502},{-279,202}},
        {{-800,502,-700,600}}, automatic, true) &&
        automatic[0].target.x == -779 && automatic[0].target.y == 2 &&
        automatic[1].target.y == 402 && automatic[2].target.y == 302 &&
        automatic[3].target.x == -279 && automatic[3].target.y == 202,
        "startup fills holes without displacing manual, correctly aligned or system icons");
    std::vector<Slot> overlapping{{{21,102}, {21,102}}};
    Check(DesktopIconLayoutService::PlanRecoverySlots({0,0,800,600}, {100,100},
        {{21,102},{21,102}}, {}, overlapping, false) &&
        overlapping[0].target.y == 2, "one visible duplicate still reserves the shared cell");
    std::vector<Slot> reconnect{{{21,2},{321,302}}, {{21,102},{21,102}}};
    Check(DesktopIconLayoutService::PlanRecoverySlots({0,0,800,600}, {100,100},
        {{21,2},{21,102}}, {}, reconnect, false) && reconnect[0].target.x == 321 &&
        reconnect[0].target.y == 302 && reconnect[1].target.y == 102,
        "hotplug restores valid anchors without compacting intentional gaps");
    DesktopIconLayoutService startup(ReadRecoveryPosition, nullptr, QueueRecoveryPositions, ReadRecoveryGrid);
    recoveryPositions = {{primaryIcon.wstring(), {21,302}}, {secondaryIcon.wstring(), {121,402}},
                         {draggedFolder.wstring(), {521,402}}};
    Check(startup.UpdateFromPositions(dualTopology, {{primaryIcon.wstring(), {21,302}},
          {secondaryIcon.wstring(), {21,302}}}) &&
          startup.RecordUserPlacement(dualTopology, draggedFolder.wstring(), {521,402}),
          "seed duplicate legacy anchors and one user drop");
    const std::vector<std::wstring> groupedPaths{draggedShortcut.wstring()};
    recoveryBatchCalls = 0;
    startup.BeginTopologyRecovery(dualTopology, groupedPaths, {primary.stableId});
    Check(!startup.PrepareRecovery(dualTopology, groupedPaths, {}) && recoveryBatchCalls == 0 &&
          startup.PrepareRecovery(dualTopology, groupedPaths, {}),
          "startup waits for consecutive stable desktop samples");
    startup.ProcessTopologyRecoveryBatch(6, groupedPaths);
    Check(recoveryBatchCalls == 1 && recoveryBatchPositions.size() == 1 &&
          recoveryBatchPositions.front().first == secondaryIcon.wstring() &&
          recoveryBatchPositions.front().second.x == 21 && recoveryBatchPositions.front().second.y == 2 &&
          fs::exists(iconStateRoot / "desktop-icon-layout.before-compact.dat"),
          "startup backs up and submits only the displaced shortcut");
    recoveryPositions[secondaryIcon.wstring()] = {21,2};
    startup.ProcessTopologyRecoveryBatch(6, groupedPaths);
    Check(!startup.HasPendingTopologyRecovery() && recoveryBatchCalls == 1 &&
          startup.CaptureStable(dualTopology, groupedPaths) && !startup.HasPendingTopologyRecovery(),
          "idle capture after repair does not schedule another rearrangement");
    recoveryPositions[secondaryIcon.wstring()] = {421,502};
    startup.BeginTopologyRecovery(dualTopology, groupedPaths);
    recoveryPositions[draggedFolder.wstring()] = {21,2};
    Check(startup.RecordUserPlacement(dualTopology, draggedFolder.wstring(), {21,2}) &&
          startup.PrepareRecovery(dualTopology, groupedPaths, {}),
          "a new user drop takes priority over another pending destination");
    startup.ProcessTopologyRecoveryBatch(6, groupedPaths);
    Check(recoveryBatchPositions.size() == 1 && recoveryBatchPositions.front().first == secondaryIcon.wstring() &&
          recoveryBatchPositions.front().second.y != 2,
          "recovery does not overwrite the newly dropped file or resubmit unrelated icons");
    DesktopIconLayoutService swapped(ReadRecoveryPosition, nullptr, QueueRecoveryPositions, ReadRecoveryGrid);
    recoveryPositions = {{primaryIcon.wstring(), {2070,150}}, {secondaryIcon.wstring(), {21,302}}};
    Check(swapped.UpdateFromPositions(dualTopology, {{primaryIcon.wstring(), {21,302}},
        {secondaryIcon.wstring(), {2070,150}}}), "seed projected multi-monitor anchors");
    swapped.BeginTopologyRecovery(dualTopology);
    Check(swapped.PrepareRecovery(dualTopology, {}, {}), "reconnect can exchange occupied cells across monitors");
    swapped.ProcessTopologyRecoveryBatch(6);
    Check(recoveryBatchPositions.size() == 2 && recoveryBatchPositions.front().second.x == 21 &&
        recoveryBatchPositions.front().second.y == 302 && recoveryBatchPositions.back().second.x == 2070 &&
        recoveryBatchPositions.back().second.y == 150, "temporary projections do not replace either saved anchor");
    POINT freeCell{};
    Check(DesktopShellService::FindFreeCell({-800,0,0,600}, {-779,102}, {100,140}, 48,
        {{-778,103}}, freeCell) && freeCell.x == -679 && freeCell.y == 102,
        "drop uses the nearest free cell on the same screen despite DPI rounding");
    Check(!DesktopShellService::FindFreeCell({0,0,100,100}, {21,2}, {100,100}, 48,
        {{21,2}}, freeCell), "a full monitor cannot spill onto a neighbouring display or displace another icon");
    Check(DesktopShellService::FindFreeCell({0,0,300,300}, {121,102}, {100,100}, 48,
        {{21,2}}, freeCell) && freeCell.x == 121 && freeCell.y == 102,
        "an unoccupied drop point is preserved");
    SetEnvironmentVariableW(L"DESKTODO_DESKTOP_ROOT", nullptr);
    SetEnvironmentVariableW(L"DESKTODO_DATA_ROOT", nullptr);

    const RECT filingArea{-1920, -100, 0, 940};
    auto cell = DesktopShellService::SnapToCell({-94, 297}, {21, 2}, {115, 147});
    Check(cell.x == -94 && cell.y == 296, "grid snapping respects a nonzero origin and one-pixel DPI rounding");
    Fence occupied;
    occupied.monitorOnline = true;
    occupied.rect = DesktopOrganization::NextBounds(filingArea, {});
    auto secondBounds = DesktopOrganization::NextBounds(filingArea, {occupied});
    Check(occupied.rect.right == -16 && occupied.rect.top == -84 &&
          secondBounds.top == occupied.rect.bottom + 12 && secondBounds.left == occupied.rect.left,
          "organizer fills a negative-coordinate work area from the upper right without overlap");
    std::vector<DesktopItem> gameItems(1);
    gameItems[0].name = L"Game";
    GridLayoutService::LayoutGameLauncher({ 100, 100, 460, 340 }, gameItems);
    Check(gameItems[0].hitRect.left == 108 &&
          gameItems[0].hitRect.right == 452 &&
          gameItems[0].iconRect.right > gameItems[0].iconRect.left,
          "game container lays out one large launch card");

    Check(SNAP_THRESHOLD == 10, "snap threshold is ten physical pixels");

    PomodoroTimerState timer;
    Check(timer.remainingSeconds == PomodoroTimer::FocusSeconds && timer.focusPhase,
          "pomodoro starts with a twenty-five minute focus session");
    PomodoroTimer::Tick(timer);
    Check(timer.remainingSeconds == PomodoroTimer::FocusSeconds,
          "paused pomodoro does not count down");
    timer.running = true;
    timer.remainingSeconds = 1;
    Check(PomodoroTimer::Tick(timer) && !timer.focusPhase &&
          timer.remainingSeconds == PomodoroTimer::BreakSeconds &&
          timer.completedFocusSessions == 1,
          "completed focus session switches to a five-minute break");
    PomodoroTimer::Reset(timer);
    Check(!timer.running && timer.remainingSeconds == PomodoroTimer::BreakSeconds,
          "pomodoro reset restores the current phase duration");

    std::vector<TodoItem> todos;
    Check(!TodoList::Add(todos, L"   "), "todo list rejects an empty task");
    Check(TodoList::Add(todos, L"  Review layout  ") &&
          todos[0].text == L"Review layout", "todo list trims and adds a task");
    Check(TodoList::Toggle(todos, 0) && TodoList::Remaining(todos) == 0,
          "todo item can be marked complete");
    Check(TodoList::Update(todos, 0, L"  Review the complete long task text  ") &&
          todos[0].text == L"Review the complete long task text",
          "todo item text can be edited and trimmed");
    Check(!TodoList::Update(todos, 0, L"   ") &&
          todos[0].text == L"Review the complete long task text",
          "todo edit rejects empty text without losing the task");
    Check(TodoList::Remove(todos, 0) && todos.empty(),
          "todo item can be deleted");
    Check(TodoList::Add(todos, L"Normal", TodoPriority::Normal, L"2026-08-03") &&
          TodoList::Add(todos, L"Urgent", TodoPriority::High, L"2026-07-29") &&
          TodoList::Add(todos, L"Someday", TodoPriority::Low),
          "todo items accept priority and optional due dates");
    TodoList::Sort(todos, TodoSortMode::Priority);
    Check(todos.front().text == L"Urgent" &&
          TodoList::IsValidDueDate(todos.front().dueDate),
          "todo priority sorting keeps the high-priority task first");
    TodoList::Sort(todos, TodoSortMode::DueDate);
    Check(todos.front().dueDate == L"2026-07-29" &&
          !TodoList::IsValidDueDate(L"2026-02-30"),
          "todo due-date sorting and calendar validation are deterministic");

    const RECT capture = CaptureRegion::Normalize({ 400, 300 }, { 100, 80 });
    Check(capture.left == 100 && capture.top == 80 &&
          capture.right == 400 && capture.bottom == 300,
          "screenshot selection normalizes reverse dragging");
    Check(CaptureRegion::IsValid(capture), "screenshot selection accepts a visible region");
    const SIZE preview = CaptureRegion::FitPreview({ 0, 0, 1600, 1200 });
    Check(preview.cx == 800 && preview.cy == 600,
          "pinned screenshot preview preserves aspect ratio");
    const CaptureToolbarLayout toolbar = CaptureToolbar::Build(
        { 1700, 900, 1910, 1070 }, { 0, 0, 1920, 1080 });
    Check(toolbar.bounds.bottom <= 1080 && toolbar.bounds.top < 900,
          "capture toolbar flips above a selection near the screen bottom");
    Check(toolbar.bounds.left >= 0 && toolbar.bounds.right <= 1920,
          "capture toolbar remains inside the physical screen bounds");
    constexpr CaptureAction expectedTools[] = {
        CaptureAction::Rectangle, CaptureAction::Arrow, CaptureAction::Pen, CaptureAction::Text,
        CaptureAction::Move, CaptureAction::Undo, CaptureAction::Redo, CaptureAction::Clear,
        CaptureAction::Ocr, CaptureAction::LatexOcr, CaptureAction::Translate,
        CaptureAction::Pin, CaptureAction::Save, CaptureAction::Cancel, CaptureAction::Copy
    };
    static_assert(std::size(expectedTools) == ToolbarActions.size());
    for (size_t i = 0; i < std::size(expectedTools); ++i) {
        const auto& rect = toolbar.buttons[i];
        Check(CaptureToolbar::HitTest(toolbar, {rect.left + 2, rect.top + 2}) == expectedTools[i],
              "the displayed capture action and its hit target agree");
    }
    const CapturePropertyLayout textProperties = CaptureToolbar::BuildProperty(
        toolbar, { 0, 0, 1920, 1080 }, true);
    Check(textProperties.bounds.bottom < toolbar.bounds.top, "properties flip above an upper toolbar");
    RECT stack{}, overlap{};
    UnionRect(&stack, &toolbar.bounds, &textProperties.bounds);
    auto hint = CaptureToolbar::HintBounds(toolbar.buttons.back(), stack, {0,0,1920,1080}, 120);
    Check(!IsRectEmpty(&hint) && !IntersectRect(&overlap, &hint, &stack) && hint.right <= 1920,
          "capture hint clears an upper property panel and stays on the same monitor");
    const RECT narrowScreen{-500, -200, 0, 540};
    auto narrowBar = CaptureToolbar::Build({-450,-195,-20,-180}, narrowScreen);
    auto narrowProps = CaptureToolbar::BuildProperty(narrowBar, narrowScreen, true);
    UnionRect(&stack, &narrowBar.bounds, &narrowProps.bounds);
    hint = CaptureToolbar::HintBounds(narrowBar.buttons.front(), stack, narrowScreen, 120);
    Check(hint.left >= narrowScreen.left && hint.top >= stack.bottom &&
          narrowProps.fontButton.left >= narrowScreen.left &&
          narrowProps.colorButtons.back().right <= narrowScreen.right,
          "negative-origin monitor contains text options and lower hint");
    Check(textProperties.bounds.left >= 0 && textProperties.bounds.right <= 1920 &&
          textProperties.bounds.top >= 0 && textProperties.bounds.bottom <= 1080,
          "capture text property panel remains inside the physical screen bounds");
    Check(PtInRect(&textProperties.fontButton,
                   { textProperties.fontButton.left + 2,
                     textProperties.fontButton.top + 2 }) &&
          PtInRect(&textProperties.colorButtons.back(),
                   { textProperties.colorButtons.back().left + 2,
                     textProperties.colorButtons.back().top + 2 }),
          "capture property panel exposes font and color controls");
    Check(!ShellIntegrationService::IsProtectedDesktopItem(
          L"C:\\Users\\test\\Desktop\\DeskTodo.lnk"),
          "DeskTodo desktop item can be collected explicitly");
    Check(!ShellIntegrationService::IsProtectedDesktopItem(
          L"C:\\Users\\test\\Desktop\\Other.lnk"),
          "other desktop shortcuts remain eligible for collection");

    BlackHole::Settings unsafeBlackHoleSettings;
    unsafeBlackHoleSettings.renderScale = 8.0f;
    unsafeBlackHoleSettings.fovScale = 10.0f;
    unsafeBlackHoleSettings.adiskHeight = 5.0f;
    unsafeBlackHoleSettings.bloomIterations = 20;
    unsafeBlackHoleSettings.gamma = 0.5f;
    const BlackHole::Settings safeBlackHoleSettings =
        BlackHole::Settings::Sanitize(unsafeBlackHoleSettings);
    Check(safeBlackHoleSettings.renderScale == 1.0f &&
          safeBlackHoleSettings.fovScale == 4.0f &&
          safeBlackHoleSettings.adiskHeight == 1.0f &&
          safeBlackHoleSettings.bloomIterations == 8 &&
          safeBlackHoleSettings.gamma == 1.0f,
          "black hole settings are clamped to safe rendering limits");

    auto fakeBlackHoleBackend = std::make_unique<FakeBlackHoleBackend>();
    FakeBlackHoleBackend* fakeBlackHoleBackendView = fakeBlackHoleBackend.get();
    BlackHole::Component blackHole(std::move(fakeBlackHoleBackend));
    BlackHole::SurfaceDescriptor blackHoleSurface;
    blackHoleSurface.device = reinterpret_cast<void*>(1);
    blackHoleSurface.target = reinterpret_cast<void*>(2);
    blackHoleSurface.width = 640;
    blackHoleSurface.height = 360;
    Check(blackHole.Initialize(blackHoleSurface) && fakeBlackHoleBackendView->initialized,
          "black hole component initializes with a bounded host surface");
    blackHole.UpdateSettings(unsafeBlackHoleSettings);
    BlackHole::FrameContext blackHoleFrame;
    BlackHole::FrameStats blackHoleStats;
    Check(blackHole.RenderFrame(blackHoleFrame, blackHoleStats) &&
          fakeBlackHoleBackendView->renderCount == 1 &&
          fakeBlackHoleBackendView->lastSettings.renderScale == 1.0f,
          "black hole component sends sanitized settings to its backend");
    blackHoleFrame.hostVisible = false;
    Check(blackHole.RenderFrame(blackHoleFrame, blackHoleStats) &&
          fakeBlackHoleBackendView->suspended,
          "hidden black hole component suspends without rendering");
    blackHoleFrame.hostVisible = true;
    blackHoleFrame.onBatterySaver = true;
    Check(blackHole.RenderFrame(blackHoleFrame, blackHoleStats) &&
          !fakeBlackHoleBackendView->lastSettings.bloom &&
          fakeBlackHoleBackendView->lastSettings.renderScale <= 0.5f,
          "battery saver disables bloom and reduces black hole resolution");
    blackHole.NotifyDeviceLost();
    Check(!blackHole.RenderFrame(blackHoleFrame, blackHoleStats),
          "device loss blocks rendering until reinitialization");
    blackHole.Shutdown();
    Check(fakeBlackHoleBackendView->shutdown &&
          blackHole.State() == BlackHole::ComponentState::Stopped,
          "black hole component releases its backend on shutdown");

    const RECT secondaryWorkArea{ -1600, 0, 0, 900 };
    const auto secondarySettings = SettingsWindowLayout::FitToWorkArea(
        secondaryWorkArea, { -800, 450 });
    Check(secondarySettings.rect.left >= secondaryWorkArea.left &&
          secondarySettings.rect.right <= secondaryWorkArea.right &&
          secondarySettings.rect.top >= secondaryWorkArea.top &&
          secondarySettings.rect.bottom <= secondaryWorkArea.bottom,
          "settings window remains fully visible on a negative-coordinate monitor");
    const RECT compactWorkArea{ 1920, -480, 2560, 0 };
    const auto compactSettings = SettingsWindowLayout::FitToWorkArea(
        compactWorkArea, { 2500, -40 });
    Check(compactSettings.scale < 1.0f &&
          compactSettings.rect.left >= compactWorkArea.left &&
          compactSettings.rect.right <= compactWorkArea.right &&
          compactSettings.rect.top >= compactWorkArea.top &&
          compactSettings.rect.bottom <= compactWorkArea.bottom,
          "settings controls scale down to fit a smaller secondary monitor");
    SettingsMonitorCheck attachedMonitors;
    EnumDisplayMonitors(nullptr, nullptr, CheckSettingsOnMonitor,
                        reinterpret_cast<LPARAM>(&attachedMonitors));
    Check(attachedMonitors.monitorCount >= 1 && attachedMonitors.allFit,
          "settings window fits every attached monitor work area");

    Fence movingFence;
    movingFence.id = L"moving";
    movingFence.rect = { 0, 0, 100, 100 };
    Fence targetFence;
    targetFence.id = L"target";
    targetFence.rect = { 109, 0, 209, 100 };
    // A reconnect can leave the persisted/runtime online flag stale even
    // though both rectangles are visibly on the recovered monitor. Snapping
    // must use the immutable interaction topology instead of that flag.
    targetFence.monitorOnline = false;
    MonitorService::MonitorSnapshot snapPrimary;
    snapPrimary.stableId = L"snap-primary";
    snapPrimary.monitorRect = { -1000, -1000, 1000, 1000 };
    snapPrimary.workArea = snapPrimary.monitorRect;
    snapPrimary.primary = true;
    MonitorService::MonitorSnapshot snapSecondary;
    snapSecondary.stableId = L"snap-secondary";
    snapSecondary.monitorRect = { 1000, -1000, 2000, 1000 };
    snapSecondary.workArea = snapSecondary.monitorRect;
    MonitorService::DisplayTopologySnapshot snapTopology;
    snapTopology.virtualScreen = { -1000, -1000, 2000, 1000 };
    snapTopology.monitors = { snapPrimary, snapSecondary };
    snapTopology.signature =
        MonitorService::BuildTopologySignature(snapTopology);
    SnapManager snapManager;
    const SnapResult snapResult = snapManager.ApplySnap(
        movingFence.id, movingFence.rect, { movingFence, targetFence },
        snapTopology);
    Check(snapResult.snappedX && !snapResult.lines.empty(),
          "visible reconnect fence snaps even when monitorOnline is stale");
    if (!snapResult.lines.empty()) {
        const auto& line = snapResult.lines.front();
        Check(line.start.y >= 0 && line.end.y <= 100,
              "fence snap guide stays within the two participating fences");
    }
    const SnapResult desktopOnlySnap = snapManager.ApplySnap(
        movingFence.id, {-998, -997, -898, -897}, { movingFence },
        snapTopology, FenceSnapMode::Classic);
    Check(!desktopOnlySnap.snappedX && !desktopOnlySnap.snappedY &&
              desktopOnlySnap.lines.empty(),
          "classic snapping keeps desktop edges free");

    Fence boundaryMoving;
    boundaryMoving.id = L"boundary-moving";
    boundaryMoving.rect = { 891, 0, 991, 100 };
    Fence otherMonitorTarget;
    otherMonitorTarget.id = L"other-monitor-target";
    otherMonitorTarget.rect = { 1000, 0, 1100, 100 };
    const SnapResult crossMonitorSnap = snapManager.ApplySnap(
        boundaryMoving.id, boundaryMoving.rect,
        { boundaryMoving, otherMonitorTarget }, snapTopology);
    Check(!crossMonitorSnap.snappedX && !crossMonitorSnap.snappedY &&
              crossMonitorSnap.lines.empty(),
          "fence snapping never crosses monitor boundaries");

    auto moveAt = [&](LONG x) {
        return snapManager.ApplySnap(movingFence.id, {x, 20, x + 100, 120},
            {targetFence}, snapTopology);
    };
    snapManager.Clear();
    Check(moveAt(-4).snappedRect.right == 104, "adjacent edges engage at eight DIPs with a five DIP gap");
    Check(moveAt(16).snappedRect.right == 104, "sticky edge holds at twelve DIPs");
    Check(!moveAt(17).snappedX, "sticky edge releases beyond twelve DIPs");
    Check(snapManager.ApplySnap(movingFence.id, {3, 20, 103, 120}, {targetFence},
        snapTopology, FenceSnapMode::Flush).snappedRect.right == 109, "flush mode leaves no gap");
    Check(!snapManager.ApplySnap(movingFence.id, {3, 20, 103, 120}, {targetFence},
        snapTopology, FenceSnapMode::Free).snappedX, "free mode bypasses magnetic placement");
    auto resize = snapManager.ApplySnap(movingFence.id, {3, 20, 103, 120}, {targetFence},
        snapTopology, FenceSnapMode::Spaced, ResizeEdge::Right);
    Check(resize.snappedRect.left == 3 && resize.snappedRect.right == 104 &&
        resize.snappedRect.top == 20, "resizing snaps only the edge being dragged");
    snapTopology.monitors[1].dpiX = snapTopology.monitors[1].dpiY = 144;
    snapTopology.monitors[1].workArea.bottom = 940;
    auto workSnap = snapManager.ApplySnap(movingFence.id, {1890, 829, 1990, 929}, {},
        snapTopology);
    Check(workSnap.snappedRect.right == 2000 && workSnap.snappedRect.bottom == 940 &&
          workSnap.lines.size() == 2 && workSnap.lines.front().start.y == 840,
          "150 percent monitor uses scaled thresholds and short taskbar-safe edge guides");
    targetFence.monitorPlacement = {L"disconnected", 0, 0, 100, 100, 100, true};
    Check(!moveAt(0).snappedX, "offline fence geometry cannot attract a drag on the remaining monitor");
    fs::remove_all(root, ec);
    std::cout << "DeskTodo.Next native checks: " << checks
              << ", failures: " << failures << '\n';
    return failures == 0 ? 0 : 1;
}
