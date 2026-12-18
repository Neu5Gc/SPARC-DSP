# SPARC DSP for Windows

Build from the **complete repository**. This directory contains the desktop application, real-time engine, device and project UI, measurement window and Virtual AVR client. The app shares the MAT parser with the portable library in the parent directory. The Virtual AVR endpoint and its driver are external prerequisites for that input only.

## Build

Use Windows x64, Visual Studio 2026 with C++ desktop tools and Windows SDK, CMake 4.2 or newer, PowerShell and [JUCE 8.0.12](https://github.com/juce-framework/JUCE/archive/29396c22c93392d6738e021b83196283d6e4d850.zip). Extract JUCE separately. From this desktop directory, point JUCE_DIR to its top-level CMakeLists.txt directory.

```powershell
$env:JUCE_DIR = (Resolve-Path '..\..\JUCE').Path
powershell.exe -NoProfile -ExecutionPolicy Bypass -File scripts/build-sparc.ps1 -Config Release -Flavor Public -CpuLimitPercent 50 -ParallelJobs 4 -Target sparc_public_check
ctest --test-dir build -C Release --output-on-failure
$exe = 'build/apps/processor/SPARCDSP_artefacts/Release/SPARC DSP.exe'
& $exe
```

The same executable accepts `--capture` for the measurement window. Keep AizuEleWOF@48000.sofa beside it. See START.ko.txt for setup. Public builds use the Open settings directory, with ASIO and XTC design and playback excluded. They do not install drivers or change boot policy.

## Release check

Run the portable library tests from the repository root as well. Build from the intended source revision. In the desktop directory, use Python 3.8 or newer on Windows to package a clean checkout.

```powershell
python scripts/package.py $exe $env:JUCE_DIR (git rev-parse HEAD) build/SPARC-DSP-Windows-x64.zip
```

The script checks the extracted executable in processor and measurement modes, renders actual components offscreen with hardware disconnected and checks each required route. It includes source locations, notices and checksums. It cannot confirm actual audio, hardware, native layout, object directions or perceived latency. Report those separately.

For device testing start at low volume, select separate loopback and output devices and check input meters, routing and spatial output. With a compatible SPARC Virtual AVR, verify MAT starts muted, enable it for this session, check the bed and moving objects, then disable it and check for stale output. Report the input format, driver version, device configuration and observed channel positions. Never attach protected content or private recordings.

## Virtual AVR

See [driver build and release checks](driver/README.md). The driver and the named access service must already be working for normal user playback. Packaging a signed driver is optional and does not install or register a device.
