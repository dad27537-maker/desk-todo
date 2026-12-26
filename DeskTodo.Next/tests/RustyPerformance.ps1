[CmdletBinding()]
param(
    [string]$Previous = "$PSScriptRoot\..\build-files\Release",
    [string]$Current = 'D:\DeskTodo-Tests\build\Release',
    [string]$Limited = "$PSScriptRoot\..\build-stable\Release",
    [switch]$TextData,
    [int]$Rounds = 3,
    [string]$TestRoot = 'D:\DeskTodo-Tests',
    [switch]$KeepArchives
)
$ErrorActionPreference='Stop'
$qa=(& "$PSScriptRoot\New-TestRun.ps1" -Kind bench -Root $TestRoot).FullName
try {
$fixture = [IO.Directory]::CreateDirectory("$qa\fixture").FullName
$bytes = [byte[]]::new(131072)
$rng = [Random]::new(57)
for ($i=0; $i -lt 256; $i++) {
    if ($TextData) {
        $sample = [Text.Encoding]::UTF8.GetBytes(("desk-todo;文件测试;$i;one two three;sample=" * 2048))
        [Array]::Copy($sample,0,$bytes,0,65536)
    } else { $rng.NextBytes($bytes) }
    [Array]::Copy($bytes,0,$bytes,65536,65536)
    [IO.File]::WriteAllBytes("$fixture\data-$i.bin",$bytes)
}
function Measure-ArchiveJob([string]$Release, [string]$Trial) {
    $output = "$qa\$Trial.zip"
    $exe = (Resolve-Path "$Release\Widgets\RustyFiles\desk-files.exe").Path
    $info = [Diagnostics.ProcessStartInfo]::new($exe)
    $info.WorkingDirectory = $qa
    $info.Environment['TMP'] = $info.Environment['TEMP'] = $qa
    $info.UseShellExecute = $false
    $info.CreateNoWindow = $true
    $info.RedirectStandardInput = $true
    $info.RedirectStandardOutput = $true
    $info.StandardInputEncoding = [Text.UTF8Encoding]::new($false)
    $request = ConvertTo-Json -Compress -InputObject @('zip',$output,$fixture)
    $timer = [Diagnostics.Stopwatch]::StartNew()
    $worker = [Diagnostics.Process]::Start($info)
    try {
        $read = $worker.StandardOutput.ReadToEndAsync()
        $worker.StandardInput.WriteLine($request)
        $peak = 0L
        while (!$worker.WaitForExit(5)) {
            $worker.Refresh()
            try { $peak=[Math]::Max($peak,$worker.PeakWorkingSet64) } catch [InvalidOperationException] { }
            if ($timer.ElapsedMilliseconds -gt 60000) { $worker.StandardInput.Close(); throw 'benchmark timeout' }
        }
        $ms = $timer.ElapsedMilliseconds
        if ($worker.ExitCode -ne 0) { throw 'archive failed' }
        $zip = [IO.Compression.ZipFile]::OpenRead($output)
        try {
            foreach ($entry in $zip.Entries) {
                if ($entry.Length -eq 0) { continue }
                $src = $entry.Open()
                try { $hash = [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData($src)) } finally { $src.Dispose() }
                if ($hash -ne (Get-FileHash -LiteralPath "$fixture\$($entry.Name)").Hash) { throw "ZIP data mismatch" }
            }
            if (($zip.Entries | Where-Object Length -gt 0).Count -ne 256) {throw 'wrong entries'}
        } finally { $zip.Dispose() }
        $size = (Get-Item -LiteralPath $output).Length
        if (!$KeepArchives) { Remove-Item -LiteralPath $output }
        [pscustomobject]@{Trial=$Trial; ZipBytes=$size; ElapsedMs=$ms; CpuMs=$worker.TotalProcessorTime.TotalMilliseconds; PeakMiB=[math]::Round($peak/1MB,1)}
    } finally { $worker.Dispose() }
}
$variants = [ordered]@{old=$Previous; new=$Current}
if (Test-Path -LiteralPath "$Limited\Widgets\RustyFiles\desk-files.exe") { $variants['limited'] = $Limited }
$names = @($variants.Keys)
foreach ($i in 1..$Rounds) {
    for ($j=0; $j -lt $names.Count; $j++) {
        $label = $names[($i-1+$j)%$names.Count]
        Measure-ArchiveJob $variants[$label] "$label-$i"
    }
}
} finally {
    if (!$KeepArchives) { & "$PSScriptRoot\Remove-TestRun.ps1" -Path $qa -Root $TestRoot }
}
