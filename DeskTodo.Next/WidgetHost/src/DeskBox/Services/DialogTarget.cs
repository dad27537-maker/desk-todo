using DeskBox.Platform;
using System.Diagnostics;
using System.Runtime.InteropServices;
using System.Text;

namespace DeskBox.Services;

// Only the standard file name control is writable. The originating application
// retains its filters, extension handling, overwrite confirmation and OK button.
internal sealed record DialogTarget(nint Window, nint Edit, uint ProcessId, uint ThreadId, string ApplicationName)
{
    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    private static extern int GetClassName(nint hwnd, StringBuilder buffer, int size);
    [DllImport("user32.dll")]
    private static extern nint GetDlgItem(nint hwnd, int id);
    [DllImport("user32.dll")]
    private static extern nint GetParent(nint hwnd);
    [DllImport("user32.dll")]
    private static extern int GetDlgCtrlID(nint hwnd);
    [DllImport("user32.dll")]
    private static extern bool IsWindowEnabled(nint hwnd);
    [DllImport("user32.dll")]
    private static extern bool EnumChildWindows(nint hwnd, Visit callback, nint data);
    private delegate bool Visit(nint child, nint data);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    private static extern nint SendMessageTimeout(nint hwnd, uint message, nuint w, string text,
        uint flags, uint timeout, out nuint result);

    private static string Class(nint hwnd)
    {
        var buffer = new StringBuilder(80);
        return GetClassName(hwnd, buffer, buffer.Capacity) > 0 ? buffer.ToString() : "";
    }

    internal static bool IsDialog(nint hwnd) => hwnd != 0 && Class(hwnd) == "#32770";
    internal static DialogTarget? Detect(nint hwnd)
    {
        if (hwnd == 0 || !Win32Helper.IsWindowVisible(hwnd) || !IsWindowEnabled(hwnd) ||
            Class(hwnd) != "#32770" || Class(GetDlgItem(hwnd, 1)) != "Button") return null;
        uint thread = Win32Helper.GetWindowThreadProcessId(hwnd, out var pid);
        if (thread == 0 || pid == Environment.ProcessId) return null;
        bool shell = false;
        nint edit = GetDlgItem(hwnd, 1152);
        nint combo = GetDlgItem(hwnd, 1148);
        if (Class(combo) is "ComboBoxEx32" or "ComboBox")
        {
            EnumChildWindows(combo, (child, _) =>
            {
                if (Class(child) != "Edit") return true;
                edit = child;
                return false;
            }, 0);
        }
        if (Class(edit) != "Edit" && Class(GetDlgItem(hwnd, 2)) == "Button")
        {
            // Modern save dialogs place the file-name combo under DirectUI.
            // Ignore the address bar and search box, and reject ambiguous matches.
            nint candidate = 0;
            int matches = 0;
            EnumChildWindows(hwnd, (child, _) =>
            {
                if (GetDlgCtrlID(child) == 1001 && Class(child) == "Edit" &&
                    Class(GetParent(child)) == "ComboBox" &&
                    Class(GetParent(GetParent(child))) == "FloatNotifySink" &&
                    Win32Helper.IsWindowVisible(child))
                {
                    candidate = child;
                    matches++;
                }
                return true;
            }, 0);
            if (matches != 1) return null;
            edit = candidate;
        }
        if (Class(edit) != "Edit" || !Win32Helper.IsWindowVisible(edit) || !IsWindowEnabled(edit) ||
            (Win32Helper.GetWindowLongPtr(edit, -16).ToInt64() & 0x820) != 0 ||
            Win32Helper.GetWindowThreadProcessId(edit, out var owner) != thread || owner != pid) return null;
        EnumChildWindows(hwnd, (child, _) =>
        {
            shell = Class(child) is "SHELLDLL_DefView" or "DUIViewWndClassName";
            return !shell;
        }, 0);
        if (!shell) return null;
        try
        {
            using var process = Process.GetProcessById((int)pid);
            return new(hwnd, edit, pid, thread, process.ProcessName);
        }
        catch { return null; }
    }

    internal bool IsLive =>
        Win32Helper.IsWindowVisible(Window) &&
        Win32Helper.GetWindowThreadProcessId(Window, out var owner) == ThreadId && owner == ProcessId &&
        Win32Helper.GetWindowThreadProcessId(Edit, out var editor) == ThreadId && editor == ProcessId;

    internal void Deliver(string path) => DeliverSelection([path]);

