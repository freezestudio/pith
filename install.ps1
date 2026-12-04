<#
.SYNOPSIS
  Install or uninstall pith on Windows.

.DESCRIPTION
  Copies pith.exe and runtime DLLs from the build directory into
  %LOCALAPPDATA%\pith\bin by default. The system PATH is not modified; the
  script prints the directory you may add yourself.

.EXAMPLE
  .\install.ps1
  .\install.ps1 -BuildDir build-win\RelWithDebInfo -Prefix D:\tools\pith
  .\install.ps1 -Uninstall
#>
param(
  [string]$BuildDir = "build-win\RelWithDebInfo",
  [string]$Prefix = "$env:LOCALAPPDATA\pith",
  [switch]$Uninstall
)

$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $MyInvocation.MyCommand.Path
$binDir = Join-Path $Prefix "bin"

if ($Uninstall) {
  if (Test-Path $binDir) {
    $installed = Join-Path $binDir "pith.exe"
    if (Test-Path $installed) {
      & $installed sandbox cleanup | Out-Null
    }
    Remove-Item -Recurse -Force $binDir
    Write-Host "Removed $binDir"
  } else {
    Write-Host "Nothing to uninstall at $binDir"
  }
  exit 0
}

$resolvedBuild = if ([System.IO.Path]::IsPathRooted($BuildDir)) { $BuildDir } else { Join-Path $root $BuildDir }
$exe = Join-Path $resolvedBuild "pith.exe"
if (-not (Test-Path $exe)) {
  throw "Cannot find $exe; run cmake --build --preset windows-msvc first."
}

New-Item -ItemType Directory -Force -Path $binDir | Out-Null
Copy-Item -Force $exe (Join-Path $binDir "pith.exe")
Get-ChildItem -Path $resolvedBuild -Filter "*.dll" -File | ForEach-Object {
  Copy-Item -Force $_.FullName (Join-Path $binDir $_.Name)
}

Write-Host "Installed to $binDir"
Write-Host "If it is not on PATH yet, run:"
Write-Host ("  setx PATH `"{0};%PATH%`"" -f $binDir)
Write-Host "Then open a new terminal and run: pith --version"
