using DeskBox.Services;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Media.Imaging;
using Windows.ApplicationModel.DataTransfer;
using Windows.Storage.FileProperties;

namespace DeskBox.Views;

public sealed partial class FileBrowserPane
{
    private static readonly SemaphoreSlim ThumbnailSlots = new(2);
    private CancellationTokenSource? _inline;
    private DataTemplate? _detail;
    private bool _tiles;

    private void ConfigureView()
    {
        _detail = Rows.ItemTemplate;
        ByGit.Click += (_, _) => Sort(3);
        Rows.SelectionChanged += (_, _) => { UpdateInlinePreview(); UpdateColumn(); };
        Rows.AllowDrop = true;
        Rows.DragOver += (_, e) =>
        {
            if (Location is { InArchive: false } && !_loading && !_owner.Busy &&
                e.DataView.Contains(StandardDataFormats.StorageItems))
            {
                e.AcceptedOperation = DataPackageOperation.Copy;
                e.Handled = true;
            }
        };
        Rows.Drop += async (_, e) =>
        {
            if (Location is not { InArchive: false } loc || !e.DataView.Contains(StandardDataFormats.StorageItems)) return;
            var deferral = e.GetDeferral();
            e.Handled = true;
            try
            {
                var paths = (await e.DataView.GetStorageItemsAsync()).Select(f => f.Path).Where(Path.IsPathFullyQualified).ToArray();
                if (loc == Location && paths.Length > 0)
                    await GuardAsync("拖放复制", () => PasteFilesAsync(paths));
            }
            catch (Exception ex) { if (!_disposed) Status.Text = ex.Message; }
            finally { deferral.Complete(); }
        };
    }

    private void ChildRowClicked(object sender, ItemClickEventArgs e)
    {
        if (_disposed || _loading || _owner.Busy || _childLocation is not { } child || e.ClickedItem is not BrowserEntry row) return;
        if (child.InArchive)
        {
            if (row.Folder) Navigate(child with { Prefix = child.Prefix + row.Name + "/" });
            else Navigate(child);
            return;
        }
        string path = Path.Combine(child.PathOnDisk, row.Name);
        if (row.Folder || row.Archive) Navigate(new(path, row.Archive ? "" : null));
        else _ = LocateAsync(path);
    }

    private void TogglePreviewStrip()
    {
        if (_disposed) return;
        var strip = PreviewStrip ?? (Grid)FindName(nameof(PreviewStrip));
        strip.Visibility = strip.Visibility == Visibility.Visible ? Visibility.Collapsed : Visibility.Visible;
        UpdateInlinePreview();
    }

    private string _view = "details";
    private BrowserLocation? _childLocation, _gitLocation;
    private CancellationTokenSource? _column;
    private Task SwitchViewAsync(bool tiles) => AdvancedViewAsync(tiles ? "tiles" : "details");

    private async Task ToggleGitAsync()
    {
        if (_gitLocation == Location && _gitLocation != null)
        {
            _gitLocation = null;
            await AdvancedViewAsync("details");
            return;
        }
        if (Location is not { InArchive: false } loc) return;
        if (!await AskAsync("显示 Git 状态列", Note("仅在信任的本地仓库启用。运行 Git for Windows 读取当前目录的变更，按 F5 更新，切换目录时停止。\n" + loc.PathOnDisk), "显示")) return;
        if (Location != loc) return;
        _gitLocation = loc;
        await AdvancedViewAsync("details");
        await LoadAsync(loc, refresh: true);
    }

    private void GitHeader(bool show)
    {
        ByGit.Visibility = show ? Visibility.Visible : Visibility.Collapsed;
        if (!show && _columns.Any(c => c.Column == 3))
        {
            _columns = [(0, false)];
            ByName.Content = "名称 ↑";
            ByDate.Content = "修改时间";
            BySize.Content = "大小";
        }
    }

    private Task AdvancedViewAsync(string mode)
    {
        if (_disposed) return Task.CompletedTask;
        bool filter = mode == "photos" || _view == "photos";
        _view = mode;
        _tiles = mode is "tiles" or "photos";
        if (mode != "details") _gitLocation = null;
        bool git = _gitLocation != null;
        GitHeader(git);
        bool details = mode == "details";
        ByDate.Visibility = BySize.Visibility = details ? Visibility.Visible : Visibility.Collapsed;
        ByName.Content = (mode switch
        {
            "columns" => "当前目录  ›  下一级",
            "photos" => "照片和文件夹",
            "list" => "列表",
            "tiles" => "图标",
            _ => "名称"
        }) + (_columns[0].Column == 0 ? (_columns[0].Descending ? " ↓" : " ↑") : "");
        Rows.ItemTemplate = mode switch
        {
            "tiles" => (DataTemplate)Resources["Tile"],
            "photos" => (DataTemplate)Resources["PhotoRow"],
            "columns" or "list" => (DataTemplate)Resources["ShortRow"],
            _ when git => (DataTemplate)Resources["GitRow"],
            _ => _detail
        };
        string panel = mode switch
        {
            "list" => "ListPanel", "photos" => "PhotoPanel", "tiles" => "TilePanel", _ => "DetailPanel"
        };
        ScrollViewer.SetHorizontalScrollMode(Rows, mode == "list" ? ScrollMode.Enabled : ScrollMode.Disabled);
        ScrollViewer.SetHorizontalScrollBarVisibility(Rows, mode == "list" ? ScrollBarVisibility.Auto : ScrollBarVisibility.Disabled);
        ScrollViewer.SetVerticalScrollMode(Rows, mode == "list" ? ScrollMode.Disabled : ScrollMode.Enabled);
        Rows.ItemsPanel = (ItemsPanelTemplate)Resources[panel];
        if (mode == "columns")
            (ChildRows ?? (ListView)FindName(nameof(ChildRows))).Visibility = Visibility.Visible;
        else if (ChildRows != null) ChildRows.Visibility = Visibility.Collapsed;
        UpdateColumn();
        return filter ? FilterAsync(false) : Task.CompletedTask;
    }

