# For completed full-length runs with DESKTODO_STRESS_REFS=1. The first
# 120-second post-burst sample is the reference, not the cold start or peak.
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string[]]$Path,
    [ValidateRange(1,240)][int]$RecoveryMinutes = 22,
    [ValidateRange(2,240)][int]$Rounds = 12
)
$ErrorActionPreference = 'Stop'
function Get-WindowMedian([double[]]$Values) {
    [Array]::Sort($Values)
    $mid = $Values.Length -shr 1
    ($Values[$mid] + $Values[$Values.Length-1-$mid]) / 2
}
foreach ($file in $Path) {
    $rows = @(& "$PSScriptRoot\MeasureTransferLog.ps1" -Path $file)
    $log = Get-Content -LiteralPath $file
    if ($rows.Count -ne $Rounds -or $log -notcontains 'Widget test --stress exited with code 0' -or
        ($log -match '^receipt visible=True unique=1$').Count -ne $Rounds) {
        throw "Incomplete rounds, receipt reuse or process exit in $file"
    }
    $kinds = @{}
    $recovery = @()
    foreach ($line in $log) {
        if ($line -match '^types ([1-9]\d*) total=') {
            $index = [int]$Matches[1]
            $counts = @{}
            foreach ($pair in [regex]::Matches($line,'(\w+)=(\d+)')) {
                $counts.Add($pair.Groups[1].Value,[int]$pair.Groups[2].Value)
            }
            $kinds.Add($index,$counts)
        } elseif ($line -match '^recovery ') {
            $parts = $line.Split(' ')
            if ($parts.Length -ne 6 -or [int]$parts[1] -ne ($recovery.Count+1)*30) {
                throw "Invalid recovery in $file at $line"
            }
            $recovery += [pscustomobject]@{Private=[double]$parts[2];Handles=[int]$parts[5]}
        }
    }
    if ($recovery.Count -ne 2*$RecoveryMinutes) {throw "Incomplete recovery in $file"}
    $warm = $rows[0]
    $last = $rows[-1]
    # A system broadcast can create hundreds of short-lived handles. Compare
    # medians over disjoint windows and retain the raw final sample above.
    $window = [Math]::Min([int]($recovery.Count / 2),10)
    $early = @($recovery | Select-Object -First $window)
    $late = @($recovery | Select-Object -Last $window)
    foreach ($row in $rows) {
        $i = $row.Round
        $snapshot = @($log -match "^resources $i .*hud=1/1 activeTimers=0 callbacksOrReceipt=0 ")
        if ($snapshot.Count -ne 1 -or !$kinds.ContainsKey($i)) {throw "Missing counters or retained callback in round $i"}
    }
    # Keep post-GC diagnostics separate from the actual end of recovery.
    # Older logs may not report a terminal handle snapshot.
    $postGc = @($log -match '^types -1 total=')
    $postGcHandles = $null
    if ($postGc.Count) {
        if ($postGc.Count -ne 1 -or $postGc[0] -notmatch '^types -1 total=(\d+) ') {
            throw "Invalid terminal handle snapshot in $file"
        }
        $postGcHandles = [int]$Matches[1]
    }
    $result = [ordered]@{
        Log = $warm.Log
        Moves = ($rows | Measure-Object Moves -Sum).Sum
        LoadCpuSeconds = [Math]::Round(($rows | Measure-Object LoadCpuMs -Sum).Sum / 1000, 2)
        PeakMiB = ($rows | Measure-Object PeakPrivateMiB -Maximum).Maximum
        WarmMiB = $warm.EndPrivateMiB
        EndMiB = $last.EndPrivateMiB
        DeltaMiB = [Math]::Round($last.EndPrivateMiB - $warm.EndPrivateMiB, 2)
        DeltaManagedMiB = [Math]::Round($last.EndHeapMiB - $warm.EndHeapMiB, 2)
        WarmHandles = $warm.EndHandles
        EndHandles = $last.EndHandles
        DeltaHandles = $last.EndHandles - $warm.EndHandles
        AfterRecoveryMiB = $recovery[-1].Private
        AfterRecoveryHandles = $recovery[-1].Handles
        RecoveryDeltaMiB = [Math]::Round($recovery[-1].Private - $last.EndPrivateMiB, 2)
        RecoveryDeltaHandles = $recovery[-1].Handles - $last.EndHandles
        WarmToRecoveryMiB = [Math]::Round($recovery[-1].Private - $warm.EndPrivateMiB, 2)
        WarmToRecoveryHandles = $recovery[-1].Handles - $warm.EndHandles
        PostDiagnosticGcHandles = $postGcHandles
        RecoveryWindowSamples = $window
        RecoveryMedianDeltaMiB = [Math]::Round((Get-WindowMedian $late.Private) - (Get-WindowMedian $early.Private), 2)
        RecoveryMedianDeltaHandles = (Get-WindowMedian $late.Handles) - (Get-WindowMedian $early.Handles)
    }
    foreach ($key in 'Event','Timer','Composition','EtwRegistration','WaitCompletionPacket','File','Key','Thread') {
        $result["Delta$key"] = $kinds[$Rounds][$key] - $kinds[1][$key]
    }
    [pscustomobject]$result
}
