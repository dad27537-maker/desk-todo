using DeskBox.Helpers;
using DeskBox.Platform;
using DeskBox.Services;
using Microsoft.UI.Dispatching;

namespace DeskBox;

public partial class App
{
    private long _settledPrivateBytes, _settledManagedBytes;
    private bool _observeGrowth, _growthTick, _growthSeen;
    private long _observeAfter;
    private const int LargeBurstCount = 32;
    private int _burstSize, _postBurstHandles;
    private long _postBurstDeadline;
    private long _postBurstGeneration;
    private bool _postBurstSeen;

    // Share the one-shot transfer timer. Once the visible cache pass settles
    // there may be no more input events for hours.
    private void ConfigureGrowthObservation(int delaySeconds)
    {
        _observeGrowth = HostedByDeskTodo && delaySeconds != PerformanceSettingsPolicy.CleanupNever;
        _observeAfter = Environment.TickCount64 + Math.Max(0L, delaySeconds * 1000L);
        _growthSeen = false;
        _postBurstSeen = false;
        if (!_observeGrowth) _postBurstHandles = _burstSize = 0;
        ResumeGrowthObservation();
    }

    private void ResumeGrowthObservation()
    {
        if (!_observeGrowth || IsShuttingDown || _transferIdleTimer is { IsRunning: true }) return;
        ArmTransferIdleCheck(TimeSpan.FromMinutes(5));
        _growthTick = true;
    }

    internal static bool HasIdleGrowth(long baseline, long current, long managedBase, long managed) =>
        HasTransferMemoryGrowth(baseline, current) ||
        (managedBase > 0 && managed - managedBase >= 4L * 1024 * 1024);

    // A few extra handles alone can simply be live shell or UI activity.
    // Require simultaneous managed growth and two quiet observations after
    // a large burst. No new timer or working-set trim is involved.
    internal static bool HasPostBurstGrowth(int before, int current, long managedBase, long managed) =>
        before > 0 && current - before >= 8 && managedBase > 0 &&
        managed - managedBase >= 1024L * 1024;

    private bool ObservePostBurstHandles(long generation, long managedBase, long managed)
    {
        if (_postBurstHandles <= 0 || _postBurstGeneration != generation ||
            Environment.TickCount64 > _postBurstDeadline) return false;
        int handles = Win32Helper.CurrentProcessHandleCount();
        if (handles <= 0) return false;
        _postBurstHandles = Math.Min(_postBurstHandles, handles);
        return HasPostBurstGrowth(_postBurstHandles, handles, managedBase, managed);
    }

    private void RecordSettledMemory(MemoryReclaimResult result)
    {
        if (!result.Executed || result.PrivateAfterBytes <= 0) return;
        Interlocked.Exchange(ref _settledManagedBytes, result.HeapAfterBytes);
        Interlocked.Exchange(ref _settledPrivateBytes, result.PrivateAfterBytes);
    }
    private DispatcherQueueTimer? _transferIdleTimer;
    private int _transferBusyRetries;
    private long _transferGeneration;
    private long _lastTransferHeapPass;
    private long _transferDue;
    private bool _settleNativeHeaps;

    // Schedule one check for a burst of transfers. Visible widgets otherwise
    // only trim their working set, which leaves private commit unchanged.
    internal void TransferCompleted() => ScheduleIdleGrowthCheck();

    // Browser jobs and closed surfaces can also leave large native heaps.
    // Reuse the one-shot growth check and its cooldown instead of polling.
    internal void BrowserResourcesReleased() => ScheduleIdleGrowthCheck();

    private void ScheduleIdleGrowthCheck()
    {
        if (IsShuttingDown) return;
        if (!UiDispatcherQueue.HasThreadAccess)
        {
            UiDispatcherQueue.TryEnqueue(ScheduleIdleGrowthCheck);
            return;
        }

        Interlocked.Increment(ref _transferGeneration);
        _transferBusyRetries = 0;
        // Updating a deadline is cheaper than restarting a native timer for
        // every file in a batch. A retry or observation must still be replaced.
        bool pending = _transferDue != 0 && _transferIdleTimer is { IsRunning: true };
        _burstSize = pending ? Math.Min(_burstSize + 1, LargeBurstCount) : 1;
        if (!pending)
        {
            _growthSeen = _postBurstSeen = false;
            _postBurstHandles = 0;
            ArmTransferIdleCheck(TimeSpan.FromSeconds(15));
        }
        _transferDue = Environment.TickCount64 + 15000;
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

        _transferDue = 0;
        _settleNativeHeaps = false;
        _growthTick = false;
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
        return _fileBrowser is { Busy: true } or { Picking: true } ||
            TransferSurfaceBusy(activity, WidgetManager?.HasActiveVisualWork == true, quiet) ||
            Win32Helper.IsAnyMouseButtonDown() || ActiveDeskBoxDragRegistry.HasActivePointerDragSession ||
            NativeDropTarget.HasAnyActiveShellDragWindow ||
            DesktopToastHudService.Shared.ActiveHudWindowHandle != IntPtr.Zero;
    }

