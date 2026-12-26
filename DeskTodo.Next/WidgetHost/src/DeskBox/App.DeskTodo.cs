using DeskBox.Models;
using DeskBox.Platform;
using DeskBox.Services;
using System.Diagnostics;
using System.Text;

namespace DeskBox;

public partial class App
{
    private const string OwnerPrefix = "--desktodo-owner=";
    private static readonly int DeskTodoOwner = Environment.GetCommandLineArgs()
        .Where(a => a.StartsWith(OwnerPrefix, StringComparison.Ordinal))
        .Select(a => int.TryParse(a[OwnerPrefix.Length..], out int pid) ? pid : 0)
        .FirstOrDefault();
    internal static bool HostedByDeskTodo => DeskTodoOwner > 0;
    private readonly List<(EventWaitHandle Signal, RegisteredWaitHandle Wait)> _desktopCommands = new();

    private const string WindowPrefix = "--desktodo-window=";
    private static readonly nint DesktopWindow = Environment.GetCommandLineArgs()
        .Where(a => a.StartsWith(WindowPrefix, StringComparison.Ordinal))
        .Select(a => nint.TryParse(a[WindowPrefix.Length..], out var handle) ? handle : 0)
        .FirstOrDefault();

    private static bool SendDesktop(uint message, uint value)
    {
        Win32Helper.GetWindowThreadProcessId(DesktopWindow, out uint pid);
        return DesktopWindow != 0 && pid == DeskTodoOwner &&
            Win32Helper.PostMessage(DesktopWindow, message, value, 0);
    }

    private static void DesktopTool(uint command) => SendDesktop(0x111, command);

    internal static bool RequestDesktopRelaunch() => SendDesktop(0x8000 + 84, (uint)Environment.ProcessId);

    internal void ExitFromDesktopMenu()
    {
        if (!HostedByDeskTodo || !SendDesktop(0x111, 3007)) ExitApplication();
    }

    internal BrowserDesktop FileDesktop { get; } = new();
    internal Task SearchFromDock() => ToggleSearchPopupAsync();
    private Views.FileBrowserWindow? _fileBrowser;

    internal bool PickForDialog(DialogTarget? target)
    {
        if (target != null)
        {
            // Do not replace a pending file choice or steal focus during a transfer.
            if (_fileBrowser is { Picking: true } or { Busy: true } ||
                FileDesktop.IgnoredDialogApps.Contains(target.ApplicationName) || !target.IsLive) return false;
            ShowFileBrowser();
        }
        _fileBrowser?.SetPicker(target);
        return _fileBrowser != null;
    }

    internal void ShowFileBrowser(string? directory = null)
    {
        if (IsShuttingDown) return;
        try
        {
            if (_fileBrowser == null)
            {
                _fileBrowser = new Views.FileBrowserWindow();
                _fileBrowser.Closed += (_, _) => _fileBrowser = null;
            }
            _fileBrowser.ShowFolder(directory);
        }
        catch (Exception ex)
        {
            Log($"File browser: {ex}");
            LayoutNotice(0, ex.Message, "文件管理", 0x10);
        }
    }

    private IReadOnlyList<NativeTrayMenuEntry> AddDesktopTools(IReadOnlyList<NativeTrayMenuEntry> entries)
    {
        if (!HostedByDeskTodo) return entries;
        var menu = entries.ToList();
        int index = menu.FindIndex(e => e.CommandId == TrayCommandSettings);
        if (index < 0) index = menu.Count;
        void Tool(int id, string title, string icon) => menu.Insert(index++, NativeTrayMenuEntry.Item(
            id, title, icon, true, () => RunTrayMenuActionAsync(() => DesktopTool((uint)id))));
        menu.Insert(index++, NativeTrayMenuEntry.Item(3120, "文件管理", "\uE8B7", true,
            () => RunTrayMenuActionAsync(() => ShowFileBrowser())));
        Tool(3003, "一键整理桌面", "\uE8A9");
        Tool(3115, "文件保存位置与迁移", "\uE8B7");
        Tool(3001, "刷新格子", "\uE72C");
        Tool(3004, "显示或隐藏全部格子", "\uE7B3");
        Tool(3005, "锁定或解锁全部格子", "\uE72E");
        Tool(3008, "备份全部布局", "\uE74E");
        Tool(3009, "还原全部布局", "\uE777");
        Tool(3015, "撤销上次整理", "\uE7A7");
        Tool(3016, "分屏排齐桌面图标", "\uE80A");
        menu.Insert(index++, NativeTrayMenuEntry.Separator);
        Tool(3010, "截图与翻译", "\uE722");
        Tool(3012, "局域网文件传送", "\uE724");
        Tool(3013, "游戏容器", "\uE7FC");
        Tool(3023, "桌面时钟", "\uE823");
        Tool(3021, "番茄钟", "\uE916");
        Tool(3022, "桌面待办", "\uE9D5");
        Tool(3011, "切换黑洞动态背景", "\uE790");
        Tool(3020, "桌面工具设置", "\uE713");
        menu.Insert(index, NativeTrayMenuEntry.Separator);
        return menu;
    }

