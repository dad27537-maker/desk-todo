using DeskBox.Platform;
using DeskBox.Services;
using Microsoft.UI.Windowing;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using System.Diagnostics;
using System.Runtime.InteropServices;
using System.Text;
using Windows.Graphics;
using WinRT.Interop;

namespace DeskBox.Views;

// One toolbar per monitor. Application windows refresh on demand and on
// foreground changes. A single clock serves the whole desktop.
internal sealed partial class BrowserDock : Window
{
    private readonly StackPanel _bar = new() { Orientation = Orientation.Horizontal, Spacing = 4,
        HorizontalAlignment = HorizontalAlignment.Center, VerticalAlignment = VerticalAlignment.Center };

    internal bool Floating { get; }

    internal BrowserDock(bool taskbar, bool floating)
    {
        Title = "DeskTodo Dock";
        var presenter = (OverlappedPresenter)AppWindow.Presenter;
        presenter.SetBorderAndTitleBar(false, false);
        presenter.IsResizable = presenter.IsMaximizable = presenter.IsMinimizable = false;
        presenter.IsAlwaysOnTop = true;
        AppWindow.IsShownInSwitchers = false;
        AppWindow.Closing += (_, args) => args.Cancel = !_removing && !App.IsShuttingDown;
        IsBar = taskbar;
        Floating = floating;
        if (taskbar) BuildBar();
        else Content = _bar;
        Add("开始", StartMenu);
        Add("搜索", b => _ = Search());
        Add("文件", b => App.Current.ShowFileBrowser());
        Add("收藏", Pins);
        Add("窗口", WindowsMenu);
        Add("控制", ControlMenu);
        var tray = new Button { Content = "托盘", Padding = new Thickness(8, 4, 8, 4) };
        var notices = new Button { Padding = new Thickness(8, 4, 8, 4) };
        int lastCount = -1;
        void Badge()
        {
            int count = DesktopCenter.Unread;
            if (count == lastCount) return;
            lastCount = count;
            notices.Content = count == 0 ? "通知" : $"通知 {count}";
        }
        DesktopCenterPanel? active = null;
        void Panel(Button b, bool notifications)
        {
            active?.ClosePanel();
            var panel = active = new DesktopCenterPanel(notifications);
            var flyout = new Flyout { Content = panel };
            flyout.Opened += (_, _) =>
            {
                if (active == panel && !_removing) panel.OpenPanel();
            };
            flyout.Closed += (_, _) =>
            {
                if (active == panel) active = null;
                panel.ClosePanel();
                flyout.Content = null;
            };
            flyout.ShowAt(b);
        }
        Badge();
        DesktopCenter.Changed += Badge;
        Closed += (_, _) =>
        {
            DesktopCenter.Changed -= Badge;
            active?.ClosePanel();
            active = null;
        };
        tray.Click += (_, _) => Panel(tray, false);
        notices.Click += (_, _) => Panel(notices, true);
        _bar.Children.Add(tray);
        _bar.Children.Add(notices);
    }

    private static async Task Search()
    {
        try { await App.Current.SearchFromDock(); }
        catch (Exception ex) { App.Log("Dock search: " + ex.Message); }
    }

    private void Add(string text, Action<Button> run)
    {
        var button = new Button { Content = text, Padding = new Thickness(9, 4, 9, 4) };
        button.Click += (_, _) =>
        {
            try { run(button); }
            catch (Exception ex) { App.Log("Dock: " + ex.Message); }
        };
        _bar.Children.Add(button);
    }

    private bool _removing;
    internal void RemoveDock()
    {
        _removing = true;
        Close();
    }

