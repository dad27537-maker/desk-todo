using System.IO.Compression;
using System.Runtime.InteropServices;
using System.Text;
using System.Text.Json;
using DeskBox.Models;
using DeskBox.Services;

namespace DeskBox;

public partial class App
{
    [DllImport("user32.dll", EntryPoint = "SendMessageW")]
    private static extern nint ApplyDesktopLayoutMessage(nint hwnd, uint message, nuint wp, nint lp);
    [DllImport("user32.dll", EntryPoint = "MessageBoxW", CharSet = CharSet.Unicode)]
    private static extern int LayoutNotice(nint owner, string text, string caption, uint flags);

    private const int LayoutLimit = 64 * 1024 * 1024;
    private static void CopyPlacement(WidgetConfig w, WidgetConfig old)
    {
        w.X = old.X; w.Y = old.Y; w.Width = old.Width; w.Height = old.Height;
        w.PositionAnchor = old.PositionAnchor; w.PositionMarginX = old.PositionMarginX; w.PositionMarginY = old.PositionMarginY;
        w.PositionMonitorStableId = old.PositionMonitorStableId; w.PositionMonitorKey = old.PositionMonitorKey;
        w.PositionMonitorDeviceName = old.PositionMonitorDeviceName; w.PositionMonitorWasPrimary = old.PositionMonitorWasPrimary;
        w.ScreenBindingMode = old.ScreenBindingMode; w.BoundScreenId = old.BoundScreenId; w.BoundScreenLabel = old.BoundScreenLabel;
        w.LastUserPlacementUtc = old.LastUserPlacementUtc; w.LastUserPlacementTopologyKey = old.LastUserPlacementTopologyKey;
        w.CompactPlacement = old.CompactPlacement; w.CompactWidth = old.CompactWidth;
        w.DisconnectCollapsedForScreenId = old.DisconnectCollapsedForScreenId;
        w.BoundsCoordinateVersion = old.BoundsCoordinateVersion;
        w.IsCollapsed = old.IsCollapsed; w.IsVisible = old.IsVisible;
        w.IsSizeLocked = old.IsSizeLocked; w.IsPositionLocked = old.IsPositionLocked;
        w.ViewMode = old.ViewMode; w.IconSizeOverride = old.IconSizeOverride;
        w.SortMode = old.SortMode; w.SortDescending = old.SortDescending;
    }

    private static WidgetLayoutSettingsSlice PlacementOnly(WidgetLayoutSettingsSlice source)
    {
        var layout = new WidgetLayoutSettingsSlice
        {
            WidgetGroups = source.WidgetGroups,
            WidgetTopologyLayouts = source.WidgetTopologyLayouts,
            ActiveWidgetTopologyKey = source.ActiveWidgetTopologyKey
        };
        foreach (var widget in source.Widgets)
        {
            var target = new WidgetConfig { Id = widget.Id, WidgetKind = widget.WidgetKind };
            CopyPlacement(target, widget);
            layout.Widgets.Add(target);
        }
        return layout;
    }

    internal static void WriteUnifiedLayout(string destination, string native, WidgetLayoutSettingsSlice layout)
    {
        var temp = destination + "." + Guid.NewGuid().ToString("N") + ".tmp";
        try
        {
            using (var stream = new FileStream(temp, FileMode.CreateNew, FileAccess.Write, FileShare.None))
            {
                using (var zip = new ZipArchive(stream, ZipArchiveMode.Create, true))
                {
                    using var input = File.OpenRead(native);
                    if (input.Length > LayoutLimit) throw new InvalidDataException();
                    using (var output = zip.CreateEntry("desktop.bak").Open()) input.CopyTo(output);
                    byte[] json = JsonSerializer.SerializeToUtf8Bytes(PlacementOnly(layout), SettingsJsonContext.Default.WidgetLayoutSettingsSlice);
                    if (json.Length > LayoutLimit) throw new InvalidDataException();
                    using var widgets = zip.CreateEntry("layout-v1.json").Open();
                    widgets.Write(json);
                }
                stream.Flush(true);
            }
            File.Move(temp, destination, true);
        }
        finally { File.Delete(temp); }
    }

