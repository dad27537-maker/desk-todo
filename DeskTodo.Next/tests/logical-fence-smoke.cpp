#include "Managers/FenceManager.h"
#include "Services/DesktopPathService.h"
#include "Services/FileService.h"
#include "Services/FileMoveService.h"
#include "Services/ManagedStorage.h"
#include "Services/ConfigService.h"
#include "Services/ShellIntegrationService.h"

#include <Windows.h>
#include <objbase.h>
#include <filesystem>
#include <fstream>
#include <iostream>

// Exercise the same handoff flag as AppCore. Keep the fixture for the
// managed import probe, which consumes the exact serialized JSON.
static int UnifiedHandoffProbe(bool mixedSeparators) {
    namespace fs = std::filesystem;
    const auto root = fs::current_path() / L"unified-fixture";
    if (!fs::create_directory(root)) return 70;
    for (const auto name : { L"data", L"desktop", L"public", L"mapped", L"storage" })
        fs::create_directory(root / name);
    if (!SetEnvironmentVariableW(L"DESKTODO_DATA_ROOT", (root / L"data").c_str()) ||
        !SetEnvironmentVariableW(L"DESKTODO_DESKTOP_ROOT", (root / L"desktop").c_str()) ||
        !SetEnvironmentVariableW(L"DESKTODO_PUBLIC_DESKTOP_ROOT", (root / L"public").c_str())) return 71;
    if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED))) return 72;
    struct ComScope { ~ComScope() { CoUninitialize(); } } com;
    // Cross-volume staging adds a long directory name. The entire tree,
    // including enumeration and verification, must accept > MAX_PATH.
    const auto deepSource = ManagedStorage::ExtendedPath(root / L"long-source");
    const auto stage = ManagedStorage::ExtendedPath(root / L".DeskTodo-stage-test");
    const auto suffix = fs::path(std::wstring(105, L'a')) / std::wstring(105, L'b') / L"report.txt";
    if (!fs::create_directories((deepSource / suffix).parent_path())) return 78;
    std::ofstream(deepSource / suffix, std::ios::binary) << "verified";
    if (!ManagedStorage::CopyChecked(deepSource, stage) ||
        fs::file_size(stage / suffix) != 8 ||
        !ManagedStorage::Identical(deepSource / suffix, stage / suffix)) return 79;
    const auto storage = (root / L"storage").wstring();
    std::ofstream(root / L"data/storage-root.dat", std::ios::binary)
        .write(reinterpret_cast<const char*>(storage.data()), storage.size() * sizeof(wchar_t));
    const auto file = root / L"desktop" / L"report.txt";
    const auto external = mixedSeparators ? root / L"public/ref.txt" : root / L"public" / L"ref.txt";
    std::ofstream(file) << "test";
    std::ofstream(external) << "ref";
    std::ofstream(root / L"desktop/unrelated.txt") << "keep";
    std::ofstream(root / L"mapped/keep.txt") << "keep";
    Fence ordinary, mapped, clock, game;
    ordinary.id = L"box_a";
    ordinary.title = L"收纳测试";
    ordinary.locked = ordinary.collapsed = true;
    ordinary.viewMode = FenceViewMode::List;
    ordinary.organizeExtensions = {L".txt"};
    ordinary.memberPaths = {file.wstring(), external.wstring()};
    ordinary.itemOrder = {L"@path:" + file.wstring(), L"@path:" + external.wstring()};
    mapped.id = L"box_b";
    mapped.title = L"映射测试";
    mapped.isMappedFolder = true;
    mapped.folderPath = (root / L"mapped").wstring();
    game.id = L"game";
    game.kind = FenceKind::Game;
    clock.id = L"clock";
    clock.kind = FenceKind::Clock;
    ordinary.rect = mapped.rect = game.rect = clock.rect = {40,60,390,320};
    ConfigService config;
    if (!config.SaveFences({ordinary, mapped, clock, game})) return 73;
    for (int run = 0; run < 2; ++run) {
        FenceManager manager;
        if (!manager.Initialize(GetModuleHandleW(nullptr), true)) return 74;
        if (manager.GetAllFencesRef().size() != 2 || !manager.GetFenceById(L"clock") ||
            !manager.GetFenceById(L"game") || manager.CreateFenceAt({1,1}, L"duplicate")) return 75;
        manager.Shutdown();
        if (!fs::exists(root / L"data/file-widgets.pending.json") || fs::exists(file) ||
            !fs::exists(root / L"storage/box_a/report.txt") ||
            !fs::exists(root / L"storage/box_a/ref.txt.lnk") || !fs::exists(external) ||
            !fs::exists(root / L"desktop/unrelated.txt") || !fs::exists(root / L"mapped/keep.txt")) return 76;
    }
    std::wstring shortcut;
    if (!ShellIntegrationService::CreateItemShortcut(external.wstring(), (root / L"storage/box_a").wstring(), &shortcut) ||
        fs::path(shortcut) != root / L"storage/box_a/ref.txt.lnk") {
        std::wcerr << L"FAIL shortcut retry: " << shortcut << L"\n";
        return 77;
    }
    std::cout << "PASS unified handoff, restart, file move, mapping, external shortcut retry, game and clock\n";
    return 0;
}

