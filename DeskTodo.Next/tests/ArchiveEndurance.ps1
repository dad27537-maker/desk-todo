# Run with pwsh. Each worker must exit before the next one can start.
[CmdletBinding()]
param(
    [string]$Release = 'D:\DeskTodo-Tests\build\Release',
    [ValidateRange(1,7200)][int]$Seconds = 600,
    [string]$TestRoot = 'D:\DeskTodo-Tests',
    [switch]$KeepArchives
)
$ErrorActionPreference = 'Stop'
$exe = (Resolve-Path "$Release\Widgets\RustyFiles\desk-files.exe").Path
$qa = (& "$PSScriptRoot\New-TestRun.ps1" -Kind zip-soak -Root $TestRoot).FullName
try {
$fixture = [IO.Directory]::CreateDirectory("$qa\fixture").FullName
$hashes = @{}
# Mix short and long repetitions. Keep disk writes low while exercising Deflate.
foreach ($i in 0..63) {
    $row = [Text.Encoding]::UTF8.GetBytes("desk-todo/$i/文件清单/" + ('data-' * (1 + $i % 32)))
    $block = [byte[]]::new(1048576)
    $row.CopyTo($block,0)
    for ($n=$row.Length; $n -lt $block.Length; $n*=2) {
        [Array]::Copy($block,0,$block,$n,[Math]::Min($n,$block.Length-$n))
    }
    $leaf = "content-$i.txt"
    [IO.File]::WriteAllBytes("$fixture\$leaf",$block)
    $hashes[$leaf] = [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData($block))
}
$info = [Diagnostics.ProcessStartInfo]::new($exe)
$info.WorkingDirectory = $qa
$info.Environment['TMP'] = $info.Environment['TEMP'] = $qa
$info.UseShellExecute = $false
$info.CreateNoWindow = $true
$info.RedirectStandardInput = $true
$info.RedirectStandardOutput = $true
$info.StandardInputEncoding = [Text.UTF8Encoding]::new($false)
$clock = [Diagnostics.Stopwatch]::StartNew()
$trial = 0
do {
    $trial++
    $target = "$qa\batch-$trial.zip"
    $request = ConvertTo-Json -Compress -InputObject @('zip',$target,$fixture)
    $watch = [Diagnostics.Stopwatch]::StartNew()
    $worker = [Diagnostics.Process]::Start($info)
    try {
        $read = $worker.StandardOutput.ReadToEndAsync()
        $worker.StandardInput.WriteLine($request)
        $peak = 0L
        while (!$worker.WaitForExit(10)) {
            $worker.Refresh()
            try { $peak=[Math]::Max($peak,$worker.PrivateMemorySize64) } catch [InvalidOperationException] {}
            if ($watch.ElapsedMilliseconds -gt 60000) { $worker.StandardInput.Close(); throw 'worker timeout' }
        }
        $ms = $watch.ElapsedMilliseconds
        if ($worker.ExitCode -ne 0) { throw "batch $trial failed" }
        $zip = [IO.Compression.ZipFile]::OpenRead($target)
        try {
            $seen = [Collections.Generic.HashSet[string]]::new()
            foreach ($entry in $zip.Entries) {
                if ($entry.Length -eq 0 -and !$entry.Name) { continue }
                if (!$seen.Add($entry.Name) -or $entry.Length -ne 1048576) { throw "invalid entry $entry" }
                $s = $entry.Open()
                try { $digest = [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData($s)) }
                finally { $s.Dispose() }
                if ($digest -ne $hashes[$entry.Name]) { throw "digest mismatch $entry" }
            }
            if ($seen.Count -ne $hashes.Count) { throw 'incomplete archive' }
        } finally { $zip.Dispose() }
        $bytes = (Get-Item -LiteralPath $target).Length
        if (!$KeepArchives) { Remove-Item -LiteralPath $target }
        [pscustomobject]@{
            Batch=$trial; Seconds=[math]::Round($clock.Elapsed.TotalSeconds,2); ArchiveMs=$ms
            CpuMs=$worker.TotalProcessorTime.TotalMilliseconds; PeakPrivateMiB=[math]::Round($peak/1MB,2)
            ZipBytes=$bytes; Verified=$seen.Count
        }
    } finally { $worker.Dispose() }
} while ($clock.Elapsed.TotalSeconds -lt $Seconds)
} finally {
    if (!$KeepArchives) { & "$PSScriptRoot\Remove-TestRun.ps1" -Path $qa -Root $TestRoot }
}
