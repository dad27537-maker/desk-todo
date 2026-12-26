using DeskBox.Models;

namespace DeskBox.Services;

public sealed partial class WidgetManager
{
    internal event Action? StartupWidgetReady;

    private readonly HashSet<WidgetConfig> _pendingStartupShells = new(ReferenceEqualityComparer.Instance);

    // A window can be torn down after the first restore loop, while Explorer
    // is still creating the desktop or Windows is bringing displays online.
    // Only protect the ungrouped file windows selected for this visible launch.
    private sealed class StartupFileWindows
    {
        public readonly Dictionary<string, int> Attempts = new(StringComparer.Ordinal);
        public readonly HashSet<string> Pending = new(StringComparer.Ordinal);
        public long Until;
    }

    private StartupFileWindows? _startupFileWindows;

    private void BeginStartupFileWindows(IEnumerable<WidgetConfig> configs, bool hidden)
    {
        _startupFileWindows = null;
        if (!App.HostedByDeskTodo || hidden) return;
        var session = new StartupFileWindows();
        foreach (var widget in configs)
        {
            if (IsStartupFileCandidate(widget))
                session.Attempts.TryAdd(widget.Id, 0);
        }
        if (session.Attempts.Count != 0) _startupFileWindows = session;
    }

    private bool IsStartupFileCandidate(WidgetConfig widget) =>
        widget.WidgetKind == WidgetKind.File && widget.IsVisible && !widget.IsDisabled &&
        !IsDeleted(widget.Id) && WidgetGroupSettings.FindByMember(_settingsService.Settings, widget.Id) is null;

    private void FinishStartupFileWindows()
    {
        if (_startupFileWindows is not { } session) return;
        // The Explorer readiness probe takes up to 12 seconds. Keep a bounded
        // grace period with no periodic polling after the last shell was built.
        session.Until = Environment.TickCount64 + 20000;
        foreach (var id in session.Attempts.Keys.ToArray())
            if (GetLoadedWindow(id) is null) ProtectStartupFileWindow(id);
    }

    private bool ProtectStartupFileWindow(string id)
    {
        var session = _startupFileWindows;
        if (session is null || !session.Attempts.TryGetValue(id, out int attempts) ||
            (session.Until != 0 && Environment.TickCount64 > session.Until) ||
            _startupHiddenSessionActive || FindConfig(id) is not { } widget ||
            !IsStartupFileCandidate(widget)) return false;

        // Do not translate an unexpected Closed notification into a user hide.
        // The normal restore pass owns creation until FinishStartupFileWindows.
        if (session.Until != 0 && !App.IsShuttingDown && attempts < 3 && session.Pending.Add(id))
            _ = RecoverStartupFileWindowAsync(session, id);
        return true;
    }

    private async Task RecoverStartupFileWindowAsync(StartupFileWindows session, string id)
    {
        try
        {
            while (session.Attempts[id] < 3)
            {
                int attempt = ++session.Attempts[id];
                await Task.Delay(attempt switch { 1 => 500, 2 => 1500, _ => 3500 });
                if (App.IsShuttingDown || _startupFileWindows != session || _startupHiddenSessionActive ||
                    GetLoadedWindow(id) is not null || FindConfig(id) is not { } widget ||
                    !IsStartupFileCandidate(widget) || !_widgetRegistry.IsAvailableForSession(widget, _settingsService.Settings))
                    return;
                try
                {
                    // Prepare hidden first. An explicit hide, deletion, or
                    // replacement during asynchronous loading wins over repair.
                    var window = await CreateWidgetFromConfigAsync(widget, keepPreparedForAnimation: true);
                    if (App.IsShuttingDown || _startupFileWindows != session || _startupHiddenSessionActive ||
                        !ReferenceEquals(FindConfig(id), widget) || !IsStartupFileCandidate(widget)) return;
                    if (GetLoadedWindow(id) is not { } current) continue;
                    if (!ReferenceEquals(window, current) || current.Visible) return;
                    ShowLoadedWidgetWindow(current, reveal: false, autoRestoreOnReveal: false);
                    if (!ReferenceEquals(GetLoadedWindow(id), current) || !current.Visible) continue;
                    App.Log($"[Startup] Restored missing file window id={id} attempt={attempt}");
                    return;
                }
                catch (Exception ex)
                {
                    App.Log($"[Startup] File window recovery failed id={id} attempt={attempt}: {ex}");
                }
            }
        }
        catch (Exception ex) { App.Log($"[Startup] File window recovery cancelled id={id}: {ex}"); }
        finally { session.Pending.Remove(id); }
    }

    private async Task RestoreOneStartupWidgetAsync(WidgetConfig config, bool keepPreparedForAnimation)
    {
        bool allowEarlyShell = StartupWidgetRestoreRunner.CanShowPendingShell(config,
            keepPreparedForAnimation, WidgetGroupSettings.FindByMember(_settingsService.Settings, config.Id) is not null);
        if (allowEarlyShell) _pendingStartupShells.Add(config);
        try
        {
            var window = await CreateRegisteredWidgetFromConfigAsync(
                config, keepPreparedForAnimation: keepPreparedForAnimation);
            if (!keepPreparedForAnimation && !App.IsShuttingDown && !IsDeleted(config.Id) &&
                window is not DeskBox.Views.ContentWidgetWindow { IsClosing: true })
                StartupWidgetReady?.Invoke();
        }
        finally
        {
            if (allowEarlyShell) _pendingStartupShells.Remove(config);
        }
    }
}
