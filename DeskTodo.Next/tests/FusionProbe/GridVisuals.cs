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

    static IEnumerable<FrameworkElement> Elements(DependencyObject root)
    {
        if (root is FrameworkElement e) yield return e;
        for (int i = 0; i < VisualTreeHelper.GetChildrenCount(root); i++)
            foreach (var item in Elements(VisualTreeHelper.GetChild(root, i))) yield return item;
    }

    static async Task Snapshot(UIElement content, string name)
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

    public static async Task Test(DeskBox.App app, string root)
    {
        string folder = Path.Combine(root, "mapped");
        foreach (var name in new[] { "项目文档", "参考资料", "Homeassistant", "notebookllm", "设计素材", "开发工具", "会议记录", "培训", "学习笔记", "资料归档", "下载" })
            Directory.CreateDirectory(Path.Combine(folder, name));
        await Task.Delay(10500);
        var manager = app.WidgetManager ?? throw new Exception("No manager");
        var windows = (IDictionary)typeof(WidgetManager).GetField("_contentWidgets",
            BindingFlags.Instance | BindingFlags.NonPublic)!.GetValue(manager)!;
        var config = app.SettingsService.Settings.Widgets.Single(w => w.MappedFolderPath == folder);
        var window = (Window)windows[config.Id]!;
        var handle = WinRT.Interop.WindowNative.GetWindowHandle(window);
        var rootView = window.Content;
        var items = Elements(rootView).OfType<GridView>().First(g => g.Name == "ItemsGrid");
        var badge = Elements(rootView).OfType<Border>().SingleOrDefault(e => e.Name == "FileCountBadge");
        var count = badge?.Child as TextBlock;
        var title = Elements(rootView).OfType<TextBlock>().First(e => e.Name == "TitleText");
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
            Directory.Delete(temp);
            await Expect(12);
            var file = Path.Combine(folder, $"probe-{Guid.NewGuid():N}.txt");
            using (File.Open(file, FileMode.CreateNew)) { }
            await Expect(13);
            File.Delete(file);
            await Expect(12);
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
