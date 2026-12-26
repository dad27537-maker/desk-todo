using System.Diagnostics;
using System.IO.Compression;
using System.Net.Http;
using System.Security.Cryptography;
using System.Text.Json.Nodes;

namespace DeskBox.Services;

internal static class BrowserStore
{
    private static readonly HttpClient Download = new(new HttpClientHandler { UseCookies = false })
        { Timeout = TimeSpan.FromMinutes(3) };

    private static JsonArray Read(string name) => JsonNode.Parse(File.ReadAllText(
        Path.Combine(AppContext.BaseDirectory, "RustyFiles", name + ".json")))![name]!.AsArray();

    internal static JsonArray Themes() => Read("themes");

    internal static List<Package> Catalog()
    {
        var result = new List<Package>();
        foreach (var item in Read("addons"))
        {
            if (item?["files"]?["x64"] is not JsonObject asset) continue;
            string id = item["id"]!.ToString(), version = item["version"]!.ToString();
            var url = new Uri(asset["url"]!.ToString());
            string sha = asset["sha256"]!.ToString();
            if (url.Scheme != "https" || url.Host != "github.com" || url.UserInfo.Length > 0 ||
                !url.AbsolutePath.Contains("/releases/download/") ||
                id.Length == 0 || !id.All(c => char.IsAsciiLetterOrDigit(c) || c == '-') ||
                !Version.TryParse(version, out _) || sha.Length != 64 || !sha.All(Uri.IsHexDigit)) continue;
            string author = item["by"]?.ToString() == "community" ? "社区 · " + item["author"] : "RustyFiles";
            string detail = item["summary"]?.ToString() ?? id switch
            {
                "hypertask" => "管理运行中的任务和资源",
                "hyperdownload" => "多连接下载管理器",
                "inalterm" => "实验性 GPU 终端",
                "hypersnip" => "截图和标注工具",
                _ => item["source"]?.ToString() ?? ""
            };
            result.Add(new(id, item["name"]!.ToString(), version, url, sha, asset["size"]!.GetValue<long>(), author, detail));
        }
        return result;
    }

    internal sealed record Package(string Id, string Name, string Version, Uri Url, string Sha, long Size,
        string Author, string Description)
    {
        private string Root => Path.Combine(RustyFiles.Profile, "Addons", Id);
        internal string Folder => Path.Combine(Root, Version);
        private string Exe => Path.Combine(Folder, Id + ".exe");
        internal bool Installed => File.Exists(Exe);

        internal void Launch()
        {
            if (!Installed) throw new IOException("请先安装插件。");
            Process.Start(new ProcessStartInfo(Exe) { WorkingDirectory = Folder, UseShellExecute = true })?.Dispose();
        }

        internal void Remove()
        {
            if (!Directory.Exists(Folder)) return;
            CheckRoot();
            if ((File.GetAttributes(Folder) & FileAttributes.ReparsePoint) != 0)
                throw new IOException("插件目录已变为链接，已停止。");
            Directory.Delete(Folder, true);
        }

        private void CheckRoot()
        {
            for (DirectoryInfo? d = new(Root); d != null; d = d.Parent)
                if (d.Exists && d.Attributes.HasFlag(FileAttributes.ReparsePoint))
                    throw new IOException("插件安装目录不能位于链接内。");
        }

        internal async Task InstallAsync(CancellationToken token, Stream? fixture = null)
        {
            if (Size is <= 0 or > 268435456 || Directory.Exists(Folder)) throw new IOException("包大小异常或版本已存在。");
            CheckRoot();
            Directory.CreateDirectory(Root);
            string stage = Path.Combine(Root, Guid.NewGuid().ToString("N") + ".tmp");
            Directory.CreateDirectory(stage);
            bool moved = false;
            try
            {
                using var response = fixture != null ? null : await Download.GetAsync(Url, HttpCompletionOption.ResponseHeadersRead, token);
                response?.EnsureSuccessStatusCode();
                using var source = fixture ?? await response!.Content.ReadAsStreamAsync(token);
                string zipPath = Path.Combine(stage, ".download");
                using (var zip = new FileStream(zipPath, FileMode.CreateNew, FileAccess.ReadWrite, FileShare.None, 65536, true))
                {
                    var buffer = new byte[65536];
                    int n;
                    while ((n = await source.ReadAsync(buffer, token)) > 0)
                    {
                        if (zip.Length + n > Size) throw new IOException("下载超过清单大小。");
                        await zip.WriteAsync(buffer.AsMemory(0, n), token);
                    }
                    zip.Position = 0;
                    if (zip.Length != Size || !Convert.ToHexString(await SHA256.HashDataAsync(zip, token))
                        .Equals(Sha, StringComparison.OrdinalIgnoreCase)) throw new InvalidDataException("插件校验失败。");
                    zip.Position = 0;
                    using var archive = new ZipArchive(zip, ZipArchiveMode.Read, true);
                    if (archive.Entries.Count > 5000) throw new InvalidDataException("插件项目过多。");
                    long budget = 512L << 20;
                    foreach (var entry in archive.Entries)
                    {
                        token.ThrowIfCancellationRequested();
                        string file = stage;
                        foreach (string part in entry.FullName.TrimEnd('/').Split('/'))
                            file = FileBrowser.ChildPath(file, part);
                        if (entry.FullName.EndsWith('/')) { Directory.CreateDirectory(file); continue; }
                        Directory.CreateDirectory(Path.GetDirectoryName(file)!);
                        using var input = entry.Open();
                        using (var output = new FileStream(file, FileMode.CreateNew, FileAccess.Write, FileShare.None, 65536, true))
                        {
                            while ((n = await input.ReadAsync(buffer, token)) != 0)
                            {
                                if ((budget -= n) < 0) throw new InvalidDataException("插件解压大小超限。");
                                await output.WriteAsync(buffer.AsMemory(0, n), token);
                            }
                        }
                        await File.WriteAllTextAsync(file + ":Zone.Identifier", "[ZoneTransfer]\r\nZoneId=3\r\n", token);
                    }
                }
                File.Delete(zipPath);
                if (!File.Exists(Path.Combine(stage, Id + ".exe"))) throw new IOException("缺少预期的插件程序。");
                token.ThrowIfCancellationRequested();
                Directory.Move(stage, Folder);
                moved = true;
            }
            finally { if (!moved && Directory.Exists(stage)) Directory.Delete(stage, true); }
        }
    }
}
