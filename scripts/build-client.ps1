# Builds and tests the client on Windows. Fetches vcpkg and Qt into .tools on first use.
#
# With OPENSPEAK_TRIPLET=x64-windows-static-md-release, dependencies are built without their
# debug variant, which takes half the time.
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot

function Invoke-Checked([string]$Program, [string[]]$Arguments) {
    & $Program @Arguments
    if ($LASTEXITCODE -ne 0) { throw "$Program failed with exit code $LASTEXITCODE" }
}

# Tools installed by winget may not be on the PATH of terminals that were already open.
$env:Path += ';' + [Environment]::GetEnvironmentVariable('Path', 'Machine') +
    ';' + [Environment]::GetEnvironmentVariable('Path', 'User')

$vcpkg = Join-Path $root '.tools\vcpkg'
if (-not (Test-Path (Join-Path $vcpkg '.git'))) { Invoke-Checked git @('init', '--quiet', $vcpkg) }
# One commit instead of the whole history: the one vcpkg.json asks for.
$baseline = (Get-Content -Raw (Join-Path $root 'client\vcpkg.json') | ConvertFrom-Json).'builtin-baseline'
# HEAD only changes once everything is checked out, so an interrupted run is noticed.
if ((git -C $vcpkg rev-parse --verify --quiet HEAD) -ne $baseline) {
    Invoke-Checked git @('-C', $vcpkg, 'fetch', '--quiet', '--depth', '1', 'https://github.com/microsoft/vcpkg', $baseline)
    Invoke-Checked git @('-C', $vcpkg, '-c', 'advice.detachedHead=false', 'checkout', '--quiet', '--force', '--detach', 'FETCH_HEAD')
    # Every version of vcpkg wants its own program.
    Remove-Item -Force -ErrorAction SilentlyContinue (Join-Path $vcpkg 'vcpkg.exe')
}
if (-not (Test-Path (Join-Path $vcpkg 'vcpkg.exe'))) {
    Invoke-Checked (Join-Path $vcpkg 'bootstrap-vcpkg.bat') @('-disableMetrics')
}

$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
$vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vs) { throw 'Visual Studio Build Tools with the C++ workload are required' }
# Take over the compiler environment. vcvars64 expects vswhere on the PATH.
$env:Path += ';' + (Split-Path $vswhere)
cmd /c "`"$vs\VC\Auxiliary\Build\vcvars64.bat`" >nul && set" | ForEach-Object {
    $name, $value = $_ -split '=', 2
    if ($name -and $value) { Set-Item -LiteralPath "env:$name" -Value $value }
}
$env:VCPKG_ROOT = $vcpkg

Invoke-Checked python @((Join-Path $PSScriptRoot 'get-qt.py'), 'windows')

Push-Location (Join-Path $root 'client')
try {
    $options = @('--preset', 'windows')
    if ($env:OPENSPEAK_TRIPLET) { $options += "-DVCPKG_TARGET_TRIPLET=$env:OPENSPEAK_TRIPLET" }
    Invoke-Checked cmake $options
    Invoke-Checked cmake @('--build', '--preset', 'windows')
    Invoke-Checked ctest @('--preset', 'windows')
} finally {
    Pop-Location
}
