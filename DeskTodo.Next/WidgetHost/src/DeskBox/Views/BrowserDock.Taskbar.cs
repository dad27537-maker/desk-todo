using DeskBox.Platform;
using DeskBox.Services;
using Microsoft.UI.Windowing;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using System.Runtime.InteropServices;
using System.Text;
using Windows.Graphics;
using WinRT.Interop;

namespace DeskBox.Views;

internal sealed partial class BrowserDock
{
    [StructLayout(LayoutKind.Sequential)]
    private struct AppBarData
    {
        internal uint Size;
        internal nint Window;
        internal uint Callback, Edge;
        internal int Left, Top, Right, Bottom;
        internal nint Param;
    }

    [DllImport("shell32.dll")]
    private static extern nuint SHAppBarMessage(uint message, ref AppBarData data);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    private static extern uint RegisterWindowMessage(string message);
    [DllImport("user32.dll")]
    private static extern nint GetWindow(nint hwnd, uint command);
    [DllImport("dwmapi.dll")]
    private static extern int DwmGetWindowAttribute(nint hwnd, uint attribute, out int value, int size);

    private static readonly uint CallbackId = RegisterWindowMessage("DeskTodo.Taskbar.Position");
    private static readonly uint ExplorerStarted = RegisterWindowMessage("TaskbarCreated");
    private const nuint SubclassId = 927;
    private Win32Helper.SubclassProc? _proc;
    private bool _registered, _closed, _pending, _positioning;
    private AppBarData _data;
    private DisplayArea? _area;
    private bool _fallbackReported;
    private int _height;
    private TextBlock? _clock;
    private StackPanel? _tasks;
    internal bool IsBar { get; private set; }
    internal bool Registered => _registered;
    private long _lastRefresh;

