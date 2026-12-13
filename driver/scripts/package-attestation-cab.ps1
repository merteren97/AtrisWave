<#
.SYNOPSIS
    Packages AtrisWaveVAD.sys, AtrisWaveVAD.inf, AtrisWaveVAD.cat, and AtrisWaveVAD.pdb into a CAB archive
    and signs it with an EV Code Signing certificate for Microsoft Partner Center
    Hardware Dev Center Attestation Signing submission.

.PARAMETER Configuration
    Build configuration (default: Release).

.PARAMETER Platform
    Target architecture: x64 or ARM64 (default: x64).

.PARAMETER CertThumbprint
    SHA-1 thumbprint of the EV Code Signing certificate in Cert:\CurrentUser\My or LocalMachine\My.

.PARAMETER TimestampUrl
    RFC 3161 timestamp server URL (default: http://timestamp.digicert.com).

.PARAMETER PrepareOnly
    Build a separate unsigned CAB for local inspection only.
#>
[CmdletBinding(DefaultParameterSetName="Sign")]
param(
    [ValidateSet("Release", "Debug")]
    [string]$Configuration = "Release",

    [ValidateSet("x64", "ARM64")]
    [string]$Platform = "x64",

    [Parameter(Mandatory, ParameterSetName="Prepare")]
    [switch]$PrepareOnly,

    [Parameter(Mandatory, ParameterSetName="Sign")]
    [ValidatePattern('^[0-9a-fA-F]{40}$')]
    [string]$CertThumbprint,

    [string]$TimestampUrl = "http://timestamp.digicert.com"
)

$ErrorActionPreference = "Stop"

$DriverRoot = Split-Path -Parent $PSScriptRoot
$OutDir = Join-Path $DriverRoot "build\$Platform\$Configuration"
$CabDir = Join-Path $DriverRoot "build\attestation\$Platform"
$CabName = if ($PrepareOnly) { "AtrisWaveVAD-$Platform.unsigned.cab" } else { "AtrisWaveVAD-$Platform.cab" }
$CabPath = Join-Path $CabDir $CabName
$DdfPath = Join-Path $CabDir "AtrisWaveVAD.ddf"

$SysPath = Join-Path $OutDir "AtrisWaveVAD.sys"
$InfPath = Join-Path $OutDir "AtrisWaveVAD.inf"
$PdbPath = Join-Path $OutDir "AtrisWaveVAD.pdb"

$CatPath = Join-Path $OutDir "AtrisWaveVAD.cat"
foreach ($required in @($SysPath, $InfPath, $CatPath, $PdbPath)) {
    if (-not (Test-Path $required)) {
        throw "Missing build artifact: $required. Run build-and-testsign.ps1 first."
    }
}

New-Item -ItemType Directory -Force -Path $CabDir | Out-Null

$ddfContent = @"
.OPTION EXPLICIT
.Set CabinetNameTemplate=$CabName
.Set DiskDirectoryTemplate="$CabDir"
.Set InfFileName="$CabDir\setup.inf"
.Set RptFileName="$CabDir\setup.rpt"
.Set MaxDiskSize=0
.Set CompressionType=MSZIP
.Set Cabinet=ON
.Set Compress=ON
.Set DestinationDir=AtrisWaveVAD
"$SysPath"
"$InfPath"
"$CatPath"
"$PdbPath"
"@

Set-Content -Path $DdfPath -Value $ddfContent -Encoding ASCII

Write-Host "[1/2] Creating attestation CAB via makecab.exe..." -ForegroundColor Cyan
& makecab.exe /F $DdfPath
if ($LASTEXITCODE -ne 0) { throw "makecab.exe failed with exit code $LASTEXITCODE" }

if ($PrepareOnly) {
    Write-Host "Unsigned inspection only: $CabPath"
    return
}

Write-Host "[2/2] Signing CAB with EV certificate ($CertThumbprint)..." -ForegroundColor Cyan
$kitRoot = "${env:ProgramFiles(x86)}\Windows Kits\10\bin"
$signtool = Get-ChildItem -Path $kitRoot -Filter "signtool.exe" -Recurse -ErrorAction SilentlyContinue |
    Where-Object { $_.FullName -match "\\x64\\" } |
    Sort-Object FullName -Descending |
    Select-Object -First 1

if (-not $signtool) { throw "signtool.exe not found in Windows Kits." }

$store = @()
if (-not (Test-Path "Cert:\CurrentUser\My\$CertThumbprint")) {
    if (-not (Test-Path "Cert:\LocalMachine\My\$CertThumbprint")) { throw "Signing certificate not found." }
    $store = @('/sm')
}
& $signtool.FullName sign @store /fd SHA256 /sha1 $CertThumbprint /tr $TimestampUrl /td SHA256 $CabPath
if ($LASTEXITCODE -ne 0) { throw "EV signtool failed with exit code $LASTEXITCODE" }

& $signtool.FullName verify /pa /tw $CabPath
if ($LASTEXITCODE -ne 0) { throw "CAB verification failed." }

Write-Host "Attestation CAB ready for Partner Center upload: $CabPath" -ForegroundColor Green
