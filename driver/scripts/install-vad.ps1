<#
.SYNOPSIS
    Standalone Windows 10/11 installer & uninstaller for AtrisWave Virtual Audio Driver (ROOT\AtrisWaveVAD).
    Uses native SetupAPI + NewDev + pnputil with a trusted driver package.

.PARAMETER DriverDir
    Directory containing AtrisWaveVAD.inf, AtrisWaveVAD.sys, and AtrisWaveVAD.cat (defaults to script directory).

.PARAMETER Uninstall
    Removes ROOT\AtrisWaveVAD and deletes the driver package from the Driver Store.

.PARAMETER CheckOnly
    Compile the helper and validate package presence and catalog signature without installation.
#>
[CmdletBinding()]
param(
    [string]$DriverDir = $PSScriptRoot,
    [switch]$Uninstall,
    [switch]$CheckOnly
)

$ErrorActionPreference = "Stop"

$isAdmin = ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole(
    [Security.Principal.WindowsBuiltInRole]::Administrator)
if ($CheckOnly -and $Uninstall) { throw "CheckOnly and Uninstall are mutually exclusive." }
if (-not $isAdmin -and -not $CheckOnly) {
    Write-Host "[ERROR] Administrator privileges are required. Re-run this script as Administrator." -ForegroundColor Red
    exit 1
}

Add-Type -TypeDefinition @"
using System;
using System.ComponentModel;
using System.Runtime.InteropServices;

public static class AtrisWaveSetupApi
{
    public static readonly Guid MediaClassGuid = new Guid("4d36e96c-e325-11ce-bfc1-08002be10318");
    private const uint DIGCF_PRESENT = 0x00000002;
    private const uint DIGCF_ALLCLASSES = 0x00000004;
    private const uint SPDRP_HARDWAREID = 0x00000001;
    private const uint DIF_REGISTERDEVICE = 0x00000019;
    private const uint DIF_REMOVE = 0x00000005;
    private const uint INSTALLFLAG_FORCE = 0x00000001;
    private const uint DICD_GENERATE_ID = 0x00000001;

    [StructLayout(LayoutKind.Sequential)]
    public struct SP_DEVINFO_DATA
    {
        public uint cbSize;
        public Guid ClassGuid;
        public uint DevInst;
        public IntPtr Reserved;
    }

    [DllImport("setupapi.dll", SetLastError = true, CharSet = CharSet.Unicode)]
    private static extern IntPtr SetupDiCreateDeviceInfoList(ref Guid classGuid, IntPtr hwndParent);

    [DllImport("setupapi.dll", SetLastError = true, CharSet = CharSet.Unicode)]
    private static extern IntPtr SetupDiGetClassDevsW(IntPtr classGuid, string enumerator, IntPtr hwndParent, uint flags);

    [DllImport("setupapi.dll", SetLastError = true, CharSet = CharSet.Unicode)]
    private static extern bool SetupDiCreateDeviceInfoW(
        IntPtr deviceInfoSet, string deviceName, ref Guid classGuid, string deviceDescription,
        IntPtr hwndParent, uint creationFlags, ref SP_DEVINFO_DATA deviceInfoData);

    [DllImport("setupapi.dll", SetLastError = true, CharSet = CharSet.Unicode)]
    private static extern bool SetupDiSetDeviceRegistryPropertyW(
        IntPtr deviceInfoSet, ref SP_DEVINFO_DATA deviceInfoData, uint property,
        byte[] propertyBuffer, uint propertyBufferSize);

    [DllImport("setupapi.dll", SetLastError = true)]
    private static extern bool SetupDiCallClassInstaller(
        uint installFunction, IntPtr deviceInfoSet, ref SP_DEVINFO_DATA deviceInfoData);

    [DllImport("setupapi.dll", SetLastError = true)]
    private static extern bool SetupDiEnumDeviceInfo(
        IntPtr deviceInfoSet, uint memberIndex, ref SP_DEVINFO_DATA deviceInfoData);

    [DllImport("setupapi.dll", SetLastError = true, CharSet = CharSet.Unicode)]
    private static extern bool SetupDiGetDeviceRegistryPropertyW(
        IntPtr deviceInfoSet, ref SP_DEVINFO_DATA deviceInfoData, uint property,
        out uint propertyRegDataType, byte[] propertyBuffer, uint propertyBufferSize, out uint requiredSize);

