# AtrisWave Virtual Audio Driver (`driver/`)

`AtrisWaveVAD.sys` is a PortCls WaveRT virtual audio driver. It exchanges 48 kHz stereo PCM with `AtrisWaveEngine.exe` through buffered IOCTLs and kernel ring buffers. WaveRT clients can use IEEE float32 or PCM16. The bridge uses float32.

## Exposed Virtual Endpoints (`ROOT\AtrisWaveVAD`)
| ID | Endpoint Name | Direction | Default State | Purpose |
|---:|---|---|---|---|
| `0` | **AtrisWave System** | Render (Playback) | Connected | Default catch-all Windows playback channel |
| `1` | **AtrisWave Mic** | Capture (Recording) | Connected | Processed microphone output (`B1`) |
| `2` | **AtrisWave Stream Mix** | Capture (Recording) | Connected | Final OBS / streaming mix output (`B2`) |
| `3, 4` | **AtrisWave Game, Chat** | Render (Playback) | Connected | Dedicated playback channels |
| `5..15` | **Media, Aux, Ch 8..16** | Render (Playback) | Unplugged | Eleven additional playback channels enabled through jack notifications |

## Directory Structure
- [AtrisWaveVAD.inf](AtrisWaveVAD.inf) registers `ROOT\AtrisWaveVAD` and the 16 WaveRT and topology interface pairs.
- [AtrisWaveVAD.vcxproj](AtrisWaveVAD.vcxproj): WDK MSBuild project (`WindowsKernelModeDriver10.0`, `/W4 /WX`, C++20, Spectre mitigation, CFG, CET compat) referencing `..\shared\include`.
- [src/driver_entry.cpp](src/driver_entry.cpp) registers the PortCls subdevices before opening the control device.
- [src/control_device.cpp](src/control_device.cpp) dispatches version, state and PCM requests.
- [src/virtual_endpoints.cpp](src/virtual_endpoints.cpp) manages the endpoint pool and synchronizes stream resets with transfers.
- [src/wavert_miniport.cpp](src/wavert_miniport.cpp) manages the cyclic DMA buffer and notifications.
- [scripts/build-and-testsign.ps1](scripts/build-and-testsign.ps1): Local WDK build, `inf2cat`, test-cert signing, and `pnputil` install helper.
- [scripts/package-attestation-cab.ps1](scripts/package-attestation-cab.ps1): `makecab` `.ddf` + EV `signtool` packager for Microsoft Partner Center Attestation Signing.
- [docs/SIGNING_AND_TEST_VM.md](docs/SIGNING_AND_TEST_VM.md): WDK, Hyper-V Test VM, WinDbg, Driver Verifier, and EV Attestation Signing runbook.

## Shared ABI Headers
- [../shared/include/atriswave/driver_ioctl.h](../shared/include/atriswave/driver_ioctl.h)
- [../shared/include/atriswave/ring_buffer_validate.h](../shared/include/atriswave/ring_buffer_validate.h)
