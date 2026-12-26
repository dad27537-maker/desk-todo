using DeskBox.Services;
using DeskBox.Services.DragDrop;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using System.Text.Json;

namespace DeskBox.Views;

public sealed partial class FileBrowserPane
{
    private static StackPanel Line(params UIElement[] items)
    {
        var panel = Stack(items);
        panel.Orientation = Orientation.Horizontal;
        panel.Spacing = 6;
        return panel;
    }

    private async Task RemoteAsync()
    {
        if (Location is not { InArchive: false } loc) return;
        var files = Selection();
        var address = new TextBox { Header = "服务器目录（不包含密码）", Text = "sftp://", PlaceholderText = "sftp://user@host/path" };
        var password = new PasswordBox { Header = "密码（可选，FTP 明文传输）" };
        var connect = new Button { Content = "连接" };
        var up = new Button { Content = "上一级" };
        var select = new Button { Content = "打开 / 下载" };
        var upload = new Button { Content = "上传所选文件" };
        var commands = Line(up, select, upload);
        var status = Note($"下载到 {loc.PathOnDisk}");
        var choose = new ListView { Height = 190, SelectionMode = ListViewSelectionMode.Single };
        var confirm = new CheckBox { Content = "确认将此文件上传到所列目录", Visibility = Visibility.Collapsed };
        var trust = new Button { Content = "核对指纹后信任此主机", Visibility = Visibility.Collapsed };
        var dialog = new ContentDialog { Title = "FTP / SFTP", XamlRoot = XamlRoot,
            Content = Stack(address, password, Line(connect, trust), status, choose, commands, confirm), CloseButtonText = "断开" };
        await using var network = new BrowserNetwork();
        var entries = new List<(string Name, bool Folder)>();
        string? current = null, fingerprint = null, target = null;
        bool busy = false, closed = false, changed = false;
        void Update()
        {
            connect.IsEnabled = trust.IsEnabled = password.IsEnabled = address.IsEnabled = !busy;
            up.IsEnabled = !busy && current != null;
            select.IsEnabled = !busy && current != null && choose.SelectedIndex >= 0;
            upload.IsEnabled = !busy && current != null && files.Length == 1;
        }
        void Reset()
        {
            current = null;
            choose.ItemsSource = null;
            trust.Visibility = confirm.Visibility = Visibility.Collapsed;
            confirm.IsChecked = false;
            Update();
        }
        async Task Execute(string operation)
        {
            if (closed || busy) return;
            busy = true;
            Update();
            try
            {
                var url = address.Text.Trim();
                if (!Uri.TryCreate(url, UriKind.Absolute, out var uri) || uri.Scheme is not ("sftp" or "ftp") ||
                    uri.Host.Length == 0 || uri.UserInfo.Contains(':') || url.Contains('\\') ||
                    url.Any(char.IsControl) || uri.Fragment.Length > 0 || uri.Query.Length > 0)
                    throw new IOException("请使用 ftp:// 或 sftp:// 地址，密码填入单独输入框。");
                if (operation == "trust" && target != null && fingerprint != null)
                {
                    await network.SendAsync("trust", target, fingerprint);
                    var result = await network.ReadAsync();
                    if (result[0].GetString() != "done") throw new IOException("未能保存主机指纹。");
                    trust.Visibility = Visibility.Collapsed;
                }
                if (operation == "up")
                {
                    int last = url.TrimEnd('/').LastIndexOf('/');
                    url = last <= url.IndexOf("://", StringComparison.Ordinal) + 2
                        ? url.TrimEnd('/') + "/" : url.TrimEnd('/')[..(last + 1)];
                    address.Text = url;
                }
                if (operation == "open" && choose.SelectedIndex >= 0)
                {
                    var entry = entries[choose.SelectedIndex];
                    if (entry.Folder)
                    {
                        url = url.TrimEnd('/') + "/" + entry.Name;
                        address.Text = url;
                    }
                    else
                    {
                        var path = FileBrowser.ChildPath(loc.PathOnDisk, entry.Name);
                        StoreVirtualizedPathPolicy.ThrowIfWriteBlockedDestination(path);
                        if (await Task.Run(() => Path.Exists(path))) throw new IOException("本地已有同名项目。");
                        status.Text = "正在下载 " + entry.Name;
                        await network.SendAsync("get", url, password.Password, entry.Name, loc.PathOnDisk);
                        var result = await network.ReadAsync();
                        if (result[0].GetString() != "done") throw new IOException(result[1].GetString());
                        changed = true;
                        status.Text = "已下载到 " + path;
                        return;
                    }
                }
                if (operation == "upload")
                {
                    if (confirm.IsChecked != true)
                    {
                        confirm.Visibility = Visibility.Visible;
                        status.Text = files[0] + " → " + url;
                        return;
                    }
                    confirm.IsChecked = false;
                    confirm.Visibility = Visibility.Collapsed;
                    status.Text = "正在上传…";
                    await network.SendAsync("put", url, password.Password, files[0]);
                    var result = await network.ReadAsync();
                    if (result[0].GetString() != "done") throw new IOException(result[1].GetString());
                }
                Reset();
                status.Text = "正在读取目录…";
                await network.SendAsync("list", url, password.Password);
                var response = await network.ReadAsync();
                if (closed) return;
                if (response[0].GetString() == "key")
                {
                    target = response[1].GetString();
                    fingerprint = response[3].GetString();
                    status.Text = $"请与服务器管理员核对 {target} 的 {response[2]} 指纹\n{fingerprint}";
                    trust.Visibility = Visibility.Visible;
                    return;
                }
                if (response[0].GetString() != "entries") throw new IOException(response[1].GetString());
                entries.Clear();
                foreach (var row in response[1].EnumerateArray())
                    entries.Add((row[0].GetString()!, row[1].GetBoolean()));
                choose.ItemsSource = entries.Select(e => (e.Folder ? "▸ " : "    ") + e.Name).ToArray();
                current = url;
                status.Text = $"{entries.Count} 项 · 下载到 {loc.PathOnDisk}";
            }
            catch (Exception ex) { if (!closed) status.Text = ex.Message; }
            finally { busy = false; if (!closed) Update(); }
        }
        Update();
        address.TextChanged += (_, _) => { if (!busy) Reset(); };
        password.PasswordChanged += (_, _) => { if (!busy) Reset(); };
        choose.SelectionChanged += (_, _) => Update();
        connect.Click += (_, _) => _ = Execute("list");
        up.Click += (_, _) => _ = Execute("up");
        select.Click += (_, _) => _ = Execute("open");
        upload.Click += (_, _) => _ = Execute("upload");
        trust.Click += (_, _) => _ = Execute("trust");
        await dialog.ShowAsync();
        closed = true;
        if (!_disposed && changed) _owner.RefreshFolders(loc.PathOnDisk);
    }

