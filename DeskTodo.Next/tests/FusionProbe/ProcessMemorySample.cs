using System.Diagnostics;
using System.Runtime.InteropServices;

// Optional, test-only view of committed memory in this process. Logging an
// aggregate by region type avoids reading memory contents or other processes.
internal static class ProcessMemorySample
{
    [StructLayout(LayoutKind.Sequential)]
    struct Region
    {
        internal nuint Address, Allocation;
        internal uint AllocationProtect;
        internal ushort Partition;
        internal nuint Size;
        internal uint State, Protect, Type;
    }
    [DllImport("kernel32.dll")]
    static extern nuint VirtualQuery(nuint address, out Region region, nuint size);

    static readonly HashSet<string> Modules = new(StringComparer.OrdinalIgnoreCase);
    static readonly int Bytes = Marshal.SizeOf<Region>();
    static readonly bool Enabled = Environment.GetEnvironmentVariable("DESKTODO_MEMORY_MAP") == "1";

    internal static void Log(int round, Process process)
    {
        if (!Enabled || !Environment.Is64BitProcess) return;
        long data=0, executable=0, mapped=0, image=0, guard=0, privateRegions=0;
        nuint address=0;
        while (VirtualQuery(address, out var region, (nuint)Bytes) == (nuint)Bytes)
        {
            nuint next = region.Address + region.Size;
            if (next <= address) break;
            address = next;
            if (region.State != 0x1000) continue;
            long length = (long)region.Size;
            if (region.Type == 0x1000000) image += length;
            else if (region.Type == 0x40000) mapped += length;
            else if (region.Type == 0x20000)
            {
                privateRegions++;
                if ((region.Protect & 0x100) != 0) guard += length;
                else if ((region.Protect & 0xf0) != 0) executable += length;
                else data += length;
            }
        }
        var added = new List<string>();
        foreach (ProcessModule module in process.Modules)
            if (Modules.Add(module.ModuleName) && round != 0) added.Add(module.ModuleName);
        Console.WriteLine($"map {round} dataKB={data/1024} execKB={executable/1024} mappedKB={mapped/1024} imageKB={image/1024} guardKB={guard/1024} privateRegions={privateRegions} modules={Modules.Count} new={string.Join(',', added)}");
    }
}
