# Builds the installer of the Windows client into client\build\installer, from the client
# that scripts\build-client.ps1 built. Fetches Inno Setup into .tools on first use.
#
# With OPENSPEAK_SIGN set, the program, the installer and the uninstaller are signed. It holds
# the command for one file, which is written as $f, for example:
#   signtool sign /fd sha256 /tr http://timestamp.acs.microsoft.com /td sha256 /a $f
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot
$build = Join-Path $root 'client\build'
$program = Join-Path $build 'Release\openspeak.exe'
if (-not (Test-Path $program)) { throw "$program is missing, run scripts\build-client.ps1 first" }

function Invoke-Checked([string]$Program, [string[]]$Arguments) {
    & $Program @Arguments
    if ($LASTEXITCODE -ne 0) { throw "$Program failed with exit code $LASTEXITCODE" }
}

$cmake = Get-Content -Raw (Join-Path $root 'client\CMakeLists.txt')
$version = [regex]::Match($cmake, 'project\(openspeak-client VERSION ([0-9]+\.[0-9]+\.[0-9]+)').Groups[1].Value
if (-not $version) { throw 'no version in client\CMakeLists.txt' }
if ($env:GITHUB_REF_TYPE -eq 'tag' -and $env:GITHUB_REF_NAME -ne "v$version") {
    throw "the tag $env:GITHUB_REF_NAME does not match version $version in client\CMakeLists.txt"
}

# Inno Setup, the same version everywhere.
$innoVersion = '6.7.4'
$innoHash = 'A549929319F9120716677C685535CA4671E4B937B5FDC87E2585F32D8EB30E8C'
$inno = Join-Path $root '.tools\innosetup'
$iscc = Join-Path $inno 'ISCC.exe'
if (-not (Test-Path $iscc)) {
    $download = Join-Path ([IO.Path]::GetTempPath()) "innosetup-$innoVersion.exe"
    $tag = 'is-' + $innoVersion.Replace('.', '_')
    Invoke-WebRequest -UseBasicParsing -OutFile $download `
        "https://github.com/jrsoftware/issrc/releases/download/$tag/innosetup-$innoVersion.exe"
    if ((Get-FileHash -Algorithm SHA256 $download).Hash -ne $innoHash) { throw "$download is not the expected Inno Setup" }
    $setup = Start-Process $download -Wait -PassThru -ArgumentList '/VERYSILENT', '/SUPPRESSMSGBOXES', '/NORESTART',
        '/CURRENTUSER', '/PORTABLE=1', '/NOICONS', "/DIR=`"$inno`""
    if ($setup.ExitCode -ne 0 -or -not (Test-Path $iscc)) { throw "Inno Setup could not be installed" }
    Remove-Item $download
}

# Everything to install, in one folder.
$files = Join-Path $build 'installer\files'
if (Test-Path $files) { Remove-Item -Recurse -Force $files }
New-Item -ItemType Directory $files | Out-Null
Copy-Item $program $files
$qt = Join-Path $root '.tools\qt\6.12.1\msvc2022_64'
Invoke-Checked (Join-Path $qt 'bin\windeployqt.exe') @('--no-compiler-runtime', '--no-opengl-sw',
    '--no-system-d3d-compiler', '--no-system-dxc-compiler', '--translations', 'de,en', '--verbose', '0',
    (Join-Path $files 'openspeak.exe'))
# Part of Windows, which windeployqt takes for a library of Qt.
Remove-Item (Join-Path $files 'icuuc.dll') -ErrorAction SilentlyContinue

# The C++ runtime goes next to the program, which Microsoft allows, so that nothing else has
# to be installed.
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
$vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
$runtime = Get-ChildItem (Join-Path $vs 'VC\Redist\MSVC') -Directory | Where-Object Name -Match '^\d' |
    Sort-Object { [version]$_.Name } | Select-Object -Last 1 |
    ForEach-Object { Get-ChildItem (Join-Path $_.FullName 'x64') -Directory -Filter 'Microsoft.VC*.CRT' } |
    Select-Object -First 1
if (-not $runtime) { throw 'the C++ runtime of Visual Studio was not found' }
Copy-Item (Join-Path $runtime.FullName '*.dll') $files

# Licenses: OpenSpeak's own, and those of the libraries inside.
Copy-Item (Join-Path $root 'LICENSE') (Join-Path $files 'LICENSE.txt')
$licenses = Join-Path $files 'licenses'
New-Item -ItemType Directory $licenses | Out-Null
Copy-Item (Join-Path $root 'client\installer\licenses\*') $licenses
$triplet = (Select-String -Path (Join-Path $build 'CMakeCache.txt') -Pattern '^VCPKG_TARGET_TRIPLET:[A-Z]*=(.*)$').Matches[0].Groups[1].Value
foreach ($copyright in Get-ChildItem (Join-Path $build "vcpkg_installed\$triplet\share\*\copyright")) {
    $package = $copyright.Directory.Name
    if ($package -ne 'doctest') { Copy-Item $copyright.FullName (Join-Path $licenses "$package.txt") }
}
Set-Content -Encoding ascii (Join-Path $licenses 'Qt.txt') @"
OpenSpeak uses the Qt libraries 6.12.1 (Qt6*.dll and the plugins in the folders next to them)
under the GNU Lesser General Public License version 3, see LGPL-3.0.txt and GPL-3.0.txt.
You may replace them with your own build of the same version. The source code of Qt is at
https://download.qt.io/official_releases/qt/6.12/6.12.1/single/
"@
# Comes with Qt Multimedia, for webcams.
$ffmpeg = '9.0.2'
$content = [Text.Encoding]::ASCII.GetString([IO.File]::ReadAllBytes((Join-Path $files 'avutil-61.dll')))
if (-not $content.Contains("FFmpeg-n$ffmpeg")) { throw "Qt brings another FFmpeg than ${ffmpeg}: correct the version here" }
Set-Content -Encoding ascii (Join-Path $licenses 'FFmpeg.txt') @"
OpenSpeak uses libraries of the FFmpeg project (https://ffmpeg.org), version $ffmpeg, as they come
with Qt: avcodec-63.dll, avformat-63.dll, avutil-61.dll, swresample-7.dll and swscale-10.dll.
They are under the GNU Lesser General Public License version 2.1 or later, here version 3, see
LGPL-3.0.txt and GPL-3.0.txt. You may replace them with your own build of the same version. The
source code is at https://ffmpeg.org/releases/ffmpeg-$ffmpeg.tar.xz
"@

$arguments = @('/Q', "/DVersion=$version", "/DSource=$files", "/DRoot=$root", "/O$(Join-Path $build 'installer')")
if ($env:OPENSPEAK_SIGN) {
    $arguments += @('/DSign', "/Sopenspeak=$env:OPENSPEAK_SIGN")
}
Invoke-Checked $iscc ($arguments + (Join-Path $root 'client\installer\openspeak.iss'))
Write-Host (Join-Path $build "installer\OpenSpeak-Setup-$version.exe")
