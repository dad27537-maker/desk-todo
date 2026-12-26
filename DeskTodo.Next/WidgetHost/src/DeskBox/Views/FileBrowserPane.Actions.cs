using DeskBox.Models;
using DeskBox.Services;
using DeskBox.Services.DragDrop;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Media;
using Windows.System;

namespace DeskBox.Views;

public sealed partial class FileBrowserPane
{
    private enum Change { Copy, Move, NewFolder, Rename, Delete }

    private async Task MapAsync()
    {
        if (Location is not { InArchive: false } loc) return;
        try { await App.Current.TryCreateFolderWidgetAsync(loc.PathOnDisk); }
        catch (Exception ex) { if (!_disposed) Status.Text = ex.Message; }
    }

    private async Task PreviewAsync()
    {
        if (Location is not { } loc || Rows.SelectedItem is not BrowserEntry row || _owner.Busy) return;
        var token = _lifetime.Token;
        var text = new TextBlock { Text = "正在加载…", TextWrapping = TextWrapping.Wrap, IsTextSelectionEnabled = true };
        var image = new Image { Stretch = Stretch.Uniform, MaxHeight = 400 };
        var panel = new StackPanel { Spacing = 8 };
        panel.Children.Add(new TextBlock { Text = $"{row.SizeLabel}    {row.DateLabel}", Opacity = 0.72 });
        panel.Children.Add(image);
        panel.Children.Add(text);
        var dialog = new ContentDialog
        {
            XamlRoot = XamlRoot, Title = row.Name, CloseButtonText = "关闭",
            Content = new ScrollViewer { Content = panel, MaxHeight = 480 }
        };
        dialog.PreviewKeyDown += (_, e) =>
        {
            if (e.Key != VirtualKey.Space) return;
            e.Handled = true;
            if (!e.KeyStatus.WasKeyDown) dialog.Hide();
        };
        using var preview = CancellationTokenSource.CreateLinkedTokenSource(token);
        dialog.Closed += (_, _) => preview.Cancel();
        try
        {
            var shown = dialog.ShowAsync();
            await FillPreviewAsync(loc, row, text, image, preview.Token);
            await shown;
        }
        catch (Exception ex) { if (!_disposed) Status.Text = ex.Message; }
    }

    private static async Task FillPreviewAsync(BrowserLocation loc, BrowserEntry row, TextBlock text,
        Image image, CancellationToken token)
    {
        try
        {
            string? snippet = null;
            if (row.Folder) snippet = loc.InArchive ? loc.Address + row.Name : Path.Combine(loc.PathOnDisk, row.Name);
            else if (loc.NativeArchive)
                snippet = "此格式可从更多菜单解压到另一栏后预览。";
            else if (loc.InArchive)
            {
                if (SearchDetailsPreviewLoader.IsTextOrDocumentSnippetCandidate(row.Name))
                    snippet = await Task.Run(() => FileBrowser.PreviewZipText(loc, row.Name, token), token);
            }
            else
            {
                var result = await SearchDetailsPreviewLoader.LoadAsync(new SearchResultItem
                {
                    Title = row.Name, DetailPath = Path.Combine(loc.PathOnDisk, row.Name), Kind = SearchResultKind.File
                }, token);
                if (token.IsCancellationRequested) return;
                image.Source = result.Image;
                snippet = result.TextSnippet;
            }
            if (!token.IsCancellationRequested)
                text.Text = snippet ?? (image.Source == null ? "此类型暂不支持内容预览。" : "");
        }
        catch (Exception ex) { if (!token.IsCancellationRequested) text.Text = ex.Message; }
    }

