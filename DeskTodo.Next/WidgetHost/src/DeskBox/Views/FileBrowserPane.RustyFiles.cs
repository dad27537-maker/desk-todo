using DeskBox.Services;
using DeskBox.Services.DragDrop;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Windows.System;

namespace DeskBox.Views;

public sealed partial class FileBrowserPane
{
    private static bool CanUseNativeCopy(string source, string destination, string[] paths)
    {
        StoreVirtualizedPathPolicy.ThrowIfWriteBlockedDestination(destination);
        static bool Local(string folder) => !folder.StartsWith(@"\\", StringComparison.Ordinal) &&
            new DriveInfo(Path.GetPathRoot(folder)!).DriveType == DriveType.Fixed;
        if (!Local(source) || !Local(destination)) return false;
        foreach (var path in paths)
        {
            if ((File.GetAttributes(path) & (FileAttributes.Offline | FileAttributes.ReparsePoint)) != 0 ||
                Path.Exists(Path.Combine(destination, Path.GetFileName(path)))) return false;
        }
        return true;
    }

    private string? _archivePassword;
    private static bool Editable(BrowserLocation location) => location.InArchive &&
        new[] { ".zip", ".7z", ".tar", ".tar.gz", ".tar.bz2", ".tar.zst", ".tar.xz", ".tgz", ".txz", ".tzst", ".tbz2" }
        .Any(ext => location.PathOnDisk.EndsWith(ext, StringComparison.OrdinalIgnoreCase));

    private async Task EditArchiveAsync(string action)
    {
        if (_owner.Busy || _loading || Location is not { } loc || !Editable(loc)) return;
        string archive = loc.PathOnDisk;
        var selected = Rows.SelectedItems.Cast<BrowserEntry>().ToArray();
        var files = Array.Empty<string>();
        if (action == "add")
        {
            if (_peer is not { _loading: false, Location: { InArchive: false } peer }) return;
            files = _peer.Rows.SelectedItems.Cast<BrowserEntry>().Select(r => Path.Combine(peer.PathOnDisk, r.Name)).ToArray();
            if (files.Length == 0) { Status.Text = "先在另一栏选择要添加的项目。"; return; }
        }
        if ((action == "remove" && selected.Length == 0) || (action == "rename" && selected.Length != 1)) return;
        string verb = action switch { "add" => "添加到压缩包", "mkdir" => "包内新建文件夹", "rename" => "包内重命名", _ => "从压缩包删除" };
        var password = new PasswordBox { Header = "密码（加密包必填）", Password = _archivePassword ?? "" };
        var name = new TextBox { Header = "名称", Text = action == "rename" ? selected[0].Name : "新建文件夹" };
        var panel = Stack(Note(loc.Address));
        if (action is "mkdir" or "rename") panel.Children.Add(name);
        else panel.Children.Add(Note(action == "remove" ?
            $"将永久移除所选 {selected.Length} 项及其内容，不能撤销。\n{selected[0].Name}" :
            $"从另一栏添加 {files.Length} 项，重名时保留两份。\n{files[0]}"));
        panel.Children.Add(password);
        await GuardAsync(verb, async () =>
        {
            if (!await AskAsync(verb, panel, "确认")) return;
            if (action is "mkdir" or "rename") FileBrowser.ChildPath(Path.GetDirectoryName(archive)!, name.Text);
            string[] args = action switch
            {
                "mkdir" => [action, archive, loc.Prefix!, name.Text],
                "rename" => [action, archive, loc.Prefix + selected[0].Name, name.Text],
                "add" => [action, archive, loc.Prefix!, .. files],
                _ => [action, archive, .. selected.Select(r => loc.Prefix + r.Name)]
            };
            var registry = App.Current.FileService.TransferSessions;
            if (registry.IsPathActive(archive) || files.Any(registry.IsPathActive))
                throw new IOException("压缩包或来源正在传输。");
            StoreVirtualizedPathPolicy.ThrowIfWriteBlockedDestination(archive);
            _owner.SetBusy(true);
            try
            {
                using var lease = registry.Begin(files.DefaultIfEmpty(archive).Select(f => new FileTransferRegistration(f, archive)), false);
                await _owner.RunNativeAsync(verb, args, new() { Password = password.Password });
                _archivePassword = password.Password;
                if (!_disposed) _owner.RefreshArchive(archive);
            }
            finally { _owner.SetBusy(false); }
        });
    }

