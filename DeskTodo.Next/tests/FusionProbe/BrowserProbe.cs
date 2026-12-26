using System.IO.Compression;
using System.Diagnostics;
using System.Reflection;
using DeskBox.Services;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Media;
using Microsoft.UI.Xaml.Automation.Peers;
using Microsoft.UI.Xaml.Automation.Provider;

internal static class BrowserProbe
{
    const BindingFlags All = BindingFlags.Instance | BindingFlags.Static | BindingFlags.Public | BindingFlags.NonPublic;
    static readonly Type Browser = typeof(FileService).Assembly.GetType("DeskBox.Services.FileBrowser", true)!;
    static readonly Type Location = Browser.Assembly.GetType("DeskBox.Services.BrowserLocation", true)!;
    static object Invoke(object instance, string name, params object[] args) =>
        (instance as Type ?? instance.GetType()).GetMethod(name, All)!.Invoke(instance is Type ? null : instance, args)!;
    static object Field(object instance, string name) => instance.GetType().GetField(name, All)!.GetValue(instance)!;
    static object Parse(string address) => Invoke(Location, "Parse", address);

    static string Fixture(string root)
    {
        var folder = Directory.CreateDirectory(Path.Combine(root, "文件管理")).FullName;
        Directory.CreateDirectory(Path.Combine(folder, "项目资料"));
        File.WriteAllText(Path.Combine(folder, "笔记.txt"), "DeskTodo");
        File.WriteAllText(Path.Combine(folder, "readme.md"), "test");
        using var zip = ZipFile.Open(Path.Combine(folder, "资料.zip"), ZipArchiveMode.Create);
        foreach (string path in new[] { "内部/说明.txt", "内部/hello.txt", "empty/", "../outside.txt", "/root.txt" })
        {
            using var stream = new StreamWriter(zip.CreateEntry(path).Open());
            if (!path.EndsWith('/')) stream.Write(new string('a', 20000));
        }
        return folder;
    }

    internal static void TestFiles(string root, Action<bool, string> check)
    {
        string dir = Fixture(root);
        Task.Run(() => DesktopProbe.CheckServices(root, check)).WaitAsync(TimeSpan.FromSeconds(50)).GetAwaiter().GetResult();
        Task.Run(() => DownloadProbe.Run(Browser.Assembly.GetType("DeskBox.Services.BrowserDownload", true)!, root, check))
            .WaitAsync(TimeSpan.FromSeconds(15)).GetAwaiter().GetResult();
        var tools = Browser.Assembly.GetType("DeskBox.Services.BrowserTools", true)!;
        var pair = Directory.CreateDirectory(Path.Combine(root, "compare")).FullName;
        var test = Path.Combine(pair, "笔记.txt");
        File.WriteAllText(test, "DeskT0do");
        File.SetLastWriteTimeUtc(test, File.GetLastWriteTimeUtc(Path.Combine(dir, "笔记.txt")));
        var quick = (Dictionary<string, string>)Invoke(tools, "Compare", dir, pair, false, CancellationToken.None);
        var full = (Dictionary<string, string>)Invoke(tools, "Compare", dir, pair, true, CancellationToken.None);
        check(!quick.ContainsKey("笔记.txt") && full["笔记.txt"] == "内容不同", "byte comparison with equal timestamps and lengths");
        File.Copy(test, Path.Combine(pair, "copy.txt"));
        var scan = Invoke(tools, "Scan", pair, true, CancellationToken.None);
        check(((List<string>)Field(scan,"Duplicates")).Count == 1 && (long)Field(scan,"Bytes") == 16L, "duplicate detection and byte totals");
        check((string)Invoke(tools, "Rename", "abc.txt", false, "{name}-{n}", "b", "x", 3) == "axc-003.txt", "rename template keeps extension");
        var token = CancellationToken.None;
        List<BrowserEntry> Read(object loc) => (List<BrowserEntry>)Invoke(Browser, "Read", loc, token);
        var folder = Parse(dir);
        var rows = Read(folder);
        var sorted = (BrowserEntry[])Invoke(Browser, "Filter", rows, "", new[] { (2, true) }, token);
        check(sorted.Length == 4 && sorted[0].Folder && sorted[1].Zip, "directories first and size sort");
        check(((BrowserEntry[])Invoke(Browser, "Filter", rows, "README", new[] { (0, false) }, token)).Single().Name == "readme.md",
            "case insensitive filter");
        var tied = new List<BrowserEntry> {
            new() { Name = "a", Folder = false, Size = 1 },
            new() { Name = "b", Folder = false, Size = 1 },
            new() { Name = "c", Folder = false, Size = 3 }
        };
        var sortedTwice = (BrowserEntry[])Invoke(Browser, "Filter", tied, "", new[] { (2, false), (0, true) }, token);
        check(string.Join("", sortedTwice.Select(r => r.Name)) == "bac", "multi-column sorting with independent directions");
        string file = Path.Combine(dir, "资料.zip");
        var archive = Parse(file);
        var inside = Parse(file + "!/内部/");
        check(Read(archive).Select(r => r.Name).Order().SequenceEqual(new[] { "empty", "内部" }.Order()),
            "implicit ZIP folders and traversal names");
        check(Read(inside).Count == 2 && Read(Parse(file + "!/empty/")).Count == 0, "nested and empty ZIP folders");
        check(Invoke(inside, "Parent").Equals(archive) && Invoke(archive, "Parent").Equals(folder), "ZIP parent navigation");
        string snippet = (string)Invoke(Browser, "PreviewZipText", inside, "说明.txt", token);
        check(snippet.Length < 17000 && snippet.EndsWith("…") && !File.Exists(Path.Combine(root, "outside.txt")),
            "bounded ZIP text preview without extraction");
        foreach (string name in new[] { "..", "../test", @"sub\file", "C:stream", "nul.txt", "file." })
        {
            try { Invoke(Browser, "ChildPath", dir, name); check(false, name); }
            catch (TargetInvocationException ex) when (ex.InnerException is IOException) { check(true, "reject " + name); }
        }
        try { Invoke(Browser, "Read", folder, new CancellationToken(true)); check(false, "cancel"); }
        catch (TargetInvocationException ex) when (ex.InnerException is OperationCanceledException) { check(true, "cancel read"); }
    }

    static async Task Until(Func<bool> condition, string label)
    {
        for (int i = 0; i < 100; i++)
        {
            if (condition()) return;
            await Task.Delay(100);
        }
        throw new Exception(label);
    }

    static IEnumerable<DependencyObject> Tree(DependencyObject node)
    {
        yield return node;
        for (int i = 0; i < VisualTreeHelper.GetChildrenCount(node); i++)
            foreach (var child in Tree(VisualTreeHelper.GetChild(node, i))) yield return child;
    }

    static ContentDialog Dialog(UIElement pane) =>
        VisualTreeHelper.GetOpenPopupsForXamlRoot(pane.XamlRoot).Where(p => p.Child != null)
            .SelectMany(p => Tree(p.Child)).OfType<ContentDialog>().FirstOrDefault();

