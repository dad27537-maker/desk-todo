using DeskBox.Platform;
using Microsoft.Win32;
using System.IO.Pipes;
using System.Runtime.InteropServices;
using System.Text;

namespace DeskBox.Services;

// Keep Explorer as the Windows desktop host. Only the current user's
// filesystem verbs are opted in and each retains its original default.
internal sealed class BrowserShell : IDisposable
{
    private const string Verb = "DeskTodo.OpenFolder";
    private readonly string _id = Guid.NewGuid().ToString("N");
    private readonly CancellationTokenSource _stop = new();
    private readonly Win32Helper.LowLevelKeyboardProc _callback;
    private uint _thread;
    private bool _pressed;
    private bool _verbs;
    private readonly string _exe = Path.GetFullPath(Path.Combine(AppContext.BaseDirectory, "..", "DeskTodo.Next.exe"));
    private readonly Action<string?> _show;

    internal BrowserShell(Action<string?> show)
    {
        _show = show;
        _callback = Key;
    }

    internal static string Command(string exe, string id) => $"\"{exe}\" --desk-folder {id} \"%1\\.\"";

    internal static void SetVerb(RegistryKey parent, string exe, string id, bool enable)
    {
        using var prior = parent.OpenSubKey(Verb);
        var previous = parent.GetValue("", null, RegistryValueOptions.DoNotExpandEnvironmentNames) as string;
        string? owner = prior?.GetValue("DeskTodoOwner") as string;
        if (enable)
        {
            if (prior != null && !string.Equals(owner, exe, StringComparison.OrdinalIgnoreCase))
                throw new IOException("此文件夹命令已属于其他安装位置。请先在旧版本中关闭接管。");
            using var verb = parent.CreateSubKey(Verb);
            verb.SetValue("DeskTodoOwner", exe);
            if (previous != Verb)
            {
                if (previous == null) verb.DeleteValue("Before", false);
                else
                {
                    verb.SetValue("Before", previous);
                    verb.SetValue("Kind", (int)parent.GetValueKind(""));
                }
            }
            verb.SetValue("", "在 DeskTodo 文件管理中打开");
            verb.SetValue("Icon", $"\"{exe}\",0");
            using var cmd = verb.CreateSubKey("command");
            cmd.SetValue("", Command(exe, id));
            parent.SetValue("", Verb);
        }
        else if (prior != null && string.Equals(owner, exe, StringComparison.OrdinalIgnoreCase))
        {
            if (previous == Verb)
            {
                if (prior.GetValue("Before") is string original)
                    parent.SetValue("", original, prior.GetValue("Kind") is int k && k == (int)RegistryValueKind.ExpandString
                        ? RegistryValueKind.ExpandString : RegistryValueKind.String);
                else parent.DeleteValue("", false);
            }
            parent.DeleteSubKeyTree(Verb, false);
        }
    }

    private void Verbs(bool enable)
    {
        if (DeskBoxDataPathService.TestRootOverride != null || !App.HostedByDeskTodo)
            throw new IOException("隔离测试环境禁止更改系统文件关联。");
        foreach (var kind in new[] { "Directory", "Drive" })
        {
            string path = $@"Software\Classes\{kind}\shell";
            using var parent = enable ? Registry.CurrentUser.CreateSubKey(path) : Registry.CurrentUser.OpenSubKey(path, true);
            if (parent != null) SetVerb(parent, _exe, _id, enable);
        }
        SHChangeNotify(0x08000000, 0, 0, 0);
    }

    [DllImport("shell32.dll")]
    private static extern void SHChangeNotify(uint id, uint flags, nint a, nint b);

