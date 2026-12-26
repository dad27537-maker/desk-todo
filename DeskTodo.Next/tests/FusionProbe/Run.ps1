# Run after publishing DeskTodo and building DeskTodoLogicalFenceSmoke.
[CmdletBinding()]
param(
    [string]$ReleaseDir = 'D:\DeskTodo-Tests\build\Release',
    [string]$NativeTestDir = $ReleaseDir,
    [switch]$DualScreen,
    [switch]$TransferStress,
    [switch]$GridVisuals,
    [switch]$StartupRecovery,
    [switch]$MeasureIdle,
    [switch]$FileBrowser,
    [string]$TestRoot = 'D:\DeskTodo-Tests'
)
$ErrorActionPreference = 'Stop'
$native = (Resolve-Path "$NativeTestDir\DeskTodoLogicalFenceSmoke.exe").Path
$widgets = (Resolve-Path "$ReleaseDir\Widgets").Path
$mt = Get-ChildItem -Path "${env:ProgramFiles(x86)}\Windows Kits\10\bin\10.*\x64\mt.exe" |
    Sort-Object FullName -Descending | Select-Object -First 1
if (!$mt) { throw "Install Windows SDK x64 manifest tools." }
$qa = (& "$PSScriptRoot\..\New-TestRun.ps1" -Kind probe -Root $TestRoot).FullName
$privateSdk = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..\..\build-deskbox\sdk'))
$variables = 'DESKTODO_DATA_ROOT','DESKTODO_DESKTOP_ROOT','DESKTODO_PUBLIC_DESKTOP_ROOT',
             'DOTNET_ROOT','DOTNET_CLI_HOME','DOTNET_ADD_GLOBAL_TOOLS_TO_PATH','DOTNET_GENERATE_ASPNET_CERTIFICATE','NUGET_PACKAGES','Path','TEMP','TMP','TMPDIR','NUGET_PLUGINS_CACHE_PATH',
             'NUGET_HTTP_CACHE_PATH','NUGET_SCRATCH','DOTNET_CLI_TELEMETRY_OPTOUT','DOTNET_NOLOGO'
$previous = @{}
foreach ($name in $variables) { $previous[$name] = [Environment]::GetEnvironmentVariable($name) }
Push-Location $qa
try {
    Write-Output "Test directory $qa"
    $env:NUGET_PLUGINS_CACHE_PATH = "$qa\plugins"
    $env:TEMP = $env:TMP = $env:TMPDIR = [IO.Directory]::CreateDirectory("$qa\temp").FullName
    $env:DOTNET_ADD_GLOBAL_TOOLS_TO_PATH = $env:DOTNET_GENERATE_ASPNET_CERTIFICATE = 'false'
    $env:DOTNET_CLI_HOME = "$qa\cli"
    $env:NUGET_PACKAGES = "$qa\packages"
    $env:NUGET_HTTP_CACHE_PATH = "$qa\http"
    $env:NUGET_SCRATCH = "$qa\temp"
    $env:DOTNET_CLI_TELEMETRY_OPTOUT = '1'
    $env:DOTNET_NOLOGO = '1'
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
    if (Test-Path -LiteralPath "$ReleaseDir\DeskTodo.Next.exe") {
        Copy-Item -LiteralPath "$ReleaseDir\DeskTodo.Next.exe" -Destination "$qa\FolderProbe.exe"
    }
    $package = "$PSScriptRoot\..\..\build-rf\official-hyperdownload.zip"
    if (Test-Path -LiteralPath $package) { Copy-Item -LiteralPath $package -Destination $qa }
    $harness = New-Item -ItemType Directory -Path Harness
    Copy-Item -Path "$PSScriptRoot\*.cs","$PSScriptRoot\Probe.csproj" -Destination $harness
    & $mt.FullName '-inputresource:ProbeFusion\DeskBox.exe;#1' '-out:Harness\app.manifest'
    if ($LASTEXITCODE) { throw "Manifest extraction failed." }
    # Match build-managed.ps1 on machines where PATH only exposes an older SDK.
    if (Test-Path -LiteralPath "$privateSdk\dotnet\dotnet.exe") {
        $env:DOTNET_ROOT = "$privateSdk\dotnet"
        $env:Path = "$env:DOTNET_ROOT;$env:Path"
    }
    dotnet build Harness/Probe.csproj -c Release --verbosity quiet --disable-build-servers -p:UseSharedCompilation=false
    if ($LASTEXITCODE) { throw "Probe build failed." }
    Copy-Item -Path Harness/bin/Release/net10.0/Probe.dll,Harness/bin/Release/net10.0/Probe.exe -Destination ProbeFusion
    & "$PSScriptRoot\..\..\Set-XamlHostStack.ps1" -Path "$qa\ProbeFusion\Probe.exe"
    Set-Location ProbeFusion
    Copy-Item DeskBox.runtimeconfig.json Probe.runtimeconfig.json
    Copy-Item DeskBox.deps.json Probe.deps.json
    if ($TransferStress -or $GridVisuals -or $StartupRecovery -or $FileBrowser -or $MeasureIdle) {
        if ($FileBrowser) {
            $source = & "$PSScriptRoot\..\Get-RustyArchiveFixture.ps1" -Run $qa
            $zip = [IO.Compression.ZipFile]::OpenRead($source)
            try {
                foreach ($name in 'vol-solid.rar', 'vol-solid.r00', 'vol-solid.r01') {
                    $sample = $zip.GetEntry("rustyfiles-1.3.3/crates/rf-archive/tests/data/volumes/$name")
                    [IO.Compression.ZipFileExtensions]::ExtractToFile($sample, "$PWD\$name")
                }
            } finally { $zip.Dispose() }
        }
        Copy-Item DeskBox.pri Probe.pri
        $mode = if ($MeasureIdle) { '--browser-idle' } elseif ($FileBrowser) { '--files' } elseif ($GridVisuals -or $StartupRecovery) { '--grid-visuals' } else { '--stress' }
        $options = if ($StartupRecovery) { '--startup'; '--test-file-recovery' }
        .\Probe.exe $mode "--desktodo-owner=$PID" @options
        if ($LASTEXITCODE) {
            Write-Output "FAIL Widget test $mode exited with code $LASTEXITCODE"
            throw "Widget test $mode failed ($LASTEXITCODE)."
        }
        if ($StartupRecovery) {
            foreach ($phase in 'normal','silent') {
                $flags = @('--startup','--test-file-recovery','--verify-restart')
                if ($phase -eq 'silent') { $flags += '--verify-silent' }
                .\Probe.exe $mode "--desktodo-owner=$PID" @flags
                if ($LASTEXITCODE) { throw "Startup $phase restart failed ($LASTEXITCODE)." }
            }
        }
        Write-Output "Widget test $mode exited with code 0"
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
    & "$PSScriptRoot\..\Remove-TestRun.ps1" -Path $qa -Root $TestRoot
}
