using System.Diagnostics;
using System.Text;
using System.Text.Json;

namespace DeskBox.Services;

public sealed class DriveHit(string path)
{
    public string Path => path;
    public string Name => System.IO.Path.GetFileName(path);
}

/// Native jobs live only as long as their requests. No shell command line,
/// shared manifest, UI-thread disk probes or background service.
internal static class RustyFiles
{
    private static readonly string Home = Path.Combine(AppContext.BaseDirectory, "RustyFiles");
    private static readonly UTF8Encoding Utf8 = new(false, true);
    private static readonly SemaphoreSlim IndexGate = new(1, 1);
    internal static string Profile => Path.Combine(DeskBoxDataPathService.Current.IsDevelopmentRoot
        ? DeskBoxDataPathService.Current.RootPath
        : Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),
        "DeskTodo.Next", "RustyFiles");

    internal sealed class PasswordRequired : IOException
    {
        internal PasswordRequired() : base("需要密码或密码不正确。") { }
    }

    internal sealed class Options
    {
        internal string? Password;
        internal int Level = 4;
        internal long? Volume;
        internal int Verify;
        internal long Limit;
        private StreamWriter? _control;
        private bool _paused;
        internal void SetPaused(bool pause)
        {
            lock (this)
            {
                _paused = pause;
                try { _control?.WriteLine(pause ? "pause" : "resume"); }
                catch (Exception ex) when (ex is IOException or ObjectDisposedException) { }
            }
        }

        internal void Connect(StreamWriter? stream)
        {
            lock (this)
            {
                _control = stream;
                if (stream != null && _paused) SetPaused(true);
            }
        }
        internal string Encode() => new System.Text.Json.Nodes.JsonObject
        {
            ["password"] = string.IsNullOrEmpty(Password) ? null : Password,
            ["level"] = Level, ["volume"] = Volume, ["verify"] = Verify, ["limit"] = Limit
        }.ToJsonString();
    }

    internal static async Task ConvertAsync(string[] paths, string format, string[] options, CancellationToken token)
    {
        token.ThrowIfCancellationRequested();
        var start = new ProcessStartInfo(Path.Combine(Home, "convert.exe"))
        {
            WorkingDirectory = Home, UseShellExecute = false, CreateNoWindow = true,
            RedirectStandardOutput = true, RedirectStandardError = true, StandardOutputEncoding = Utf8, StandardErrorEncoding = Utf8
        };
        start.ArgumentList.Add("convert");
        foreach (string path in paths) start.ArgumentList.Add(path);
        start.ArgumentList.Add("--to");
        start.ArgumentList.Add(format);
        foreach (string value in options) start.ArgumentList.Add(value);
        start.Environment["RAYON_NUM_THREADS"] = "2";
        using var process = Process.Start(start) ?? throw new IOException("无法启动转换引擎。");
        var output = process.StandardOutput.ReadToEndAsync();
        var errors = process.StandardError.ReadToEndAsync();
        await process.WaitForExitAsync().ConfigureAwait(false);
        string details = (await output + " " + await errors).Trim();
        if (process.ExitCode != 0) throw new IOException(details.Length > 0 ? details : "所选文件不支持这种格式。");
    }

    private static async Task RunAsync(string[] request, CancellationToken token, Action<JsonElement> receive, Options? options = null)
    {
        token.ThrowIfCancellationRequested();
        var start = new ProcessStartInfo(Path.Combine(Home, "desk-files.exe"))
        {
            WorkingDirectory = Home, CreateNoWindow = true, UseShellExecute = false,
            RedirectStandardInput = true, RedirectStandardOutput = true, RedirectStandardError = true,
            StandardInputEncoding = Utf8, StandardOutputEncoding = Utf8, StandardErrorEncoding = Utf8
        };
        start.Environment["RAYON_NUM_THREADS"] = "3";
        using var process = Process.Start(start) ?? throw new IOException("无法启动文件引擎。");
        try
        {
            var error = process.StandardError.ReadToEndAsync();
            using (var json = new Utf8JsonWriter(process.StandardInput.BaseStream))
            {
                json.WriteStartArray();
                if (options != null) json.WriteStringValue(options.Encode());
                foreach (string part in request) json.WriteStringValue(part);
                json.WriteEndArray();
                await json.FlushAsync(token).ConfigureAwait(false);
            }
            await process.StandardInput.WriteLineAsync().ConfigureAwait(false);
            if (request[0] == "copy") options?.Connect(process.StandardInput);
            using var cancel = token.Register(() =>
            {
                try
                {
                    // No user files written by interactive directory reads.
                    if (request[0] == "list") process.Kill();
                    else { options?.Connect(null); process.StandardInput.Close(); }
                }
                catch (Exception ex) when (ex is InvalidOperationException or IOException or System.ComponentModel.Win32Exception) { }
            });
            while (await process.StandardOutput.ReadLineAsync().ConfigureAwait(false) is { } line)
            {
                using var result = JsonDocument.Parse(line);
                receive(result.RootElement);
            }
            await process.WaitForExitAsync().ConfigureAwait(false);
            string message = (await error.ConfigureAwait(false)).Trim();
            token.ThrowIfCancellationRequested();
            if (process.ExitCode == 3) throw new PasswordRequired();
            if (process.ExitCode != 0)
                throw new IOException(message.Length > 0 ? message : $"文件引擎退出，错误码 {process.ExitCode}。");
        }
        finally
        {
            options?.Connect(null);
            if (!process.HasExited)
            {
                process.StandardInput.Close();
                await process.WaitForExitAsync().ConfigureAwait(false);
            }
        }
    }

    internal static async Task<List<BrowserEntry>> ListAsync(BrowserLocation location, CancellationToken token, string? password = null)
    {
        List<BrowserEntry> rows = [];
        await RunAsync(["list", location.PathOnDisk, location.Prefix!], token, item =>
        {
            bool folder = item[1].GetBoolean();
            long time = item[3].GetInt64();
            rows.Add(new BrowserEntry
            {
                Name = item[0].GetString()!, Folder = folder, Size = item[2].GetInt64(),
                Modified = folder || time <= 0 || time > 253402300799999 ? default :
                    DateTimeOffset.FromUnixTimeMilliseconds(time).LocalDateTime
            });
        }, password == null ? null : new Options { Password = password }).ConfigureAwait(false);
        return rows;
    }

    internal static Task OperateAsync(string[] args, IProgress<int> progress, CancellationToken token, Options? options = null) =>
        Task.Run(() => RunAsync(args, token, row =>
        {
            int total = row[1].GetInt32();
            if (total > 0) progress.Report(Math.Clamp(100 * row[0].GetInt32() / total, 0, 100));
        }, options), token);

    internal static async Task SearchAsync(string query, bool rebuild, CancellationToken token,
        Action<DriveMatches> report, string[]? roots = null)
    {
        await IndexGate.WaitAsync(token);
        try
        {
            bool fixture = roots != null;
            if (fixture && !DeskBoxDataPathService.Current.IsDevelopmentRoot)
                throw new InvalidOperationException("测试目录仅限隔离配置。");
            roots ??= await Task.Run(() => DriveInfo.GetDrives().Where(d => d.DriveType == DriveType.Fixed && d.IsReady)
                .Select(d => d.RootDirectory.FullName).ToArray(), token);
            if (roots.Length == 0) throw new IOException("未找到可用的本地固定磁盘。");
            foreach (string root in roots)
            {
                token.ThrowIfCancellationRequested();
                report(new(root, "loading", 0, []));
                string cache = Path.Combine(Profile, "Index", fixture ? "fixture" : root[..1]);
                DriveMatches? batch = null;
                try
                {
                    await Task.Run(() => RunAsync([rebuild ? "rebuild" : "search", root, cache, query], token, row =>
                    {
                        batch = new(root, row[0].GetString()!, row[1].GetInt64(),
                            row[3].EnumerateArray().Select(p => p.GetString()!).ToArray());
                    }), token);
                }
                catch (IOException ex) { batch = new(root, "error", 0, [], ex.Message); }
                token.ThrowIfCancellationRequested();
                report(batch ?? throw new IOException("索引引擎未返回结果。"));
            }
        }
        finally { IndexGate.Release(); }
    }

    internal sealed record DriveMatches(string Root, string Phase, long Count, string[] Paths, string? Error = null);
}
