# Builds the web interface into web/dist, from where the server build takes it. Fetches
# Node.js into .tools on first use; it is only needed for building.
#
#   scripts\build-web.ps1          build
#   scripts\build-web.ps1 -Test    also build the server and test both in a browser (Edge)
param([switch]$Test)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot

function Invoke-Checked([string]$Program, [string[]]$Arguments) {
    & $Program @Arguments
    if ($LASTEXITCODE -ne 0) { throw "$Program failed with exit code $LASTEXITCODE" }
}

$node = & (Join-Path $PSScriptRoot 'get-node.ps1')
$env:Path = "$node;$env:Path;" + (Join-Path $env:USERPROFILE '.cargo\bin')

Push-Location (Join-Path $root 'web')
try {
    # No package needs its install scripts, and running them would trust every dependency.
    Invoke-Checked npm.cmd @('ci', '--ignore-scripts', '--no-audit', '--no-fund')
    Invoke-Checked npm.cmd @('run', 'build')
    if ($Test) {
        Push-Location (Join-Path $root 'server')
        try { Invoke-Checked cargo @('build', '--release') } finally { Pop-Location }
        Invoke-Checked npm.cmd @('test')
    }
} finally {
    Pop-Location
}