    private Microsoft.UI.Dispatching.DispatcherQueueTimer? _publishTimer;
    private int _stateGeneration;
    private string? _publishedState;
    private void DesktopStateChanged()
    {
        if (!UiDispatcherQueue.HasThreadAccess)
        {
            UiDispatcherQueue.TryEnqueue(DesktopStateChanged);
            return;
        }
        if (_publishTimer is null)
        {
            _publishTimer = UiDispatcherQueue.CreateTimer();
            _publishTimer.IsRepeating = false;
            _publishTimer.Interval = TimeSpan.FromMilliseconds(250);
            _publishTimer.Tick += (timer, args) => { _ = PublishDesktopStateAsync(_stateGeneration); };
        }
        ++_stateGeneration;
        _publishTimer.Stop();
        _publishTimer.Start();
    }

    // Only exchange folder identities and bounds. Explorer-to-Explorer moves
    // stay separate from the file widgets' own OLE drag/drop targets.
    private async Task PublishDesktopStateAsync(int generation)
    {
        try
        {

            if (generation != _stateGeneration || IsShuttingDown) return;
            var data = new StringBuilder();
            var resolve = WidgetPositioningService.CaptureBoundsResolver();
            var deleted = SettingsService.Settings.DeletedWidgetIds.ToHashSet(StringComparer.Ordinal);
            foreach (var w in SettingsService.Settings.Widgets)
            {
                if (w.IsDisabled || deleted.Contains(w.Id)) continue;
                if (w.WidgetKind == WidgetKind.File && !string.IsNullOrEmpty(w.MappedFolderPath))
                    data.Append("P ").Append(w.MappedFolderPath).Append('\n');
                if (!w.IsVisible) continue;
                var rect = resolve(w);
                data.Append(FormattableString.Invariant($"R {rect.X} {rect.Y} {rect.X + rect.Width} {rect.Y + rect.Height}\n"));
            }
            string text = data.ToString();
            if (text == _publishedState) return;
            string path = Path.Combine(DesktopData, $"widgets-{DeskTodoOwner}.state");
            string temporary = path + "." + generation;
            await File.WriteAllBytesAsync(temporary, Encoding.Unicode.GetBytes(text));
            if (generation != _stateGeneration || IsShuttingDown) { File.Delete(temporary); return; }
            File.Move(temporary, path, true);
            if (SendDesktop(0x8000 + 83, (uint)Environment.ProcessId)) _publishedState = text;
        }
        catch (Exception ex) { Log($"DeskTodo layout: {ex.Message}"); }
    }

    private bool _organizingDesktop;
    private async Task QuickOrganizeDesktopAsync()
    {
        if (_organizingDesktop || WidgetManager == null) return;
        _organizingDesktop = true;
        try
        {
            var coordinator = new DesktopOrganizationCoordinator(SettingsService, FileService,
                WidgetManager, OrganizerService, LocalizationService);
            if (coordinator.HasPendingRecovery || _desktopOrganizationWindow != null)
            {
                OpenDesktopOrganizationFromTray();
                return;
            }
            var plan = await coordinator.BuildPlanAsync();
            if (plan.EligibleItemCount == 0)
            {
                LayoutNotice(0, "没有符合收纳条件的桌面项目。", "一键整理", 0x40);
                return;
            }
            if (LayoutNotice(0, $"将按当前规则把 {plan.EligibleItemCount} 项移入实体目录。继续整理？\n如需逐项选择，请使用“整理桌面”。",
                "一键整理", 0x124) != 6) return;
            var result = await coordinator.ExecuteAsync(plan);
            LayoutNotice(0, $"已整理 {result.CompletedItems.Count} 项，保留 {result.RetainedItems.Count} 项。", "一键整理", 0x40);
        }
        catch (Exception ex)
        {
            Log($"Quick organize: {ex}");
            LayoutNotice(0, "整理未完成，请在整理工作台查看剩余项目。\n" + ex.Message, "一键整理", 0x10);
        }
        finally { _organizingDesktop = false; }
    }

    private bool _readingMaps;
    private async Task ReadFolderRequestsAsync()
    {
        if (_readingMaps) return;
        _readingMaps = true;
        try
        {
            while (!IsShuttingDown && Directory.EnumerateFiles(DesktopData, $"widgets-{DeskTodoOwner}-*.map")
                .FirstOrDefault() is { } request)
            {
                string folder = await File.ReadAllTextAsync(request, Encoding.Unicode);
                File.Delete(request);
                if (Path.IsPathFullyQualified(folder) && Directory.Exists(folder))
                    await TryCreateFolderWidgetAsync(folder);
            }
        }
        finally { _readingMaps = false; }
    }

