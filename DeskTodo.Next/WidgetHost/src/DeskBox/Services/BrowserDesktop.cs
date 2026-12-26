using DeskBox.Views;
using System.Diagnostics;

namespace DeskBox.Services;

internal sealed class BrowserDesktop : IDisposable
{
    [Flags]
    internal enum Features { None = 0, Folders = 1, WinE = 2, DirectLook = 4, Dock = 8, PrimaryOnly = 16, Taskbar = 32, Dialogs = 64, Floating = 128 }

    // Applies to this run only. Never persist third-party application names.
    internal HashSet<string> IgnoredDialogApps { get; } = new(StringComparer.OrdinalIgnoreCase);
    private DesktopEvents? _events;
    private Microsoft.UI.Dispatching.DispatcherQueueTimer? _clock;
    private BrowserShell? _shell;
    private readonly List<BrowserDock> _docks = [];
    private bool _disposed, _started, _applying, _preview;
    internal Features Active { get; private set; }
    private static string Config => Path.Combine(RustyFiles.Profile, "desktop.txt");
    private string _instance = "DeskTodo-" + Guid.NewGuid().ToString("N");
    internal int Screens => _docks.Count;

    internal async void Start()
    {
        if (_started || _disposed) return;
        _started = true;
        App.Current.DisplayTopologyChanged += Reposition;
        try
        {
            if (LoginShell.Active)
            {
                await SwitchAsync(Features.Taskbar);
                App.Current.ShowFileBrowser();
            }
            if (File.Exists(Config))
            {
                var text = await File.ReadAllTextAsync(Config);
                if (!_disposed && Enum.TryParse<Features>(text, out var value)) await ApplyAsync(value, false);
            }
        }
        catch (Exception ex) { App.Log("File desktop: " + ex.Message); }
    }

    internal async Task ApplyAsync(Features features, bool persist = true)
    {
        if (_disposed || _applying) throw new IOException("桌面设置正在切换。");
        _applying = true;
        var old = Active;
        try
        {
            await SwitchAsync(features);
            if (!persist) return;
            Directory.CreateDirectory(RustyFiles.Profile);
            var tmp = Config + ".tmp";
            await File.WriteAllTextAsync(tmp, features.ToString());
            File.Move(tmp, Config, true);
        }
        catch
        {
            if (!_disposed) await SwitchAsync(old);
            throw;
        }
        finally { _applying = false; }
    }

    private async Task SwitchAsync(Features next)
    {
        if (LoginShell.Active) next |= Features.Taskbar;
        if (!LoginShell.Live && next.HasFlag(Features.Dialogs)) throw new IOException("隔离环境禁止订阅系统对话框。");
        const Features mask = Features.Folders | Features.WinE;
        if ((Active & mask) != (next & mask) || _shell != null && (next & mask) == 0)
        {
            _shell?.Dispose();
            _shell = null;
            Active &= ~mask;
            if ((next & mask) != 0)
            {
                _shell = new BrowserShell(path => App.UiDispatcherQueue.TryEnqueue(() =>
                {
                    if (!_disposed && _shell != null) App.Current.ShowFileBrowser(path);
                }));
                try { await _shell.StartAsync(next.HasFlag(Features.Folders), next.HasFlag(Features.WinE)); }
                catch { _shell.Dispose(); _shell = null; throw; }
                if (_disposed) return;
                Active |= next & mask;
            }
        }
        if ((Active ^ next).HasFlag(Features.DirectLook))
        {
            if (next.HasFlag(Features.DirectLook))
            {
                if (DeskBoxDataPathService.TestRootOverride != null || !App.HostedByDeskTodo)
                    throw new IOException("隔离测试环境不注册全局空格。");
                StopPreview();
                Preview([], true);
            }
            else StopPreview();
        }
        var changes = Active ^ next;
        if (LoginShell.Live && (changes & (Features.Taskbar | Features.Dialogs)) != 0)
        {
            DesktopEvents? replacement = null;
            if ((next & (Features.Taskbar | Features.Dialogs)) != 0)
                replacement = new DesktopEvents(next.HasFlag(Features.Dialogs),
                    next.HasFlag(Features.Taskbar) ? RefreshTasks : null);
            _events?.Dispose();
            _events = replacement;
        }
        if (!next.HasFlag(Features.Dialogs)) IgnoredDialogApps.Clear();
        Active = next;
        if ((changes & (Features.Dock | Features.PrimaryOnly | Features.Taskbar | Features.Floating)) != 0) RefreshDocks();
    }

    private void RefreshTasks()
    {
        if (_disposed || _docks.Count == 0) return;
        var snapshot = BrowserDock.Running();
        foreach (var dock in _docks) dock.RefreshTasks(snapshot);
    }

