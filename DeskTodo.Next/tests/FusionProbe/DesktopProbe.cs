using System.Diagnostics;
using System.Reflection;
using DeskBox.Services;
using Microsoft.Win32;

internal static class DesktopProbe
{
    private const BindingFlags All = BindingFlags.Public | BindingFlags.Static | BindingFlags.Instance | BindingFlags.NonPublic;
    private static Type Service(string name) => typeof(FileService).Assembly.GetType("DeskBox.Services." + name, true)!;
    private static object Run(object type, string name, params object[] args) =>
        (type as Type ?? type.GetType()).GetMethod(name, All)!.Invoke(type is Type ? null : type, args);

    internal static async Task CheckServices(string root, Action<bool,string> check)
    {
        if (!DeskBoxDataPathService.Current.IsDevelopmentRoot) throw new Exception("Isolated profile required");
        var shell = Service("BrowserShell");
        var export = Directory.CreateDirectory(Path.Combine(root, "shell-export")).FullName;
        string app = @"C:\Program Files\Desk & Todo\DeskTodo.Next.exe";
        Run(Service("LoginShell"), "Export", export, @".\测试帐户", app);
        foreach (string file in Directory.GetFiles(export, "*.xml"))
        {
            var xml = System.Xml.Linq.XDocument.Load(file);
            var ns = xml.Root.Name.Namespace;
            var profile = xml.Root.Element(ns + "Profiles").Element(ns + "Profile");
            var config = xml.Root.Element(ns + "Configs").Element(ns + "Config");
            bool recovery = Path.GetFileName(file).StartsWith("Explorer");
            check(xml.Root.Name.LocalName == "ShellLauncherConfiguration" &&
                (string)profile.Attribute("Id") == (string)config.Element(ns + "Profile").Attribute("Id") &&
                (string)config.Element(ns + "Account").Attribute("Name") == @".\测试帐户" &&
                (string)profile.Element(ns + "Shell").Attribute("Shell") ==
                    (recovery ? @"%SystemRoot%\explorer.exe" : $"\"{app}\" --desktop-shell"),
                recovery ? "Explorer recovery profile" : "login configuration, account mapping and quoted path");
        }
        bool Match(bool win, bool shift, bool ctrl, bool alt) => (bool)Run(shell,"Match",win,shift,ctrl,alt);
        check(Match(true,false,false,false) && !Match(false,false,false,false) &&
            !Match(true,false,true,false) && !Match(true,true,false,false) && !Match(true,false,false,true), "Win+E shortcut modifiers");
        var id = Guid.NewGuid().ToString("N");
        string exe = Path.GetFullPath(Path.Combine(AppContext.BaseDirectory, "..", "FolderProbe.exe"));
        var key = @"Software\DeskTodo.Test." + id;
        try
        {
            using var parent = Registry.CurrentUser.CreateSubKey(key, true);
            void Apply(bool enabled) => Run(shell, "SetVerb", parent, exe, id, enabled);
            parent.SetValue("", "original");
            Apply(true);
            Apply(true);
            using (var command = parent.OpenSubKey(@"DeskTodo.OpenFolder\command"))
                check(command?.GetValue("") as string == $"\"{exe}\" --desk-folder {id} \"%1\\.\"", "folder verb quoting in isolated test key");
            Apply(false);
            check(parent.GetValue("") as string == "original", "restore previous shell default");
            Apply(true);
            parent.SetValue("", "user-change");
            Apply(false);
            check(parent.GetValue("") as string == "user-change", "preserve third-party shell change");
            parent.DeleteValue("");
            Apply(true);
            Apply(false);
            check(parent.GetValue("") == null, "restore missing previous verb");
        }
        finally { Registry.CurrentUser.DeleteSubKeyTree(key, false); }

        var folder = Directory.CreateDirectory(Path.Combine(root, "带 空格的路径")).FullName;
        using var stop = new CancellationTokenSource(TimeSpan.FromSeconds(10));
        var received = new TaskCompletionSource<string>(TaskCreationOptions.RunContinuationsAsynchronously);
        var listening = (Task)Run(shell, "Listen", id, (Action<string>)(path => received.TrySetResult(path)), stop.Token);
        var start = new ProcessStartInfo(exe) { UseShellExecute = false, CreateNoWindow = true };
        start.ArgumentList.Add("--desk-folder");
        start.ArgumentList.Add(id);
        start.ArgumentList.Add(folder + @"\.");
        using (var process = Process.Start(start))
        {
            await process.WaitForExitAsync(stop.Token);
            string routed = await received.Task.WaitAsync(stop.Token);
            check(process.ExitCode == 0 && Path.TrimEndingDirectorySeparator(routed) == folder,
                "real native folder command and current-user pipe, Unicode and spaces");
        }
        stop.Cancel();
        try { await listening; } catch (OperationCanceledException) { }

        var store = Service("BrowserStore");
        var packages = ((System.Collections.IEnumerable)Run(store, "Catalog")).Cast<object>().ToArray();
        check(packages.Length >= 8 && ((System.Text.Json.Nodes.JsonArray)Run(store,"Themes")).Count >= 10, "pinned add-ons and themes");
        var package = packages.First();
        bool Installed() => (bool)package.GetType().GetProperty("Installed", All).GetValue(package);
        try
        {
            await (Task)Run(package,"InstallAsync",CancellationToken.None,new MemoryStream(new byte[4]));
            throw new Exception("bad package accepted");
        }
        catch (InvalidDataException) { check(!Installed(), "reject invalid plugin package without installing"); }
        string sample = Path.GetFullPath(Path.Combine(AppContext.BaseDirectory, "..", "official-hyperdownload.zip"));
        if (File.Exists(sample))
        {
            await (Task)Run(package,"InstallAsync",CancellationToken.None,File.OpenRead(sample));
            check(Installed(), "install verified HyperDownload into disposable profile only");
            Run(package,"Remove");
            check(!Installed(), "uninstall test package without running it");
        }
        var git = Service("BrowserGit");
        var parse = (Dictionary<string,string>)Run(git, "Parse", "sub/", " M sub/a.txt\0?? sub/dir/name\0UU sub/dir/c\0M  other/a.txt\0");
        check(parse.Count == 2 && parse["dir"] == "冲突" && parse["a.txt"] == "修改", "Git subfolder and conflict status");
        var init = new ProcessStartInfo("git.exe") { UseShellExecute = false, CreateNoWindow = true, WorkingDirectory = folder };
        init.ArgumentList.Add("init");
        init.ArgumentList.Add("--quiet");
        using (var g = Process.Start(init)) { await g.WaitForExitAsync(); if (g.ExitCode != 0) throw new Exception("git init"); }
        File.WriteAllText(Path.Combine(folder,"新 建.txt"),"fresh");
        var result = await (Task<Dictionary<string,string>>)Run(git,"ReadAsync",folder,CancellationToken.None);
        check(result["新 建.txt"] == "未跟踪", "real Git status on isolated Unicode repository");
    }
}
