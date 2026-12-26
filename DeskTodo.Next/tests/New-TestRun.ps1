# The test payload may contain multiple copies of a self-contained WinUI build.
# Fail before generating any data if the selected test drive is unavailable.
[CmdletBinding()]
param(
    [Parameter(Mandatory)][ValidateSet('probe','bench','zip-soak','files','lan','compile')][string]$Kind,
    [string]$Root = 'D:\DeskTodo-Tests'
)
$ErrorActionPreference = 'Stop'
if (![IO.Path]::IsPathFullyQualified($Root)) { throw 'Use an absolute test directory.' }
$base = [IO.Path]::GetFullPath($Root)
$volume = [IO.Path]::GetPathRoot($base)
if ($volume -ne 'D:\' -or $volume -eq [IO.Path]::GetPathRoot($env:SystemRoot) -or !(Test-Path -LiteralPath $volume)) {
    throw "Tests and build intermediates require drive D: $volume"
}
for ($parent = [IO.DirectoryInfo]::new($base); $parent; $parent = $parent.Parent) {
    if ($parent.Exists -and ($parent.Attributes -band [IO.FileAttributes]::ReparsePoint)) {
        throw "Test directory cannot be redirected: $parent"
    }
}
$null = [IO.Directory]::CreateDirectory($base)
$path = Join-Path $base "$Kind-$([guid]::NewGuid().ToString('N'))"
$run = New-Item -ItemType Directory -Path $path
[IO.File]::WriteAllText((Join-Path $run.FullName '.desktodo-temporary'), "$PID/$($run.Name)")
$run
