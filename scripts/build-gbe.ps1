# gbe_fork's steam_api.dll (32-bit) and steam_api64.dll (64-bit) for the Library's "Start without Steam"
# (v01.23). gbe_fork (https://github.com/Detanup01/gbe_fork, LGPL-3.0) answers a game's Steam calls
# itself, so a Steam game the user owns and installed through Steam can start without the Steam client.
#
# Built here on the PC with Visual Studio's MSVC: gbe_fork's own documentation says a MinGW build
# doesn't work (MinGW's C++ ABI differs from MSVC's, and the Steam interfaces are C++ vtables).
# Needs Visual Studio 2026 (or its Build Tools) with the C++ workload, x86 and x64. Nothing built is
# committed: package.sh takes the DLLs from deps/gbe-out.
#
#   powershell -ExecutionPolicy Bypass -File scripts\build-gbe.ps1
#
# Fetches the pinned tag (shallow) with only the Windows dependency submodules (gbe_fork keeps them on
# orphan branches of its own repository), builds the dependencies once (deps\gbe_fork\build\deps), then
# the "regular" steam_api (no overlay, no hooks) for x86 and x64, release.
#
# The build folder's path must have no spaces (gbe_fork's dependency script runs 7-Zip and CMake on it
# unquoted): by default \wineps4-build\gbe_fork on the repository's drive.
param(
    [string]$Dir = (Join-Path (Split-Path -Qualifier $PSScriptRoot) '\wineps4-build\gbe_fork'),
    [string]$Out = (Join-Path $PSScriptRoot '..\deps\gbe-out'),
    [int]$Jobs = 4
)
$ErrorActionPreference = 'Stop'
if ($Dir.Contains(' ')) { throw "the build folder's path has a space ($Dir): give -Dir one without" }
$Tag = 'release-2026_09_27'
$Commit = '7103add7ca6ef3ef8353279219880068f2494fc8'

function Invoke-Step([string]$What, [scriptblock]$Block) {
    Write-Host "== $What"
    & $Block
    if ($LASTEXITCODE -ne 0) { throw "$What failed ($LASTEXITCODE)" }
}

if (-not (Test-Path (Join-Path $Dir '.git'))) {
    Invoke-Step "clone gbe_fork $Tag" { git -c advice.detachedHead=false clone --depth 1 --branch $Tag https://github.com/Detanup01/gbe_fork.git $Dir }
}
Push-Location $Dir
try {
    $head = (git rev-parse HEAD).Trim()
    if ($head -ne $Commit) { throw "deps\gbe_fork is at $head, not $Tag ($Commit)" }
    Invoke-Step 'Windows dependency submodules' {
        git submodule update --init --depth 1 third-party/common/win third-party/deps/common third-party/deps/win
    }
    $premake = 'third-party\common\win\premake\premake5.exe'

    # the dependencies (zlib, curl, mbedtls, protobuf, opus, portaudio, SDL, libssq...): once
    if (-not (Test-Path 'build\deps\win\vs2026\.done')) {
        $env:CMAKE_GENERATOR = 'Visual Studio 18 2026'
        Invoke-Step 'dependencies (x86, x64)' {
            & $premake --file=premake5-deps.lua --64-build --32-build --all-ext --all-build "--j=$Jobs" --verbose --clean --os=windows vs2026
        }
        New-Item -ItemType File 'build\deps\win\vs2026\.done' -Force | Out-Null
    }

    # the solution (protobuf's generated sources too), then steam_api for both
    Invoke-Step 'project files' { & $premake --file=premake5.lua --genproto --winrsrc --os=windows vs2026 }
    $vs = (& 'third-party\common\win\vswhere\vswhere.exe' -prerelease -latest -nocolor -nologo -property installationPath).Trim()
    $msbuild = Join-Path $vs 'MSBuild\Current\Bin\MSBuild.exe'
    if (-not (Test-Path $msbuild)) { throw "MSBuild not found under $vs" }
    foreach ($platform in 'Win32', 'x64') {
        Invoke-Step "steam_api ($platform)" {
            & $msbuild /nologo -m:1 "-p:CL_MPCount=$Jobs" -v:m "/p:Configuration=release,Platform=$platform" /target:api_regular 'build\project\vs2026\win\gbe.slnx'
        }
    }

    $built = 'build\win\vs2026\release\regular'
    New-Item -ItemType Directory (Join-Path $Out 'x32'), (Join-Path $Out 'x64') -Force | Out-Null
    Copy-Item (Join-Path $built 'x86\steam_api.dll') (Join-Path $Out 'x32\steam_api.dll') -Force
    Copy-Item (Join-Path $built 'x64\steam_api64.dll') (Join-Path $Out 'x64\steam_api64.dll') -Force
    Copy-Item 'LICENSE' (Join-Path $Out 'LICENSE.txt') -Force
    "gbe_fork $Tag ($Commit), https://github.com/Detanup01/gbe_fork (LGPL-3.0): its regular steam_api, release, built with MSVC by WinePS4's scripts/build-gbe.ps1; source at that tag, unchanged." |
        Set-Content -Encoding ascii (Join-Path $Out 'README.txt')
    Get-ChildItem $Out -Recurse -File | Format-Table FullName, Length
} finally {
    Pop-Location
}
