# Runs a private PostgreSQL for development on Windows. Nothing is installed: program and
# data stay in .tools/postgres, and only this machine can connect.
#
#   scripts\postgres.ps1 start    starts it and prints the URL (downloads it on first use)
#   scripts\postgres.ps1 stop
#   scripts\postgres.ps1 url      prints the URL only
param([ValidateSet('start', 'stop', 'url')][string]$Action = 'start')
$ErrorActionPreference = 'Stop'

$version = '18.6-2'
$sha256 = '41bb1496f60666d3745ae8a855753b877d14fa9e34667f266867635b790fc323'
$port = 54329
$folder = Join-Path (Split-Path $PSScriptRoot) '.tools\postgres'
$bin = Join-Path $folder 'pgsql\bin'
$data = Join-Path $folder 'data'
$passwordFile = Join-Path $folder 'password.txt'

# Started without redirection on purpose: the server would inherit the caller's pipes and
# keep whoever reads this script's output waiting.
function Invoke-Postgres([string]$Program, [string[]]$Arguments) {
    $process = Start-Process (Join-Path $bin "$Program.exe") $Arguments -PassThru -WindowStyle Hidden
    $null = $process.Handle  # Without this, ExitCode stays empty.
    $process.WaitForExit()
    return $process.ExitCode
}

function Assert-Success([int]$ExitCode, [string]$Program) {
    if ($ExitCode -ne 0) { throw "$Program failed with exit code $ExitCode, see $folder\server.log" }
}

if ($Action -eq 'start') {
    New-Item -ItemType Directory -Force $folder | Out-Null
    if (-not (Test-Path (Join-Path $bin 'postgres.exe'))) {
        $archive = Join-Path $folder 'postgres.zip'
        if (-not (Test-Path $archive)) {
            Write-Host "Downloading PostgreSQL $version (330 MB)"
            $ProgressPreference = 'SilentlyContinue'
            Invoke-WebRequest -UseBasicParsing -OutFile $archive `
                "https://get.enterprisedb.com/postgresql/postgresql-$version-windows-x64-binaries.zip"
        }
        if ((Get-FileHash $archive -Algorithm SHA256).Hash -ne $sha256) {
            throw "$archive is damaged or not the expected file, delete it and try again"
        }
        & "$env:SystemRoot\System32\tar.exe" -xf $archive -C $folder pgsql/bin pgsql/lib pgsql/share
        if ($LASTEXITCODE -ne 0) { throw 'cannot unpack PostgreSQL' }
        Remove-Item $archive
    }
    if (-not (Test-Path (Join-Path $data 'PG_VERSION'))) {
        $bytes = New-Object byte[] 24
        [Security.Cryptography.RandomNumberGenerator]::Create().GetBytes($bytes)
        [IO.File]::WriteAllText($passwordFile, [BitConverter]::ToString($bytes).Replace('-', '').ToLower())
        Assert-Success (Invoke-Postgres initdb @('-D', "`"$data`"", '-U', 'openspeak', '-E', 'UTF8',
                '--locale=C', '-A', 'scram-sha-256', "--pwfile=`"$passwordFile`"")) initdb
    }
    if ((Invoke-Postgres pg_ctl @('status', '-D', "`"$data`"")) -ne 0) {
        Assert-Success (Invoke-Postgres pg_ctl @('start', '-w', '-D', "`"$data`"", '-l',
                "`"$(Join-Path $folder 'server.log')`"", '-o', "`"-p $port -c listen_addresses=127.0.0.1`"")) pg_ctl
    }
}
if ($Action -eq 'stop') {
    if ((Invoke-Postgres pg_ctl @('status', '-D', "`"$data`"")) -eq 0) {
        Assert-Success (Invoke-Postgres pg_ctl @('stop', '-w', '-m', 'fast', '-D', "`"$data`"")) pg_ctl
    }
    return
}
"postgres://openspeak:$(Get-Content $passwordFile)@127.0.0.1:$port/postgres"
