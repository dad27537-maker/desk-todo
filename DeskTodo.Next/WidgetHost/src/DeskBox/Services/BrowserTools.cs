using System.Buffers;
using System.Security.Cryptography;
using DeskBox.Services.DragDrop;

namespace DeskBox.Services;

internal static class BrowserTools
{
    internal sealed record Step(string From, string To, long Size, DateTime Stamp)
    {
        internal static Step Capture(string from, string to)
        {
            FileSystemInfo source = Directory.Exists(from) ? new DirectoryInfo(from) : new FileInfo(from);
            if (!source.Exists || (source.Attributes & (FileAttributes.ReparsePoint | FileAttributes.Offline)) != 0)
                throw new IOException($"来源已变化、离线或为链接：{from}");
            return new(from, to, source is FileInfo file ? file.Length : -1, source.LastWriteTimeUtc);
        }
        internal Step Reverse() => new(To, From, Size, Stamp);
    }

    internal static async Task ApplyAsync(FileService service, Step[] steps, string[] protectedPaths, CancellationToken token)
    {
        HashSet<string> targets = new(StringComparer.OrdinalIgnoreCase);
        foreach (var move in steps)
        {
            token.ThrowIfCancellationRequested();
            StoreVirtualizedPathPolicy.ThrowIfWriteBlockedDestination(move.From);
            StoreVirtualizedPathPolicy.ThrowIfWriteBlockedDestination(move.To);
            if (!targets.Add(move.To) || Path.Exists(move.To) && !move.From.Equals(move.To, StringComparison.OrdinalIgnoreCase))
                throw new IOException($"名称冲突，未执行：{move.To}");
            if (Step.Capture(move.From, move.To) != move ||
                service.TransferSessions.IsPathActive(move.From) || service.TransferSessions.IsPathActive(move.To))
                throw new IOException($"项目已改变或正在传输：{move.From}");
            if (move.Size < 0 && protectedPaths.Any(root => FileService.IsPathUnderDirectory(root, move.From) ||
                    FileService.IsPathUnderDirectoryResolved(root, move.From)))
                throw new IOException($"不能更改桌面、格子或程序数据目录：{move.From}");
        }
        using var lease = service.TransferSessions.Begin(steps.Select(m => new FileTransferRegistration(m.From, m.To, m.Size < 0)), true);
        int done = 0;
        try
        {
            for (; done < steps.Length; done++)
            {
                token.ThrowIfCancellationRequested();
                var move = steps[done];
                if (Step.Capture(move.From, move.To) != move) throw new IOException("项目在预览后已变化。");
                await service.RenameEntryAsync(move.From, move.To).ConfigureAwait(false);
            }
        }
        catch
        {
            List<string> left = [];
            while (done > 0)
            {
                var move = steps[--done];
                try
                {
                    if (Step.Capture(move.To, move.From) != move.Reverse()) { left.Add(move.To); continue; }
                    await service.RenameEntryAsync(move.To, move.From).ConfigureAwait(false);
                }
                catch { left.Add(move.To); }
            }
            if (left.Count != 0) throw new IOException($"无法回滚 {left.Count} 项，请检查：{left[0]}");
            throw;
        }
    }

    internal static string Rename(string name, bool folder, string pattern, string find, string replace, int index)
    {
        string stem = folder ? name : Path.GetFileNameWithoutExtension(name);
        if (find.Length > 0) stem = stem.Replace(find, replace, StringComparison.OrdinalIgnoreCase);
        return pattern.Replace("{n}", index.ToString("D3")).Replace("{name}", stem) +
            (folder ? "" : Path.GetExtension(name));
    }

    private static FileStream Read(string path) => new(path, FileMode.Open, FileAccess.Read, FileShare.Read, 4096, FileOptions.SequentialScan);
    private static bool Same(string first, string second, CancellationToken token)
    {
        using var a = Read(first);
        using var b = Read(second);
        if (a.Length != b.Length) return false;
        byte[] buffer = ArrayPool<byte>.Shared.Rent(131072);
        try
        {
            while (true)
            {
                token.ThrowIfCancellationRequested();
                int count = a.Read(buffer, 0, 65536);
                if (count == 0) return b.ReadByte() == -1;
                b.ReadExactly(buffer, 65536, count);
                if (!buffer.AsSpan(0, count).SequenceEqual(buffer.AsSpan(65536, count))) return false;
            }
        }
        finally { ArrayPool<byte>.Shared.Return(buffer); }
    }

