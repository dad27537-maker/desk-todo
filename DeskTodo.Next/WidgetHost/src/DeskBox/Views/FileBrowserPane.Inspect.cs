using DeskBox.Services;
using DeskBox.Services.DragDrop;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;

namespace DeskBox.Views;

public sealed partial class FileBrowserPane
{
    private async Task RunToolAsync(string label, Func<IProgress<int>, CancellationToken, Task> action)
    {
        if (_owner.Busy) throw new IOException("请先等待其他操作完成。");
        _owner.SetBusy(true);
        try { await _owner.RunJobAsync(label, (progress, token) => Task.Run(() => action(progress, token), token)); }
        finally { _owner.SetBusy(false); }
    }

    private Task CompareAsync() => GuardAsync("比较两栏", async () =>
    {
        if (Location is not { InArchive: false } a || _peer?.Location is not { InArchive: false } b) return;
        var content = new CheckBox { Content = "对大小和时间相同的文件逐字节比较" };
        if (!await AskAsync("比较两栏", Stack(Note($"当前栏：{a.Address}\n另一栏：{b.Address}\n只比较当前层，修改时间允许相差两秒。"), content), "比较")) return;
        bool full = content.IsChecked == true;
        Dictionary<string, string> diff = new();
        await RunToolAsync("正在比较", (_, token) =>
        {
            diff = BrowserTools.Compare(a.PathOnDisk, b.PathOnDisk, full, token);
            return Task.CompletedTask;
        });
        if (diff.Count == 0) { await ReportAsync("当前层未发现差异。"); return; }
        var list = new ListView { Height = 280, SelectionMode = ListViewSelectionMode.None,
            ItemsSource = diff.Select(pair => pair.Value + "    " + pair.Key).ToArray() };
        if (await AskAsync($"{diff.Count} 项差异", list, "选中当前栏的差异项") && Location == a)
        {
            Rows.SelectedItems.Clear();
            foreach (var row in Rows.Items.Cast<BrowserEntry>().Where(row => diff.ContainsKey(row.Name)))
                Rows.SelectedItems.Add(row);
        }
    });

    private async Task SelectTypeAsync()
    {
        if (Rows.ItemsSource is not BrowserEntry[] items || items.Length == 0) return;
        static string TypeKey(BrowserEntry r) => r.Folder ? "文件夹" :
            Path.GetExtension(r.Name) is { Length: > 0 } ext ? ext : "无扩展名";
        var groups = await Task.Run(() => items.GroupBy(TypeKey, StringComparer.OrdinalIgnoreCase)
            .Select(g => (Type: g.Key, Count: g.Count())).OrderByDescending(g => g.Count).ToArray());
        var list = new ListView { Height = 280, ItemsSource = groups.Select(g => $"{g.Type}    {g.Count:N0} 项").ToArray(),
            SelectedIndex = 0 };
        if (!await AskAsync("按类型分组", list, "选中这一组") || list.SelectedIndex < 0 || Rows.ItemsSource != items) return;
        var key = groups[list.SelectedIndex].Type;
        Rows.SelectedItems.Clear();
        for (int i = 0; i < items.Length;)
        {
            if (!TypeKey(items[i]).Equals(key, StringComparison.OrdinalIgnoreCase)) { i++; continue; }
            int start = i++;
            while (i < items.Length && TypeKey(items[i]).Equals(key, StringComparison.OrdinalIgnoreCase)) i++;
            Rows.SelectRange(new Microsoft.UI.Xaml.Data.ItemIndexRange(start, (uint)(i - start)));
        }
    }

