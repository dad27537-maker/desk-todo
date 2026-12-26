using DeskBox.Models;
using DeskBox.Services;
using DeskBox.Services.DragDrop;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Windows.ApplicationModel.DataTransfer;
using Windows.Storage;

namespace DeskBox.Views;

public sealed partial class FileBrowserPane
{
    internal void NavigateAddress(string address) => _ = LoadAsync(null, address);

    private static TextBlock Note(string text) => new()
    {
        Text = text, TextWrapping = TextWrapping.Wrap, IsTextSelectionEnabled = true, MaxWidth = 460
    };

    private static StackPanel Stack(params UIElement[] items)
    {
        var result = new StackPanel { Spacing = 10 };
        foreach (var item in items) result.Children.Add(item);
        return result;
    }

    internal async Task<bool> AskAsync(string title, UIElement content, string primary)
    {
        if (_disposed) return false;
        var dialog = new ContentDialog
        {
            XamlRoot = XamlRoot, Title = title, Content = content, PrimaryButtonText = primary, CloseButtonText = "取消"
        };
        return await dialog.ShowAsync() == ContentDialogResult.Primary && !_disposed;
    }

    internal async Task ReportAsync(string text)
    {
        if (_disposed) return;
        await new ContentDialog { XamlRoot = XamlRoot, Content = Note(text), CloseButtonText = "确定" }.ShowAsync();
    }

    private async Task GuardAsync(string label, Func<Task> action)
    {
        if (_disposed || _owner.Busy || _loading) return;
        try { await action(); }
        catch (OperationCanceledException) { if (!_disposed) Status.Text = "已取消"; }
        catch (Exception ex) { await ShowFailureAsync(label, ex); }
    }

