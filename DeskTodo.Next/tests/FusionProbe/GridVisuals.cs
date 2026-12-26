#nullable enable annotations
using System.Collections;
using System.Reflection;
using System.Runtime.InteropServices;
using System.Runtime.InteropServices.WindowsRuntime;
using DeskBox.Services;
using DeskBox.Models;
using Windows.Graphics;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Media;
using Microsoft.UI.Xaml.Media.Imaging;
using Windows.Graphics.Imaging;
using Windows.Storage.Streams;

// All content comes from the disposable profile created by Run.ps1.
internal static class GridVisuals
{
    [DllImport("user32.dll")]
    static extern bool SetWindowPos(nint hwnd, nint after, int x, int y, int w, int h, uint flags);

    internal static IEnumerable<FrameworkElement> Elements(DependencyObject root)
    {
        if (root is FrameworkElement e) yield return e;
        for (int i = 0; i < VisualTreeHelper.GetChildrenCount(root); i++)
            foreach (var item in Elements(VisualTreeHelper.GetChild(root, i))) yield return item;
    }

    internal static async Task Snapshot(UIElement content, string name)
    {
        var bitmap = new RenderTargetBitmap();
        await bitmap.RenderAsync(content);
        byte[] bgra = (await bitmap.GetPixelsAsync()).ToArray();
        using var output = new InMemoryRandomAccessStream();
        var encoder = await BitmapEncoder.CreateAsync(BitmapEncoder.PngEncoderId, output);
        encoder.SetPixelData(BitmapPixelFormat.Bgra8, BitmapAlphaMode.Premultiplied,
            (uint)bitmap.PixelWidth, (uint)bitmap.PixelHeight, 96, 96, bgra);
        await encoder.FlushAsync();
        output.Seek(0);
        using var reader = output.AsStreamForRead();
        using var file = File.Create(Path.Combine(AppContext.BaseDirectory, name + ".png"));
        await reader.CopyToAsync(file);
    }

    [DllImport("user32.dll")]
    static extern bool IsWindowVisible(nint hwnd);

    // Destroy only the ordinary fixture's HWND, just after the initial
    // restore pass. Never drive the user's desktop or change their layout.
    private static async Task TestStartupWindowLoss(DeskBox.App app, string root)
    {
        const BindingFlags flags = BindingFlags.Instance | BindingFlags.NonPublic;
        await Task.Delay(5500);
        var manager = app.WidgetManager ?? throw new Exception("No widget manager");
        var windows = (IDictionary)typeof(WidgetManager).GetField("_contentWidgets", flags)!.GetValue(manager)!;
        var configs = app.SettingsService.Settings.Widgets;
        var ordinary = configs.Single(w => w.FollowsDefaultStoragePath);
        var mapped = configs.Single(w => w.MappedFolderPath == Path.Combine(root, "mapped"));
        var peer = windows[mapped.Id];
        string path = ordinary.MappedFolderPath;
        if (!Path.GetFullPath(path).StartsWith(Path.GetFullPath(root) + Path.DirectorySeparatorChar,
                StringComparison.OrdinalIgnoreCase)) throw new Exception("Outside fixture");
        var before = Directory.GetFiles(path).Order().ToArray();
        bool Shown(string id) => windows[id] is Window w &&
            IsWindowVisible(WinRT.Interop.WindowNative.GetWindowHandle(w));
        if (Environment.GetCommandLineArgs().Contains("--verify-silent"))
        {
            if (windows.Count != 2 || Shown(ordinary.Id) || Shown(mapped.Id))
                throw new Exception("Silent startup was overridden");
            Console.WriteLine("PASS silent login leaves both grids hidden");
            return;
        }
        if (!Shown(ordinary.Id) || !Shown(mapped.Id)) throw new Exception("Initial windows missing");
        string marker = Path.Combine(root, "startup-grid.id");
        if (Environment.GetCommandLineArgs().Contains("--verify-restart"))
        {
            if (File.ReadAllText(marker) != ordinary.Id || configs.Count != 2 || windows.Count != 2 ||
                !before.Any(p => Path.GetFileName(p) == "report.txt"))
                throw new Exception("Wrong grid restored from profile");
            Console.WriteLine("PASS fresh process restores both grids with original ID and contents");
            return;
        }
        File.WriteAllText(marker, ordinary.Id);
        for (int pass = 1; pass <= 2; pass++)
        {
            var previous = (Window)windows[ordinary.Id]!;
            previous.Close();
            for (int i = 0; i < 60 && (ReferenceEquals(windows[ordinary.Id], previous) || !Shown(ordinary.Id)); ++i)
                await Task.Delay(100);
            if (!Shown(ordinary.Id) || ReferenceEquals(windows[ordinary.Id], previous) ||
                !ordinary.IsVisible || !ReferenceEquals(windows[mapped.Id], peer) || !Shown(mapped.Id) ||
                windows.Count != 2 || configs.Count != 2 || ordinary.MappedFolderPath != path ||
                !before.SequenceEqual(Directory.GetFiles(path).Order()))
                throw new Exception($"Lost or duplicated ordinary grid after late close {pass}, visible={ordinary.IsVisible}");
            Console.WriteLine($"PASS ordinary grid recovered after late HWND close {pass}, same folder and peer");
        }
        await Task.Delay(400);
        var reload = new SettingsService();
        await reload.LoadAsync();
        if (!reload.Settings.Widgets.Single(w => w.Id == ordinary.Id).IsVisible)
            throw new Exception("Unexpected hide persisted");
        Console.WriteLine("PASS saved visibility and ID after recovery");
        ((Window)windows[ordinary.Id]!).Close();
        await manager.SetAllWidgetsVisibleAsync(false);
        await Task.Delay(4200);
        if (Shown(ordinary.Id) || Shown(mapped.Id)) throw new Exception("Explicit hide was overridden");
        await manager.SetAllWidgetsVisibleAsync(true);
        if (!Shown(ordinary.Id) || !Shown(mapped.Id) || windows.Count != 2)
            throw new Exception("Explicit show failed after hide");
        Console.WriteLine("PASS hide cancels queued repair and explicit show restores both grids");
    }

