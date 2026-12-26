using DeskBox.Services;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using System.Diagnostics;

namespace DeskBox.Views;

// Shared by the taskbar flyout and the existing browser's ContentDialog.
internal sealed class DesktopCenterPanel : UserControl
{
    private readonly StackPanel _list = new() { Spacing = 7 };
    private readonly StackPanel _actions = new() { Orientation = Orientation.Horizontal, Spacing = 5 };
    private readonly TextBlock _summary = Text("");
    private bool _system, _running, _open;
    private CancellationTokenSource? _reads;
    private string _trayQuery = "";
    private readonly TextBox _search = new() { PlaceholderText = "搜索通知标题或内容" };
    private bool _systemReady;
    private int _generation, _page;
    private const int PageSize = 6;
    private bool _unreadOnly;
    private CenterNotice[] _systemMessages = [];
    private readonly ScrollViewer _scroll = new() { MaxHeight = 340 };
    private readonly bool _notifications;

    internal DesktopCenterPanel(bool notifications)
    {
        _notifications = notifications;
        var root = new StackPanel { Spacing = 9, Width = 362 };
        Content = root;
        root.Children.Add(_actions);
        root.Children.Add(_summary);
        _scroll.Content = _list;
        root.Children.Add(_scroll);
        if (notifications)
        {
            root.Children.Insert(2, _search);
            _search.TextChanged += (_, _) =>
            {
                if (!_open || _system && !_systemReady) return;
                _page = 0;
                if (_system) SystemPage();
                else Local();
                _scroll.ChangeView(null, 0, null, true);
            };
            _actions.Children.Add(ActionButton("本地", () => { _page = 0; _unreadOnly = false; Local(); return Task.CompletedTask; }));
            _actions.Children.Add(ActionButton("读取系统通知", SystemAsync));
            _actions.Children.Add(ActionButton("通知设置", () => Settings("notifications")));
        }
        else
        {
            _actions.Children.Add(ActionButton("刷新托盘", TrayAsync));
            _actions.Children.Add(ActionButton("任务栏设置", () => Settings("taskbar")));
        }
    }

    internal void OpenPanel()
    {
        if (_open) return;
        _open = true;
        _reads = new CancellationTokenSource();
        if (_notifications)
        {
            DesktopCenter.Changed += Changed;
            Local();
        }
        else _ = Run(TrayAsync);
    }

    internal void ClosePanel()
    {
        if (!_open) return;
        _open = false;
        DesktopCenter.Changed -= Changed;
        _reads?.Cancel();
        _reads?.Dispose();
        _reads = null;
        _trayQuery = "";
        _search.Text = "";
        _systemReady = _system = _unreadOnly = false;
        _page = 0;
        _systemMessages = [];
        _generation++;
        _list.Children.Clear();
        _summary.Text = "";
        App.Current?.BrowserResourcesReleased();
    }

    private static TextBlock Text(string value) => new() { Text = value, TextWrapping = TextWrapping.Wrap };
    private static Task Settings(string name)
    {
        Process.Start(new ProcessStartInfo("ms-settings:" + name) { UseShellExecute = true })?.Dispose();
        return Task.CompletedTask;
    }

    private void Changed()
    {
        if (_open && !_system && _notifications) Local();
    }

    private async Task Run(Func<Task> action)
    {
        if (!_open || _running) return;
        _running = true;
        try { await action(); }
        catch (OperationCanceledException) { }
        catch (IOException ex) { if (_open) _summary.Text = ex.Message; }
        catch (Exception) { if (_open) _summary.Text = "此系统未提供该功能或权限受限，请使用 Windows 自带入口。"; }
        finally { _running = false; }
    }

    private Button ActionButton(string label, Func<Task> action)
    {
        var button = new Button { Content = label, Padding = new Thickness(9, 5, 9, 5) };
        button.Click += (_, _) => _ = Run(action);
        return button;
    }

