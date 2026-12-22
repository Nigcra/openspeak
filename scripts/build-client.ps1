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
if (($baseline | git -C $vcpkg cat-file --batch-check) -notlike '* commit *') {
    Invoke-Checked git @('-C', $vcpkg, 'fetch', '--quiet', '--depth', '1', 'https://github.com/microsoft/vcpkg', $baseline)
    Invoke-Checked git @('-C', $vcpkg, '-c', 'advice.detachedHead=false', 'checkout', '--quiet', '--detach', 'FETCH_HEAD')
}
if (-not (Test-Path (Join-Path $vcpkg 'vcpkg.exe'))) {
    Invoke-Checked (Join-Path $vcpkg 'bootstrap-vcpkg.bat') @('-disableMetrics')
}

$qt = Join-Path $root '.tools\qt'
# Looks for qsb.exe, so that an older installation without the shader tools is completed.
if (-not (Test-Path (Join-Path $qt '6.10.3\msvc2022_64\bin\qsb.exe'))) {
    $aqt = Join-Path $root '.tools\aqt'
    Invoke-Checked python @('-m', 'venv', $aqt)
    Invoke-Checked (Join-Path $aqt 'Scripts\python.exe') @('-m', 'pip', 'install', '--quiet', '--require-hashes',
        '-r', (Join-Path $PSScriptRoot 'build-client.requirements.txt'))
    Invoke-Checked (Join-Path $aqt 'Scripts\aqt.exe') @('install-qt', 'windows', 'desktop', '6.10.3',
        'win64_msvc2022_64', '-O', $qt, '-m', 'qtmultimedia', 'qtshadertools', '--archives', 'qtbase', 'qtmultimedia', 'qtshadertools', 'qtsvg', 'qttools', 'qttranslations', 'd3dcompiler_47',
        'qtdeclarative')  # Only for lupdate, which collects the texts to translate.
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