    private void Minute(Microsoft.UI.Dispatching.DispatcherQueueTimer sender, object args)
    {
        foreach (var dock in _docks) dock.Tick();
        sender.Interval = TimeSpan.FromSeconds(60 - DateTime.Now.Second);
    }

    private void Reposition()
    {
        try { RefreshDocks(); }
        catch (Exception ex) { App.Log("Dock placement " + ex.Message); }
    }

    private void RefreshDocks()
    {
        bool bar = !_disposed && Active.HasFlag(Features.Taskbar);
        bool floating = bar && Active.HasFlag(Features.Floating);
        if (!bar && _clock != null)
        {
            _clock.Stop();
            _clock.Tick -= Minute;
            _clock = null;
        }
        if (bar && _clock == null)
        {
            _clock = App.UiDispatcherQueue.CreateTimer();
            _clock.Interval = TimeSpan.FromSeconds(60 - DateTime.Now.Second);
            _clock.Tick += Minute;
            _clock.Start();
        }
        if (!bar && !Active.HasFlag(Features.Dock) && _docks.Count == 0) return;
        var screens = new List<Microsoft.UI.Windowing.DisplayArea>();
        if (bar || !_disposed && Active.HasFlag(Features.Dock))
        {
            // The WinRT IVectorView projection does not always expose IIterable.
            var areas = Microsoft.UI.Windowing.DisplayArea.FindAll();
            for (int i = 0; i < areas.Count; i++)
                if (!Active.HasFlag(Features.PrimaryOnly) || areas[i].IsPrimary) screens.Add(areas[i]);
        }
        for (int i = _docks.Count - 1; i >= 0; i--)
        {
            var old = _docks[i];
            if (old.IsBar == bar && old.Floating == floating && screens.Any(area => area.DisplayId.Value == old.Screen)) continue;
            _docks.RemoveAt(i);
            old.RemoveDock();
        }
        foreach (var area in screens)
        {
            var dock = _docks.FirstOrDefault(item => item.Screen == area.DisplayId.Value);
            if (dock == null)
            {
                dock = new BrowserDock(bar, floating);
                _docks.Add(dock);
            }
            dock.Place(area);
        }
    }

    internal static string LookMessage(string[] files) => files.Length switch
    {
        1 => "\u0001dl:toggle|" + files[0],
        2 => "\u0001dl:compare|" + files[0] + "\u001f" + files[1],
        _ => throw new IOException("请选择一个文件预览，或两个文件对比。")
    };

    internal void Preview(string[] files, bool global = false)
    {
        string folder = Path.Combine(RustyFiles.Profile, "DirectLook");
        Directory.CreateDirectory(folder);
        bool system = global || Active.HasFlag(Features.DirectLook);
        File.WriteAllText(Path.Combine(folder, "directlook.toml"),
            $"look_system_wide = {(system ? "true" : "false")}\nlook_tray_icon = false\nlook_topmost_settled = true\n");
        LaunchLook(global ? null : LookMessage(files));
        _preview = true;
    }

    private void LaunchLook(string? message)
    {
        var start = new ProcessStartInfo(Path.Combine(AppContext.BaseDirectory, "RustyFiles", "convert.exe"))
        { UseShellExecute = false, CreateNoWindow = true };
        start.Environment["RUSTYFILES_CONFIG_DIR"] = Path.Combine(RustyFiles.Profile, "DirectLook");
        start.Environment["RUSTYFILES_LOOK_INSTANCE"] = start.Environment["RUSTYFILES_INSTANCE"] = _instance;
        start.Environment["RUSTYFILES_NO_INDEX"] = "1";
        start.ArgumentList.Add("--directlook");
        if (message == null) start.ArgumentList.Add("--background");
        else { start.ArgumentList.Add("--msg"); start.ArgumentList.Add(message); }
        start.ArgumentList.Add("--parent");
        start.ArgumentList.Add(Environment.ProcessId.ToString());
        using var process = Process.Start(start) ?? throw new IOException("DirectLook 启动失败。");
    }

    private void StopPreview()
    {
        if (!_preview) return;
        try { LaunchLook("\u0001dl:quit"); }
        finally
        {
            _preview = false;
            _instance = "DeskTodo-" + Guid.NewGuid().ToString("N");
        }
    }

    public void Dispose()
    {
        if (_disposed) return;
        _disposed = true;
        if (_started) App.Current.DisplayTopologyChanged -= Reposition;
        _events?.Dispose();
        _events = null;
        try { _shell?.Dispose(); }
        finally
        {
            RefreshDocks();
            StopPreview();
        }
    }
}