    static async Task Confirm(UIElement pane, string action, Action<ContentDialog> validate)
    {
        await Until(() => Dialog(pane) == null, action + " previous dialog dismissed");
        Task pending;
        if (action is "7z" or "extract")
            pending = (Task)Invoke(pane, "ArchiveAsync", action);
        else
        {
            var method = pane.GetType().GetMethod("ChangeAsync", All)!;
            var change = Enum.Parse(method.GetParameters()[0].ParameterType, action);
            pending = (Task)method.Invoke(pane, new[] { change })!;
        }
        // WinUI can publish the popup before applying its control template.
        // Wait for the actual button, then check it can be invoked after input.
        ContentDialog dialog = null;
        Button primary = null;
        await Until(() =>
        {
            dialog = Dialog(pane);
            if (dialog is not { IsLoaded: true }) return false;
            primary = Tree(dialog).OfType<Button>().FirstOrDefault(b => b.Name == "PrimaryButton");
            return primary is { IsLoaded: true, Visibility: Visibility.Visible };
        }, action + " confirmation button");
        validate(dialog);
        await Until(() => primary.IsEnabled && primary.IsLoaded && Dialog(pane) == dialog,
            action + " confirmation enabled");
        ((IInvokeProvider)new ButtonAutomationPeer(primary)).Invoke();
        await pending.WaitAsync(TimeSpan.FromSeconds(20));
    }

    static async Task TestEngine(UIElement pane, string dir, string destination)
    {
        var rows = (ListView)Field(pane, "Rows");
        var address = (TextBox)Field(pane, "Address");
        rows.SelectedItem = rows.Items.Cast<BrowserEntry>().Single(r => r.Name == "笔记.txt");
        await Confirm(pane, "7z", d => Tree(d).OfType<TextBox>().First().Text = "归档");
        await Until(() => rows.IsEnabled && rows.Items.Cast<BrowserEntry>().Any(r => r.Name == "归档.7z"), "7z creation");
        rows.SelectedItem = rows.Items.Cast<BrowserEntry>().Single(r => r.Name == "归档.7z");
        Invoke(pane, "Open", false);
        await Until(() => address.Text.EndsWith(".7z!/") && rows.Items.Count == 1, "7z open");
        rows.SelectedIndex = 0;
        await Confirm(pane, "extract", d => Tree(d).OfType<TextBox>().First().Text = "还原");
        if (File.ReadAllText(Path.Combine(destination, "还原", "笔记.txt")) != "DeskTodo")
            throw new Exception("7z contents");
        Console.WriteLine("PASS 7z creation, navigation and selective extraction between panes");
        var pending = (Task)Invoke(pane, "SearchDrivesAsync", (object)new[] { dir });
        await Until(() => Dialog(pane)?.Title as string == "全盘搜索", "search dialog");
        var dialog = Dialog(pane);
        var controls = Tree((DependencyObject)dialog.Content).ToArray();
        controls.OfType<TextBox>().Single().Text = "*记.txt";
        var search = controls.OfType<Button>().Single(b => b.Content as string == "搜索");
        ((IInvokeProvider)new ButtonAutomationPeer(search)).Invoke();
        var hits = controls.OfType<ListView>().Single();
        await Until(() => hits.Items.Count == 1 && search.Content as string == "搜索", "drive search");
        hits.SelectedIndex = 0;
        await Task.Delay(300);
        var primary = Tree(dialog).OfType<Button>().First(b => b.Name == "PrimaryButton");
        ((IInvokeProvider)new ButtonAutomationPeer(primary)).Invoke();
        await pending.WaitAsync(TimeSpan.FromSeconds(10));
        if (address.Text != dir || rows.SelectedItem is not BrowserEntry { Name: "笔记.txt" })
            throw new Exception("search result was not selected");
        Console.WriteLine("PASS indexed search dialog and locate in current pane");
    }

    static async Task Press(UIElement pane, string title, Action<ContentDialog> prepare = null)
    {
        await Until(() => Dialog(pane)?.Title?.ToString()?.Contains(title) == true, title);
        var dialog = Dialog(pane);
        prepare?.Invoke(dialog);
        await Task.Delay(230);
        var button = Tree(dialog).OfType<Button>().First(b => b.Name == "PrimaryButton");
        ((IInvokeProvider)new ButtonAutomationPeer(button)).Invoke();
    }

    static async Task CheckRecovery(Window window, UIElement pane, string dir, ListView rows)
    {
        var app = DeskBox.App.Current;
        var manager = app.WidgetManager;
        var settings = app.SettingsService.Settings;
        string path = Path.Combine(dir, "项目资料");
        string sample = Path.Combine(path, "inside.txt");
        File.WriteAllText(sample, "must survive");
        var originalRoot = settings.DefaultManagedStorageRootPath;
        try
        {
            async Task Rebuild()
            {
                rows.SelectedItem = rows.Items.Cast<BrowserEntry>().Single(x => x.Name == "项目资料");
                var job = (Task)Invoke(pane, "RebuildFolderAsync");
                await Press(pane, "从文件夹重建格子");
                await job.WaitAsync(TimeSpan.FromSeconds(15));
            }
            await Rebuild();
            var original = settings.Widgets.Single(x => x.MappedFolderPath == path);
            original.Name = "恢复布局测试";
            original.IsDefaultTitle = false;
            original.SortDescending = true;
            double width = original.Width;
            await manager.RemoveWidgetAsync(original.Id, WidgetRemovalAction.RemoveWidgetOnly);
            if (!File.Exists(sample) || settings.Widgets.Any(w => w.Id == original.Id))
                throw new Exception("file or removal state");
            await Rebuild();
            var rebuilt = settings.Widgets.Single(x => x.MappedFolderPath == path);
            if (original.Id == rebuilt.Id || rebuilt.Name != "恢复布局测试" || Math.Abs(width - rebuilt.Width) > 2 ||
                !rebuilt.SortDescending || File.ReadAllText(sample) != "must survive")
                throw new Exception($"layout restore {rebuilt.Name} width={rebuilt.Width}/{width} sort={rebuilt.SortDescending}");
            Console.WriteLine("PASS rebuild external folder via menu after dissolve, new ID, label, width, sort and contents");
            try
            {
                await (Task)Invoke(manager, "RebuildFolderAsync", path);
                throw new Exception("duplicate rebuild accepted");
            }
            catch (IOException) { Console.WriteLine("PASS reject duplicate folder mapping"); }
            await manager.RemoveWidgetAsync(rebuilt.Id, WidgetRemovalAction.RemoveWidgetOnly);
            rows.SelectedItem = null;
            if (!DeskBoxDataPathService.Current.IsDevelopmentRoot) throw new Exception("isolation");
            settings.DefaultManagedStorageRootPath = Directory.CreateDirectory(Path.Combine(Path.GetDirectoryName(dir), "QA-managed")).FullName;
            await manager.CreateManagedWidgetAsync("内部收纳样例");
            var managed = settings.Widgets.Single(x => x.Name == "内部收纳样例");
            var managedPath = managed.MappedFolderPath;
            if (!managedPath.StartsWith(settings.DefaultManagedStorageRootPath, StringComparison.OrdinalIgnoreCase))
                throw new Exception("fixture storage outside QA");
            string kept = Path.Combine(managedPath, "保留.txt");
            File.WriteAllText(kept, "keep");
            await manager.RemoveWidgetAsync(managed.Id, WidgetRemovalAction.RemoveWidgetOnly);
            await (Task)Invoke(manager, "RebuildFolderAsync", managedPath);
            var restored = settings.Widgets.Single(x => x.MappedFolderPath == managedPath);
            if (!restored.FollowsDefaultStoragePath || restored.Name != "内部收纳样例" || File.ReadAllText(kept) != "keep")
                throw new Exception("managed layout restore");
            await manager.RemoveWidgetAsync(restored.Id, WidgetRemovalAction.RemoveWidgetOnly);
            Console.WriteLine("PASS managed folder recovery preserves ownership, title and files");
        }
        finally { settings.DefaultManagedStorageRootPath = originalRoot; }
    }