    private Task AnalyzeAsync() => GuardAsync("空间分析", async () =>
    {
        if (Location is not { InArchive: false } loc) return;
        string root = Rows.SelectedItems.Count == 1 && Rows.SelectedItem is BrowserEntry { Folder: true } folder ?
            Path.Combine(loc.PathOnDisk, folder.Name) : loc.PathOnDisk;
        var duplicate = new CheckBox { Content = "按内容查重（会读取同大小文件）" };
        if (!await AskAsync("空间占用与重复文件", Stack(Note(root),
            Note("统计可读文件的逻辑大小，跳过系统、离线和链接项目。查重最多检查十万个非空文件。"), duplicate), "分析")) return;
        bool hashes = duplicate.IsChecked == true;
        BrowserTools.Analysis report = new();
        await RunToolAsync("正在分析", (_, token) =>
        {
            report = BrowserTools.Scan(root, hashes, token);
            return Task.CompletedTask;
        });
        string Size(long n) => n >= 1048576 ? $"{n / 1048576d:N1} MiB" : $"{n:N0} B";
        var panel = Stack(Note($"{report.Count:N0} 个文件 · {Size(report.Bytes)} · 读取异常 {report.Skipped} 项"));
        if (_disposed || Location != loc) return;
        var original = _entries;
        var measured = await Task.Run(() => original.Select(r =>
        {
            if (!r.Folder) return r;
            if (root == loc.PathOnDisk)
                return r.Measured(report.Sizes.TryGetValue(r.Name, out long bytes) ? bytes : null);
            return Path.Combine(loc.PathOnDisk, r.Name) == root ? r.Measured(report.Bytes) : r;
        }).ToList());
        if (_disposed || Location != loc || original != _entries) return;
        _entries = measured;
        await FilterAsync(false);
        if (_disposed || Location != loc) return;
        var largest = report.Sizes.OrderByDescending(p => p.Value).Take(30).ToArray();
        string Label(string key) => key.Length == 0 ? "（当前目录文件）" : key;
        var chart = new ListView { Height = 125, MinWidth = 340,
            ItemsSource = largest.Select(p => $"{Label(p.Key)}    {Size(p.Value)}").ToArray() };
        var dialog = new ContentDialog { XamlRoot = XamlRoot, Title = "占用最大的 30 项", Content = panel,
            CloseButtonText = "关闭", SecondaryButtonText = "打开目录", IsSecondaryButtonEnabled = false };
        chart.SelectionChanged += (_, _) => dialog.IsSecondaryButtonEnabled =
            chart.SelectedIndex >= 0 && largest[chart.SelectedIndex].Key.Length > 0;
        int blocks = largest.Count(p => p.Value > 0);
        if (blocks > 0)
        {
            var map = new Canvas { Width = 340, Height = 112, HorizontalAlignment = HorizontalAlignment.Left };
            void Place(int first, int count, double x, double y, double w, double h)
            {
                if (w < 3 || h < 3) return;
                if (count == 1)
                {
                    var pair = largest[first];
                    var button = new Button { Width = w - 2, Height = h - 2, MinWidth = 0, MinHeight = 0,
                        Padding = new Thickness(2), CornerRadius = new CornerRadius(3),
                        Content = new TextBlock { Text = Label(pair.Key), FontSize = 12, TextTrimming = TextTrimming.CharacterEllipsis } };
                    ToolTipService.SetToolTip(button, Label(pair.Key) + "    " + Size(pair.Value));
                    button.Click += (_, _) => { chart.SelectedIndex = first; chart.ScrollIntoView(chart.SelectedItem); };
                    Canvas.SetLeft(button, x);
                    Canvas.SetTop(button, y);
                    map.Children.Add(button);
                    return;
                }
                double total = 0, part = 0;
                for (int i = first; i < first + count; i++) total += largest[i].Value;
                int n = 0;
                do { part += largest[first + n++].Value; } while (n < count - 1 && part < total / 2);
                double fraction = part / total;
                if (w >= h)
                {
                    Place(first, n, x, y, w * fraction, h);
                    Place(first + n, count - n, x + w * fraction, y, w * (1 - fraction), h);
                }
                else
                {
                    Place(first, n, x, y, w, h * fraction);
                    Place(first + n, count - n, x, y + h * fraction, w, h * (1 - fraction));
                }
            }
            Place(0, blocks, 0, 0, map.Width, map.Height);
            panel.Children.Add(map);
        }
        panel.Children.Add(chart);
        ListView? duplicates = null;
        if (hashes)
        {
            panel.Children.Add(Note($"相同内容 {report.Duplicates.Count} 对" + (report.Limited ? "（已达上限）" : "")));
            if (report.Duplicates.Count > 0)
            {
                duplicates = new ListView { Height = 100, ItemsSource = report.Duplicates, SelectedIndex = 0 };
                panel.Children.Add(duplicates);
                dialog.PrimaryButtonText = "定位第二个文件";
            }
        }
        var choice = await dialog.ShowAsync();
        if (_disposed) return;
        if (choice == ContentDialogResult.Primary && duplicates?.SelectedItem is string hit)
            await LocateAsync(hit.Split('\n')[1]);
        if (choice == ContentDialogResult.Secondary && chart.SelectedIndex >= 0)
            Navigate(new BrowserLocation(Path.Combine(root, largest[chart.SelectedIndex].Key)));
    });