    internal static Dictionary<string, string> Compare(string first, string second, bool content, CancellationToken token)
    {
        var left = FileBrowser.Read(new(first), token);
        var right = FileBrowser.Read(new(second), token).ToDictionary(r => r.Name, StringComparer.OrdinalIgnoreCase);
        Dictionary<string, string> differences = new(StringComparer.OrdinalIgnoreCase);
        foreach (var a in left)
        {
            token.ThrowIfCancellationRequested();
            if (!right.Remove(a.Name, out var b)) differences[a.Name] = "仅当前栏";
            else if (a.Folder != b.Folder) differences[a.Name] = "类型不同";
            else if (!a.Folder)
            {
                var delta = (a.Modified.ToUniversalTime() - b.Modified.ToUniversalTime()).TotalSeconds;
                if (a.Size != b.Size) differences[a.Name] = "大小不同";
                else if (Math.Abs(delta) > 2) differences[a.Name] = delta > 0 ? "当前更新" : "另一栏更新";
                else if (content && !Same(Path.Combine(first, a.Name), Path.Combine(second, b.Name), token))
                    differences[a.Name] = "内容不同";
            }
        }
        foreach (string name in right.Keys) differences[name] = "仅另一栏";
        return differences;
    }

    internal sealed class Analysis
    {
        internal long Bytes;
        internal int Count, Skipped;
        internal bool Limited;
        internal readonly Dictionary<string, long> Sizes = new(StringComparer.OrdinalIgnoreCase);
        internal readonly List<string> Duplicates = [];
    }

    internal static Analysis Scan(string root, bool duplicates, CancellationToken token)
    {
        if ((File.GetAttributes(root) & (FileAttributes.System | FileAttributes.Offline | FileAttributes.ReparsePoint)) != 0)
            throw new IOException("已跳过系统、离线或链接目录。");
        var report = new Analysis();
        // Keep just one path per distinct length until another file could match.
        Dictionary<long, string> first = [];
        Dictionary<long, List<string>> candidates = [];
        var options = new EnumerationOptions { AttributesToSkip = FileAttributes.System | FileAttributes.ReparsePoint |
            FileAttributes.Offline, IgnoreInaccessible = true, RecurseSubdirectories = true, MaxRecursionDepth = 128 };
        int kept = 0;
        string prefix = Path.TrimEndingDirectorySeparator(root);
        if (!Path.EndsInDirectorySeparator(prefix)) prefix += Path.DirectorySeparatorChar;
        foreach (var file in new DirectoryInfo(root).EnumerateFiles("*", options))
        {
            token.ThrowIfCancellationRequested();
            try
            {
                long size = file.Length;
                string path = file.FullName;
                int slash = path.IndexOf(Path.DirectorySeparatorChar, prefix.Length);
                string key = slash < 0 ? "" : path[prefix.Length..slash];
                report.Bytes += size;
                report.Count++;
                report.Sizes[key] = report.Sizes.GetValueOrDefault(key) + size;
                if (!duplicates || size == 0) continue;
                if (++kept > 100000) { report.Limited = true; continue; }
                if (first.TryAdd(size, path)) continue;
                if (!candidates.TryGetValue(size, out var paths)) candidates[size] = paths = [first[size]];
                paths.Add(path);
            }
            catch (Exception ex) when (ex is UnauthorizedAccessException or IOException) { report.Skipped++; }
        }
        if (!duplicates) return report;
        first.Clear();
        byte[] buffer = new byte[65536];
        foreach (var group in candidates.OrderByDescending(pair => pair.Key))
        {
            Dictionary<string, string> hashes = [];
            foreach (string path in group.Value)
            {
                token.ThrowIfCancellationRequested();
                try
                {
                    using var file = Read(path);
                    using var hash = IncrementalHash.CreateHash(HashAlgorithmName.SHA256);
                    int n;
                    while ((n = file.Read(buffer, 0, buffer.Length)) != 0)
                    {
                        token.ThrowIfCancellationRequested();
                        hash.AppendData(buffer, 0, n);
                    }
                    string id = Convert.ToHexString(hash.GetHashAndReset());
                    if (!hashes.TryAdd(id, path)) report.Duplicates.Add($"{hashes[id]}\n{path}");
                    if (report.Duplicates.Count >= 500) { report.Limited = true; return report; }
                }
                catch (Exception ex) when (ex is UnauthorizedAccessException or IOException) { report.Skipped++; }
            }
        }
        return report;
    }
}
