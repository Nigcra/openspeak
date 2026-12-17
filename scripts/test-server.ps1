# Runs all server tests. They use SQLite files of their own, so no database server is needed.
$ErrorActionPreference = 'Stop'
$env:Path += ';' + (Join-Path $env:USERPROFILE '.cargo\bin')
Push-Location (Join-Path (Split-Path $PSScriptRoot) 'server')
try {
    cargo test --workspace
    exit $LASTEXITCODE
} finally {
    Pop-Location
}