    private Task ConvertAsync() => GuardAsync("转换格式", async () =>
    {
        var paths = Selection();
        if (paths.Length == 0 || Location is not { InArchive: false } loc) return;
        if (Rows.SelectedItems.Cast<BrowserEntry>().Any(r => r.Folder)) throw new IOException("请选择普通文件。");
        bool archives = paths.All(FileBrowser.IsArchive);
        var formats = new ComboBox { Header = "目标格式", SelectedIndex = -1, HorizontalAlignment = HorizontalAlignment.Stretch };
        formats.ItemsSource = archives ? new[] { "zip", "7z", "tar.zst" } :
            "png jpg webp avif jxl bmp tif gif ico qoi md html txt csv tsv xlsx ods json mp3 m4a flac wav mp4 hevc av1 pdf docx".Split(' ');
        formats.SelectedIndex = 0;
        var quality = new Slider { Header = "图像 / 视频质量", Minimum = 1, Maximum = 100, Value = 90 };
        var max = new TextBox { Header = "图像最大边长（像素，可选）" };
        var panel = Stack(Note($"转换 {paths.Length} 项，新文件保存在原目录。"), formats);
        if (!archives) { panel.Children.Add(quality); panel.Children.Add(max); panel.Children.Add(Note("取消时会先完成当前文件或 PDF 合并任务。")); }
        if (!await AskAsync("转换格式", panel, "转换") || formats.SelectedItem is not string format) return;
        StoreVirtualizedPathPolicy.ThrowIfWriteBlockedDestination(loc.PathOnDisk);
        var registry = App.Current.FileService.TransferSessions;
        if (paths.Any(registry.IsPathActive)) throw new IOException("所选文件正在传输。");
        List<string> options = ["--quality", ((int)quality.Value).ToString()];
        if (!string.IsNullOrWhiteSpace(max.Text))
        {
            if (!int.TryParse(max.Text, out int px) || px < 1) throw new IOException("最大边长应为正整数。");
            options.AddRange(new[] { "--max", px.ToString() });
        }
        using var lease = registry.Begin(paths.Select(p => new FileTransferRegistration(p, p)), false);
        try
        {
            await RunToolAsync("正在转换", async (progress, token) =>
            {
                if (!archives && format == "pdf") await RustyFiles.ConvertAsync(paths, format, options.ToArray(), token);
                else for (int i = 0; i < paths.Length; i++)
                {
                    token.ThrowIfCancellationRequested();
                    if (archives) await RustyFiles.OperateAsync(["convert", paths[i], format], progress, token);
                    else await RustyFiles.ConvertAsync([paths[i]], format, options.ToArray(), token);
                    progress.Report((i + 1) * 100 / paths.Length);
                }
            });
        }
        finally { _owner.RefreshFolders(loc.PathOnDisk); }
    });

    private async Task ToggleFavoriteAsync()
    {
        if (Location is not { InArchive: false } loc) return;
        await _owner.StateReady;
        var favorites = _owner.Section("favorites");
        bool removed = favorites.Remove(loc.PathOnDisk);
        if (!removed) favorites[loc.PathOnDisk] = loc.Title;
        await _owner.SaveStateAsync();
        Status.Text = removed ? "已取消收藏" : "已收藏当前目录";
    }

    private async Task TagAsync()
    {
        var selection = Selection();
        if (selection.Length == 0) throw new IOException("请先选中项目。");
        await _owner.StateReady;
        var tags = _owner.Section("tags");
        var name = new TextBox { Header = "标签（留空移除）", MaxLength = 50, Text = tags[selection[0]]?.GetValue<string>() ?? "" };
        if (!await AskAsync($"标记 {selection.Length} 项", name, "保存")) return;
        foreach (string path in selection)
            if (string.IsNullOrWhiteSpace(name.Text)) tags.Remove(path);
            else tags[path] = name.Text.Trim();
        await _owner.SaveStateAsync();
        Status.Text = $"已更新 {selection.Length} 项";
    }

    private async Task BrowseLibraryAsync()
    {
        await _owner.StateReady;
        var items = _owner.Section("favorites").Select(p => (p.Key, Label: "★ " + p.Value, Folder: true))
            .Concat(_owner.Section("tags").Select(p => (p.Key, Label: "◆ " + p.Value, Folder: false)))
            .OrderBy(p => p.Label).ToArray();
        if (items.Length == 0) { Status.Text = "还没有收藏或标签。"; return; }
        var list = new ListView { ItemsSource = items.Select(p => p.Label + "    " + p.Key).ToArray(), Height = 260, SelectedIndex = 0 };
        var dialog = new ContentDialog { Title = "收藏和标签", XamlRoot = XamlRoot, Content = list,
            PrimaryButtonText = "打开", SecondaryButtonText = "移除记录", CloseButtonText = "取消" };
        var result = await dialog.ShowAsync();
        if (result == ContentDialogResult.None || list.SelectedIndex < 0 || _disposed) return;
        var item = items[list.SelectedIndex];
        if (result == ContentDialogResult.Secondary)
        {
            _owner.Section(item.Folder ? "favorites" : "tags").Remove(item.Key);
            await _owner.SaveStateAsync();
        }
        else if (item.Folder) NavigateAddress(item.Key);
        else await LocateAsync(item.Key);
    }

