using System;
using System.Runtime.InteropServices;
internal static class LookProbe {
    private delegate bool Callback(IntPtr hwnd, IntPtr data);
    [DllImport("user32.dll")] private static extern bool EnumWindows(Callback callback, IntPtr data);
    [DllImport("user32.dll")] private static extern bool IsWindowVisible(IntPtr hwnd);
    [DllImport("user32.dll")] private static extern uint GetWindowThreadProcessId(IntPtr hwnd, out uint pid);
    [DllImport("user32.dll")] private static extern bool GetWindowRect(IntPtr hwnd, out Rect rect);
    [StructLayout(LayoutKind.Sequential)] private struct Rect { public int left, top, right, bottom; }
    public static IntPtr Visible(int id) {
        IntPtr found = IntPtr.Zero;
        EnumWindows((h,_) => {
            GetWindowThreadProcessId(h, out uint owner);
            if (owner == id && IsWindowVisible(h) && GetWindowRect(h, out var bounds) &&
                bounds.right - bounds.left >= 100 && bounds.bottom - bounds.top >= 80) found = h;
            return found == IntPtr.Zero;
        }, IntPtr.Zero);
        return found;
    }
}
