using DeskBox.Models;
using DeskBox.Platform;
using DeskBox.Services;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Input;
using Windows.System;

namespace DeskBox.Views;

public sealed partial class FileBrowserPane : UserControl, IDisposable
{
    private readonly FileBrowserWindow _owner;
    private FileBrowserPane? _peer;
    private readonly Stack<BrowserLocation> _back = new(), _forward = new();
    private readonly CancellationTokenSource _lifetime = new();
    private CancellationTokenSource? _read, _filter;
    private List<BrowserEntry> _entries = [];
    private (int Column, bool Descending)[] _columns = [(0, false)];
    private bool _loading, _disposed;
    internal BrowserLocation? Location { get; private set; }
    internal Action<BrowserLocation>? LocationChanged { get; set; }

    internal FileBrowserPane(FileBrowserWindow owner)
    {
        _owner = owner;
        InitializeComponent();
        Back.Click += (_, _) => History(-1);
        Forward.Click += (_, _) => History(1);
        Up.Click += (_, _) => GoUp();
        Refresh.Click += (_, _) => Reload();
        Places.Click += (_, _) => ShowPlaces();
        Address.KeyDown += (_, e) =>
        {
            if (e.Key == VirtualKey.Enter)
            {
                e.Handled = true;
                _ = LoadAsync(null, Address.Text);
            }
            else if (e.Key == VirtualKey.Escape) Address.Text = Location?.Address ?? "";
        };
        Query.TextChanged += (_, _) => { if (!_loading) _ = FilterAsync(true); };
        foreach (var header in new[] { ByName, ByDate, BySize })
            ToolTipService.SetToolTip(header, "单击排序，按 Shift 单击追加排序列或切换该列方向");
        ByName.Click += (_, _) => Sort(0);
        ByDate.Click += (_, _) => Sort(1);
        BySize.Click += (_, _) => Sort(2);
        Rows.SelectionChanged += (_, _) => UpdateCommands();
        Rows.DoubleTapped += (_, e) =>
        {
            for (var node = e.OriginalSource as DependencyObject; node != null && node != Rows;
                node = Microsoft.UI.Xaml.Media.VisualTreeHelper.GetParent(node))
                if (node is ListViewItem) { Open(); break; }
        };
        PreviewKeyDown += OnKey;
        Peek.Click += (_, _) => _ = PreviewAsync();
        DriveSearch.Click += (_, _) => _ = SearchDrivesAsync();
        MoreMenu.Opening += PrepareTools;
        ConfigureView();
        Extract.Click += (_, _) => _ = ArchiveAsync("extract");
        MakeZip.Click += (_, _) => _ = ArchiveAsync("zip");
        Make7z.Click += (_, _) => _ = ArchiveAsync("7z");
        OpenTab.Click += (_, _) => Open(true);
        Explorer.Click += (_, _) => ShellLaunchService.FireAndForgetOpenPath(Location?.PathOnDisk, owner.Handle);
        Map.Click += (_, _) => _ = MapAsync();
        Copy.Click += (_, _) => _ = ChangeAsync(Change.Copy);
        Move.Click += (_, _) => _ = ChangeAsync(Change.Move);
        Rename.Click += (_, _) => _ = ChangeAsync(Change.Rename);
        NewFolder.Click += (_, _) => _ = ChangeAsync(Change.NewFolder);
        Delete.Click += (_, _) => _ = ChangeAsync(Change.Delete);
        UpdateCommands();
    }

    private void PrepareTools(object? sender, object args)
    {
        MoreMenu.Opening -= PrepareTools;
        if (!_disposed) ConfigureTools();
    }

    internal void SetPeer(FileBrowserPane? peer)
    {
        _peer = peer;
        Copy.Visibility = Move.Visibility = peer == null ? Visibility.Collapsed : Visibility.Visible;
        UpdateCommands();
    }

