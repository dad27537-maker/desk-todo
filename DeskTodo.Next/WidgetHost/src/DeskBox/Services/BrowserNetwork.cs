using System.Diagnostics;
using System.Text;
using System.Text.Json;
using System.Text.Json.Nodes;

namespace DeskBox.Services;

// Only alive while a file-transfer dialog is open. All endpoint details and
// passwords stay on the private pipe, separate from saved tabs and history.
internal sealed class BrowserNetwork : IAsyncDisposable
{
    private readonly Process _worker;
    private readonly SemaphoreSlim _send = new(1);
    private bool _closed;
    private readonly Task<string> _errors;

    internal BrowserNetwork()
    {
        var encoding = new UTF8Encoding(false);
        var start = new ProcessStartInfo(Path.Combine(AppContext.BaseDirectory, "RustyFiles", "desk-network.exe"))
        {
            UseShellExecute = false, CreateNoWindow = true, RedirectStandardInput = true,
            RedirectStandardOutput = true, RedirectStandardError = true,
            StandardInputEncoding = encoding, StandardOutputEncoding = encoding, StandardErrorEncoding = encoding
        };
        _worker = Process.Start(start) ?? throw new IOException("网络文件引擎启动失败。");
        _errors = _worker.StandardError.ReadToEndAsync();
    }

    internal async Task SendAsync(params string[] args)
    {
        var request = new JsonArray();
        foreach (string arg in args) request.Add(arg);
        await _send.WaitAsync();
        try
        {
            if (_closed || _worker.HasExited) throw new IOException("连接已关闭。");
            await _worker.StandardInput.WriteLineAsync(request.ToJsonString());
        }
        finally { _send.Release(); }
    }

    internal async Task<JsonElement> ReadAsync()
    {
        string? line = await _worker.StandardOutput.ReadLineAsync();
        if (line == null) throw new IOException("连接已结束。");
        using var doc = JsonDocument.Parse(line);
        return doc.RootElement.Clone();
    }

    public async ValueTask DisposeAsync()
    {
        _closed = true;
        await _send.WaitAsync();
        try { _worker.StandardInput.Close(); }
        finally { _send.Release(); }
        try
        {
            if (!_worker.HasExited)
            {
                using var deadline = new CancellationTokenSource(TimeSpan.FromSeconds(4));
                try { await _worker.WaitForExitAsync(deadline.Token); }
                catch (OperationCanceledException) { if (!_worker.HasExited) _worker.Kill(); }
            }
            await _errors;
        }
        finally { _worker.Dispose(); }
    }
}