    internal static WidgetLayoutSettingsSlice? ReadUnifiedLayout(string source, string native)
    {
        using var stream = File.OpenRead(source);
        if (stream.Length > 3L * LayoutLimit) throw new InvalidDataException();
        Span<byte> signature = stackalloc byte[15];
        stream.ReadExactly(signature);
        stream.Position = 0;
        if (signature.SequenceEqual("DESKTODO.BAK.1\n"u8))
        {
            using var output = File.Create(native);
            stream.CopyTo(output);
            return null;
        }
        using var zip = new ZipArchive(stream, ZipArchiveMode.Read);
        byte[] Read(string name)
        {
            var entry = zip.GetEntry(name) ?? throw new InvalidDataException(name);
            if (entry.Length <= 0 || entry.Length > LayoutLimit) throw new InvalidDataException(name);
            using var input = entry.Open();
            byte[] bytes = new byte[(int)entry.Length];
            input.ReadExactly(bytes);
            if (input.ReadByte() != -1) throw new InvalidDataException(name);
            return bytes;
        }
        var layout = JsonSerializer.Deserialize(Read("layout-v1.json"), SettingsJsonContext.Default.WidgetLayoutSettingsSlice)
            ?? throw new InvalidDataException();
        if (layout.Widgets == null || layout.WidgetGroups == null || layout.WidgetTopologyLayouts == null ||
            layout.Widgets.Any(w => w == null || string.IsNullOrEmpty(w.Id) || w.Width <= 0 || w.Height <= 0 ||
                w.Width > 65536 || w.Height > 65536 || Math.Abs(w.X) > 1000000 || Math.Abs(w.Y) > 1000000) ||
            layout.Widgets.DistinctBy(w => w.Id).Count() != layout.Widgets.Count ||
            layout.WidgetGroups.Any(g => g?.MemberIds == null || string.IsNullOrEmpty(g.Id) ||
                g.Width <= 0 || g.Height <= 0 || g.Width > 65536 || g.Height > 65536 ||
                Math.Abs(g.X) > 1000000 || Math.Abs(g.Y) > 1000000) ||
            layout.WidgetTopologyLayouts.Values.Any(t => t?.Surfaces == null || t.Monitors == null ||
                t.Monitors.Any(m => m == null) || t.Surfaces.Values.Any(v => v == null)))
            throw new InvalidDataException();
        var ids = layout.Widgets.Select(w => w.Id).ToHashSet();
        var grouped = new HashSet<string>();
        foreach (var group in layout.WidgetGroups)
            if (group.MemberIds.Any(id => !ids.Contains(id) || !grouped.Add(id)))
                throw new InvalidDataException();
        var desktop = Read("desktop.bak");
        if (!desktop.AsSpan().StartsWith("DESKTODO.BAK.1\n"u8)) throw new InvalidDataException();
        File.WriteAllBytes(native, desktop);
        return PlacementOnly(layout);
    }

