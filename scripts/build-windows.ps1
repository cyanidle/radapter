<#
.SYNOPSIS
Builds radapter on Windows with MSVC + conan + Ninja.

.DESCRIPTION
Runs conan install (builds Qt/LuaJIT from source when the cache lacks them),
configures and builds through the generated conan preset, copies the conan
runtime DLLs next to radapter.exe (scripts/conan_deploy.py) and runs the tests.

.EXAMPLE
./scripts/build-windows.ps1
./scripts/build-windows.ps1 -NoGui -NoTests
./scripts/build-windows.ps1 -Pack

.PARAMETER DepsOnly
Build the conan dependencies and generate the toolchain, then stop.

.PARAMETER ConanStorage
Folder for the conan package cache. MSVC cannot open an include path longer
than 259 characters and the Qt build's moc includes reach 235 characters below
it, so the default %USERPROFILE%\.conan2\p is too long on most machines; a short
%USERPROFILE%\cc is then used instead and passed as core.cache:storage_path.
#>
[CmdletBinding()]
param(
    [ValidateSet('Release', 'Debug')]
    [string]$BuildType = 'Release',
    [switch]$NoGui,
    [string]$ConanStorage = '',
    [switch]$Fresh,
    [switch]$NoTests,
    [switch]$Pack,
    [switch]$DepsOnly
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
Set-Location $root

$buildDir = Join-Path $root "build/$BuildType"
$preset = "conan-$($BuildType.ToLower())"

$conanHome = if ($env:CONAN_HOME) { $env:CONAN_HOME } else { Join-Path $env:USERPROFILE '.conan2' }
if (-not (Test-Path (Join-Path $conanHome 'profiles/default'))) {
    & conan profile detect
    if ($LASTEXITCODE -ne 0) { throw "conan profile detect failed ($LASTEXITCODE)" }
}
$defaultStorage = Join-Path $conanHome 'p'
if (-not $ConanStorage) {
    if ($defaultStorage.Length -le 24) {
        $ConanStorage = $defaultStorage
    } else {
        $ConanStorage = Join-Path $env:USERPROFILE 'cc'
        Write-Host "conan cache $defaultStorage is too long for MSVC, using $ConanStorage"
    }
}

$conanArgs = @(
    'install', '.',
    '-s', "build_type=$BuildType",
    '-s', 'compiler.cppstd=17',
    '-o', "&:gui=$(if ($NoGui) { 'False' } else { 'True' })",
    '-o', '&:pq=False',
    '-c', '&:tools.cmake.cmaketoolchain:generator=Ninja',
    '--build=missing',
    '-d', 'scripts/conan_deploy',
    '--deployer-folder', (Join-Path $buildDir 'bin')
)
if ($ConanStorage -ne $defaultStorage) {
    $conanArgs += @('-cc', "core.cache:storage_path=$ConanStorage")
}

& conan @conanArgs
if ($LASTEXITCODE -ne 0) { throw "conan install failed ($LASTEXITCODE)" }
if ($DepsOnly) {
    return
}

$conanbuild = Join-Path $buildDir 'generators/conanbuild.bat'
$envDump = & cmd /c "`"$conanbuild`" >nul && set"
if ($LASTEXITCODE -ne 0) { throw "cannot load the VS environment from $conanbuild" }
foreach ($line in $envDump) {
    if ($line -match '^([^=]+)=(.*)$') {
        Set-Item -Path "Env:$($Matches[1])" -Value $Matches[2]
    }
}

$configureArgs = @('--preset', $preset)
if ($Fresh) { $configureArgs += '--fresh' }
cmake @configureArgs
if ($LASTEXITCODE -ne 0) { throw "cmake configure failed ($LASTEXITCODE)" }
cmake --build --preset $preset
if ($LASTEXITCODE -ne 0) { throw "cmake build failed ($LASTEXITCODE)" }

if (-not $NoTests) {
    ctest --preset $preset --output-on-failure
    if ($LASTEXITCODE -ne 0) { throw "ctest failed ($LASTEXITCODE)" }
}

if ($Pack) {
    Push-Location $buildDir
    try {
        cpack
        if ($LASTEXITCODE -ne 0) { throw "cpack failed ($LASTEXITCODE)" }
    } finally {
        Pop-Location
    }
}

Write-Host "Built $(Join-Path $buildDir 'bin/radapter.exe')"
