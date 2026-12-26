using System.Diagnostics;
using System.Text;
using Windows.UI.Notifications;
using Windows.UI.Notifications.Management;

namespace DeskBox.Services;

internal sealed record CenterNotice(long Id, string Title, string Detail, DateTimeOffset Date, bool Unread);

internal static class DesktopCenter
{
    private static readonly List<CenterNotice> _local = [];
    private static long _next;
    private static int _pending;
    internal static event Action? Changed;
    private static string Limit(string value, int max) => value.Length <= max ? value : value[..max] + "…";
    internal static int Unread { get { lock (_local) return _local.Count(item => item.Unread); } }
    internal static CenterNotice[] Snapshot() { lock (_local) return _local.ToArray(); }

    internal static void Add(string title, string detail)
    {
        if (!App.HostedByDeskTodo || App.IsShuttingDown || string.IsNullOrWhiteSpace(title)) return;
        lock (_local)
        {
            _local.Insert(0, new(++_next, Limit(title, 100), Limit(detail ?? "", 360), DateTimeOffset.Now, true));
            if (_local.Count > 40) _local.RemoveAt(40);
        }
        Notify();
    }

    internal static void Update(long id, bool remove)
    {
        lock (_local)
        {
            if (remove) _local.RemoveAll(x => id == 0 || x.Id == id);
            else for (int i = 0; i < _local.Count; i++)
                if (_local[i].Unread && (id == 0 || _local[i].Id == id)) _local[i] = _local[i] with { Unread = false };
        }
        Notify();
    }

    internal static void ClearRead()
    {
        lock (_local)
            if (_local.RemoveAll(item => !item.Unread) == 0) return;
        Notify();
    }

    private static void Notify()
    {
        if (Changed == null || Interlocked.Exchange(ref _pending, 1) != 0) return;
        if (App.UiDispatcherQueue?.TryEnqueue(() =>
        {
            Interlocked.Exchange(ref _pending, 0);
            Changed?.Invoke();
        }) != true) Interlocked.Exchange(ref _pending, 0);
    }

    // Called only on an explicit click. Never keep other apps' notifications
    // in the local history, write their contents to disk or log them.
    internal static async Task<CenterNotice[]> SystemAsync(CancellationToken token)
    {
        if (!LoginShell.Live) throw new IOException("隔离环境不读取系统通知。");
        var listener = UserNotificationListener.Current;
        var access = listener.GetAccessStatus();
        if (access == UserNotificationListenerAccessStatus.Unspecified)
            access = await listener.RequestAccessAsync();
        if (access != UserNotificationListenerAccessStatus.Allowed)
            throw new IOException("Windows 尚未授权通知访问。可在系统设置中查看权限。");
        token.ThrowIfCancellationRequested();
        var notifications = await listener.GetNotificationsAsync(NotificationKinds.Toast).AsTask(token);
        // Retain at most the newest 60 entries, even with a large system history.
        var recent = new PriorityQueue<CenterNotice, DateTimeOffset>(60);
        for (int i = 0; i < notifications.Count; i++)
        {
            token.ThrowIfCancellationRequested();
            try
            {
                var item = notifications[i];
                var date = item.CreationTime;
                if (recent.Count == 60 && recent.TryPeek(out _, out var oldest) && date <= oldest) continue;
                var binding = item.Notification.Visual.GetBinding(KnownNotificationBindings.ToastGeneric);
                if (binding == null) continue;
                var lines = binding.GetTextElements();
                var body = new StringBuilder();
                for (int j = 0; j < lines.Count && j < 4; j++)
                    body.AppendLine(Limit(lines[j].Text ?? "", 180));
                var notice = new CenterNotice(item.Id, Limit(item.AppInfo.DisplayInfo.DisplayName ?? "Windows", 90),
                    Limit(body.ToString().Trim(), 440), date, false);
                if (recent.Count == 60) recent.Dequeue();
                recent.Enqueue(notice, date);
            }
            catch (Exception) { /* An app may retract its notification during enumeration. */ }
        }
        if (listener.GetAccessStatus() != UserNotificationListenerAccessStatus.Allowed) return [];
        var result = new CenterNotice[recent.Count];
        while (recent.Count > 0) result[recent.Count - 1] = recent.Dequeue();
        return result;
    }

    internal static void DismissSystem(CenterNotice item)
    {
        if (!LoginShell.Live) throw new IOException("隔离环境不操作系统通知。");
        var listener = UserNotificationListener.Current;
        if (listener.GetAccessStatus() != UserNotificationListenerAccessStatus.Allowed)
            throw new IOException("系统通知权限已更改，请重新授权。");
        uint id = checked((uint)item.Id);
        if (listener.GetNotification(id)?.CreationTime != item.Date)
            throw new IOException("通知已变化，请重新读取列表。");
        listener.RemoveNotification(id);
    }
}

internal sealed record TrayControl(string Key, string Label, bool More)
{
    internal static TrayControl[] Parse(string output)
    {
        var rows = new List<TrayControl>();
        foreach (var line in output.Split('\n', StringSplitOptions.RemoveEmptyEntries))
        {
            var parts = line.TrimEnd('\r').Split('\t');
            if (parts.Length == 3 && parts[0].Length is > 0 and <= 20 && parts[0].All(char.IsAsciiDigit) &&
                parts[1] is "0" or "1" && !string.IsNullOrWhiteSpace(parts[2]))
                rows.Add(new(parts[0], parts[2].Trim(), parts[1] == "1"));
            if (rows.Count >= 128) break;
        }
        return rows.ToArray();
    }

    internal static async Task<TrayControl[]> ReadAsync(CancellationToken token) =>
        Parse(await RunAsync("--tray-list", token));
    internal Task ActivateAsync(bool menu) => RunAsync((menu ? "--tray-menu-" : "--tray-open-") + Key);

    private static async Task<string> RunAsync(string verb, CancellationToken token = default)
    {
        if (!LoginShell.Live || LoginShell.Active) throw new IOException("当前会话没有可用的 Explorer 托盘。");
        var info = new ProcessStartInfo(LoginShell.Host) { UseShellExecute = false, CreateNoWindow = true,
            RedirectStandardOutput = true, StandardOutputEncoding = Encoding.UTF8 };
        info.ArgumentList.Add(verb);
        token.ThrowIfCancellationRequested();
        using var process = Process.Start(info) ?? throw new IOException("无法启动托盘读取。");
        using var timeout = CancellationTokenSource.CreateLinkedTokenSource(token);
        timeout.CancelAfter(TimeSpan.FromSeconds(6));
        try
        {
            var output = await process.StandardOutput.ReadToEndAsync(timeout.Token);
            await process.WaitForExitAsync(timeout.Token);
            return process.ExitCode switch
            {
                0 => output,
                7 => throw new IOException("托盘图标已经变化，请刷新列表。"),
                _ => throw new IOException("Windows 未提供该操作，请使用系统托盘。")
            };
        }
        catch (OperationCanceledException)
        {
            try { if (!process.HasExited) process.Kill(); } catch (Exception) { }
            token.ThrowIfCancellationRequested();
            throw new IOException("读取托盘超时，请稍后刷新。");
        }
    }
}
