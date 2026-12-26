using System.Net;
using System.Net.Http.Headers;
using System.Reflection;
using System.Text;

internal static class DownloadProbe
{
    // The test handler returns synthetic HTTP responses without any DNS or external traffic.
    private sealed class Server(string scenario) : HttpMessageHandler
    {
        internal int Calls;
        protected override Task<HttpResponseMessage> SendAsync(HttpRequestMessage request, CancellationToken token)
        {
            Calls++;
            bool first = Calls == 1;
            if (!first && (request.Headers.Range?.Ranges.Single().From != 3 ||
                request.Headers.IfRange?.EntityTag?.Tag != "\"v1\""))
                throw new Exception("Invalid resume request");
            bool range = !first && scenario != "restart";
            string body = first ? "abc" : range ? "def" : "NEW";
            var response = new HttpResponseMessage(range ? HttpStatusCode.PartialContent : HttpStatusCode.OK)
            {
                Content = new ByteArrayContent(Encoding.ASCII.GetBytes(body)), RequestMessage = request
            };
            response.Headers.ETag = new EntityTagHeaderValue(!first && scenario != "resume" ? "\"v2\"" : "\"v1\"");
            response.Content.Headers.ContentLength = first ? 6 : 3;
            if (range) response.Content.Headers.ContentRange = new ContentRangeHeaderValue(3, 5, 6);
            return Task.FromResult(response);
        }
    }

    internal static async Task Run(Type service, string root, Action<bool, string> check)
    {
        var save = service.GetMethod("SaveAsync", BindingFlags.Static | BindingFlags.NonPublic)!;
        var dest = Directory.CreateDirectory(Path.Combine(root, "downloads")).FullName;
        const string url = "https://sample.invalid/download";
        Task Fetch(HttpClient client, string name, CancellationToken token, Func<Task> gate = null) =>
            (Task)save.Invoke(null, new object[] { new Uri(url), Path.Combine(dest, name),
                gate ?? (() => Task.CompletedTask), new Progress<string>(), token, client })!;
        foreach (string scenario in new[] { "resume", "restart", "mismatch" })
        {
            using var server = new Server(scenario);
            using var client = new HttpClient(server);
            string path = Path.Combine(dest, scenario);
            try
            {
                await Fetch(client, scenario, CancellationToken.None);
                check(scenario != "mismatch" && server.Calls == 2 &&
                    File.ReadAllText(path) == (scenario == "resume" ? "abcdef" : "NEW") &&
                    File.ReadAllText(path + ":Zone.Identifier").Contains("ZoneId=3"), "download and ZoneId " + scenario);
            }
            catch (InvalidDataException) when (scenario == "mismatch")
            {
                check(!File.Exists(path) && !Directory.EnumerateFiles(dest, "*.part").Any(), "reject mismatched resumed version");
            }
        }
        using var unused = new Server("unused");
        using var blocked = new HttpClient(unused);
        using var cts = new CancellationTokenSource();
        var paused = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
        var waiting = Fetch(blocked, "stop", cts.Token, () => paused.Task);
        check(!waiting.IsCompleted && unused.Calls == 0, "paused download makes no request");
        cts.Cancel();
        try { await waiting; throw new Exception("Cancel failed"); }
        catch (OperationCanceledException)
        {
            check(!Directory.EnumerateFiles(dest, "*.part").Any() && !File.Exists(Path.Combine(dest, "stop")), "cancel clears partial file");
        }
        try { await Fetch(blocked, "resume", CancellationToken.None); throw new Exception("Overwrite allowed"); }
        catch (IOException)
        {
            check(unused.Calls == 0 && File.ReadAllText(Path.Combine(dest, "resume")) == "abcdef", "download refuses existing destination");
        }
    }
}
