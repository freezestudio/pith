<#
.SYNOPSIS
  Generate a CycloneDX 1.5 SBOM for the Windows build.

.EXAMPLE
  .\scripts\sbom_windows.ps1 -BuildDir build-win -Binary build-win\RelWithDebInfo\pith.exe -Out dist\pith.cdx.json
#>
param(
  [string]$BuildDir = "build-win",
  [string]$Binary = "",
  [string]$Out = ""
)

$ErrorActionPreference = "Stop"
$root = Split-Path -Parent (Split-Path -Parent $MyInvocation.MyCommand.Path)
$resolvedBuild = if ([System.IO.Path]::IsPathRooted($BuildDir)) { $BuildDir } else { Join-Path $root $BuildDir }
if (-not $Binary) {
  $Binary = Join-Path $resolvedBuild "RelWithDebInfo\pith.exe"
}
$infoFile = Join-Path $resolvedBuild "build-info-deps.json"
if (-not (Test-Path $infoFile)) {
  throw "Cannot find $infoFile; run cmake configure first."
}
if (-not (Test-Path $Binary)) {
  throw "Cannot find $Binary."
}
if (-not $Out) {
  $Out = Join-Path $resolvedBuild "pith.cdx.json"
}

$info = Get-Content $infoFile -Raw | ConvertFrom-Json
$version = if ($info.version) { $info.version } else { "0.0.0" }
$osName = if ($info.os) { $info.os } else { "windows" }
$arch = if ($info.arch) { $info.arch } else { "x86_64" }

function Get-Sha256([string]$path) {
  $sha = [System.Security.Cryptography.SHA256]::Create()
  $stream = [System.IO.File]::OpenRead($path)
  try {
    $digest = $sha.ComputeHash($stream)
  } finally {
    $stream.Dispose()
    $sha.Dispose()
  }
  return (($digest | ForEach-Object { $_.ToString("x2") }) -join "")
}

$components = @()
$componentKeys = @{}
function Add-Component([string]$name, [string]$componentVersion, [string]$purl) {
  if (-not $componentVersion) { $componentVersion = "unknown" }
  $componentVersion = $componentVersion -replace '#[0-9]+$', ''
  $key = "$name@$componentVersion"
  if ($script:componentKeys.ContainsKey($key)) { return }
  $script:componentKeys[$key] = $true
  $script:components += [ordered]@{
    type = "library"
    name = $name
    version = $componentVersion
    purl = $purl
    "bom-ref" = $purl
  }
}

if ($info.stdexecCommit -and $info.stdexecCommit -ne "unknown") {
  Add-Component "stdexec" $info.stdexecCommit "pkg:github/NVIDIA/stdexec@$($info.stdexecCommit)"
}
if ($info.nlohmannJson -and $info.nlohmannJson -ne "unknown") {
  Add-Component "nlohmann_json" $info.nlohmannJson "pkg:github/nlohmann/json@$($info.nlohmannJson)"
}
if ($info.libcurl -and $info.libcurl -ne "unknown") {
  $curlVersion = ($info.libcurl -replace "^libcurl\s*", "").Trim()
  Add-Component "libcurl" $curlVersion "pkg:github/curl/curl@$curlVersion"
}
if ($info.compilerVersion) {
  Add-Component "msvc-runtime" $info.compilerVersion "pkg:generic/msvc-runtime@$($info.compilerVersion)"
}

# vcpkg 依赖版本（可选；vcpkg 不可用时跳过）。
$vcpkg = $null
if ($env:VCPKG_ROOT) {
  $candidate = Join-Path $env:VCPKG_ROOT "vcpkg.exe"
  if (Test-Path $candidate) { $vcpkg = $candidate }
}
if ($vcpkg) {
  $listed = & $vcpkg list 2>$null
  foreach ($line in $listed) {
    if ($line -match '^(libpng|libjpeg-turbo|zlib|openssl):[^\s]+\s+(\S+)') {
      $name = $Matches[1]
      $componentVersion = $Matches[2]
      Add-Component $name $componentVersion "pkg:generic/$name@$componentVersion"
    }
  }
}

$binaryHash = Get-Sha256 $Binary
$binaryName = Split-Path -Leaf $Binary
$appRef = "pkg:generic/pith@$version?arch=$arch&os=$osName"
$bom = [ordered]@{
  bomFormat = "CycloneDX"
  specVersion = "1.5"
  version = 1
  metadata = [ordered]@{
    timestamp = (Get-Date).ToUniversalTime().ToString("yyyy-MM-ddTHH:mm:ssZ")
    tools = @([ordered]@{ vendor = "pith"; name = "sbom_windows.ps1"; version = $version })
    component = [ordered]@{
      type = "application"
      name = "pith"
      version = $version
      purl = $appRef
      "bom-ref" = $appRef
      hashes = @([ordered]@{ alg = "SHA-256"; content = $binaryHash })
      properties = @([ordered]@{ name = "file"; value = $binaryName })
    }
  }
  components = $components
}

$json = $bom | ConvertTo-Json -Depth 12
$outDir = Split-Path -Parent $Out
if ($outDir -and -not (Test-Path $outDir)) {
  New-Item -ItemType Directory -Force -Path $outDir | Out-Null
}
[System.IO.File]::WriteAllText($Out, $json + "`n", (New-Object System.Text.UTF8Encoding($false)))
Write-Host "SBOM: $Out"
