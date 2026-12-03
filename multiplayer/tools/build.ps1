param(
    [ValidateSet("Release", "RelWithDebInfo", "Debug")]
    [string]$Config = "RelWithDebInfo",
    [switch]$SkipTests
)

$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
$buildDir = Join-Path $root "build"

$vcvars = "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvarsamd64_x86.bat"
$cmake  = "C:\Program Files\Microsoft Visual Studio\18\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe"
$ninja  = "C:\Program Files\Microsoft Visual Studio\18\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja\ninja.exe"

if (-not (Test-Path $vcvars)) { throw "vcvarsamd64_x86.bat not found: $vcvars" }
if (-not (Test-Path $cmake))  { throw "cmake.exe not found: $cmake" }
if (-not (Test-Path $ninja))  { throw "ninja.exe not found: $ninja" }

$cmd = "`"$vcvars`" >nul && `"$cmake`" -S `"$root`" -B `"$buildDir`" -G Ninja -DCMAKE_BUILD_TYPE=$Config -DCMAKE_MAKE_PROGRAM=`"$ninja`" && `"$cmake`" --build `"$buildDir`""
Write-Host "Building spore-multiplayer ($Config, x86)..."
cmd /c $cmd
if ($LASTEXITCODE -ne 0) {
    throw "Build failed with exit code $LASTEXITCODE"
}

if (-not $SkipTests) {
    $testExe = Join-Path $buildDir "net_selftest.exe"
    Write-Host "Running $testExe..."
    & $testExe
    if ($LASTEXITCODE -ne 0) {
        throw "net_selftest.exe failed with exit code $LASTEXITCODE"
    }
}

Write-Host "Build OK: $buildDir"
