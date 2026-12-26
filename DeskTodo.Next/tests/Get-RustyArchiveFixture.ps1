# A clean build deletes the extracted Rust tree. Tests can use an existing
# verified package, or fetch the pinned source inside their own temporary run.
[CmdletBinding()]
param([Parameter(Mandatory)][string]$Run)
$ErrorActionPreference = 'Stop'
$path = (Resolve-Path -LiteralPath $Run).Path
$name = [IO.Path]::GetFileName($path)
if ([IO.Path]::GetPathRoot($path) -ne 'D:\' -or $name -notmatch '^(probe|files)-[a-f0-9]{32}$' -or
    [IO.File]::ReadAllText("$path\.desktodo-temporary") -ne "$PID/$name") {
    throw 'Expected an active D: test run.'
}
$source = Join-Path $PSScriptRoot '..\build-rf\src.zip'
if (!(Test-Path -LiteralPath $source -PathType Leaf)) {
    $source = Join-Path $path 'rustyfiles-1.3.3-source.zip'
    Invoke-WebRequest -Uri 'https://codeload.github.com/gelenmedya/rustyfiles/zip/refs/tags/v1.3.3' -OutFile $source -TimeoutSec 300
}
if ((Get-FileHash -LiteralPath $source -Algorithm SHA256).Hash -ne '2CBB8789676C3988FCCFCE4FB91541F43791A0F10DE623ACB99DD5D944EEA4CB') {
    throw 'Unexpected RustyFiles test archive SHA-256.'
}
(Resolve-Path -LiteralPath $source).Path