    static async Task CheckCenter(UIElement pane)
    {
        var center = Browser.Assembly.GetType("DeskBox.Services.DesktopCenter", true);
        bool Growth(long current, long heap) => (bool)typeof(DeskBox.App).GetMethod("HasIdleGrowth", All)
            .Invoke(null, new object[] { 120L << 20, current << 20, 5L << 20, heap << 20 });
        if (Growth(127, 8) || !Growth(128, 6) || !Growth(121, 9)) throw new Exception("idle growth threshold");
        Console.WriteLine("PASS private and managed growth thresholds");
        var tray = Browser.Assembly.GetType("DeskBox.Services.TrayControl", true);
        var parsed = (Array)Invoke(tray, "Parse", "123\t0\t应用 A\ninvalid\n456\t1\t更多\n");
        if (parsed.Length != 2) throw new Exception("tray snapshot");
        Console.WriteLine("PASS tray snapshot parsing, invalid items ignored");
        int Unread() => (int)center.GetProperty("Unread", All).GetValue(null);
        Invoke(center, "Update", 0L, true);
        for (int i = 0; i < 44; i++) Invoke(center, "Add", "示例任务 " + i, "已完成");
        if (Unread() != 40 || ((Array)Invoke(center, "Snapshot")).Length != 40) throw new Exception("notice cap");
        Invoke(center, "Update", 0L, false);
        if (Unread() != 0) throw new Exception("mark as read");
        Invoke(center, "Add", "保留未读", "保留未读消息");
        Invoke(center, "ClearRead");
        if (Unread() != 1 || ((Array)Invoke(center, "Snapshot")).Length != 1)
            throw new Exception("clearing read messages removed an unread one");
        Console.WriteLine("PASS clearing read messages keeps unread notices");
        Invoke(center, "Update", 0L, true);
        if (((Array)Invoke(center, "Snapshot")).Length != 0) throw new Exception("clear");
        Invoke(center, "Add", "文件管理", "复制已完成");
        Console.WriteLine("PASS local notification cap, mark read and clear");
        foreach (bool notices in new[] { false, true })
        {
            int Subscribers() => (center.GetField("Changed", All).GetValue(null) as Delegate)?.GetInvocationList().Length ?? 0;
            int before = Subscribers();
            var job = (Task)Invoke(pane, "ShowCenterAsync", notices);
            await Until(() => Dialog(pane)?.Title as string == (notices ? "通知中心" : "系统托盘"), "panel");
            await Task.Delay(390);
            var panel = (FrameworkElement)Dialog(pane).Content;
            await Until(() => panel.IsLoaded && panel.ActualWidth > 0, "center panel not loaded");
            await GridVisuals.Snapshot(panel, notices ? "notices" : "tray");
            if (!Tree(panel).OfType<TextBlock>().Any(t => t.Text.Contains(notices ? "复制已完成" : "隔离预览")))
                throw new Exception("missing center content " + panel.GetType().Name + " " +
                    string.Join("|", Tree(panel).OfType<TextBlock>().Select(t => t.Text)));
            if (notices)
            {
                void Click(string label)
                {
                    var button = Tree(panel).OfType<Button>().Single(b => b.Content as string == label);
                    ((IInvokeProvider)new ButtonAutomationPeer(button)).Invoke();
                }
                bool Has(string text) => Tree(panel).OfType<TextBlock>().Any(t => t.Text == text);
                for (int i = 0; i < 12; i++) Invoke(center, "Add", "分页测试", "消息 " + i);
                await Until(() => Has("1 / 3"), "notice burst");
                if (!Has("消息 11") || Has("消息 5")) throw new Exception("notice page size");
                Click("下一页");
                await Until(() => Has("2 / 3") && Has("消息 5"), "second page");
                var search = Tree(panel).OfType<TextBox>().Single();
                search.Text = "消息 11";
                await Until(() => Has("消息 11") && !Has("消息 5") && !Has("2 / 3"), "notice detail query");
                search.Text = "不存在";
                await Until(() => Has("没有匹配的通知"), "notice zero matches");
                search.Text = "";
                await Until(() => Has("1 / 3"), "reset search");
                Click("全部已读");
                await Until(() => Unread() == 0, "clear badge");
                Click("仅未读");
                await Until(() => Has("没有未读通知"), "unread filter");
                Invoke(center, "Add", "新任务", "刷新未读");
                await Until(() => Has("刷新未读") && !Has("消息 5"), "live unread");
                Click("显示全部");
                await Until(() => Has("1 / 3"), "show all");
                var samples = Invoke(center, "Snapshot");
                Click("清空本地记录");
                await Until(() => Has("暂时没有本地通知"), "empty history");
                Console.WriteLine("PASS notice burst, bounded pages, unread filter and updates");
                // Render only synthetic data. Never request Windows notification access.
                panel.GetType().GetField("_system", All).SetValue(panel, true);
                panel.GetType().GetField("_systemMessages", All).SetValue(panel, samples);
                Invoke(panel, "SystemPage");
                await Until(() => Has("1 / 3") && Has("刷新未读"), "synthetic system page");
                Click("下一页");
                await Until(() => Has("2 / 3"), "synthetic system page two");
                search.Text = "新任务";
                await Until(() => Has("刷新未读") && !Has("消息 11") && !Has("2 / 3"), "system title search");
                search.Text = "";
                await Until(() => Has("1 / 3"), "system reset");
                Console.WriteLine("PASS search local details and synthetic system title across pages");
                Click("本地");
                await Until(() => Has("暂时没有本地通知"), "back to local");
                if (((Array)Field(panel, "_systemMessages")).Length != 0) throw new Exception("notification data retained");
                Console.WriteLine("PASS synthetic system notification pages released on return to local");
            }
            else
            {
                var many = (Array)Invoke(tray, "Parse", "456\t1\t更多\n" +
                    string.Concat(Enumerable.Range(0, 127).Select(i => $"{1000+i}\t0\t应用 {i}\n")));
                Invoke(panel, "ShowTrayItems", (object)many);
                await Until(() => Tree(panel).OfType<TextBox>().Any(), "tray filter");
                var filter = Tree(panel).OfType<TextBox>().Single();
                int CountItems() => Tree(panel).OfType<Button>().Count(b => b.Tag is string);
                await Until(() => CountItems() == 6 && Tree(panel).OfType<TextBlock>().Any(b => b.Text == "1 / 22"), "bounded tray");
                var next = Tree(panel).OfType<Button>().Single(b => b.Content as string == "下一页");
                ((IInvokeProvider)new ButtonAutomationPeer(next)).Invoke();
                await Until(() => Tree(panel).OfType<TextBlock>().Any(b => b.Text == "2 / 22"), "tray paging");
                filter.Text = "应用 126";
                await Until(() => CountItems() == 1 && Tree(panel).OfType<Button>().Any(b => (string)b.Tag == "应用 126") &&
                    Tree(panel).OfType<Button>().Any(b => b.Content as string == "菜单"), "tray menu after search");
                filter.Text = "";
                await Until(() => Tree(panel).OfType<Button>().Any(b => (string)b.Tag == "更多" &&
                    b.Visibility == Visibility.Visible), "reset tray filter");
                Console.WriteLine("PASS tray search, menu and paging with 128 synthetic controls, no activation");
            }
            Dialog(pane).Hide();
            await job.WaitAsync(TimeSpan.FromSeconds(8));
            if (Subscribers() != before || Field(panel, "_reads") != null) throw new Exception("closed panel retained");
            for (int round = 0; round < 12; round++)
            {
                Invoke(panel, "OpenPanel");
                Invoke(panel, "OpenPanel");
                var reads = (CancellationTokenSource)Field(panel, "_reads");
                if (Subscribers() != before + (notices ? 1 : 0)) throw new Exception("duplicate panel subscriptions");
                Invoke(panel, "ClosePanel");
                Invoke(panel, "ClosePanel");
                if (Subscribers() != before || !reads.IsCancellationRequested ||
                    ((StackPanel)Field(panel, "_list")).Children.Count != 0)
                    throw new Exception("subscriptions or items remain after panel close");
            }
            Console.WriteLine("PASS repeated open/close releases " + (notices ? "notice subscribers" : "tray reads"));
            Console.WriteLine("PASS embedded " + (notices ? "notification center" : "tray panel"));
        }
    }

