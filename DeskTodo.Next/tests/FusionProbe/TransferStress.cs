using System.Diagnostics;
using System.Collections;
using System.Reflection;
using System.Runtime.InteropServices;
using DeskBox.Helpers;
using DeskBox.Services;
using Microsoft.UI.Dispatching;
using Point = DeskBox.Helpers.NativeDropTarget.POINT;

// Drive the same OLE callbacks in an isolated WinUI instance. Never move the
// real cursor or give the real desktop's drop targets a file.
static class TransferStress
{
    const BindingFlags Private = BindingFlags.Instance | BindingFlags.NonPublic;
    delegate int Drag(nint data, uint keys, Point point, ref uint effect);
    delegate int Over(uint keys, Point point, ref uint effect);
    [DllImport("shell32.dll", CharSet = CharSet.Unicode, ExactSpelling = true)]
    static extern int SHCreateItemFromParsingName(string path, nint ctx, in Guid iid, out nint item);
    [DllImport("user32.dll")] static extern bool GetWindowRect(nint window, out WindowsRect bounds);
    struct WindowsRect { public int left, top, right, bottom; }
    static unsafe nint Data(string path)
    {
        Marshal.ThrowExceptionForHR(SHCreateItemFromParsingName(path, 0,
            new Guid("43826d1e-e718-42ee-bc55-a1e261c37bfe"), out nint item));
        try
        {
            Guid bind = new("B8C0BD9F-ED24-455c-83E6-D5390C4FE8C4");
            Guid iid = new("0000010e-0000-0000-C000-000000000046");
            nint data;
            var fn = (delegate* unmanaged[Stdcall]<nint,nint,Guid*,Guid*,nint*,int>)(*(nint**)item)[3];
            Marshal.ThrowExceptionForHR(fn(item, 0, &bind, &iid, &data));
            return data;
        }
        finally { Marshal.Release(item); }
    }

    static readonly Process Self = Process.GetCurrentProcess();
    static readonly Stopwatch Clock = Stopwatch.StartNew();
    static void Sample(string phase)
    {
        Self.Refresh();
        Console.WriteLine(FormattableString.Invariant($"sample {Clock.Elapsed.TotalSeconds:F2} {phase} {Self.PrivateMemorySize64 / 1048576d:F2} {GC.GetTotalMemory(false) / 1048576d:F2} {Self.TotalProcessorTime.TotalMilliseconds:F1} {Self.HandleCount}"));
    }
    internal static int Run(string root, bool visuals = false)
    {
        if (!DeskBoxDataPathService.Current.IsDevelopmentRoot ||
            !File.Exists(Path.Combine(root, "data", "file-widgets.pending.json"))) return 46;
        var owner = int.Parse(Environment.GetCommandLineArgs().Single(a => a.StartsWith("--desktodo-owner=")).Split('=')[1]);
        using var parent = Process.GetProcessById(owner);
        if (parent.ProcessName is not ("pwsh" or "powershell")) return 47;
        var signals = new List<EventWaitHandle>();
        for (int i = 0; i < 30; i++)
        {
            var signal = new EventWaitHandle(false, EventResetMode.AutoReset, $@"Local\DeskTodo.Widgets.{owner}.{i}", out bool created);
            if (!created) return 48;
            signals.Add(signal);
        }
        int result = 1;
        WinRT.ComWrappersSupport.InitializeComWrappers();
        var settings = new SettingsService();
        settings.LoadAsync().GetAwaiter().GetResult();
        settings.Settings.HasCompletedOnboarding = true;
        settings.SaveAsync(false).GetAwaiter().GetResult();
        Microsoft.UI.Xaml.Application.Start(_ =>
        {
            SynchronizationContext.SetSynchronizationContext(new DispatcherQueueSynchronizationContext(DispatcherQueue.GetForCurrentThread()));
            var app = new DeskBox.App();
            DispatcherQueue.GetForCurrentThread().TryEnqueue(async () =>
            {
                try
                {
                    if (visuals) await GridVisuals.Test(app, root);
                    else await Test(app, root);
                    Console.WriteLine(visuals ? "PASS visual fixture" : "PASS repeated mapped moves");
                    result = 0;
                }
                catch(Exception ex) { Console.WriteLine("FAIL " + ex); }
                finally { typeof(DeskBox.App).GetMethod("ExitApplication", Private)!.Invoke(app, null); }
            });
        });
        foreach (var signal in signals) signal.Dispose();
        return result;
    }

