# Builds a local, read-only test CD. No boot, certificate or driver changes on the host.
[CmdletBinding()]
param()
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$out = Join-Path $root 'artifacts\vm'
$source = Join-Path $out ('media-' + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $source -Force | Out-Null
foreach ($ext in 'sys','inf','cat') {
    Copy-Item "$root\driver\build\x64\Release\AtrisWaveVAD.$ext" $source
}
Copy-Item "$root\engine\build\msvc-release\atriswave_vad_probe.exe" $source
Copy-Item "$PSScriptRoot\guest-vad.ps1" $source
$tool = Get-ChildItem "${env:ProgramFiles(x86)}\Windows Kits\10\bin\*\x64\signtool.exe" |
    Sort-Object FullName -Descending | Select-Object -First 1
if (!$tool) { throw 'Windows SDK x64 signtool missing.' }
Copy-Item $tool.FullName $source
$installer = Get-Content "$root\driver\scripts\install-vad.ps1" -Raw
$code = [regex]::Match($installer,'(?ms)^Add-Type -TypeDefinition @"\r?\n(.*?)^"@').Groups[1].Value
if (!$code.Contains('InstallRootDevice')) { throw 'SetupAPI helper missing.' }
Set-Content "$source\SetupApi.cs" -Value $code -Encoding ASCII
Add-Type -Path "$source\SetupApi.cs"
Add-Type -TypeDefinition @'
using System.IO;
using System.Runtime.InteropServices.ComTypes;
public static class LabIsoWriter {
    public static void Write(object stream, string output, long bytes) {
        var input = (IStream)stream;
        var data = new byte[32768];
        using (var file = File.Open(output, FileMode.CreateNew, FileAccess.Write)) {
            while (bytes > 0) {
                int count = (int)System.Math.Min(bytes, data.Length);
                input.Read(data, count, System.IntPtr.Zero);
                file.Write(data, 0, count);
                bytes -= count;
            }
        }
    }
}
'@
$image = New-Object -ComObject IMAPI2FS.MsftFileSystemImage
$image.ChooseImageDefaultsForMediaType(2)
$image.FileSystemsToCreate = 3
$image.VolumeName = 'ATRISWAVELAB'
$image.Root.AddTree($source, $false)
$result = $image.CreateResultImage()
$path = "$source.iso"
[LabIsoWriter]::Write($result.ImageStream, $path, [long]$result.TotalBlocks * $result.BlockSize)
Write-Output $path
