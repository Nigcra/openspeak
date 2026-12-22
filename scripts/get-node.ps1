# Fetches Node.js into .tools on first use and gives back its folder. Only needed for building.
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot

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
    & "$env:SystemRoot\System32\tar.exe" -xf $archive -C $unpacked
    if ($LASTEXITCODE -ne 0) { throw "tar failed with exit code $LASTEXITCODE" }
    # Only now, so that an interrupted run leaves nothing that looks complete.
    if (Test-Path $node) { Remove-Item -Recurse -Force $node }
    Move-Item (Join-Path $unpacked $name) $node
    Remove-Item -Recurse -Force $unpacked, $archive
}
$node
