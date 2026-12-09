<#
.SYNOPSIS
  Vendors the DingoNet release pinned in modules/Networking/DingoNet.pin into vendor/DingoNet.

.DESCRIPTION
  Downloads the Windows release zips from GitHub (KingoBoiii/DingoNet, public), checks each against
  its SHA-256 in the pin file and caches it in vendor/cache. With -Source it packages a local DingoNet
  checkout instead (its scripts\windows\Package.bat), for unreleased DingoNet or when release assets
  are unreachable. Laid out as:

      vendor\DingoNet\include\DingoNet\
      vendor\DingoNet\lib\<Config>\DingoNet.lib     (libDingoNet.a from fetch-dingonet.sh sits beside it)
      vendor\DingoNet\steam\
      vendor\DingoNet\VERSION.txt                    first line: the vendored <major.minor.patch>.<build>

  Does nothing when the pinned version is already vendored, unless -Force or -Source. A different
  version wipes vendor\DingoNet first, so no lib of the old version stays behind for the other OS.

.EXAMPLE
  scripts\fetch-dingonet.ps1                          # Debug + Release + Distribution
  scripts\fetch-dingonet.ps1 -Source ..\DingoNet      # package a local checkout instead
#>
[CmdletBinding()]
param(
    [string[]]$Configs = @("Debug", "Release", "Distribution"),
    [string]$Source    = "",
    [switch]$Force
)

$ErrorActionPreference = "Stop"
# Windows PowerShell 5.1 may not offer TLS 1.2 by default, and GitHub requires it.
[Net.ServicePointManager]::SecurityProtocol = [Net.ServicePointManager]::SecurityProtocol -bor 3072
$ProgressPreference    = "SilentlyContinue"
$Root  = Split-Path -Parent $PSScriptRoot
$Net   = Join-Path $Root "vendor\DingoNet"
$Cache = Join-Path $Root "vendor\cache"

$pin = @{}
foreach ($line in Get-Content (Join-Path $Root "modules\Networking\DingoNet.pin")) {
    if ($line -match '^\s*([^#=\s][^=]*?)\s*=\s*(\S+)\s*$') { $pin[$Matches[1]] = $Matches[2] }
}
$Version = $pin["version"]
$Build   = $pin["build"]
if (-not $Version -or -not $Build) { throw "modules\Networking\DingoNet.pin has no version or build" }
$Wanted = "$Version.$Build"

foreach ($cfg in $Configs) {
    if ($cfg -notin @("Debug", "Release", "Distribution")) { throw "Unknown config '$cfg' (Debug, Release, Distribution)" }
}

$versionFile = Join-Path $Net "VERSION.txt"
$current = if (Test-Path $versionFile) { "$(Get-Content $versionFile -TotalCount 1)".Trim() } else { "" }
$haveAll = $true
foreach ($cfg in $Configs) {
    if (-not (Test-Path (Join-Path $Net "lib\$cfg\DingoNet.lib"))) { $haveAll = $false }
}
if (-not $Source -and -not $Force -and $current -eq $Wanted -and $haveAll) {
    Write-Host "DingoNet $Wanted is up to date in vendor\DingoNet"
    exit 0
}

function Get-ReleaseZip([string]$Config) {
    $name = "DingoNet-$Wanted-$Config-windows-x86_64.zip"
    $dest = Join-Path $Cache $name
    $hash = $pin["sha256.$Config-windows-x86_64"]
    if (-not $hash) { throw "modules\Networking\DingoNet.pin has no sha256.$Config-windows-x86_64" }
    if (Test-Path $dest) {
        Write-Host "[cache]    $name"
    } else {
        Write-Host "[download] $name"
        $url = "https://github.com/KingoBoiii/DingoNet/releases/download/v$Version/$name"
        Invoke-WebRequest -Uri $url -OutFile "$dest.part"
        Move-Item -Force "$dest.part" $dest
    }
    $actual = (Get-FileHash -Algorithm SHA256 $dest).Hash.ToLowerInvariant()
    if ($actual -ne $hash.ToLowerInvariant()) {
        Remove-Item -Force $dest
        throw "$name has SHA-256 $actual, the pin says $hash (deleted it from vendor\cache)"
    }
    return $dest
}

function Get-SourceZip([string]$Config) {
    $zip = Get-ChildItem (Join-Path $Source "build\package") -Filter "DingoNet-*-$Config-windows-x86_64.zip" -ErrorAction SilentlyContinue |
        Sort-Object LastWriteTime -Descending | Select-Object -First 1
    if (-not $zip) { throw "$Source\scripts\windows\Package.bat wrote no $Config zip" }
    Write-Host "[source]   $($zip.Name)"
    return $zip.FullName
}

New-Item -ItemType Directory -Force -Path $Cache | Out-Null
if ($Source) {
    $Source = (Resolve-Path $Source).Path
    $bat = Join-Path $Source "scripts\windows\Package.bat"
    if (-not (Test-Path $bat)) { throw "No DingoNet checkout at $Source (no scripts\windows\Package.bat)" }
    Write-Host "=== DingoNet from $Source ($($Configs -join ', ')) ==="
    & $bat @Configs
    if ($LASTEXITCODE -ne 0) { throw "Package.bat failed ($LASTEXITCODE)" }
} else {
    Write-Host "=== DingoNet $Wanted, windows-x86_64 ==="
}

$shared = $false
foreach ($cfg in $Configs) {
    $zip = if ($Source) { Get-SourceZip $cfg } else { Get-ReleaseZip $cfg }

    $stage = Join-Path $Cache "stage-dingonet-windows-$cfg"
    if (Test-Path $stage) { Remove-Item -Recurse -Force $stage }
    Expand-Archive -Path $zip -DestinationPath $stage -Force
    if (-not (Test-Path (Join-Path $stage "lib\$cfg\DingoNet.lib"))) { throw "$zip has no lib\$cfg\DingoNet.lib" }
    $vendored = (Get-Content (Join-Path $stage "VERSION.txt") -TotalCount 1).Trim()

    if (-not $shared) {
        if ($current -and $current -ne $vendored -and (Test-Path $Net)) {
            Write-Host "           replacing DingoNet $current"
            Remove-Item -Recurse -Force $Net
        }
        New-Item -ItemType Directory -Force -Path $Net | Out-Null
    }

    # A zip's timestamps can predate the module's objects: stamp them now, so the module recompiles
    # against the new headers and its post-build step merges the new lib.
    $now = Get-Date
    Get-ChildItem $stage -Recurse -File | ForEach-Object { $_.LastWriteTime = $now }

    $libDst = Join-Path $Net "lib\$cfg"
    New-Item -ItemType Directory -Force -Path $libDst | Out-Null
    Copy-Item (Join-Path $stage "lib\$cfg\DingoNet.lib") $libDst -Force

    if (-not $shared) {
        foreach ($d in @("include", "steam")) {
            $dst = Join-Path $Net $d
            if (Test-Path $dst) { Remove-Item -Recurse -Force $dst }
            Copy-Item (Join-Path $stage $d) $dst -Recurse -Force
        }
        $origin = if ($Source) { "built from $Source" } else { "https://github.com/KingoBoiii/DingoNet/releases/tag/v$Version" }
        Set-Content -Path $versionFile -Encoding ascii -Value @($vendored, $origin)
        $shared = $true
    }

    $kb = [math]::Round((Get-Item (Join-Path $libDst "DingoNet.lib")).Length / 1KB)
    Write-Host "[$cfg] DingoNet.lib ($kb KB)"
    Remove-Item -Recurse -Force $stage
}

Write-Host "DingoNet $vendored vendored in vendor\DingoNet"