    private void Local()
    {
        _system = false;
        _systemMessages = [];
        _generation++;
        var messages = DesktopCenter.Snapshot();
        _summary.Text = $"本次运行 · {DesktopCenter.Unread} 条未读。系统消息仅在点击读取并获得授权后显示。";
        _list.Children.Clear();
        if (messages.Length == 0) { _list.Children.Add(Text("暂时没有本地通知")); return; }
        var row = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 6 };
        row.Children.Add(ActionButton("全部已读", () => { DesktopCenter.Update(0, false); return Task.CompletedTask; }));
        if (messages.Any(item => !item.Unread))
            row.Children.Add(ActionButton("清除已读", () => { DesktopCenter.ClearRead(); return Task.CompletedTask; }));
        row.Children.Add(ActionButton("清空本地记录", () => { DesktopCenter.Update(0, true); return Task.CompletedTask; }));
        row.Children.Add(ActionButton(_unreadOnly ? "显示全部" : "仅未读", () =>
        {
            _unreadOnly = !_unreadOnly;
            _page = 0;
            Local();
            return Task.CompletedTask;
        }));
        _list.Children.Add(row);
        if (_unreadOnly) messages = Array.FindAll(messages, item => item.Unread);
        if (messages.Length == 0) { _list.Children.Add(Text("没有未读通知")); return; }
        ShowPage(messages);
    }

    private void AddPager(StackPanel host, int last, Action refresh)
    {
        _page = Math.Clamp(_page, 0, last);
        if (last == 0) return;
        var pager = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 10 };
        Button Page(string title, int delta)
        {
            var button = ActionButton(title, () =>
            {
                _page += delta;
                refresh();
                _scroll.ChangeView(null, 0, null, true);
                return Task.CompletedTask;
            });
            button.IsEnabled = _page + delta >= 0 && _page + delta <= last;
            return button;
        }
        pager.Children.Add(Page("上一页", -1));
        pager.Children.Add(new TextBlock { Text = $"{_page + 1} / {last + 1}", VerticalAlignment = VerticalAlignment.Center });
        pager.Children.Add(Page("下一页", 1));
        host.Children.Add(pager);
    }

    private void ShowPage(CenterNotice[] messages)
    {
        string query = _search.Text.Trim();
        if (query.Length > 0)
        {
            messages = Array.FindAll(messages, item =>
                item.Title.Contains(query, StringComparison.CurrentCultureIgnoreCase) ||
                item.Detail.Contains(query, StringComparison.CurrentCultureIgnoreCase));
            if (messages.Length == 0) { _list.Children.Add(Text("没有匹配的通知")); return; }
        }
        AddPager(_list, (messages.Length - 1) / PageSize, () => { if (_system) SystemPage(); else Local(); });
        foreach (var message in messages.Skip(_page * PageSize).Take(PageSize)) AddMessage(message, _system);
    }

    private async Task SystemAsync()
    {
        _system = true;
        _systemReady = false;
        _systemMessages = [];
        _page = 0;
        int version = ++_generation;
        _list.Children.Clear();
        _summary.Text = "正在检查 Windows 通知权限…";
        _list.Children.Add(ActionButton("系统通知访问权限", () => Settings("privacy-notifications")));
        var messages = await DesktopCenter.SystemAsync(_reads!.Token);
        if (version != _generation) return;
        _systemMessages = messages;
        SystemPage();
    }

    // Retain the snapshot only while the system view is open. Moving between
    // pages does not reread notifications or request additional permissions.
    private void SystemPage()
    {
        _systemReady = true;
        _list.Children.Clear();
        _list.Children.Add(ActionButton("系统通知访问权限", () => Settings("privacy-notifications")));
        _summary.Text = $"Windows · {_systemMessages.Length} 条近期通知。关闭面板后释放内容，移除会同步影响系统通知。";
        ShowPage(_systemMessages);
    }

    private void AddMessage(CenterNotice message, bool system)
    {
        var card = new StackPanel { Spacing = 3, Padding = new Thickness(6, 4, 6, 6) };
        var header = Text($"{(message.Unread ? "●  " : "")}{message.Title}    {message.Date.ToLocalTime():MM/dd HH:mm}");
        header.FontWeight = Microsoft.UI.Text.FontWeights.SemiBold;
        card.Children.Add(header);
        card.Children.Add(Text(message.Detail));
        var actions = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 5 };
        if (message.Unread) actions.Children.Add(ActionButton("已读", () =>
        {
            DesktopCenter.Update(message.Id, false);
            return Task.CompletedTask;
        }));
        actions.Children.Add(ActionButton(system ? "从系统移除" : "移除", () =>
        {
            if (system)
            {
                DesktopCenter.DismissSystem(message);
                _systemMessages = Array.FindAll(_systemMessages, notice => notice.Id != message.Id);
                SystemPage();
            }
            else DesktopCenter.Update(message.Id, true);
            return Task.CompletedTask;
        }));
        card.Children.Add(actions);
        _list.Children.Add(card);
    }

    private async Task TrayAsync()
    {
        int version = ++_generation;
        _list.Children.Clear();
        _summary.Text = "正在读取 Windows 托盘…";
        _list.Children.Add(ActionButton("DeskTodo 托盘菜单", () =>
        {
            App.Current.ShowTrayContextMenuForOnboarding();
            return Task.CompletedTask;
        }));
        if (!LoginShell.Live) { _summary.Text = "隔离预览 · 不操作系统托盘"; return; }
        var controls = await TrayControl.ReadAsync(_reads!.Token);
        if (version != _generation) return;
        _summary.Text = $"Windows 托盘 · {controls.Length} 个可用控件。点击打开，右键请求菜单。隐藏图标可从系统展开后刷新。";
        ShowTrayItems(controls);
    }

    private void ShowTrayItems(TrayControl[] controls)
    {
        if (controls.Length == 0)
        {
            _list.Children.Add(Text("未找到可用图标。请展开系统托盘后刷新。"));
            return;
        }
        var filter = new TextBox { PlaceholderText = "搜索托盘图标", Text = _trayQuery };
        _list.Children.Add(filter);
        var items = new StackPanel { Spacing = 5 };
        _list.Children.Add(items);
        var ordered = controls.OrderByDescending(item => item.More).ToArray();
        void Render()
        {
            items.Children.Clear();
            string query = _trayQuery.Trim();
            var matches = query.Length == 0 ? ordered : Array.FindAll(ordered,
                item => item.Label.Contains(query, StringComparison.CurrentCultureIgnoreCase));
            if (matches.Length == 0) { items.Children.Add(Text("没有匹配的托盘图标")); return; }
            AddPager(items, (matches.Length - 1) / PageSize, Render);
            foreach (var item in matches.Skip(_page * PageSize).Take(PageSize))
            {
                var row = new Grid { ColumnSpacing = 5 };
                row.ColumnDefinitions.Add(new ColumnDefinition());
                row.ColumnDefinitions.Add(new ColumnDefinition { Width = GridLength.Auto });
                var button = ActionButton("", () => item.ActivateAsync(false));
                button.Tag = item.Label;
                var text = Text((item.More ? "⌃  " : "●  ") + item.Label);
                text.MaxLines = 2;
                text.TextTrimming = TextTrimming.CharacterEllipsis;
                button.Content = text;
                button.HorizontalContentAlignment = HorizontalAlignment.Left;
                button.HorizontalAlignment = HorizontalAlignment.Stretch;
                ToolTipService.SetToolTip(button, item.Label);
                button.RightTapped += (_, e) => { e.Handled = true; _ = Run(() => item.ActivateAsync(true)); };
                row.Children.Add(button);
                if (!item.More)
                {
                    var menu = ActionButton("菜单", () => item.ActivateAsync(true));
                    Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(menu, item.Label + " 菜单");
                    Grid.SetColumn(menu, 1);
                    row.Children.Add(menu);
                }
                items.Children.Add(row);
            }
        }
        filter.TextChanged += (_, _) => { _trayQuery = filter.Text; _page = 0; Render(); };
        Render();
    }
}

