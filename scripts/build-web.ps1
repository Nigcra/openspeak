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

$version = 'v26.15.0'
$name = "node-$version-win-x64"
$node = Join-Path $root ".tools\$name"
if (-not (Test-Path (Join-Path $node 'npm.cmd'))) {
    Write-Host "Downloading Node.js $version"
    $ProgressPreference = 'SilentlyContinue'
    $archive = Join-Path $root ".tools\$name.zip"
    New-Item -ItemType Directory -Force (Join-Path $root '.tools') | Out-Null
    Invoke-WebRequest -UseBasicParsing -OutFile $archive "https://nodejs.org/dist/$version/$name.zip"
    $sha256 = '879421a4c4fc4c77a55c8e12ac1e1dadb3c4d4a52292d89d86a853468ba97f53'
    if ((Get-FileHash $archive -Algorithm SHA256).Hash -ne $sha256) {
        Remove-Item $archive
        throw 'the Node.js download is damaged or not the expected file, try again'
    }
    $unpacked = Join-Path $root ".tools\$name.unpacked"
    if (Test-Path $unpacked) { Remove-Item -Recurse -Force $unpacked }
    New-Item -ItemType Directory $unpacked | Out-Null
    Invoke-Checked "$env:SystemRoot\System32\tar.exe" @('-xf', $archive, '-C', $unpacked)
    # Only now, so that an interrupted run leaves nothing that looks complete.
    if (Test-Path $node) { Remove-Item -Recurse -Force $node }
    Move-Item (Join-Path $unpacked $name) $node
    Remove-Item -Recurse -Force $unpacked, $archive
}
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
