# Run under Windows PowerShell 5.1, the same host used by the desktop installer.
# No elevation, boot settings, certificate writes or driver registration required.
[CmdletBinding()]
param()
$ErrorActionPreference = 'Stop'
$driver = Split-Path -Parent $PSScriptRoot
$scriptPath = Join-Path $driver 'scripts\install-vad.ps1'
$temp = Join-Path ([IO.Path]::GetTempPath()) ('atriswave-package-' + [Guid]::NewGuid().ToString('N'))
$stage = Join-Path $temp 'stage'
New-Item -ItemType Directory -Path $temp | Out-Null
try {
    # Run in independent processes because Add-Type on 5.1 cannot redefine a class.
    $hostExe = Join-Path $PSHOME 'powershell.exe'
    if (-not (Test-Path -LiteralPath $hostExe)) { $hostExe = Join-Path $PSHOME 'pwsh.exe' }
    function Assert-InvalidPackage([string]$expected) {
        $output = & $hostExe -NoProfile -NonInteractive -Command {
            param($path, $directory)
            try {
                & $path -DriverDir $directory -CheckOnly
            } catch {
                Write-Output $_.Exception.Message
                exit 1
            }
        } -Args $scriptPath, $temp | Out-String
        if ($LASTEXITCODE -eq 0 -or $output -notmatch $expected) {
            throw "Unexpected preflight result. Expected $expected. Got $output"
        }
    }
    Assert-InvalidPackage 'Missing driver file'
    foreach ($ext in @('inf', 'sys', 'cat')) {
        Set-Content -LiteralPath (Join-Path $temp "AtrisWaveVAD.$ext") -Value 'unsigned test fixture'
    }
    Assert-InvalidPackage 'trusted Microsoft-signed'
    try {
        & (Join-Path $driver 'scripts\stage-vad.ps1') -DriverDir $temp -StagingDir $stage
        throw 'Unsigned package unexpectedly passed staging.'
    } catch {
        if ($_.Exception.Message -notmatch 'trusted Microsoft-signed') { throw }
    }
    if (Test-Path -LiteralPath $stage) { throw 'A rejected package created staged output.' }
    Write-Host 'PASS: SetupAPI helper, missing files, unsigned catalog and staging rejection.'
} finally {
    foreach ($ext in @('inf', 'sys', 'cat')) {
        $file = Join-Path $temp "AtrisWaveVAD.$ext"
        if (Test-Path -LiteralPath $file) { Remove-Item -LiteralPath $file }
    }
    [IO.Directory]::Delete($temp)
}

# GitHub's Windows PowerShell wrapper propagates the last native exit code.
# Both rejection probes intentionally return nonzero. Assertions above throw on failure.
exit 0
