function Get-DeskTodoCMake {
    $command = Get-Command cmake -ErrorAction SilentlyContinue
    if ($command) { return $command.Source }
    $locator = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
    if (Test-Path -LiteralPath $locator) {
        $found = & $locator -latest -products '*' -find 'Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe'
        if ($found) { return @($found)[0] }
    }
    throw '未找到 CMake。请安装 Visual Studio 的“使用 C++ 的桌面开发”和 CMake 工具。'
}


function Resolve-DeskBuildOutput([string]$Directory) {
    if ([IO.Path]::IsPathFullyQualified($Directory)) {return [IO.Path]::GetFullPath($Directory)}
    return [IO.Path]::GetFullPath($Directory,(Split-Path $PSScriptRoot -Parent))
}

function Invoke-DeskBuild([scriptblock]$Action) {
    $tests = Join-Path $PSScriptRoot '..\DeskTodo.Next\tests'
    $scratch = 'D:\DeskTodo-Tests'
    $previous = @{}
    foreach($name in 'TEMP','TMP','TMPDIR','DOTNET_CLI_HOME','DOTNET_ADD_GLOBAL_TOOLS_TO_PATH','DOTNET_GENERATE_ASPNET_CERTIFICATE','DOTNET_NOLOGO','DOTNET_CLI_TELEMETRY_OPTOUT',
        'NUGET_HTTP_CACHE_PATH','NUGET_SCRATCH','NUGET_PLUGINS_CACHE_PATH','UseSharedCompilation',
        'MSBUILDDISABLENODEREUSE','PYTHONDONTWRITEBYTECODE','PYTHONPYCACHEPREFIX','CARGO_HOME','CARGO_TARGET_DIR'){
        $previous[$name] = [Environment]::GetEnvironmentVariable($name)
    }
    $work = (& "$tests\New-TestRun.ps1" -Kind compile -Root $scratch).FullName
    try {
        $env:TEMP = $env:TMP = $env:TMPDIR = [IO.Directory]::CreateDirectory("$work\temp").FullName
        $env:DOTNET_ADD_GLOBAL_TOOLS_TO_PATH = $env:DOTNET_GENERATE_ASPNET_CERTIFICATE = 'false'
        $env:DOTNET_CLI_HOME = "$work\cli"
        $env:NUGET_HTTP_CACHE_PATH = "$work\http"
        $env:NUGET_SCRATCH = "$work\temp"
        $env:NUGET_PLUGINS_CACHE_PATH = "$work\plugins"
        $env:UseSharedCompilation = 'false'
        $env:DOTNET_NOLOGO = $env:DOTNET_CLI_TELEMETRY_OPTOUT = $env:MSBUILDDISABLENODEREUSE = '1'
        $env:PYTHONDONTWRITEBYTECODE = '1'
        $env:PYTHONPYCACHEPREFIX = "$work\pycache"
        Write-Host "Temporary build directory $work"
        & $Action $work
    } finally {
        foreach($item in $previous.GetEnumerator()){[Environment]::SetEnvironmentVariable($item.Key,$item.Value)}
        & "$tests\Remove-TestRun.ps1" -Path $work -Root $scratch
    }
}

function Invoke-DeskNativeBuild([string]$Source, [string]$Build, [string]$Config, [string[]]$Names, [switch]$Rebuild, [switch]$ConfigureOnly) {
    $cmakeExe = Get-DeskTodoCMake
    & $cmakeExe -S $Source -B $Build
    if ($LASTEXITCODE) { throw 'CMake configuration failed.' }
    if ($ConfigureOnly) {return}
    $arguments = @('--build',$Build,'--config',$Config,'--target') + $Names
    if ($Rebuild) { $arguments += '--clean-first' }
    & $cmakeExe @arguments -- /m:4 /nr:false
    if ($LASTEXITCODE) {throw 'Native build failed.'}
}

function Copy-DeskBuildTree([string]$Source, [string]$Destination, [string[]]$Options = @()) {
    & robocopy.exe $Source $Destination /E /XJ /R:1 /W:1 /NFL /NDL /NP /NJH /NJS @Options
    if ($LASTEXITCODE -gt 7) {throw "Copy failed from $Source to $Destination"}
    $global:LASTEXITCODE = 0
}


function Initialize-DeskCargoCache([string]$Stage) {
    $source = if ($env:CARGO_HOME) { $env:CARGO_HOME } else { Join-Path $HOME '.cargo' }
    $env:CARGO_HOME = "$Stage\cargo"
    $env:CARGO_TARGET_DIR = $null
    foreach ($part in 'index','cache') {
        if (Test-Path -LiteralPath "$source\registry\$part") {
            Copy-DeskBuildTree "$source\registry\$part" "$env:CARGO_HOME\registry\$part"
        }
    }
}
