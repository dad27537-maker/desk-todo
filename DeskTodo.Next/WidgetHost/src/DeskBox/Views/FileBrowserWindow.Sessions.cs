using System.Text.Json.Nodes;
using DeskBox.Services;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;

namespace DeskBox.Views;

internal sealed partial class FileBrowserWindow
{
    private readonly Button _sessions = new() { Content = "标签与会话" };
    private static string StateFile => Path.Combine(RustyFiles.Profile, "browser.json");
    internal JsonObject State { get; private set; } = new();
    internal readonly List<string> Shelf = [];
    internal readonly Stack<BrowserTools.Step[]> Undo = new(), Redo = new();
    internal void Remember(BrowserTools.Step[] plan, bool undo = true)
    {
        var stack = undo ? Undo : Redo;
        stack.Push(plan);
        if (stack.Count > 25 || stack.Sum(s => s.Length) > 20000)
        {
            var keep = stack.Take(20).ToArray();
            stack.Clear();
            int count = 0;
            int entries = 0;
            while (entries < keep.Length && (entries == 0 || count + keep[entries].Length <= 15000))
                count += keep[entries++].Length;
            while (entries > 0) stack.Push(keep[--entries]);
        }
    }
    private Task _readState = Task.CompletedTask;
    internal Task StateReady => _readState;

    private void ConfigureTabs()
    {
        _tabs.TabStripFooter = new StackPanel
        {
            Orientation = Orientation.Horizontal, Spacing = 4, Children = { _split, _sessions }
        };
        _sessions.Click += (_, _) => ShowSessions();
        _readState = ReadStateAsync();
    }

    private async Task ReadStateAsync()
    {
        try
        {
            var state = await Task.Run(() => File.Exists(StateFile) ?
                JsonNode.Parse(File.ReadAllText(StateFile)) as JsonObject : null);
            State = state ?? new();
            if (State["theme"] != null) SetBrowserTheme(await Task.Run(BrowserStore.Themes));
        }
        catch (Exception ex) { App.Log("File browser state: " + ex.Message); }
    }

    internal static Microsoft.UI.Xaml.Media.SolidColorBrush ColorBrush(string hex)
    {
        uint rgb = Convert.ToUInt32(hex.TrimStart('#'), 16);
        return new(Windows.UI.Color.FromArgb(255, (byte)(rgb >> 16), (byte)(rgb >> 8), (byte)rgb));
    }

    private Microsoft.UI.Xaml.Media.Brush? _originalBackground;
    internal void SetBrowserTheme(JsonArray themes)
    {
        if (Content is not Grid root) return;
        var id = State["theme"]?.ToString();
        var entry = themes.FirstOrDefault(t => t?["id"]?.ToString() == id);
        if (entry == null)
        {
            root.RequestedTheme = ElementTheme.Default;
            root.Background = _originalBackground;
            _tabs.BorderThickness = new Thickness(0);
            return;
        }
        if (root.RequestedTheme == ElementTheme.Default) _originalBackground = root.Background;
        root.RequestedTheme = entry["appearance"]?.ToString() == "light" ? ElementTheme.Light : ElementTheme.Dark;
        root.Background = ColorBrush(entry["colors"]![0]!.ToString());
        _tabs.BorderBrush = ColorBrush(entry["colors"]![2]!.ToString());
        _tabs.BorderThickness = new Thickness(0, 0, 0, 3);
    }

    internal JsonObject Section(string key)
    {
        if (State[key] is not JsonObject result) State[key] = result = new();
        return result;
    }

    private static readonly SemaphoreSlim Saving = new(1);
    internal async Task SaveStateAsync()
    {
        string snapshot = State.ToJsonString();
        await Saving.WaitAsync();
        try
        {
            await Task.Run(() =>
            {
                string path = StateFile;
                Directory.CreateDirectory(Path.GetDirectoryName(path)!);
                string temp = path + "." + Guid.NewGuid().ToString("N");
                File.WriteAllText(temp, snapshot);
                File.Move(temp, path, true);
            });
        }
        finally { Saving.Release(); }
    }