    private void UpdateCommands()
    {
        if (_disposed) return;
        bool ready = !_loading && Location != null;
        bool disk = ready && !Location!.InArchive;
        int count = Rows.SelectedItems.Count;
        bool single = ready && count == 1;
        Back.IsEnabled = _back.Count > 0;
        Forward.IsEnabled = _forward.Count > 0;
        Up.IsEnabled = Location?.Parent() != null;
        Refresh.IsEnabled = Explorer.IsEnabled = Location != null;
        Map.IsEnabled = disk;
        OpenTab.IsEnabled = single && Rows.SelectedItem is BrowserEntry row && (row.Folder || disk && row.Archive);
        bool editing = ready && Editable(Location!);
        Compare.IsEnabled = disk && _peer is { _loading: false, Location.InArchive: false };
        Analyze.IsEnabled = disk;
        NetworkTools.IsEnabled = Tools.IsEnabled = Library.IsEnabled = disk;
        ConvertFile.IsEnabled = disk && count > 0 && (!single || Rows.SelectedItem is BrowserEntry { Folder: false });
        Compress.IsEnabled = disk && count > 0;
        Append.IsEnabled = editing && _peer is { _loading: false, Location.InArchive: false };
        NewFolder.IsEnabled = disk || editing;
        Extract.IsEnabled = ready && _peer is { _loading: false, Location.InArchive: false } &&
            (Location!.InArchive || single && Rows.SelectedItem is BrowserEntry { Archive: true });
        Peek.IsEnabled = single;
        Rename.IsEnabled = editing && single || disk && count > 0;
        Delete.IsEnabled = (disk || editing) && count > 0;
        Copy.IsEnabled = Move.IsEnabled = disk && count > 0 && _peer is { _loading: false, Location.InArchive: false };
        if (ready) Status.Text = $"{Rows.Items.Count:N0} 项" + (count > 0 ? $"    已选 {count} 项" : "") +
            (Location!.InArchive ? (editing ? "    压缩包 · 可编辑" : "    压缩包 · 只读") : "    空格预览");
    }

    private void OnKey(object sender, KeyRoutedEventArgs e)
    {
        if (_owner.Busy || e.KeyStatus.WasKeyDown) return;
        bool ctrl = Win32Helper.GetKeyState((int)VirtualKey.Control) < 0;
        bool alt = Win32Helper.GetKeyState((int)VirtualKey.Menu) < 0;
        if (ctrl && e.Key is VirtualKey.L or VirtualKey.F)
        {
            var box = e.Key == VirtualKey.L ? Address : Query;
            box.Focus(FocusState.Keyboard);
            box.SelectAll();
        }
        else if (alt && e.Key == VirtualKey.Left) History(-1);
        else if (alt && e.Key == VirtualKey.Right) History(1);
        else if (ctrl && e.Key == VirtualKey.Number6 && Win32Helper.GetKeyState((int)VirtualKey.Shift) < 0)
            _ = AdvancedViewAsync("photos");
        else if (e.Key == VirtualKey.F5) Reload();
        else if (e.Key == VirtualKey.F3) _ = SearchDrivesAsync();
        else if (Address.FocusState != FocusState.Unfocused || Query.FocusState != FocusState.Unfocused) return;
        else if (e.Key == VirtualKey.GoBack || e.Key == VirtualKey.Back) GoUp();
        else if (e.Key == VirtualKey.Enter && Rows.SelectedItems.Count == 1 && e.OriginalSource is not Button) Open(ctrl);
        else if (e.Key == VirtualKey.Space && !ctrl && Location is { InArchive: false } &&
            e.OriginalSource is not Button && (Rows.SelectedItems.Count == 2 ||
                App.Current.FileDesktop.Active.HasFlag(BrowserDesktop.Features.DirectLook) &&
                Rows.SelectedItem is BrowserEntry { Folder: false }))
            _ = GuardAsync("DirectLook", DirectLookAsync);
        else if (e.Key == VirtualKey.Space && !ctrl && Peek.IsEnabled && e.OriginalSource is not Button) _ = PreviewAsync();
        else if (ctrl && e.Key is VirtualKey.Z or VirtualKey.Y) _ = HistoryAsync(e.Key == VirtualKey.Y);
        else if (e.Key == VirtualKey.F2 && Win32Helper.GetKeyState((int)VirtualKey.Shift) < 0) _ = CompareAsync();
        else if (e.Key == VirtualKey.F2 && Rename.IsEnabled) _ = ChangeAsync(Change.Rename);
        else if (e.Key == VirtualKey.Delete && Delete.IsEnabled) _ = ChangeAsync(Change.Delete);
        else return;
        e.Handled = true;
    }

