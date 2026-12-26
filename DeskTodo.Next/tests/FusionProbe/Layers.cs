using System.Runtime.InteropServices;
using System.Linq.Expressions;
using System.Reflection;
using DeskBox.Services;
class Layers
{
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern nint CreateWindowExW(uint ex, string name, string title, uint style, int x, int y, int w, int h, nint owner, nint menu, nint instance, nint param);
    [DllImport("user32.dll")] static extern bool DestroyWindow(nint h);
    [DllImport("user32.dll")] static extern nint GetForegroundWindow();
    [DllImport("user32.dll")] static extern nint GetAncestor(nint h, int flags);
    [DllImport("user32.dll")] static extern nint GetWindow(nint h, int cmd);
    [DllImport("user32.dll")] static extern bool IsWindowVisible(nint h);
    [DllImport("user32.dll")] static extern bool IsIconic(nint h);
    [DllImport("user32.dll")] static extern bool SetWindowPos(nint w, nint after, int x, int y, int width, int height, uint flags);
    [DllImport("user32.dll")] static extern bool PeekMessageW(out Msg m, nint w, uint min, uint max, uint action);
    [DllImport("user32.dll")] static extern nint DispatchMessageW(ref Msg msg);
    [StructLayout(LayoutKind.Sequential, Size = 64)] struct Msg { public nint hwnd; }
    [DllImport("dwmapi.dll")] static extern int DwmGetWindowAttribute(nint w, int attr, out uint cloaked, int size);
    static bool Above(nint w, nint host)
    {
        if (!IsWindowVisible(w) || IsIconic(w) || DwmGetWindowAttribute(w, 14, out uint cloaked, 4) != 0 || cloaked != 0) return false;
        for (nint x = GetWindow(host, 3); x != 0; x = GetWindow(x, 3)) if (x == w) return true;
        return false;
    }
    internal static void Test()
    {
        var asm = typeof(WidgetLayerService).Assembly;
        var sessionType = asm.GetType("DeskBox.Services.ShowDesktopLayerSession");
        var session = Activator.CreateInstance(sessionType, true);
        var observe = sessionType.GetMethod("Observe", BindingFlags.NonPublic | BindingFlags.Instance);
        var widgetType = asm.GetType("DeskBox.Services.ShowDesktopWidget");
        var view = CreateWindowExW(0x08000080, "STATIC", "DeskTodo QA Host", 0x90000001, 20, 20, 20, 20, 0, 0, 0, 0);
        var host = view; var fg = GetForegroundWindow(); SetWindowPos(host, 1, 0, 0, 0, 0, 0x53);
        Console.WriteLine($"desktop view={view:X} host={host:X} foreground={fg:X}");
        var screens = WidgetScreenCatalog.Capture();
        if (screens.Count < 2 || host == 0) throw new Exception("Desktop not ready or already active");
        var handles = new List<nint>(); var peers = Array.CreateInstance(widgetType, 2);
        try
        {
            for (int i = 0; i < 2; i++)
            {
                var area = screens[i].WorkArea;
                var w = CreateWindowExW(0x08000080, "STATIC", "DeskTodo QA", 0x90000001, area.X + 80, area.Y + 80, 140, 35, 0, 0, 0, 0);
                if (w == 0) throw new Exception("create test peer failed");
                handles.Add(w);
                SetWindowPos(w, 0, 0, 0, 0, 0, 0x0053);
                peers.SetValue(Activator.CreateInstance(widgetType, new object[] { w, true, false }), i);
            }
            var source = Expression.Lambda(observe.GetParameters()[2].ParameterType, Expression.Constant(peers)).Compile();
            void Pump(int ms)
            {
                long until = Environment.TickCount64 + ms;
                do
                {
                    while (PeekMessageW(out var msg, 0, 0, 0, 1)) DispatchMessageW(ref msg);
                    observe.Invoke(session, new object[] { view, GetForegroundWindow(), source, "qa", (Action<string>)Console.WriteLine }); Thread.Sleep(30);
                } while (Environment.TickCount64 < until);
            }
            void Sample(string phase)
            {
                var ranks = new Dictionary<nint, int>();
                sessionType.GetMethod("ReadRanks", BindingFlags.Static | BindingFlags.NonPublic).Invoke(null, new object[] { ranks });
                foreach (var h in handles.Append(host)) Console.WriteLine($"Window {h:X} root={GetAncestor(h, 2):X} visible={IsWindowVisible(h)} cloak={DwmGetWindowAttribute(h, 14, out uint cloaked, 4)}/{cloaked} prev={GetWindow(h, 3):X} rank={ranks.GetValueOrDefault(h, -1)} of {ranks.Count}");
                Console.WriteLine(phase + " visible-above=" + string.Join(",", handles.Select(h => Above(h, host))) + " originalMinimized=" + IsIconic(fg) + " foreground=" + GetForegroundWindow().ToString("X"));
            }
            Pump(220); Sample("before");
            SetWindowPos(host, -1, 0, 0, 0, 0, 0x53);
            foreach (var h in handles) SetWindowPos(h, 1, 0, 0, 0, 0, 0x53);
            Sample("displaced");
            if (handles.Any(h => Above(h, host))) throw new Exception("not displaced");
            Pump(600); Sample("during");
            if (!handles.All(h => Above(h, host))) throw new Exception("promoted host obscures test peers");
            SetWindowPos(host, -2, 0, 0, 0, 0, 0x53);
            Pump(550); Sample("restored");
            if (!handles.All(h => Above(h, host))) throw new Exception("lowered host obscures test peers");
            Console.WriteLine("PASS promoted host recovery and restore on both monitors");
        }
        finally { foreach (var h in handles) DestroyWindow(h); DestroyWindow(host); }
    }
}