    private async void ShowSessions()
    {
        try
        {
            await _readState;
            if (Busy || ActiveTab is not { } page || _tabs.SelectedItem is not TabViewItem tab) return;
            var menu = new MenuFlyout();
            void Add(string title, Func<Task> handler)
            {
                var item = new MenuFlyoutItem { Text = title };
                item.Click += async (_, _) =>
                {
                    try { if (!Busy) await handler(); }
                    catch (Exception ex) { await page.Left.ReportAsync(ex.Message); }
                };
                menu.Items.Add(item);
            }
            Add(tab.IsClosable ? "固定标签" : "取消固定", () =>
            {
                tab.IsClosable = !tab.IsClosable;
                tab.IconSource = new SymbolIconSource { Symbol = tab.IsClosable ? Symbol.Folder : Symbol.Pin };
                return Task.CompletedTask;
            });
            Add("重命名标签…", async () =>
            {
                var name = new TextBox { Text = page.Label ?? "", MaxLength = 60, PlaceholderText = "留空恢复目录名称" };
                if (!await page.Left.AskAsync("标签名称", name, "确定")) return;
                page.Label = string.IsNullOrWhiteSpace(name.Text) ? null : name.Text.Trim();
                tab.Header = page.Label ?? page.Left.Location?.Title;
            });
            Add("保存当前会话…", async () =>
            {
                var name = new TextBox { PlaceholderText = "输入新会话名称", MaxLength = 60 };
                if (await page.Left.AskAsync("保存全部标签及双栏目录", name, "保存")) await SaveSessionAsync(name.Text.Trim());
            });
            foreach (string key in Section("sessions").Select(p => p.Key).ToArray())
            {
                menu.Items.Add(new MenuFlyoutSeparator());
                Add("打开 · " + key, () => { RestoreSession(key); return Task.CompletedTask; });
                Add("移除 · " + key, async () =>
                {
                    if (!await page.Left.AskAsync("移除保存的会话", new TextBlock { Text = key }, "移除")) return;
                    Section("sessions").Remove(key);
                    await SaveStateAsync();
                });
            }
            menu.ShowAt(_sessions);
        }
        catch (Exception ex) { App.Log("Sessions: " + ex.Message); }
    }

    private async Task SaveSessionAsync(string key)
    {
        await _readState;
        var sessions = Section("sessions");
        if (key.Length == 0 || sessions.ContainsKey(key)) throw new IOException("请使用未占用的名称。");
        JsonArray tabs = [];
        foreach (var item in _tabs.TabItems.OfType<TabViewItem>())
        {
            var page = _pages[item];
            if (page.Left.Location == null || page.Split && page.Right.Location == null)
                throw new IOException("请等待所有目录完成加载。");
            tabs.Add(new JsonObject
            {
                ["left"] = page.Left.Location.Address, ["right"] = page.Right.Location?.Address,
                ["split"] = page.Split, ["pin"] = !item.IsClosable, ["label"] = page.Label,
                ["active"] = ReferenceEquals(item, _tabs.SelectedItem)
            });
        }
        sessions[key] = tabs;
        try { await SaveStateAsync(); }
        catch { sessions.Remove(key); throw; }
    }

    private void RestoreSession(string key)
    {
        if (Busy || Section("sessions")[key] is not JsonArray tabs) return;
        TabViewItem? selected = null;
        foreach (var saved in tabs.OfType<JsonObject>())
        {
            if (saved["left"]?.GetValue<string>() is not string left) continue;
            var item = new TabViewItem { Header = Path.GetFileName(left), IsClosable = !(saved["pin"]?.GetValue<bool>() ?? false) };
            item.IconSource = new SymbolIconSource { Symbol = item.IsClosable ? Symbol.Folder : Symbol.Pin };
            var page = new BrowserTab(this, item) { Label = saved["label"]?.GetValue<string>() };
            _pages.Add(item, page);
            _tabs.TabItems.Add(item);
            _tabs.SelectedItem = item;
            page.Left.NavigateAddress(left);
            page.SetSplit(saved["split"]?.GetValue<bool>() ?? false, saved["right"]?.GetValue<string>());
            if (saved["active"]?.GetValue<bool>() == true) selected = item;
        }
        if (selected != null) _tabs.SelectedItem = selected;
    }
}
