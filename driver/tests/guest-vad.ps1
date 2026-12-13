# Run from the lab CD inside a disposable, offline VMware guest only.
# Test mode must already be enabled in the guest. Never change boot configuration here.
[CmdletBinding()]
param()
$ErrorActionPreference = 'Stop'
if ($env:COMPUTERNAME -ne 'ATRISWAVELAB' -or
    (Get-CimInstance Win32_ComputerSystem).Manufacturer -notmatch '^VMware' -or
    (Get-CimInstance Win32_NetworkAdapter -Filter "PhysicalAdapter=True")) {
    throw 'Requires an offline VMware guest named ATRISWAVELAB with no network adapter.'
}
$port = New-Object System.IO.Ports.SerialPort 'COM1',115200
$port.WriteTimeout = 3000
$port.Open()
function Write-LabResult([string]$message) {
    Write-Output $message
    $port.WriteLine($message)
}
try {
    Write-LabResult 'Starting isolated VAD test'
    if ((bcdedit /enum '{current}' | Out-String) -notmatch '(?im)^\s*testsigning\s+(yes|evet)\s*$') {
        throw 'Guest test signing is not enabled.'
    }
    if (Get-Process AtrisWaveEngine -ErrorAction SilentlyContinue) { throw 'Stop the guest engine first.' }
    $work = 'C:\AtrisWaveLab'
    New-Item -ItemType Directory -Path $work -Force | Out-Null
    if (-not (Get-Service AtrisWaveVAD -ErrorAction SilentlyContinue)) {
        foreach ($ext in 'sys','inf','cat') {
            Copy-Item "$PSScriptRoot\AtrisWaveVAD.$ext" $work -Force
        }
        Add-Type -Path "$PSScriptRoot\SetupApi.cs"
        $cert = New-SelfSignedCertificate -Type CodeSigningCert -Subject 'CN=AtrisWave VM only' -CertStoreLocation Cert:\LocalMachine\My -NotAfter (Get-Date).AddDays(7)
        $file = "$work\lab.cer"
        Export-Certificate -Cert $cert -FilePath $file | Out-Null
        foreach ($store in 'Root','TrustedPublisher') {
            Import-Certificate -FilePath $file -CertStoreLocation "Cert:\LocalMachine\$store" | Out-Null
        }
        & "$PSScriptRoot\signtool.exe" sign /fd SHA256 /sm /s My /sha1 $cert.Thumbprint "$work\AtrisWaveVAD.cat" |
            ForEach-Object { Write-LabResult "$_" }
        if ($LASTEXITCODE) { throw "Guest catalog signing failed $LASTEXITCODE" }
        Write-LabResult 'Registering ROOT\AtrisWaveVAD'
        if ([AtrisWaveSetupApi]::InstallRootDevice("$work\AtrisWaveVAD.inf",'ROOT\AtrisWaveVAD')) {
            throw 'Guest reboot required before testing.'
        }
    }
    Start-Sleep -Seconds 5
    Get-CimInstance Win32_PnPEntity -Filter "Service='AtrisWaveVAD'" |
        ForEach-Object { Write-LabResult "PnP status $($_.Status) code $($_.ConfigManagerErrorCode)" }
    & "$PSScriptRoot\atriswave_vad_probe.exe" --isolated-guest |
        ForEach-Object { Write-LabResult "$_" }
    if ($LASTEXITCODE) { throw "Native driver test failure $LASTEXITCODE" }
    Write-LabResult 'VAD TEST PASS'
} catch {
    Write-LabResult "VAD TEST FAIL $($_.Exception.Message)"
    throw
} finally {
    $port.Close()
}
