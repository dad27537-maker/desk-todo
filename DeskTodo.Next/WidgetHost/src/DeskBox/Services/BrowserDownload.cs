using System.Diagnostics;
using System.Net;
using System.Net.Http;
using System.Net.Http.Headers;

namespace DeskBox.Services;

internal static class BrowserDownload
{
    private static readonly HttpClient Client = new(new HttpClientHandler { UseCookies = false })
        { Timeout = TimeSpan.FromSeconds(60) };

    // Keep the partial file open exclusively. Never splice two representations of a
    // resource together. A changed validator or a server ignoring Range starts over.
    internal static async Task SaveAsync(Uri source, string path, Func<Task> resume,
        IProgress<string> progress, CancellationToken token, HttpClient? client = null)
    {
        if (source.Scheme != Uri.UriSchemeHttps || source.UserInfo.Length != 0)
            throw new IOException("需要不含账号密码的 HTTPS 链接。");
        if (Path.Exists(path)) throw new IOException("已存在同名文件。");
        var temp = Path.Combine(Path.GetDirectoryName(path)!, Guid.NewGuid().ToString("N") + ".part");
        bool created = false;
        try
        {
            await using (var file = new FileStream(temp, FileMode.CreateNew, FileAccess.Write,
                FileShare.None, 65536, FileOptions.Asynchronous | FileOptions.SequentialScan))
            {
                created = true;
                byte[] buffer = new byte[65536];
                EntityTagHeaderValue? tag = null;
                Uri? endpoint = null;
                long? length = null;
                for (int attempt = 0; ; attempt++)
                {
                    token.ThrowIfCancellationRequested();
                    await resume().WaitAsync(token);
                    using var request = new HttpRequestMessage(HttpMethod.Get, source);
                    if (file.Position > 0 && tag != null && file.Position < length)
                    {
                        request.Headers.Range = new RangeHeaderValue(file.Position, null);
                        request.Headers.IfRange = new RangeConditionHeaderValue(tag);
                    }
                    try
                    {
                        using var response = await (client ?? Client).SendAsync(request, HttpCompletionOption.ResponseHeadersRead, token);
                        response.EnsureSuccessStatusCode();
                        var uri = response.RequestMessage?.RequestUri ?? source;
                        var range = response.Content.Headers.ContentRange;
                        if (response.StatusCode == HttpStatusCode.PartialContent)
                        {
                            if (request.Headers.Range == null || endpoint != uri ||
                                !Equals(tag, response.Headers.ETag) || range?.Unit != "bytes" ||
                                range.From != file.Position || range.Length != length || range.To != length - 1)
                                throw new InvalidDataException("服务器返回的续传区间或版本不一致。");
                        }
                        else if (response.StatusCode == HttpStatusCode.OK)
                        {
                            file.SetLength(0);
                            file.Position = 0;
                            length = response.Content.Headers.ContentLength;
                            tag = response.Headers.ETag is { IsWeak: false } strong ? strong : null;
                            endpoint = uri;
                        }
                        else throw new InvalidDataException("下载响应无效。");
                        using var input = await response.Content.ReadAsStreamAsync(token);
                        using var idle = CancellationTokenSource.CreateLinkedTokenSource(token);
                        var timer = Stopwatch.StartNew();
                        while (true)
                        {
                            await resume().WaitAsync(token);
                            idle.CancelAfter(TimeSpan.FromSeconds(60));
                            int read = await input.ReadAsync(buffer.AsMemory(), idle.Token);
                            idle.CancelAfter(Timeout.Infinite);
                            if (read == 0) break;
                            if (file.Position + read > length) throw new InvalidDataException("文件超过预期大小。");
                            await file.WriteAsync(buffer.AsMemory(0, read), token);
                            if (timer.ElapsedMilliseconds < 200) continue;
                            progress.Report($"{file.Position / 1048576d:N1} MiB" +
                                (length > 0 ? $" · {file.Position * 100d / length:F0}%" : ""));
                            timer.Restart();
                        }
                        if (length.HasValue && file.Position != length)
                            throw new HttpIOException(HttpRequestError.ResponseEnded, "连接提前中断。");
                        break;
                    }
                    catch (Exception ex) when (!token.IsCancellationRequested && attempt < 2 &&
                        ex is HttpIOException or OperationCanceledException or HttpRequestException { StatusCode: null })
                    {
                        progress.Report("连接中断，准备重试…");
                        await Task.Delay(1000 << attempt, token);
                    }
                }
            }
            token.ThrowIfCancellationRequested();
            await File.WriteAllTextAsync(temp + ":Zone.Identifier", "[ZoneTransfer]\r\nZoneId=3\r\n", token);
            token.ThrowIfCancellationRequested();
            File.Move(temp, path);
            created = false;
        }
        finally { if (created) File.Delete(temp); }
    }
}