    private void ShowPlaces()
    {
        var flyout = new MenuFlyout();
        void Add(string label, string path, string glyph)
        {
            if (string.IsNullOrWhiteSpace(path)) return;
            var item = new MenuFlyoutItem { Text = label, Icon = new FontIcon { Glyph = glyph } };
            ToolTipService.SetToolTip(item, path);
            item.Click += (_, _) => Navigate(new BrowserLocation(Path.TrimEndingDirectorySeparator(path)));
            flyout.Items.Add(item);
        }
        foreach (var pin in _owner.Section("favorites")) Add("★ " + pin.Value, pin.Key, "\uE734");
        Add("桌面", FileBrowserWindow.Desktop().PathOnDisk, "\uE770");
        Add("收纳目录", FileBrowserWindow.Storage, "\uE8B7");
        Add("个人文件夹", Environment.GetFolderPath(Environment.SpecialFolder.UserProfile), "\uE77B");
        Add("文档", Environment.GetFolderPath(Environment.SpecialFolder.MyDocuments), "\uE8A5");
        Add("图片", Environment.GetFolderPath(Environment.SpecialFolder.MyPictures), "\uE91B");
        Add("视频", Environment.GetFolderPath(Environment.SpecialFolder.MyVideos), "\uE714");
        Add("音乐", Environment.GetFolderPath(Environment.SpecialFolder.MyMusic), "\uE8D6");
        var clouds = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
        foreach (string key in new[] { "OneDriveConsumer", "OneDriveCommercial", "OneDrive" })
            if (Environment.GetEnvironmentVariable(key) is { Length: > 0 } path && Path.IsPathFullyQualified(path) && clouds.Add(path))
                Add(Path.GetFileName(Path.TrimEndingDirectorySeparator(path)), path, "\uE753");
        var settings = App.Current.SettingsService.Settings;
        foreach (var w in settings.Widgets)
            if (w.WidgetKind == WidgetKind.File && !w.IsDisabled && !settings.DeletedWidgetIds.Contains(w.Id)
                && !string.IsNullOrEmpty(w.MappedFolderPath)) Add(w.Name, w.MappedFolderPath, "\uECA5");
        flyout.Items.Add(new MenuFlyoutSeparator());
        foreach (string drive in Environment.GetLogicalDrives()) Add(drive, drive, "\uEDA2");
        flyout.ShowAt(Places);
    }

    private void Open(bool tab = false)
    {
        if (_loading || Location is not { } loc || Rows.SelectedItems.Count != 1 || Rows.SelectedItem is not BrowserEntry row) return;
        if (_owner.Picking && !loc.InArchive && !row.Folder && !tab)
        {
            _owner.FinishPicker(Path.Combine(loc.PathOnDisk, row.Name));
            return;
        }
        if (row.Folder || !loc.InArchive && row.Archive)
        {
            var next = loc.InArchive ? loc with { Prefix = loc.Prefix + row.Name + "/" } :
                new BrowserLocation(Path.Combine(loc.PathOnDisk, row.Name), row.Archive ? "" : null);
            if (tab) _owner.AddTab(next);
            else Navigate(next);
        }
        else if (loc.InArchive) _ = PreviewAsync();
        else ShellLaunchService.FireAndForgetOpenPath(Path.Combine(loc.PathOnDisk, row.Name), _owner.Handle);
    }

