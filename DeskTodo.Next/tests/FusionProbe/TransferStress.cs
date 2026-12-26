#nullable enable annotations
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
    [DllImport("user32.dll")] static extern uint GetGuiResources(nint process, uint flags);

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

    static readonly bool LeaveOnly = Environment.GetEnvironmentVariable("DESKTODO_DIAGNOSTIC_LEAVE") == "1";
    static readonly Process Self = Process.GetCurrentProcess();
    static readonly Stopwatch Clock = Stopwatch.StartNew();
    static void Sample(string phase)
    {
        Self.Refresh();
        Console.WriteLine(FormattableString.Invariant($"sample {Clock.Elapsed.TotalSeconds:F2} {phase} {Self.PrivateMemorySize64 / 1048576d:F2} {GC.GetTotalMemory(false) / 1048576d:F2} {Self.TotalProcessorTime.TotalMilliseconds:F1} {Self.HandleCount}"));
    }
    internal static int Run(string root, bool visuals = false, bool files = false)
    {
        bool restart = visuals && Environment.GetCommandLineArgs().Contains("--test-file-recovery") &&
            Environment.GetCommandLineArgs().Contains("--verify-restart");
        if (!DeskBoxDataPathService.Current.IsDevelopmentRoot ||
            !File.Exists(Path.Combine(root, "data", restart ? "file-widgets.imported.json" : "file-widgets.pending.json"))) return 46;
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
        if (restart)
        {
            if (settings.Settings.Widgets.Count != 2 || settings.Settings.Widgets.Any(w => !w.IsVisible))
                throw new Exception("Saved visibility lost between launches");
            settings.Settings.Core.SilentStartup = Environment.GetCommandLineArgs().Contains("--verify-silent");
        }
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
                    if (files) await BrowserProbe.TestWindow(app, root);
                    else if (visuals) await GridVisuals.Test(app, root);
                    else await Test(app, root);
                    Console.WriteLine(files ? "PASS file browser" : visuals ? "PASS visual fixture" :
                        LeaveOnly ? "PASS cancelled gestures without moves" : "PASS repeated mapped moves");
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
        string mapped = Path.Combine(root, "mapped");
        object? FindMappedWindow()
        {
            if (app.WidgetManager is not { } manager) return null;
            var config = app.SettingsService.Settings.Widgets.SingleOrDefault(w => w.MappedFolderPath == mapped);
            if (config == null) return null;
            var windows = (IDictionary)typeof(WidgetManager).GetField("_contentWidgets", Private)!.GetValue(manager)!;
            return windows[config.Id];
        }
        // The native handoff can finish after XAML initialization on a busy machine.
        object? window = FindMappedWindow();
        for (int retry = 0; window == null && retry < 180; retry++)
        {
            await Task.Delay(250);
            window = FindMappedWindow();
        }
        if (window == null) throw new Exception("Mapped test widget did not finish starting");
        var targets = (Dictionary<nint, NativeDropTarget>)window.GetType().GetField("_nativeFileDropTargets", Private)!.GetValue(window)!;
        // Deferred OLE registration may still be pending when multiple test
        // processes start together. Wait on the UI thread without blocking it.
        for (int retry = 0; targets.Count == 0 && retry < 180; retry++)
            await Task.Delay(250);
        if (targets.Count == 0) throw new Exception("Mapped grid did not register an OLE drop target");
        var pair = targets.First();
        if (!GetWindowRect(pair.Key, out var area)) throw new Exception("No bounds");
        Point pt = new() { X = area.right - 50, Y = area.bottom - 50 };
        T Callback<T>(string name) where T: Delegate => typeof(NativeDropTarget).GetMethod(name, Private)!.CreateDelegate<T>(pair.Value);
        var enter = Callback<Drag>("OnDragEnter");
        var over = Callback<Over>("OnDragOver");
        var drop = Callback<Drag>("OnDrop");
        var leave = LeaveOnly ? Callback<Func<int>>("OnDragLeave") : null;
        if (LeaveOnly) Console.WriteLine("diagnostic drag leave only, no transfers");
        var busy = Callback<Func<bool>>("IsImportBusy");
        Sample("start");
        // Four bursts separated by idle windows, then a longer uninterrupted
        // run in the same process. Cross the 120-second cooldown in each phase.
        bool extended = int.TryParse(Environment.GetEnvironmentVariable("DESKTODO_STRESS_ROUNDS"), out int rounds)
            && rounds > 0;
        rounds = extended ? Math.Clamp(rounds, 1, 20) : 5;
        bool refs = extended && Environment.GetEnvironmentVariable("DESKTODO_STRESS_REFS") == "1";
        var rows = refs ? GridVisuals.Elements(((Microsoft.UI.Xaml.Window)window).Content)
            .OfType<Microsoft.UI.Xaml.Controls.GridView>().First(g => g.Name == "ItemsGrid") : null;
        var tracked = new List<WeakReference>();
        var cells = new List<WeakReference>();
        var huds = new List<WeakReference>();
        void TrackHud()
        {
            var service = typeof(FileService).Assembly.GetType("DeskBox.Services.DesktopToastHudService", true)!;
            var shared = service.GetProperty("Shared")!.GetValue(null);
            if (service.GetField("_window", Private)!.GetValue(shared) is { } hud)
            {
                if (!huds.Any(w => ReferenceEquals(w.Target, hud))) huds.Add(new WeakReference(hud));
                Console.WriteLine($"receipt visible={hud.GetType().GetField("_isShown", Private)!.GetValue(hud)} unique={huds.Count}");
            }
        }
        void ObserveRecovery(string stage)
        {
            object? Field(string name) => typeof(DeskBox.App).GetField(name, Private)?.GetValue(app);
            Console.WriteLine($"observation {stage} enabled={Field("_observeGrowth")} burstHandles={Field("_postBurstHandles")} confirmedOnce={Field("_postBurstSeen")} managedBase={Field("_settledManagedBytes")} privateBase={Field("_settledPrivateBytes")}");
        }
        void Inspect(int round)
        {
            ObserveRecovery(round.ToString());
            ResourceSnapshot.Sample(round.ToString());
            Self.Refresh();
            ProcessMemorySample.Log(round, Self);
            int items = tracked.Count(t => t.IsAlive);
            int containers = cells.Count(t => t.IsAlive);
            int timers = 0, retained = 0;
            foreach (var weak in huds)
            {
                if (weak.Target is not { } hud) continue;
                foreach (var field in hud.GetType().GetFields(Private))
                {
                    if (field.FieldType == typeof(DispatcherQueueTimer) &&
                        field.GetValue(hud) is DispatcherQueueTimer timer && timer.IsRunning) timers++;
                    if ((field.Name is "_currentActionCallback" or "_currentDismissCallback" or "_shownReceipt")
                        && field.GetValue(hud) != null) retained++;
                }
            }
            var gc = GC.GetGCMemoryInfo();
            var kinds = typeof(FileService).GetProperty("ShellKindCacheEntryCount", BindingFlags.Static | BindingFlags.NonPublic)?.GetValue(null);
            Console.WriteLine($"resources {round} kinds={kinds} hud={huds.Count(t => t.IsAlive)}/{huds.Count} activeTimers={timers} callbacksOrReceipt={retained} items={items}/{tracked.Count} containers={containers}/{cells.Count} " +
                $"gdi={GetGuiResources(Self.Handle,0)} user={GetGuiResources(Self.Handle,1)} threads={Self.Threads.Count} " +
                $"pending={gc.FinalizationPendingCount} pinned={gc.PinnedObjectsCount} committed={gc.TotalCommittedBytes}");
        }
        bool fast = extended && Environment.GetEnvironmentVariable("DESKTODO_FAST_DIAGNOSTIC") == "1";
        // Isolate parts of a move in the disposable profile. This diagnostic
        // mode deliberately changes GC timing and never produces release metrics.
        string isolate = fast && refs ? Environment.GetEnvironmentVariable("DESKTODO_ISOLATE_IMPORT") ?? "" : "";
        if (isolate.Length != 0)
        {
            if (isolate is not ("full" or "no-receipt" or "no-grid" or "no-transitions"))
                throw new ArgumentException(nameof(isolate));
            if (isolate == "no-receipt") app.SettingsService.Settings.DragOutResultHintEnabled = false;
            if (isolate == "no-grid") rows!.Visibility = Microsoft.UI.Xaml.Visibility.Collapsed;
            if (isolate == "no-transitions") rows!.ItemContainerTransitions.Clear();
            Console.WriteLine($"diagnostic isolate={isolate} forced collection after each burst");
        }
        if (refs) Inspect(0);
        int hovers = fast && int.TryParse(Environment.GetEnvironmentVariable("DESKTODO_DIAGNOSTIC_HOVERS"), out int requested)
            ? Math.Clamp(requested, 1, 120) : 120;
        if (fast) Console.WriteLine($"diagnostic shortened intervals hovers={hovers}");
        var payload = new byte[extended ? 128 * 1024 : 0];
        var random = new Random(4787);
        // Keep the same file size and random content sequence when testing
        // whether growth depends on the number of distinct file names.
        string? repeatedLeaf = extended && Environment.GetEnvironmentVariable("DESKTODO_STRESS_REUSE_PATH") == "1"
            ? $"drop-{Guid.NewGuid():N}.txt" : null;
        if (repeatedLeaf != null) Console.WriteLine("path mode repeated");
        for (int round = 1; round <= rounds; round++)
        {
            for (int i = 1; i <= (extended ? 120 : round == 5 ? 36 : 6); i++)
            {
                string leaf = repeatedLeaf ?? $"drop-{Guid.NewGuid():N}.txt";
                string source = Path.Combine(root, "desktop", leaf), dest = Path.Combine(mapped, leaf);
                random.NextBytes(payload);
                using (var stream = File.Open(source, FileMode.CreateNew)) stream.Write(payload);
                nint data = Data(source);
                try
                {
                    uint effect = 3;
                    // Explicit Shift+drag tests a move independently of the test
                    // drive's default external-source copy protection.
                    const uint shift = 0x0004;
                    const uint dragging = shift | 1;
                    Marshal.ThrowExceptionForHR(enter(data, dragging, pt, ref effect));
                    long allocated = GC.GetAllocatedBytesForCurrentThread();
                    long start = Stopwatch.GetTimestamp();
                    for (int j = 0; j < hovers; j++)
                    {
                        effect = 3;
                        pt.X = area.right - 50 - j % 6;
                        Marshal.ThrowExceptionForHR(over(dragging, pt, ref effect));
                    }
                    var elapsed = Stopwatch.GetElapsedTime(start);
                    long bytes = GC.GetAllocatedBytesForCurrentThread() - allocated;
                    Console.WriteLine($"hover {round}-{i} {elapsed.TotalMilliseconds:F3} {bytes} {effect}");
                    effect = 3;
                    if (leave != null) Marshal.ThrowExceptionForHR(leave());
                    else Marshal.ThrowExceptionForHR(drop(data, shift, pt, ref effect));
                }
                finally { Marshal.Release(data); }
                if (leave != null)
                {
                    // Separate OLE and hover costs from the import, undo receipt
                    // and mapped-folder refresh. Do not count cancellations as moves.
                    await Task.Delay(fast ? 120 : 400);
                    if (busy() || File.Exists(dest) || !File.ReadAllBytes(source).AsSpan().SequenceEqual(payload))
                        throw new Exception("Cancelled gesture changed the fixture");
                    File.Delete(source);
                    Sample($"cancel-{round}-{i}");
                    await Task.Delay(fast ? 120 : 300);
                    continue;
                }
                for (int j = 0; j < 100 && (File.Exists(source) || !File.Exists(dest)); j++) await Task.Delay(50);
                if (File.Exists(source) || !File.Exists(dest) || new FileInfo(dest).Length != payload.Length)
                    throw new Exception($"move failed {round}-{i}");
                // A move can be visible on disk while reconciliation and the
                // undo receipt are still in flight. Serialize completed gestures.
                for (int j = 0; j < 200 && busy(); j++) await Task.Delay(50);
                if (busy()) throw new Exception($"import still busy {round}-{i}");
                await Task.Delay(fast ? 120 : 400);
                if (refs && i == 2) TrackHud();
                Sample($"drop-{round}-{i}");
                if (refs && i % 60 == 0) ResourceSnapshot.Sample($"drop-{round}-{i}");
                var moved = new FileInfo(dest);
                if (!moved.Exists || moved.Length != payload.Length || moved.LinkTarget != null ||
                    (extended && !File.ReadAllBytes(dest).AsSpan().SequenceEqual(payload)))
                    throw new Exception("Unexpected fixture contents");
                if (refs)
                {
                    for (int index = 0; index < rows!.Items.Count; index++)
                    {
                        if (rows.Items[index] is not DeskBox.Models.WidgetItem item || item.Path != dest) continue;
                        tracked.Add(new WeakReference(item));
                        if (rows.ContainerFromIndex(index) is { } cell) cells.Add(new WeakReference(cell));
                        break;
                    }
                }
                moved.Delete();
                await Task.Delay(fast ? 120 : 300);
            }
            if (isolate.Length != 0)
            {
                await Task.Delay(5700);
                if (isolate == "no-receipt" && huds.Count != 0) throw new Exception("Receipt still active");
                if (isolate == "no-grid" && rows!.Visibility != Microsoft.UI.Xaml.Visibility.Collapsed)
                    throw new Exception("Grid was re-enabled");
                Sample($"before-{round}");
                var reclaim = typeof(FileService).Assembly.GetType("DeskBox.Services.MemoryReclaimer")!
                    .GetMethod("TryCollect", BindingFlags.NonPublic | BindingFlags.Static)!;
                var result = await Task.Run(() => reclaim.Invoke(null, new object[] { "probe-only", true, true }));
                if (result?.GetType().GetProperty("Status")?.GetValue(result)?.ToString() != "Completed")
                    throw new Exception("Diagnostic collect failed: " + result);
                await Task.Delay(1300);
                Sample($"retained-{round}");
                Inspect(round);
                continue;
            }
            for (int j = 1; j <= 4; j++) { await Task.Delay(5000); Sample($"idle-{round}-{j*5}"); }
            if (!fast && (extended || round >= 4))
                for (int j = 1; j <= 10; j++)
                {
                    await Task.Delay(10000);
                    Sample($"tail-{round}-{20+j*10}");
                }
            if (refs) Inspect(round);
        }
        // Leave the same window and process alive after the last file. No
        // diagnostic collections until the entire recovery interval is over.
        if (extended && int.TryParse(Environment.GetEnvironmentVariable("DESKTODO_RECOVERY_MINUTES"), out int minutes))
        {
            minutes = Math.Clamp(minutes, 0, 240);
            for (int step = 1; step <= minutes * 2; step++)
            {
                await Task.Delay(30000);
                if (refs && (step % 10 == 0 || step == minutes * 2))
                {
                    string stage = $"recovery-{step * 30}";
                    ResourceSnapshot.Sample(stage);
                    ObserveRecovery(stage);
                }
                Self.Refresh();
                Console.WriteLine(FormattableString.Invariant($"recovery {step * 30} {Self.PrivateMemorySize64 / 1048576d:F2} {GC.GetTotalMemory(false) / 1048576d:F2} {Self.TotalProcessorTime.TotalMilliseconds:F1} {Self.HandleCount}"));
            }
        }
        if (refs)
        {
            long live = await Task.Run(() => GC.GetTotalMemory(true));
            await Task.Delay(5000);
            Console.WriteLine($"diagnostic live={live}");
            Inspect(-1);
        }
    }
}
