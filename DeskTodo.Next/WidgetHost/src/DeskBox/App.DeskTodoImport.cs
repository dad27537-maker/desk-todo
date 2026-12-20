using DeskBox.Models;
using DeskBox.Services;
using DeskBox.Services.Storage;
using System.Security.Cryptography;
using System.Text;
using System.Text.Json;
using Windows.Graphics;

namespace DeskBox;

public partial class App
{
    private static string DesktopData => Environment.GetEnvironmentVariable("DESKTODO_DATA_ROOT") ??
        Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.ApplicationData), "DeskTodo.Next");

    // The legacy side publishes a complete, immutable UTF-8 snapshot. Only a
    // checked DeskBox save acknowledges it. Replaying never moves a file.
    private async Task ImportDesktopLayoutAsync()
    {
        string manifest = Path.Combine(DesktopData, "file-widgets.pending.json");
        string archive = Path.Combine(DesktopData, "file-widgets.imported.json");
        bool upgrade = !File.Exists(manifest);
        if (upgrade)
        {
            if (!File.Exists(archive) || !SettingsService.Settings.Widgets.Any(w =>
                w.Metadata.ContainsKey("DeskTodo.LegacyId") && !w.Metadata.ContainsKey("DeskTodo.ImportV2"))) return;
            manifest = archive;
        }
        if (SettingsService.LastLoadRecoveryState == SettingsLoadRecoveryState.DefaultsAfterFailure)
            throw new InvalidDataException("格子设置读取失败，已保留待迁移配置。");

        using var document = JsonDocument.Parse(await File.ReadAllBytesAsync(manifest));
        var settings = SettingsService.Settings;
        string root = settings.DefaultManagedStorageRootPath;
        string location = Path.Combine(DesktopData, "storage-root.dat");
        if (!upgrade && File.Exists(location))
        {
            string selected = await File.ReadAllTextAsync(location, Encoding.Unicode);
            if (Path.IsPathFullyQualified(selected)) root = selected;
        }
        var additions = new List<WidgetConfig>();
        var rules = new List<DesktopOrganizationRule>();
        var screens = WidgetScreenCatalog.Capture();
        var history = new OrganizationHistoryEntry
        {
            Id = "DeskTodo-" + Convert.ToHexString(SHA256.HashData(Encoding.UTF8.GetBytes(document.RootElement.GetRawText()))),
            TimestampUtc = File.GetLastWriteTimeUtc(manifest),
            WidgetName = "旧版桌面整理", ActionType = OrganizationActionType.DesktopOrganization
        };
        void UpgradeWidget(JsonElement legacy, WidgetConfig widget)
        {
            var meta = widget.Metadata;
            if (meta.ContainsKey("DeskTodo.ImportV2")) return;
            meta.TryAdd("DeskTodo.Color", legacy.GetProperty("color").GetString() ?? "");
            meta.TryAdd("DeskTodo.Opacity", legacy.GetProperty("opacity").GetRawText());
            meta.TryAdd("DeskTodo.Snap", legacy.GetProperty("snapMode").GetRawText());
            meta["DeskTodo.ImportV2"] = "1";
            if (!legacy.GetProperty("managedStorage").GetBoolean()) return;
            foreach (var item in legacy.GetProperty("lastOrganizedPaths").EnumerateArray())
            {
                if (item.GetString() is not { Length: > 0 } dest || !Path.IsPathFullyQualified(dest) ||
                    !string.Equals(Path.GetDirectoryName(dest), widget.MappedFolderPath, StringComparison.OrdinalIgnoreCase))
                    continue;
                var name = Path.GetFileName(dest);
                if (name.Length == 0 || name is "." or ".." || name.Contains(':')) continue;
                string desktop = Environment.GetEnvironmentVariable("DESKTODO_DESKTOP_ROOT") ??
                    Environment.GetFolderPath(Environment.SpecialFolder.DesktopDirectory);
                if (string.IsNullOrEmpty(desktop)) continue;
                if (!history.Targets.Any(t => t.WidgetId == widget.Id))
                    history.Targets.Add(new OrganizationHistoryTarget { WidgetId = widget.Id, WidgetName = widget.Name,
                        DirectoryPath = widget.MappedFolderPath! });
                var receipt = new OrganizationHistoryItem { Name = name, SourcePath = Path.Combine(desktop, name),
                    DestinationPath = dest, TargetWidgetId = widget.Id, TargetWidgetName = widget.Name };
                // Older archives have no move-time identity. Preserve the history
                // without enabling an undo against a possible replacement file.
                if (!upgrade && widget.FollowsDefaultStoragePath && File.GetLastWriteTimeUtc(dest) <= history.TimestampUtc &&
                    FileService.TryCaptureSourceIdentity(dest) is { } identity && identity.FileId is { } fileId &&
                    !File.Exists(receipt.SourcePath) && !Directory.Exists(receipt.SourcePath) &&
                    (File.GetAttributes(dest) & FileAttributes.ReparsePoint) == 0)
                {
                    receipt.Size = Directory.Exists(dest) ? null : new FileInfo(dest).Length;
                    receipt.LastWriteTimeUtc = identity.LastWriteTimeUtc;
                    receipt.DestinationIdentity = new DesktopOrganizationDestinationIdentity
                    {
                        VolumeSerialNumber = identity.VolumeSerialNumber, FileIdHigh = fileId.High, FileIdLow = fileId.Low
                    };
                }
                history.Items.Add(receipt);
            }
        }
        foreach (JsonElement f in document.RootElement.GetProperty("fences").EnumerateArray())
        {
            string Text(string name) => f.GetProperty(name).GetString() ?? "";
            int Number(string name) => f.GetProperty(name).GetInt32();
            bool Flag(string name) => f.GetProperty(name).GetBoolean();
            if (Text("kind") != "standard") continue;
            string legacyId = Text("id");
            string path = Text("folderPath");
            if (!Path.IsPathFullyQualified(path) || !Flag("isMappedFolder"))
                throw new InvalidDataException($"格子 {legacyId} 缺少有效目录。");
            path = Path.TrimEndingDirectorySeparator(Path.GetFullPath(path));
            string id = new Guid(SHA256.HashData(Encoding.UTF8.GetBytes("DeskTodo/" + legacyId)).AsSpan(0, 16)).ToString();
            if (settings.DeletedWidgetIds.Contains(id)) continue;
            var existing = settings.Widgets.Concat(additions).FirstOrDefault(w =>
                w.Id == id || (w.WidgetKind == WidgetKind.File && !string.IsNullOrEmpty(w.MappedFolderPath) &&
                StringComparer.OrdinalIgnoreCase.Equals(Path.TrimEndingDirectorySeparator(w.MappedFolderPath), path)));
            if (existing != null)
            {
                if (existing.Id == id && existing.Metadata.GetValueOrDefault("DeskTodo.LegacyId") == legacyId)
                {
                    if (upgrade && existing.Metadata.ContainsKey("DeskTodo.ImportV2")) continue;
                    UpgradeWidget(f, existing);
                    if (upgrade && Text("organizeCategory") == "文件夹" &&
                        !settings.DesktopOrganizationRules.Concat(rules).Any(r => r.CategoryIds.Contains(DesktopOrganizationCategoryIds.Folders)))
                        rules.Add(new DesktopOrganizationRule { TargetWidgetId = id, CategoryIds = [DesktopOrganizationCategoryIds.Folders] });
                }
                if (!upgrade && !settings.DesktopOrganizationRules.Concat(rules).Any(r => r.TargetWidgetId == existing.Id))
                    AddDesktopRule(f, existing.Id, rules);
                continue;
            }
            if (upgrade) continue;
            bool managed = Flag("managedStorage") && ManagedStoragePathService.IsDirectChildOfRoot(path, root);
            var widget = new WidgetConfig
            {
                Id = id, Name = Text("title"), IsDefaultTitle = false,
                WidgetKind = WidgetKind.File, MappedFolderPath = path,
                FollowsDefaultStoragePath = managed, ManagedFolderName = managed ? Path.GetFileName(path) : null,
                IsCollapsed = Flag("collapsed"), IsSizeLocked = Flag("locked"), IsPositionLocked = Flag("locked"),
                ViewMode = Text("viewMode") == "list" ? ViewMode.List : ViewMode.Icon,
                SortMode = Flag("sortByExtension") ? WidgetSortMode.Type : WidgetSortMode.Manual,
                BoundsCoordinateVersion = WidgetConfig.CurrentBoundsCoordinateVersion,
                Metadata = { ["DeskTodo.LegacyId"] = legacyId }
            };
            foreach (var item in f.GetProperty("itemOrder").EnumerateArray())
            {
                var name = item.GetString();
                if (string.IsNullOrEmpty(name) || name == "." || name == ".." || name != Path.GetFileName(name)
                    || name.Contains(':')) continue;
                widget.Items.Add(new WidgetItemConfig { Path = Path.Combine(path, name), SortOrder = widget.Items.Count });
            }

            var bounds = new RectInt32(Number("x"), Number("y"), Math.Max(1, Number("width")),
                Math.Max(1, Number(widget.IsCollapsed ? "expandedHeight" : "height")));
            // A transient DISPLAYn can point at a different device after hotplug.
            var screen = Flag("monitorPlacementValid")
                ? WidgetScreenCatalog.TryFindScreen(screens, Text("monitorId"))
                : null;
            if (Flag("monitorPlacementValid") && screen == null && Text("monitorId").StartsWith(@"\\?\DISPLAY#", StringComparison.OrdinalIgnoreCase))
            {
                // An unplugged monitor's home must not become the primary.
                widget.X = bounds.X;
                widget.Y = bounds.Y;
                widget.Width = Math.Max(1, Number("monitorWidth96"));
                widget.Height = Math.Max(1, Number(widget.IsCollapsed ? "monitorExpandedHeight96" : "monitorHeight96"));
                widget.PositionAnchor = WidgetPositionAnchors.LeftTop;
                widget.PositionMarginX = Number("monitorX96");
                widget.PositionMarginY = Number("monitorY96");
                widget.PositionMonitorStableId = widget.BoundScreenId = Text("monitorId");
                widget.ScreenBindingMode = WidgetScreenBindingMode.Pinned;
            }
            else
            {
                var area = screen?.WorkArea ?? Microsoft.UI.Windowing.DisplayArea.GetFromRect(bounds,
                    Microsoft.UI.Windowing.DisplayAreaFallback.Nearest).WorkArea;
                WidgetPositioningService.UpdateConfigFromPhysicalBounds(widget, bounds, area);
                WidgetPositioningService.CaptureAnchor(widget, bounds, area);
                if (screen != null)
                {
                    widget.ScreenBindingMode = WidgetScreenBindingMode.Pinned;
                    widget.BoundScreenId = screen.StableId;
                }
            }
            _ = WidgetFolderIdentityService.RefreshPersistedIdentityIfPresent(widget);
            UpgradeWidget(f, widget);
            additions.Add(widget);
            AddDesktopRule(f, widget.Id, rules);
        }

        // Existing widgets keep their actual directories, even if an older
        // preview created them under a different default storage root.
        foreach (var w in settings.Widgets.Where(w => !upgrade && w.WidgetKind == WidgetKind.File && w.FollowsDefaultStoragePath &&
            !string.IsNullOrEmpty(w.MappedFolderPath) && !ManagedStoragePathService.IsDirectChildOfRoot(w.MappedFolderPath, root)))
        {
            w.FollowsDefaultStoragePath = false;
            w.ManagedFolderName = null;
        }
        settings.DefaultManagedStorageRootPath = root;
        settings.Widgets.AddRange(additions);
        settings.DesktopOrganizationRules.AddRange(rules);
        var store = SettingsService.OrganizationHistory;
        if (history.Items.Count != 0 && !store.Entries.Any(e => e.Id == history.Id))
        {
            history.CanUndo = history.Items.All(item => item.DestinationIdentity != null);
            store.Entries.Add(history);
            if (!await store.SaveCheckedAsync()) throw new IOException("无法保存旧版整理记录。");
        }
        if (!await SettingsService.SaveCheckedAsync(notifySubscribers: false))
            throw new IOException("格子配置保存失败，已保留待迁移配置。");
        if (!upgrade) File.Move(manifest, archive, overwrite: true);
    }

    private static void AddDesktopRule(JsonElement f, string id, List<DesktopOrganizationRule> rules)
    {
        string? kind = f.GetProperty("organizeCategory").GetString();
        var rule = new DesktopOrganizationRule { TargetWidgetId = id };
        string category = kind switch
        {
            "文件夹" => DesktopOrganizationCategoryIds.Folders, "文档" => "Documents", "图片" => "Images", "压缩包" => "Packages", "快捷方式" => "Shortcuts",
            "其他文件" => "Other", "设计文件" => "Design", "影音" => "Media", _ => ""
        };
        string subtype = kind switch
        {
            "PDF" => "Pdf", "文字处理" => "Word", "电子表格" => "Excel", "演示文稿" => "PowerPoint",
            "纯文本" => "Text", "音频" => "Audio", "视频" => "Video", _ => ""
        };
        if (category.Length > 0) rule.CategoryIds.Add(category);
        if (subtype.Length > 0) rule.SubtypeIds.Add(subtype);
        foreach (var ext in f.GetProperty("organizeExtensions").EnumerateArray())
            if (ext.GetString() is { Length: > 0 } value) rule.Extensions.Add(value);
        if (rule.Extensions.Count + rule.CategoryIds.Count + rule.SubtypeIds.Count > 0) rules.Add(rule);
    }
}
