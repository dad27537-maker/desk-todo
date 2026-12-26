using DeskBox.Services;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using DesktopFlags = DeskBox.Services.BrowserDesktop.Features;

namespace DeskBox.Views;

public sealed partial class FileBrowserPane
{
    private async Task DesktopOptionsAsync()
    {
        var service = App.Current.FileDesktop;
        CheckBox Option(string label, DesktopFlags bit) => new() { Content = label, IsChecked = service.Active.HasFlag(bit) };
        var folders = Option("接管本用户的文件夹和驱动器默认打开命令", DesktopFlags.Folders);
        var key = Option("Win+E 打开文件管理", DesktopFlags.WinE);
        var look = Option("全局 DirectLook · 在资源管理器和桌面按空格预览", DesktopFlags.DirectLook);
        var dock = Option("显示 Dock · 开始、搜索、文件、收藏、窗口和控制", DesktopFlags.Dock);
        var taskbar = Option("任务栏模式 · 位于屏幕底边，显示运行窗口和时钟", DesktopFlags.Taskbar);
        taskbar.IsEnabled = !LoginShell.Active;
        var floating = Option("浮动任务栏 · 不更改 Windows 工作区大小", DesktopFlags.Floating);
        floating.IsEnabled = taskbar.IsChecked == true;
        taskbar.Checked += (_, _) => floating.IsEnabled = true;
        taskbar.Unchecked += (_, _) => floating.IsEnabled = false;
        var dialogs = Option("在文件管理中选择第三方应用要打开或保存的文件", DesktopFlags.Dialogs);
        var primary = Option("仅主屏显示 Dock 或任务栏", DesktopFlags.PrimaryOnly);
        var home = new Button { Content = "家庭版兼容预设 · 任务栏和文件选择" };
        home.Click += (_, _) =>
        {
            taskbar.IsChecked = dialogs.IsChecked = floating.IsChecked = true;
            dock.IsChecked = false;
        };
        var reset = new CheckBox { Content = $"恢复本次忽略的应用（{service.IgnoredDialogApps.Count}）",
            Visibility = service.IgnoredDialogApps.Count > 0 ? Visibility.Visible : Visibility.Collapsed };
        var panel = Stack(home, Note($"当前版本 · {LoginShell.Edition}。预设将在点击应用后生效，保留 Explorer。"),
            folders, key, Note("保留 Windows 桌面与任务栏。关闭接管或正常退出时还原原有命令。"),
            look, Note("已运行 QuickLook 时由它保留快捷键。"), dock, taskbar, floating, primary,
            Note("任务栏模式优先于 Dock。无法预留底边时，任务栏会浮在可用区域内。"),
            dialogs, Note("支持兼容的打开、保存和文件夹对话框。多选需原应用支持，回填后在原窗口确认。忽略按应用名生效，退出后重置。"), reset);
        if (!await AskAsync("桌面与 Shell", new ScrollViewer { Content = panel, MaxHeight = 430 }, "应用")) return;
        var next = (folders.IsChecked == true ? DesktopFlags.Folders : 0) |
            (key.IsChecked == true ? DesktopFlags.WinE : 0) |
            (look.IsChecked == true ? DesktopFlags.DirectLook : 0) |
            (dock.IsChecked == true ? DesktopFlags.Dock : 0) |
            (taskbar.IsChecked == true ? DesktopFlags.Taskbar : 0) |
            (taskbar.IsChecked == true && floating.IsChecked == true ? DesktopFlags.Floating : 0) |
            (dialogs.IsChecked == true ? DesktopFlags.Dialogs : 0) |
            (primary.IsChecked == true ? DesktopFlags.PrimaryOnly : 0);
        if (next.HasFlag(DesktopFlags.Folders) && !service.Active.HasFlag(DesktopFlags.Folders) &&
            !await AskAsync("确认修改当前用户的文件关联", Note("将写入 HKCU 下 Directory 和 Drive 的默认 Shell 命令。请退出接管后再移动或删除本软件。"), "启用接管")) return;
        await service.ApplyAsync(next);
        if (reset.IsChecked == true) service.IgnoredDialogApps.Clear();
    }

    private async Task LoginShellAsync()
    {
        if (Location is not { InArchive: false } folder) throw new IOException("请先进入导出目录。");
        using var identity = System.Security.Principal.WindowsIdentity.GetCurrent();
        var account = new TextBox { Header = "目标帐户", Text = identity.Name };
        var host = new TextBox { Header = "目标计算机上的程序路径", Text = LoginShell.Host };
        var panel = Stack(Note($"Windows · {LoginShell.Edition}  /  " +
            (LoginShell.Active ? "登录 Shell 运行中" : LoginShell.Supported ? "支持 Shell Launcher v2，请确认已启用组件" :
                "本机不支持登录替换，可为企业版、教育版或 IoT 企业版导出配置")),
            account, host, Note("导出 DeskTodo 与 Explorer 恢复配置。仅限管理员在测试帐户部署，先备份原策略并保留其他管理员帐户。请使用受保护的安装目录。"),
            Note("本次不会修改登录设置。输出目录\n" + folder.PathOnDisk));
        if (!await AskAsync("Windows 登录 Shell", new ScrollViewer { Content = panel, MaxHeight = 420 }, "导出 XML")) return;
        var user = account.Text;
        var exe = host.Text;
        await Task.Run(() => LoginShell.Export(folder.PathOnDisk, user, exe));
        if (!_disposed) Reload();
    }

