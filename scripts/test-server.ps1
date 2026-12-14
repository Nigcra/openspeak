# Runs all server tests, including those that need PostgreSQL. Starts the private database
# of scripts/postgres.ps1 and leaves it running.
$ErrorActionPreference = 'Stop'
$env:Path += ';' + (Join-Path $env:USERPROFILE '.cargo\bin')
$env:OPENSPEAK_TEST_DATABASE_URL = & (Join-Path $PSScriptRoot 'postgres.ps1') start
Push-Location (Join-Path (Split-Path $PSScriptRoot) 'server')
try {
    cargo test --workspace
    exit $LASTEXITCODE
} finally {
    Pop-Location
}
