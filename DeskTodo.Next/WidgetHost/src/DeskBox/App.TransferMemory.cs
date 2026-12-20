using DeskBox.Helpers;
using DeskBox.Platform;
using DeskBox.Services;
using Microsoft.UI.Dispatching;

namespace DeskBox;

public partial class App
{
    private long _settledPrivateBytes;
    private DispatcherQueueTimer? _transferIdleTimer;
    private int _transferBusyRetries;
    private long _transferGeneration;
    private long _lastTransferHeapPass;

    // Schedule one check for a burst of transfers. Visible widgets otherwise
    // only trim their working set, which leaves private commit unchanged.
    internal void TransferCompleted()
    {
        if (IsShuttingDown) return;
        if (!UiDispatcherQueue.HasThreadAccess)
        {
            UiDispatcherQueue.TryEnqueue(TransferCompleted);
            return;
        }

        Interlocked.Increment(ref _transferGeneration);
        _transferBusyRetries = 0;
        ArmTransferIdleCheck(TimeSpan.FromSeconds(15));
    }

    private void ArmTransferIdleCheck(TimeSpan delay)
    {
        if (IsShuttingDown) return;
        if (_transferIdleTimer is null)
        {
            _transferIdleTimer = UiDispatcherQueue.CreateTimer();
            _transferIdleTimer.IsRepeating = false;
            _transferIdleTimer.Tick += CheckTransferIdle;
        }

        _transferIdleTimer.Stop();
        _transferIdleTimer.Interval = delay;
        _transferIdleTimer.Start();
    }

    private void StopTransferIdleCheck()
    {
        if (_transferIdleTimer is null) return;
        _transferIdleTimer.Stop();
        _transferIdleTimer.Tick -= CheckTransferIdle;
        _transferIdleTimer = null;
    }

    internal static bool HasTransferMemoryGrowth(long baseline, long current) =>
        baseline > 0 && current - baseline >= 8L * 1024 * 1024;

    internal static bool CanOptimizeTransferHeaps(long baseline, long current, long elapsedMs) =>
        HasTransferMemoryGrowth(baseline, current) && elapsedMs >= 30000;

    private void RetryTransferIdle(long generation)
    {
        if (IsShuttingDown || generation != Interlocked.Read(ref _transferGeneration)) return;
        if (++_transferBusyRetries <= 12) ArmTransferIdleCheck(TimeSpan.FromSeconds(10));
    }

    // Foreground and pointer presence can outlive all input. This exception
    // is for collection only; working-set trimming keeps its stricter rules.
    internal static bool TransferSurfaceBusy(MemoryCleanupActivitySnapshot activity,
        bool visualWork, bool inputQuiet) =>
        activity.IsSettingsOpen || activity.IsOnboardingOpen ||
        activity.IsSearchPopupVisible || activity.IsDesktopOrganizationOpen ||
        MemoryCleanupPolicy.IsImmediateReclaimBlocked(activity, visualWork) ||
        (!inputQuiet && (activity.IsPointerOverDeskBox || activity.IsDeskBoxForeground));

    private bool TransferCleanupBusy(MemoryCleanupActivitySnapshot activity)
    {
        bool quiet = Win32Helper.TryGetLastInputTickCount(out uint lastInput) &&
            unchecked((uint)Environment.TickCount - lastInput) >= 10000u;
        return TransferSurfaceBusy(activity, WidgetManager?.HasActiveVisualWork == true, quiet) ||
            Win32Helper.IsAnyMouseButtonDown() || ActiveDeskBoxDragRegistry.HasActivePointerDragSession ||
            NativeDropTarget.HasAnyActiveShellDragWindow ||
            DesktopToastHudService.Shared.ActiveHudWindowHandle != IntPtr.Zero;
    }

    private void CheckTransferIdle(DispatcherQueueTimer sender, object args)
    {
        sender.Stop();
        if (IsShuttingDown || !ReferenceEquals(sender, _transferIdleTimer)) return;

        long baseline = Interlocked.Read(ref _settledPrivateBytes);
        long generation = Interlocked.Read(ref _transferGeneration);
        if (!Win32Helper.TryGetCurrentProcessMemoryBytes(out _, out long current)) return;
        if (baseline <= 0)
        {
            // A competing feature reclaim can win the startup collection lock.
            Interlocked.CompareExchange(ref _settledPrivateBytes, current, 0);
            return;
        }
        if (!HasTransferMemoryGrowth(baseline, current))
        {
            // Native composition resources may be released well after GC.
            // A transient high reading must not mask growth in the next burst.
            if (current > 0 && current < baseline)
                Interlocked.CompareExchange(ref _settledPrivateBytes, current, baseline);
            return;
        }

        if (TransferCleanupBusy(CaptureMemoryCleanupActivity()))
        {
            RetryTransferIdle(generation);
            return;
        }

        var cooldown = MemoryReclaimer.GetRemainingCooldown();
        if (cooldown > TimeSpan.Zero)
        {
            ArmTransferIdleCheck(cooldown + TimeSpan.FromSeconds(1));
            // Return already-free native pages between bursts without another
            // full GC. Keep the shared cooldown and recheck growth at expiry.
            long now = Environment.TickCount64;
            if (cooldown.TotalSeconds < 10 ||
                !CanOptimizeTransferHeaps(baseline, current, now - _lastTransferHeapPass)) return;
            _lastTransferHeapPass = now;
            _ = Task.Run(() =>
            {
                if (CanRunTransferWorker(generation)) MemoryReclaimer.TryOptimizeIdleHeaps();
            });
            return;
        }

        // Use the shared collection lock and cooldown. Never empty the
        // working set here: the next drag needs the resident UI and code.
        _ = Task.Run(() =>
        {
            if (!CanRunTransferWorker(generation))
            {
                if (!IsShuttingDown) UiDispatcherQueue.TryEnqueue(() => RetryTransferIdle(generation));
                return;
            }
            var result = MemoryReclaimer.TryCollect("transfer-idle");
            if (result.Executed && result.PrivateAfterBytes > 0)
                Interlocked.Exchange(ref _settledPrivateBytes, result.PrivateAfterBytes);
            if (!IsShuttingDown && result.Status is MemoryReclaimStatus.SkippedCooldown or MemoryReclaimStatus.SkippedInProgress)
                UiDispatcherQueue.TryEnqueue(() => RetryTransferIdle(generation));
            Log($"[Memory] Transfer idle status={result.Status} " +
                $"heapMB={result.HeapBeforeBytes / 1048576.0:F1}->{result.HeapAfterBytes / 1048576.0:F1} " +
                $"privateMB={result.PrivateBeforeBytes / 1048576.0:F1}->{result.PrivateAfterBytes / 1048576.0:F1} " +
                $"durationMs={result.DurationMilliseconds}");
        });
    }

    private bool CanRunTransferWorker(long generation) =>
        !IsShuttingDown && generation == Interlocked.Read(ref _transferGeneration) &&
        !NativeDropTarget.HasAnyActiveShellDragWindow && !Win32Helper.IsAnyMouseButtonDown() &&
        !ActiveDeskBoxDragRegistry.HasActivePointerDragSession;
}