    private void ConfigureTools()
    {
        void Add(MenuFlyoutSubItem menu, string label, Func<Task> action, string key = "")
        {
            var item = new MenuFlyoutItem { Text = label, KeyboardAcceleratorTextOverride = key };
            item.Click += (_, _) => _ = GuardAsync(label, action);
            menu.Items.Add(item);
        }
        MakeTar.Click += (_, _) => _ = ArchiveAsync("tar");
        MakeTgz.Click += (_, _) => _ = ArchiveAsync("tar.gz");
        MakeZst.Click += (_, _) => _ = ArchiveAsync("tar.zst");
        Append.Click += (_, _) => _ = EditArchiveAsync("add");
        Compare.Click += (_, _) => _ = CompareAsync();
        Analyze.Click += (_, _) => _ = AnalyzeAsync();
        ConvertFile.Click += (_, _) => _ = ConvertAsync();
        Add(Tools, "批量重命名…", BulkAsync, "F2");
        Add(Tools, "按规则整理…", OrganizeAsync);
        Add(Tools, "撤销改名或整理…", () => HistoryAsync(false), "Ctrl+Z");
        Add(Tools, "重做改名或整理…", () => HistoryAsync(true), "Ctrl+Y");
        Add(Tools, "创建副本…", DuplicateAsync);
        Add(Tools, "粘贴为新文件…", PasteAsync);
        Add(NetworkTools, "HTTPS 下载队列…", DownloadAsync);
        Add(NetworkTools, "FTP / SFTP…", RemoteAsync);
        Add(NetworkTools, "Ferry 附近传输…", FerryAsync);
        Add(DesktopTools, "从文件夹重建格子…", RebuildFolderAsync);
        Add(DesktopTools, "系统托盘…", () => ShowCenterAsync(false));
        Add(DesktopTools, "通知中心…", () => ShowCenterAsync(true));
        Add(DesktopTools, "桌面与 Shell…", DesktopOptionsAsync);
        Add(DesktopTools, "Windows 登录 Shell…", LoginShellAsync);
        Add(DesktopTools, "插件商店…", StoreAsync);
        Add(DesktopTools, "文件管理主题…", ThemesAsync);
        Add(ViewMode, "DirectLook 预览或对比", DirectLookAsync);
        Add(ViewMode, "Git 状态列 · 显示或隐藏", ToggleGitAsync);
        Add(ViewMode, "分栏浏览", () => AdvancedViewAsync("columns"));
        Add(ViewMode, "纵向排列列表", () => AdvancedViewAsync("list"));
        Add(ViewMode, "照片墙", () => AdvancedViewAsync("photos"), "Ctrl+Shift+6");
        Add(ViewMode, "按类型分组选择…", SelectTypeAsync);
        Add(ViewMode, "详细信息", () => SwitchViewAsync(false));
        Add(ViewMode, "图标和照片", () => SwitchViewAsync(true));
        Add(ViewMode, "显示或隐藏预览窗格", () =>
        {
            TogglePreviewStrip();
            return Task.CompletedTask;
        });
        Add(ViewMode, "切换紧凑视图", () =>
        {
            Rows.ItemContainerStyle = Rows.ItemContainerStyle == _denseStyle ? _normalStyle : _denseStyle;
            return Task.CompletedTask;
        });
        _normalStyle = Rows.ItemContainerStyle;
        _denseStyle = new Style(typeof(ListViewItem)) { BasedOn = _normalStyle };
        _denseStyle.Setters.Add(new Setter(FrameworkElement.MinHeightProperty, 24d));
        _denseStyle.Setters.Add(new Setter(Control.PaddingProperty, new Thickness(6, 0, 6, 0)));
        Add(Library, "收藏当前目录 / 取消收藏", ToggleFavoriteAsync);
        Add(Library, "为所选项目添加标签…", TagAsync);
        Add(Library, "浏览收藏和标签…", BrowseLibraryAsync);
        Add(Library, "暂存所选项目", () =>
        {
            var paths = Selection();
            if (paths.Length == 0) throw new IOException("请先选中项目。");
            _owner.Shelf.Clear();
            _owner.Shelf.AddRange(paths);
            Status.Text = $"已暂存 {paths.Length} 项，切换目录后可复制到此处。";
            return Task.CompletedTask;
        });
        Add(Library, "复制暂存项到此处…", () => PasteFilesAsync(_owner.Shelf.ToArray()));
        Add(Library, "清空暂存", () => { _owner.Shelf.Clear(); Status.Text = "已清空暂存"; return Task.CompletedTask; });
    }

    private Style? _normalStyle, _denseStyle;
    private string[] Selection() => Location is not { InArchive: false } loc ? [] :
        Rows.SelectedItems.Cast<BrowserEntry>().Select(r => Path.Combine(loc.PathOnDisk, r.Name)).ToArray();

    private static string[] ProtectedPaths()
    {
        var settings = App.Current.SettingsService.Settings;
        return settings.Widgets.Where(w => w.WidgetKind == WidgetKind.File &&
            !settings.DeletedWidgetIds.Contains(w.Id) && !string.IsNullOrEmpty(w.MappedFolderPath))
            .Select(w => w.MappedFolderPath!).Append(FileBrowserWindow.Storage)
            .Append(FileBrowserWindow.Desktop().PathOnDisk).Append(AppContext.BaseDirectory)
            .Append(DeskBoxDataPathService.Current.DataDirectory).Append(RustyFiles.Profile).ToArray();
    }

