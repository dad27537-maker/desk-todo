# Only release the unique directory handed out to this process by New-TestRun.
[CmdletBinding()]
param([Parameter(Mandatory)][string]$Path,[Parameter(Mandatory)][string]$Root)
$ErrorActionPreference = 'Stop'
$base = [IO.Path]::TrimEndingDirectorySeparator([IO.Path]::GetFullPath($Root))
$target = [IO.Path]::GetFullPath($Path)
$name = [IO.Path]::GetFileName($target)
if ([IO.Path]::GetPathRoot($base) -ne 'D:\' -or [IO.Path]::GetDirectoryName($target) -ne $base -or
    $name -notmatch '^(probe|bench|zip-soak|files|lan|compile)-[a-f0-9]{32}$' -or
    (Resolve-Path -LiteralPath $target).Path -ne $target) { throw "Invalid temporary directory $target" }
for ($d = [IO.DirectoryInfo]::new($target); $d; $d = $d.Parent) {
    if ($d.Attributes -band [IO.FileAttributes]::ReparsePoint) { throw "Redirected path $d" }
}
$marker = Join-Path $target '.desktodo-temporary'
if ((Get-Item -LiteralPath $marker -Force).Attributes -band [IO.FileAttributes]::ReparsePoint -or
    [IO.File]::ReadAllText($marker) -ne "$PID/$name") { throw "Not this run's directory $target" }
# Do not follow directory junctions. The ZIP regression deliberately creates one.
$links = @(Get-ChildItem -LiteralPath $target -Force -Recurse -Attributes ReparsePoint)
foreach ($link in $links) {
    if ($name -notlike 'files-*' -or $link.FullName -ne "$target\junction-test\skip" -or
        $link.LinkType -ne 'Junction' -or $link.Target -ne "$target\excluded") {
        throw "Unexpected link in temporary directory: $link"
    }
    Remove-Item -LiteralPath $link.FullName -Force
}
for ($attempt=1; $attempt -le 4; $attempt++) {
    try {
        Remove-Item -LiteralPath $target -Recurse -Force -ErrorAction Stop
        break
    } catch {
        if (!(Test-Path -LiteralPath $target)) {break}
        if ($attempt -eq 4) {throw}
        Start-Sleep -Milliseconds (250*$attempt)
    }
}
