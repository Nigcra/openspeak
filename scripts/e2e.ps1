# Runs two C++ clients against a real server on this machine, with and without encryption.
# Build both sides in release mode first. Does not need a sound card.
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot
$server = Join-Path $root 'server\target\release\openspeak-server.exe'
$client = Join-Path $root 'client\build\Release\openspeak-e2e.exe'
foreach ($program in $server, $client) {
    if (-not (Test-Path $program)) { throw "$program is missing, build it first" }
}
$temp = Join-Path ([IO.Path]::GetTempPath()) ('openspeak-e2e-' + [Guid]::NewGuid())
New-Item -ItemType Directory $temp | Out-Null
$failed = $false

function Test-Server([string]$Url, [string[]]$ClientArguments, [switch]$ExpectRefusal) {
    Write-Host "--- $Url $ClientArguments"
    $log = Join-Path $temp 'server.log'
    $arguments = @('--listen', '127.0.0.1:19870', '--media-port', '19871', '--password', 'e2e', '--no-database',
        '--file-port', '19872', '--relay-ports', '19880-19889')
    $process = Start-Process $server $arguments -PassThru -WindowStyle Hidden -RedirectStandardOutput $log
    try {
        Start-Sleep -Seconds 1
        # Without a database the server makes a new certificate at every start, and logs its key.
        $key = [regex]::Match((Get-Content -Raw $log), 'certificate key ([A-Za-z0-9_-]{43})').Groups[1].Value
        if (-not $key) { throw 'the server did not log the key of its certificate' }
        $arguments = @($ClientArguments | ForEach-Object { $_.Replace('{key}', $key) })
        & $client $Url 'e2e' @arguments | Out-Host
        if (($LASTEXITCODE -ne 0) -ne $ExpectRefusal.IsPresent) {
            $script:failed = $true
            Get-Content $log | Out-Host
        }
        if ($Url.StartsWith('ws:')) {
            (Invoke-WebRequest -UseBasicParsing 'http://127.0.0.1:19870/metrics').Content -split "`n" |
                Where-Object { $_ -and $_ -notlike '#*' } | Out-Host
        }
    } finally {
        Stop-Process -Id $process.Id
        $process.WaitForExit()
    }
}

try {
    # Unencrypted, which only this computer may do.
    Test-Server 'ws://127.0.0.1:19870/ws' @()
    # Encrypted with the certificate the server made for itself, whose key the client trusts.
    Test-Server 'wss://127.0.0.1:19870/ws' @('{key}')
    Write-Host '--- without trusting the key, or with another one, there is no connection'
    Test-Server 'wss://127.0.0.1:19870/ws' @() -ExpectRefusal
    Test-Server 'wss://127.0.0.1:19870/ws' @('AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA') -ExpectRefusal
} finally {
    Remove-Item -Recurse -Force $temp
}
# Explicitly, because the refused client above leaves its exit code behind, which
# GitHub Actions would report as a failure.
if ($failed) { exit 1 }
exit 0
