<#
.SYNOPSIS
    Validate a Microsoft-signed package before staging it for a Windows x64 release.
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory)] [string]$DriverDir,
    [Parameter(Mandatory)] [string]$StagingDir
)

$ErrorActionPreference = 'Stop'
$installer = Join-Path $PSScriptRoot 'install-vad.ps1'
& $installer -DriverDir $DriverDir -CheckOnly

$signTool = Get-ChildItem -Path "${env:ProgramFiles(x86)}\Windows Kits\10\bin\*\x64\signtool.exe" |
    Sort-Object FullName -Descending | Select-Object -First 1
if (-not $signTool) { throw 'Windows SDK signtool.exe is required for package verification.' }
$catalog = Join-Path $DriverDir 'AtrisWaveVAD.cat'
foreach ($member in @('AtrisWaveVAD.inf', 'AtrisWaveVAD.sys')) {
    $memberPath = Join-Path $DriverDir $member
    & $signTool.FullName verify /kp /c $catalog $memberPath
    if ($LASTEXITCODE -ne 0) { throw "Kernel catalog verification failed for $member." }
}
$driverOut = Join-Path $StagingDir 'driver'
New-Item -Path $driverOut -ItemType Directory -ErrorAction Stop | Out-Null
Copy-Item -LiteralPath $installer -Destination $driverOut
foreach ($file in @('AtrisWaveVAD.inf', 'AtrisWaveVAD.sys', 'AtrisWaveVAD.cat')) {
    Copy-Item -LiteralPath (Join-Path $DriverDir $file) -Destination $driverOut
}
