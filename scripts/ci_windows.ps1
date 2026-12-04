<#
.SYNOPSIS
  Windows CI entry point: configure, build, CTest, selftest and smoke tests.

.DESCRIPTION
  Requires VCPKG_ROOT (or VCPKG_INSTALLATION_ROOT) and the dependencies:
  curl, nlohmann-json, libpng, libjpeg-turbo for triplet x64-windows.
#>
param(
  [string]$BuildDir = "build-win",
  [string]$Triplet = "x64-windows",
  [switch]$SkipSmoke
)

$ErrorActionPreference = "Stop"
$root = Split-Path -Parent (Split-Path -Parent $MyInvocation.MyCommand.Path)
Push-Location $root
try {
  if (-not $env:VCPKG_ROOT) {
    if ($env:VCPKG_INSTALLATION_ROOT) {
      $env:VCPKG_ROOT = $env:VCPKG_INSTALLATION_ROOT
    } else {
      throw "VCPKG_ROOT is not set."
    }
  }
  $vcpkg = Join-Path $env:VCPKG_ROOT "vcpkg.exe"
  if (-not (Test-Path $vcpkg)) {
    throw "Cannot find $vcpkg"
  }

  & $vcpkg install curl nlohmann-json libpng libjpeg-turbo --triplet $Triplet
  if ($LASTEXITCODE -ne 0) { throw "vcpkg install failed" }

  $buildPath = if ([System.IO.Path]::IsPathRooted($BuildDir)) { $BuildDir } else { Join-Path $root $BuildDir }
  cmake -S . -B $buildPath `
    -G "Visual Studio 17 2022" -A x64 `
    -DCMAKE_TOOLCHAIN_FILE="$env:VCPKG_ROOT/scripts/buildsystems/vcpkg.cmake" `
    -DVCPKG_TARGET_TRIPLET=$Triplet `
    -DPICPP_STD=26 `
    -DPICPP_GITHUB_MIRROR=
  if ($LASTEXITCODE -ne 0) { throw "cmake configure failed" }

  cmake --build $buildPath --config RelWithDebInfo -- -m
  if ($LASTEXITCODE -ne 0) { throw "cmake build failed" }

  ctest --test-dir $buildPath -C RelWithDebInfo --output-on-failure
  if ($LASTEXITCODE -ne 0) { throw "ctest failed" }

  $exe = Join-Path $buildPath "RelWithDebInfo\pith.exe"
  & $exe --selftest
  if ($LASTEXITCODE -ne 0) { throw "selftest failed" }

  if (-not $SkipSmoke) {
    $python = if ($env:PYTHON) { $env:PYTHON } else { "python" }
    & $python scripts/smoke_cli.py --pith $exe
    if ($LASTEXITCODE -ne 0) { throw "CLI smoke failed" }

    & $python scripts/smoke_rpc.py --pith $exe
    if ($LASTEXITCODE -ne 0) { throw "RPC smoke failed" }

    $pywinpty = & $python -c "import winpty; print('ok')" 2>$null
    if ($pywinpty -eq "ok") {
      & $python scripts/smoke_tui_windows.py --pith $exe
      if ($LASTEXITCODE -ne 0) { throw "TUI fullscreen smoke failed" }
      & $python scripts/smoke_tui_windows.py --pith $exe --tui-mode regular
      if ($LASTEXITCODE -ne 0) { throw "TUI regular smoke failed" }
      & $python scripts/smoke_tui_windows.py --pith $exe --shell-only
      if ($LASTEXITCODE -ne 0) { throw "TUI shell smoke failed" }
    } else {
      Write-Host "SKIP: pywinpty not installed; TUI ConPTY smoke skipped"
    }
  }

  Write-Host "Windows CI passed"
} finally {
  Pop-Location
}
