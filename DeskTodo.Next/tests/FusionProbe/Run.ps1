# Run after publishing DeskTodo and building DeskTodoLogicalFenceSmoke.
[CmdletBinding()]
param(
    [string]$ReleaseDir = "$PSScriptRoot\..\..\build-fusion\Release",
    [string]$NativeTestDir = $ReleaseDir,
    [switch]$DualScreen,
    [switch]$TransferStress,
    [switch]$GridVisuals
)
$ErrorActionPreference = 'Stop'
$native = (Resolve-Path "$NativeTestDir\DeskTodoLogicalFenceSmoke.exe").Path
$widgets = (Resolve-Path "$ReleaseDir\Widgets").Path
$mt = Get-ChildItem -Path "${env:ProgramFiles(x86)}\Windows Kits\10\bin\10.*\x64\mt.exe" |
    Sort-Object FullName -Descending | Select-Object -First 1
if (!$mt) { throw "Install Windows SDK x64 manifest tools." }
$qa = New-Item -ItemType Directory -Path "$PSScriptRoot\..\..\build-probes\$([guid]::NewGuid().ToString('N'))"
$privateSdk = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..\..\build-deskbox\sdk'))
$variables = 'DESKTODO_DATA_ROOT','DESKTODO_DESKTOP_ROOT','DESKTODO_PUBLIC_DESKTOP_ROOT',
             'DOTNET_ROOT','DOTNET_CLI_HOME','NUGET_PACKAGES','Path'
$previous = @{}
foreach ($name in $variables) { $previous[$name] = [Environment]::GetEnvironmentVariable($name) }
Push-Location $qa
try {
    Write-Output "Test directory $qa"
    foreach ($variant in 'mixed','normal') {
        $test = New-Item -ItemType Directory -Path $variant
        Push-Location $test
        try {
            $flag = if ($variant -eq 'mixed') { '--unified-handoff-mixed' } else { '--unified-handoff' }
            & $native $flag
            if ($LASTEXITCODE) { throw "Native handoff failed ($variant, $LASTEXITCODE)." }
        } finally { Pop-Location }
    }
    $env:DESKTODO_DATA_ROOT = (Resolve-Path normal\unified-fixture\data).Path
    $env:DESKTODO_DESKTOP_ROOT = (Resolve-Path normal\unified-fixture\desktop).Path
    $env:DESKTODO_PUBLIC_DESKTOP_ROOT = (Resolve-Path normal\unified-fixture\public).Path
    Copy-Item -LiteralPath $widgets -Destination ProbeFusion -Recurse
    $harness = New-Item -ItemType Directory -Path Harness
    Copy-Item -Path "$PSScriptRoot\*.cs","$PSScriptRoot\Probe.csproj" -Destination $harness
    & $mt.FullName '-inputresource:ProbeFusion\DeskBox.exe;#1' '-out:Harness\app.manifest'
    if ($LASTEXITCODE) { throw "Manifest extraction failed." }
    # Match build-managed.ps1 on machines where PATH only exposes an older SDK.
    if (Test-Path -LiteralPath "$privateSdk\dotnet\dotnet.exe") {
        $env:DOTNET_ROOT = "$privateSdk\dotnet"
        $env:DOTNET_CLI_HOME = "$privateSdk\home"
        $env:NUGET_PACKAGES = "$privateSdk\packages"
        $env:Path = "$env:DOTNET_ROOT;$env:Path"
    }
    dotnet build Harness/Probe.csproj -c Release --verbosity quiet
    if ($LASTEXITCODE) { throw "Probe build failed." }
    Copy-Item -Path Harness/bin/Release/net10.0/Probe.dll,Harness/bin/Release/net10.0/Probe.exe -Destination ProbeFusion
    Set-Location ProbeFusion
    Copy-Item DeskBox.runtimeconfig.json Probe.runtimeconfig.json
    Copy-Item DeskBox.deps.json Probe.deps.json
    if ($TransferStress -or $GridVisuals) {
        Copy-Item DeskBox.pri Probe.pri
        $mode = if ($GridVisuals) { '--grid-visuals' } else { '--stress' }
        .\Probe.exe $mode "--desktodo-owner=$PID"
        if ($LASTEXITCODE) { throw "Widget test $mode failed ($LASTEXITCODE)." }
        return
    }
    .\Probe.exe --desktodo-owner=12345678
    if ($LASTEXITCODE) { throw "Widget checks failed ($LASTEXITCODE)." }
    if ($DualScreen) {
        .\Probe.exe --layers --desktodo-owner=12345678
        if ($LASTEXITCODE) { throw "Window order check failed ($LASTEXITCODE)." }
    }
} finally {
    Pop-Location
    foreach ($name in $variables) { [Environment]::SetEnvironmentVariable($name,$previous[$name]) }
}