    private async void UpdateColumn()
    {
        if (ChildRows == null) return;
        _column?.Cancel();
        _childLocation = null;
        ChildRows.ItemsSource = null;
        if (_disposed || _view != "columns" || Location is not { } loc ||
            Rows.SelectedItems.Count != 1 || Rows.SelectedItem is not BrowserEntry { Folder: true } row) return;
        var child = loc.InArchive ? loc with { Prefix = loc.Prefix + row.Name + "/" } :
            new BrowserLocation(Path.Combine(loc.PathOnDisk, row.Name));
        using var request = _column = CancellationTokenSource.CreateLinkedTokenSource(_lifetime.Token);
        var token = request.Token;
        try
        {
            await Task.Delay(180, token);
            string? password = _archivePassword;
            var items = await Task.Run(async () =>
            {
                var entries = child.NativeArchive ? await RustyFiles.ListAsync(child, token, password) : FileBrowser.Read(child, token);
                return FileBrowser.Filter(entries, "", [(0, false)], token);
            }, token);
            if (token.IsCancellationRequested || _disposed || Location != loc) return;
            _childLocation = child;
            ChildRows.ItemsSource = items;
        }
        catch (OperationCanceledException) { }
        catch (Exception ex) { if (!_disposed && !token.IsCancellationRequested) Status.Text = ex.Message; }
        finally { if (_column == request) _column = null; }
    }

    private void TileUnloaded(object sender, RoutedEventArgs args)
    {
        var image = (Image)sender;
        (image.Tag as CancellationTokenSource)?.Cancel();
        image.Tag = null;
        image.Source = null;
    }

    private void TileLoaded(object sender, RoutedEventArgs args) => LoadTile((Image)sender);
    private void TileChanged(FrameworkElement sender, DataContextChangedEventArgs args)
    {
        if (sender.IsLoaded) LoadTile((Image)sender);
    }

    private async void LoadTile(Image image)
    {
        (image.Tag as CancellationTokenSource)?.Cancel();
        image.Source = null;
        var icon = (image.Parent as Grid)?.Children.OfType<FontIcon>().FirstOrDefault();
        if (icon != null) icon.Visibility = Visibility.Visible;
        if (_disposed || !_tiles || Location is not { InArchive: false } loc ||
            image.DataContext is not BrowserEntry { Folder: false } row ||
            Path.GetExtension(row.Name).ToLowerInvariant() is not (".jpg" or ".png" or ".jpeg" or ".bmp" or ".webp" or ".gif")) return;
        using var lifetime = CancellationTokenSource.CreateLinkedTokenSource(_lifetime.Token);
        image.Tag = lifetime;
        var token = lifetime.Token;
        try
        {
            await ThumbnailSlots.WaitAsync(token);
            try
            {
                string path = Path.Combine(loc.PathOnDisk, row.Name);
                if (await Task.Run(() => (File.GetAttributes(path) & (FileAttributes.Offline | FileAttributes.ReparsePoint)) != 0, token)) return;
                token.ThrowIfCancellationRequested();
                var file = await Windows.Storage.StorageFile.GetFileFromPathAsync(path);
                token.ThrowIfCancellationRequested();
                using var preview = await file.GetThumbnailAsync(ThumbnailMode.PicturesView, 112, ThumbnailOptions.UseCurrentScale);
                if (preview == null || token.IsCancellationRequested) return;
                var source = new BitmapImage { DecodePixelWidth = 112 };
                await source.SetSourceAsync(preview);
                if (token.IsCancellationRequested || !ReferenceEquals(image.DataContext, row) || Location != loc) return;
                image.Source = source;
                if (icon != null) icon.Visibility = Visibility.Collapsed;
            }
            finally { ThumbnailSlots.Release(); }
        }
        catch (Exception) { /* An unavailable thumbnail keeps the file type icon. */ }
        finally { if (ReferenceEquals(image.Tag, lifetime)) image.Tag = null; }
    }

    private async void UpdateInlinePreview()
    {
        if (_disposed || PreviewStrip == null) return;
        _inline?.Cancel();
        PreviewImage.Source = null;
        PreviewText.Text = "";
        if (PreviewStrip.Visibility != Visibility.Visible || Location is not { } loc) return;
        if (Rows.SelectedItems.Count != 1 || Rows.SelectedItem is not BrowserEntry row)
        {
            PreviewText.Text = "选择一个项目查看预览。";
            return;
        }
        using var lifetime = _inline = CancellationTokenSource.CreateLinkedTokenSource(_lifetime.Token);
        try
        {
            await Task.Delay(200, lifetime.Token);
            await FillPreviewAsync(loc, row, PreviewText, PreviewImage, lifetime.Token);
        }
        catch (OperationCanceledException) { }
        finally { if (_inline == lifetime) _inline = null; }
    }
}