    private void GoUp() { if (Location?.Parent() is { } parent) Navigate(parent); }
    private void Reload() { if (Location != null) Navigate(Location, refresh: true); }
    private void History(int step)
    {
        if ((step < 0 ? _back : _forward).TryPeek(out var target)) _ = LoadAsync(target, step: step);
    }

    internal void Navigate(BrowserLocation location, bool refresh = false) => _ = LoadAsync(location, refresh: refresh);

    private async Task ShowReadProgressAsync(CancellationTokenSource request)
    {
        await Task.Delay(180);
        if (_disposed || !_loading || _read != request) return;
        ReadProgress.Visibility = Visibility.Visible;
        ReadProgress.IsIndeterminate = true;
    }

    private async Task LoadAsync(BrowserLocation? target, string? address = null, int step = 0, bool refresh = false)
    {
        if (_disposed) return;
        _read?.Cancel();
        _filter?.Cancel();
        using var request = _read = new CancellationTokenSource();
        var token = request.Token;
        Rows.IsEnabled = Query.IsEnabled = false;
        _loading = true;
        _ = ShowReadProgressAsync(request);
        Status.Text = "正在读取…";
        UpdateCommands();
        _peer?.UpdateCommands();
        string? error = null;
        try
        {
            // Commit the path, history and sorted rows together. A superseded
            // request must never pair files from one folder with another path.
            var (query, columns) = (refresh ? Query.Text.Trim() : "", _columns);
            var next = target ?? await Task.Run(() => BrowserLocation.Parse(address!), token);
            if (token.IsCancellationRequested) return;
            string? password = Location?.PathOnDisk == next.PathOnDisk ? _archivePassword : null;
            List<BrowserEntry> rows;
            if (next.NativeArchive)
            {
                try { rows = await Task.Run(() => RustyFiles.ListAsync(next, token, password), token); }
                catch (RustyFiles.PasswordRequired) when (!token.IsCancellationRequested)
                {
                    var box = new PasswordBox { Header = Path.GetFileName(next.PathOnDisk) };
                    if (!await AskAsync("打开加密压缩包", box, "打开") || token.IsCancellationRequested) return;
                    password = box.Password;
                    rows = await Task.Run(() => RustyFiles.ListAsync(next, token, password), token);
                }
            }
            else rows = await Task.Run(() => FileBrowser.Read(next, token), token);
            if (_gitLocation == next)
            {
                try
                {
                    rows = await Task.Run(async () =>
                    {
                        var state = await BrowserGit.ReadAsync(next.PathOnDisk, token);
                        return rows.Select(r => state.TryGetValue(r.Name, out string? label) ? r.WithGit(label) : r).ToList();
                    }, token);
                }
                catch (Exception ex) when (!token.IsCancellationRequested)
                {
                    _gitLocation = null;
                    error = ex is OperationCanceledException ? "Git 查询超时" : ex.Message;
                }
            }
            if (token.IsCancellationRequested) return;
            if (_gitLocation != next && ByGit.Visibility == Visibility.Visible)
            {
                _gitLocation = null;
                await AdvancedViewAsync("details");
                columns = _columns;
            }
            var items = await Task.Run(() => FileBrowser.Filter(rows, query, columns, token), token);
            var result = (next, rows, items);
            if (!token.IsCancellationRequested) _archivePassword = next.InArchive ? password : null;
            if (token.IsCancellationRequested) return;
            if (Location is { } previous && previous != result.next)
            {
                if (step < 0) { _back.Pop(); _forward.Push(previous); }
                else
                {
                    _back.Push(previous);
                    if (step > 0) _forward.Pop();
                    else _forward.Clear();
                }
            }
            Location = result.next;
            _entries = result.rows;
            FolderLabel.Text = result.next.Title;
            ToolTipService.SetToolTip(FolderLabel, result.next.Address);
            ToolTipService.SetToolTip(Address, result.next.Address);
            LocationChanged?.Invoke(result.next);
            if (!refresh) Query.Text = "";
            DisplayRows(result.items, query);
        }
        catch (OperationCanceledException) when (token.IsCancellationRequested) { }
        catch (Exception ex) { error = ex.Message; }
        finally
        {
            if (_read == request && !_disposed)
            {
                _read = null;
                ReadProgress.IsIndeterminate = _loading = false;
                ReadProgress.Visibility = Visibility.Collapsed;
                Address.Text = Location?.Address ?? target?.Address ?? address ?? "";
                Rows.IsEnabled = Query.IsEnabled = Location != null;
                UpdateCommands();
                _peer?.UpdateCommands();
                if (error != null) Status.Text = "读取失败 · " + error;
            }
        }
    }

