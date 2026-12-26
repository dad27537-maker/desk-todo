using System.IO.Compression;
using System.Text;

namespace DeskBox.Services;

// An archive location is always a physical archive plus an internal prefix.
// Never pass a member name to the shell or resolve it as a filesystem path.
internal sealed record BrowserLocation(string PathOnDisk, string? Prefix = null)
{
    internal bool InArchive => Prefix != null;
    internal bool NativeArchive => InArchive && !PathOnDisk.EndsWith(".zip", StringComparison.OrdinalIgnoreCase);
    internal string Address => InArchive ? PathOnDisk + "!/" + Prefix : PathOnDisk;
    internal string Title => Prefix is { Length: > 0 } ? Path.GetFileName(Prefix.TrimEnd('/')) :
        Path.GetFileName(PathOnDisk) is { Length: > 0 } name ? name : PathOnDisk;

    internal BrowserLocation? Parent()
    {
        if (Prefix is { Length: > 0 })
            return this with { Prefix = Prefix[..(Prefix.LastIndexOf('/', Prefix.Length - 2) + 1)] };
        return Path.GetDirectoryName(PathOnDisk) is string parent ? new(parent) : null;
    }

    internal static BrowserLocation Parse(string address)
    {
        string value = Environment.ExpandEnvironmentVariables(address.Trim().Trim('"'));
        int split = value.IndexOf("!/", StringComparison.Ordinal);
        string path = split < 0 ? value : value[..split];
        if (!Path.IsPathFullyQualified(path) || path.StartsWith(@"\\.\") || path.StartsWith(@"\\?\"))
            throw new IOException("请输入完整的文件夹或压缩包路径。");
        path = Path.TrimEndingDirectorySeparator(Path.GetFullPath(path));
        if (Directory.Exists(path)) return new(path);
        if (!FileBrowser.IsArchive(path) || !File.Exists(path))
            throw new DirectoryNotFoundException("找不到此目录，请检查路径或设备连接。");
        string folder = split < 0 ? "" : value[(split + 2)..].Trim('/');
        return new(path, folder.Length == 0 ? "" : folder + "/");
    }
}

public sealed class BrowserEntry
{
    public required string Name { get; init; }
    public required bool Folder { get; init; }
    public long Size { get; init; }
    public DateTime Modified { get; init; }
    public bool Zip => !Folder && Name.EndsWith(".zip", StringComparison.OrdinalIgnoreCase);
    public bool Archive => !Folder && FileBrowser.IsArchive(Name);
    public string Glyph => Folder ? "\uE8B7" : Archive ? "\uF012" : Path.GetExtension(Name).ToLowerInvariant() switch
    {
        ".jpg" or ".jpeg" or ".png" or ".webp" or ".gif" or ".bmp" => "\uE91B",
        ".mp4" or ".mov" or ".avi" => "\uE714",
        ".mp3" or ".wav" or ".flac" => "\uE8D6",
        ".pdf" => "\uEA90",
        _ => "\uE8A5"
    };
    public string DateLabel => Modified == default ? "" : Modified.ToString("yyyy-MM-dd HH:mm");
    public string GitLabel { get; init; } = "";
    internal BrowserEntry WithGit(string label) => new()
    {
        Name = Name, Folder = Folder, Size = Size, Modified = Modified, MeasuredSize = MeasuredSize, GitLabel = label
    };
    internal long? MeasuredSize { get; init; }
    internal long SortSize => MeasuredSize ?? Size;
    internal BrowserEntry Measured(long? bytes) => new()
    {
        Name = Name, Folder = Folder, Size = Size, Modified = Modified, MeasuredSize = bytes, GitLabel = GitLabel
    };
    public string SizeLabel => Folder && MeasuredSize == null ? "文件夹" : SortSize switch
    {
        >= 1L << 30 => $"{SortSize / 1073741824d:0.#} GB",
        >= 1 << 20 => $"{SortSize / 1048576d:0.#} MB",
        >= 1024 => $"{SortSize / 1024d:0.#} KB",
        _ => $"{SortSize} B"
    };
}

internal static class FileBrowser
{
    internal static bool IsArchive(string path) => Path.GetExtension(path).ToLowerInvariant() is
        ".zip" or ".7z" or ".rar" or ".tar" or ".gz" or ".tgz" or ".xz" or ".txz" or ".zst"
        or ".tzst" or ".bz2" or ".tbz2" or ".iso" or ".001";

    internal static List<BrowserEntry> Read(BrowserLocation location, CancellationToken token)
    {
        token.ThrowIfCancellationRequested();
        if (location.NativeArchive) return RustyFiles.ListAsync(location, token).GetAwaiter().GetResult();
        if (location.InArchive) return ReadZip(location, token);
        List<BrowserEntry> rows = [];
        foreach (var entry in new DirectoryInfo(location.PathOnDisk).EnumerateFileSystemInfos())
        {
            token.ThrowIfCancellationRequested();
            if ((entry.Attributes & (FileAttributes.Hidden | FileAttributes.System)) != 0 ||
                entry.Name.Equals("desktop.ini", StringComparison.OrdinalIgnoreCase)) continue;
            rows.Add(new()
            {
                Name = entry.Name, Folder = entry is DirectoryInfo,
                Size = entry is FileInfo file ? file.Length : 0, Modified = entry.LastWriteTime
            });
        }
        return rows;
    }

    internal static BrowserEntry[] Filter(List<BrowserEntry> rows, string filter, (int Column, bool Descending)[] columns,
        CancellationToken token)
    {
        // In the common unfiltered case keep one array, not a LINQ builder
        // plus a second copy. The worker never mutates a displayed array.
        var matches = filter.Length == 0 ? rows.ToArray() : rows.Where(row =>
        {
            token.ThrowIfCancellationRequested();
            return row.Name.Contains(filter, StringComparison.OrdinalIgnoreCase);
        }).ToArray();
        Array.Sort(matches, (a, b) =>
        {
            if (a.Folder != b.Folder) return a.Folder ? -1 : 1;
            foreach (var (column, descending) in columns)
            {
                int result = column switch
                {
                    1 => a.Modified.CompareTo(b.Modified),
                    2 => a.SortSize.CompareTo(b.SortSize),
                    3 => string.CompareOrdinal(a.GitLabel, b.GitLabel),
                    _ => StringComparer.CurrentCultureIgnoreCase.Compare(a.Name, b.Name)
                };
                if (result != 0) return descending ? -result : result;
            }
            return StringComparer.CurrentCultureIgnoreCase.Compare(a.Name, b.Name);
        });
        return matches;
    }

    private static ZipArchive OpenZip(string path)
        => ZipFile.OpenRead(path);

    private static List<BrowserEntry> ReadZip(BrowserLocation location, CancellationToken token)
    {
        using var zip = OpenZip(location.PathOnDisk);
        string prefix = location.Prefix!;
        Dictionary<string, BrowserEntry> rows = new(StringComparer.Ordinal);
        bool found = prefix.Length == 0;
        foreach (var member in zip.Entries)
        {
            token.ThrowIfCancellationRequested();
            string key = member.FullName;
            if (!key.StartsWith(prefix, StringComparison.Ordinal) || key.Contains('\\')) continue;
            found = true;
            string tail = key[prefix.Length..];
            int slash = tail.IndexOf('/');
            string name = slash < 0 ? tail : tail[..slash];
            if (name is "" or "." or ".." || name.Any(char.IsControl)) continue;
            if (rows.TryGetValue(name, out var existing))
            {
                if (existing.Folder && slash >= 0) continue;
                throw new InvalidDataException("压缩包中存在重名项目，无法区分。");
            }
            rows.Add(name, new()
            {
                Name = name, Folder = slash >= 0,
                Size = slash >= 0 ? 0 : member.Length,
                Modified = slash >= 0 ? default : member.LastWriteTime.LocalDateTime
            });
        }
        if (!found) throw new DirectoryNotFoundException("压缩包内的目录已不存在。");
        return rows.Values.ToList();
    }

    internal static string? PreviewZipText(BrowserLocation location, string name, CancellationToken token)
    {
        using var zip = OpenZip(location.PathOnDisk);
        var entry = zip.GetEntry(location.Prefix + name) ?? throw new IOException("压缩包内容已更改。");
        using var input = entry.Open();
        byte[] buffer = new byte[16384];
        int count = 0;
        while (count < buffer.Length)
        {
            token.ThrowIfCancellationRequested();
            int read = input.Read(buffer, count, buffer.Length - count);
            if (read == 0) break;
            count += read;
        }
        if (buffer.AsSpan(0, count).Contains((byte)0)) return null;
        return Encoding.UTF8.GetString(buffer, 0, count) + (entry.Length > count ? "\n…" : "");
    }

    internal static string ChildPath(string folder, string name)
    {
        if (string.IsNullOrWhiteSpace(name) || name.EndsWith('.') || name.EndsWith(' ') ||
            name.IndexOfAny(Path.GetInvalidFileNameChars()) >= 0 ||
            System.Text.RegularExpressions.Regex.IsMatch(name.Split('.')[0].TrimEnd(),
                @"^(CON|PRN|AUX|NUL|CONIN\$|CONOUT\$|COM[0-9¹²³]|LPT[0-9¹²³])$",
                System.Text.RegularExpressions.RegexOptions.IgnoreCase | System.Text.RegularExpressions.RegexOptions.CultureInvariant))
            throw new IOException("名称无效，请使用单个文件名。");
        return Path.Combine(folder, name);
    }
}