    private Task BulkAsync() => GuardAsync("批量重命名", async () =>
    {
        if (Location is not { InArchive: false } loc) return;
        var rows = Rows.SelectedItems.Cast<BrowserEntry>().ToArray();
        if (rows.Length == 0) throw new IOException("请先选择要改名的项目。");
        var pattern = new TextBox { Header = "模板 · {name} 原名，{n} 序号，保留扩展名", Text = "{n}-{name}" };
        var find = new TextBox { Header = "查找（可选）" };
        var replace = new TextBox { Header = "替换为" };
        if (!await AskAsync("批量重命名", Stack(pattern, find, replace), "预览")) return;
        string template = pattern.Text.Trim(), oldText = find.Text, newText = replace.Text;
        if (template.Length == 0) throw new IOException("模板不能为空。");
        var plan = await Task.Run(() => rows.Select((r, i) => BrowserTools.Step.Capture(
            Path.Combine(loc.PathOnDisk, r.Name), FileBrowser.ChildPath(loc.PathOnDisk,
            BrowserTools.Rename(r.Name, r.Folder, template, oldText, newText, i + 1))))
            .Where(m => m.From != m.To).ToArray());
        await ApplyPlanAsync(plan, "批量重命名");
    });

    private Task HistoryAsync(bool redo) => GuardAsync("历史操作", async () =>
    {
        var source = redo ? _owner.Redo : _owner.Undo;
        if (!source.TryPeek(out var steps)) { Status.Text = "没有可用的操作记录。"; return; }
        await ApplyPlanAsync(steps.Select(s => s.Reverse()).ToArray(), redo ? "重做" : "撤销", redo);
    });

    private async Task ApplyPlanAsync(BrowserTools.Step[] plan, string label, bool? redo = null)
    {
        if (plan.Length == 0) { Status.Text = "没有需要更改的项目。"; return; }
        var preview = new ListView { Height = 260, SelectionMode = ListViewSelectionMode.None,
            ItemsSource = plan.Select(m => Path.GetFileName(m.From) + "  →  " + m.To).ToArray() };
        if (!await AskAsync($"{label} · {plan.Length} 项", Stack(Note("目标已存在时整批停止。"), preview), "应用")) return;
        var service = App.Current.FileService;
        var protectedPaths = ProtectedPaths();
        _owner.SetBusy(true);
        try
        {
            await _owner.RunJobAsync(label, (_, token) => Task.Run(() =>
                BrowserTools.ApplyAsync(service, plan, protectedPaths, token), token));
            if (redo == null) _owner.Redo.Clear();
            else (redo.Value ? _owner.Redo : _owner.Undo).Pop();
            _owner.Remember(plan, redo != false);
        }
        finally
        {
            _owner.SetBusy(false);
            _owner.RefreshFolders(plan.SelectMany(m => new[] { Path.GetDirectoryName(m.From)!, Path.GetDirectoryName(m.To)! })
                .Distinct(StringComparer.OrdinalIgnoreCase).ToArray());
        }
    }

    private async Task OrganizeAsync()
    {
        if (Location is not { InArchive: false } loc || _peer?.Location is not { InArchive: false } dest ||
            loc.PathOnDisk.Equals(dest.PathOnDisk, StringComparison.OrdinalIgnoreCase))
            throw new IOException("请先在另一栏打开不同的目标目录。");
        await _owner.StateReady;
        var rules = _owner.Section("rules");
        var saved = rules[loc.PathOnDisk] as System.Text.Json.Nodes.JsonObject;
        var pattern = new TextBox { Header = "文件名规则", Text = saved?["mask"]?.GetValue<string>() ?? "*.txt" };
        var size = new TextBox { Header = "最小大小（KiB）", Text = saved?["size"]?.GetValue<string>() ?? "0" };
        var days = new TextBox { Header = "至少多少天未修改", Text = saved?["days"]?.GetValue<string>() ?? "0" };
        if (!await AskAsync("按规则整理", Stack(Note($"匹配当前目录的文件并移动到 {dest.PathOnDisk}。规则仅手动执行。"), pattern, size, days), "保存规则并预览")) return;
        if (!int.TryParse(size.Text, out int minimum) || minimum < 0 || !int.TryParse(days.Text, out int age) || age is < 0 or > 365000 ||
            string.IsNullOrWhiteSpace(pattern.Text)) throw new IOException("请输入名称规则和有效的非负整数。");
        string mask = pattern.Text;
        rules[loc.PathOnDisk] = new System.Text.Json.Nodes.JsonObject { ["mask"] = mask, ["size"] = size.Text, ["days"] = days.Text };
        await _owner.SaveStateAsync();
        var rows = _entries;
        var cutoff = DateTime.Now.AddDays(-age);
        var plan = await Task.Run(() => rows.Where(r => !r.Folder && r.Size >= (long)minimum * 1024 && r.Modified <= cutoff &&
            System.IO.Enumeration.FileSystemName.MatchesSimpleExpression(mask, r.Name, true))
            .Select(r => BrowserTools.Step.Capture(Path.Combine(loc.PathOnDisk, r.Name), Path.Combine(dest.PathOnDisk, r.Name))).ToArray());
        await ApplyPlanAsync(plan, "按规则移动");
    }