    internal ulong Screen { get; private set; }
    internal void Place(DisplayArea area)
    {
        var work = area.WorkArea;
        if (Screen == 0) AppWindow.Move(new PointInt32(work.X + work.Width / 2, work.Y + work.Height / 2));
        Screen = area.DisplayId.Value;
        double scale = Win32Helper.GetDpiScaleForWindow(WindowNative.GetWindowHandle(this), null);
        int width = Math.Min((int)Math.Ceiling(490 * scale), work.Width);
        int height = (int)Math.Ceiling(46 * scale);
        if (IsBar) { PlaceBar(area, height); AppWindow.Show(false); return; }
        AppWindow.MoveAndResize(new RectInt32(work.X + (work.Width - width) / 2,
            work.Y + work.Height - height - (int)(6 * scale), width, height));
        AppWindow.Show(false);
    }

    private static void Item(MenuFlyout fly, string text, Action action)
    {
        var item = new MenuFlyoutItem { Text = text };
        item.Click += (_, _) =>
        {
            try { action(); }
            catch (Exception ex) { App.Log("Dock command: " + ex.Message); }
        };
        fly.Items.Add(item);
    }

    private static void StartMenu(Button button)
    {
        var menu = new MenuFlyout();
        Item(menu, "桌面", () => App.Current.ShowFileBrowser(FileBrowserWindow.Desktop().PathOnDisk));
        Item(menu, "个人文件夹", () => App.Current.ShowFileBrowser(Environment.GetFolderPath(Environment.SpecialFolder.UserProfile)));
        Item(menu, "收纳目录", () => App.Current.ShowFileBrowser(FileBrowserWindow.Storage));
        Item(menu, "搜索应用和文件", () => _ = Search());
        foreach (var addon in BrowserStore.Catalog().Where(p => p.Installed))
            Item(menu, addon.Name, addon.Launch);
        menu.ShowAt(button);
    }

    private static void Pins(Button button)
    {
        var menu = new MenuFlyout();
        string file = Path.Combine(RustyFiles.Profile, "browser.json");
        if (File.Exists(file) && System.Text.Json.Nodes.JsonNode.Parse(File.ReadAllText(file))?["favorites"]
            is System.Text.Json.Nodes.JsonObject favorites)
            foreach (var pin in favorites)
                Item(menu, pin.Value?.ToString() ?? pin.Key, () => App.Current.ShowFileBrowser(pin.Key));
        if (menu.Items.Count == 0) Item(menu, "在文件管理中添加收藏", () => App.Current.ShowFileBrowser());
        menu.ShowAt(button);
    }

    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    private static extern int GetWindowText(nint hwnd, StringBuilder text, int max);
    [DllImport("user32.dll")]
    private static extern bool IsIconic(nint hwnd);

    private static void WindowsMenu(Button button)
    {
        var menu = new MenuFlyout();
        foreach (var (handle, title) in Running()) Item(menu, title, () => SwitchTo(handle));
        menu.ShowAt(button);
    }

    private static void ControlMenu(Button button)
    {
        var menu = new MenuFlyout();
        foreach (var (label, target) in new[] { ("显示", "display"), ("声音", "sound"),
            ("蓝牙", "bluetooth"), ("网络", "network"), ("日期和时间", "dateandtime"), ("Windows 任务栏", "taskbar") })
            Item(menu, label, () => Process.Start(new ProcessStartInfo("ms-settings:" + target) { UseShellExecute = true })?.Dispose());
        Item(menu, "任务管理器", () => Process.Start(Path.Combine(Environment.SystemDirectory, "Taskmgr.exe"))?.Dispose());
        if (LoginShell.Active) Item(menu, "退出并返回 Explorer", App.Current.ExitFromDesktopMenu);
        else Item(menu, "关闭 Dock 和任务栏", () => _ = DisableAsync());
        menu.ShowAt(button);
    }

    private static async Task DisableAsync()
    {
        try
        {
            var desktop = App.Current.FileDesktop;
            await desktop.ApplyAsync(desktop.Active & ~(BrowserDesktop.Features.Dock | BrowserDesktop.Features.Taskbar));
        }
        catch (Exception ex) { App.Log("Dock: " + ex.Message); }
    }
}
