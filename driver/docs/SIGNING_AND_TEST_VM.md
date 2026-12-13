# AtrisWaveVAD Signing, Hyper-V Test VM & Kernel Debugging Runbook

This guide covers building `AtrisWaveVAD.sys` with the Windows 11 WDK, testing safely inside a Hyper-V Windows 11 VM with WinDbg kernel debugging, and submitting for Microsoft Partner Center Attestation Signing.

## 1. Prerequisites (Build Machine)
1. Install **Visual Studio 2022 / 2026** with **Desktop development with C++** (MSVC v143+, Windows 11 SDK).
2. Install the **Windows 11 WDK** matching the installed Windows 11 SDK version.
3. Verify `shared/include/atriswave/driver_ioctl.h` and `ring_buffer_validate.h` pass user-mode unit tests via `ctest --preset msvc-release` from `engine/`.

## 2. Local Build & Test-Signing
From a PowerShell prompt in `driver\scripts`, build the unsigned binary and catalog without changing the certificate store.
```powershell
.\build-and-testsign.ps1 -Configuration Release -Platform x64
```
Use `-TestSign` only on an elevated test VM to produce a test-signed package. The desktop installer accepts trusted Microsoft-signed catalogs. Run `..\tests\test-package.ps1` to check the SetupAPI helper and verify that incomplete or unsigned packages fail before staging.

## 3. Hyper-V Windows 11 Test VM & WinDbg Setup
Never test an unsigned/test-signed kernel driver on your daily host OS.

1. Create a **Generation 2 Hyper-V VM** running Windows 11 (disable Secure Boot in VM Firmware settings while `testsigning` is enabled).
2. Inside the Test VM (elevated Command Prompt):
   ```cmd
   bcdedit /set testsigning on
   bcdedit /debug on
   bcdedit /dbgsettings net hostip:<HOST_IP> port:50000 key:1.2.3.4
   ```
   Reboot the VM.
3. On the host machine, launch **WinDbg (Preview)** -> *Attach to kernel* -> *Net* (`port: 50000`, `key: 1.2.3.4`).
4. Enable **Driver Verifier** on `AtrisWaveVAD.sys` inside the VM before loading:
   ```cmd
   verifier /standard /driver AtrisWaveVAD.sys
   ```
5. In a VM with the checkout and WDK installed, run from `driver\scripts`:
   ```powershell
   .\build-and-testsign.ps1 -Configuration Release -Platform x64 -Install
   ```
   Or create the root-enumerated devnode with `devgen.exe /add /bus ROOT /hardwareid ROOT\AtrisWaveVAD` (WDK) and run `pnputil /add-driver AtrisWaveVAD.inf /install`.

## 4. Partner Center submission for testing

[Microsoft signing options](https://learn.microsoft.com/en-us/windows-hardware/drivers/dashboard/driver-signing-offerings) limit attestation to testing. Plan HLK tests and WHCP certification for retail Windows Update distribution. See [hardware program registration](https://learn.microsoft.com/en-us/windows-hardware/drivers/dashboard/register-for-the-hardware-program) and [certificate requirements](https://learn.microsoft.com/en-us/windows-hardware/drivers/dashboard/code-signing-reqs).

Before enrollment, run these from the repository root to inspect the [four required submission files](https://learn.microsoft.com/en-us/windows-hardware/drivers/dashboard/attestation-signing-a-kernel-driver-for-public-release) locally. The unsigned archive cannot be used for installation or submission. Keep PDBs private.

~~~powershell
.\driver\scripts\build-and-testsign.ps1 -Configuration Release -Platform x64
.\driver\scripts\package-attestation-cab.ps1 -PrepareOnly
expand.exe -D .\driver\build\attestation\x64\AtrisWaveVAD-x64.unsigned.cab
~~~

Expect SYS, INF, CAT and PDB under the AtrisWaveVAD directory. For an actual submission, run the signing step from driver\scripts with the registered certificate accessible through the Windows certificate store.

Windows 10/11 with Secure Boot enabled requires Microsoft-signed kernel binaries.
1. Acquire an **EV Code Signing Certificate** (hardware token / HSM) and register your organization in **Microsoft Partner Center (Hardware Dev Center)**.
2. Build `Release` for `x64` (and `ARM64` if targeting Copilot+ PCs).
3. Generate and EV-sign the `.cab` submission package:
   ```powershell
   .\package-attestation-cab.ps1 -Platform x64 -CertThumbprint "<EV_CERT_THUMBPRINT>"
   ```
4. Upload `driver\build\attestation\x64\AtrisWaveVAD-x64.cab` to Partner Center -> *Hardware* -> *Submit new hardware* (Attestation Signing for Windows 10/11).
5. Keep the returned INF, SYS and CAT together. From the repository root run `.\installer\scripts\build-release.ps1 -SignedDriverDir <directory>`. The staging step checks kernel catalog membership for both files. A build with no signed package omits the driver.
6. The GitHub release workflow accepts the repository variable `ATRISWAVE_SIGNED_DRIVER_RUN_ID`. Set it to the run containing the `AtrisWaveVAD-signed-win-x64` artifact with those three files at the artifact root. If the variable is unset, the release notes identify the driver as excluded.

## 5. VM smoke tests

### VMware lab without Sonar

Use a dedicated offline Windows x64 VMware guest named ATRISWAVELAB with no network adapter, no host audio, and COM1 directed to a local log file. Use a clean snapshot before installing a driver. Enable test signing only in the guest and reboot it before running the CD. Do not run the normal desktop installer with a test certificate.

From a developer shell at the repository root, after building the unsigned Release driver, run the following.

~~~powershell
cmake --build engine/build/msvc-release --target atriswave_vad_probe
pwsh -NoProfile -File driver/tests/new-vad-lab-media.ps1
~~~

Attach the printed local ISO to the guest CD drive. It contains the SDK signing tool for local lab use and should stay private. Run guest-vad.ps1 from that CD in an elevated guest PowerShell session. The script signs the catalog inside the VM. A clean snapshot is required for each changed driver package because a rerun with an installed service tests the existing driver.

The probe requires a matching native ABI, five active default endpoints, then sixteen active endpoints, then five again. It checks WASAPI playback against driver reads and sends a generated mic signal through MicPipeline into B1 and B2 separately, checking the opposite endpoint for leakage. Exit codes 2, 3 and 4 indicate unavailable bridge, incorrect initial endpoint set and signal or transition failure respectively. Preserve the serial log before restoring the snapshot.

This test excludes physical microphone input, simultaneous app routing, mixer send configuration, latency measurements and desktop integration. Test those separately after the native probe passes.

### Additional checks
1. Confirm System, Game and Chat are active playback endpoints and Mic and Stream Mix are active recording endpoints.
2. Start and stop a recording client while a known tone plays. Stop the tone with the client closed. Reopen the client and verify the previous tone never reappears. Repeat with pause and resume.
3. Request one and two notifications per buffer. Confirm a notification at each wrap and, for two notifications, at each half-buffer boundary.
4. Toggle all eleven extra slots, confirm their Windows endpoint state changes, then disconnect and reconnect during playback. Check that stopped clients add no overruns.
