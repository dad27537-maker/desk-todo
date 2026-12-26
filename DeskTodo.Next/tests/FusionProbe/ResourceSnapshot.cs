using System.Runtime.InteropServices;

// Test process only. No handle duplication, object names, global handle table,
// or inspection of other processes. Unsupported versions report unavailable.
static unsafe class ResourceSnapshot
{
    [DllImport("ntdll.dll")]
    static extern int NtQueryInformationProcess(nint process, int kind, byte* data, uint bytes, out uint needed);
    [DllImport("ntdll.dll")]
    static extern int NtQueryObject(nint handle, int kind, byte* data, uint bytes, out uint needed);

    [DllImport("kernel32.dll")]
    static extern uint GetProcessIdOfThread(nint thread);
    [DllImport("kernel32.dll")]
    static extern bool GetExitCodeThread(nint thread, out uint exitCode);

    [StructLayout(LayoutKind.Sequential)]
    struct Entry
    {
        public nint Handle;
        public nuint Handles, References;
        public uint Access, Type, Attributes, Reserved;
    }
    static readonly Dictionary<uint,string> Types = new();
    static readonly Dictionary<string,int> Counts = new();
    static readonly byte[] Buffer = new byte[128 * 1024];
    static string ObjectType(Entry entry)
    {
        if (Types.TryGetValue(entry.Type, out var name)) return name;
        byte* info = stackalloc byte[1024];
        if (NtQueryObject(entry.Handle, 2, info, 1024, out _) < 0) return "unknown";
        int length = *(ushort*)info;
        var text = *(char**)(info + sizeof(nint));
        if (length == 0 || (length & 1) != 0 || (byte*)text < info || (byte*)text + length > info + 1024)
            return "unknown";
        return Types[entry.Type] = new string(text, 0, length / 2).Replace(' ', '_');
    }

    internal static void Sample(string stage)
    {
        Counts.Clear();
        fixed(byte* data = Buffer)
        {
            int status = NtQueryInformationProcess(-1, 51, data, (uint)Buffer.Length, out uint bytes);
            ulong count = *(nuint*)data;
            if (status < 0 || bytes > Buffer.Length || bytes < 2 * sizeof(nuint) ||
                count > (bytes - 2UL * (uint)sizeof(nuint)) / (uint)sizeof(Entry))
            {
                Console.WriteLine($"types unavailable status={status} bytes={bytes}");
                return;
            }
            int live = 0, exited = 0, unknown = 0;
            var rows = (Entry*)(data + 2 * sizeof(nuint));
            for (ulong i = 0; i < count; i++)
            {
                var row = rows[i];
                var kind = ObjectType(row);
                Counts[kind] = Counts.GetValueOrDefault(kind) + 1;
                // Use only the process's existing thread handles. No extra
                // handles or thread objects are opened to take a sample.
                if (kind == "Thread")
                {
                    if (GetProcessIdOfThread(row.Handle) != (uint)Environment.ProcessId ||
                        !GetExitCodeThread(row.Handle, out uint code)) unknown++;
                    else if (code == 259) live++; // STILL_ACTIVE
                    else exited++;
                }
            }
            Console.WriteLine($"threadHandles {stage} live={live} exited={exited} unknown={unknown} pool={ThreadPool.ThreadCount} gen2={GC.CollectionCount(2)}");
            Console.WriteLine($"types {stage} total={count} " +
                string.Join(" ", Counts.OrderByDescending(pair => pair.Value).Select(pair => $"{pair.Key}={pair.Value}")));
        }
    }
}