    private void BuildBar()
    {
        var grid = new Grid { Padding = new Thickness(8, 0, 8, 0), ColumnSpacing = 8 };
        grid.ColumnDefinitions.Add(new ColumnDefinition { Width = GridLength.Auto });
        grid.ColumnDefinitions.Add(new ColumnDefinition());
        grid.ColumnDefinitions.Add(new ColumnDefinition { Width = GridLength.Auto });
        _tasks = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 4,
            VerticalAlignment = VerticalAlignment.Center };
        var scroll = new ScrollViewer { Content = _tasks, HorizontalScrollMode = ScrollMode.Enabled,
            VerticalScrollMode = ScrollMode.Disabled, HorizontalScrollBarVisibility = ScrollBarVisibility.Auto,
            VerticalScrollBarVisibility = ScrollBarVisibility.Disabled };
        _clock = new TextBlock { VerticalAlignment = VerticalAlignment.Center };
        Grid.SetColumn(scroll, 1);
        Grid.SetColumn(_clock, 2);
        grid.Children.Add(_bar);
        grid.Children.Add(scroll);
        grid.Children.Add(_clock);
        Content = grid;
        grid.PointerEntered += (_, _) => RefreshTasks();
        Tick();
        RefreshTasks();
        Closed += (_, _) => ReleaseBar();
    }

    internal void Tick()
    {
        if (_clock != null) _clock.Text = DateTime.Now.ToString("MM/dd  HH:mm");
    }

    internal static IReadOnlyList<(nint Handle, string Title)> Running()
    {
        var items = new List<(nint, string)>();
        var buffer = new StringBuilder(256);
        Win32Helper.EnumWindows((hwnd, unused) =>
        {
            if (!Win32Helper.IsWindowVisible(hwnd) || GetWindow(hwnd, 4) != 0 ||
                (Win32Helper.GetWindowLongPtr(hwnd, -20).ToInt64() & 0x80) != 0 ||
                GetWindowText(hwnd, buffer, 256) == 0 ||
                (DwmGetWindowAttribute(hwnd, 14, out int cloaked, 4) == 0 && cloaked != 0)) return true;
            string text = buffer.ToString();
            if (text is not ("DeskTodo Dock" or "Program Manager")) items.Add((hwnd, text));
            return true;
        }, 0);
        return items;
    }

    private static void SwitchTo(nint hwnd)
    {
        if (!Win32Helper.IsWindow(hwnd)) return;
        if (IsIconic(hwnd)) Win32Helper.ShowWindow(hwnd, 9);
        Win32Helper.SetForegroundWindow(hwnd);
    }

    internal void RefreshTasks(IReadOnlyList<(nint Handle, string Title)>? snapshot = null)
    {
        if (_tasks == null || _closed || (snapshot == null && Environment.TickCount64 - _lastRefresh < 300)) return;
        _lastRefresh = Environment.TickCount64;
        int index = 0;
        var active = Win32Helper.GetForegroundWindow();
        foreach (var (handle, title) in snapshot ?? Running())
        {
            if (_tasks.Children.Count == index)
            {
                var button = new Button { MaxWidth = 158, Padding = new Thickness(10, 4, 10, 4),
                    Content = new TextBlock { TextTrimming = TextTrimming.CharacterEllipsis } };
                button.Click += (_, _) => SwitchTo((nint)(long)button.Tag);
                _tasks.Children.Add(button);
            }
            var current = (Button)_tasks.Children[index++];
            var text = (TextBlock)current.Content;
            if (text.Text != title)
            {
                text.Text = title;
                ToolTipService.SetToolTip(current, title);
            }
            if (current.Tag is not long old || old != handle.ToInt64()) current.Tag = handle.ToInt64();
            double opacity = active == handle ? 1 : .8;
            if (current.Opacity != opacity) current.Opacity = opacity;
        }
        while (_tasks.Children.Count > index) _tasks.Children.RemoveAt(index);
    }

    private void PlaceBar(DisplayArea area, int height)
    {
        _area = area;
        _height = height;
        if (!Floating && LoginShell.Live && !LoginShell.Active && _proc == null)
        {
            var hwnd = WindowNative.GetWindowHandle(this);
            _data = new() { Size = (uint)Marshal.SizeOf<AppBarData>(), Window = hwnd, Callback = CallbackId, Edge = 3 };
            _proc = CallbackDepth.WrapSubclassProc(OnBarMessage);
            if (CallbackId == 0 || ExplorerStarted == 0 ||
                !Win32Helper.SetWindowSubclass(hwnd, _proc, SubclassId, 0))
            {
                _proc = null;
                ReportFallback();
            }
            else RegisterBar();
        }
        PositionBar();
    }

    private void RegisterBar()
    {
        _registered = SHAppBarMessage(0, ref _data) != 0;
        if (_registered) _fallbackReported = false;
        else ReportFallback();
    }

    private void ReportFallback()
    {
        if (_fallbackReported) return;
        _fallbackReported = true;
        DesktopCenter.Add("任务栏", "Windows 暂时无法预留底边，已改为悬浮显示。可重新启用任务栏重试。");
    }

    private nint OnBarMessage(nint hwnd, uint message, nuint w, nint l, nuint id, nuint data)
    {
        if (message == ExplorerStarted) { _registered = false; _data.Bottom = _data.Top = 0; }
        if ((message == ExplorerStarted || message == CallbackId && w == 1) && !_positioning && !_pending)
        {
            _pending = true;
            if (!DispatcherQueue.TryEnqueue(() =>
            {
                _pending = false;
                if (_closed) return;
                try
                {
                    if (!_registered) RegisterBar();
                    PositionBar();
                }
                catch (Exception ex) { App.Log("Taskbar position " + ex.Message); }
            })) _pending = false;
        }
        if (message == CallbackId && w == 2)
            ((OverlappedPresenter)AppWindow.Presenter).IsAlwaysOnTop = l == 0;
        return Win32Helper.DefSubclassProc(hwnd, message, w, l);
    }

    private void PositionBar()
    {
        _positioning = true;
        try
        {
            var d = _data;
            if (_area == null) return;
            var bounds = _registered ? _area.OuterBounds : _area.WorkArea;
            if (bounds.Width <= 0 || bounds.Height < _height) return;
            d.Left = bounds.X;
            d.Right = d.Left + bounds.Width;
            d.Bottom = bounds.Y + bounds.Height;
            d.Top = d.Bottom - _height;
            if (_registered)
            {
                SHAppBarMessage(2, ref d);
                d.Top = d.Bottom - _height;
                if (d.Left != _data.Left || d.Right != _data.Right || d.Top != _data.Top || d.Bottom != _data.Bottom)
                    SHAppBarMessage(3, ref d);
                _data = d;
            }
            var pos = AppWindow.Position;
            var size = AppWindow.Size;
            if (pos.X != d.Left || pos.Y != d.Top || size.Width != d.Right - d.Left || size.Height != d.Bottom - d.Top)
                AppWindow.MoveAndResize(new RectInt32(d.Left, d.Top, d.Right - d.Left, d.Bottom - d.Top));
        }
        finally { _positioning = false; }
    }

    private void ReleaseBar()
    {
        _closed = true;
        if (_proc != null) Win32Helper.RemoveWindowSubclass(_data.Window, _proc, SubclassId);
        if (_registered) SHAppBarMessage(1, ref _data);
        _registered = false;
        _proc = null;
    }
}
