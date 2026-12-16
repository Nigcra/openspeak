# Runs two C++ clients against a real server on this machine, with and without TLS.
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

function Test-Server([string]$Url, [string[]]$ServerArguments, [string[]]$ClientArguments, [switch]$ExpectRefusal) {
    Write-Host "--- $Url"
    $log = Join-Path $temp 'server.log'
    $arguments = @('--listen', '127.0.0.1:19870', '--media-port', '19871', '--password', 'e2e', '--no-database',
        '--file-port', '19872', '--relay-ports', '19880-19889') + $ServerArguments
    $process = Start-Process $server $arguments -PassThru -WindowStyle Hidden -RedirectStandardOutput $log
    try {
        Start-Sleep -Seconds 1
        & $client $Url 'e2e' @ClientArguments | Out-Host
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
    Test-Server 'ws://127.0.0.1:19870/ws' @() @()

    $openssl = Join-Path $env:ProgramFiles 'Git\usr\bin\openssl.exe'
    if (Test-Path $openssl) {
        $cert, $key = (Join-Path $temp 'cert.pem'), (Join-Path $temp 'key.pem')
        # openssl reports progress on stderr, which must not count as an error.
        $ErrorActionPreference = 'Continue'
        & $openssl req -x509 -newkey ec -pkeyopt ec_paramgen_curve:prime256v1 -nodes -days 2 `
            -subj '/CN=localhost' -addext 'subjectAltName=DNS:localhost' -keyout $key -out $cert 2>$null
        $ErrorActionPreference = 'Stop'
        if (-not (Test-Path $cert)) { throw 'could not create a test certificate' }
        Test-Server 'wss://localhost:19870/ws' @('--tls-cert', $cert, '--tls-key', $key) @($cert)
        Write-Host '--- the same certificate without trusting it must be refused'
        Test-Server 'wss://localhost:19870/ws' @('--tls-cert', $cert, '--tls-key', $key) @() -ExpectRefusal
    } else {
        Write-Host '--- TLS skipped: openssl from Git for Windows not found'
    }
} finally {
    Remove-Item -Recurse -Force $temp
}
# Explicitly, because the refused client above leaves its exit code behind, which
# GitHub Actions would report as a failure.
if ($failed) { exit 1 }
exit 0
