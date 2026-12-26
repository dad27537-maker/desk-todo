using Microsoft.Win32;
using System.Xml.Linq;

namespace DeskBox.Services;

internal static class LoginShell
{
    internal static bool Live => App.HostedByDeskTodo && DeskBoxDataPathService.TestRootOverride == null;
    internal static bool Active => Live && Environment.GetCommandLineArgs().Contains("--desktop-shell");
    internal static string Edition => Registry.GetValue(
        @"HKEY_LOCAL_MACHINE\SOFTWARE\Microsoft\Windows NT\CurrentVersion", "EditionID", null) as string ?? "未知";
    internal static bool Supported => Edition is "Enterprise" or "EnterpriseS" or "EnterpriseN" or
        "EnterpriseSN" or "Education" or "EducationN" or "IoTEnterprise" or "IoTEnterpriseS";
    internal static string Host => Path.GetFullPath(Path.Combine(AppContext.BaseDirectory, "..", "DeskTodo.Next.exe"));

    internal static XDocument Profile(string account, string program, bool restore)
    {
        if (string.IsNullOrWhiteSpace(account) || account.Any(char.IsControl) ||
            !Path.IsPathFullyQualified(program) || program.IndexOfAny(['"', '%', '\r', '\n']) >= 0)
            throw new IOException("请检查帐户名和完整的本地程序路径。");
        XNamespace ns = "http://schemas.microsoft.com/ShellLauncher/2018/Configuration";
        XNamespace v2 = "http://schemas.microsoft.com/ShellLauncher/2019/Configuration";
        const string explorer = @"%SystemRoot%\explorer.exe";
        string id = Guid.NewGuid().ToString("B").ToUpperInvariant();
        var shell = new XElement(ns + "Shell",
            new XAttribute("Shell", restore ? explorer : $"\"{program}\" --desktop-shell"),
            new XAttribute(v2 + "AppType", "Desktop"), new XAttribute(v2 + "AllAppsFullScreen", false));
        if (!restore)
            shell.Add(new XElement(ns + "ReturnCodeActions", new XElement(ns + "ReturnCodeAction",
                new XAttribute("ReturnCode", 0), new XAttribute("Action", "DoNothing"))));
        shell.Add(new XElement(ns + "DefaultAction", new XAttribute("Action", "RestartShell")));
        return new XDocument(new XElement(ns + "ShellLauncherConfiguration", new XAttribute(XNamespace.Xmlns + "V2", v2),
            new XElement(ns + "Profiles",
                new XElement(ns + "DefaultProfile", new XElement(ns + "Shell", new XAttribute("Shell", explorer))),
                new XElement(ns + "Profile", new XAttribute("Id", id), new XAttribute("Name", restore ? "Explorer" : "DeskTodo"), shell)),
            new XElement(ns + "Configs", new XElement(ns + "Config",
                new XElement(ns + "Account", new XAttribute("Name", account.Trim())),
                new XElement(ns + "Profile", new XAttribute("Id", id))))));
    }

    internal static void Export(string folder, string account, string program)
    {
        string suffix = Guid.NewGuid().ToString("N")[..8];
        // Write recovery first. Never overwrite an administrator's existing profile.
        foreach (bool restore in new[] { true, false })
        {
            var profile = Profile(account, program, restore);
            string name = restore ? "Explorer" : "DeskTodo";
            using var file = new FileStream(Path.Combine(folder, $"{name}-{suffix}.xml"), FileMode.CreateNew);
            profile.Save(file);
        }
    }
}