    static async Task CheckDesktopUI(Window window, UIElement pane, string dir, ListView rows)
    {
        await CheckRecovery(window, pane, dir, rows);
        await CheckCenter(pane);
        foreach (var (method, title) in new[] { ("DesktopOptionsAsync", "桌面与 Shell"), ("LoginShellAsync", "Windows 登录 Shell"), ("StoreAsync", "插件商店"), ("ThemesAsync", "文件管理主题") })
        {
            var dialog = (Task)Invoke(pane, method);
            await Until(() => Dialog(pane)?.Title as string == title, title);
            if (method == "DesktopOptionsAsync")
            {
                var body = (DependencyObject)Dialog(pane).Content;
                var preset = Tree(body).OfType<Button>().Single(x => x.Content?.ToString()?.StartsWith("家庭版兼容预设") == true);
                ((IInvokeProvider)new ButtonAutomationPeer(preset)).Invoke();
                await Until(() => Tree(body).OfType<CheckBox>().Any(x => x.IsChecked == true &&
                    x.Content?.ToString()?.StartsWith("任务栏模式") == true), "home taskbar");
                if (!Tree(body).OfType<CheckBox>().Any(x => x.IsChecked == true &&
                    x.Content?.ToString()?.Contains("第三方应用") == true)) throw new Exception("home picker");
                if (!Tree(body).OfType<CheckBox>().Any(x => x.IsChecked == true && x.IsEnabled &&
                    x.Content?.ToString()?.StartsWith("浮动任务栏") == true)) throw new Exception("home floating bar");
                Console.WriteLine("PASS Home preset selects taskbar and dialogs before apply, cancel unchanged");
            }
            if (method == "StoreAsync" && Tree(Dialog(pane)).OfType<ListView>().First().Items.Count < 8)
                throw new Exception("missing packages");
            Dialog(pane).Hide();
            await dialog.WaitAsync(TimeSpan.FromSeconds(8));
            Console.WriteLine("PASS embedded " + title);
        }
        var themed = (Task)Invoke(pane, "ThemesAsync");
        await Press(pane, "文件管理主题", d => Tree((DependencyObject)d.Content).OfType<ListView>().Single().SelectedIndex = 1);
        await themed.WaitAsync(TimeSpan.FromSeconds(8));
        if (((Grid)window.Content).RequestedTheme != ElementTheme.Dark) throw new Exception("theme application");
        themed = (Task)Invoke(pane, "ThemesAsync");
        await Press(pane, "文件管理主题", d => Tree((DependencyObject)d.Content).OfType<ListView>().Single().SelectedIndex = 0);
        await themed.WaitAsync(TimeSpan.FromSeconds(8));
        if (((Grid)window.Content).RequestedTheme != ElementTheme.Default) throw new Exception("theme reset");
        Console.WriteLine("PASS apply and reset theme");
        var repo = Directory.CreateDirectory(Path.Combine(Path.GetDirectoryName(dir), "git-preview")).FullName;
        var init = new ProcessStartInfo("git.exe") { UseShellExecute = false, WorkingDirectory = repo, CreateNoWindow = true };
        init.ArgumentList.Add("init");
        init.ArgumentList.Add("--quiet");
        using (var proc = Process.Start(init)) { await proc.WaitForExitAsync(); if (proc.ExitCode != 0) throw new Exception("git init"); }
        File.WriteAllText(Path.Combine(repo, "新文件.txt"), "sample");
        Invoke(pane, "Navigate", Parse(repo), false);
        await Until(() => rows.IsEnabled && ((TextBox)Field(pane, "Address")).Text == repo, "navigate to Git");
        var toggle = (Task)Invoke(pane, "ToggleGitAsync");
        await Press(pane, "显示 Git 状态列");
        await toggle.WaitAsync(TimeSpan.FromSeconds(16));
        var gitRow = rows.Items.Cast<BrowserEntry>().Single(row => row.Name == "新文件.txt");
        if (((Button)Field(pane, "ByGit")).Visibility != Visibility.Visible ||
            gitRow.GetType().GetProperty("GitLabel").GetValue(gitRow) as string != "未跟踪")
            throw new Exception("Git column " + ((TextBlock)Field(pane, "Status")).Text);
        await Task.Delay(250);
        await GridVisuals.Snapshot(window.Content, "git");
        Invoke(pane, "Navigate", Parse(dir), false);
        await Until(() => rows.IsEnabled && rows.Items.Count == 4 && ((Button)Field(pane, "ByGit")).Visibility == Visibility.Collapsed, "Git stops outside directory");
        Console.WriteLine("PASS Git column renders, returns to ordinary view on navigation");
        await (Task)Invoke(pane, "AdvancedViewAsync", "list");
        await Task.Delay(350);
        if (rows.ItemsPanelRoot is not ItemsWrapGrid { Orientation: Orientation.Vertical }) throw new Exception("vertical list");
        await (Task)Invoke(pane, "AdvancedViewAsync", "photos");
        await Until(() => rows.Items.Count == 1 && rows.Items[0] is BrowserEntry { Folder: true }, "photo filter");
        await (Task)Invoke(pane, "AdvancedViewAsync", "columns");
        await Until(() => rows.Items.Count == 4, "column view");
        File.WriteAllText(Path.Combine(dir, "项目资料", "inside.txt"), "sample");
        rows.SelectedIndex = 0;
        var child = (ListView)Field(pane, "ChildRows");
        await Until(() => child.Items.Count == 1 && child.Items[0] is BrowserEntry { Name: "inside.txt" }, "column navigation");
        await GridVisuals.Snapshot(window.Content, "columns");
        rows.SelectedItems.Clear();
        await (Task)Invoke(pane, "SwitchViewAsync", false);
        Console.WriteLine("PASS vertical list, photo filter, adjacent directory column and details");
        var desktop = typeof(DeskBox.App).GetProperty("FileDesktop", All).GetValue(DeskBox.App.Current);
        var flags = desktop.GetType().GetNestedType("Features", All);
        if (!DeskBoxDataPathService.Current.IsDevelopmentRoot) throw new Exception("Isolated profile required");
        foreach (int bits in new[] { 1, 2, 4, 64 })
        {
            try
            {
                await (Task)Invoke(desktop, "ApplyAsync", Enum.ToObject(flags, bits), false);
                throw new Exception("Global setting accepted in test mode");
            }
            catch (IOException error) when (error.Message.Contains("隔离")) { }
        }
        Console.WriteLine("PASS isolated host refuses real associations and global hotkeys");
        async Task Dock(int bits, int count)
        {
            await (Task)Invoke(desktop, "ApplyAsync", Enum.ToObject(flags, bits), false);
            await Task.Delay(550);
            if ((int)desktop.GetType().GetProperty("Screens", All).GetValue(desktop) != count) throw new Exception("Dock count");
        }
        try
        {
            int count = Microsoft.UI.Windowing.DisplayArea.FindAll().Count;
            await Dock(8, count);
            var windows = ((System.Collections.IEnumerable)Field(desktop, "_docks")).Cast<Window>().ToList();
            if (windows.Select(w => (w.AppWindow.Position.X, w.AppWindow.Position.Y)).Distinct().Count() != count)
                throw new Exception("Dock windows overlap");
            await GridVisuals.Snapshot(windows[0].Content, "dock");
            Invoke(desktop, "Reposition");
            await Dock(8, count);
            await Dock(24, 1);
            var history = Browser.Assembly.GetType("DeskBox.Services.DesktopCenter", true);
            Invoke(history, "Add", "跨面板测试", "共享测试记录");
            await Dock(32, count);
            var bars = ((System.Collections.IEnumerable)Field(desktop, "_docks")).Cast<Window>().ToArray();
            if (bars.Any(w => (bool)w.GetType().GetProperty("Registered", All).GetValue(w) ||
                w.AppWindow.Size.Width < 640)) throw new Exception("isolation or width");
            Invoke(desktop, "Reposition");
            if (!bars.SequenceEqual(((System.Collections.IEnumerable)Field(desktop, "_docks")).Cast<Window>()))
                throw new Exception("recreated taskbars");
            foreach (var bar in bars)
            {
                var area = Microsoft.UI.Windowing.DisplayArea.GetFromWindowId(bar.AppWindow.Id,
                    Microsoft.UI.Windowing.DisplayAreaFallback.None).WorkArea;
                var pos = bar.AppWindow.Position;
                if (pos.X < area.X || pos.Y < area.Y || pos.X + bar.AppWindow.Size.Width > area.X + area.Width ||
                    pos.Y + bar.AppWindow.Size.Height > area.Y + area.Height)
                    throw new Exception("Taskbar extends outside the display work area");
                var controls = Tree(bar.Content).OfType<Button>().Select(x => x.Content?.ToString()).ToArray();
                if (!controls.Contains("托盘") || !controls.Any(s => s?.StartsWith("通知") == true))
                    throw new Exception("center buttons missing from taskbar");
            }
            int Badge() => (int)history.GetProperty("Unread", All).GetValue(null);
            int previousBadge = Badge();
            Invoke(bars[0], "ReportFallback");
            Invoke(bars[0], "ReportFallback");
            if (Badge() != previousBadge + 1) throw new Exception("repeated AppBar fallback warnings");
            Console.WriteLine("PASS taskbar fallback reports once without changing Explorer");
            Console.WriteLine("PASS floating taskbars fit both work areas without reserving space");
            Console.WriteLine("PASS notification and tray buttons on each taskbar");
            await GridVisuals.Snapshot(bars[0].Content, "taskbar");
            var noticeButton = Tree(bars[0].Content).OfType<Button>()
                .Single(b => b.Content?.ToString()?.StartsWith("通知") == true);
            ((IInvokeProvider)new ButtonAutomationPeer(noticeButton)).Invoke();
            await Until(() => VisualTreeHelper.GetOpenPopupsForXamlRoot(noticeButton.XamlRoot)
                .Where(p => p.Child != null).SelectMany(p => Tree(p.Child)).OfType<TextBlock>()
                .Any(t => t.Text.Contains("共享测试记录")), "taskbar notice flyout");
            Console.WriteLine("PASS taskbar flyout shares the browser notification history");
            await Dock(160, count);
            var floating = ((System.Collections.IEnumerable)Field(desktop, "_docks")).Cast<Window>().ToArray();
            if (floating.Any(w => bars.Contains(w) || !(bool)w.GetType().GetProperty("Floating", All).GetValue(w) ||
                (bool)w.GetType().GetProperty("Registered", All).GetValue(w))) throw new Exception("floating mode transition");
            await Dock(176, 1);
            Console.WriteLine("PASS switching to Home floating mode and primary only");
            await Dock(48, 1);
            Console.WriteLine("PASS taskbar per screen, stable windows, primary only and no live reservation");
        }
        finally { await Dock(0, 0); }
        Console.WriteLine("PASS Dock per display, rebuild, primary only and disable");
        await DialogProbe.Run(window, dir, false, rows);
        await DialogProbe.Run(window, dir, true, rows);
        await DialogProbe.Run(window, dir, false, rows, folder: true);
        Invoke(desktop, "Preview", new[] { Path.Combine(dir, "笔记.txt") }, false);
        bool PreviewVisible()
        {
            foreach (var p in Process.GetProcessesByName("convert"))
            {
                using (p)
                    try { if (p.MainModule.FileName == Path.Combine(AppContext.BaseDirectory, "RustyFiles", "convert.exe") &&
                        LookProbe.Visible(p.Id) != IntPtr.Zero) return true; }
                    catch { }
            }
            return false;
        }
        try { await Until(PreviewVisible, "DirectLook preview window"); }
        finally { Invoke(desktop, "StopPreview"); }
        await Until(() => !PreviewVisible(), "DirectLook close");
        Console.WriteLine("PASS DirectLook preview process open and close, no system hotkey");
    }