public sealed partial class FileBrowserPane
{
    private async Task ShowCenterAsync(bool notifications)
    {
        var panel = new DesktopCenterPanel(notifications);
        var dialog = new ContentDialog { Title = notifications ? "通知中心" : "系统托盘",
            Content = panel, XamlRoot = XamlRoot, CloseButtonText = "关闭" };
        panel.OpenPanel();
        try { await dialog.ShowAsync(); }
        finally { panel.ClosePanel(); }
    }

    private async Task RebuildFolderAsync()
    {
        if (_loading || Location is not { InArchive: false } folder || App.Current.WidgetManager is not { } manager)
            throw new IOException("请进入原文件夹或选中一个本地文件夹。");
        var path = folder.PathOnDisk;
        if (Rows.SelectedItems.Count != 0)
        {
            if (Rows.SelectedItems.Count != 1 || Rows.SelectedItem is not BrowserEntry { Folder: true } row)
                throw new IOException("请选择一个文件夹，或取消选择以使用当前目录。");
            path = FileBrowser.ChildPath(path, row.Name);
        }
        if (!await AskAsync("从文件夹重建格子", Note("将重新显示此目录的当前内容，不移动文件。有历史布局时会沿用名称和位置。\n" + path), "重建")) return;
        await manager.RebuildFolderAsync(path);
        Status.Text = "已重建格子 · " + Path.GetFileName(path);
    }
}
