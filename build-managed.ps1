[CmdletBinding()]
param(
    [string]$BuildDirectory = 'DeskTodo.Next\build-fusion',
    [ValidateSet("Release", "Debug")]
    [string]$Configuration = "Release",
    [switch]$SkipNative,
    [switch]$SkipRestore
)

$ErrorActionPreference = 'Stop'
$output = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot $BuildDirectory))
if (!$SkipNative) {
    & (Join-Path $PSScriptRoot 'build.ps1') -Configuration $Configuration -BuildDirectory $BuildDirectory -NativeOnly
    if ($LASTEXITCODE) { throw "Native build failed." }
}
$privateSdk = Join-Path $PSScriptRoot 'DeskTodo.Next\build-deskbox\sdk'
$previous = @{}
foreach ($name in 'DOTNET_ROOT','DOTNET_CLI_HOME','NUGET_PACKAGES','Path','RUSTUP_TOOLCHAIN') {
    $previous[$name] = [Environment]::GetEnvironmentVariable($name)
}
Push-Location (Join-Path $PSScriptRoot 'DeskTodo.Next\WidgetHost')
try {
    if (Test-Path -LiteralPath "$privateSdk\dotnet\dotnet.exe") {
        $env:DOTNET_ROOT = "$privateSdk\dotnet"
        $env:DOTNET_CLI_HOME = "$privateSdk\home"
        $env:NUGET_PACKAGES = "$privateSdk\packages"
        $env:Path = "$env:DOTNET_ROOT;$env:Path"
    }
    if (!$env:RUSTUP_TOOLCHAIN -and (rustup toolchain list | Select-String '^1\.99\.0-x86_64-pc-windows-msvc')) {
        $env:RUSTUP_TOOLCHAIN = '1.99.0'
    }
    $project = 'src/DeskBox/DeskBox.csproj'
    $properties = @('-p:Platform=x64','-p:RuntimeIdentifiers=win-x64','-r','win-x64',
        '-p:WindowsAppSDKSelfContained=true','-p:DeskBoxDirectSparseMsix=false',
        '-p:PublishReadyToRun=false')
    if (!$SkipRestore) {
        & dotnet restore $project @properties -p:Configuration=Release -p:SelfContained=true
        if ($LASTEXITCODE) { throw "Widget dependencies could not be restored." }
    }
    & dotnet publish $project @properties --no-restore -c Release --self-contained true -o "$output\$Configuration\Widgets"
    if ($LASTEXITCODE) { throw "Widget host build failed." }
    Write-Output "$output\$Configuration\DeskTodo.Next.exe"
} finally {
    Pop-Location
    foreach ($entry in $previous.GetEnumerator()) {
        [Environment]::SetEnvironmentVariable($entry.Key, $entry.Value)
    }
}
