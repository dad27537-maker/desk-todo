# Use only fixtures in a new directory. No registration, real desktop or drive scan.
[CmdletBinding()]
param([string]$ReleaseDir = 'D:\DeskTodo-Tests\build\Release',
      [string]$TestRoot = 'D:\DeskTodo-Tests')
$ErrorActionPreference = 'Stop'
$worker = (Resolve-Path "$ReleaseDir\Widgets\RustyFiles\desk-files.exe").Path
$qa = (& "$PSScriptRoot\New-TestRun.ps1" -Kind files -Root $TestRoot).FullName
try {
$encoding = [Text.UTF8Encoding]::new($false)
function Invoke-FileWorker([string[]]$Request, [switch]$Fail, [switch]$Cancel) {
    $start = [Diagnostics.ProcessStartInfo]::new($worker)
    $start.WorkingDirectory = $qa
    $start.Environment['TMP'] = $start.Environment['TEMP'] = $qa
    $start.UseShellExecute = $false
    $start.CreateNoWindow = $true
    $start.RedirectStandardInput = $true
    $start.RedirectStandardOutput = $true
    $start.RedirectStandardError = $true
    $start.StandardInputEncoding = $start.StandardOutputEncoding = $start.StandardErrorEncoding = $encoding
    $watch = [Diagnostics.Stopwatch]::StartNew()
    $p = [Diagnostics.Process]::Start($start)
    try {
        $read = $p.StandardOutput.ReadToEndAsync()
        $errors = $p.StandardError.ReadToEndAsync()
        $p.StandardInput.WriteLine((ConvertTo-Json -InputObject $Request -Compress))
        if ($Cancel) { $p.StandardInput.Close() }
        $peak = 0L
        while (!$p.WaitForExit(5)) {
            $p.Refresh()
            try { $peak = [Math]::Max($peak, $p.PeakWorkingSet64) } catch [InvalidOperationException] { }
            if ($watch.ElapsedMilliseconds -gt 60000) { $p.StandardInput.Close(); throw 'File operation timed out' }
        }
        $message = $errors.GetAwaiter().GetResult()
        if (($p.ExitCode -ne 0) -ne [bool]$Fail) { throw "Unexpected exit $($p.ExitCode): $message" }
        Write-Host ("{0}: {1} ms, CPU {2} ms, sampled peak working set {3} MiB" -f $(if ($Request[0].StartsWith("{")) { $Request[1] } else { $Request[0] }),$watch.ElapsedMilliseconds,
            $p.TotalProcessorTime.TotalMilliseconds,$(if ($peak) { [math]::Round($peak/1MB,1) } else { 'n/a' }))
        $read.GetAwaiter().GetResult().Trim()
    } finally { $p.Dispose() }
}
function Assert-FileTest([bool]$Ok, [string]$Label) {
    if (!$Ok) { throw $Label }
    Write-Host "PASS $Label"
}
function Test-SameFile([string]$A, [string]$B) {
    (Get-FileHash -LiteralPath $A).Hash -eq (Get-FileHash -LiteralPath $B).Hash
}
$source = & "$PSScriptRoot\Get-RustyArchiveFixture.ps1" -Run $qa
$zip = [IO.Compression.ZipFile]::OpenRead($source)
try {
    foreach ($entry in $zip.Entries) {
        if ($entry.FullName -match '^rustyfiles-1\.3\.3/crates/rf-archive/tests/data/volumes/((?:src/)?[^/]+)$') {
            $out = Join-Path $qa $Matches[1]
            [void][IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($out))
            [IO.Compression.ZipFileExtensions]::ExtractToFile($entry, $out)
        }
    }
} finally { $zip.Dispose() }
foreach ($rar in 'vol.part1.rar','vol-solid.rar') {
    $listing = Invoke-FileWorker @('list', "$qa\$rar", '')
    Assert-FileTest ($listing.Contains('metin.txt') -and $listing.Contains('gürültü.bin')) "RAR listing $rar"
    $null = Invoke-FileWorker @('extract', "$qa\$rar", "$qa\$rar-out")
    foreach ($name in 'metin.txt','gürültü.bin') {
        Assert-FileTest (Test-SameFile "$qa\src\$name" "$qa\$rar-out\$name") "RAR contents $rar $name"
    }
}
$null = Invoke-FileWorker @('extract', "$qa\vol-enc.part1.rar", "$qa\encrypted") -Fail
Assert-FileTest (!(Get-ChildItem "$qa\encrypted" -File -Recurse)) 'encrypted RAR fails without password'
$unsafe = [IO.Compression.ZipFile]::Open("$qa\unsafe.zip", [IO.Compression.ZipArchiveMode]::Create)
try {
    $writer = [IO.StreamWriter]::new($unsafe.CreateEntry('../escaped.txt').Open())
    try { $writer.Write('must not escape') } finally { $writer.Dispose() }
} finally { $unsafe.Dispose() }
$null = Invoke-FileWorker @('extract', "$qa\unsafe.zip", "$qa\safe") -Fail
Assert-FileTest (!(Test-Path "$qa\escaped.txt")) 'archive extraction stays within target'
$tree = [IO.Directory]::CreateDirectory("$qa\资料 集").FullName
$nested = [IO.Directory]::CreateDirectory("$tree\中文").FullName
[void][IO.Directory]::CreateDirectory("$tree\空文件夹")
[IO.File]::WriteAllText("$nested\笔记.txt", '你好 RustyFiles')
foreach ($format in '7z','zip') {
    $path = "$qa\资料.$format"
    $null = Invoke-FileWorker @($format, $path, $tree)
    $listing = Invoke-FileWorker @('list', $path, '资料 集/中文/')
    Assert-FileTest ($listing.Contains('笔记.txt')) "$format nested listing"
    $empty = Invoke-FileWorker @('list', $path, '资料 集/空文件夹/')
    Assert-FileTest ([string]::IsNullOrEmpty($empty)) "$format empty folder"
    $null = Invoke-FileWorker @('extract', $path, "$qa\$format-out", '资料 集/中文/笔记.txt')
    Assert-FileTest (Test-SameFile "$nested\笔记.txt" "$qa\$format-out\资料 集\中文\笔记.txt") "$format selective extract"
    $null = Invoke-FileWorker @('extract', $path, "$qa\$format-out") -Fail
    Assert-FileTest (Test-SameFile "$nested\笔记.txt" "$qa\$format-out\资料 集\中文\笔记.txt") 'reject existing extraction target'
}
$links = [IO.Directory]::CreateDirectory("$qa\junction-test").FullName
$excluded = [IO.Directory]::CreateDirectory("$qa\excluded").FullName
[IO.File]::WriteAllText("$excluded\excluded.txt",'excluded')
[IO.File]::WriteAllText("$links\include.txt",'include')
$null = New-Item -ItemType Junction -Path "$links\skip" -Target $excluded
$null = Invoke-FileWorker @('zip', "$qa\links.zip", $links)
$linksArchive = [IO.Compression.ZipFile]::OpenRead("$qa\links.zip")
try {
    $members = @($linksArchive.Entries | Where-Object Name)
    Assert-FileTest ($members.Count -eq 1 -and $members[0].Name -eq 'include.txt') 'ZIP skips directory junctions'
} finally { $linksArchive.Dispose() }
$mixed = [IO.Directory]::CreateDirectory("$qa\mixed").FullName
$random = [Random]::new(558)
foreach ($i in 1..24) {
    $size = if ($i -eq 17) { 9MB + 33 } elseif ($i % 4 -eq 0) { 2MB } else { 100KB + $i }
    $bytes = [byte[]]::new($size)
    if ($i % 3) {
        $random.NextBytes($bytes)
    } else {
        $bytes[0] = $bytes[$size - 1] = [byte]$i
    }
    [IO.File]::WriteAllBytes("$mixed\测试 $i.bin", $bytes)
}
$null = Invoke-FileWorker @('zip', "$qa\mixed.zip", $mixed)
$entries = [IO.Compression.ZipFile]::OpenRead("$qa\mixed.zip")
try {
    $files = @($entries.Entries | Where-Object Length -gt 0)
    Assert-FileTest ($files.Count -eq 24) 'ZIP mixed input, dynamic queue and streaming threshold'
    $verified = @{}
    foreach ($file in $files) {
        $inputStream = $file.Open()
        try { $hash = [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData($inputStream)) }
        finally { $inputStream.Dispose() }
        if ($hash -ne (Get-FileHash -LiteralPath "$mixed\$($file.Name)").Hash) { throw 'ZIP member changed' }
        $verified.Add($file.Name, $hash)
    }
    Assert-FileTest ($verified.Count -eq 24) 'ZIP independent member hashes and encoder reset'
} finally { $entries.Dispose() }
$null = Invoke-FileWorker @('zip', "$qa\cancelled.zip", $mixed) -Fail -Cancel
Assert-FileTest (!(Test-Path -LiteralPath "$qa\cancelled.zip")) 'ZIP cancellation leaves no partial destination'
$queue = [IO.Directory]::CreateDirectory("$qa\queue").FullName
foreach ($i in 1..96) {
    $size = @(32KB, 128KB, 2MB, 8KB, 1MB, 511KB, 15KB, 128KB)[$i % 8]
    $bytes = [byte[]]::new($size)
    if (($i % 3) -ne 0) { $random.NextBytes($bytes) }
    $bytes[0] = [byte]$i
    [IO.File]::WriteAllBytes("$queue\entry-$i.dat", $bytes)
}
foreach ($attempt in 1..3) {
    $output = "$qa\queue-$attempt.zip"
    $null = Invoke-FileWorker @('zip', $output, $queue)
    $packed = [IO.Compression.ZipFile]::OpenRead($output)
    try {
        $verified = @{}
        foreach ($file in $packed.Entries) {
            if ($file.Length -eq 0) { continue }
            $src = $file.Open()
            try { $hash = [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData($src)) }
            finally { $src.Dispose() }
            if ($hash -ne (Get-FileHash -LiteralPath "$queue\$($file.Name)").Hash) { throw 'Queue hash mismatch' }
            $verified.Add($file.Name,$hash)
        }
        Assert-FileTest ($verified.Count -eq 96) "ZIP mixed-size dispatch and SHA-256 pass $attempt"
    } finally { $packed.Dispose() }
}
$credentials = '{"password":"parça şifresi"}'
$null = Invoke-FileWorker @($credentials, 'extract', "$qa\vol-enc.part1.rar", "$qa\unlock")
Assert-FileTest (Test-SameFile "$qa\src\metin.txt" "$qa\unlock\metin.txt") 'encrypted split RAR with password'
foreach ($type in '7z','zip','tar','tar.gz','tar.zst') {
    $archive = "$qa\编辑.$type"
    $null = Invoke-FileWorker @($type, $archive, "$nested\笔记.txt")
    $null = Invoke-FileWorker @('mkdir',$archive,'','新建')
    $null = Invoke-FileWorker @('add',$archive,'新建',"$qa\src\metin.txt")
    $null = Invoke-FileWorker @('rename',$archive,'新建/metin.txt','changed.txt')
    $null = Invoke-FileWorker @('remove',$archive,'笔记.txt')
    $null = Invoke-FileWorker @('extract',$archive,"$archive-test")
    Assert-FileTest (!(Test-Path "$archive-test\笔记.txt") -and
        (Test-SameFile "$qa\src\metin.txt" "$archive-test\新建\changed.txt")) "$type edit roundtrip"
}
foreach ($type in 'zip','7z') {
    $archive = "$qa\加密.$type"
    $null = Invoke-FileWorker @($credentials,$type,$archive,"$nested\笔记.txt")
    $null = Invoke-FileWorker @('{"password":"incorrect"}','extract',$archive,"$archive-wrong") -Fail
    Assert-FileTest (!(Test-Path "$archive-wrong\笔记.txt")) "$type reject wrong password"
    $null = Invoke-FileWorker @($credentials,'extract',$archive,"$archive-ok")
    Assert-FileTest (Test-SameFile "$archive-ok\笔记.txt" "$nested\笔记.txt") "$type decrypt"
}
$null = Invoke-FileWorker @('convert',"$qa\资料.zip",'tar.zst')
Assert-FileTest (Test-Path "$qa\资料.tar.zst") 'archive conversion'
$null = Invoke-FileWorker @('{"volume":65536}', 'zip', "$qa\split.zip", "$qa\src\gürültü.bin")
Assert-FileTest (Test-Path "$qa\split.zip.002") 'split volume compression'
$null = Invoke-FileWorker @('extract',"$qa\split.zip.001","$qa\split-out")
Assert-FileTest (Test-SameFile "$qa\split-out\gürültü.bin" "$qa\src\gürültü.bin") 'split volume extract'
$verify = [IO.Directory]::CreateDirectory("$qa\verified").FullName
$null = Invoke-FileWorker @('{"verify":2,"limit":4194304}', 'copy', $verify, "$qa\src\gürültü.bin")
Assert-FileTest (Test-SameFile "$verify\gürültü.bin" "$qa\src\gürültü.bin") 'copy with full verification'
# Exercise live stdin control with a rate-limited transfer long enough to see a pause.
$block = [byte[]]::new(4MB)
[Random]::new(47).NextBytes($block)
[IO.File]::WriteAllBytes("$qa\large.bin", $block)
foreach ($command in 'resume','cancel') {
    $destination = [IO.Directory]::CreateDirectory("$qa\$command-copy").FullName
    $start = [Diagnostics.ProcessStartInfo]::new($worker)
    $start.UseShellExecute = $false
    $start.CreateNoWindow = $true
    $start.RedirectStandardInput = $start.RedirectStandardOutput = $start.RedirectStandardError = $true
    $start.StandardInputEncoding = $start.StandardOutputEncoding = $start.StandardErrorEncoding = $encoding
    $workerProcess = [Diagnostics.Process]::Start($start)
    try {
        $progress = $workerProcess.StandardOutput.ReadToEndAsync()
        $errors = $workerProcess.StandardError.ReadToEndAsync()
        $request = @('{"verify":2,"limit":2097152}', 'copy', $destination, "$qa\large.bin")
        $workerProcess.StandardInput.WriteLine((ConvertTo-Json -InputObject $request -Compress))
        $workerProcess.StandardInput.WriteLine('pause')
        Assert-FileTest (!$workerProcess.WaitForExit(500)) "copy stays active during pause before $command"
        $timer = [Diagnostics.Stopwatch]::StartNew()
        $workerProcess.StandardInput.WriteLine($command)
        if (!$workerProcess.WaitForExit(15000)) { throw "Worker did not finish on $command" }
        if ($command -eq 'resume') {
            Assert-FileTest ($workerProcess.ExitCode -eq 0 -and (Test-SameFile "$destination\large.bin" "$qa\large.bin")) 'resume copy preserves content'
            Assert-FileTest ($timer.ElapsedMilliseconds -ge 1250) 'native copy speed limit'
        } else {
            Assert-FileTest ($workerProcess.ExitCode -ne 0 -and !(Test-Path "$destination\large.bin")) 'cancel paused transfer leaves no partial target'
        }
    } finally { $workerProcess.StandardInput.Close(); $workerProcess.Dispose() }
}
$converter = Join-Path (Split-Path -Parent $worker) 'convert.exe'
[IO.File]::WriteAllText("$qa\表.csv", "name,value`r`nabc,5`r`n")
$cli = [Diagnostics.ProcessStartInfo]::new($converter)
$cli.CreateNoWindow = $true
$cli.UseShellExecute = $false
foreach ($arg in 'convert',"$qa\表.csv",'--to','json','--quality','90') { $cli.ArgumentList.Add($arg) }
$p = [Diagnostics.Process]::Start($cli)
try {
    Assert-FileTest ($p.WaitForExit(30000) -and $p.ExitCode -eq 0 -and
         (Get-Content "$qa\表.json" -Raw).Contains("abc")) 'headless CSV to JSON'
} finally { $p.Dispose() }
$dest = [IO.Directory]::CreateDirectory("$qa\dest").FullName
$null = Invoke-FileWorker @('copy', $nested, $tree) -Fail
Assert-FileTest (!(Test-Path "$nested\资料 集")) 'refuse self-contained copy'
[IO.File]::WriteAllText("$dest\笔记.txt", 'old')
$null = Invoke-FileWorker @('copy', $dest, "$nested\笔记.txt")
Assert-FileTest ((Get-Content -Raw "$dest\笔记.txt") -eq 'old' -and (Get-ChildItem $dest -File).Count -eq 2) 'keep both on conflict'
for ($i=0; $i -lt 2000; $i++) {
    [IO.File]::WriteAllText("$tree\item-$i.txt", "payload $i")
}
$null = Invoke-FileWorker @('copy', $dest, $tree)
Assert-FileTest ((Get-ChildItem "$dest\资料 集" -Recurse -File).Count -eq 2001 -and
    (Test-SameFile "$tree\item-1999.txt" "$dest\资料 集\item-1999.txt")) 'native folder copy of 2,001 files'
$cache = "$qa\cache"
foreach ($mode in 'rebuild','search') {
    $data = (Invoke-FileWorker @($mode, $tree, $cache, '*记.txt')) | ConvertFrom-Json
    Write-Host "Index mode $($data[0]), entries $($data[1]), bytes $($data[2])"
    Assert-FileTest ($data[1] -ge 2002 -and $data[3].Count -eq 1 -and $data[3][0] -eq "$nested\笔记.txt") "$mode Unicode glob search"
}
$matches = (Invoke-FileWorker @('search', $tree, $cache, 'item-')) | ConvertFrom-Json
Assert-FileTest ($matches[3].Count -eq 200) 'bound result count'
[IO.File]::WriteAllText("$nested\after-change.txt", 'ok')
$after = (Invoke-FileWorker @('search', $tree, $cache, 'after-change')) | ConvertFrom-Json
if ($after[0] -eq 'snapshot') { $after = (Invoke-FileWorker @('rebuild', $tree, $cache, 'after-change')) | ConvertFrom-Json }
Assert-FileTest ($after[3].Count -eq 1) 'index refresh'
$null = Invoke-FileWorker @('rebuild', $tree, "$qa\cancel", 'item') -Fail -Cancel
Assert-FileTest (!(Test-Path "$qa\cancel\names.rfidx")) 'cancel does not publish partial index'
Write-Host "Fixture: $qa"
} finally {
    & "$PSScriptRoot\Remove-TestRun.ps1" -Path $qa -Root $TestRoot
}