    // A layout restore must never point a live widget at an obsolete storage
    // root, replace its contents, or execute code from a custom widget backup.
    internal static void RestorePlacement(WidgetLayoutSettingsSlice current, WidgetLayoutSettingsSlice saved)
    {
        var lookup = saved.Widgets.ToDictionary(w => w.Id);
        var ids = new HashSet<string>();
        foreach (var w in current.Widgets)
        {
            if (!lookup.TryGetValue(w.Id, out var old) || old.WidgetKind != w.WidgetKind) continue;
            ids.Add(w.Id);
            CopyPlacement(w, old);
        }
        if (ids.Count == 0) return;
        // Do not detach a widget added after the backup from its current group.
        current.WidgetGroups.RemoveAll(g => g.MemberIds.All(ids.Contains));
        var reserved = current.WidgetGroups.SelectMany(g => g.MemberIds).ToHashSet();
        foreach (var group in saved.WidgetGroups)
            if (group.MemberIds.Count > 1 && group.MemberIds.All(id => ids.Contains(id) && !reserved.Contains(id)) &&
                current.WidgetGroups.All(g => g.Id != group.Id)) current.WidgetGroups.Add(group);
        foreach (var (key, profile) in saved.WidgetTopologyLayouts)
        {
            if (current.WidgetTopologyLayouts.TryGetValue(key, out var existing))
                foreach (var (surface, placement) in existing.Surfaces)
                    profile.Surfaces.TryAdd(surface, placement);
            current.WidgetTopologyLayouts[key] = profile;
        }
        current.ActiveWidgetTopologyKey = saved.ActiveWidgetTopologyKey;
    }

    private static string PendingLayout => Path.Combine(DesktopData, "restore-layout.pending.json");

    private async Task ApplyPendingLayoutAsync()
    {
        if (!File.Exists(PendingLayout)) return;
        if (SettingsService.LastLoadRecoveryState == SettingsLoadRecoveryState.DefaultsAfterFailure) return;
        var layout = JsonSerializer.Deserialize(await File.ReadAllBytesAsync(PendingLayout),
            SettingsJsonContext.Default.WidgetLayoutSettingsSlice) ?? throw new InvalidDataException();
        RestorePlacement(SettingsService.Settings.WidgetLayout, layout);
        if (!await SettingsService.SaveCheckedAsync(false)) throw new IOException("无法保存格子布局");
        File.Delete(PendingLayout);
    }

    private async Task ProcessUnifiedLayoutAsync(bool restore)
    {
        string prefix = Path.Combine(DesktopData, $"widgets-{DeskTodoOwner}");
        string request = prefix + ".layout", native = prefix + ".native";
        bool staged = false;
        try
        {
            var path = await File.ReadAllTextAsync(request, Encoding.Unicode);
            if (!Path.IsPathFullyQualified(path)) throw new InvalidDataException();
            if (!restore)
            {
                var snapshot = JsonSerializer.Deserialize(SettingsService.SerializeCurrentLayout(),
                    SettingsJsonContext.Default.WidgetLayoutSettingsSlice) ?? throw new InvalidDataException();
                await Task.Run(() => WriteUnifiedLayout(path, native, snapshot));
                LayoutNotice(0, "已备份全部布局。备份不包含收纳目录中的文件。", "DeskTodo", 0x40);
                return;
            }
            var saved = await Task.Run(() => ReadUnifiedLayout(path, native));
            if (saved != null)
            {
                if (File.Exists(PendingLayout)) throw new IOException("已有待还原的布局，请先重启程序。");
                var temp = PendingLayout + ".tmp";
                await File.WriteAllBytesAsync(temp, JsonSerializer.SerializeToUtf8Bytes(saved,
                    SettingsJsonContext.Default.WidgetLayoutSettingsSlice));
                File.Move(temp, PendingLayout);
                staged = true;
            }
            if (ApplyDesktopLayoutMessage(DesktopWindow, 0x8000 + 85, (nuint)Environment.ProcessId, 0) != 1)
                throw new IOException("桌面布局没有还原，请检查文件或稍后再试。");
            if (saved != null)
            {
                staged = false;
                if (!RequestDesktopRelaunch()) throw new IOException("请重新启动程序以完成格子还原。");
                ExitApplication();
            }
            else LayoutNotice(0, "已恢复旧版桌面图标、时钟和游戏位置，当前文件格子未改动。", "DeskTodo", 0x40);
        }
        catch (Exception ex)
        {
            if (staged) File.Delete(PendingLayout);
            LayoutNotice(0, "布局操作未完成。\n" + ex.Message, "DeskTodo", 0x10);
        }
        finally { File.Delete(native); File.Delete(request); }
    }
}