    private async Task ShowFailureAsync(string verb, Exception ex)
    {
        if (_disposed) return;
        try
        {
            await new ContentDialog { XamlRoot = XamlRoot, Title = $"{verb}未完成",
                Content = ex.Message, CloseButtonText = "确定" }.ShowAsync();
        }
        catch (Exception dialogError) { App.Log($"File operation: {ex.Message}; {dialogError.Message}"); }
    }

    private async Task ArchiveAsync(string command)
    {
        if (_owner.Busy || _loading || Location is not { } loc) return;
        var selection = Rows.SelectedItems.Cast<BrowserEntry>().ToArray();
        bool extract = command == "extract";
        string verb = extract ? "解压" : "压缩";
        string folder = loc.PathOnDisk;
        string archive = loc.PathOnDisk;
        string baseName;
        if (extract)
        {
            if (_peer is not { _loading: false, Location: { InArchive: false } peer }) return;
            folder = peer.PathOnDisk;
            if (!loc.InArchive)
            {
                if (selection.Length != 1 || !selection[0].Archive) return;
                archive = Path.Combine(loc.PathOnDisk, selection[0].Name);
            }
            baseName = Path.GetFileNameWithoutExtension(archive);
        }
        else
        {
            if (loc.InArchive || selection.Length == 0) return;
            baseName = selection.Length == 1 ? Path.GetFileNameWithoutExtension(selection[0].Name) : "归档";
        }
        if (string.IsNullOrWhiteSpace(baseName)) baseName = "归档";
        var name = new TextBox { Text = baseName, Header = extract ? "新建解压目录" : $"压缩包名称（.{command}）" };
        var body = new StackPanel { Spacing = 10 };
        string what = extract && (!loc.InArchive || selection.Length == 0)
            ? $"整个压缩包 {Path.GetFileName(archive)}" : $"所选 {selection.Length} 项";
        body.Children.Add(new TextBlock { Text = $"{what}\n保存到 {folder}", TextWrapping = TextWrapping.Wrap });
        body.Children.Add(name);
        var password = new PasswordBox { Header = extract ? "密码（加密包必填）" : "加密密码（可选）", Password = _archivePassword ?? "" };
        if (extract || command is "zip" or "7z") body.Children.Add(password);
        var level = new Slider { Header = "压缩等级", Minimum = 0, Maximum = 6, Value = 4, StepFrequency = 1 };
        var volume = new TextBox { Header = "分卷大小（MiB，留空不分卷）" };
        if (!extract)
        {
            if (command != "tar") body.Children.Add(level);
            body.Children.Add(volume);
        }
        var dialog = new ContentDialog
        {
            XamlRoot = XamlRoot, Title = verb, Content = body, PrimaryButtonText = verb, CloseButtonText = "取消"
        };
        bool started = false;
        try
        {
            if (await dialog.ShowAsync() != ContentDialogResult.Primary || _disposed) return;
            var options = new RustyFiles.Options { Password = password.Password, Level = (int)level.Value };
            if (!string.IsNullOrWhiteSpace(volume.Text))
            {
                if (!int.TryParse(volume.Text, out int mb) || mb < 1) throw new IOException("分卷大小应为正整数。");
                options.Volume = (long)mb << 20;
            }
            var leaf = name.Text.Trim();
            if (leaf.Length == 0) throw new IOException("名称不能为空。");
            if (!extract && !leaf.EndsWith("." + command, StringComparison.OrdinalIgnoreCase)) leaf += "." + command;
            string target = FileBrowser.ChildPath(folder, leaf);
            StoreVirtualizedPathPolicy.ThrowIfWriteBlockedDestination(target);
            _owner.SetBusy(true);
            started = true;
            await Task.Run(() =>
            {
                if (!Directory.Exists(folder)) throw new DirectoryNotFoundException("目标目录已不可用。");
                if (Path.Exists(target)) throw new IOException("已有同名项目，请换一个名称。");
            });
            if (_disposed) return;
            var files = App.Current.FileService.TransferSessions;
            var paths = selection.Select(r => Path.Combine(loc.PathOnDisk, r.Name)).ToArray();
            if (extract ? files.IsPathActive(archive) : paths.Any(files.IsPathActive))
                throw new IOException("文件传输尚未结束。");
            string[] members = loc.InArchive ? selection.Select(r => loc.Prefix + r.Name).ToArray() : [];
            string[] args = extract ? ["extract", archive, target, .. members] : [command, target, .. paths];
            FileTransferRegistration[] entries = extract ? [new FileTransferRegistration(archive, target)] :
                selection.Select((row, i) => new FileTransferRegistration(paths[i], target, row.Folder)).ToArray();
            using var lease = files.Begin(entries, false);
            await _owner.RunNativeAsync("正在" + verb, args, options);
        }
        catch (OperationCanceledException) { }
        catch (Exception ex) { await ShowFailureAsync(verb, ex); }
        finally
        {
            if (started && !_disposed)
            {
                _owner.SetBusy(false);
                _owner.RefreshFolders(folder);
            }
        }
    }

