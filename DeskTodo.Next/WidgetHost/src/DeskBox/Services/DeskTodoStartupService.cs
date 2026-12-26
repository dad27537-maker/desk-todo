using Microsoft.Win32;

namespace DeskBox.Services;

// The settings companion and main UI must register the same owner. A second
// DeskBox Run entry would start without an owner and bypass the unified tray.
internal sealed class DeskTodoStartupService(string executable) : IStartupService
{
    private const string Key = @"Software\Microsoft\Windows\CurrentVersion\Run";
    private const string Name = "DeskTodo";

    public string? GetRunValue()
    {
        using var key = Registry.CurrentUser.OpenSubKey(Key);
        return key?.GetValue(Name) as string;
    }

    public StartupRegistrationState GetState()
    {
        var value = GetRunValue();
        if (string.IsNullOrWhiteSpace(value)) return StartupRegistrationState.NotRegistered;
        return string.Equals(value.Trim().Trim('"'), executable, StringComparison.OrdinalIgnoreCase)
            ? StartupRegistrationState.Enabled : StartupRegistrationState.PathMismatch;
    }

    public bool IsEnabled() => GetState() == StartupRegistrationState.Enabled;
    public StartupOperationResult Enable() => SetEnabled(true);
    public StartupOperationResult Disable() => SetEnabled(false);
    public StartupOperationResult SetEnabled(bool enabled)
    {
        try
        {
            using var key = Registry.CurrentUser.CreateSubKey(Key);
            if (enabled) key.SetValue(Name, $"\"{executable}\"", RegistryValueKind.String);
            else key.DeleteValue(Name, throwOnMissingValue: false);
            return new(GetState());
        }
        catch (Exception ex)
        {
            return new(StartupRegistrationState.BlockedOrFailed, ex.Message);
        }
    }
}
