# Validate completed DESKTODO_STRESS_ROUNDS runs, one row per burst.
[CmdletBinding()]
param([Parameter(Mandatory)][string[]]$Path)
$ErrorActionPreference = 'Stop'
function Get-SampleMedian([double[]]$Values) {
    [Array]::Sort($Values)
    $mid = $Values.Length -shr 1
    return ($Values[$mid] + $Values[$Values.Length-1-$mid]) / 2
}
foreach ($file in $Path) {
    $log = Get-Content -LiteralPath $file
    if ($log -match '^diagnostic (?:isolate=|shortened intervals|drag leave only)') {
        throw "Diagnostic timing or workload cannot be used for release metrics in $file"
    }
    if ($log -notcontains 'PASS repeated mapped moves' -or $log -match '^(?:(?:FAIL|ERROR) |Stack overflow|Unhandled exception|Fatal error)') {
        throw "Incomplete stress test in $file"
    }
    $samples = @{}
    $feedback = @{}
    $previous = -1
    foreach ($line in $log) {
        if ($line -like 'sample *') {
            if ($line -notmatch '^sample ([\d.]+) (\S+) ([\d.]+) (-?\d+(?:\.\d+)?) ([\d.]+) (\d+)$' -or
                [double]$Matches[1] -le $previous) { throw "Invalid sample $line" }
            $previous = [double]$Matches[1]
            # Only the heap estimate can be unavailable during a collection.
            # Never report a negative value or accept it at a measured endpoint.
            $heap = [double]$Matches[4]
            if ($heap -lt 0) {
                if (!$Matches[2].StartsWith('drop-')) { throw "Invalid heap at $line" }
                Write-Warning "Unavailable in-flight managed heap estimate at $($Matches[2])"
                $heap = $null
            }
            $samples.Add($Matches[2], [pscustomobject]@{
                Time=$previous; Private=[double]$Matches[3]; Heap=$heap
                Cpu=[double]$Matches[5]; Handles=[int]$Matches[6]
            })
        } elseif ($line -like 'hover *') {
            if ($line -notmatch '^hover (\d+-\d+) ([\d.]+) (\d+) ([1-9]\d*)$') { throw "Invalid feedback $line" }
            $feedback.Add($Matches[1], [pscustomobject]@{Ms=[double]$Matches[2]; Bytes=[long]$Matches[3]})
        }
    }
    $rounds = $feedback.Count / 120
    if (!$samples.start -or !$rounds -or $feedback.Count % 120 -or $samples.Count -ne 1+134*$rounds) {
        throw "Expected extended mode with 120 moves and 14 recovery samples per round in $file"
    }
    $start = $samples.start
    for ($r=1; $r -le $rounds; $r++) {
        $peak = 0.0
        $elapsed = @()
        $allocated = @()
        for ($i=1; $i -le 120; $i++) {
            $key = "$r-$i"
            $move = $samples["drop-$key"]
            if (!$move -or !$feedback[$key]) {throw "Missing $key"}
            $peak = [Math]::Max($peak,$move.Private)
            $elapsed += $feedback[$key].Ms
            $allocated += $feedback[$key].Bytes
        }
        foreach ($delay in 5,10,15,20,30,40,50,60,70,80,90,100,110,120) {
            $phase = if ($delay -le 20) {'idle'} else {'tail'}
            $end = $samples["$phase-$r-$delay"]
            if (!$end -or ($end.Time - $move.Time) -lt $delay-0.1) {throw "Invalid recovery $r-$delay"}
        }
        [pscustomobject]@{
            Log=Split-Path -Leaf $file
            Round=$r
            Moves=$elapsed.Count
            EndSeconds=$end.Time
            LoadSeconds=[Math]::Round($move.Time-$start.Time,2)
            LoadCpuMs=[Math]::Round($move.Cpu-$start.Cpu,2)
            MedianHoverMs=Get-SampleMedian $elapsed
            MedianHoverBytes=Get-SampleMedian $allocated
            PeakPrivateMiB=$peak
            EndPrivateMiB=$end.Private
            EndHeapMiB=$end.Heap
            EndHandles=$end.Handles
        }
        $start = $end
    }
}