int wmain(int argc, wchar_t** argv) {
    namespace fs = std::filesystem;
    if (argc == 2 && wcscmp(argv[1], L"--unified-handoff") == 0) return UnifiedHandoffProbe(false);
    if (argc == 2 && wcscmp(argv[1], L"--unified-handoff-mixed") == 0) return UnifiedHandoffProbe(true);
    if (argc == 3 &&
        wcscmp(argv[1], L"--repair-config-copy") == 0) {
        const fs::path probeRoot =
            fs::temp_directory_path() /
            L"DeskTodoRealConfigRepairProbe";
        std::error_code probeError;
        fs::remove_all(probeRoot, probeError);
        fs::create_directories(probeRoot, probeError);
        if (probeError) return 30;
        fs::copy_file(
            argv[2], probeRoot / L"config.json",
            fs::copy_options::overwrite_existing,
            probeError);
        if (probeError) return 31;
        const std::wstring realDesktop =
            GetUserDesktopPath();
        const std::wstring realPublicDesktop =
            GetPublicDesktopPath();
        SetEnvironmentVariableW(
            L"DESKTODO_DATA_ROOT",
            probeRoot.c_str());
        SetEnvironmentVariableW(
            L"DESKTODO_DESKTOP_ROOT",
            realDesktop.c_str());
        SetEnvironmentVariableW(
            L"DESKTODO_PUBLIC_DESKTOP_ROOT",
            realPublicDesktop.c_str());
        CoInitializeEx(
            nullptr, COINIT_APARTMENTTHREADED);
        FenceManager probeManager;
        if (!probeManager.Initialize(
                GetModuleHandleW(nullptr))) {
            CoUninitialize();
            return 32;
        }
        for (const auto& fence :
             probeManager.GetAllFencesRef()) {
            for (const auto& member :
                 fence.memberPaths) {
                std::wcout << member << L"\n";
            }
        }
        probeManager.Shutdown();
        CoUninitialize();
        return 0;
    }

    const fs::path root = fs::temp_directory_path() / L"DeskTodoLogicalFenceSmoke";
    std::error_code error;
    fs::remove_all(root, error);
    fs::create_directories(root, error);
    if (error) return 10;
    SetEnvironmentVariableW(L"DESKTODO_DATA_ROOT", (root / L"data").c_str());

    const fs::path desktop = root / L"Desktop";
    fs::create_directories(desktop, error);
    if (error) return 10;
    SetEnvironmentVariableW(L"DESKTODO_DESKTOP_ROOT", desktop.c_str());
    const fs::path publicDesktop = root / L"PublicDesktop";
    fs::create_directories(publicDesktop, error);
    SetEnvironmentVariableW(L"DESKTODO_PUBLIC_DESKTOP_ROOT", publicDesktop.c_str());

    const fs::path lockedFile = desktop / L"DeskTodo.Next.exe";
    { std::ofstream stream(lockedFile, std::ios::binary); stream << "locked executable"; }
    HANDLE lock = CreateFileW(lockedFile.c_str(), GENERIC_READ, FILE_SHARE_READ,
        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (lock == INVALID_HANDLE_VALUE) return 11;

    const bool hiddenWhileLocked =
        FileService::SetLogicalGroupingHidden(lockedFile.wstring(), true) &&
        (GetFileAttributesW(lockedFile.c_str()) &
            (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM)) ==
            (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM);
    DesktopItem hiddenDescription;
    const bool hiddenMemberStillDescribed =
        FileService::DescribePath(lockedFile.wstring(), hiddenDescription, true);
    const bool shownWhileLocked =
        FileService::SetLogicalGroupingHidden(lockedFile.wstring(), false) &&
        (GetFileAttributesW(lockedFile.c_str()) &
            (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM)) == 0;

    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    FenceManager manager;
    if (!manager.Initialize(GetModuleHandleW(nullptr))) return 12;
    auto fences = manager.GetAllFences();
    if (fences.size() < 2) return 13;

    const std::wstring sourceFence = fences[0].id;
    const std::wstring targetFence = fences[1].id;
    const fs::path legacyStoredFile =
        fs::path(fences[0].folderPath) / L"legacy-stored.txt";
    fs::create_directories(legacyStoredFile.parent_path(), error);
    {
        std::ofstream stream(legacyStoredFile, std::ios::binary);
        stream << "legacy physical fence item";
    }
    const bool added = manager.AddLogicalItem(sourceFence, lockedFile.wstring());
    const bool stayedInPlaceAfterAdd = fs::exists(lockedFile);
    const DWORD attributesAfterAdd = GetFileAttributesW(lockedFile.c_str());
    const bool stayedVisibleInDesktopFolder =
        attributesAfterAdd != INVALID_FILE_ATTRIBUTES &&
        (attributesAfterAdd & (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM)) == 0 &&
        lockedFile.parent_path() == desktop;
    const bool grouped = manager.IsLogicalItem(sourceFence, lockedFile.wstring());
    const bool duplicateAddIsIdempotent = manager.AddLogicalItem(
        sourceFence, (desktop / L"." / lockedFile.filename()).wstring());
    size_t lockedMembershipCount = 0;
    for (const auto& fence : manager.GetAllFences()) {
        for (const auto& member : fence.memberPaths) {
            if (_wcsicmp(NormalizePathIdentity(member).c_str(),
                         NormalizePathIdentity(lockedFile.wstring()).c_str()) == 0) {
                ++lockedMembershipCount;
            }
        }
    }
    const bool movedBetweenFences = manager.MoveLogicalItem(
        sourceFence, targetFence, lockedFile.wstring());
    const bool movedMembershipOnly = !manager.IsLogicalItem(sourceFence, lockedFile.wstring()) &&
        manager.IsLogicalItem(targetFence, lockedFile.wstring()) && fs::exists(lockedFile);

    const fs::path externalProject = root / L"Projects" / L"desk-todo-master";
    fs::create_directories(externalProject, error);
    { std::ofstream stream(externalProject / L"README.md", std::ios::binary);
      stream << "external project stays at its real path"; }
    const bool externalAdded = manager.AddLogicalItem(
        sourceFence, externalProject.wstring());
    const bool externalStayedInPlace = fs::exists(externalProject / L"README.md");
    bool externalFullPathVisible = false;
    if (const Fence* fence = manager.GetFenceById(sourceFence)) {
        for (const auto& item : fence->items) {
            if (_wcsicmp(NormalizePathIdentity(item.fullPath).c_str(),
                         NormalizePathIdentity(externalProject.wstring()).c_str()) == 0) {
                externalFullPathVisible = true;
                break;
            }
        }
    }

    const fs::path twinA = root / L"A" / L"same.txt";
    const fs::path twinB = root / L"B" / L"same.txt";
    fs::create_directories(twinA.parent_path(), error);
    fs::create_directories(twinB.parent_path(), error);
    { std::ofstream(twinA) << "a"; std::ofstream(twinB) << "b"; }
    const bool twinsAdded = manager.AddLogicalItem(sourceFence, twinA.wstring()) &&
        manager.AddLogicalItem(sourceFence, twinB.wstring());
    const POINT twinAOrigin{ 101, 202 };
    const POINT twinBOrigin{ 303, 404 };
    const bool twinOriginsSet = manager.SetItemDesktopOrigin(
        sourceFence, twinA.wstring(), twinAOrigin) &&
        manager.SetItemDesktopOrigin(sourceFence, twinB.wstring(), twinBOrigin);
    POINT readTwinA{}, readTwinB{};
    const bool twinOriginsDistinct = manager.GetItemDesktopOrigin(
        sourceFence, twinA.wstring(), readTwinA) &&
        manager.GetItemDesktopOrigin(sourceFence, twinB.wstring(), readTwinB) &&
        readTwinA.x == twinAOrigin.x && readTwinB.x == twinBOrigin.x;

    const fs::path publicItem = publicDesktop / L"Public.lnk";
    { std::ofstream(publicItem) << "public desktop shortcut"; }
    const bool publicDesktopAdded = manager.AddLogicalItem(
        sourceFence, publicItem.wstring()) && fs::exists(publicItem);

    // Config reload must retain normalized real paths without populating the
    // ordinary fence storage directory.
    manager.SaveConfig();
    auto stalePathFences = manager.GetAllFences();
    manager.Shutdown();
    const fs::path repairedDesktopItem = desktop / L"relocated.zip";
    { std::ofstream(repairedDesktopItem) << "relocated desktop item"; }
    const fs::path sharedShortcutTarget =
        root / L"Apps" / L"DeskTodo.exe";
    fs::create_directories(
        sharedShortcutTarget.parent_path(), error);
    { std::ofstream(sharedShortcutTarget) << "shortcut target"; }
    const fs::path externalShortcutDirectory =
        root / L"ExternalShortcuts";
    fs::create_directories(externalShortcutDirectory);
    std::wstring externalShortcut;
    std::wstring desktopShortcut;
    const bool mirrorShortcutsCreated =
        ShellIntegrationService::CreateItemShortcut(
            sharedShortcutTarget.wstring(),
            externalShortcutDirectory.wstring(),
            &externalShortcut) &&
        ShellIntegrationService::CreateItemShortcut(
            sharedShortcutTarget.wstring(),
            desktop.wstring(),
            &desktopShortcut);
    for (auto& fence : stalePathFences) {
        if (fence.id == sourceFence) {
            fence.memberPaths.push_back(
                (root / L"OldDesktop" /
                 repairedDesktopItem.filename()).wstring());
            if (mirrorShortcutsCreated) {
                fence.memberPaths.push_back(
                    externalShortcut);
            }
            break;
        }
    }
    ConfigService stalePathConfig;
    stalePathConfig.SaveFences(stalePathFences);
    // Name-based repair is only permitted before version 9. Exercise that
    // migration with a legacy input instead of mislabelling current data.
    {
        const fs::path configPath = root / L"data" / L"config.json";
        std::ifstream in(configPath, std::ios::binary);
        std::string json((std::istreambuf_iterator<char>(in)), {});
        in.close();
        const std::string current = "\"version\": 10";
        const auto pos = json.find(current);
        if (pos == std::string::npos) return 78;
        json.replace(pos, current.size(), "\"version\": 8");
        std::ofstream(configPath, std::ios::binary) << json;
    }
    FenceManager reloaded;
    const bool reloadInitialized = reloaded.Initialize(GetModuleHandleW(nullptr));
    const bool staleDesktopPathRepaired =
        reloaded.IsLogicalItem(
            sourceFence, repairedDesktopItem.wstring());
    const bool shortcutMirrorCoalesced =
        mirrorShortcutsCreated &&
        reloaded.IsLogicalItem(
            sourceFence, desktopShortcut) &&
        !reloaded.IsLogicalItem(
            sourceFence, externalShortcut);
    const fs::path migratedLegacyFile =
        desktop / legacyStoredFile.filename();
    // The compatibility reader must no longer unpack a private folder onto
    // the desktop. Only the unified handoff is allowed to relocate its data.
    const bool legacyStoragePreserved =
        !fs::exists(migratedLegacyFile) && fs::exists(legacyStoredFile) &&
        fs::file_size(legacyStoredFile) == sizeof("legacy physical fence item") - 1 &&
        !reloaded.IsLogicalItem(sourceFence, migratedLegacyFile.wstring());
    const bool persistedLocked = reloaded.IsLogicalItem(targetFence, lockedFile.wstring());
    const bool persistedExternal = reloaded.IsLogicalItem(sourceFence, externalProject.wstring());
    POINT persistedTwinA{}, persistedTwinB{};
    const bool persistedTwinOrigins = reloaded.GetItemDesktopOrigin(
        sourceFence, twinA.wstring(), persistedTwinA) &&
        reloaded.GetItemDesktopOrigin(sourceFence, twinB.wstring(), persistedTwinB) &&
        persistedTwinA.x == twinAOrigin.x && persistedTwinB.x == twinBOrigin.x;
    const bool persistedPublic = reloaded.IsLogicalItem(sourceFence, publicItem.wstring());
    const bool removed = reloaded.RemoveLogicalItem(targetFence, lockedFile.wstring());
    const bool stayedInPlaceAfterRemove = fs::exists(lockedFile);

    const fs::path mappedFolder = root / L"Mapped";
    fs::create_directories(mappedFolder, error);
    Fence* mappedFence = reloaded.CreateFenceAt(
        POINT{ 40, 40 }, mappedFolder.wstring(), mappedFolder.wstring(), true);
    const fs::path mappedSource = root / L"Inbox" / L"mapped.txt";
    fs::create_directories(mappedSource.parent_path(), error);
    { std::ofstream stream(mappedSource, std::ios::binary); stream << "mapped move"; }
    const bool mappedRejectsLogical = mappedFence &&
        !reloaded.AddLogicalItem(mappedFence->id, mappedSource.wstring());
    FileMoveService mappedMover;
    auto awaitMapped = [&](const std::wstring& name) {
        if (!mappedFence) return false;
        for (int i = 0; i < 150; ++i) {
            reloaded.PollMappedFolders();
            if (
                (name.empty() ? mappedFence->items.empty() :
                 mappedFence->items.size() == 1 && mappedFence->items.front().name == name))
                return true;
            Sleep(20);
        }
        return false;
    };
    const bool watchingEmpty = awaitMapped(L"");
    std::wstring mappedPath;
    const bool mappedStillMovesPhysically = mappedFence &&
        mappedMover.MoveToDirectory(mappedSource.wstring(), mappedFence->folderPath,
            false, &mappedPath) == FileMoveResult::Success &&
        !fs::exists(mappedSource) && fs::exists(mappedPath);
    const bool mappedArrived = mappedStillMovesPhysically && awaitMapped(L"mapped.txt");
    fs::rename(mappedFolder / L"mapped.txt", mappedFolder / L"renamed.txt", error);
    const bool mappedRenamed = !error && awaitMapped(L"renamed.txt");
    fs::remove(mappedFolder / L"renamed.txt", error);
    const bool liveMapped = watchingEmpty && mappedArrived && mappedRenamed && !error && awaitMapped(L"");
    const auto mappedA = mappedFolder / L"A.txt", mappedB = mappedFolder / L"B.txt";
    { std::ofstream(mappedA) << "A"; std::ofstream(mappedB) << "B"; }
    std::wstring previousDrop;
    for (int i = 0; mappedFence && mappedFence->items.size() != 2 && i < 150; ++i) {
        reloaded.PollMappedFolders();
        Sleep(20);
    }
    const bool mappedOrder = mappedFence && mappedFence->items.size() == 2 &&
        reloaded.InsertMappedDrop(mappedFence->id, mappedB.wstring(), {0, 0}, previousDrop) &&
        reloaded.InsertMappedDrop(mappedFence->id, mappedA.wstring(), {0, 0}, previousDrop) &&
        mappedFence->items.front().name == L"B.txt" && mappedFence->items.back().name == L"A.txt";

    const fs::path movedFolder = mappedFolder / L"RealFolder";
    fs::create_directories(movedFolder, error);
    reloaded.RefreshFenceItems(mappedFence->id);
    reloaded.PollMappedFolders();
    std::wstring actualDestination;
    const bool movedToDesktop = mappedMover.MoveToDirectory(movedFolder.wstring(), desktop.wstring(),
        false, &actualDestination) == FileMoveResult::Success;
    reloaded.CommitMappedMove(movedFolder.wstring(), actualDestination);
    const bool removedImmediately = movedToDesktop && mappedFence->items.size() == 2 &&
        !fs::exists(movedFolder) && fs::exists(desktop / L"RealFolder");
    for (int i = 0; i < 10; ++i) { reloaded.PollMappedFolders(); Sleep(10); }
    const bool noStaleMove = removedImmediately && mappedFence->items.size() == 2;
    fs::remove(desktop / L"RealFolder", error);
    const fs::path gameLauncher = desktop / L"SampleGame.exe";
    const fs::path secondLauncher = desktop / L"SecondGame.lnk";
    const fs::path unsupportedLauncher = desktop / L"notes.txt";
    { std::ofstream(gameLauncher) << "launcher";
      std::ofstream(secondLauncher) << "shortcut";
      std::ofstream(unsupportedLauncher) << "not a launcher"; }
    Fence* gameFence = reloaded.CreateGameFenceAt(POINT{ 160, 160 }, L"Games");
    const bool gameAcceptsOneLauncher = gameFence &&
        reloaded.AddLogicalItem(gameFence->id, gameLauncher.wstring()) &&
        fs::exists(gameLauncher);
    const bool gameRejectsUnsupportedAndSecond = gameFence &&
        !reloaded.AddLogicalItem(gameFence->id, unsupportedLauncher.wstring()) &&
        !reloaded.AddLogicalItem(gameFence->id, secondLauncher.wstring()) &&
        gameFence->kind == FenceKind::Game &&
        gameFence->memberPaths.size() == 1;

    Fence* topologyFence = reloaded.GetFenceById(sourceFence);
    if (topologyFence) {
        // Keep the synthetic fence rectangle consistent with its secondary
        // monitor placement so the disconnect sample cannot be mistaken for
        // a primary-monitor match.
        topologyFence->rect = { 2020, 80, 2340, 320 };
        topologyFence->monitorPlacement = {
            L"secondary-device", 100, 80, 320, 240, 240, true
        };
        topologyFence->monitorOnline = true;
    }
    const RECT beforeMonitorDisconnect =
        topologyFence ? topologyFence->rect : RECT{};
    MonitorService::MonitorSnapshot primaryMonitor;
    primaryMonitor.stableId = L"primary-device";
    primaryMonitor.gdiDeviceName = L"\\\\.\\DISPLAY1";
    primaryMonitor.monitorRect = { 0, 0, 1920, 1080 };
    primaryMonitor.workArea = { 0, 0, 1920, 1040 };
    primaryMonitor.primary = true;
    MonitorService::DisplayTopologySnapshot primaryOnlyTopology;
    primaryOnlyTopology.virtualScreen = primaryMonitor.monitorRect;
    primaryOnlyTopology.monitors = { primaryMonitor };
    primaryOnlyTopology.signature =
        MonitorService::BuildTopologySignature(primaryOnlyTopology);

    bool seededSecondaryItemOrigin = false;
    if (topologyFence) {
        const std::wstring twinAKey =
            L"@path:" + NormalizePathIdentity(twinA.wstring());
        for (size_t index = 0; index < topologyFence->itemOrder.size(); ++index) {
            if (_wcsicmp(topologyFence->itemOrder[index].c_str(),
                         twinAKey.c_str()) != 0) {
                continue;
            }
            if (topologyFence->itemDesktopOriginPlacements.size() <
                topologyFence->itemOrder.size()) {
                topologyFence->itemDesktopOriginPlacements.resize(
                    topologyFence->itemOrder.size());
            }
            topologyFence->itemDesktopOriginPlacements[index] = {
                L"secondary-device", 100, 80, true
            };
            seededSecondaryItemOrigin = true;
            break;
        }
    }
    POINT movedOfflineItemPoint{};
    const bool offlineAnchorSurvivesFenceMove =
        seededSecondaryItemOrigin &&
        reloaded.MoveLogicalItem(
            sourceFence, targetFence, twinA.wstring()) &&
        reloaded.ResolveItemDesktopOrigin(
            targetFence, twinA.wstring(), primaryOnlyTopology,
            movedOfflineItemPoint) == DesktopOriginResolution::Offline &&
        reloaded.MoveLogicalItem(
            targetFence, sourceFence, twinA.wstring()) &&
        reloaded.ResolveItemDesktopOrigin(
            sourceFence, twinA.wstring(), primaryOnlyTopology,
            movedOfflineItemPoint) == DesktopOriginResolution::Offline;
    POINT offlineItemPoint{};
    const bool offlineItemOriginIsDeferred = seededSecondaryItemOrigin &&
        reloaded.ResolveItemDesktopOrigin(
            sourceFence, twinA.wstring(), primaryOnlyTopology,
            offlineItemPoint) == DesktopOriginResolution::Offline;

    reloaded.ApplyDisplayTopology(primaryOnlyTopology);
    topologyFence = reloaded.GetFenceById(sourceFence);
    const bool disconnectPreservesAnchor = topologyFence &&
        !topologyFence->monitorOnline &&
        EqualRect(&topologyFence->rect, &beforeMonitorDisconnect) &&
        topologyFence->monitorPlacement.monitorId == L"secondary-device";

    MonitorService::MonitorSnapshot secondaryMonitor;
    secondaryMonitor.stableId = L"secondary-device";
    secondaryMonitor.gdiDeviceName = L"\\\\.\\DISPLAY2";
    secondaryMonitor.monitorRect = { 1920, 0, 4480, 1440 };
    secondaryMonitor.workArea = { 1920, 0, 4480, 1400 };
    secondaryMonitor.dpiX = 144;
    secondaryMonitor.dpiY = 144;
    MonitorService::DisplayTopologySnapshot reconnectedTopology;
    reconnectedTopology.virtualScreen = { 0, 0, 4480, 1440 };
    reconnectedTopology.monitors = { primaryMonitor, secondaryMonitor };
    reconnectedTopology.signature =
        MonitorService::BuildTopologySignature(reconnectedTopology);
    reloaded.ApplyDisplayTopology(reconnectedTopology);
    topologyFence = reloaded.GetFenceById(sourceFence);
    const RECT expectedReconnectedRect{ 2070, 120, 2550, 480 };
    POINT reconnectedItemPoint{};
    const bool reconnectRestoresItemOrigin =
        reloaded.ResolveItemDesktopOrigin(
            sourceFence, twinA.wstring(), reconnectedTopology,
            reconnectedItemPoint) == DesktopOriginResolution::Online &&
        reconnectedItemPoint.x == 2070 &&
        reconnectedItemPoint.y == 120;
    const bool reconnectRestoresRelativePlacement = topologyFence &&
        topologyFence->monitorOnline &&
        EqualRect(&topologyFence->rect, &expectedReconnectedRect) &&
        topologyFence->expandedHeight == 360 &&
        topologyFence->monitorPlacement.monitorId == L"secondary-device";

    // A USB-C reconnect may keep the same work area but expose a new CCD
    // target path.  Verify that an already-offline fence is recovered by
    // geometry and that the replacement identity is persisted in memory.
    MonitorService::MonitorSnapshot replacementSecondary = secondaryMonitor;
    replacementSecondary.stableId = L"secondary-device-reconnected";
    MonitorService::DisplayTopologySnapshot replacementTopology =
        reconnectedTopology;
    replacementTopology.monitors = { primaryMonitor, replacementSecondary };
    replacementTopology.signature =
        MonitorService::BuildTopologySignature(replacementTopology);
    bool replacementMonitorRecovered = false;
    topologyFence = reloaded.GetFenceById(sourceFence);
    if (topologyFence) {
        topologyFence->monitorPlacement.monitorId = L"stale-secondary-device";
        topologyFence->monitorOnline = false;
        reloaded.ApplyDisplayTopology(replacementTopology);
        topologyFence = reloaded.GetFenceById(sourceFence);
        replacementMonitorRecovered = topologyFence &&
            topologyFence->monitorOnline &&
            topologyFence->monitorPlacement.monitorId ==
                L"secondary-device-reconnected" &&
            EqualRect(&topologyFence->rect, &expectedReconnectedRect);
    }

    bool removedPrimaryAnchorPreserved = false;
    topologyFence = reloaded.GetFenceById(sourceFence);
    if (topologyFence) {
        const Fence savedFence = *topologyFence;
        topologyFence->rect = { 100, 80, 420, 320 };
        topologyFence->monitorPlacement = {
            L"removed-primary-device", 100, 80, 320, 240, 240, true
        };
        topologyFence->monitorOnline = true;
        const RECT removedPrimaryRect = topologyFence->rect;
        reloaded.ApplyDisplayTopology(primaryOnlyTopology);
        topologyFence = reloaded.GetFenceById(sourceFence);
        removedPrimaryAnchorPreserved = topologyFence &&
            !topologyFence->monitorOnline &&
            topologyFence->monitorPlacement.monitorId == L"removed-primary-device" &&
            EqualRect(&topologyFence->rect, &removedPrimaryRect);
        if (topologyFence) *topologyFence = savedFence;
    }

    const fs::path projectFolder = desktop / L"Project";
    fs::create_directories(projectFolder, error);
    { std::ofstream stream(projectFolder / L"visible.txt", std::ios::binary);
      stream << "visible through fence path"; }
    const size_t countBeforePreview = reloaded.GetAllFencesRef().size();
    std::vector<DesktopOrganizeGroup> preview;
    const bool previewReadOnly = reloaded.PlanDesktopOrganization(preview) && !preview.empty() &&
        reloaded.GetAllFencesRef().size() == countBeforePreview;
    const int organizedCount = reloaded.ApplyDesktopOrganization(preview);
    const size_t countAfterFiling = reloaded.GetAllFencesRef().size();
    const bool repeatFiling = reloaded.ApplyDesktopOrganization(preview) == 0 &&
        reloaded.AutoOrganizeDesktop() == 0 && reloaded.GetAllFencesRef().size() == countAfterFiling &&
        reloaded.IsLogicalItem(sourceFence, repairedDesktopItem.wstring());
    std::wstring documentFenceId;
    for (const auto& f : reloaded.GetAllFencesRef()) {
        if (f.organizeCategory == L"文档") documentFenceId = f.id;
    }
    const fs::path nextDocument = desktop / L"next.txt";
    { std::ofstream(nextDocument) << "new document"; }
    const bool reusedCategory = !documentFenceId.empty() &&
        reloaded.RenameFence(documentFenceId, L"My documents") && reloaded.AutoOrganizeDesktop() == 1 &&
        reloaded.IsLogicalItem(documentFenceId, nextDocument.wstring()) &&
        reloaded.GetAllFencesRef().size() == countAfterFiling;
    const auto waitingDocument = desktop / L"waiting.txt";
    { std::ofstream(waitingDocument) << "wait for the destination monitor"; }
    std::vector<DesktopOrganizeGroup> beforeRuleChange;
    reloaded.PlanDesktopOrganization(beforeRuleChange);
    reloaded.SetOrganizeCategory(sourceFence, L"文档");
    const bool stalePreviewSkipped = reloaded.ApplyDesktopOrganization(beforeRuleChange) == 0;
    Fence* filingFence = reloaded.GetFenceById(sourceFence);
    bool deferredOffline = false;
    if (filingFence) {
        filingFence->monitorOnline = false;
        deferredOffline = reloaded.AutoOrganizeDesktop() == 0 &&
            !reloaded.IsLogicalItem(sourceFence, waitingDocument.wstring());
        // A skipped batch can restore the entire vector from its snapshot.
        filingFence = reloaded.GetFenceById(sourceFence);
        if (!filingFence) return 79;
        filingFence->monitorOnline = true;
    }
    const bool customRoute = deferredOffline && stalePreviewSkipped && reloaded.AutoOrganizeDesktop() == 1 &&
        reloaded.IsLogicalItem(sourceFence, waitingDocument.wstring()) &&
        reloaded.IsLogicalItem(documentFenceId, nextDocument.wstring());
    const auto firstPdf = desktop / L"first.PDF";
    const auto secondPdf = desktop / L"second.pdf";
    const auto ignored = desktop / L"download.crdownload";
    const auto changed = desktop / L"changed.pdf";
    const auto unchecked = desktop / L"unchecked.pdf";
    for (const auto& path : {firstPdf, secondPdf, ignored, changed, unchecked})
        std::ofstream(path) << "initial";
    bool rulesOk = reloaded.SetOrganizeCategory(documentFenceId, L"PDF") &&
        reloaded.SetOrganizeExtensions(targetFence, L"PDF，.pdf") &&
        !reloaded.SetOrganizeExtensions(targetFence, L"*.pdf");
    std::vector<DesktopOrganizeGroup> selective;
    rulesOk = rulesOk && reloaded.PlanDesktopOrganization(selective) && selective.size() == 1 &&
        selective.front().targetId == targetFence && selective.front().items.size() == 4;
    for (auto& group : selective)
        for (auto& entry : group.items) if (entry.path == unchecked.wstring()) entry.selected = false;
    { std::ofstream(changed) << "modified since preview"; }
    HANDLE lockedConfig = CreateFileW((root / L"data" / L"config.json").c_str(), GENERIC_READ,
        FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    bool rollback = false;
    if (lockedConfig != INVALID_HANDLE_VALUE) {
        rollback = reloaded.ApplyDesktopOrganization(selective) == -1 &&
            !reloaded.IsLogicalItem(targetFence, firstPdf.wstring()) && reloaded.LastOrganizationCount() == 1;
        CloseHandle(lockedConfig);
    }
    const bool selectiveApply = reloaded.ApplyDesktopOrganization(selective) == 2 &&
        reloaded.LastOrganizationCount() == 2 && !reloaded.IsLogicalItem(targetFence, changed.wstring()) &&
        !reloaded.IsLogicalItem(targetFence, unchecked.wstring()) &&
        reloaded.InsertItemsAt(targetFence, {secondPdf.wstring(), firstPdf.wstring()}, 0) &&
        reloaded.GetFenceById(targetFence)->items.at(0).name == secondPdf.filename().wstring() &&
        reloaded.GetFenceById(targetFence)->items.at(1).name == firstPdf.filename().wstring();
    bool historyPersisted = false;
    for (const auto& saved : ConfigService().LoadFences()) {
        if (saved.id == targetFence) historyPersisted = saved.lastOrganizedPaths.size() == 2 &&
            saved.organizeExtensions == std::vector<std::wstring>{L".pdf"};
    }
    const bool undoOk = reloaded.MoveLogicalItem(targetFence, sourceFence, firstPdf.wstring()) &&
        reloaded.UndoLastOrganization() == 1 && !reloaded.LastOrganizationCount() &&
        reloaded.IsLogicalItem(sourceFence, firstPdf.wstring()) &&
        !reloaded.IsLogicalItem(targetFence, secondPdf.wstring()) && fs::exists(secondPdf) &&
        reloaded.SetOrganizeExtensions(targetFence, L"") && reloaded.AutoOrganizeDesktop() == 3 &&
        reloaded.IsLogicalItem(documentFenceId, secondPdf.wstring());
    bool copiedIntoStorage = false;
    const fs::path storage = root / L"data" / L"Fences";
    if (fs::exists(storage)) {
        for (const auto& entry : fs::recursive_directory_iterator(storage, error)) {
            if (!error && entry.path().filename() == L"visible.txt") {
                copiedIntoStorage = true;
                break;
            }
        }
    }
    const bool oneSourceAfterOrganize = organizedCount >= 1 &&
        fs::exists(projectFolder / L"visible.txt") && !copiedIntoStorage;
    const bool releasedOnExit = reloaded.ReleaseFenceItemsToDesktop() &&
        fs::exists(projectFolder / L"visible.txt");

    // The temporary desktop override is only for the filesystem invariant.
    // Do not ask the real Explorer desktop view to add this synthetic path.
    SetEnvironmentVariableW(L"DESKTODO_DESKTOP_ROOT", nullptr);
    SetEnvironmentVariableW(L"DESKTODO_PUBLIC_DESKTOP_ROOT", nullptr);

    size_t shortcutCount = 0;
    if (fs::exists(storage)) {
        for (const auto& entry : fs::recursive_directory_iterator(storage, error)) {
            if (!error && _wcsicmp(entry.path().extension().c_str(), L".lnk") == 0) ++shortcutCount;
        }
    }

    reloaded.Shutdown();

    const fs::path hiddenMigrationRoot =
        root / L"legacy-hidden-migration";
    const fs::path hiddenMigrationDesktop =
        hiddenMigrationRoot / L"Desktop";
    const fs::path hiddenMigrationPublic =
        hiddenMigrationRoot / L"PublicDesktop";
    const fs::path hiddenMigrationData =
        hiddenMigrationRoot / L"data";
    fs::create_directories(hiddenMigrationDesktop, error);
    fs::create_directories(hiddenMigrationPublic, error);
    const fs::path legacyHiddenPath =
        hiddenMigrationDesktop / L"legacy-hidden.txt";
    {
        std::ofstream stream(legacyHiddenPath, std::ios::binary);
        stream << "legacy hidden logical member";
    }
    FileService::SetLogicalGroupingHidden(
        legacyHiddenPath.wstring(), true);
    SetEnvironmentVariableW(
        L"DESKTODO_DATA_ROOT", hiddenMigrationData.c_str());
    SetEnvironmentVariableW(
        L"DESKTODO_DESKTOP_ROOT", hiddenMigrationDesktop.c_str());
    SetEnvironmentVariableW(
        L"DESKTODO_PUBLIC_DESKTOP_ROOT", hiddenMigrationPublic.c_str());
    Fence legacyHiddenFence;
    legacyHiddenFence.id = L"legacy-hidden-fence";
    legacyHiddenFence.title = L"Legacy";
    legacyHiddenFence.rect = { 80, 80, 400, 320 };
    legacyHiddenFence.itemOrder = { legacyHiddenPath.filename().wstring() };
    legacyHiddenFence.memberPaths = { legacyHiddenPath.wstring() };
    ConfigService legacyHiddenConfig;
    legacyHiddenConfig.SaveFences({ legacyHiddenFence });
    const fs::path legacyHiddenConfigPath =
        hiddenMigrationData / L"config.json";
    std::ifstream legacyHiddenConfigInput(
        legacyHiddenConfigPath, std::ios::binary);
    std::string legacyHiddenConfigText(
        (std::istreambuf_iterator<char>(legacyHiddenConfigInput)),
        std::istreambuf_iterator<char>());
    legacyHiddenConfigInput.close();
    const std::string currentVersion = "\"version\": 10";
    const auto versionPosition =
        legacyHiddenConfigText.find(currentVersion);
    if (versionPosition != std::string::npos) {
        legacyHiddenConfigText.replace(
            versionPosition, currentVersion.size(), "\"version\": 7");
    }
    {
        std::ofstream stream(
            legacyHiddenConfigPath,
            std::ios::binary | std::ios::trunc);
        stream << legacyHiddenConfigText;
    }
    bool legacyHiddenMigrationInitialized = false;
    {
        FenceManager legacyHiddenManager;
        legacyHiddenMigrationInitialized =
            legacyHiddenManager.Initialize(GetModuleHandleW(nullptr));
        legacyHiddenManager.Shutdown();
    }
    const DWORD legacyHiddenAttributes =
        GetFileAttributesW(legacyHiddenPath.c_str());
    const bool legacyHiddenAttributesCleared =
        legacyHiddenMigrationInitialized &&
        legacyHiddenAttributes != INVALID_FILE_ATTRIBUTES &&
        (legacyHiddenAttributes &
            (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM)) == 0;
    SetEnvironmentVariableW(L"DESKTODO_DESKTOP_ROOT", nullptr);
    SetEnvironmentVariableW(L"DESKTODO_PUBLIC_DESKTOP_ROOT", nullptr);

    const fs::path corruptManagerRoot = root / L"corrupt-manager-config";
    fs::create_directories(corruptManagerRoot, error);
    const fs::path corruptManagerConfig =
        corruptManagerRoot / L"config.json";
    const std::string corruptManagerText =
        "{\"version\":9,\"fences\":[{\"id\":\"unfinished\"}";
    {
        std::ofstream stream(corruptManagerConfig, std::ios::binary);
        stream << corruptManagerText;
    }
    SetEnvironmentVariableW(
        L"DESKTODO_DATA_ROOT", corruptManagerRoot.c_str());
    bool corruptManagerRejected = false;
    {
        FenceManager corruptManager;
        corruptManagerRejected =
            !corruptManager.Initialize(GetModuleHandleW(nullptr));
    }
    std::ifstream corruptManagerStream(
        corruptManagerConfig, std::ios::binary);
    const std::string corruptManagerAfter(
        (std::istreambuf_iterator<char>(corruptManagerStream)),
        std::istreambuf_iterator<char>());
    const bool corruptManagerPreserved =
        corruptManagerRejected &&
        corruptManagerAfter == corruptManagerText;
    SetEnvironmentVariableW(L"DESKTODO_DATA_ROOT", nullptr);

    const auto emptyRoot = root / L"empty-config";
    SetEnvironmentVariableW(L"DESKTODO_DATA_ROOT", emptyRoot.c_str());
    SetEnvironmentVariableW(L"DESKTODO_DESKTOP_ROOT", desktop.c_str());
    SetEnvironmentVariableW(L"DESKTODO_PUBLIC_DESKTOP_ROOT", publicDesktop.c_str());
    ConfigService emptyConfig;
    emptyConfig.EnsureDirectories();
    emptyConfig.SaveFences({});
    bool emptyLayoutPreserved = false;
    {
        FenceManager emptyManager;
        emptyLayoutPreserved = emptyManager.Initialize(GetModuleHandleW(nullptr)) && emptyManager.GetAllFences().empty();
    }
    SetEnvironmentVariableW(L"DESKTODO_DATA_ROOT", nullptr);
    SetEnvironmentVariableW(L"DESKTODO_DESKTOP_ROOT", nullptr);
    SetEnvironmentVariableW(L"DESKTODO_PUBLIC_DESKTOP_ROOT", nullptr);
    CoUninitialize();
    CloseHandle(lock);
    fs::remove_all(root, error);

    const bool ok = hiddenWhileLocked && hiddenMemberStillDescribed && shownWhileLocked &&
        added && stayedInPlaceAfterAdd && stayedVisibleInDesktopFolder && grouped &&
        duplicateAddIsIdempotent && lockedMembershipCount == 1 && movedBetweenFences &&
        movedMembershipOnly && externalAdded && externalStayedInPlace &&
        externalFullPathVisible && twinsAdded && twinOriginsSet && twinOriginsDistinct &&
        publicDesktopAdded && reloadInitialized && legacyStoragePreserved &&
        staleDesktopPathRepaired && shortcutMirrorCoalesced &&
        persistedLocked && persistedExternal &&
        persistedTwinOrigins && persistedPublic &&
        removed && stayedInPlaceAfterRemove && mappedRejectsLogical &&
        mappedStillMovesPhysically && liveMapped && mappedOrder && noStaleMove && gameAcceptsOneLauncher &&
        rulesOk && rollback && selectiveApply && historyPersisted && undoOk &&
        gameRejectsUnsupportedAndSecond && disconnectPreservesAnchor &&
        offlineItemOriginIsDeferred && offlineAnchorSurvivesFenceMove &&
        reconnectRestoresItemOrigin &&
        reconnectRestoresRelativePlacement && oneSourceAfterOrganize && previewReadOnly &&
        repeatFiling && reusedCategory && customRoute &&
        replacementMonitorRecovered && removedPrimaryAnchorPreserved &&
        releasedOnExit && legacyHiddenAttributesCleared &&
        corruptManagerPreserved && emptyLayoutPreserved && shortcutCount == 0;
    std::wcout << L"logical fence locked-file smoke: " << (ok ? L"PASS" : L"FAIL")
               << L", desktop-visible=" << stayedVisibleInDesktopFolder
               << L", idempotent=" << (lockedMembershipCount == 1)
               << L", external-path=" << externalFullPathVisible
               << L", same-name-origins=" << persistedTwinOrigins
               << L", public-desktop=" << persistedPublic
               << L", legacy-storage-preserved=" << legacyStoragePreserved
               << L", stale-path-repaired=" << staleDesktopPathRepaired
               << L", shortcut-coalesced=" << shortcutMirrorCoalesced
               << L", persisted=" << (persistedLocked && persistedExternal)
               << L", mapped-move=" << mappedStillMovesPhysically
               << L", mapped-live=" << liveMapped << L", rules=" << rulesOk
               << L", mapped-order=" << mappedOrder
               << L", rollback=" << rollback << L", selective=" << selectiveApply
               << L", history=" << historyPersisted << L", undo=" << undoOk
               << L", game-launcher="
               << (gameAcceptsOneLauncher && gameRejectsUnsupportedAndSecond)
               << L", monitor-reconnect="
               << (disconnectPreservesAnchor &&
                   reconnectRestoresRelativePlacement &&
                   offlineItemOriginIsDeferred &&
                   offlineAnchorSurvivesFenceMove &&
                   reconnectRestoresItemOrigin)
               << L", monitor-id-recovery=" << replacementMonitorRecovered
               << L", removed-primary-anchor=" << removedPrimaryAnchorPreserved
               << L", logical-organize=" << oneSourceAfterOrganize
               << L", preview=" << previewReadOnly << L", repeat-filing=" << repeatFiling
               << L", reused-category=" << reusedCategory
               << L", offline-filing-rule=" << customRoute
               << L", exit-restored=" << releasedOnExit
               << L", legacy-hidden-cleared=" << legacyHiddenAttributesCleared
               << L", corrupt-config-preserved=" << corruptManagerPreserved
               << L", empty-layout-preserved=" << emptyLayoutPreserved
               << L", shortcuts=" << shortcutCount << std::endl;
    return ok ? 0 : 20;
}
