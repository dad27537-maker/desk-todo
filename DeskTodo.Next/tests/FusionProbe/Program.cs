using System.Reflection;
using System.Collections.ObjectModel;
using System.Collections.Specialized;
using System.Runtime.CompilerServices;
using System.Runtime.Loader;
using DeskBox.Services;
using DeskBox.Models;
using Windows.Graphics;
using Microsoft.UI.Dispatching;
class Probe
{
    static int failed;
    const BindingFlags All = BindingFlags.Instance | BindingFlags.Static | BindingFlags.Public | BindingFlags.NonPublic;
    static void Check(bool ok, string s) { Console.WriteLine((ok ? "PASS " : "FAIL ") + s); if (!ok) failed++; }
    static void Run(string name, Action a) { try { a(); } catch (Exception e) { Console.WriteLine("ERROR " + name + " " + e.GetBaseException()); failed++; } }
    [STAThread]
    static int Main()
    {
        AssemblyLoadContext.Default.Resolving += (ctx, name) => { var p = Path.Combine(AppContext.BaseDirectory, name.Name + ".dll"); return File.Exists(p) ? ctx.LoadFromAssemblyPath(p) : null; };
        return Tests();
    }
    [MethodImpl(MethodImplOptions.NoInlining)]
    static WeakReference TemporaryTransferMemory()
    {
        var buffer = new byte[16 * 1024 * 1024];
        buffer.AsSpan().Fill(1);
        return new WeakReference(buffer);
    }
    static int Tests()
    {
        string data = Environment.GetEnvironmentVariable("DESKTODO_DATA_ROOT")!;
        string root = Path.GetDirectoryName(data)!;
        string qa = Path.GetFullPath(Path.Combine(AppContext.BaseDirectory, ".."));
        if (!root.StartsWith(qa + @"\", StringComparison.OrdinalIgnoreCase) || !root.EndsWith("unified-fixture")) return 44;
        string profile = Path.Combine(root, Environment.GetCommandLineArgs().Contains("--test-file-recovery")
            ? "profile-startup" : "profile-" + Guid.NewGuid().ToString("N"));
        typeof(DeskBoxDataPathService).GetProperty("TestRootOverride", All)!.SetValue(null, profile);
        if (!DeskBoxDataPathService.Current.DataDirectory.StartsWith(profile, StringComparison.OrdinalIgnoreCase)) return 45;
        var asm = typeof(SettingsService).Assembly;
        if (Environment.GetCommandLineArgs().Contains("--open-fixture")) return DialogProbe.Show(false, root);
        if (Environment.GetCommandLineArgs().Contains("--save-fixture")) return DialogProbe.Show(true, root);
        if (Environment.GetCommandLineArgs().Contains("--folder-fixture")) return DialogProbe.Show(false, root, true);
        if (Environment.GetCommandLineArgs().Contains("--files") || Environment.GetCommandLineArgs().Contains("--browser-idle"))
            return TransferStress.Run(root, files: true);
        if (Environment.GetCommandLineArgs().Contains("--stress")) return TransferStress.Run(root);
        if (Environment.GetCommandLineArgs().Contains("--grid-visuals")) return TransferStress.Run(root, true);
        if (Environment.GetCommandLineArgs().Contains("--layers")) { Run("layers", Layers.Test); return failed; }
        Run("file list updates", () =>
        {
            var reconcile = asm.GetType("DeskBox.ViewModels.WidgetViewModel")!
                .GetMethod("ReconcileRenderWindowPrefix", All)!
                .CreateDelegate<Action<IEnumerable<WidgetItem>, ObservableCollection<WidgetItem>, int, int>>();
            var items = Enumerable.Range(0, 1025).Select(_ => new WidgetItem()).ToArray();
            var rows = new ObservableCollection<WidgetItem>(items.Take(1024));
            int moves = 0, adds = 0, removes = 0;
            rows.CollectionChanged += (_, e) =>
            {
                switch (e.Action)
                {
                    case NotifyCollectionChangedAction.Move: moves++; break;
                    case NotifyCollectionChangedAction.Add: adds++; break;
                    case NotifyCollectionChangedAction.Remove: removes++; break;
                    default: throw new Exception("Unexpected reset or replacement");
                }
            };
            var tail = items[1..1024];
            reconcile(tail, rows, 1024, tail.Length);
            Console.WriteLine($"first removal moves={moves} adds={adds} removes={removes}");
            Check(rows.SequenceEqual(tail) && removes == 1 && moves == 0 && adds == 0,
                "removing first of 1024 files does not move 1023 surviving cells");
            reconcile(items, rows, 1024, items.Length);
            moves = adds = removes = 0;
            reconcile(items[1..], rows, 1024, 1024);
            Check(rows.SequenceEqual(items.Skip(1)) && adds == 1 && removes == 1 && moves == 0,
                "full grid removes one and reveals one without moving other rows");
            moves = adds = removes = 0;
            reconcile(items[1..], rows, 1024, 1024);
            Check(moves + adds + removes == 0, "watcher replay causes no list updates");
            var random = new Random(553);
            for (int i = 0; i < 500; i++)
            {
                var order = items.Take(72).OrderBy(_ => random.Next()).Take(random.Next(73)).ToArray();
                int budget = random.Next(80);
                reconcile(order, rows, budget, order.Length);
                if (!rows.SequenceEqual(order.Take(budget))) throw new Exception($"wrong order at iteration {i}");
            }
            Check(true, "500 mixed insert/remove/reorder and prefix budget changes");
        });
        Run("grid widths", () =>
        {
            var fit = asm.GetType("DeskBox.Services.FileWidgetIconLayout")!.GetMethod("FitColumnWidth", All)!
                .CreateDelegate<Func<double, double, double, double>>();
            foreach (double scale in new[] { 1, 1.25, 1.5, 1.75, 2 })
            {
                foreach (double cell in new[] { 53, 74, 85, 113 })
                for (int px = 75; px < 3000; px++)
                {
                    double viewport = px / scale, width = fit(viewport, cell, scale);
                    int columns = (int)Math.Floor(viewport / cell + 1e-7);
                    if (width < cell || Math.Floor(viewport / width + 1e-7) != columns ||
                        (columns > 0 && (viewport - width * columns) * scale > columns + 1e-6))
                        throw new Exception($"Invalid grid {px}px cell={cell} scale={scale} width={width}");
                }
                Check(true, $"whole columns preserved through resize scale={scale}");
            }
        });
        Run("display notifications", () =>
        {
            var refresh = typeof(DisplayAreaWatcherService).GetMethod("ShouldRefreshWallpaper", All)!
                .CreateDelegate<Func<uint, nuint, bool, bool>>();
            var environment = typeof(DisplayAreaWatcherService).GetMethod("IsEnvironmentSettingChange", All)!
                .CreateDelegate<Func<uint, nint, bool>>();
            nint section = System.Runtime.InteropServices.Marshal.StringToHGlobalUni("Environment");
            try
            {
                Check(environment(0x1A, section) && !refresh(0x1A, 0, environment(0x1A, section)),
                    "environment sync avoids desktop material rebind");
                Check(!environment(0x7E, section) && refresh(0x7E, 0, false) &&
                    refresh(0x1A, 0x14, false) && refresh(0x1A, 0x43, false) &&
                    refresh(0x1A, 0, environment(0x1A, 0)) && refresh(0x031A, 0, false),
                    "display, wallpaper, high contrast and theme refresh preserved");
            }
            finally { System.Runtime.InteropServices.Marshal.FreeHGlobal(section); }
        });
        Run("transfer resources", () =>
        {
            var growth = asm.GetType("DeskBox.App")!.GetMethod("HasTransferMemoryGrowth", All)!
                .CreateDelegate<Func<long, long, bool>>();
            const long MiB = 1024 * 1024;
            Check(!growth(0, 150 * MiB) && !growth(120 * MiB, 127 * MiB) &&
                growth(120 * MiB, 128 * MiB), "idle transfer cleanup requires settled baseline and significant growth");
            var residual = asm.GetType("DeskBox.App")!.GetMethod("HasPostBurstGrowth", All)!
                .CreateDelegate<Func<int, int, long, long, bool>>();
            Check(!residual(0, 1600, 5 * MiB, 7 * MiB) &&
                  !residual(1600, 1603, 5 * MiB, 7 * MiB) &&
                  !residual(1600, 1621, 5 * MiB, 5 * MiB) &&
                  !residual(1600, 1621, 0, 7 * MiB) &&
                  residual(1600, 1608, 5 * MiB, 6 * MiB),
                  "post-burst check requires valid baselines, handle and managed growth together");
            var nativePass = asm.GetType("DeskBox.App")!.GetMethod("CanOptimizeTransferHeaps", All)!
                .CreateDelegate<Func<long, long, long, bool>>();
            Check(!nativePass(120 * MiB, 127 * MiB, 35000) &&
                !nativePass(120 * MiB, 140 * MiB, 29999) &&
                nativePass(120 * MiB, 128 * MiB, 30000), "native heap pass respects growth and minimum interval");
            var activity = asm.GetType("DeskBox.Services.MemoryCleanupActivitySnapshot")!;
            var busy = asm.GetType("DeskBox.App")!.GetMethod("TransferSurfaceBusy", All)!;
            bool Blocked(bool quiet, bool dragging = false, bool visual = false, bool settings = false)
            {
                object snapshot = Activator.CreateInstance(activity, All, null,
                    new object[] { true, dragging, settings, false, false, true, true, false }, null)!;
                return (bool)busy.Invoke(null, new object[] { snapshot, visual, quiet })!;
            }
            Check(!Blocked(true) && Blocked(false), "parked pointer permits collection only after input goes quiet");
            Check(Blocked(true, dragging: true) && Blocked(true, visual: true) &&
                Blocked(true, settings: true), "active gesture, animation or settings still block idle collection");
            var type = asm.GetType("DeskBox.Services.HoverVolumeCache")!;
            var instance = Activator.CreateInstance(type, true)!;
            var resolve = type.GetMethod("Resolve", All)!
                .CreateDelegate<Func<IReadOnlyList<string>, string, TimeSpan, bool>>(instance);
            var clear = type.GetMethod("Clear", All)!.CreateDelegate<Action>(instance);
            object Entry() => type.GetField("_entry", All)!.GetValue(instance);
            var sources = Enumerable.Range(0, 32).Select(i => Path.Combine(root, $"probe-{i}")).ToArray();
            var hover = TimeSpan.FromMilliseconds(80);
            var commit = TimeSpan.FromMilliseconds(1500);
            bool first = resolve(sources, root, hover);
            var initial = Entry();
            Check(initial != null && resolve(sources, root, hover) == first &&
                ReferenceEquals(initial, Entry()), "repeat hover reuses the same immutable snapshot");
            resolve(sources, profile, hover);
            Check(!ReferenceEquals(initial, Entry()), "changing hover folder invalidates volume result");
            var previous = Entry();
            resolve(sources.ToArray(), profile, hover);
            Check(!ReferenceEquals(previous, Entry()), "a new source snapshot invalidates volume result");
            clear();
            resolve(sources, root, commit);
            Check(Entry() == null, "drop budget bypasses and does not populate hover cache");
            resolve(sources, root, hover);
            previous = Entry();
            Thread.Sleep(275);
            resolve(sources, root, hover);
            Check(!ReferenceEquals(previous, Entry()), "hover cache expires during a long drag");
            void Measure(string name, bool reuse)
            {
                long start = GC.GetAllocatedBytesForCurrentThread();
                var watch = System.Diagnostics.Stopwatch.StartNew();
                for (int i = 0; i < 500; i++)
                {
                    if (!reuse) clear();
                    resolve(sources, root, hover);
                }
                long bytes = GC.GetAllocatedBytesForCurrentThread() - start;
                Console.WriteLine($"hover probe {name} calls=500 paths=32 ms={watch.Elapsed.TotalMilliseconds:F2} bytes={bytes}");
            }
            Measure("uncached", false);
            Measure("cached", true);
            clear();
            Check(Entry() == null, "ending drag releases source and destination references");
        });
        Run("transfer reclamation", () =>
        {
            // Exercise native heap optimization and the actual cooldown in
            // the isolated probe only; report the measured bytes separately.
            var reclaimer = asm.GetType("DeskBox.Services.MemoryReclaimer")!;
            var collect = reclaimer.GetMethod("TryCollect", All)!;
            var junk = TemporaryTransferMemory();
            var result = collect.Invoke(null, new object[] { "qa-transfer", false, true })!;
            Console.WriteLine($"isolated reclaim {result}");
            Check((bool)result.GetType().GetProperty("Executed", All)!.GetValue(result)! &&
                !junk.IsAlive, "idle reclamation releases unreachable batches");
            var epoch = reclaimer.GetProperty("CompletedReclaimEpoch", All)!;
            long previousEpoch = (long)epoch.GetValue(null)!;
            reclaimer.GetMethod("TryOptimizeIdleHeaps", All)!.Invoke(null, null);
            Check(previousEpoch == (long)epoch.GetValue(null)!,
                "native-only heap pass does not announce a full collection");
            var again = collect.Invoke(null, new object[] { "qa-transfer", false, true })!;
            Check(again.GetType().GetProperty("Status", All)!.GetValue(again)!.ToString() == "SkippedCooldown",
                "another transfer cannot force repeated collections within the cooldown");
        });
        Run("drop", () =>
        {
            var m = asm.GetType("DeskBox.Helpers.FileDropIntentPolicy")!.GetMethod("ResolveMappedTransfer")!;
            foreach (var t in new[] { ("Move", false, false, false, false), ("Copy", true, false, false, false), ("Move", false, true, false, false), ("Shortcut", false, false, true, false), ("Copy", false, false, false, true) })
            {
                var args = m.GetParameters().Select(p => p.DefaultValue).ToArray();
                args[0] = true; args[1] = false; args[2] = t.Item2; args[3] = t.Item3; args[4] = true; args[7] = t.Item4; args[11] = t.Item5;
                var got = m.Invoke(null, args); Check(got.ToString() == t.Item1, "drop " + t + " => " + got);
            }
        });
        Run("organize", () =>
        {
            var classifier = new DesktopOrganizationClassifier();
            foreach (var t in new[] { ("a.pdf", "Documents"), ("b.png", "Images"), ("c.lnk", "Shortcuts"), ("d.zip", "Packages"), ("e.mp4", "Media") })
            {
                var r = classifier.Classify(t.Item1); Check(r.CategoryId == t.Item2, t.Item1 + " => " + r.CategoryId);
            }
        });
        Run("screens", () =>
        {
            Console.WriteLine("detected displays=" + WidgetScreenCatalog.Capture().Count);
            var cfg = new WidgetConfig { Width = 320, Height = 200, PositionAnchor = "LeftTop", PositionMarginX = 48, PositionMarginY = 50, BoundScreenId = "secondary", PositionMonitorStableId = "secondary", ScreenBindingMode = WidgetScreenBindingMode.Pinned, BoundsCoordinateVersion = WidgetConfig.CurrentBoundsCoordinateVersion };
            var a = new RectInt32(0, 0, 1920, 1040); var b = new RectInt32(-1600, 0, 1600, 900);
            var m = typeof(WidgetPositioningService).GetMethod("ResolveBoundsForTestWithScreens", All)!;
            RectInt32 Resolve(bool connected)
            {
                var monitors = new List<(RectInt32, string, string, bool)> { (a, "DISPLAY1", "primary", true) };
                if (connected) monitors.Add((b, "DISPLAY2", "secondary", false));
                return (RectInt32)m.Invoke(null, new object[] { cfg, a, monitors, (Func<RectInt32, double>)(r => r.X < 0 ? 1.5 : 1) })!;
            }
            var first = Resolve(true); var off = Resolve(false); var back = Resolve(true);
            Check(first.X < 0 && first.Width == 480 && first.X == back.X && first.Y == back.Y && cfg.BoundScreenId == "secondary", "hotplug x=" + first.X + "/" + off.X + "/" + back.X + " width=" + first.Width);
        });
        Run("menu", () =>
        {
            var s = new SettingsService();
            var app = (DeskBox.App)RuntimeHelpers.GetUninitializedObject(typeof(DeskBox.App));
            var type = typeof(DeskBox.App);
            type.GetProperty("LocalizationService", All)!.SetValue(app, new LocalizationService(s));
            type.GetProperty("SettingsService", All)!.SetValue(app, s);
            var entries = (System.Collections.IEnumerable)type.GetMethod("BuildTrayMenuEntries", All).Invoke(app, null);
            var ids = new List<int>();
            foreach (var entry in entries)
            {
                int id = (int)entry.GetType().GetProperty("CommandId").GetValue(entry);
                if (id != 0) { ids.Add(id); Console.WriteLine("menu " + id + " " + entry.GetType().GetProperty("Text").GetValue(entry)); }
            }
            Check(ids.Distinct().Count() == ids.Count && new[] { 1, 2, 3, 4, 6, 7, 9, 3003, 3008, 3009, 3015, 3115, 3001, 3004, 3005, 3016, 3010, 3012, 3013, 3023, 3021, 3022, 3011, 3020, 3120 }.All(ids.Contains) && !ids.Contains(3121), "combined tray entries");
        });
        Run("file browser", () => BrowserProbe.TestFiles(root, Check));
        Run("features", () =>
        {
            var factory = new WidgetContentFactory(new LocalizationService(new SettingsService()));
            foreach (var entry in factory.GetDescriptors()) Console.WriteLine("feature " + entry.WidgetKind + " available=" + entry.IsAvailable + " implemented=" + entry.HasImplementedContent);
            foreach (var entry in new[] { WidgetKind.File, WidgetKind.QuickCapture, WidgetKind.Todo, WidgetKind.Glance, WidgetKind.Weather, WidgetKind.Music, WidgetKind.Clipboard, WidgetKind.Custom, WidgetKind.Search })
                Check(factory.HasImplementedContent(entry) && factory.IsAvailable(entry), "implemented and available " + entry);
        });
        Run("legacy categories", () =>
        {
            var method = typeof(DeskBox.App).GetMethod("AddDesktopRule", All);
            foreach (var kind in new[] { "文件夹", "文档", "图片", "压缩包", "快捷方式", "其他文件", "设计文件", "影音", "PDF", "文字处理", "电子表格", "演示文稿", "纯文本", "音频", "视频" })
            {
                var rules = new List<DesktopOrganizationRule>();
                var f = System.Text.Json.JsonSerializer.SerializeToElement(new { organizeCategory = kind, organizeExtensions = new string[0] });
                method.Invoke(null, new object[] { f, "legacy", rules });
                Check(rules.Count == 1, "rule " + kind + " => " + (rules.Count == 0 ? "NOT_IMPORTED" : string.Join(",", rules[0].CategoryIds.Concat(rules[0].SubtypeIds))));
            }
        });
        Run("layout", () =>
        {
            var temp = Directory.CreateDirectory(Path.Combine(root, Guid.NewGuid().ToString("N"))).FullName;
            var src = Path.Combine(temp, "native"); var bak = src + ".bak"; var dst = src + ".out";
            File.WriteAllText(src, "DESKTODO.BAK.1\npayload");
            object Call(string name, params object[] args) => typeof(DeskBox.App).GetMethod(name, All).Invoke(null, args);
            var s = new SettingsService().Settings.WidgetLayout;
            s.Widgets.Clear();
            var w = new WidgetConfig { Id = "layout01", X = 120, Y = 180, Width = 450, Height = 220, IsPositionLocked = true, MappedFolderPath = "old-private-path" };
            w.Metadata["private"] = "private-widget-payload";
            s.Widgets.Add(w);
            Call("WriteUnifiedLayout", bak, src, s);
            using (var zip = System.IO.Compression.ZipFile.OpenRead(bak))
            {
                using var reader = new StreamReader(zip.GetEntry("layout-v1.json").Open());
                var text = reader.ReadToEnd();
                Check(!text.Contains("old-private-path") && !text.Contains("private-widget-payload"), "backup excludes paths and widget payload");
            }
            w.MappedFolderPath = "new"; w.X = 13; w.IsPositionLocked = false;
            var saved = Call("ReadUnifiedLayout", bak, dst);
            Call("RestorePlacement", s, saved);
            Check(w.X == 120 && w.IsPositionLocked && w.MappedFolderPath == "new" && File.ReadAllText(src) == File.ReadAllText(dst), "restore placement without retargeting");
            Check(Call("ReadUnifiedLayout", src, dst) == null && File.ReadAllText(src) == File.ReadAllText(dst), "legacy backup");
            File.WriteAllText(bak, new string('x', 256)); bool rejected = false;
            try { Call("ReadUnifiedLayout", bak, dst); } catch (TargetInvocationException ex) when (ex.InnerException is InvalidDataException) { rejected = true; }
            Check(rejected, "reject corrupted backup");
        });
        Run("perf", () =>
        {
            var capture = typeof(WidgetPositioningService).GetMethod("CaptureBoundsResolver", All).CreateDelegate<Func<Func<WidgetConfig, RectInt32>>>();
            var list = Enumerable.Range(1, 12).Select(i => new WidgetConfig { X = i * 50, Y = 80, Width = 320, Height = 200 }).ToArray();
            var once = capture();
            Check(list.All(w => WidgetPositioningService.ResolveBoundsForCurrentTopology(w).Equals(once(w))), "batch bounds identical");
            void Measure(bool batch, int n)
            {
                using var proc = System.Diagnostics.Process.GetCurrentProcess();
                var cpu = proc.TotalProcessorTime; var watch = System.Diagnostics.Stopwatch.StartNew();
                var allocated = GC.GetAllocatedBytesForCurrentThread();
                for (int i = 0; i < n; i++)
                {
                    var resolve = batch ? capture() : WidgetPositioningService.ResolveBoundsForCurrentTopology;
                    foreach (var w in list) resolve(w);
                }
                allocated = GC.GetAllocatedBytesForCurrentThread() - allocated;
                Console.WriteLine($"batches={n} batch={batch} elapsed={watch.ElapsedMilliseconds} ms CPU={(proc.TotalProcessorTime - cpu).TotalMilliseconds} ms allocated={allocated}");
            }
            Measure(false, 2); Measure(true, 2); Measure(false, 20); Measure(true, 20);
        });
        Run("group", () =>
        {
            var list = new List<string> { "a", "b", "c" };
            var m = asm.GetType("DeskBox.Services.WidgetGroupOrder").GetMethod("MoveToTargetSlot");
            Check((bool)m.Invoke(null, new object[] { list, "a", "c" }) && string.Join("", list) == "bca", "tab reorder");
        });
        Run("transfer", () => Transfer(root).GetAwaiter().GetResult());
        Run("import", () => Import(data, root).GetAwaiter().GetResult());
        Run("watch", () => Watch(root).WaitAsync(TimeSpan.FromSeconds(20)).GetAwaiter().GetResult());
        return failed;
    }
    static async Task Transfer(string root)
    {
        var files = new FileService();
        var temp = Directory.CreateDirectory(Path.Combine(root, Guid.NewGuid().ToString("N"))).FullName;
        var desk = Directory.CreateDirectory(Path.Combine(temp, "desktop")).FullName;
        var folder = Directory.CreateDirectory(Path.Combine(desk, "项目")).FullName;
        var mapped = Directory.CreateDirectory(Path.Combine(temp, "mapped")).FullName;
        var store = Directory.CreateDirectory(Path.Combine(temp, "storage")).FullName;
        string file = Path.Combine(folder, "sample.txt"); File.WriteAllText(file, "checked");
        var moves = await files.TransferItemsWithResultAsync(new[] { folder, folder }, mapped, true);
        var next = Path.Combine(mapped, "项目");
        Check(moves.Count == 1 && !Directory.Exists(folder) && File.ReadAllText(Path.Combine(next, "sample.txt")) == "checked", "physical folder in, deduplicate source");
        await files.TransferItemsWithResultAsync(new[] { next }, desk, true);
        Check(!Directory.Exists(next) && File.ReadAllText(file) == "checked", "physical folder out");
        var source = Path.Combine(desk, "new.txt"); File.WriteAllText(source, "new");
        var inStore = Path.Combine(store, "new.txt");
        await files.TransferItemsWithResultAsync(new[] { source }, store, false);
        Check(File.Exists(source) && File.Exists(inStore), "explicit copy");
        File.WriteAllText(source, "second");
        var results = await files.TransferItemsWithResultAsync(new[] { source }, store, true);
        Check(!File.Exists(source) && results.Count == 1 && File.ReadAllText(inStore) == "new" && File.ReadAllText(results[0].DestinationPath) == "second", "same name preserves both");
        var moved = await files.TransferItemsWithResultAsync(new[] { inStore }, mapped, true);
        Check(!File.Exists(inStore) && File.Exists(Path.Combine(mapped, "new.txt")), "cross widget move");
        Check((await files.TransferItemsWithResultAsync(new[] { Path.Combine(mapped, "new.txt") }, mapped, true)).Count == 0, "same directory no duplicate");
    }
    static async Task Import(string data, string root)
    {
        var manifest = Path.Combine(data, "file-widgets.pending.json");
        var archived = Path.Combine(data, "file-widgets.imported.json");
        var app = (DeskBox.App)RuntimeHelpers.GetUninitializedObject(typeof(DeskBox.App));
        var method = typeof(DeskBox.App).GetMethod("ImportDesktopLayoutAsync", All)!;
        if (!File.Exists(manifest)) File.Copy(archived, manifest);
        var doc = System.Text.Json.Nodes.JsonNode.Parse(File.ReadAllText(manifest));
        var fence = doc["fences"][0]; fence["organizeCategory"] = "文件夹";
        fence["lastOrganizedPaths"] = new System.Text.Json.Nodes.JsonArray(Path.Combine(root, "storage", "box_a", "report.txt"));
        File.WriteAllText(manifest, doc.ToJsonString());
        Directory.CreateDirectory(Path.Combine(root, "desktop", "archive"));
        for (int i = 0; i < 2; i++)
        {
            if (!File.Exists(manifest)) File.Copy(archived, manifest);
            var s = new SettingsService(); await s.LoadAsync();
            typeof(DeskBox.App).GetProperty("SettingsService", All)!.SetValue(app, s);
            await (Task)method.Invoke(app, null)!;
            var widgets = s.Settings.Widgets;
            Console.WriteLine("import " + i + " count=" + widgets.Count + " rules=" + s.Settings.DesktopOrganizationRules.Count);
            Check(!File.Exists(manifest) && File.Exists(archived) && widgets.Count == 2 && s.Settings.DesktopOrganizationRules.Count == 1, "manifest + unique rules pass " + i);
            var w = widgets.Single(w => w.Name == "收纳测试");
            Check(w.DeskTodoRgb == 0x606060u && Math.Abs(w.DeskTodoOpacity.GetValueOrDefault() - .65) < .01 && w.DeskTodoSnapMode == 0, "preserve appearance " + i);
            Check(s.OrganizationHistory.Entries.Count(e => e.Id.StartsWith("DeskTodo-")) == 1, "unique organization history " + i);
            Check(s.OrganizationHistory.Entries.FirstOrDefault()?.CanUndo == true, "new migration preserves undo for identifiable file " + i);
            Check(w.FollowsDefaultStoragePath && w.IsCollapsed && w.IsPositionLocked && w.IsSizeLocked && w.ViewMode == ViewMode.List && w.Items.Count == 2 && Path.GetFileName(w.Items[0].Path) == "report.txt", "ordinary storage, lock, order, collapse, view " + i);
            Check(widgets.Single(w => w.Name == "映射测试").MappedFolderPath == Path.Combine(root, "mapped"), "mapping kept " + i);
            var scan = await new DesktopOrganizationScanner(new DesktopOrganizationClassifier(), () => Path.Combine(root, "desktop"), () => Path.Combine(root, "public")).ScanAsync();
            var plan = new DesktopOrganizationPlanner(new DesktopOrganizationRuleResolver()).CreatePlan(scan, Path.Combine(root, "storage"), widgets, s.Settings.DesktopOrganizationRules);
            Check(plan.Targets.Any(t => t.Items.Any(file => file.Name == "archive")), "folder rule matched " + i);
            Check(plan.NewWidgetCount == 0 && plan.Targets.Any(t => t.Items.Any(file => file.Name == "unrelated.txt")), "re-use existing widget for .txt " + i);
            var input = scan.Items.Single(x => x.Name == "unrelated.txt");
            Check(new DesktopOrganizationRuleResolver().Resolve(input, s.Settings.DesktopOrganizationRules, widgets)?.TargetWidgetId == w.Id, "imported rule used " + i);
            Check(s.Settings.KeepWidgetsVisibleOnShowDesktop, "Win+D default " + i);
            if (i == 1)
            {
                w.Metadata.Remove("DeskTodo.ImportV2"); w.Metadata.Remove("DeskTodo.Opacity");
                w.Name = "Renamed"; s.Settings.DesktopOrganizationRules.Clear();
                Check(await s.SaveCheckedAsync(false), "prepare archive upgrade");
                await (Task)method.Invoke(app, null)!;
                Check(s.Settings.Widgets.Count == 2 && w.Name == "Renamed" && w.DeskTodoOpacity.HasValue && s.Settings.DesktopOrganizationRules.Count == 1, "backfill previous import from archive without duplicate or rename");
            }
            Check(s.Settings.ManagedDropAction == "Move" && s.Settings.ManagedDragOutAction == "Move", "default in/out " + s.Settings.ManagedDropAction + "/" + s.Settings.ManagedDragOutAction);
        }
    }
    static async Task Watch(string root)
    {
        var ctrl = DispatcherQueueController.CreateOnDedicatedThread();
        var queue = ctrl.DispatcherQueue;
        var done = new TaskCompletionSource<bool>(TaskCreationOptions.RunContinuationsAsynchronously);
        queue.TryEnqueue(async () =>
        {
            try
            {
                SynchronizationContext.SetSynchronizationContext(new DispatcherQueueSynchronizationContext(queue));
                using var watcher = new FolderWatcherService(queue);
                var path = Path.Combine(root, "mapped");
                var name = Guid.NewGuid().ToString("N") + ".txt";
                var a = Path.Combine(root, "desktop", name); var b = Path.Combine(path, name);
                File.WriteAllText(a, "isolated");
                var seen = new TaskCompletionSource<bool>(TaskCreationOptions.RunContinuationsAsynchronously);
                watcher.FolderChanged += batch => { if (batch.RequiresFullReload || batch.Changes.Any(c => c.FullPath == b)) seen.TrySetResult(true); };
                await watcher.StartAsync(path);
                Check(watcher.IsWatching, "directory observer started");
                File.Move(a, b); await seen.Task.WaitAsync(TimeSpan.FromSeconds(5)); Check(!File.Exists(a) && File.Exists(b), "external move into mapping reported");
                seen = new(TaskCreationOptions.RunContinuationsAsynchronously);
                File.Move(b, a); await seen.Task.WaitAsync(TimeSpan.FromSeconds(5)); Check(!File.Exists(b) && File.Exists(a), "external move out reported");
                done.SetResult(true);
            }
            catch (Exception ex) { done.TrySetException(ex); }
        });
        await done.Task;
    }
}