    internal static string FormatPaths(string[] paths)
    {
        if (paths.Length is 0 or > 128 || paths.Any(path => !Path.IsPathFullyQualified(path) ||
            path.Any(char.IsControl) || path.Contains('"')))
            throw new IOException("文件路径无效。");
        if (paths.Length == 1)
            return paths[0].Length < 32767 ? paths[0] : throw new IOException("文件路径过长。");
        string? parent = Path.GetDirectoryName(paths[0]);
        if (paths.Any(path => !string.Equals(parent, Path.GetDirectoryName(path), StringComparison.OrdinalIgnoreCase)))
            throw new IOException("多选文件必须位于同一个目录。");
        var text = string.Join(" ", paths.Select(path => "\"" + path + "\""));
        return text.Length < 32767 ? text : throw new IOException("路径总长度过长，请减少选择数量。");
    }

    internal void DeliverSelection(string[] paths)
    {
        string path = FormatPaths(paths);
        if (Detect(Window) != this)
            throw new IOException("原对话框已变化，请返回应用重新选择。");
        if (SendMessageTimeout(Edit, 0x000C, 0, path, 0x22, 650, out var result) == 0 || result == 0)
            throw new IOException("应用未接受路径，请在原窗口选择文件。");
    }

    internal void ReturnFocus()
    {
        if (Win32Helper.GetWindowThreadProcessId(Window, out var owner) == ThreadId && owner == ProcessId)
            Win32Helper.SetForegroundWindow(Window);
    }
}

internal sealed class DesktopEvents : IDisposable
{
    private delegate void EventProc(nint hook, uint code, nint hwnd, int obj, int child, uint thread, uint time);
    [DllImport("user32.dll")]
    private static extern nint SetWinEventHook(uint min, uint max, nint module, EventProc callback, uint pid, uint thread, uint flags);
    [DllImport("user32.dll")]
    private static extern bool UnhookWinEvent(nint hook);
    private readonly EventProc _callback;
    private readonly nint _focus, _dialog;
    private readonly Action? _update;
    private readonly Microsoft.UI.Dispatching.DispatcherQueueTimer _delay;
    private bool _disposed;
    private DialogTarget? _handled;
    private nint _waiting;
    private readonly bool _watchDialogs;
    private bool _retry;

    internal DesktopEvents(bool dialogs, Action? update)
    {
        _update = update;
        _watchDialogs = dialogs;
        _callback = Changed;
        _delay = App.UiDispatcherQueue.CreateTimer();
        _delay.IsRepeating = false;
        _delay.Interval = TimeSpan.FromMilliseconds(180);
        _delay.Tick += Inspect;
        _focus = SetWinEventHook(3, 3, 0, _callback, 0, 0, 0);
        if (dialogs) _dialog = SetWinEventHook(16, 17, 0, _callback, 0, 0, 2);
        if (_focus == 0)
        {
            Dispose();
            throw new IOException("无法订阅窗口切换通知。");
        }
        if (dialogs && _dialog == 0)
            DesktopCenter.Add("文件选择", "Windows 未提供对话框事件，已改用前台窗口切换通知。");
    }

    private void Changed(nint hook, uint code, nint hwnd, int obj, int child, uint thread, uint time)
    {
        if (_disposed || hwnd == 0) return;
        try
        {
            if (code == 17 && hwnd != _handled?.Window) return;
            if (code == 17)
            {
                _handled = null;
                App.UiDispatcherQueue.TryEnqueue(() => { if (!_disposed && _handled == null) App.Current.PickForDialog(null); });
            }
            _retry = false;
            _waiting = 0;
            _delay.Stop();
            _delay.Start();
        }
        catch (Exception ex) { App.Log("Desktop event " + ex.Message); }
    }

    private void Inspect(Microsoft.UI.Dispatching.DispatcherQueueTimer sender, object args)
    {
        if (_disposed) return;
        try
        {
            if (!_retry) _update?.Invoke();
            if (!_watchDialogs) return;
            var hwnd = Win32Helper.GetForegroundWindow();
            if (_handled is { IsLive: false })
            {
                _handled = null;
                App.Current.PickForDialog(null);
            }
            if (hwnd == 0 || hwnd == _handled?.Window || _retry && hwnd != _waiting) return;
            if (DialogTarget.Detect(hwnd) is not { } target)
            {
                if (!_retry && DialogTarget.IsDialog(hwnd))
                {
                    _retry = true;
                    _waiting = hwnd;
                    _delay.Start();
                }
                return;
            }
            if (App.Current.PickForDialog(target)) _handled = target;
        }
        catch (Exception ex) { App.Log("Dialog " + ex.Message); }
    }

    public void Dispose()
    {
        if (_disposed) return;
        _disposed = true;
        _delay.Stop();
        _delay.Tick -= Inspect;
        if (_focus != 0) UnhookWinEvent(_focus);
        if (_dialog != 0) UnhookWinEvent(_dialog);
        if (_handled != null) App.Current.PickForDialog(null);
    }
}