    static void CheckStackAnimationReuse(UIElement root)
    {
        const BindingFlags flags = BindingFlags.Instance | BindingFlags.NonPublic;
        var content = Elements(root).OfType<DeskBox.Controls.WidgetContents.FileSurfaceContent>().First();
        var type = content.GetType();
        var cells = (HashSet<Border>)type.GetField("_itemSurfaces", flags)!.GetValue(content)!;
        var tile = cells.First(c => c.IsLoaded);
        var tracked = (HashSet<FrameworkElement>)type.GetField("_animatedStackElements", flags)!.GetValue(content)!;
        var restore = type.GetMethod("RestoreStackAnimationElement", flags)!;
        var visual = Microsoft.UI.Xaml.Hosting.ElementCompositionPreview.GetElementVisual(tile);
        if (tracked.Count != 0) throw new Exception("Unexpected stack animation");
        visual.Opacity = 0.75f;
        restore.Invoke(content, new object[] { tile });
        if (visual.Opacity != 0.75f) throw new Exception("Ordinary tile visual was overwritten");
        visual.Opacity = 1;
        type.GetMethod("StartStackElementAnimation", flags)!.Invoke(content, new object[]
        {
            tile, 1f, 0f, 1f, 0.96f, System.Numerics.Vector3.Zero, new System.Numerics.Vector3(0, -8, 0), 130, 0
        });
        if (!tracked.Contains(tile)) throw new Exception("Missing stack animation");
        type.GetMethod("StopAndRestoreStackAnimations", flags)!.Invoke(content, null);
        if (tracked.Count != 0 || visual.Opacity != 1 || visual.Scale != System.Numerics.Vector3.One)
            throw new Exception("Interrupted stack animation left stale visuals");
        Console.WriteLine("PASS ordinary tile untouched, interrupted stack member restored and released");
    }