    private async Task FerryAsync()
    {
        if (Location is not { InArchive: false } loc) return;
        var paths = Selection();
        var root = Path.Combine(RustyFiles.Profile, "Ferry");
        var status = Note("正在启动…");
        var visible = new CheckBox { Content = "向附近所有设备显示 5 分钟" };
        var devices = new ComboBox { Header = "附近设备", HorizontalAlignment = HorizontalAlignment.Stretch };
        var code = Note("");
        var accept = new Button { Content = "确认" };
        var reject = new Button { Content = "拒绝" };
        var pending = Line(accept, reject);
        pending.Visibility = Visibility.Collapsed;
        var commands = Line();
        var cancel = new Button { Content = "取消传输", IsEnabled = false };
        var dialog = new ContentDialog { XamlRoot = XamlRoot, Title = "Ferry · 附近传输", CloseButtonText = "停止并关闭",
            Content = Stack(Note($"待发送 {paths.Length} 项 · 接收目录 {loc.PathOnDisk}"), visible, devices, commands,
                status, code, pending, cancel) };
        await using var network = new BrowserNetwork();
        string? peer = null, offer = null, transfer = null;
        bool closed = false;
        List<string> ids = [];
        async Task Send(params string[] args)
        {
            try { await network.SendAsync(args); }
            catch (Exception ex) { if (!closed) status.Text = ex.Message; }
        }
        void Command(string text, string command)
        {
            var button = new Button { Content = text };
            button.Click += (_, _) =>
            {
                if (command == "refresh") { _ = Send(command); return; }
                if (devices.SelectedIndex < 0) { status.Text = "请先选择一台设备。"; return; }
                if (command == "send" && paths.Length == 0) { status.Text = "请先在文件列表选择要发送的项目。"; return; }
                string id = ids[devices.SelectedIndex];
                _ = command == "send" ? Send(["send", id, ..paths]) : Send(command, id);
            };
            commands.Children.Add(button);
        }
        Command("刷新", "refresh");
        Command("配对", "pair");
        Command("测速", "speed");
        Command("发送", "send");
        Command("取消配对", "forget");
        async Task Answer(bool yes)
        {
            try
            {
                if (peer != null) await Send("confirm", peer, yes ? "yes" : "no");
                else if (offer != null)
                {
                    if (yes) StoreVirtualizedPathPolicy.ThrowIfWriteBlockedDestination(loc.PathOnDisk);
                    if (yes) await Send("accept", offer, loc.PathOnDisk);
                    else await Send("reject", offer);
                }
            }
            catch (Exception ex) { status.Text = ex.Message; }
            finally { peer = offer = null; code.Text = ""; pending.Visibility = Visibility.Collapsed; }
        }
        accept.Click += (_, _) => _ = Answer(true);
        reject.Click += (_, _) => _ = Answer(false);
        visible.Checked += (_, _) => _ = Send("visibility", "open");
        visible.Unchecked += (_, _) => _ = Send("visibility", "private");
        cancel.Click += (_, _) => { if (transfer != null) _ = Send("cancel", transfer); };
        async Task Listen()
        {
            try
            {
                while (!closed)
                {
                    var e = await network.ReadAsync();
                    if (closed) break;
                    switch (e[0].GetString())
                    {
                        case "ready": status.Text = "已启动 · 默认仅已配对设备可见"; break;
                        case "peers":
                            var selected = devices.SelectedIndex < 0 ? null : ids[devices.SelectedIndex];
                            ids = e[1].EnumerateArray().Select(p => p[0].GetString()!).ToList();
                            devices.ItemsSource = e[1].EnumerateArray().Select(p => p[1] + (p[2].GetBoolean() ? " · 已配对" : "")).ToArray();
                            devices.SelectedIndex = selected == null ? -1 : ids.IndexOf(selected);
                            break;
                        case "private": visible.IsChecked = false; break;
                        case "code":
                            if (offer != null || peer != null) { await Send("confirm", e[1].ToString(), "no"); break; }
                            peer = e[1].GetString();
                            code.Text = $"请核对两台设备的配对码：{e[2]}";
                            pending.Visibility = Visibility.Visible;
                            break;
                        case "paired": status.Text = e[2].GetBoolean() ? "配对成功" : "配对未完成"; break;
                        case "offer":
                            if (offer != null || peer != null) { await Send("reject", e[1].ToString()); break; }
                            offer = e[1].ToString();
                            code.Text = $"{e[2]} 请求发送 {e[3]} 个文件，共 {e[4]} 字节，首项为 {e[5]}。确认接收？";
                            pending.Visibility = Visibility.Visible;
                            break;
                        case "sending": status.Text = "等待对方接收…"; transfer = e[1].ToString(); cancel.IsEnabled = true; break;
                        case "progress":
                            transfer = e[1].ToString();
                            cancel.IsEnabled = true;
                            status.Text = $"已传输 {e[2]} / {e[3]} 字节";
                            break;
                        case "finished":
                            cancel.IsEnabled = false;
                            status.Text = e[2].GetBoolean() ? "传输完成" : $"传输未完成 {e[3]}";
                            if (!_disposed) _owner.RefreshFolders(loc.PathOnDisk);
                            break;
                        case "speed": status.Text = e[1].GetBoolean() ? $"上传 {e[2]} B/s · 下载 {e[3]} B/s" : $"测速失败 {e[4]}"; break;
                        case "error": status.Text = e[1].ToString(); break;
                    }
                }
            }
            catch (Exception ex) { if (!closed) status.Text = ex.Message; }
        }
        await network.SendAsync("start", root, loc.PathOnDisk, "lan");
        _ = Listen();
        try { await dialog.ShowAsync(); }
        finally { closed = true; }
    }
}