    private void CheckTransferIdle(DispatcherQueueTimer sender, object args)
    {
        sender.Stop();
        if (IsShuttingDown || !ReferenceEquals(sender, _transferIdleTimer)) return;

        long remaining = _transferDue - Environment.TickCount64;
        if (remaining > 0)
        {
            sender.Interval = TimeSpan.FromMilliseconds(remaining);
            sender.Start();
            return;
        }
        _transferDue = 0;
        try
        {
            if (_settleNativeHeaps)
            {
                _settleNativeHeaps = false;
                long generation = Interlocked.Read(ref _transferGeneration);
                if (TransferCleanupBusy(CaptureMemoryCleanupActivity())) return;
                _lastTransferHeapPass = Environment.TickCount64;
                _ = Task.Run(() =>
                {
                    if (!CanRunTransferWorker(generation)) return;
                    MemoryReclaimer.TryOptimizeIdleHeaps();
                    long previous = Interlocked.Read(ref _settledPrivateBytes);
                    if (Win32Helper.TryGetCurrentProcessMemoryBytes(out _, out long current) &&
                        current > 0 && current < previous && CanRunTransferWorker(generation))
                        Interlocked.CompareExchange(ref _settledPrivateBytes, current, previous);
                });
            }
            else CheckGrowth(_growthTick);
        }
        finally { ResumeGrowthObservation(); }
    }

    private void CheckGrowth(bool observation)
    {
        if (observation && (!_observeGrowth || Environment.TickCount64 < _observeAfter)) return;
        long baseline = Interlocked.Read(ref _settledPrivateBytes);
        long generation = Interlocked.Read(ref _transferGeneration);
        if (!observation && _observeGrowth && _burstSize >= LargeBurstCount)
        {
            _burstSize = 0;
            _postBurstGeneration = generation;
            _postBurstHandles = Win32Helper.CurrentProcessHandleCount();
            _postBurstDeadline = Environment.TickCount64 + 45L * 60 * 1000;
        }
        if (!Win32Helper.TryGetCurrentProcessMemoryBytes(out _, out long current)) return;
        if (baseline <= 0)
        {
            // A competing feature reclaim can win the startup collection lock.
            Interlocked.CompareExchange(ref _settledPrivateBytes, current, 0);
            return;
        }
        long managed = GC.GetTotalMemory(false);
        long managedBase = Interlocked.Read(ref _settledManagedBytes);
        if (managedBase <= 0 || managed < managedBase)
            Interlocked.CompareExchange(ref _settledManagedBytes, managed, managedBase);
        bool postBurst = observation && ObservePostBurstHandles(generation, managedBase, managed);
        bool growth = observation ? HasIdleGrowth(baseline, current, managedBase, managed)
            : HasTransferMemoryGrowth(baseline, current);
        bool confirmed = (growth && _growthSeen) || (postBurst && _postBurstSeen);
        _postBurstSeen = postBurst;
        _growthSeen = observation && growth;
        if (!growth && !postBurst)
        {
            // Native composition resources may be released well after GC.
            // A transient high reading must not mask growth in the next burst.
            if (current > 0 && current < baseline)
                Interlocked.CompareExchange(ref _settledPrivateBytes, current, baseline);
            return;
        }

        if (observation && !confirmed) return;
        if (TransferCleanupBusy(CaptureMemoryCleanupActivity()))
        {
            if (!observation) RetryTransferIdle(generation);
            return;
        }

        var cooldown = MemoryReclaimer.GetRemainingCooldown();
        if (cooldown > TimeSpan.Zero)
        {
            if (observation) return;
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
                if (!observation && !IsShuttingDown) UiDispatcherQueue.TryEnqueue(() => RetryTransferIdle(generation));
                return;
            }
            string reason = postBurst ? "post-burst-handles" : observation ? "sustained-growth" : "transfer-idle";
            var result = MemoryReclaimer.TryCollect(reason);
            if (generation == Interlocked.Read(ref _transferGeneration))
            {
                RecordSettledMemory(result);
                if (observation && result.Executed && !IsShuttingDown)
                    UiDispatcherQueue.TryEnqueue(() =>
                    {
                        if (generation != Interlocked.Read(ref _transferGeneration)) return;
                        _postBurstHandles = 0;
                        _growthSeen = _postBurstSeen = false;
                    });
            }
            // Finalizers can enqueue native releases on the UI/compositor
            // threads. Allow one delayed decommit for substantial residual
            // growth. Any new transfer supersedes this one-shot timer.
            if (!observation && result.Executed && !IsShuttingDown &&
                HasTransferMemoryGrowth(baseline, result.PrivateAfterBytes))
            {
                UiDispatcherQueue.TryEnqueue(() =>
                {
                    if (IsShuttingDown || generation != Interlocked.Read(ref _transferGeneration) ||
                        Environment.TickCount64 - _lastTransferHeapPass < 30000) return;
                    ArmTransferIdleCheck(TimeSpan.FromSeconds(10));
                    _settleNativeHeaps = true;
                });
            }
            if (!observation && !IsShuttingDown && result.Status is MemoryReclaimStatus.SkippedCooldown or MemoryReclaimStatus.SkippedInProgress)
                UiDispatcherQueue.TryEnqueue(() => RetryTransferIdle(generation));
            Log($"[Memory] Transfer idle status={result.Status} reason={reason} " +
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