    private async Task SearchDrivesAsync(string[]? roots = null)
    {
        if (_owner.Busy || _disposed) return;
        var term = new TextBox { PlaceholderText = "输入文件名，支持 * 和 ?", Text = Query.Text };
        var go = new Button { Content = "搜索" };
        var rebuild = new CheckBox { Content = "重新建立索引" };
        var status = new TextBlock { TextWrapping = TextWrapping.Wrap, Text =
            "首次搜索会逐盘建立本地文件名索引，可能需要几分钟。每个固定磁盘最多显示 200 项。双击结果可定位。" };
        var results = new ListView { Height = 260, SelectionMode = ListViewSelectionMode.Single,
            ItemTemplate = (DataTemplate)Resources["DriveHit"] };
        var controls = new Grid { ColumnSpacing = 8 };
        controls.ColumnDefinitions.Add(new ColumnDefinition());
        controls.ColumnDefinitions.Add(new ColumnDefinition { Width = GridLength.Auto });
        Grid.SetColumn(go, 1);
        controls.Children.Add(term);
        controls.Children.Add(go);
        var body = new StackPanel { Spacing = 8, Width = 450, Children = { controls, rebuild, status, results } };
        var dialog = new ContentDialog
        {
            XamlRoot = XamlRoot, Title = "全盘搜索", Content = body, PrimaryButtonText = "定位",
            IsPrimaryButtonEnabled = false, CloseButtonText = "关闭"
        };
        using var lifetime = CancellationTokenSource.CreateLinkedTokenSource(_lifetime.Token);
        CancellationTokenSource? running = null;
        string? target = null;
        results.SelectionChanged += (_, _) => dialog.IsPrimaryButtonEnabled = results.SelectedIndex >= 0;
        results.DoubleTapped += (_, _) =>
        {
            if (results.SelectedItem is DriveHit hit) { target = hit.Path; dialog.Hide(); }
        };
        async Task FindAsync()
        {
            if (running != null) { running.Cancel(); return; }
            string query = term.Text.Trim();
            if (query.Length == 0) { term.Focus(FocusState.Keyboard); return; }
            using var job = running = CancellationTokenSource.CreateLinkedTokenSource(lifetime.Token);
            var token = job.Token;
            bool force = rebuild.IsChecked == true;
            rebuild.IsChecked = false;
            go.Content = "停止";
            results.Items.Clear();
            long count = 0;
            var errors = new List<string>();
            void Report(RustyFiles.DriveMatches batch)
            {
                if (token.IsCancellationRequested || running != job) return;
                if (batch.Phase == "loading")
                {
                    status.Text = $"正在读取 {batch.Root} 的索引…  已找到 {results.Items.Count} 项";
                    return;
                }
                if (batch.Error != null) errors.Add(batch.Root + " " + batch.Error);
                count += batch.Count;
                foreach (string path in batch.Paths) results.Items.Add(new DriveHit(path));
            }
            try
            {
                await RustyFiles.SearchAsync(query, force, token, Report, roots);
                if (!token.IsCancellationRequested)
                    status.Text = $"已索引 {count:N0} 项 · 显示 {results.Items.Count} 项" +
                        (errors.Count == 0 ? "" : "\n" + string.Join("\n", errors));
            }
            catch (OperationCanceledException) { if (!lifetime.IsCancellationRequested) status.Text = "已停止搜索"; }
            catch (Exception ex) { if (!lifetime.IsCancellationRequested) status.Text = ex.Message; }
            finally
            {
                running = null;
                if (!lifetime.IsCancellationRequested) go.Content = "搜索";
            }
        }
        go.Click += (_, _) => _ = FindAsync();
        term.KeyDown += (_, e) => { if (e.Key == VirtualKey.Enter) { e.Handled = true; _ = FindAsync(); } };
        dialog.Opened += (_, _) => term.Focus(FocusState.Keyboard);
        try
        {
            if (await dialog.ShowAsync() == ContentDialogResult.Primary && results.SelectedItem is DriveHit item)
                target = item.Path;
            lifetime.Cancel();
            if (target != null) await LocateAsync(target);
        }
        catch (Exception ex) { if (!_disposed) Status.Text = ex.Message; }
        finally { lifetime.Cancel(); }
    }
}
