[CmdletBinding()]
param(
    [ValidateSet('Release', 'Debug')][string]$Configuration = 'Release',
    [switch]$SkipBuild,
    [string]$BuildDirectory = 'D:\DeskTodo-Tests\build'
)

$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $MyInvocation.MyCommand.Path
. (Join-Path $root 'scripts\BuildTools.ps1')
$cmake = Get-DeskTodoCMake
$targets = @('DeskTodoNativeSmoke', 'DeskTodoAsyncFileMoveSmoke', 'DeskTodoFenceRendererSmoke',
    'DeskTodoLogicalFenceSmoke', 'DeskTodoIconCacheSmoke', 'DeskTodoOleFileMoveSmoke',
    'DeskTodoOcrSmoke', 'DeskTodoOcrResultSmoke', 'DeskTodoTranslationSmoke',
    'DeskTodoTranslationWindowSmoke', 'DeskTodoOverlaySmoke', 'DeskTodoScreenshotOcrSmoke', 'DeskTodoLanTransferSmoke',
    'DeskTodoBlackHoleSmoke', 'DeskTodoWidgetSmoke', 'DeskTodoBlackHoleRenderSmoke')
$original = Resolve-DeskBuildOutput $BuildDirectory
Invoke-DeskBuild {
    param($stage)
    $buildPath = "$stage\native"
    Invoke-DeskNativeBuild "$root\DeskTodo.Next" $buildPath $Configuration $targets -ConfigureOnly:$SkipBuild
    if ($SkipBuild) {
        Copy-DeskBuildTree "$original\$Configuration" "$buildPath\$Configuration" @('/XD','Widgets')
    }
    $ctest = Join-Path (Split-Path -Parent $cmake) 'ctest.exe'
    & $ctest --test-dir $buildPath -C $Configuration --output-on-failure --no-tests=error
    if ($LASTEXITCODE) {throw "Native tests failed ($LASTEXITCODE)"}
}
