# Isolated end-to-end transfer. No mDNS, no LAN bind, no real profile.
[CmdletBinding()]
param([string]$ReleaseDir = 'D:\DeskTodo-Tests\build\Release',
      [string]$TestRoot = 'D:\DeskTodo-Tests')
$ErrorActionPreference = 'Stop'
$worker = (Resolve-Path "$ReleaseDir\Widgets\RustyFiles\desk-network.exe").Path
$qa = (& "$PSScriptRoot\New-TestRun.ps1" -Kind lan -Root $TestRoot).FullName
try {
$encoding = [Text.UTF8Encoding]::new($false)
function Start-LocalPeer {
    $start = [Diagnostics.ProcessStartInfo]::new($worker)
    $start.WorkingDirectory = $qa
    $start.Environment['TMP'] = $start.Environment['TEMP'] = $qa
    $start.UseShellExecute = $false
    $start.CreateNoWindow = $true
    $start.RedirectStandardInput = $true
    $start.RedirectStandardOutput = $true
    $start.RedirectStandardError = $true
    $start.StandardInputEncoding = $start.StandardOutputEncoding = $start.StandardErrorEncoding = $encoding
    [Diagnostics.Process]::Start($start)
}
function Send-LocalRequest($Peer, [string[]]$Request) {
    $Peer.StandardInput.WriteLine((ConvertTo-Json -InputObject $Request -Compress))
}
function Read-LocalReply($Peer, $Kind) {
    for ($i = 0; $i -lt 100; $i++) {
        $line = $Peer.StandardOutput.ReadLineAsync().WaitAsync([TimeSpan]::FromSeconds(25)).GetAwaiter().GetResult()
        if (!$line) { throw $Peer.StandardError.ReadToEnd() }
        $event = ConvertFrom-Json $line -NoEnumerate
        if ($event[0] -eq $Kind) { return ,$event }
        if ($event[0] -eq 'error' -or ($event[0] -eq 'finished' -and !$event[2])) { throw $line }
    }
    throw "No event $Kind"
}
$one = Start-LocalPeer
$two = Start-LocalPeer
try {
    $out = [IO.Directory]::CreateDirectory("$qa\inbox").FullName
    Send-LocalRequest $one @('start',"$qa\first",$out,'loopback')
    Send-LocalRequest $two @('start',"$qa\second",$out,'loopback')
    $a = Read-LocalReply $one 'ready'
    $b = Read-LocalReply $two 'ready'
    if (!$a[1] -or !$b[1] -or $a[2] -eq $b[2]) {throw "Invalid peer identities"}
    Write-Host 'PASS distinct loopback Ferry devices'
    $src = "$qa\测试.txt"
    [IO.File]::WriteAllText($src, ('DeskTodo' * 20000))
    Send-LocalRequest $one @('address',"127.0.0.1:$($b[1])",$src)
    $offer = Read-LocalReply $two 'offer'
    if ($offer[3] -ne 1 -or $offer[5] -ne '测试.txt' -or (Test-Path "$out\测试.txt")) { throw "Offer mismatch" }
    Write-Host 'PASS consent required before writing'
    Send-LocalRequest $two @('accept',"$($offer[1])",$out)
    $done = Read-LocalReply $one 'finished'
    $received = Read-LocalReply $two 'finished'
    if (!$done[2] -or !$received[2]) { throw "Send or receive failed: $done $received" }
    if ((Get-FileHash $src).Hash -ne (Get-FileHash "$out\测试.txt").Hash) {throw "Transfer mismatch"}
    Write-Host 'PASS Ferry receive and SHA-256 comparison'
    Send-LocalRequest $one @('address',"127.0.0.1:$($b[1])",$src)
    $offer = Read-LocalReply $two 'offer'
    Send-LocalRequest $two @('reject',"$($offer[1])")
    $cancelled = Read-LocalReply $one 'finished'
    if ($cancelled[2] -or (Get-ChildItem $out -File).Count -ne 1) {throw "Rejection failed"}
    Write-Host 'PASS rejected offer leaves inbox unchanged'
} finally {
    foreach ($peer in $one,$two) {
        $peer.StandardInput.Close()
        if (!$peer.WaitForExit(8000)) { throw 'network helper did not exit' }
        $peer.Dispose()
    }
}
Write-Host 'PASS both helpers exited on close'
} finally {
    & "$PSScriptRoot\Remove-TestRun.ps1" -Path $qa -Root $TestRoot
}