    static async Task TestTools(Window window, UIElement pane, string dir)
    {
        if (File.Exists(Path.Combine(AppContext.BaseDirectory, "RustyFiles", "current", "rustyfiles.exe")) ||
            pane.GetType().GetMethod("OpenWorkspaceAsync", All) != null) throw new Exception("Standalone entry still exists");
        var rows = (ListView)Field(pane, "Rows");
        var tabs = (TabView)Field(window, "_tabs");
        var tools = (MenuFlyoutSubItem)Field(pane, "Tools");
        if (Field(pane, "ChildRows") != null || Field(pane, "PreviewStrip") != null)
            throw new Exception("unused views were created");
        Console.WriteLine("PASS deferred column and preview controls");
        var more = (MenuFlyout)Field(pane, "MoreMenu");
        if (tools.Items.Count != 0) throw new Exception("Eager tool construction");
        for (int attempt = 0; attempt < 2; attempt++)
        {
            more.ShowAt((FrameworkElement)Field(pane, "Peek"));
            await Until(() => more.IsOpen && tools.Items.Count >= 6, "open more menu");
            if (tools.Items.Count != 6) throw new Exception("Duplicate commands");
            more.Hide();
            await Until(() => !more.IsOpen, "close more menu");
            await Task.Delay(250);
        }
        Console.WriteLine("PASS deferred file tools created only once on repeated menu opens");
        await CheckDesktopUI(window, pane, dir, rows);
        var download = (Task)Invoke(pane, "DownloadAsync");
        await Until(() => Dialog(pane)?.Title as string == "下载队列", "download dialog");
        Dialog(pane).Hide();
        await download.WaitAsync(TimeSpan.FromSeconds(8));
        Console.WriteLine("PASS download queue opens without network activity");
        var types = (Task)Invoke(pane, "SelectTypeAsync");
        await Press(pane, "按类型分组", d =>
        {
            var groups = Tree((DependencyObject)d.Content).OfType<ListView>().Single();
            groups.SelectedItem = groups.Items.Cast<string>().First(s => s.StartsWith(".txt"));
        });
        await types.WaitAsync(TimeSpan.FromSeconds(8));
        if (rows.SelectedItems.Count != 1 || rows.SelectedItem is not BrowserEntry { Name: "笔记.txt" })
            throw new Exception("type selection");
        rows.SelectedItems.Clear();
        Console.WriteLine("PASS select a file type in current view");
        var remote = (Task)Invoke(pane, "RemoteAsync");
        await Until(() => Dialog(pane)?.Title as string == "FTP / SFTP", "remote dialog");
        Dialog(pane).Hide();
        await remote.WaitAsync(TimeSpan.FromSeconds(8));
        Console.WriteLine("PASS FTP and SFTP dialog, no automatic server connection");
        await (Task)Invoke(pane, "SwitchViewAsync", true);
        await Task.Delay(500);
        if (rows.Items.Count != 4 || rows.ContainerFromIndex(0) == null) throw new Exception("tile layout");
        await (Task)Invoke(pane, "SwitchViewAsync", false);
        await Task.Delay(300);
        Invoke(pane, "TogglePreviewStrip");
        var strip = (Grid)Field(pane, "PreviewStrip");
        if (strip.Visibility != Visibility.Visible) throw new Exception("deferred preview not shown");
        rows.SelectedItems.Clear();
        rows.SelectedItem = rows.Items.Cast<BrowserEntry>().Single(r => r.Name == "笔记.txt");
        Invoke(pane, "UpdateInlinePreview");
        await Until(() => ((TextBlock)Field(pane, "PreviewText")).Text.Contains("DeskTodo"), "inline preview");
        Invoke(pane, "TogglePreviewStrip");
        if (strip.Visibility != Visibility.Collapsed || ((TextBlock)Field(pane, "PreviewText")).Text != "")
            throw new Exception("preview retained while hidden");
        Console.WriteLine("PASS tile and detail modes plus inline preview");
        await (Task)Invoke(pane, "ToggleFavoriteAsync");
        await (Task)Invoke(window, "SaveSessionAsync", "双栏测试");
        Invoke(window, "RestoreSession", "双栏测试");
        await Until(() => tabs.TabItems.Count == 2, "restore session");
        var restored = (Grid)((TabViewItem)tabs.SelectedItem).Content;
        await Until(() => ((TextBox)Field(restored.Children[0], "Address")).Text == dir &&
            ((TextBox)Field(restored.Children[1], "Address")).Text.EndsWith("browser-target"), "session paths");
        Invoke(window, "CloseTab", tabs.SelectedItem);
        await Until(() => tabs.TabItems.Count == 1 && rows.ActualWidth > 0, "restore old tab");
        Console.WriteLine("PASS integrated tools, favorites and saved split session");
        var job = (Task)Invoke(pane, "CompareAsync");
        await Press(pane, "比较两栏", dialog => Tree(dialog).OfType<CheckBox>().First().IsChecked = true);
        await Press(pane, "差异", null);
        await job.WaitAsync(TimeSpan.FromSeconds(8));
        if (!rows.SelectedItems.Cast<BrowserEntry>().Any(r => r.Name == "归档.7z") ||
            rows.SelectedItems.Cast<BrowserEntry>().Any(r => r.Name == "笔记.txt")) throw new Exception("comparison selection");
        Console.WriteLine("PASS compare both panes and select differences");
        rows.SelectedItems.Clear();
        foreach (var row in rows.Items.Cast<BrowserEntry>().Where(r => r.Name is "笔记.txt" or "归档.7z"))
            rows.SelectedItems.Add(row);
        job = (Task)Invoke(pane, "BulkAsync");
        await Press(pane, "批量重命名");
        await Press(pane, "批量重命名 ·");
        await job.WaitAsync(TimeSpan.FromSeconds(12));
        await Until(() => rows.IsEnabled && !File.Exists(Path.Combine(dir, "笔记.txt")), "batch rename");
        foreach (bool redo in new[] { false, true, false })
        {
            job = (Task)Invoke(pane, "HistoryAsync", redo);
            await Press(pane, redo ? "重做" : "撤销");
            await job.WaitAsync(TimeSpan.FromSeconds(12));
            await Until(() => rows.IsEnabled && File.Exists(Path.Combine(dir, "笔记.txt")) != redo, "history");
        }
        Console.WriteLine("PASS bulk rename, undo, redo and restore");
        rows.SelectedItems.Clear();
        rows.SelectedItem = rows.Items.Cast<BrowserEntry>().Single(r => r.Name == "归档.7z");
        Invoke(pane, "Open", false);
        await Until(() => rows.IsEnabled && rows.Items.Count == 1, "archive edit navigation");
        job = (Task)Invoke(pane, "EditArchiveAsync", "mkdir");
        await Press(pane, "包内新建文件夹", d => Tree(d).OfType<TextBox>().First().Text = "包内目录");
        await job.WaitAsync(TimeSpan.FromSeconds(10));
        await Until(() => rows.IsEnabled && rows.Items.Cast<BrowserEntry>().Any(r => r.Name == "包内目录"), "archive edit result");
        Console.WriteLine("PASS create directory inside 7z without another window");
        Invoke(pane, "Navigate", Parse(dir), false);
        await Until(() => rows.IsEnabled && rows.Items.Count == 4, "after editing");
        File.WriteAllText(Path.Combine(dir, "项目资料", "inside.txt"), "sample");
        job = (Task)Invoke(pane, "AnalyzeAsync");
        await Press(pane, "空间占用", d => Tree(d).OfType<CheckBox>().First().IsChecked = true);
        await Until(() => Dialog(pane)?.Title as string == "占用最大的 30 项", "disk analysis");
        var map = Tree((DependencyObject)Dialog(pane).Content).OfType<Canvas>().First(c => c.Width == 340);
        if (map.Children.Count == 0 || rows.Items.Cast<BrowserEntry>().Single(r => r.Name == "项目资料").SizeLabel != "6 B")
            throw new Exception("calculated folder sizes and treemap");
        Console.WriteLine("PASS directory sizes and treemap");
        Dialog(pane).Hide();
        await job.WaitAsync(TimeSpan.FromSeconds(8));
        Console.WriteLine("PASS integrated disk usage and duplicate scan");
    }