    internal async Task StartAsync(bool folders, bool shortcut)
    {
        if (DeskBoxDataPathService.TestRootOverride != null || !App.HostedByDeskTodo)
            throw new IOException("隔离环境禁止注册系统快捷键或修改文件关联。");
        if (folders)
        {
            if (!File.Exists(_exe)) throw new IOException("找不到 DeskTodo.Next.exe。");
            var server = Listen(_id, _show, _stop.Token);
            if (server.IsFaulted) await server;
            _verbs = true;
            Verbs(true);
        }
        if (shortcut)
        {
            var ready = new TaskCompletionSource<bool>(TaskCreationOptions.RunContinuationsAsynchronously);
            var token = _stop.Token;
            new Thread(() =>
            {
                nint hook = 0;
                try
                {
                    Win32Helper.PeekMessage(out _, 0, 0, 0, Win32Helper.PM_NOREMOVE);
                    _thread = Win32Helper.GetCurrentThreadId();
                    hook = Win32Helper.SetWindowsHookEx(Win32Helper.WH_KEYBOARD_LL, _callback,
                        Win32Helper.GetModuleHandle(null), 0);
                    ready.TrySetResult(hook != 0);
                    while (hook != 0 && !token.IsCancellationRequested &&
                        Win32Helper.GetMessage(out Win32Helper.MSG msg, 0, 0, 0) > 0)
                    {
                        Win32Helper.TranslateMessage(in msg);
                        Win32Helper.DispatchMessage(in msg);
                    }
                }
                catch (Exception ex) { ready.TrySetException(ex); }
                finally
                {
                    if (hook != 0) Win32Helper.UnhookWindowsHookEx(hook);
                    _thread = 0;
                }
            }) { IsBackground = true, Name = "DeskTodo.WinE" }.Start();
            if (!await ready.Task.WaitAsync(TimeSpan.FromSeconds(3))) throw new IOException("无法注册 Win+E。");
        }
    }

    internal static async Task Listen(string id, Action<string?> open, CancellationToken token)
    {
        while (!token.IsCancellationRequested)
        {
            using var server = new NamedPipeServerStream("DeskTodo.Folder." + id, PipeDirection.InOut, 1,
                PipeTransmissionMode.Byte, PipeOptions.Asynchronous | PipeOptions.CurrentUserOnly);
            await server.WaitForConnectionAsync(token).ConfigureAwait(false);
            using var timeout = CancellationTokenSource.CreateLinkedTokenSource(token);
            timeout.CancelAfter(2500);
            try
            {
                using var reader = new StreamReader(server, Encoding.Unicode, false, 1024, true);
                char[] buffer = new char[32768];
                int count = 0;
                while (count < buffer.Length)
                {
                    int n = await reader.ReadAsync(buffer.AsMemory(count), timeout.Token).ConfigureAwait(false);
                    if (n == 0) break;
                    count += n;
                    if (buffer[count-1] != '\n') continue;
                    string path = new(buffer, 0, count - 1);
                    if (Path.IsPathFullyQualified(path) && !path.Any(char.IsControl) &&
                        !path.StartsWith(@"\\.\") && !path.StartsWith(@"\\?\"))
                        open(Path.GetFullPath(path));
                    break;
                }
            }
            catch (Exception e) when (e is IOException or ArgumentException or OperationCanceledException) { }
        }
    }

    internal static bool Match(bool win, bool shift, bool ctrl, bool alt) => win && !shift && !ctrl && !alt;

    private nint Key(int code, nint message, nint data)
    {
        if (code >= 0 && Marshal.ReadInt32(data) == 0x45 && (Marshal.ReadInt32(data, 8) & 0x10) == 0)
        {
            if (message is 0x101 or 0x105)
            {
                if (_pressed) { _pressed = false; return 1; }
            }
            else if (message is 0x100 or 0x104)
            {
                if (_pressed) return 1;
                static bool Down(int key) => Win32Helper.GetAsyncKeyState(key) < 0;
                if (Match(Down(0x5B) || Down(0x5C), Down(0x10), Down(0x11), Down(0x12)))
                {
                    _pressed = true;
                    _show(null);
                    return 1;
                }
            }
        }
        return Win32Helper.CallNextHookEx(0, code, message, data);
    }

    public void Dispose()
    {
        if (_stop.IsCancellationRequested) return;
        _stop.Cancel();
        if (_thread != 0) Win32Helper.PostThreadMessage(_thread, Win32Helper.WM_QUIT, UIntPtr.Zero, 0);
        if (_verbs) Verbs(false);
        _stop.Dispose();
    }
}
