[CmdletBinding()]
param(
    [string]$BuildDirectory = 'D:\DeskTodo-Tests\build',
    [ValidateSet("Release", "Debug")]
    [string]$Configuration = "Release",
    [switch]$SkipNative,
    [switch]$SkipRestore,
    [switch]$SkipRustyFiles
)
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'scripts\BuildTools.ps1')
$output = Resolve-DeskBuildOutput $BuildDirectory
if (!$SkipNative) {
    & (Join-Path $PSScriptRoot 'build.ps1') -Configuration $Configuration -BuildDirectory $output -NativeOnly
}
if (!$SkipRustyFiles) {
    & (Join-Path $PSScriptRoot 'DeskTodo.Next\RustyFiles\Build.ps1') -Output "$output\$Configuration\Widgets" -Offline:$SkipRestore
}
$privateSdk = Join-Path $PSScriptRoot 'DeskTodo.Next\build-deskbox\sdk'
$hostSource = Join-Path $PSScriptRoot 'DeskTodo.Next\WidgetHost'
$stackTool = Join-Path $PSScriptRoot 'DeskTodo.Next\Set-XamlHostStack.ps1'
$state = @{}
foreach ($name in 'DOTNET_ROOT','NUGET_PACKAGES','Path','RUSTUP_TOOLCHAIN','CARGO_NET_OFFLINE') {
    $state[$name] = [Environment]::GetEnvironmentVariable($name)
}
try {
    Invoke-DeskBuild {
        param($stage)
        Initialize-DeskCargoCache $stage
        if (Test-Path -LiteralPath "$privateSdk\dotnet\dotnet.exe") {
            $env:DOTNET_ROOT = "$privateSdk\dotnet"
            $env:Path = "$env:DOTNET_ROOT;$env:Path"
        }
        if (!$env:RUSTUP_TOOLCHAIN -and (rustup toolchain list | Select-String '^1\.99\.0-x86_64-pc-windows-msvc')) {
            $env:RUSTUP_TOOLCHAIN = '1.99.0'
        }
        if ($SkipRestore) {
            $env:CARGO_NET_OFFLINE = 'true'
            if (Test-Path "$privateSdk\packages") { $env:NUGET_PACKAGES = "$privateSdk\packages" }
        } else {
            $env:NUGET_PACKAGES = "$stage\packages"
        }
        # The XAML compiler and native build scripts write beside the project.
        # Keep their entire tree on D, including project-local obj and Cargo output.
        $exclude = @('/XD','bin','.git','.vs','target','cargo-target')
        if (!$SkipRestore) { $exclude += 'obj' }
        Copy-DeskBuildTree $hostSource "$stage\WidgetHost" $exclude
        Push-Location -LiteralPath "$stage\WidgetHost"
        try {
            $project = 'src/DeskBox/DeskBox.csproj'
            $properties = @('-p:Platform=x64','-p:RuntimeIdentifiers=win-x64','-r','win-x64',
                '-p:WindowsAppSDKSelfContained=true','-p:DeskBoxDirectSparseMsix=false',
                '-p:PublishReadyToRun=false')
            if (!$SkipRestore) {
                & dotnet restore $project @properties -p:Configuration=Release -p:SelfContained=true
                if ($LASTEXITCODE) { throw 'Widget dependencies could not be restored.' }
            }
            & dotnet publish $project @properties --no-restore -c Release --self-contained true -o "$stage\publish"
            if ($LASTEXITCODE) { throw 'Widget host build failed.' }
            & $stackTool -Path "$stage\publish\DeskBox.exe"
            Copy-DeskBuildTree "$stage\publish" "$output\$Configuration\Widgets"
        } finally {Pop-Location}
    }
    Write-Output "$output\$Configuration\DeskTodo.Next.exe"
} finally {
    foreach ($entry in $state.GetEnumerator()) {
        [Environment]::SetEnvironmentVariable($entry.Key, $entry.Value)
    }
}
