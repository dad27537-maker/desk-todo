[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$Output,
    [switch]$Offline
)
$ErrorActionPreference = 'Stop'
$version = '1.3.3'
. (Join-Path $PSScriptRoot '..\..\scripts\BuildTools.ps1')
Invoke-DeskBuild {
param($stage)
Initialize-DeskCargoCache $stage
$cache = [IO.Directory]::CreateDirectory("$stage\build-rf").FullName
foreach ($packageName in 'src.zip','rustyfiles-win-Portable.zip') {
    $sourceFile = Join-Path $PSScriptRoot "..\build-rf\$packageName"
    if (Test-Path -LiteralPath $sourceFile) {Copy-Item -LiteralPath $sourceFile -Destination $cache}
}
$engine = Join-Path $cache 'engine'
$dest = Join-Path $Output 'RustyFiles'
foreach ($folder in $cache, $engine, "$engine\src\search", $dest) {
    [void][IO.Directory]::CreateDirectory($folder)
}

function Get-RustyFilesPackage([string]$Name, [string]$Url, [string]$Hash) {
    $path = Join-Path $cache $Name
    if (!(Test-Path -LiteralPath $path)) {
        if ($Offline) { throw "Missing offline package $path" }
        $temp = "$path.$PID.tmp"
        Invoke-WebRequest -Uri $Url -OutFile $temp -UseBasicParsing -TimeoutSec 300
        if ((Get-FileHash -LiteralPath $temp).Hash -ne $Hash) { throw "Invalid download: $Name" }
        Move-Item -LiteralPath $temp -Destination $path
    }
    if ((Get-FileHash -LiteralPath $path).Hash -ne $Hash) { throw "Unexpected SHA-256: $Name" }
    return $path
}

$source = Get-RustyFilesPackage 'src.zip' "https://codeload.github.com/gelenmedya/rustyfiles/zip/refs/tags/v$version" '2CBB8789676C3988FCCFCE4FB91541F43791A0F10DE623ACB99DD5D944EEA4CB'
$portable = Get-RustyFilesPackage 'rustyfiles-win-Portable.zip' "https://github.com/gelenmedya/rustyfiles/releases/download/v$version/rustyfiles-win-Portable.zip" '1F8ECEF83956301A2FF584B946E31274E7FAB1DDB0C53AF736FA11788A07554C'
Add-Type -AssemblyName System.IO.Compression.FileSystem
$zip = [IO.Compression.ZipFile]::OpenRead($source)
$utf8 = [Text.UTF8Encoding]::new($false)
function Export-RustyModule([string]$Module, [string]$Imports, [string[]]$Lines) {
    $entry = $zip.GetEntry("rustyfiles-$version/crates/rf-win/src/$Module.rs")
    $reader = [IO.StreamReader]::new($entry.Open(), $utf8)
    try { $body = $reader.ReadToEnd() } finally { $reader.Dispose() }
    if ($Lines) {
        $all = $body.Split([char]10)
        $body = $Imports + [Environment]::NewLine
        foreach ($range in $Lines) {
            $first, $last = $range.Split('-')
            $body += ($all[([int]$first-1)..([int]$last-1)] -join [Environment]::NewLine) + [Environment]::NewLine
        }
    }
    if ($Module -eq 'fastcopy') {
        $body = $body.Replace('.min(8);', '.min(3).min(pairs.len());')
        # Keep the disk-aware scheduling and expose completion without pulling
        # in the shell retry/delete path. DeskBox owns those interactions.
        $body += [Environment]::NewLine + 'pub fn workers(s: &[PathBuf], d: &Path) -> usize { threads_for(s, d).min(4) }
pub fn verify(result: &Outcome, tracker: &Tracker) -> usize {
    check(&result.copied, tracker.verify_mode(), tracker).len()
}
pub fn stopped(result: &Outcome) -> bool { result.cancelled }'
    }
    if ($Module -eq 'nameindex') {
        $body = $body.Replace('.clamp(4, 8)', '.clamp(1, 3)').Replace('.clamp(1, 16)', '.clamp(1, 4)')
    }
    [IO.File]::WriteAllText("$engine\src\$Module.rs", $body, $utf8)
}
try {
    foreach ($entry in $zip.Entries) {
        $rel = $entry.FullName.Substring("rustyfiles-$version/".Length)
        if (!$entry.Name -or $rel -notmatch '^(crates/rf-(archive|core)/(src/.*|Cargo.toml)|LICENSE)$') { continue }
        $out = Join-Path $engine $rel
        [void][IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($out))
        [IO.Compression.ZipFileExtensions]::ExtractToFile($entry, $out, $true)
    }
    $net = Join-Path $cache 'net'
    [void][IO.Directory]::CreateDirectory("$net\src")
    foreach ($entry in $zip.Entries) {
        if (!$entry.Name) { continue }
        $rel = $entry.FullName.Substring("rustyfiles-$version/".Length)
        if ($rel -match '^crates/rf-win/src/(ftp|remote|sftp|wide)\.rs$') {
            $rel = "src/$($entry.Name)"
        } elseif ($rel -notmatch '^crates/rf-(nearby|core)/(src/.*|Cargo.toml)$') { continue }
        $file = Join-Path $net $rel
        [void][IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($file))
        [IO.Compression.ZipFileExtensions]::ExtractToFile($entry, $file, $true)
    }
    Copy-Item -LiteralPath "$PSScriptRoot\Network.toml" -Destination "$net\Cargo.toml"
    Copy-Item -LiteralPath "$PSScriptRoot\Network.lock" -Destination "$net\Cargo.lock"
    Copy-Item -LiteralPath "$PSScriptRoot\network.rs" -Destination "$net\src\main.rs"
    # Bound worker counts and the 7z per-job memory budget in the pinned copy.
    foreach ($module in 'lib','pardeflate','parwrite','zipwrite') {
        $file = "$engine\crates\rf-archive\src\$module.rs"
        $text = [IO.File]::ReadAllText($file).Replace('.clamp(1, 16)', '.clamp(1, 3)').Replace('.clamp(1, 32)', '.clamp(1, 3)').Replace('.clamp(4, 32)', '.clamp(1, 3)').Replace('(1u64 << 30) / per_thread','(192u64 << 20) / per_thread')
        if ($module -eq 'lib') {
            # On Windows DirEntry includes file attributes, size and timestamp.
            # Avoid a second path query for every ordinary file. Still recheck
            # directories before descending, and keep the reparse exclusion.
            $lookup = 'let Ok(m) = fs::symlink_metadata(&p) else { continue };'
            if (!$text.Contains($lookup)) { throw 'Missing archive directory walker' }
            $text = $text.Replace($lookup, 'let Ok(m) = c.metadata() else { continue };
            let m = if m.is_dir() {
                let Ok(fresh) = fs::symlink_metadata(&p) else { continue };
                fresh
            } else { m };')
            $text = $text.Replace('children.sort_by_key(|e| e.file_name());', 'if children.len() <= 16384 {
            children.sort_by_cached_key(|e| e.file_name());
        } else {
            children.sort_by_key(|e| e.file_name());
        }')
        }
        if ($module -eq 'zipwrite') {
            # Pair stop with the dispatch mutex so cancellation cannot miss
            # a worker between checking the predicate and going to sleep.
            $stop = 'pool.stop.store(true, Ordering::Relaxed);'
            if (($text.Split($stop).Length - 1) -ne 2) { throw 'Missing ZIP worker shutdown' }
            $text = $text.Replace($stop, '{
            let _dispatch = pool.dispatch.lock().unwrap();
            pool.stop.store(true, Ordering::Relaxed);
        }')
            $text = $text.Replace('const BUDGET: u64 = 512 << 20;', 'const BUDGET: u64 = 16 << 20;').Replace('else { 64 << 20 }','else { 8 << 20 }')
            $text = $text.Replace('d.reserved + need <= BUDGET', 'd.reserved + need <= zip_window(need, BUDGET)').Replace('q.held + need > BUDGET', 'q.held + need > zip_window(need, BUDGET)')
            if (($text.Split('zip_window(').Length - 1) -ne 2) { throw 'Missing ZIP dispatch guard' }
            # All waiters share the same next item. Avoid waking the entire
            # pool for a single slot. Preserve broadcasts on cancellation.
            $text = $text.Replace('d.reserved = d.reserved.saturating_sub(need);', 'd.reserved = d.reserved.saturating_sub(need);
        let many = self.items.get(d.next).is_some_and(|next| next.size < self.items[i].size);')
            $text = $text.Replace('self.room.notify_all();', 'if many { self.room.notify_all(); } else { self.room.notify_one(); }')
            $from = $text.IndexOf('let mut enc = DeflateEncoder::new(Vec::with_capacity(raw.len() / 2 + 64)')
            $to = $text.IndexOf('if data.len() as u64 >= size', $from)
            if ($from -lt 0 -or $to -le $from) { throw 'Unsupported zipwrite.rs encoder' }
            $text = $text.Remove($from, $to - $from).Insert($from, "let data = encode_entry(&raw, level)?;`n    ")
            $text += [Environment]::NewLine + [IO.File]::ReadAllText("$PSScriptRoot\zip_encoder.rs")
            $text = $text.Replace('if level == 0 || raw.is_empty() {','if level == 0 || raw.is_empty() || unlikely_to_deflate(&raw, level) {')
            $text = $text.Replace('let threads = std::thread::available_parallelism().map_or(4, |n| n.get()).clamp(1, 3);','let threads = std::thread::available_parallelism().map_or(4, |n| n.get()).clamp(1, 7);')
            $text = $text.Replace('let pack_one =', 'let threads = threads.min(items.len()); let pack_one =').Replace('let seal_one =', 'let threads = threads.min(items.len()); let seal_one =')
            $text += [Environment]::NewLine + [IO.File]::ReadAllText("$PSScriptRoot\zip_policy.rs")
        }
        if ($module -eq 'pardeflate') { $text = $text.Replace('.clamp(1, 3)', '.clamp(1, 6)') }
        [IO.File]::WriteAllText($file, $text, $utf8)
    }
    foreach ($catalog in 'addons.json','themes.json') {
        $entry = $zip.GetEntry("rustyfiles-$version/$catalog")
        [IO.Compression.ZipFileExtensions]::ExtractToFile($entry, "$dest\$catalog", $true)
    }
    # Slice only the engine APIs of the pinned, hash-checked release. Exclude
    # Explorer COM, shell delete/move, UI callbacks and the upstream app host.
    foreach ($name in 'wide','drives','journal','mft','usn','nameindex','search/matcher') {
        Export-RustyModule $name
    }
    Export-RustyModule 'localized' 'use std::path::Path; use crate::wide::wide; use windows::core::PCWSTR;' @('82-96')
    Export-RustyModule 'search' 'use std::path::Path;' @('14-18','20-20','23-23','55-56','66-101')
    Export-RustyModule 'fileops' 'use windows::core::HRESULT;' @('10-10','25-29','629-630','636-764','894-965')
    Export-RustyModule 'fastcopy' '' @('1-908','922-930','1078-1154','1315-1318','1335-1520')
} finally { $zip.Dispose() }
Copy-Item -LiteralPath "$PSScriptRoot\Cargo.toml","$PSScriptRoot\Cargo.lock" -Destination $engine
Copy-Item -LiteralPath "$PSScriptRoot\main.rs" -Destination "$engine\src"
$opts = @('build','--release','--locked','-j','4')
if ($Offline) { $opts += '--offline' }
Push-Location $engine
try {
    & cargo @opts
    if ($LASTEXITCODE) { throw 'RustyFiles engine compilation failed.' }
} finally { Pop-Location }
Copy-Item -LiteralPath "$engine\target\release\desk-files.exe" -Destination $dest
Push-Location $net
try {
    & cargo @opts
    if ($LASTEXITCODE) { throw 'RustyFiles network compilation failed.' }
} finally { Pop-Location }
Copy-Item -LiteralPath "$net\target\release\desk-network.exe" -Destination $dest
Copy-Item -LiteralPath "$engine\LICENSE" -Destination "$dest\LICENSE"
# Only the conversion and DirectLook preview commands are used. Don't ship the launcher,
# installer, shell extension, updater or standalone desktop components.
$package = [IO.Compression.ZipFile]::OpenRead($portable)
try {
    $converter = $package.GetEntry('current/rustyfiles.exe')
    [IO.Compression.ZipFileExtensions]::ExtractToFile($converter, "$dest\convert.exe", $true)
} finally { $package.Dispose() }
}