    [DllImport("setupapi.dll", SetLastError = true)]
    private static extern bool SetupDiDestroyDeviceInfoList(IntPtr deviceInfoSet);

    [DllImport("newdev.dll", SetLastError = true, CharSet = CharSet.Unicode)]
    private static extern bool UpdateDriverForPlugAndPlayDevicesW(
        IntPtr hwndParent, string hardwareId, string fullInfPath, uint installFlags, out bool rebootRequired);

    public static int MatchRootDevices(string hardwareId, bool remove)
    {
        uint flags = remove ? DIGCF_ALLCLASSES : DIGCF_ALLCLASSES | DIGCF_PRESENT;
        IntPtr devInfoSet = SetupDiGetClassDevsW(IntPtr.Zero, "ROOT", IntPtr.Zero, flags);
        if (devInfoSet == IntPtr.Zero || devInfoSet.ToInt64() == -1)
            throw new Win32Exception(Marshal.GetLastWin32Error(), "Cannot enumerate root devices");

        int removed = 0;
        try
        {
            uint idx = 0;
            while (true)
            {
                var data = new SP_DEVINFO_DATA { cbSize = (uint)Marshal.SizeOf<SP_DEVINFO_DATA>() };
                if (!SetupDiEnumDeviceInfo(devInfoSet, idx++, ref data))
                {
                    int error = Marshal.GetLastWin32Error();
                    if (error == 259) break; // ERROR_NO_MORE_ITEMS
                    throw new Win32Exception(error, "SetupDiEnumDeviceInfo failed");
                }

                byte[] buf = new byte[1024];
                uint type, req;
                if (SetupDiGetDeviceRegistryPropertyW(devInfoSet, ref data, SPDRP_HARDWAREID, out type, buf, (uint)buf.Length, out req) && req > 0)
                {
                    string hwid = System.Text.Encoding.Unicode.GetString(buf, 0, (int)Math.Min(req, (uint)buf.Length));
                    foreach (string id in hwid.Split('\0'))
                    {
                        if (!String.Equals(id, hardwareId, StringComparison.OrdinalIgnoreCase)) continue;
                        if (remove && !SetupDiCallClassInstaller(DIF_REMOVE, devInfoSet, ref data))
                            throw new Win32Exception(Marshal.GetLastWin32Error(), "Device removal failed");
                        removed++;
                        break;
                    }
                }
            }
        }
        finally
        {
            SetupDiDestroyDeviceInfoList(devInfoSet);
        }
        return removed;
    }

    public static bool InstallRootDevice(string infPath, string hardwareId)
    {
        bool rebootRequired;
        if (MatchRootDevices(hardwareId, false) > 0)
        {
            if (!UpdateDriverForPlugAndPlayDevicesW(IntPtr.Zero, hardwareId, infPath, 0, out rebootRequired))
                throw new Win32Exception(Marshal.GetLastWin32Error(), "Updating existing driver failed");
            return rebootRequired;
        }
        Guid mediaGuid = MediaClassGuid;
        IntPtr devInfoSet = SetupDiCreateDeviceInfoList(ref mediaGuid, IntPtr.Zero);
        if (devInfoSet == IntPtr.Zero || devInfoSet.ToInt64() == -1)
        {
            throw new Win32Exception(Marshal.GetLastWin32Error(), "SetupDiCreateDeviceInfoList failed");
        }

        try
        {
            var data = new SP_DEVINFO_DATA { cbSize = (uint)Marshal.SizeOf<SP_DEVINFO_DATA>() };
            if (!SetupDiCreateDeviceInfoW(devInfoSet, "MEDIA", ref mediaGuid, "AtrisWave Virtual Audio Device", IntPtr.Zero, DICD_GENERATE_ID, ref data))
            {
                throw new Win32Exception(Marshal.GetLastWin32Error(), "SetupDiCreateDeviceInfoW failed");
            }

            // Multi-SZ hardware ID string terminated with double NUL
            byte[] hwidBytes = System.Text.Encoding.Unicode.GetBytes(hardwareId + "\0\0");
            if (!SetupDiSetDeviceRegistryPropertyW(devInfoSet, ref data, SPDRP_HARDWAREID, hwidBytes, (uint)hwidBytes.Length))
            {
                throw new Win32Exception(Marshal.GetLastWin32Error(), "SetupDiSetDeviceRegistryPropertyW failed");
            }

            if (!SetupDiCallClassInstaller(DIF_REGISTERDEVICE, devInfoSet, ref data))
            {
                throw new Win32Exception(Marshal.GetLastWin32Error(), "SetupDiCallClassInstaller(DIF_REGISTERDEVICE) failed");
            }
            if (!UpdateDriverForPlugAndPlayDevicesW(IntPtr.Zero, hardwareId, infPath, INSTALLFLAG_FORCE, out rebootRequired))
            {
                int error = Marshal.GetLastWin32Error();
                SetupDiCallClassInstaller(DIF_REMOVE, devInfoSet, ref data);
                throw new Win32Exception(error, "UpdateDriverForPlugAndPlayDevicesW failed");
            }
            return rebootRequired;
        }
        finally
        {
            SetupDiDestroyDeviceInfoList(devInfoSet);
        }

    }
}
"@