    private async Task LocateAsync(string path)
    {
        if (Path.GetDirectoryName(path) is not string parent || _disposed) return;
        await LoadAsync(new BrowserLocation(parent));
        if (_disposed || Location?.PathOnDisk != parent) return;
        var match = _entries.Find(r => r.Name.Equals(Path.GetFileName(path), StringComparison.OrdinalIgnoreCase));
        if (match == null) { Status.Text = "此项目已移动或不可见。"; return; }
        Rows.SelectedItem = match;
        Rows.ScrollIntoView(match);
    }

    private async Task DownloadAsync()
    {
        if (Location is not { InArchive: false } loc) return;
        var url = new TextBox { Header = "HTTPS 链接，每行一个", AcceptsReturn = true, Height = 104 };
        var name = new TextBox { Header = "单个下载可改名，留空沿用网址中的文件名" };
        if (!await AskAsync("下载队列", Stack(url, name, Note(loc.PathOnDisk),
            Note("按顺序保存，不覆盖已有文件。中断时自动重试，若服务器支持并能核对版本则续传。")), "开始")) return;
        var links = url.Text.Split('\n', StringSplitOptions.TrimEntries | StringSplitOptions.RemoveEmptyEntries);
        if (links.Length is < 1 or > 100 || links.Length > 1 && name.Text.Trim().Length != 0)
            throw new IOException("请填写 1 至 100 个链接。批量下载请将文件名留空。");
        var jobs = new List<(Uri Uri, string Path)>();
        var seen = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
        foreach (string link in links)
        {
            if (!Uri.TryCreate(link, UriKind.Absolute, out var uri) || uri.Scheme != "https" || uri.UserInfo.Length != 0)
                throw new IOException("请输入不带账号密码的 HTTPS 地址。");
            var file = name.Text.Trim();
            if (file.Length == 0) file = Uri.UnescapeDataString(uri.Segments[^1]);
            string path = FileBrowser.ChildPath(loc.PathOnDisk, file);
            StoreVirtualizedPathPolicy.ThrowIfWriteBlockedDestination(path);
            if (!seen.Add(path)) throw new IOException("队列中存在同名文件，请分开下载或改名。");
            jobs.Add((uri, path));
        }

        using var cancel = CancellationTokenSource.CreateLinkedTokenSource(_lifetime.Token);
        var token = cancel.Token;
        var pause = new Button { Content = "暂停" };
        var status = Note("");
        var details = new ListView { Height = 180 };
        var dialog = new ContentDialog { Title = "正在下载", XamlRoot = XamlRoot,
            Content = Stack(status, pause, details), CloseButtonText = "取消剩余任务" };
        TaskCompletionSource? gate = null;
        Task WaitForResume() => Volatile.Read(ref gate)?.Task ?? Task.CompletedTask;
        pause.Click += (_, _) =>
        {
            if (gate == null)
            {
                Volatile.Write(ref gate, new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously));
                pause.Content = "继续";
            }
            else
            {
                Interlocked.Exchange(ref gate, null)?.TrySetResult();
                pause.Content = "暂停";
            }
        };
        bool closed = false;
        int saved = 0;
        dialog.Closing += (_, _) => { closed = true; cancel.Cancel(); };
        _owner.SetBusy(true);
        try
        {
            var visible = dialog.ShowAsync();
            try
            {
                foreach (var job in jobs)
                {
                    await WaitForResume().WaitAsync(token);
                    token.ThrowIfCancellationRequested();
                    int index = details.Items.Count;
                    string file = Path.GetFileName(job.Path);
                    string title = $"{index + 1}/{jobs.Count}   {file}";
                    status.Text = title;
                    var progress = new Progress<string>(text =>
                    {
                        if (!closed && !_disposed && details.Items.Count == index) status.Text = title + "   " + text;
                    });
                    try
                    {
                        await Task.Run(() => BrowserDownload.SaveAsync(job.Uri, job.Path, WaitForResume, progress, token), token);
                        saved++;
                        if (!closed) details.Items.Add("已保存   " + file);
                    }
                    catch (OperationCanceledException) when (token.IsCancellationRequested) { break; }
                    catch (Exception ex) { if (!closed) details.Items.Add(file + "   " + ex.Message); }
                }
                if (!closed && !_disposed)
                {
                    dialog.Title = $"下载结束 · 已保存 {saved}/{jobs.Count}";
                    status.Text = loc.PathOnDisk;
                    pause.Visibility = Visibility.Collapsed;
                    dialog.CloseButtonText = "关闭";
                }
            }
            catch (OperationCanceledException) when (token.IsCancellationRequested) { }
            finally { if (!closed && token.IsCancellationRequested) dialog.Hide(); }
            await visible;
        }
        finally
        {
            _owner.SetBusy(false);
            if (!_disposed && saved != 0) _owner.RefreshFolders(loc.PathOnDisk);
        }
    }
}
