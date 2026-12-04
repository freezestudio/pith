<#
.SYNOPSIS
  Build a Windows release zip for pith.

.DESCRIPTION
  Packages pith.exe, runtime DLLs, PDB, README and NOTICE into
  dist/pith-<version>-windows-x86_64.zip plus a .sha256 file.
  Ed25519 signing can be done afterwards with `pith sign`.

.EXAMPLE
  .\scripts\release_windows.ps1
  .\scripts\release_windows.ps1 -SignPfx cert.pfx -SignPassword secret
  .\scripts\release_windows.ps1 -BuildDir build-win\RelWithDebInfo -OutDir dist
#>
param(
  [string]$BuildDir = "build-win\RelWithDebInfo",
  [string]$OutDir = "dist",
  [string]$SignPfx = "",
  [string]$SignPassword = "",
  [string]$SignThumbprint = "",
  [string]$TimestampUrl = "http://timestamp.digicert.com",
  [switch]$SkipTimestamp,
  [switch]$SkipSignatureVerify
)

function Find-SignTool {
  $candidate = Get-Command signtool.exe -ErrorAction SilentlyContinue
  if ($candidate) { return $candidate.Source }
  $kits = "${env:ProgramFiles(x86)}\Windows Kits\10\bin"
  if (Test-Path $kits) {
    $found = Get-ChildItem -Path $kits -Recurse -Filter signtool.exe -ErrorAction SilentlyContinue |
      Where-Object { $_.DirectoryName -match 'x64' } |
      Sort-Object FullName -Descending |
      Select-Object -First 1
    if ($found) { return $found.FullName }
  }
  return $null
}

$ErrorActionPreference = "Stop"
$root = Split-Path -Parent (Split-Path -Parent $MyInvocation.MyCommand.Path)
$resolvedBuild = if ([System.IO.Path]::IsPathRooted($BuildDir)) { $BuildDir } else { Join-Path $root $BuildDir }
$exe = Join-Path $resolvedBuild "pith.exe"
if (-not (Test-Path $exe)) {
  throw "Cannot find $exe; run cmake --build --preset windows-msvc first."
}

$versionLine = (& $exe --version | Out-String).Trim()
if ($versionLine -notmatch '^pith\s+(\S+)') {
  throw "Unexpected --version output: $versionLine"
}
$version = $Matches[1]
$name = "pith-$version-windows-x86_64"
$outRoot = if ([System.IO.Path]::IsPathRooted($OutDir)) { $OutDir } else { Join-Path $root $OutDir }
$staging = Join-Path $outRoot $name
if (Test-Path $staging) {
  Remove-Item -Recurse -Force $staging
}
New-Item -ItemType Directory -Force -Path $staging | Out-Null

Copy-Item -Force $exe (Join-Path $staging "pith.exe")
$pdb = Join-Path $resolvedBuild "pith.pdb"
if (Test-Path $pdb) {
  Copy-Item -Force $pdb (Join-Path $staging "pith.pdb")
}
Get-ChildItem -Path $resolvedBuild -Filter "*.dll" -File | ForEach-Object {
  Copy-Item -Force $_.FullName (Join-Path $staging $_.Name)
}
$stagedExe = Join-Path $staging "pith.exe"
if ($SignPfx -or $SignThumbprint) {
  $signTool = Find-SignTool
  if (-not $signTool) {
    throw "signtool.exe not found; install the Windows SDK or pass a PATH containing it."
  }
  $signArgs = @("sign", "/fd", "sha256")
  if ($SignPfx) {
    $signArgs += @("/f", $SignPfx)
    if ($SignPassword) { $signArgs += @("/p", $SignPassword) }
  } else {
    $signArgs += @("/sha1", $SignThumbprint)
  }
  if (-not $SkipTimestamp) {
    $signArgs += @("/tr", $TimestampUrl, "/td", "sha256")
  }
  $signArgs += $stagedExe
  & $signTool @signArgs
  if ($LASTEXITCODE -ne 0) { throw "signtool sign failed" }
  if (-not $SkipSignatureVerify) {
    & $signTool verify /pa /v $stagedExe | Out-Null
    if ($LASTEXITCODE -ne 0) { throw "signtool verify failed" }
  }
}

& (Join-Path $root "scripts\sbom_windows.ps1") -BuildDir (Split-Path -Parent $resolvedBuild) -Binary $stagedExe -Out (Join-Path $staging "pith.cdx.json")
foreach ($doc in @("README.md", "NOTICE", "CHANGELOG.md")) {
  $source = Join-Path $root $doc
  if (Test-Path $source) {
    Copy-Item -Force $source (Join-Path $staging $doc)
  }
}

$zip = Join-Path $outRoot "$name.zip"
if (Test-Path $zip) {
  Remove-Item -Force $zip
}
Copy-Item -Force (Join-Path $staging "pith.cdx.json") (Join-Path $outRoot ("{0}.cdx.json" -f $name))
Compress-Archive -Path (Join-Path $staging "*") -DestinationPath $zip
$sha = [System.Security.Cryptography.SHA256]::Create()
$stream = [System.IO.File]::OpenRead($zip)
try {
  $digest = $sha.ComputeHash($stream)
} finally {
  $stream.Dispose()
  $sha.Dispose()
}
$hash = (($digest | ForEach-Object { $_.ToString("x2") }) -join "")
$shaFile = "$zip.sha256"
Set-Content -Path $shaFile -Value "$hash  $name.zip" -Encoding ascii

# 自检：解压后在干净目录里运行 --version，确认 DLL 与 exe 可独立使用。
$verifyDir = Join-Path $outRoot ($name + "-verify")
if (Test-Path $verifyDir) {
  Remove-Item -Recurse -Force $verifyDir
}
Expand-Archive -Path $zip -DestinationPath $verifyDir
& (Join-Path $verifyDir "pith.exe") --version | Out-Null
$verifyExit = $LASTEXITCODE
Remove-Item -Recurse -Force $verifyDir
if ($verifyExit -ne 0) {
  throw "Release self-check failed: extracted pith.exe --version exited $verifyExit"
}

Write-Host "Release: $zip"
Write-Host "SHA256:  $shaFile"
Write-Host "Sign:    pith sign `"$zip`" --key <key-file>"