    private void RegisterDeskTodoCommands()
    {
        if (!HostedByDeskTodo) return;
        _ = WaitForDesktopAsync();
        SettingsService.SettingsChanged += DesktopStateChanged;
        DesktopStateChanged();
        for (int index = 0; index <= 29; ++index)
        {
            int action = index;
            EventWaitHandle signal = EventWaitHandle.OpenExisting(
                $@"Local\DeskTodo.Widgets.{DeskTodoOwner}.{action}");
            var registration = ThreadPool.RegisterWaitForSingleObject(signal, (_, _) =>
                UiDispatcherQueue.TryEnqueue(() => RunDeskTodoCommand(action)),
                null, Timeout.Infinite, false);
            _desktopCommands.Add((signal, registration));
        }
    }

    private async Task WaitForDesktopAsync()
    {
        try
        {
            using Process owner = Process.GetProcessById(DeskTodoOwner);
            await owner.WaitForExitAsync().ConfigureAwait(false);
        }
        catch (ArgumentException) { }
        catch (Exception ex) { Log($"DeskTodo lifetime: {ex.Message}"); return; }
        UiDispatcherQueue.TryEnqueue(() => { if (!IsShuttingDown) ExitApplication(); });
    }

    private async void RunDeskTodoCommand(int command)
    {
        if (IsShuttingDown) return;
        if (command == 14) { ExitApplication(); return; }
        if (command == 13) { ShowTrayContextMenuFromTray(); return; }
        if (WidgetManager is null) { OpenSettingsFromTray(); return; }
        try
        {
            switch (command)
            {
                case 0: OpenFeatureWidgetsFromTray(); break;
                case 1: OpenGlobalSearchFromTray(); break;
                case 2: await WidgetManager.CreateWidgetOfKindAsync(WidgetKind.Clipboard); break;
                case 3: await ToggleClipboardQuickPastePopupAsync(); break;
                case 4: await WidgetManager.CreateOrShowQuickCaptureWidgetAsync(focusNewInput: true); break;
                case 5: await WidgetManager.CreateWidgetOfKindAsync(WidgetKind.Todo); break;
                case 6: await WidgetManager.CreateWidgetOfKindAsync(WidgetKind.Glance); break;
                case 7: await WidgetManager.CreateWidgetOfKindAsync(WidgetKind.Weather); break;
                case 8: await WidgetManager.CreateWidgetOfKindAsync(WidgetKind.Music); break;
                case 9: ShowCustomWidgetStudio(autoStartGeneration: false); break;
                case 10: await WidgetManager.CreateWidgetOfKindAsync(WidgetKind.File); break;
                case 11: OpenDesktopOrganizationFromTray(); break;
                case 12: OpenSettingsFromTray(); break;
                case 15: ShowSettings("FileStorageSettings"); break;
                case 16: await CreateFolderWidgetFromPickerAsync(); break;
                case 17:
                case 25:
                    foreach (var w in SettingsService.Settings.Widgets.Where(w => w.WidgetKind == WidgetKind.File).ToArray())
                    {
                        if (command == 25) { w.SortMode = WidgetSortMode.Name; w.SortDescending = false; }
                        await WidgetManager.RefreshFileWidgetAsync(w.Id);
                    }
                    if (command == 25) await SettingsService.SaveAsync();
                    break;
                case 18:
                case 19:
                    await WidgetManager.SetAllWidgetsVisibleAsync(command == 18);
                    break;
                case 20:
                case 21:
                    var widgets = SettingsService.Settings.Widgets.Where(w => !w.IsDisabled).ToArray();
                    // The owner sends 21 when a game or clock is unlocked.
                    bool locked = command == 21 || widgets.Any(w => !w.IsPositionLocked || !w.IsSizeLocked);
                    foreach (var w in widgets)
                    {
                        WidgetManager.SetWidgetPositionLocked(w.Id, locked);
                        WidgetManager.SetWidgetSizeLocked(w.Id, locked);
                    }
                    DesktopTool(locked ? 3024u : 3025u);
                    break;
                case 22:
                    var previous = SettingsService.OrganizationHistory.Entries
                        .Where(e => e.ActionType == OrganizationActionType.DesktopOrganization && e.CanUndo && !e.IsUndone)
                        .OrderByDescending(e => e.TimestampUtc).FirstOrDefault();
                    if (previous != null)
                    {
                        var coordinator = new DesktopOrganizationCoordinator(SettingsService, FileService,
                            WidgetManager, OrganizerService, LocalizationService);
                        await coordinator.UndoAsync(previous.Id);
                    }
                    else OpenDesktopOrganizationFromTray();
                    break;
                case 23: OpenManagedStorageFromTray(); break;
                case 24: await ReadFolderRequestsAsync(); break;
                case 26:
                case 27: await ProcessUnifiedLayoutAsync(command == 27); break;
                case 28: OnTrayLeftClickRequested(); break;
                case 29: await QuickOrganizeDesktopAsync(); break;
            }
            DesktopStateChanged();
        }
        catch (Exception ex)
        {
            Log($"DeskTodo command {command}: {ex}");
            LayoutNotice(0, "操作未完成。\n" + ex.Message, "DeskTodo", 0x10);
        }
    }
}