    private Task DirectLookAsync()
    {
        if (Location is not { InArchive: false }) throw new IOException("请先选择本地文件。");
        var paths = Selection();
        if (paths.Length is < 1 or > 2 || Rows.SelectedItems.Cast<BrowserEntry>().Any(row => row.Folder))
            throw new IOException("请选择一个文件预览，或两个文件对比。");
        App.Current.FileDesktop.Preview(paths);
        return Task.CompletedTask;
    }

    private async Task ThemesAsync()
    {
        var themes = await Task.Run(BrowserStore.Themes);
        if (_disposed) return;
        var names = themes.Select(t => $"{t!["name"]} · {t["author"]}").ToArray();
        var query = new TextBox { PlaceholderText = "按主题名或作者筛选" };
        var list = new ListView { Height = 270 };
        var colors = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 6, Height = 20 };
        int[] visible = [];
        list.SelectionChanged += (_, _) =>
        {
            colors.Children.Clear();
            if (list.SelectedIndex <= 0 || list.SelectedIndex > visible.Length) return;
            var selected = themes[visible[list.SelectedIndex-1]]!;
            foreach (var color in selected["colors"]!.AsArray())
                colors.Children.Add(new Border { Width = 40, Height = 18, CornerRadius = new CornerRadius(5),
                    Background = FileBrowserWindow.ColorBrush(color!.ToString()) });
        };
        void Filter()
        {
            string search = query.Text.Trim();
            visible = Enumerable.Range(0, names.Length).Where(i => names[i].Contains(search, StringComparison.OrdinalIgnoreCase)).ToArray();
            list.ItemsSource = visible.Select(i => names[i]).Prepend("跟随系统").ToArray();
            list.SelectedIndex = 0;
        }
        query.TextChanged += (_, _) => Filter();
        Filter();
        if (await AskAsync("文件管理主题", Stack(query, colors, list), "应用") && list.SelectedIndex >= 0)
        {
            await _owner.StateReady;
            _owner.State["theme"] = list.SelectedIndex == 0 ? null : themes[visible[list.SelectedIndex-1]]!["id"]!.ToString();
            _owner.SetBrowserTheme(themes);
            await _owner.SaveStateAsync();
        }
    }

    private async Task StoreAsync()
    {
        var catalog = BrowserStore.Catalog();
        while (!_disposed)
        {
            var list = new ListView { Height = 220, ItemsSource = catalog.Select(p =>
                $"{(p.Installed ? "已安装" : "可安装")}   {p.Name}   {p.Version}   {p.Author}").ToArray() };
            var detail = Note("");
            var source = Note("");
            var dialog = new ContentDialog { XamlRoot = XamlRoot, Title = "插件商店",
                Content = Stack(list, detail, source, Note("仅安装所选版本，校验通过后可手动启动。插件有自己的程序窗口。")),
                PrimaryButtonText = "安装", CloseButtonText = "关闭" };
            list.SelectionChanged += (_, _) =>
            {
                if (list.SelectedIndex < 0) return;
                var item = catalog[list.SelectedIndex];
                detail.Text = item.Description;
                source.Text = $"{item.Size / 1048576d:0.0} MiB · {item.Url.Host}/{item.Url.Segments[1]}{item.Url.Segments[2]}";
                dialog.PrimaryButtonText = item.Installed ? "启动" : "安装";
                dialog.SecondaryButtonText = item.Installed ? "卸载" : "";
            };
            list.SelectedIndex = 0;
            var choice = await dialog.ShowAsync();
            if (_disposed || choice == ContentDialogResult.None || list.SelectedIndex < 0) break;
            var selected = catalog[list.SelectedIndex];
            if (choice == ContentDialogResult.Secondary)
            {
                if (await AskAsync($"卸载 {selected.Name}", Note("删除该版本的插件目录及其中的文件。\n" + selected.Folder), "卸载"))
                    await Task.Run(selected.Remove);
            }
            else if (selected.Installed) { selected.Launch(); break; }
            else if (await AskAsync("确认安装 " + selected.Name,
                Note($"{selected.Url}\nSHA-256\n{selected.Sha}\n安装目录\n{selected.Folder}"), "下载并校验"))
                await RunToolAsync("正在下载插件并校验", (_, token) => selected.InstallAsync(token));
        }
    }
}
