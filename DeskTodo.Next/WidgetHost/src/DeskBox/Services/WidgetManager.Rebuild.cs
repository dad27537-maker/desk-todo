using DeskBox.Models;
using DeskBox.Services.Storage;
using System.Text.Json;

namespace DeskBox.Services;

public sealed partial class WidgetManager
{
    private bool _rebuilding;
    internal async Task RebuildFolderAsync(string folder)
    {
        if (_rebuilding || _isStorageMigrationRunning) throw new IOException("正在处理另一项格子或收纳目录操作。");
        _rebuilding = true;
        try
        {
            string path = Path.TrimEndingDirectorySeparator(Path.GetFullPath(folder));
            if (!await Task.Run(() => Directory.Exists(path))) throw new IOException("找不到原文件夹。请先恢复文件夹或重新连接磁盘。");
            if (_settingsService.Settings.Widgets.Any(item => item.WidgetKind == WidgetKind.File &&
                string.Equals(item.MappedFolderPath, path, StringComparison.OrdinalIgnoreCase)))
                throw new IOException("此文件夹已有格子，请在格子管理中查看或恢复显示。");

            if (IsDefaultManagedStorageFolder(path))
            {
                if (await RestoreOrphanManagedStorageFoldersAsync([path]) != 1)
                    throw new IOException("无法恢复该收纳文件夹。");
            }
            else
                await CreateFolderWidgetCoreAsync(path, skipConflictCheck: false);
        }
        finally { _rebuilding = false; }
    }
}

// Keep only presentation data. Never resurrect an old widget ID, group,
// file list, visibility state, or ownership from a previous mapping.
internal static class RemovedFolderLayouts
{
    private sealed record Layout(string Path, string? Identity, string Name, bool DefaultTitle,
        double X, double Y, double Width, double Height, string? Monitor, string? Stable,
        string? Device, bool? Primary, string? Anchor, double MarginX, double MarginY,
        double? IconSize, WidgetSortMode Sort, bool Descending);
    private static string Store => Path.Combine(RustyFiles.Profile, "removed-layouts.json");

    private static List<Layout> Load()
    {
        var file = new FileInfo(Store);
        if (!file.Exists || file.Length > 512 * 1024) return [];
        return JsonSerializer.Deserialize<List<Layout>>(File.ReadAllText(Store)) ?? [];
    }

    private static string? Identity(WidgetConfig c) =>
        c.Metadata?.GetValueOrDefault(WidgetFolderIdentityService.MetadataKey);

    internal static void Remember(WidgetConfig config)
    {
        if (config.WidgetKind != WidgetKind.File || string.IsNullOrWhiteSpace(config.MappedFolderPath)) return;
        try
        {
            string path = Path.TrimEndingDirectorySeparator(Path.GetFullPath(config.MappedFolderPath));
            var layout = new Layout(path, Identity(config), config.Name, config.IsDefaultTitle,
                config.X, config.Y, config.Width, config.Height, config.PositionMonitorKey, config.PositionMonitorStableId,
                config.PositionMonitorDeviceName, config.PositionMonitorWasPrimary, config.PositionAnchor,
                config.PositionMarginX, config.PositionMarginY, config.IconSizeOverride, config.SortMode, config.SortDescending);
            var items = Load().Where(x => !string.Equals(x.Path, path, StringComparison.OrdinalIgnoreCase))
                .Prepend(layout).Take(64).ToArray();
            Directory.CreateDirectory(RustyFiles.Profile);
            File.WriteAllText(Store + ".tmp", JsonSerializer.Serialize(items));
            File.Move(Store + ".tmp", Store, true);
        }
        catch (Exception ex) { App.Log("Remember folder bounds " + ex.GetType().Name); }
    }

    internal static void Apply(WidgetConfig config)
    {
        try
        {
            var id = Identity(config);
            var saved = Load().FirstOrDefault(x => x.Identity != null ? x.Identity == id :
                string.Equals(x.Path, config.MappedFolderPath, StringComparison.OrdinalIgnoreCase));
            if (saved == null || saved.Width is < 80 or > 32768 || saved.Height is < 32 or > 32768 ||
                Math.Abs(saved.X) > 150000 || Math.Abs(saved.Y) > 150000) return;
            if (!string.IsNullOrWhiteSpace(saved.Name))
            {
                config.Name = saved.Name;
                config.IsDefaultTitle = saved.DefaultTitle;
            }
            config.Width = saved.Width;
            config.Height = saved.Height;
            config.IconSizeOverride = saved.IconSize;
            config.SortMode = saved.Sort;
            config.SortDescending = saved.Descending;
            config.X = saved.X;
            config.Y = saved.Y;
            config.PositionMonitorKey = saved.Monitor;
            config.PositionMonitorStableId = saved.Stable;
            config.PositionMonitorDeviceName = saved.Device;
            config.PositionMonitorWasPrimary = saved.Primary;
            config.PositionAnchor = saved.Anchor;
            config.PositionMarginX = saved.MarginX;
            config.PositionMarginY = saved.MarginY;
            config.NeedsInitialPlacement = false;
        }
        catch (Exception ex) { App.Log("Restore folder bounds " + ex.GetType().Name); }
    }
}
