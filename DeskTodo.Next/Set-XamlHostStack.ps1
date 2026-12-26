# Reserve address space for native WinUI teardown on the main thread.
# Use identical settings for our unsigned apphost and its test executable.
[CmdletBinding()]
param([Parameter(Mandatory)][string]$Path)
$ErrorActionPreference = 'Stop'
$exe = Get-Item -LiteralPath $Path
if ($exe.Name -notin 'DeskBox.exe','Probe.exe' -or ($exe.Attributes -band [IO.FileAttributes]::ReparsePoint)) {
    throw 'Expected the DeskBox or Probe apphost from this build.'
}
function Get-AppHostStack {
    $image = [IO.File]::ReadAllBytes($exe.FullName)
    $pe = [BitConverter]::ToInt32($image,60)
    $opt = $pe + 24
    if ([BitConverter]::ToUInt32($image,$pe) -ne 0x4550 -or
        [BitConverter]::ToUInt16($image,$pe+4) -ne 0x8664 -or
        [BitConverter]::ToUInt16($image,$opt) -ne 0x20b -or
        [BitConverter]::ToUInt64($image,$opt+144) -ne 0) { throw 'Expected an unsigned x64 apphost.' }
    [pscustomobject]@{Reserve=[BitConverter]::ToUInt64($image,$opt+72); Commit=[BitConverter]::ToUInt64($image,$opt+80)}
}
$before = Get-AppHostStack
if ($before.Reserve -ge 8MB) { return }
$tool = (Get-Command editbin.exe -CommandType Application -ErrorAction SilentlyContinue | Select-Object -First 1).Source
if (!$tool) {
    $vswhere = Join-Path ([Environment]::GetFolderPath('ProgramFilesX86')) 'Microsoft Visual Studio\Installer\vswhere.exe'
    if (Test-Path -LiteralPath $vswhere) {
        $tool = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -find 'VC\Tools\MSVC\*\bin\Hostx64\x64\editbin.exe' | Select-Object -First 1
    }
}
if (!$tool) {throw 'MSVC x64 editbin.exe is required to set the WinUI stack reserve.'}
& $tool /NOLOGO "/STACK:8388608,$($before.Commit)" $exe.FullName
if ($LASTEXITCODE) {throw "editbin failed with $LASTEXITCODE"}
$after = Get-AppHostStack
if ($after.Reserve -ne 8MB -or $after.Commit -ne $before.Commit) {throw 'Unexpected apphost stack settings'}
"WinUI $($exe.Name) stack reserve=$($after.Reserve), commit=$($after.Commit)"
