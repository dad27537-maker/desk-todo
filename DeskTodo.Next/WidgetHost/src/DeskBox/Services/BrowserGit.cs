using System.Diagnostics;
using System.Text;

namespace DeskBox.Services;

internal static class BrowserGit
{
    private static async Task<string> Query(string folder, CancellationToken token, params string[] args)
    {
        using var installation = Microsoft.Win32.Registry.LocalMachine.OpenSubKey(@"SOFTWARE\GitForWindows");
        using var local = Microsoft.Win32.Registry.CurrentUser.OpenSubKey(@"SOFTWARE\GitForWindows");
        string root = installation?.GetValue("InstallPath") as string ?? local?.GetValue("InstallPath") as string ??
            Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.ProgramFiles), "Git");
        string exe = Path.Combine(root, "cmd", "git.exe");
        if (!Path.IsPathFullyQualified(exe) || !File.Exists(exe)) throw new IOException("未找到 Git for Windows。");
        var info = new ProcessStartInfo(exe)
        {
            WorkingDirectory = folder, CreateNoWindow = true, UseShellExecute = false,
            RedirectStandardOutput = true, StandardOutputEncoding = Encoding.UTF8, RedirectStandardError = true,
            RedirectStandardInput = true
        };
        foreach (string key in info.Environment.Keys.Where(k => k.StartsWith("GIT_", StringComparison.OrdinalIgnoreCase)).ToArray())
            info.Environment.Remove(key);
        info.Environment["GIT_TERMINAL_PROMPT"] = "0";
        info.Environment["GIT_OPTIONAL_LOCKS"] = "0";
        foreach (string arg in new[] { "-c", "core.fsmonitor=false", "-c", "core.hooksPath=NUL", "-c", "core.untrackedCache=false" }.Concat(args))
            info.ArgumentList.Add(arg);
        using var git = Process.Start(info) ?? throw new IOException("Git 启动失败。");
        git.StandardInput.Close();
        using var stop = token.Register(() => { try { if (!git.HasExited) git.Kill(true); } catch { } });
        try
        {
            var errors = git.StandardError.ReadToEndAsync(token);
            var output = new StringBuilder();
            var buffer = new char[8192];
            int n;
            while ((n = await git.StandardOutput.ReadAsync(buffer, token)) != 0)
            {
                if (output.Length + n > 4 * 1024 * 1024) throw new IOException("Git 变更过多，请在子目录中查看。");
                output.Append(buffer, 0, n);
            }
            await git.WaitForExitAsync(token);
            await errors;
            if (git.ExitCode != 0) throw new IOException("当前目录不是可读取的 Git 工作树。");
            return output.ToString();
        }
        finally { try { if (!git.HasExited) git.Kill(true); } catch { } }
    }

    internal static async Task<Dictionary<string,string>> ReadAsync(string folder, CancellationToken token)
    {
        if (folder.StartsWith(@"\\") || new DriveInfo(Path.GetPathRoot(folder)!).DriveType != DriveType.Fixed)
            throw new IOException("Git 状态仅用于本地固定磁盘。");
        using var deadline = CancellationTokenSource.CreateLinkedTokenSource(token);
        deadline.CancelAfter(TimeSpan.FromSeconds(12));
        string prefix = (await Query(folder, deadline.Token, "rev-parse", "--show-prefix")).TrimEnd('\r','\n');
        string raw = await Query(folder, deadline.Token, "status", "--porcelain=v1", "-z", "--no-renames",
            "--untracked-files=normal", "--ignore-submodules=all", "--", ".");
        return Parse(prefix, raw);
    }

    internal static Dictionary<string,string> Parse(string prefix, string raw)
    {
        Dictionary<string,string> result = new(StringComparer.OrdinalIgnoreCase);
        foreach (string record in raw.Split('\0', StringSplitOptions.RemoveEmptyEntries))
        {
            if (record.Length < 4 || !record.AsSpan(3).StartsWith(prefix, StringComparison.Ordinal)) continue;
            string path = record[(3 + prefix.Length)..];
            int slash = path.IndexOf('/');
            string key = slash < 0 ? path : path[..slash];
            if (key.Length == 0) continue;
            string code = record[..2];
            string label = code switch
            {
                "??" => "未跟踪",
                "AA" or "DD" => "冲突",
                _ when code.Contains('U') => "冲突",
                _ when code.Contains('D') => "删除",
                _ when code.Contains('A') => "新增",
                "M " => "暂存",
                "MM" => "暂存+改",
                _ => "修改"
            };
            if (result.TryGetValue(key, out string? prior) && prior != label)
                label = prior == "冲突" || label == "冲突" ? "冲突" : "多项";
            result[key] = label;
        }
        return result;
    }
}
