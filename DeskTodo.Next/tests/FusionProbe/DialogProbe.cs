using System.Diagnostics;
using System.Runtime.InteropServices;
using System.Text;
using System.Reflection;
using DeskBox.Services;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Automation.Peers;
using Microsoft.UI.Xaml.Automation.Provider;

internal static class DialogProbe
{
    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
    private struct Ofn
    {
        public int Size;
        public nint Owner, Instance, Filter, CustomFilter;
        public int MaxFilter, Index;
        public nint File;
        public int MaxFile;
        public nint FileTitle;
        public int MaxTitle;
        public string Initial, Title;
        public int Flags;
        public short Offset, Extension;
        public nint DefaultExtension, Data, Hook, Template, Reserved;
        public int Reserved2, FlagsEx;
    }

    [DllImport("comdlg32.dll", CharSet = CharSet.Unicode)] static extern bool GetOpenFileName(ref Ofn data);
    [DllImport("comdlg32.dll", CharSet = CharSet.Unicode)] static extern bool GetSaveFileName(ref Ofn data);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    static extern nint SendMessageTimeout(nint hwnd, uint msg, nuint count, StringBuilder text, uint flags, uint ms, out nuint result);
    [DllImport("user32.dll")] static extern bool PostMessage(nint hwnd, uint msg, nuint w, nint l);
    [DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(nint hwnd, out uint pid);
    [DllImport("user32.dll")] static extern int GetDlgCtrlID(nint hwnd);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    static extern int GetClassName(nint hwnd, StringBuilder buffer, int count);
    private delegate bool Visit(nint child, nint data);
    [DllImport("user32.dll")] static extern bool EnumChildWindows(nint hwnd, Visit visit, nint data);
    private delegate void Notice(nint hook, uint code, nint hwnd, int obj, int child, uint thread, uint time);
    [DllImport("user32.dll")]
    static extern nint SetWinEventHook(uint min, uint max, nint module, Notice callback, uint pid, uint thread, uint flags);
    [DllImport("user32.dll")] static extern bool UnhookWinEvent(nint hook);

    [ComImport, Guid("D57C7288-D4AD-4768-BE02-9D969532D960"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    interface FolderDialog
    {
        [PreserveSig] int Show(nint owner);
        void SetFileTypes(uint count, nint types);
        void SetFileTypeIndex(uint index);
        void GetFileTypeIndex(out uint index);
        void Advise(nint sink, out uint cookie);
        void Unadvise(uint cookie);
        void SetOptions(uint flags);
        void GetOptions(out uint flags);
    }

    internal static int ShowFolder()
    {
        var dialog = (FolderDialog)Activator.CreateInstance(Type.GetTypeFromCLSID(
            new Guid("DC1C5A9C-E88A-4DDE-A5A1-60F82A20AEF7")));
        try
        {
            dialog.GetOptions(out uint flags);
            dialog.SetOptions(flags | 0x20 | 0x40 | 0x02000000);
            return dialog.Show(0) == unchecked((int)0x800704C7) ? 0 : 13;
        }
        finally { Marshal.FinalReleaseComObject(dialog); }
    }

    public static int Show(bool save, string root, bool folder = false)
    {
        using var ready = new EventWaitHandle(false, EventResetMode.ManualReset, "Local\\DeskTodo.QA." + Environment.ProcessId);
        if (!ready.WaitOne(7000)) return 12;
        if (folder) return ShowFolder();
        var data = new Ofn { Size = Marshal.SizeOf<Ofn>(), File = Marshal.AllocHGlobal(8192), MaxFile = 4096,
            Title = "DeskTodo isolated test", Initial = root, Flags = 0x80000 | 0x8 | 0x02000000 | (save ? 0 : 0x200) };
        try
        {
            Marshal.WriteInt16(data.File, 0);
            return (save ? GetSaveFileName(ref data) : GetOpenFileName(ref data)) ? 11 : 0;
        }
        finally { Marshal.FreeHGlobal(data.File); }
    }

    const BindingFlags All = BindingFlags.Public | BindingFlags.NonPublic | BindingFlags.Static | BindingFlags.Instance;
    public static async Task Run(Window window, string dir, bool save, ListView rows, bool folder = false)
    {
        var type = typeof(FileService).Assembly.GetType("DeskBox.Services.DialogTarget", true);
        var detect = type.GetMethod("Detect", All);
        object Call(string method, params object[] args) => window.GetType().GetMethod(method, All).Invoke(window, args);
        using var child = Process.Start(new ProcessStartInfo(Environment.ProcessPath, folder ? "--folder-fixture" : save ? "--save-fixture" : "--open-fixture")
            { UseShellExecute = false, CreateNoWindow = true });
        object target = null;
        nint hwnd = 0;
        using var ready = new EventWaitHandle(false, EventResetMode.ManualReset, "Local\\DeskTodo.QA." + child.Id);
        var events = new HashSet<nint>();
        Notice changed = (_, code, handle, _, _, _, _) => { if (code is 3 or 16) events.Add(handle); };
        // Listen only to the new fixture process. Never subscribe to desktop-wide events in QA.
        var subscription = SetWinEventHook(3, 16, 0, changed, (uint)child.Id, 0, 2);
        try
        {
            ready.Set();
            for (int i = 0; i < 70 && !child.HasExited; i++)
            {
                await Task.Delay(120);
                child.Refresh();
                hwnd = child.MainWindowHandle;
                if (hwnd == 0) continue;
                target = detect.Invoke(null, new object[] { hwnd });
                if (target != null && events.Contains(hwnd)) break;
            }
            if (target == null)
            {
                if (hwnd != 0) EnumChildWindows(hwnd, (childWindow, _) =>
                {
                    var name = new StringBuilder(128);
                    GetClassName(childWindow, name, 128);
                    Console.WriteLine($"Fixture {GetDlgCtrlID(childWindow)} {name}");
                    return true;
                }, 0);
                throw new Exception("missing dialog control " + hwnd);
            }
            var edit = (nint)type.GetProperty("Edit", All).GetValue(target);
            if (!events.Contains(hwnd)) throw new Exception("no file dialog activation notice");
            typeof(DeskBox.App).GetMethod("PickForDialog", All).Invoke(DeskBox.App.Current, new object[] { target });
            Console.WriteLine("PASS external dialog activation notice and integrated picker");
            Call("FinishPicker", (object)null);
            if (child.HasExited) throw new Exception("cancel submitted");
            typeof(DeskBox.App).GetMethod("PickForDialog", All).Invoke(DeskBox.App.Current, new object[] { target });
            var name = save ? "保存 副本.txt" : "笔记.txt";
            var path = folder ? dir : Path.Combine(dir, name);
            if (folder) Call("SendPaths", false, true);
            else if (save)
            {
                var filename = (TextBox)window.GetType().GetField("_filename", All).GetValue(window);
                filename.Text = name;
                using var another = Process.Start(new ProcessStartInfo(Environment.ProcessPath, "--open-fixture")
                    { UseShellExecute = false, CreateNoWindow = true });
                using var go = new EventWaitHandle(false, EventResetMode.ManualReset, "Local\\DeskTodo.QA." + another.Id);
                go.Set();
                nint other = 0;
                try
                {
                    object second = null;
                    for (int i = 0; i < 70 && !another.HasExited && second == null; i++)
                    {
                        await Task.Delay(120);
                        another.Refresh();
                        other = another.MainWindowHandle;
                        if (other != 0) second = detect.Invoke(null, new object[] { other });
                    }
                    if (second == null || (bool)typeof(DeskBox.App).GetMethod("PickForDialog", All)
                        .Invoke(DeskBox.App.Current, new[] { second }) || filename.Text != name ||
                        !ReferenceEquals(window.GetType().GetField("_target", All).GetValue(window), target))
                        throw new Exception("a competing file dialog replaced the original choice");
                    Console.WriteLine("PASS second real file dialog cannot replace pending save target or typed name");
                }
                finally
                {
                    GetWindowThreadProcessId(other, out uint owner);
                    if (other != 0 && owner == another.Id) PostMessage(other, 16, 0, 0);
                    await another.WaitForExitAsync().WaitAsync(TimeSpan.FromSeconds(6));
                }
                await Task.Delay(250);
                await GridVisuals.Snapshot(window.Content, "picker");
                Call("FinishPicker", Path.Combine(dir, "笔记.txt"));
            }
            else
            {
                rows.SelectedItem = rows.Items.Cast<BrowserEntry>().Single(item => item.Name == name);
                Call("SendSelection", false);
                rows.SelectedItem = null;
            }
            var text = new StringBuilder(4096);
            GetWindowThreadProcessId(edit, out uint pid);
            if (pid != child.Id || SendMessageTimeout(edit, 13, 4096, text, 0x22, 500, out _) == 0 ||
                text.ToString() != path || child.HasExited || save && File.Exists(path))
                throw new Exception("fixture path transfer failed " + text);
            Console.WriteLine("PASS external common dialog " + (folder ? "folder" : save ? "save" : "open") + " path, cancel, no auto submit");
            if (save)
            {
                if (window.GetType().GetField("_filename", All).GetValue(window) != null ||
                    ((Grid)window.Content).RowDefinitions.Count != 3) throw new Exception("editor retained or rows leaked");
                Console.WriteLine("PASS typed save name overrides double-clicked file and releases editor");
            }
            if (!save && !folder)
            {
                Call("SetPicker", target);
                Call("SendPaths", false, true);
                text.Clear();
                SendMessageTimeout(edit, 13, 4096, text, 0x22, 500, out _);
                if (text.ToString() != dir) throw new Exception("current folder handoff");
                Console.WriteLine("PASS current folder path handoff to external dialog");
                Call("SetPicker", target);
                rows.SelectedItems.Clear();
                foreach (string selected in new[] { "笔记.txt", "资料.zip" })
                    rows.SelectedItems.Add(rows.Items.Cast<BrowserEntry>().Single(row => row.Name == selected));
                Call("SendSelection", false);
                text.Clear();
                SendMessageTimeout(edit, 13, 4096, text, 0x22, 500, out _);
                if (!text.ToString().Contains("\"" + path + "\"") ||
                    !text.ToString().Contains("\"" + Path.Combine(dir, "资料.zip") + "\""))
                    throw new Exception("multiple file path handoff");
                rows.SelectedItems.Clear();
                Console.WriteLine("PASS quoted multiple files in external multi-select dialog");
                Call("SetPicker", target);
                var picker = (StackPanel)window.GetType().GetField("_picker", All).GetValue(window);
                var controls = (StackPanel)((ScrollViewer)picker.Children[1]).Content;
                var ignore = controls.Children.OfType<Button>().Single(b => b.Content as string == "本次忽略此应用");
                var desktop = typeof(DeskBox.App).GetProperty("FileDesktop", All).GetValue(DeskBox.App.Current);
                var ignored = (HashSet<string>)desktop.GetType().GetProperty("IgnoredDialogApps", All).GetValue(desktop);
                var app = (string)type.GetProperty("ApplicationName", All).GetValue(target);
                ((IInvokeProvider)new ButtonAutomationPeer(ignore)).Invoke();
                for (int i = 0; i < 30 && !ignored.Contains(app); i++) await Task.Delay(80);
                if (window.GetType().GetField("_picker", All).GetValue(window) != null ||
                    window.GetType().GetField("_filename", All).GetValue(window) != null ||
                    ((Grid)window.Content).Children.Contains(picker) ||
                    (bool)typeof(DeskBox.App).GetMethod("PickForDialog", All).Invoke(DeskBox.App.Current, new[] { target }) ||
                    !ignored.Remove(app) || child.HasExited)
                    throw new Exception("application opt-out");
                Console.WriteLine("PASS ignore application hides picker without submitting original dialog");
            }
        }
        finally
        {
            UnhookWinEvent(subscription);
            GC.KeepAlive(changed);
            Call("SetPicker", (object)null);
            GetWindowThreadProcessId(hwnd, out uint pid);
            if (hwnd != 0 && pid == child.Id) PostMessage(hwnd, 16, 0, 0);
            await child.WaitForExitAsync().WaitAsync(TimeSpan.FromSeconds(6));
        }
        try
        {
            type.GetMethod("Deliver", All).Invoke(target, new object[] { Path.Combine(dir, "ignored.txt") });
            throw new Exception("closed dialog accepted");
        }
        catch (TargetInvocationException ex) when (ex.InnerException is IOException)
        { Console.WriteLine("PASS reject closed dialog"); }
    }
}