    public static async Task Test(DeskBox.App app, string root)
    {
        if (Environment.GetCommandLineArgs().Contains("--test-file-recovery"))
        {
            await TestStartupWindowLoss(app, root);
            return;
        }
        string folder = Path.Combine(root, "mapped");
        foreach (var name in new[] { "项目文档", "参考资料", "Homeassistant", "notebookllm", "设计素材", "开发工具", "会议记录", "培训", "学习笔记", "资料归档", "下载" })
            Directory.CreateDirectory(Path.Combine(folder, name));
        await Task.Delay(10500);
        var manager = app.WidgetManager ?? throw new Exception("No manager");
        var windows = (IDictionary)typeof(WidgetManager).GetField("_contentWidgets",
            BindingFlags.Instance | BindingFlags.NonPublic)!.GetValue(manager)!;
        var config = app.SettingsService.Settings.Widgets.Single(w => w.MappedFolderPath == folder);
        // Window registration can precede lazy XAML creation. Re-read the
        // current window while waiting in case startup recovery replaced it.
        Window? window = null;
        GridView? items = null;
        TextBlock? title = null;
        for (int retry = 0; retry < 180; retry++)
        {
            window = windows[config.Id] as Window;
            if (window?.Content is { XamlRoot: not null } content)
            {
                items = Elements(content).OfType<GridView>().FirstOrDefault(g => g.Name == "ItemsGrid");
                title = Elements(content).OfType<TextBlock>().FirstOrDefault(t => t.Name == "TitleText");
                if (items?.IsLoaded == true && title?.IsLoaded == true && items.ItemsPanelRoot != null) break;
            }
            await Task.Delay(250);
        }
        if (window == null || items?.IsLoaded != true || title?.IsLoaded != true || items.ItemsPanelRoot == null)
            throw new TimeoutException($"Mapped grid not ready: window={window != null}, ItemsGrid={items?.IsLoaded}, TitleText={title?.IsLoaded}, panel={items?.ItemsPanelRoot != null}");
        var handle = WinRT.Interop.WindowNative.GetWindowHandle(window);
        var rootView = window.Content;
        var badge = Elements(rootView).OfType<Border>().SingleOrDefault(e => e.Name == "FileCountBadge");
        var count = badge?.Child as TextBlock;
        foreach (var screen in WidgetScreenCatalog.Capture().Take(2))
        {
            foreach (int width in new[] { 370, 215, 440 })
            {
                double scale = screen.EffectiveDpiScale;
                var bounds = new RectInt32(screen.WorkArea.X + 48, screen.WorkArea.Y + 65,
                    (int)Math.Round(width * scale), (int)Math.Round(340 * scale));
                // Keep the disposable window's saved home in sync. A raw
                // cross-screen SetWindowPos is undone by DPI recovery.
                WidgetPositioningService.UpdateConfigFromPhysicalBounds(config, bounds, screen.WorkArea);
                WidgetPositioningService.CaptureAnchor(config, bounds, screen.WorkArea);
                config.ScreenBindingMode = WidgetScreenBindingMode.Pinned;
                config.BoundScreenId = screen.StableId;
                for (int attempt = 0; attempt < 3; attempt++)
                {
                    if (!SetWindowPos(handle, 0, bounds.X, bounds.Y, bounds.Width, bounds.Height, 0x14))
                        throw new Exception("Resize failed");
                    await Task.Delay(1000);
                    if (Math.Abs(rootView.XamlRoot.RasterizationScale - scale) < 0.01 &&
                        Math.Abs(((FrameworkElement)rootView).ActualWidth - width) <= 2) break;
                }
                var panel = (ItemsWrapGrid)items.ItemsPanelRoot;
                var cells = Enumerable.Range(0, items.Items.Count)
                    .Select(i => items.ContainerFromIndex(i)).OfType<FrameworkElement>().ToArray();
                if (cells.Length < 2) throw new Exception("No file tiles");
                var points = cells.Select(c => c.TransformToVisual(items).TransformPoint(default)).ToArray();
                int columns = points.Count(p => Math.Abs(p.Y - points[0].Y) < 1);
                double gap = items.ActualWidth - points[columns - 1].X - cells[columns - 1].ActualWidth;
                Console.WriteLine($"screen={screen.Number} dpi={rootView.XamlRoot.RasterizationScale} request={width} view={items.ActualWidth:F1} cell={panel.ItemWidth:F2} columns={columns} gap={gap:F2} title={title.Text} count={count?.Text} visibility={badge?.Visibility}");
                await Snapshot(rootView, $"grid-{screen.Number}-{width}");
                if (title.ActualWidth <= 0 || Math.Abs(rootView.XamlRoot.RasterizationScale - scale) > 0.01)
                    throw new Exception("Unexpected title or scale");
                if (badge != null && (count?.Text != "12" || (width >= 370 && badge.Visibility != Visibility.Visible)))
                    throw new Exception("Invalid count");
                if (badge != null && (gap > columns + 3 || gap < -2))
                    throw new Exception("Unbalanced grid");
            }
        }
        if (badge == null) throw new Exception("No badge");
        // A maximized app on the second monitor can suspend the desktop
        // surface. Check both deferred changes on reveal and live updates.
        var host = (DeskBox.Views.ContentWidgetWindow)window;
        var temp = Path.Combine(folder, $"新增文件夹-{Guid.NewGuid():N}");
        Directory.CreateDirectory(temp);
        await Task.Delay(600);
        host.EnsureRaisedFromTrayTopMost();
        try
        {
            async Task Expect(int n)
            {
                for (int i = 0; i < 48; i++)
                {
                    if (count.Text == n.ToString() && items.Items.Count == n) return;
                    await Task.Delay(125);
                }
                throw new Exception($"Expected {n} items, grid={items.Items.Count}, badge={count.Text}");
            }
            await Expect(13);
            CheckStackAnimationReuse(rootView);
            Directory.Delete(temp);
            await Expect(12);
            var file = Path.Combine(folder, $"probe-{Guid.NewGuid():N}.txt");
            using (File.Open(file, FileMode.CreateNew)) { }
            await Expect(13);
            var adapter = window.GetType().GetProperty("CurrentContent", BindingFlags.Instance | BindingFlags.NonPublic).GetValue(window);
            var model = ((DeskBox.Controls.WidgetContents.FileWidgetContentAdapter)adapter).ViewModel;
            var auto = model.GetType().GetMethod("SetAutoStacking", BindingFlags.Instance | BindingFlags.NonPublic);
            var cache = (IDictionary)typeof(FileService).GetField("s_shellKindCache", BindingFlags.Static | BindingFlags.NonPublic).GetValue(null);
            await Task.Delay(500);
            if (cache.Contains(file)) throw new Exception("Unneeded shell metadata");
            auto.Invoke(model, new object[] { true });
            for (int i = 0; i < 50 && !model.Items.Any(x => x.Path == file && x.IsShellKindLoaded); i++) await Task.Delay(120);
            if (!model.Items.Any(x => x.Path == file && x.IsShellKindLoaded) || !cache.Contains(file))
                throw new Exception("Missing metadata after switching to automatic stacks");
            auto.Invoke(model, new object[] { false });
            File.Delete(file);
            await Expect(12);
            if (cache.Contains(file)) throw new Exception("Shell metadata retained after removal");
            Console.WriteLine("PASS shell metadata on demand, automatic grouping and cache eviction");
            Console.WriteLine("PASS live count tracks reveal, create and remove");
        }
        finally { host.RestoreDesktopLayerFromManager(); }
        var settings = (DeskBox.Views.SettingsWindow)typeof(DeskBox.App)
            .GetMethod("CreateInProcessFallbackSettingsWindow", BindingFlags.Instance | BindingFlags.NonPublic)!
            .Invoke(app, null)!;
        settings.ShowWindow();
        await Task.Delay(3000);
        var process = System.Diagnostics.Process.GetCurrentProcess();
        var start = process.TotalProcessorTime;
        await Task.Delay(5000);
        process.Refresh();
        Console.WriteLine($"settings fixture private={process.PrivateMemorySize64 / 1024} KB cpu={(process.TotalProcessorTime-start).TotalMilliseconds} ms/5s");
        var search = Elements(settings.Content).OfType<AutoSuggestBox>().First(e => e.Name == "SettingsSearchBox");
        var nav = Elements(settings.Content).OfType<NavigationView>().First(e => e.Name == "SettingsNavigationView");
        if (search.ActualWidth < 100 || nav.ActualHeight < 100) throw new Exception("Settings chrome missing");
        await Snapshot(settings.Content, "settings-general");
        settings.ShowSection("Appearance");
        await Task.Delay(700);
        if ((nav.SelectedItem as NavigationViewItem)?.Tag as string != "Appearance")
            throw new Exception("Failed to navigate to Appearance");
        await Snapshot(settings.Content, "settings-appearance");
        Console.WriteLine("PASS settings navigation and search layout");
    }
}