    private async Task PasteFilesAsync(string[] files)
    {
        if (files.Length == 0) throw new IOException("没有可复制的项目。");
        if (Location is not { InArchive: false } loc) return;
        if (!await AskAsync("复制文件", Note($"{files.Length} 项 → {loc.PathOnDisk}\n{files[0]}"), "复制")) return;
        _owner.SetBusy(true);
        try
        {
            var service = App.Current.FileService;
            if (files.Any(service.TransferSessions.IsPathActive)) throw new IOException("项目正在传输。");
            await service.TransferItemsWithResultAsync(files, loc.PathOnDisk, false, useShellProgress: true, ownerWindowHandle: _owner.Handle);
        }
        finally { _owner.SetBusy(false); _owner.RefreshFolders(loc.PathOnDisk); }
    }

    private async Task DuplicateAsync() => await PasteFilesAsync(Selection());

    private async Task PasteAsync()
    {
        if (Location is not { InArchive: false } loc) return;
        var data = Clipboard.GetContent();
        if (data.Contains(StandardDataFormats.StorageItems))
        {
            await PasteFilesAsync((await data.GetStorageItemsAsync()).Select(f => f.Path).Where(Path.IsPathFullyQualified).ToArray());
            return;
        }
        bool image = data.Contains(StandardDataFormats.Bitmap);
        if (!image && !data.Contains(StandardDataFormats.Text)) throw new IOException("剪贴板中没有文件、图片或文字。");
        var name = new TextBox { Header = "文件名", Text = image ? "图片.png" : "文本.txt" };
        if (!await AskAsync("粘贴为新文件", name, "保存")) return;
        string path = FileBrowser.ChildPath(loc.PathOnDisk, name.Text);
        StoreVirtualizedPathPolicy.ThrowIfWriteBlockedDestination(path);
        if (image)
        {
            if (!path.EndsWith(".png", StringComparison.OrdinalIgnoreCase)) throw new IOException("图片请使用 .png 扩展名。");
            using var input = await (await data.GetBitmapAsync()).OpenReadAsync();
            var decoder = await Windows.Graphics.Imaging.BitmapDecoder.CreateAsync(input);
            if ((long)decoder.PixelWidth * decoder.PixelHeight > 32000000) throw new IOException("图片过大。");
            using var bitmap = await decoder.GetSoftwareBitmapAsync();
            using var file = new FileStream(path, FileMode.CreateNew, FileAccess.ReadWrite);
            using var stream = file.AsRandomAccessStream();
            var encoder = await Windows.Graphics.Imaging.BitmapEncoder.CreateAsync(Windows.Graphics.Imaging.BitmapEncoder.PngEncoderId, stream);
            encoder.SetSoftwareBitmap(bitmap);
            await encoder.FlushAsync();
        }
        else
        {
            string text = await data.GetTextAsync();
            await using var writer = new StreamWriter(new FileStream(path, FileMode.CreateNew));
            await writer.WriteAsync(text);
        }
        _owner.RefreshFolders(loc.PathOnDisk);
    }
}