    static async Task Test(DeskBox.App app, string root)
    {
        await Task.Delay(16000);
        var manager = app.WidgetManager ?? throw new Exception("No manager");
        var windows = (IDictionary)typeof(WidgetManager).GetField("_contentWidgets", Private)!.GetValue(manager)!;
        string mapped = Path.Combine(root, "mapped");
        var config = app.SettingsService.Settings.Widgets.Single(w => w.MappedFolderPath == mapped);
        object window = windows[config.Id] ?? throw new Exception("Mapped widget missing");
        var targets = (Dictionary<nint, NativeDropTarget>)window.GetType().GetField("_nativeFileDropTargets", Private)!.GetValue(window)!;
        var pair = targets.First();
        if (!GetWindowRect(pair.Key, out var area)) throw new Exception("No bounds");
        Point pt = new() { X = area.right - 50, Y = area.bottom - 50 };
        T Callback<T>(string name) where T: Delegate => typeof(NativeDropTarget).GetMethod(name, Private)!.CreateDelegate<T>(pair.Value);
        var enter = Callback<Drag>("OnDragEnter");
        var over = Callback<Over>("OnDragOver");
        var drop = Callback<Drag>("OnDrop");
        Sample("start");
        // Four bursts separated by idle windows, then a longer uninterrupted
        // run in the same process. Cross the 120-second cooldown in each phase.
        for (int round = 1; round <= 5; round++)
        {
            for (int i = 1; i <= (round == 5 ? 36 : 6); i++)
            {
                string leaf = $"drop-{Guid.NewGuid():N}.txt";
                string source = Path.Combine(root, "desktop", leaf), dest = Path.Combine(mapped, leaf);
                using (File.Open(source, FileMode.CreateNew)) { }
                nint data = Data(source);
                try
                {
                    uint effect = 3;
                    Marshal.ThrowExceptionForHR(enter(data, 1, pt, ref effect));
                    long allocated = GC.GetAllocatedBytesForCurrentThread();
                    long start = Stopwatch.GetTimestamp();
                    for (int j = 0; j < 120; j++)
                    {
                        effect = 3;
                        pt.X = area.right - 50 - j % 6;
                        Marshal.ThrowExceptionForHR(over(1, pt, ref effect));
                    }
                    var elapsed = Stopwatch.GetElapsedTime(start);
                    long bytes = GC.GetAllocatedBytesForCurrentThread() - allocated;
                    Console.WriteLine($"hover {round}-{i} {elapsed.TotalMilliseconds:F3} {bytes} {effect}");
                    effect = 3;
                    Marshal.ThrowExceptionForHR(drop(data, 0, pt, ref effect));
                }
                finally { Marshal.Release(data); }
                for (int j = 0; j < 100 && (File.Exists(source) || !File.Exists(dest)); j++) await Task.Delay(50);
                if (File.Exists(source) || !File.Exists(dest) || new FileInfo(dest).Length != 0)
                    throw new Exception($"move failed {round}-{i}");
                await Task.Delay(400);
                Sample($"drop-{round}-{i}");
                var moved = new FileInfo(dest);
                if (!moved.Exists || moved.Length != 0 || moved.LinkTarget != null)
                    throw new Exception("Unexpected fixture contents");
                moved.Delete();
                await Task.Delay(300);
            }
            for (int j = 1; j <= 4; j++) { await Task.Delay(5000); Sample($"idle-{round}-{j*5}"); }
            if (round >= 4)
                for (int j = 1; j <= 10; j++)
                {
                    await Task.Delay(10000);
                    Sample($"tail-{round}-{20+j*10}");
                }
        }
    }
}