    private async Task ChangeAsync(Change action)
    {
        if (_owner.Busy || _loading || Location is not { } loc) return;
        if (loc.InArchive)
        {
            if (action is Change.Rename or Change.NewFolder or Change.Delete)
                await EditArchiveAsync(action == Change.Rename ? "rename" : action == Change.NewFolder ? "mkdir" : "remove");
            return;
        }
        if (action == Change.Rename && Rows.SelectedItems.Count > 1) { await BulkAsync(); return; }
        var selected = Rows.SelectedItems.Cast<BrowserEntry>().ToArray();
        if (action != Change.NewFolder && selected.Length == 0) return;
        string source = loc.PathOnDisk;
        string destination = source;
        bool transfer = action is Change.Copy or Change.Move;
        if (transfer)
        {
            if (_peer is not { _loading: false, Location: { InArchive: false } peer }) return;
            destination = peer.PathOnDisk;
            if (string.Equals(source, destination, StringComparison.OrdinalIgnoreCase))
            {
                Status.Text = "请先在另一栏选择不同的目标目录。";
                return;
            }
        }
        string verb = action switch
        {
            Change.NewFolder => "新建文件夹", Change.Rename => "重命名",
            Change.Copy => "复制", Change.Move => "移动", _ => "删除"
        };
        var input = new TextBox { Text = action == Change.Rename ? selected[0].Name : "新建文件夹" };
        var detail = new TextBlock { TextWrapping = TextWrapping.Wrap };
        bool naming = action is Change.NewFolder or Change.Rename;
        string subject = selected.Length == 1 ? selected[0].Name : $"所选 {selected.Length} 项";
        detail.Text = transfer ? $"{subject}\n从 {source}\n到 {destination}" :
            $"{subject}\n所在目录：{source}\n\n将请求系统移入回收站。部分驱动器可能永久删除文件。";
        var verify = new ComboBox { Header = "本地原生复制后校验", ItemsSource = new[] { "关闭", "大小和时间", "逐字节比对" }, SelectedIndex = 0 };
        var limit = new TextBox { Header = "限速（MiB/s，留空不限速）" };
        var dialog = new ContentDialog
        {
            XamlRoot = XamlRoot, Title = verb, PrimaryButtonText = verb, CloseButtonText = "取消",
            DefaultButton = action == Change.Delete ? ContentDialogButton.Close : ContentDialogButton.Primary,
            Content = naming ? input : action == Change.Copy ? Stack(detail, verify, limit, Note("网络、特殊介质和同名冲突交由系统处理，校验和限速仅适用于原生复制。")) : detail
        };
        if (naming) dialog.Opened += (_, _) => { input.Focus(FocusState.Programmatic); input.SelectAll(); };
        bool changed = false;
        try
        {
            if (await dialog.ShowAsync() != ContentDialogResult.Primary || _disposed) return;
            _owner.SetBusy(true);
            Status.Text = $"正在{verb}…";
            var paths = selected.Select(item => Path.Combine(source, item.Name)).ToArray();
            var files = App.Current.FileService;
            if (action != Change.NewFolder && paths.Any(files.TransferSessions.IsPathActive))
                throw new IOException("所选项目正在传输，请稍后再试。");
            string[] protectedPaths = ProtectedPaths();
            await Task.Run(() =>
            {
                if (!Directory.Exists(destination)) throw new DirectoryNotFoundException("目标目录已不可用。");
                if (action is Change.Delete or Change.Rename or Change.Move)
                    foreach (var path in paths.Where(Directory.Exists))
                        if (protectedPaths.Any(root => FileService.IsPathUnderDirectory(root, path) ||
                            FileService.IsPathUnderDirectoryResolved(root, path)))
                            throw new IOException("此目录包含桌面、格子、收纳或程序数据，请先检查映射和保存位置。");
            });
            if (_disposed) return;
            changed = true;
            switch (action)
            {
                case Change.NewFolder:
                    string folder = FileBrowser.ChildPath(source, input.Text);
                    await Task.Run(() =>
                    {
                        StoreVirtualizedPathPolicy.ThrowIfWriteBlockedDestination(folder);
                        if (Directory.Exists(folder)) throw new IOException("同名目录已存在。");
                        Directory.CreateDirectory(folder);
                    });
                    break;
                case Change.Rename:
                    string renamed = FileBrowser.ChildPath(source, input.Text);
                    var step = await Task.Run(() =>
                    {
                        try { return BrowserTools.Step.Capture(paths[0], renamed); }
                        catch (IOException) { return null; }
                    });
                    await Task.Run(() => files.RenameEntryAsync(paths[0], renamed));
                    if (step != null && step.From != step.To) { _owner.Remember([step]); _owner.Redo.Clear(); }
                    break;
                case Change.Delete:
                    await files.DeleteEntriesWithShellAsync(paths, recycle: true, ownerHandle: _owner.Handle);
                    break;
                case Change.Copy when await Task.Run(() => CanUseNativeCopy(source, destination, paths)):
                    var options = new RustyFiles.Options { Verify = verify.SelectedIndex };
                    if (limit.Text.Trim().Length > 0)
                    {
                        if (!int.TryParse(limit.Text, out int mb) || mb < 1) throw new IOException("限速应为正整数。");
                        options.Limit = (long)mb << 20;
                    }
                    using (files.TransferSessions.Begin(selected.Select(item => new FileTransferRegistration(
                        Path.Combine(source, item.Name), Path.Combine(destination, item.Name), item.Folder)), false))
                        await _owner.RunNativeAsync("RustyFiles 正在复制", ["copy", destination, .. paths], options);
                    break;
                default:
                    await files.TransferItemsWithResultAsync(paths, destination, action == Change.Move,
                        useShellProgress: true, ownerWindowHandle: _owner.Handle);
                    break;
            }
        }
        catch (OperationCanceledException) { }
        catch (Exception ex)
        {
            if (!_disposed)
            {
                Status.Text = $"{verb}未完成 · {ex.Message}";
                if (changed) await ShowFailureAsync(verb, ex);
            }
        }
        finally
        {
            if (!_disposed && _owner.Busy)
            {
                _owner.SetBusy(false);
                if (changed) _owner.RefreshFolders(source, destination);
            }
        }
    }
}