$HardwareId = "ROOT\AtrisWaveVAD"

if ($Uninstall) {
    Write-Host "Removing $HardwareId virtual audio device..." -ForegroundColor Yellow
    $removed = [AtrisWaveSetupApi]::MatchRootDevices($HardwareId, $true)
    Write-Host "Removed $removed device instance(s)." -ForegroundColor Green

    $oemList = & pnputil.exe /enum-drivers 2>&1 | Out-String
    if ($oemList -match "(oem\d+\.inf)\s*\r?\n[^\r\n]*atriswavevad\.inf") {
        $oemInf = $Matches[1]
        Write-Host "Deleting driver package $oemInf from Driver Store..." -ForegroundColor Yellow
        & pnputil.exe /delete-driver $oemInf /uninstall
        if ($LASTEXITCODE -ne 0) { throw "Driver package removal failed ($LASTEXITCODE)." }
    } else {
        Write-Warning "Could not confirm a matching driver package in the Driver Store."
    }
    Write-Host "[OK] Device removal completed." -ForegroundColor Green
    exit 0
}

$DriverDir = (Resolve-Path -LiteralPath $DriverDir).Path
$InfPath = Join-Path $DriverDir "AtrisWaveVAD.inf"
$SysPath = Join-Path $DriverDir "AtrisWaveVAD.sys"
$CatPath = Join-Path $DriverDir "AtrisWaveVAD.cat"
foreach ($file in @($InfPath, $SysPath, $CatPath)) {
    if (-not (Test-Path -LiteralPath $file -PathType Leaf)) { throw "Missing driver file: $file" }
}

# Production installs never change boot policy or trust a bundled test certificate.
$signature = Get-AuthenticodeSignature -LiteralPath $CatPath
if ($signature.Status -ne 'Valid' -or $signature.SignerCertificate.Subject -notmatch '(^|,\s*)O=Microsoft Corporation(,|$)') {
    throw "A trusted Microsoft-signed AtrisWaveVAD catalog is required. Status: $($signature.Status)."
}
if ($CheckOnly) {
    Write-Host "SetupAPI helper compiled and catalog signature validated."
    return
}

# Let Windows validate the complete package before touching an existing instance.
& pnputil.exe /add-driver $InfPath
if ($LASTEXITCODE -ne 0) { throw "Windows rejected the driver package ($LASTEXITCODE)." }
$rebootReq = [AtrisWaveSetupApi]::InstallRootDevice($InfPath, $HardwareId)
if ($rebootReq) {
    Write-Host "Restart Windows to activate the driver."
    exit 3010
}
$deadline = [DateTime]::UtcNow.AddSeconds(10)
do {
    $service = Get-CimInstance -ClassName Win32_SystemDriver -Filter "Name = 'AtrisWaveVAD'"
    if ($service -and $service.State -eq 'Running') { break }
    Start-Sleep -Milliseconds 250
} while ([DateTime]::UtcNow -lt $deadline)
if (-not $service -or $service.State -ne 'Running') { throw 'AtrisWaveVAD did not start.' }
Write-Host "AtrisWaveVAD is running. Restart the AtrisWave engine to check audio endpoints."
exit 0
