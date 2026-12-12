[CmdletBinding()]
param(
    [ValidateSet('zh','ja','ko','fr','de','es')]
    [string[]]$Languages = @('zh','ja','ko','fr','de','es'),
    [switch]$ModelsOnly
)
$ErrorActionPreference = 'Stop'
$translationRoot = Join-Path $PSScriptRoot 'deps\translation'
$downloads = Join-Path $translationRoot 'downloads'
$runtime = Join-Path $translationRoot 'runtime'
New-Item -ItemType Directory -Force $downloads,$runtime | Out-Null
$provenance = @()
Add-Type -AssemblyName System.IO.Compression.FileSystem
function Fetch-TranslationFile($url, $path, $sha = '') {
    if (-not (Test-Path -LiteralPath $path)) {
        $partial = $path + '.' + [guid]::NewGuid() + '.part'
        try {
            Invoke-WebRequest -Uri $url -OutFile $partial -TimeoutSec 900
            $check = [IO.Compression.ZipFile]::OpenRead($partial)
            $check.Dispose()
            Move-Item -LiteralPath $partial -Destination $path
        } finally { if (Test-Path -LiteralPath $partial) { Remove-Item -LiteralPath $partial } }
    }
    $actual = (Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash.ToLowerInvariant()
    if ($sha -and $actual -ne $sha) { throw "SHA256 mismatch: $path" }
    return @{url=$url; sha256=$actual; file=[IO.Path]::GetFileName($path)}
}
if ($ModelsOnly) {
    if (!(Test-Path (Join-Path $runtime 'python.exe'))) { throw 'Install the runtime first by running without -ModelsOnly.' }
}
$manifest = Join-Path $translationRoot 'sources.json'
if (Test-Path $manifest) { $provenance = @(Get-Content -Raw $manifest | ConvertFrom-Json | ForEach-Object { $_ }) }
if (!$ModelsOnly) {
    $provenance += Fetch-TranslationFile 'https://www.python.org/ftp/python/3.11.9/python-3.11.9-embed-amd64.zip' (Join-Path $downloads 'python.zip')
    Expand-Archive -LiteralPath (Join-Path $downloads 'python.zip') -DestinationPath $runtime -Force
    $site = Join-Path $runtime 'Lib\site-packages'
    New-Item -ItemType Directory -Force $site | Out-Null
    foreach ($package in @(@('ctranslate2','4.6.0'),@('sentencepiece','0.2.0'),@('numpy','1.26.4'),@('PyYAML','6.0.2'),@('setuptools','70.3.0'))) {
        $metadata = Invoke-RestMethod ('https://pypi.org/pypi/' + $package[0] + '/' + $package[1] + '/json')
        $wheel = $metadata.urls | Where-Object { $_.filename -match 'cp311.*win_amd64.whl$|py3-none-any.whl$' } | Select-Object -First 1
        if (-not $wheel) { throw ('No pinned Windows wheel for ' + $package[0]) }
        $path = Join-Path $downloads $wheel.filename
        $provenance += Fetch-TranslationFile $wheel.url $path $wheel.digests.sha256
        [IO.Compression.ZipFile]::ExtractToDirectory($path, $site, $true)
    }
    Set-Content -LiteralPath (Join-Path $runtime 'python311._pth') -Encoding ascii -Value "python311.zip`n.`nLib\site-packages`nimport site"
}
$versions = @{'en-zh'='1_9';'zh-en'='1_9';'en-ja'='1_1';'ja-en'='1_1';'en-ko'='1_1';'ko-en'='1_1';'en-fr'='1_9';'fr-en'='1_9';'en-de'='1_3';'de-en'='1_3';'en-es'='1_0';'es-en'='1_0'}
foreach ($pair in ($Languages | ForEach-Object { "en-$_"; "$_-en" } | Sort-Object -Unique)) {
    $path = Join-Path $downloads ($pair + '.zip')
    $provenance += Fetch-TranslationFile ('https://argos-net.com/v1/translate-' + $pair.Replace('-','_') + '-' + $versions[$pair] + '.argosmodel') $path
    $destination = Join-Path $translationRoot ('models\' + $pair)
    New-Item -ItemType Directory -Force $destination | Out-Null
    $archive = [IO.Compression.ZipFile]::OpenRead($path)
    try {
        foreach ($entry in $archive.Entries) {
            if ($entry.FullName -notmatch '/model/|sentencepiece\.model$|metadata\.json$|LICENSE|README') { continue }
            if ($entry.FullName.EndsWith('/')) { continue }
            $target = [IO.Path]::GetFullPath((Join-Path $destination $entry.FullName))
            if (-not $target.StartsWith([IO.Path]::GetFullPath($destination) + [IO.Path]::DirectorySeparatorChar, [StringComparison]::OrdinalIgnoreCase)) { throw 'Invalid model archive member' }
            New-Item -ItemType Directory -Force ([IO.Path]::GetDirectoryName($target)) | Out-Null
            [IO.Compression.ZipFileExtensions]::ExtractToFile($entry, $target, $true)
        }
    } finally { $archive.Dispose() }
}
Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'src\Services\offline_translation_worker.py') -Destination (Join-Path $translationRoot 'offline_worker.py') -Force
$sources = @{}
foreach ($record in $provenance) { $sources[$record.file] = $record }
@($sources.Values | Sort-Object { $_.file }) | ConvertTo-Json -Depth 5 | Set-Content -LiteralPath $manifest -Encoding utf8
& (Join-Path $runtime 'python.exe') -I -c 'import ctranslate2, sentencepiece; print("Offline runtime ready", ctranslate2.__version__)'
if ($LASTEXITCODE -ne 0) { throw 'Offline runtime verification failed' }
Write-Output "Prepared English translation models for: $($Languages -join ', '). Build Release to deploy them."
