using DeskBox.Helpers;
using DeskBox.Platform;
using DeskBox.Services;
using Microsoft.UI.Windowing;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Windows.Graphics;
using Windows.System;
using WinRT.Interop;

namespace DeskBox.Views;

internal sealed partial class FileBrowserWindow : Window
{
    private readonly TabView _tabs = new()
    {
        CanDragTabs = true, CanReorderTabs = true,
        HorizontalContentAlignment = HorizontalAlignment.Stretch,
        VerticalContentAlignment = VerticalAlignment.Stretch
    };
    private readonly Microsoft.UI.Xaml.Controls.Primitives.ToggleButton _split = new();
    private readonly Dictionary<TabViewItem, BrowserTab> _pages = [];
    private readonly TextBlock _progress = new() { VerticalAlignment = VerticalAlignment.Center };
    private readonly Button _pause = new() { Content = "暂停", Visibility = Visibility.Collapsed };
    private RustyFiles.Options? _copy;
    private bool _paused;
    private readonly Button _cancel = new() { Content = "取消" };
    private readonly StackPanel _job = new()
    {
        Visibility = Visibility.Collapsed, Orientation = Orientation.Horizontal,
        Margin = new Thickness(16, 0, 16, 10), Spacing = 12
    };
    private CancellationTokenSource? _operation;
    internal nint Handle { get; }
    internal bool Busy { get; private set; }

    internal FileBrowserWindow()
    {
        Title = "文件管理 · DeskTodo";
        Handle = WindowNative.GetWindowHandle(this);
        AppBranding.ApplyWindowIcon(AppWindow);
        var root = new Grid();
        if (WindowsCompatibilityService.ApplySafeBackdrop(this) == "Solid")
            root.Background = (Microsoft.UI.Xaml.Media.Brush)Application.Current.Resources["SolidBackgroundFillColorBaseBrush"];
        root.Children.Add(_tabs);
        root.RowDefinitions.Add(new RowDefinition());
        root.RowDefinitions.Add(new RowDefinition { Height = GridLength.Auto });
        _job.Children.Add(_progress);
        _job.Children.Add(_pause);
        _job.Children.Add(_cancel);
        _pause.Click += (_, _) =>
        {
            _paused = !_paused;
            _copy?.SetPaused(_paused);
            _pause.Content = _paused ? "继续" : "暂停";
        };
        Grid.SetRow(_job, 1);
        root.Children.Add(_job);
        _cancel.Click += (_, _) =>
        {
            _pause.IsEnabled = _cancel.IsEnabled = false;
            _progress.Text = "正在取消，已完成的文件将保留…";
            _operation?.Cancel();
        };
        Content = root;
        var work = DisplayArea.GetFromWindowId(AppWindow.Id, DisplayAreaFallback.Primary).WorkArea;
        double scale = Win32Helper.GetDpiScaleForWindow(Handle, null);
        int width = Math.Min(work.Width, (int)(1180 * scale));
        int height = Math.Min(work.Height, (int)(740 * scale));
        AppWindow.MoveAndResize(new RectInt32(work.X + (work.Width - width) / 2,
            work.Y + (work.Height - height) / 2, width, height));
        _split.Content = "双栏";
        _split.Margin = new Thickness(12, 0, 12, 0);
        ToolTipService.SetToolTip(_split, "切换单栏 / 双栏 (F6)");
        ConfigureTabs();
        _tabs.TabCloseRequested += (_, e) => CloseTab(e.Tab);
        _tabs.AddTabButtonClick += (_, _) => AddTab(ActiveTab?.Left.Location ?? Desktop());
        _tabs.SelectionChanged += (_, _) => _split.IsChecked = ActiveTab?.Split;
        _split.Click += (_, _) => ActiveTab?.SetSplit(_split.IsChecked == true);
        root.PreviewKeyDown += (_, e) =>
        {
            if (Busy) return;
            bool ctrl = Win32Helper.GetKeyState((int)VirtualKey.Control) < 0;
            if (ctrl && e.Key == VirtualKey.T) AddTab(ActiveTab?.Left.Location ?? Desktop());
            else if (ctrl && e.Key == VirtualKey.W && _tabs.SelectedItem is TabViewItem item) CloseTab(item);
            else if (e.Key == VirtualKey.F6 && ActiveTab is { } page)
            {
                page.SetSplit(!page.Split);
                _split.IsChecked = page.Split;
            }
            else return;
            e.Handled = true;
        };
        AppWindow.Closing += (_, e) => e.Cancel = Busy && !App.IsShuttingDown;
        Closed += (_, _) =>
        {
            _operation?.Cancel();
            foreach (var page in _pages.Values) page.Dispose();
            _pages.Clear();
            _tabs.TabItems.Clear();
            App.Current?.BrowserResourcesReleased();
        };
    }

    private BrowserTab? ActiveTab => _tabs.SelectedItem is TabViewItem item ? _pages.GetValueOrDefault(item) : null;
    internal static BrowserLocation Desktop() => new(FileService.GetDesktopPaths().UserDesktop);
    internal static string Storage => SettingsService.NormalizeManagedStorageRootPath(
        App.Current.SettingsService.Settings.DefaultManagedStorageRootPath);

    internal void ShowFolder(string? path)
    {
        if (_pages.Count == 0 || path != null)
            AddTab(path == null ? Desktop() : new BrowserLocation(Path.TrimEndingDirectorySeparator(path)));
        if (AppWindow.Presenter is OverlappedPresenter { State: OverlappedPresenterState.Minimized } p) p.Restore();
        Activate();
        App.Current.WidgetManager?.BringAuxiliaryWindowToFront(Handle, "file-browser");
        Win32Helper.SetForegroundWindow(Handle);
    }

