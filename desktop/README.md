# SPARC DSP for Windows

Build from the **complete repository**. This directory contains the desktop application, real-time engine, device and project UI, measurement window and Virtual AVR client. The app shares the MAT parser with the portable library in the parent directory. The Virtual AVR endpoint and its driver are external prerequisites for that input only.

## Build

Install Rust 1.90 or newer for x86_64-pc-windows-msvc and put Cargo on
PATH. Before the first desktop or ACX test build, prepare the locked JOC
registry cache from this directory. Subsequent CMake builds run Cargo
offline. TrueHD uses the included vendor tree.

```powershell
cargo fetch --locked --manifest-path apps/processor/Audio/VirtualAvr/JocDecoder/Cargo.toml
```

Use Windows x64, Visual Studio 2026 with C++ desktop tools and Windows SDK, CMake 4.2 or newer, PowerShell and [JUCE 8.0.12](https://github.com/juce-framework/JUCE/archive/29396c22c93392d6738e021b83196283d6e4d850.zip). Extract JUCE separately. From this desktop directory, point JUCE_DIR to its top-level CMakeLists.txt directory. The offline designer uses Eigen 3.4.0 headers at build time. The explicit preparation command below downloads and verifies them. For offline builds, skip that command and set EIGEN3_INCLUDE_DIR to a local directory containing Eigen/Core before configuring.

```powershell
$env:JUCE_DIR = (Resolve-Path '..\..\JUCE').Path
cmake -P scripts/prepare-eigen.cmake
powershell.exe -NoProfile -ExecutionPolicy Bypass -File scripts/build-sparc.ps1 -Config Release -Flavor Public -CpuLimitPercent 50 -ParallelJobs 4 -Target sparc_public_check
ctest --test-dir build -C Release --output-on-failure
$exe = 'build/apps/processor/SPARCDSP_artefacts/Release/SPARC DSP.exe'
& $exe
```

The same executable accepts `--capture` for the measurement window. Keep AizuEleWOF@48000.sofa beside it. See START.ko.txt for setup. New installations keep data under SPARC DSP/Desktop. Existing profiles are reused in place to preserve project paths. ASIO is disabled. Neither opening the app nor selecting an input installs a driver or changes boot policy. The optional boot panel requires explicit confirmation and administrator approval.

## Experimental Virtual AVR object input

Use an endpoint built with the new encoded format policy. Select Virtual
AVR input and a full spatial scene with downmix enabled. Send unprotected
IEC 61937 DD+ JOC or TrueHD (MAT 1.0) from a compatible passthrough player.
The Windows PCM / MAT 2.1 game-format selector does not enable passthrough.
The 3D room follows post-trim object RMS and the current decoded pose.
LFE has no directional trail. A silent object fades. A new stream clears
the old trails. Meters are pre-render and can lead the audible position.

Only supported 48 kHz home profiles are admitted. JOC reconstructs 15
object lanes. TrueHD uses presentation 3 with one LFE and up to 15 points.
Unsupported metadata or layouts can mute the stream. The separate TrueHD
lossless diagnostic sink is never an automatic playback fallback.
These unofficial clean-room decoders have no Dolby certification or keys.
See [third-party notices](../THIRD_PARTY_NOTICES.md).

## Input monitor

The strip next to the master gain stays visible as you change pages. For example, “신호 2/6” means two of six displayed meters are at or above −60 dBFS before input gain. Meters decay by 36 dB/s. The display threshold has no effect on audio. The input page gives exact levels and source mappings. A blocked renderer can still receive a valid input. A missing or expired sample is distinct from a quiet one.

For Virtual AVR, channel names come from the PCM speaker mask, including rear, side and back centre. MAT 2.1 shows the twelve fixed 7.1.4 meters. Dynamic slot numbers describe metadata seen in the most recently decoded block. This count can differ from the number of authored or audible objects. The decoded block can also be ahead of the audio being rendered.

After a Windows public check build, run the following optional checks from this directory. Use an empty directory for the rendered examples. The second command runs for 60 seconds and switches synthetic inputs while reading and drawing the meters. It opens no audio device.

```powershell
$views = New-Item -ItemType Directory -Path (Join-Path $env:TEMP ([guid]::NewGuid().ToString()))
& .\build\Release\desktop_receiver_test.exe --input-monitor $views.FullName
& .\build\Release\desktop_receiver_test.exe --input-monitor-soak 60
```

## Stereo XTC

In the playback workspace, choose XTC. Load a 48 kHz four-channel BRIR (FLL, FLR, FRL, FRR) or use Shared Dummy Head. New designs default to fixed relative regularization (0.01). The public inverse solves each frequency bin against the direct paths and limits the impulse to 3840 taps before common low-pass processing. Basic RACE fits the two cross paths over 200–3000 Hz. Manual RACE accepts per-path attenuation and delay. These are independent implementations. Coefficients can differ from other solvers.

Each point uses one response. A lateral tracking bank uses five points with a common gain reference and delay. Headphone audition uses the virtual FL/FR pair and can update with listener pose. A yaw sweep alone is not a lateral bank. Begin at low volume and compare with bypass. Exported 4096-tap WAVs use source-first order, including the delay. FDRP, research generators, multi-position optimization and multichannel inverses are unavailable. Unsupported designs require an explicit selection. Hardware, listening and tracking latency still require testing.

## Binaural BRIR

헤드폰에서 측정한 공간의 저역 잔향이 길게 들릴 때 사용할 수 있는 실험 기능입니다. 기본값은 꺼짐입니다. 별도의 Python 설치나 무지향성 응답(ORIR)은 필요 없습니다.

1. **입력·응답 파일**에서 실제 좌우 귀가 들어 있는 48 kHz BRIR을 연결하세요. LFE를 제외한 2~16방향을 지원합니다.
2. **헤드폰 BRIR 전처리**에서 **처리 없이 원본 준비**를 해제하고 **양귀 저역 MIMO**를 켜세요. 가상 소스 ORIR 보정이 연결돼 있다면 먼저 꺼 주세요.
3. **현재 설정으로 BRIR 준비**를 누르고 완료 메시지를 확인하세요. **공간 구성**에서 적용한 뒤 음량을 낮춰 비교하세요. 이 옵션만 해제하고 다시 준비·적용하면 다른 전처리를 유지한 채 비교할 수 있습니다.

The offline [binaural solver](https://github.com/Neu5Gc/SPARC-DSP/pull/14) jointly fits the two ears over 20–150 Hz after the selected source edits. It protects the first 4 ms after each detected direct peak, adds no bulk delay and leaves LFE untouched. The prepared responses feed the existing renderer. Original WAVs are unchanged. The physical output filter designer remains separate. Room-specific improvements and listening quality require measurement.

## Low-band MIMO

Physical output and virtual source FIR and IIR designs run on a C++ background thread in the app. Keep the supplied mimo/app_schema.json beside the executable in its original subdirectory. No Python installation, network connection or external solver is required. Check timing and review the reloaded filter before applying it. A virtual reference cannot certify a physical measurement. The playback engine still checks the actual partition latency and channel binding.

For development, from this desktop directory with Python 3.12 and NumPy 2.5.3 run `python -I -B -m unittest discover -s tools/lowband_mimo_generator -t tools -v`. No measurements are needed for these tests. Run `python -I -B tools/lowband_mimo_generator/compare_native.py build/Release/desktop_receiver_test.exe` to compare the C++ results with the original Python implementation. Both comparison tools are for developers only.

## Installer and optional features

See the [per-user setup guide](installer/README.md). The optional webcam component downloads OpenSeeFace v1.20.4 and two DirectShow fixes from the [upstream release](https://github.com/emilianavt/OpenSeeFace/releases/tag/v1.20.4) on request. Source checksums and 129 unpacked file hashes are pinned. New installs use `%LOCALAPPDATA%/SPARC DSP/HeadTracking`. An existing runtime is reused in place. The installer and settings use the same implementation. Installing the tracker never starts a camera. A damaged copy is retained under an unverified name during repair.

Update checks run only on request. The app reads public release metadata from GitHub, including prereleases, and opens the project's release page in the browser on a separate click. Pass `--release-tag TAG` to package.py only when building a corresponding release. Untagged builds cannot establish update order. The optional developer test `build/Release/desktop_receiver_test.exe --check-online` checks the release feed and downloads the pinned tracker to a temporary folder without running it.

## Release check

Run the portable library tests from the repository root as well. Build from the intended source revision. In the desktop directory, use Python 3.8 or newer on Windows to package a clean checkout.

```powershell
python scripts/package.py $exe $env:JUCE_DIR (git rev-parse HEAD) build/SPARC-DSP-Windows-x64.zip
```

The script checks the extracted executable in processor and measurement modes, renders actual components offscreen with hardware disconnected and checks each required route. It includes source locations, notices and checksums. It cannot confirm actual audio, hardware, native layout, object directions or perceived latency. Report those separately.

For device testing start at low volume, select separate loopback and output devices and check input meters, routing and spatial output. With a compatible SPARC Virtual AVR, verify MAT starts muted, enable it for this session, check the bed and moving objects, then disable it and check for stale output. Report the input format, driver version, device configuration and observed channel positions. Never attach protected content or private recordings.

## Virtual AVR

See [driver build and release checks](driver/README.md). The driver and the named access service must already be working for normal user playback. Packaging a signed driver is optional and does not install or register a device.


For an isolated test PC, first build the driver. Use `--test-avr --signtool <SDK path> --inf2cat <WDK path>` with an output name ending in `-AVR-Test.zip` and package that archive with the installer script. This creates a fresh short-lived test certificate, signs the driver and its catalog, and discards the signing key. The test package is incompatible with `--signed-avr`. It does not install certificates, register devices, install the access service or reboot. Read [the testing and recovery guide](driver/TESTING.ko.md) before changing a test machine. Leave the normal Windows configuration intact for regular playback.