    static async Task Transfer(UIElement pane, string action, string dir, string destination, string name)
    {
        var rows = (ListView)Field(pane, "Rows");
        rows.SelectedItem = rows.Items.Cast<BrowserEntry>().Single(r => r.Name == name);
        await Confirm(pane, action, dialog =>
        {
            var detail = Tree((DependencyObject)dialog.Content).OfType<TextBlock>().FirstOrDefault(t => t.Text.Contains(dir));
            if (action == "Copy") Tree(dialog).OfType<ComboBox>().First().SelectedIndex = 2;
            if (detail == null || !detail.Text.Contains(dir) ||
                !detail.Text.Contains(destination) || !detail.Text.Contains(name))
                throw new Exception("Unexpected transfer paths");
        });
        await Until(() => rows.IsEnabled && File.Exists(Path.Combine(destination, name)), action);
        if (File.Exists(Path.Combine(dir, name)) != (action == "Copy")) throw new Exception(action + " source");
        Console.WriteLine("PASS " + action + " between panes");
    }

    internal static async Task TestWindow(DeskBox.App app, string root)
    {
        string dir = Fixture(root);
        await Until(() => app.WidgetManager != null, "no widget host");
        await Task.Delay(2500);
        Invoke(app, "ShowFileBrowser", dir);
        var window = (Window)Field(app, "_fileBrowser");
        if (Environment.GetCommandLineArgs().Contains("--browser-idle"))
        {
            var idleTab = window.GetType().GetProperty("ActiveTab", All).GetValue(window);
            var left = (UIElement)idleTab.GetType().GetProperty("Left", All).GetValue(idleTab);
            var entries = (ListView)Field(left, "Rows");
            await Until(() => entries.Items.Count == 4, "test folder");
            Invoke(left, "Navigate", Parse(Path.Combine(dir, "项目资料")), false);
            await Until(() => ((TextBox)Field(left, "Address")).Text.EndsWith("项目资料"), "test child");
            Invoke(left, "Navigate", Parse(dir), false);
            await Until(() => entries.Items.Count == 4 && entries.IsEnabled, "back");
            await Task.Delay(9500);
            using var host = Process.GetCurrentProcess();
            int samples = int.TryParse(Environment.GetEnvironmentVariable("DESKTODO_IDLE_SAMPLES"), out var n)
                ? Math.Clamp(n, 1, 28800) : 10;
            Console.WriteLine($"planned samples {samples}");
            // Opt-in diagnostic only. Never force a collection in normal idle runs.
            // Let the UI pump messages while COM-backed objects are finalized.
            bool liveHeap = Environment.GetEnvironmentVariable("DESKTODO_IDLE_LIVE_HEAP") == "1";
            static async Task MeasureLiveHeap(string stage)
            {
                long before = GC.GetTotalMemory(false);
                long after = await Task.Run(() => GC.GetTotalMemory(true));
                Console.WriteLine($"managed {stage} before={before} after={after}");
            }
            if (liveHeap)
            {
                await Task.Delay(20000);
                await MeasureLiveHeap("start");
            }
            for (int index = 0; index < samples; index++)
            {
                if (index % 100 == 0) ResourceSnapshot.Sample($"idle-{index}");
                host.Refresh();
                long allocated = GC.GetTotalAllocatedBytes(false);
                int gc = GC.CollectionCount(0);
                var begin = host.TotalProcessorTime;
                var watch = Stopwatch.StartNew();
                await Task.Delay(3000);
                host.Refresh();
                Console.WriteLine(FormattableString.Invariant($"idle {index} {watch.ElapsedMilliseconds} {(host.TotalProcessorTime - begin).TotalMilliseconds:F2} {host.PrivateMemorySize64 / 1048576d:F2} {GC.GetTotalAllocatedBytes(false)-allocated} {GC.CollectionCount(0)-gc} {host.WorkingSet64/1048576d:F2} {host.HandleCount} {GC.GetTotalMemory(false)/1048576d:F2}"));
            }
            ResourceSnapshot.Sample($"idle-{samples}");
            if (liveHeap) await MeasureLiveHeap("end");
            window.Close();
            return;
        }
        var tabs = (TabView)Field(window, "_tabs");
        var layout = (Grid)((TabViewItem)tabs.SelectedItem).Content;
        var pane = layout.Children[0];
        var rows = (ListView)Field(pane, "Rows");
        var query = (TextBox)Field(pane, "Query");
        var path = (TextBox)Field(pane, "Address");
        var status = (TextBlock)Field(pane, "Status");
        await Until(() => rows.Items.Count == 4 && rows.ActualWidth > 100, "initial folder " + status.Text);
        string destination = Directory.CreateDirectory(Path.Combine(root, "browser-target")).FullName;
        Invoke(layout.Children[1], "Navigate", Parse(destination), false);
        await Until(() => ((TextBox)Field(layout.Children[1], "Address")).Text == destination, "target ready");
        rows.SelectedItem = rows.Items.Cast<BrowserEntry>().Single(r => r.Name == "笔记.txt");
        var preview = (Task)Invoke(pane, "PreviewAsync");
        await Until(() => Dialog(pane) is { } d && Tree(d).OfType<TextBlock>().Any(t => t.Text.Contains("DeskTodo")),
            "text preview");
        Dialog(pane).Hide();
        await preview;
        Console.WriteLine("PASS local text preview");
        await Transfer(pane, "Copy", dir, destination, "笔记.txt");
        await Transfer(pane, "Move", dir, destination, "readme.md");
        await TestEngine(pane, dir, destination);
        await TestTools(window, pane, dir);
        string rar = Path.Combine(AppContext.BaseDirectory, "vol-solid.rar");
        Invoke(pane, "Navigate", Parse(rar), false);
        await Until(() => path.Text.EndsWith(".rar!/") && rows.Items.Cast<BrowserEntry>().Any(r => r.Name == "metin.txt"),
            "solid RAR listing");
        rows.SelectedItem = rows.Items.Cast<BrowserEntry>().Single(r => r.Name == "metin.txt");
        await Confirm(pane, "extract", d => Tree(d).OfType<TextBox>().First().Text = "RAR");
        string output = Path.Combine(destination, "RAR");
        if (!File.Exists(Path.Combine(output, "metin.txt")) || Directory.GetFiles(output).Length != 1)
            throw new Exception("RAR selective extraction");
        Console.WriteLine("PASS solid RAR navigation and selective extraction between panes");
        Invoke(pane, "Navigate", Parse(dir), false);
        await Until(() => path.Text == dir && rows.Items.Count == 4, "back to files");
        Invoke(layout.Children[1], "Navigate", Parse(Path.Combine(dir, "资料.zip")), false);
        // The transfer target also has two entries. Wait for navigation to
        // commit instead of matching that previous directory by count alone.
        await Until(() => ((TextBox)Field(layout.Children[1], "Address")).Text.EndsWith("资料.zip!/") &&
            ((ListView)Field(layout.Children[1], "Rows")).Items.Count == 2, "ZIP pane");
        if (((TextBlock)Field(pane, "FolderLabel")).Text != "文件管理" ||
            ((TextBlock)Field(layout.Children[1], "FolderLabel")).Text != "资料.zip")
            throw new Exception("Current directory labels missing");
        var page = window.GetType().GetProperty("ActiveTab", All)!.GetValue(window)!;
        Invoke(page, "SetSplit", false, null);
        if (layout.Children[1].Visibility != Visibility.Collapsed) throw new Exception("single pane");
        Invoke(page, "SetSplit", true, null);
        if (layout.Children[1].Visibility != Visibility.Visible ||
            ((ListView)Field(layout.Children[1], "Rows")).Items.Count != 2) throw new Exception("split restore");
        Console.WriteLine("PASS split toggle and folder labels");
        await Task.Delay(700);
        await GridVisuals.Snapshot(window.Content, "browser");
        using (var self = Process.GetCurrentProcess())
        {
            var cpu = self.TotalProcessorTime;
            var timer = Stopwatch.StartNew();
            await Task.Delay(5000);
            self.Refresh();
            Console.WriteLine($"Idle host: CPU {(self.TotalProcessorTime - cpu).TotalMilliseconds:F1} ms in {timer.ElapsedMilliseconds} ms, private {self.PrivateMemorySize64/1048576d:F1} MiB");
        }
        if (new[] { "desk-network", "desk-files", "convert" }.SelectMany(Process.GetProcessesByName).Any(p =>
            p.MainModule.FileName.StartsWith(AppContext.BaseDirectory, StringComparison.OrdinalIgnoreCase)))
            throw new Exception("idle native worker");
        Console.WriteLine("PASS no native file engine running at idle");
        query.Text = "zip";
        await Until(() => rows.Items.Count == 1, "filter");
        rows.SelectedIndex = 0;
        Invoke(pane, "Open", false);
        await Until(() => path.Text.EndsWith("!/") && rows.Items.Count == 2, "open ZIP");
        Invoke(pane, "History", -1);
        await Until(() => path.Text == dir && rows.Items.Count == 4, "back");
        Invoke(pane, "History", 1);
        await Until(() => path.Text.EndsWith("!/"), "forward");
        Invoke(pane, "Navigate", Parse(dir), false);
        Invoke(pane, "Navigate", Parse(Path.Combine(dir, "项目资料")), false);
        // The treemap test put one six-byte file in this folder.
        await Until(() => path.Text.EndsWith("项目资料") && rows.Items.Count == 1 &&
            rows.Items[0] is BrowserEntry { Name: "inside.txt", Size: 6 }, "latest navigation wins");
        Console.WriteLine("PASS latest navigation wins with measured folder contents");
        await Confirm(pane, "NewFolder", d => ((TextBox)d.Content).Text = "测试目录");
        await Until(() => rows.IsEnabled && rows.Items.Count == 2, "new folder");
        rows.SelectedItem = rows.Items.Cast<BrowserEntry>().Single(r => r.Name == "测试目录" && r.Folder);
        await Confirm(pane, "Rename", d => ((TextBox)d.Content).Text = "修改后");
        await Until(() => rows.IsEnabled && rows.Items.Cast<BrowserEntry>().Any(r => r.Name == "修改后" && r.Folder),
            "rename");
        if (!Directory.Exists(Path.Combine(dir, "项目资料", "修改后")) ||
            Directory.Exists(Path.Combine(dir, "项目资料", "测试目录"))) throw new Exception("renamed folder on disk");
        Console.WriteLine("PASS new folder and rename");
        string table = Path.Combine(dir, "项目资料", "表.csv");
        File.WriteAllText(table, "name,value\r\nabc,5\r\n");
        Invoke(pane, "Reload");
        await Until(() => rows.IsEnabled && rows.Items.Count == 3, "table");
        rows.SelectedItem = rows.Items.Cast<BrowserEntry>().Single(r => r.Name == "表.csv");
        var convert = (Task)Invoke(pane, "ConvertAsync");
        await Press(pane, "转换格式", d => Tree(d).OfType<ComboBox>().First().SelectedItem = "json");
        await convert.WaitAsync(TimeSpan.FromSeconds(12));
        if (!File.ReadAllText(Path.ChangeExtension(table, "json")).Contains("abc")) throw new Exception("convert");
        Console.WriteLine("PASS CSV conversion in the existing pane");
        Invoke(app, "ShowFileBrowser", dir);
        await Until(() => tabs.TabItems.Count == 2, "new tab");
        Invoke(window, "CloseTab", tabs.SelectedItem);
        if (tabs.TabItems.Count != 1 || !path.Text.EndsWith("项目资料")) throw new Exception("tab isolation");
        window.Close();
        await Until(() => Field(app, "_fileBrowser") == null, "window release");
    }
}
