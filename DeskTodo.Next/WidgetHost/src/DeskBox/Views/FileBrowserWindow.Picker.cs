using DeskBox.Services;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;

namespace DeskBox.Views;

public sealed partial class FileBrowserPane
{
    internal string[] PickerPaths(string name, bool useDirectory)
    {
        if (_loading || Location is not { InArchive: false } folder) throw new IOException("请进入本地目录。");
        if (useDirectory) return [folder.PathOnDisk];
        if (name.Length != 0) return [FileBrowser.ChildPath(folder.PathOnDisk, name)];
        if (Rows.SelectedItems.Count is 0 or > 128)
            throw new IOException("请选择 1 至 128 个文件，或输入新文件名。");
        var items = Rows.SelectedItems.Cast<BrowserEntry>().ToArray();
        if (items.Length > 1 && items.Any(x => x.Folder)) throw new IOException("多选时请只选择文件。");
        return items.Select(x => FileBrowser.ChildPath(folder.PathOnDisk, x.Name)).ToArray();
    }
}

internal sealed partial class FileBrowserWindow
{
    private DialogTarget? _target;
    private StackPanel? _picker;
    private TextBox? _filename;
    private TextBlock? _notice;
    internal bool Picking => _target != null;

    internal void SetPicker(DialogTarget? target)
    {
        _target = target;
        if (target == null)
        {
            if (_picker != null)
            {
                // Discard the previous edit history and its handlers between applications.
                ((Grid)Content).Children.Remove(_picker);
                _picker = null;
                _filename = null;
                _notice = null;
            }
            return;
        }
        if (_picker == null)
        {
            var root = (Grid)Content;
            if (root.RowDefinitions.Count == 2)
                root.RowDefinitions.Add(new RowDefinition { Height = GridLength.Auto });
            _picker = new StackPanel { Spacing = 5, Margin = new Thickness(16, 6, 16, 12) };
            _notice = new TextBlock { TextWrapping = TextWrapping.Wrap };
            _filename = new TextBox { PlaceholderText = "新文件名（留空使用选中文件）", Width = 248 };
            var row = new StackPanel { Orientation = Orientation.Horizontal, Spacing = 6 };
            _filename.KeyDown += (_, e) =>
            {
                if (e.Key == Windows.System.VirtualKey.Escape)
                {
                    e.Handled = true;
                    FinishPicker(null);
                }
                else if (e.Key == Windows.System.VirtualKey.Enter && !e.KeyStatus.WasKeyDown)
                {
                    e.Handled = true;
                    var control = Microsoft.UI.Input.InputKeyboardSource.GetKeyStateForCurrentThread(Windows.System.VirtualKey.Control);
                    SendSelection((control & Windows.UI.Core.CoreVirtualKeyStates.Down) != 0);
                }
            };
            row.Children.Add(_filename);
            void Add(string label, Action action)
            {
                var button = new Button { Content = label };
                button.Click += (_, _) => action();
                row.Children.Add(button);
            }
            Add("使用左栏", () => SendSelection(false));
            Add("使用右栏", () => SendSelection(true));
            Add("左栏目录", () => SendPaths(false, true));
            Add("右栏目录", () => SendPaths(true, true));
            Add("返回原应用", () => FinishPicker(null));
            Add("本次忽略此应用", () =>
            {
                if (_target == null) return;
                App.Current.FileDesktop.IgnoredDialogApps.Add(_target.ApplicationName);
                FinishPicker(null);
            });
            _picker.Children.Add(_notice);
            _picker.Children.Add(new ScrollViewer { Content = row, HorizontalScrollMode = ScrollMode.Enabled,
                HorizontalScrollBarVisibility = ScrollBarVisibility.Auto, VerticalScrollMode = ScrollMode.Disabled });
            Grid.SetRow(_picker, 2);
            root.Children.Add(_picker);
        }
        _filename!.Text = "";
        _notice!.Text = $"为 {target.ApplicationName} 选择文件 · 双击文件或用下方按钮回填，在原应用确认。文件名框中按 Enter 使用左栏，Ctrl+Enter 使用右栏，Esc 返回。";
        _picker.Visibility = Visibility.Visible;
    }

    private void SendSelection(bool right) => SendPaths(right, false);

    private void SendPaths(bool right, bool directory)
    {
        try
        {
            if (ActiveTab is not { } tab || right && !tab.Split) throw new IOException("请先打开对应栏。");
            if (_target is not { } target) return;
            target.DeliverSelection((right ? tab.Right : tab.Left).PickerPaths(_filename!.Text, directory));
            FinishPicker(null);
        }
        catch (Exception ex) { _notice!.Text = _target?.ApplicationName + " · " + ex.Message; }
    }

    internal void FinishPicker(string? path)
    {
        if (_target is not { } target) return;
        try
        {
            if (path != null)
            {
                // A typed save name takes precedence over a double-clicked file.
                if (_filename!.Text.Length != 0)
                    path = FileBrowser.ChildPath(Path.GetDirectoryName(path)!, _filename.Text);
                target.Deliver(path);
            }
            SetPicker(null);
            target.ReturnFocus();
        }
        catch (Exception ex) { _notice!.Text = target.ApplicationName + " · " + ex.Message; }
    }
}