    internal void AddTab(BrowserLocation location)
    {
        if (Busy) return;
        var item = new TabViewItem { Header = location.Title, IconSource = new SymbolIconSource { Symbol = Symbol.Folder } };
        var page = new BrowserTab(this, item);
        _pages.Add(item, page);
        _tabs.TabItems.Add(item);
        _tabs.SelectedItem = item;
        page.Left.Navigate(location);
        page.SetSplit(true);
        _split.IsChecked = true;
    }

    private void CloseTab(TabViewItem item)
    {
        if (Busy || !item.IsClosable || !_pages.Remove(item, out var page)) return;
        page.Dispose();
        _tabs.TabItems.Remove(item);
        if (_pages.Count == 0) Close();
        else App.Current?.BrowserResourcesReleased();
    }

    internal void SetBusy(bool busy)
    {
        Busy = busy;
        _tabs.IsEnabled = !busy;
    }

    internal Task RunNativeAsync(string label, string[] args, RustyFiles.Options? options = null)
    {
        options ??= new();
        return RunJobAsync(label, (progress, token) => RustyFiles.OperateAsync(args, progress, token, options),
            args[0] == "copy" ? options : null);
    }

    internal async Task RunJobAsync(string label, Func<IProgress<int>, CancellationToken, Task> work,
        RustyFiles.Options? copy = null)
    {
        using var job = _operation = new CancellationTokenSource();
        _progress.Text = label + "…";
        _copy = copy;
        _paused = false;
        _pause.Content = "暂停";
        _pause.Visibility = copy == null ? Visibility.Collapsed : Visibility.Visible;
        _pause.IsEnabled = _cancel.IsEnabled = true;
        _job.Visibility = Visibility.Visible;
        try
        {
            var progress = new JobProgress(percent =>
            {
                if (_operation == job && !job.IsCancellationRequested)
                    _progress.Text = $"{label}    {percent}%";
            });
            await work(progress, job.Token);
            DesktopCenter.Add("文件管理", label + "已完成");
        }
        catch (OperationCanceledException)
        {
            DesktopCenter.Add("文件管理", label + "已取消");
            throw;
        }
        catch
        {
            DesktopCenter.Add("文件管理", label + "未完成，请查看文件管理中的提示。");
            throw;
        }
        finally
        {
            _copy = null;
            _operation = null;
            _job.Visibility = Visibility.Collapsed;
            App.Current?.BrowserResourcesReleased();
        }
    }

    // Native workers may report once per file. Suppress repeated percentages
    // before Progress posts a callback to the UI dispatcher.
    private sealed class JobProgress(Action<int> update) : IProgress<int>
    {
        private readonly IProgress<int> _ui = new Progress<int>(update);
        private int _last = int.MinValue;
        public void Report(int value)
        {
            if (Interlocked.Exchange(ref _last, value) != value) _ui.Report(value);
        }
    }

    internal void RefreshArchive(string archive)
    {
        foreach (var page in _pages.Values)
            foreach (var pane in new[] { page.Left, page.Right })
                if (pane.Location is { } loc && (loc.PathOnDisk.Equals(archive, StringComparison.OrdinalIgnoreCase) ||
                    loc.PathOnDisk.Equals(Path.GetDirectoryName(archive), StringComparison.OrdinalIgnoreCase)))
                    pane.Navigate(loc, refresh: true);
    }

    internal void RefreshFolders(params string[] folders)
    {
        foreach (var page in _pages.Values)
            foreach (var pane in new[] { page.Left, page.Right })
                if (pane.Location is { InArchive: false } loc && folders.Contains(loc.PathOnDisk, StringComparer.OrdinalIgnoreCase))
                    pane.Navigate(loc, refresh: true);
    }

    private sealed class BrowserTab : IDisposable
    {
        internal FileBrowserPane Left { get; }
        internal FileBrowserPane Right { get; }
        private readonly ColumnDefinition _second = new();
        private bool _started;
        internal string? Label;
        internal bool Split { get; private set; }

        internal BrowserTab(FileBrowserWindow owner, TabViewItem item)
        {
            var layout = new Grid { Padding = new Thickness(10), ColumnSpacing = 8 };
            layout.ColumnDefinitions.Add(new ColumnDefinition());
            layout.ColumnDefinitions.Add(_second);
            Left = new FileBrowserPane(owner);
            Right = new FileBrowserPane(owner);
            Left.LocationChanged = loc => item.Header = Label ?? loc.Title;
            Grid.SetColumn(Right, 1);
            layout.Children.Add(Left);
            layout.Children.Add(Right);
            item.Content = layout;
        }

        internal void SetSplit(bool split, string? address = null)
        {
            Split = split;
            _second.Width = split ? new GridLength(1, GridUnitType.Star) : new GridLength(0);
            Right.Visibility = split ? Visibility.Visible : Visibility.Collapsed;
            Left.SetPeer(split ? Right : null);
            Right.SetPeer(split ? Left : null);
            if (split && !_started)
            {
                _started = true;
                if (address != null) Right.NavigateAddress(address);
                else Right.Navigate(new BrowserLocation(Storage));
            }
        }

        public void Dispose()
        {
            Left.Dispose();
            Right.Dispose();
        }
    }
}
