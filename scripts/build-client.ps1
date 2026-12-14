# Builds and tests the client on Windows. Fetches vcpkg into .tools on first use.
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
if (-not (Test-Path (Join-Path $vcpkg 'vcpkg.exe'))) {
    if (-not (Test-Path $vcpkg)) {
        Invoke-Checked git @('clone', 'https://github.com/microsoft/vcpkg', $vcpkg)
    }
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

Push-Location (Join-Path $root 'client')
try {
    Invoke-Checked cmake @('--preset', 'windows')
    Invoke-Checked cmake @('--build', '--preset', 'windows')
    Invoke-Checked ctest @('--preset', 'windows')
} finally {
    Pop-Location
}
