[CmdletBinding()]
param(
    [ValidateSet("Release", "Debug")]
    [string]$Configuration = "Release",
    [switch]$Clean,
    [switch]$NativeOnly,
    [string[]]$Targets = @('DeskTodo.Next'),
    [string]$BuildDirectory = 'D:\DeskTodo-Tests\build'
)

$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $MyInvocation.MyCommand.Path
. (Join-Path $root 'scripts\BuildTools.ps1')
$buildPath = Resolve-DeskBuildOutput $BuildDirectory
Invoke-DeskBuild {
    param($stage)
    Invoke-DeskNativeBuild "$root\DeskTodo.Next" "$stage\native" $Configuration $Targets -Rebuild:$Clean
    Copy-DeskBuildTree "$stage\native\$Configuration" "$buildPath\$Configuration"
}
if (!$NativeOnly -and ($Targets -contains 'DeskTodo.Next' -or $Targets -contains 'ALL_BUILD')) {
    & (Join-Path $root 'build-managed.ps1') -BuildDirectory $BuildDirectory -Configuration $Configuration -SkipNative
}

