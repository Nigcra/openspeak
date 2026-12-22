# Builds and tests the plugin for the Stream Deck, and packs it into
# streamdeck\dist\OpenSpeak-StreamDeck-<version>.streamDeckPlugin. Needs no Stream Deck.
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot

function Invoke-Checked([string]$Program, [string[]]$Arguments) {
    & $Program @Arguments
    if ($LASTEXITCODE -ne 0) { throw "$Program failed with exit code $LASTEXITCODE" }
}

$node = & (Join-Path $PSScriptRoot 'get-node.ps1')
$env:Path = "$node;$env:Path"

Push-Location (Join-Path $root 'streamdeck')
try {
    # No package needs its install scripts, and running them would trust every dependency.
    Invoke-Checked npm.cmd @('ci', '--ignore-scripts', '--no-audit', '--no-fund')
    foreach ($step in 'build', 'test', 'validate', 'pack') { Invoke-Checked npm.cmd @('run', $step) }
    $id = 'io.github.bonkersger.openspeak'
    $version = (Get-Content -Raw "$id.sdPlugin\manifest.json" | ConvertFrom-Json).Version
    Move-Item -Force "dist\$id.streamDeckPlugin" "dist\OpenSpeak-StreamDeck-$version.streamDeckPlugin"
} finally {
    Pop-Location
}
