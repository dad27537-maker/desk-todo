# Summarize completed Run.ps1 -MeasureIdle logs without starting desktop software.
[CmdletBinding()]
param(
    [Parameter(Mandatory)]
    [string[]]$Path
)
$ErrorActionPreference = 'Stop'

foreach ($file in $Path) {
    $log = Get-Content -LiteralPath $file
    if ($log -notcontains 'PASS file browser' -or $log -match '^(?:(?:FAIL|ERROR) |Stack overflow|Unhandled exception|Fatal error)') {
        throw "Incomplete idle run in $file"
    }

    $planned = @($log -match '^planned samples [0-9]+$')
    if ($planned.Count -gt 1) { throw "Multiple runs in $file" }
    $rows = [Collections.Generic.List[object]]::new()
    foreach ($line in $log) {
        if ($line -notlike 'idle *') { continue }
        if ($line -notmatch '^idle (\d+) (\d+) (\d+(?:\.\d+)?) (\d+(?:\.\d+)?) (-?\d+) (\d+) (\d+(?:\.\d+)?)(?: (\d+) (\d+(?:\.\d+)?))?$' -or
            [int]$Matches[1] -ne $rows.Count -or [int]$Matches[2] -le 0) {
            throw "Invalid idle record in $file -- $line"
        }
        $rows.Add([pscustomobject]@{
            Time = [long]$Matches[2]
            Cpu = [double]$Matches[3]
            Private = [double]$Matches[4]
            Allocated = [long]$Matches[5]
            Collections = [int]$Matches[6]
            WorkingSet = [double]$Matches[7]
            Handles = $Matches[8] -as [int]
            Heap = $Matches[9] -as [double]
        })
    }
    if (!$rows.Count) { throw "No idle samples in $file" }
    if ($planned.Count -and ($rows.Count -ne [int]$planned[0].Split(' ')[2] -or $rows.Where({!$_.Handles}).Count)) {
        throw "Missing samples or counters in $file"
    }
    $ms = ($rows | Measure-Object Time -Sum).Sum
    $cpu = ($rows | Measure-Object Cpu -Sum).Sum
    $sorted = @($rows.Private | Sort-Object)
    $middle = [int][Math]::Floor($rows.Count / 2)
    $median = ($sorted[$middle] + $sorted[$rows.Count - 1 - $middle]) / 2
    $tail = @($rows | Select-Object -Last ([Math]::Min(10, $rows.Count)))
    [pscustomobject]@{
        Log = Split-Path -Leaf $file
        Samples = $rows.Count
        Seconds = [Math]::Round($ms / 1000, 2)
        CpuMs = [Math]::Round($cpu, 1)
        OneCorePercent = [Math]::Round(100 * $cpu / $ms, 3)
        MedianPrivateMiB = [Math]::Round($median, 2)
        EndPrivateMiB = $rows[-1].Private
        EndWorkingSetMiB = $rows[-1].WorkingSet
        EndHandles = if ($rows[-1].Handles) { $rows[-1].Handles }
        EndHeapMiB = if ($rows[-1].Handles) { $rows[-1].Heap }
        LastTenHandleDelta = if ($rows[-1].Handles) { $tail[-1].Handles - $tail[0].Handles }
        LastTenPrivateDeltaMiB = [Math]::Round($tail[-1].Private - $tail[0].Private, 2)
        AllocatedBytes = ($rows | Measure-Object Allocated -Sum).Sum
        Gen0 = ($rows | Measure-Object Collections -Sum).Sum
    }
}