    private void Sort(int sort)
    {
        if (_loading) return;
        bool append = Win32Helper.GetKeyState((int)VirtualKey.Shift) < 0;
        int index = Array.FindIndex(_columns, key => key.Column == sort);
        bool descending = index == 0 || append && index >= 0 ? !_columns[index].Descending : sort != 0;
        if (!append) _columns = [(sort, descending)];
        else if (index < 0) _columns = [.. _columns, (sort, descending)];
        else
        {
            _columns = [.. _columns];
            _columns[index] = (sort, descending);
        }
        string Arrow(int column)
        {
            int i = Array.FindIndex(_columns, key => key.Column == column);
            return i < 0 ? "" : (_columns[i].Descending ? " ↓" : " ↑") +
                (_columns.Length == 1 ? "" : (i + 1).ToString());
        }
        ByName.Content = "名称" + Arrow(0);
        ByDate.Content = "修改时间" + Arrow(1);
        BySize.Content = "大小" + Arrow(2);
        ByGit.Content = "Git" + Arrow(3);
        _ = FilterAsync(false);
    }

    private async Task FilterAsync(bool debounce)
    {
        _filter?.Cancel();
        using var request = _filter = new CancellationTokenSource();
        var token = request.Token;
        try
        {
            if (debounce) await Task.Delay(125, token);
            var (entries, query, columns) = (_entries, Query.Text.Trim(), _columns);
            var items = await Task.Run(() => FileBrowser.Filter(entries, query, columns, token), token);
            if (token.IsCancellationRequested) return;
            DisplayRows(items, query);
        }
        catch (OperationCanceledException) when (token.IsCancellationRequested) { }
        catch (Exception ex) { if (!_disposed) Status.Text = ex.Message; }
        finally { if (_filter == request) _filter = null; }
    }

    private void DisplayRows(BrowserEntry[] items, string query)
    {
        if (_view == "photos") items = items.Where(r => r.Folder ||
            Path.GetExtension(r.Name).ToLowerInvariant() is ".jpg" or ".jpeg" or ".png" or ".gif" or ".bmp" or ".webp").ToArray();
        Rows.ItemsSource = items;
        UpdateInlinePreview();
        Empty.Text = items.Length > 0 ? "" : query.Length > 0 ? "没有匹配的项目" : "此目录为空";
        UpdateCommands();
    }

    public void Dispose()
    {
        if (_disposed) return;
        _disposed = true;
        _read?.Cancel();
        _filter?.Cancel();
        _inline?.Cancel();
        _column?.Cancel();
        _lifetime.Cancel();
        _lifetime.Dispose();
        LocationChanged = null;
        _peer = null;
        MoreMenu.Opening -= PrepareTools;
        Rows.ItemsSource = null;
        if (ChildRows != null) ChildRows.ItemsSource = null;
        if (PreviewImage != null) PreviewImage.Source = null;
        if (PreviewText != null) PreviewText.Text = "";
        _back.Clear();
        _forward.Clear();
        _archivePassword = null;
        _entries = [];
    }
}
