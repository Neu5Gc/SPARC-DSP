<h1>
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="desktop/branding/white.svg">
    <img alt="SPARC DSP" src="desktop/branding/signature.svg" width="390">
  </picture>
</h1>

**[v0.8.0 Windows x64 포터블 ZIP 바로 받기](https://github.com/Neu5Gc/SPARC-DSP/releases/download/v0.8.0/SPARC-DSP-0.8.0-win64-portable.zip)** · [릴리스 노트 및 SHA-256](https://github.com/Neu5Gc/SPARC-DSP/releases/tag/v0.8.0)

> **Alpha** · 서명되지 않은 사전 공개판이며 실기기 검증 중입니다. ZIP을 모두 풀고 `SPARC DSP.exe`를 실행하세요.
> 공용 더미 헤드를 사용하려면 [AizuEleWOF@48000.sofa](https://raw.githubusercontent.com/Neu5Gc/SPARC-DSP/2fc9c213bd7f3b52c244c8e6825d554917c82499/desktop/AizuEleWOF%4048000.sofa)를 받아 실행 파일과 같은 폴더에 두세요.

**SPARC DSP**는 헤드폰 가상 공간(BRIR), 물리 스피커 크로스톡 캔슬레이션(XTC), 룸 보정 및 음향 측정을 통합한 C++20 기반 Windows 공간 음향 애플리케이션 및 오픈소스 DSP 라이브러리입니다.

[Windows x64 직접 빌드](#windows-x64-데스크톱-앱-직접-빌드) · [핵심 구현·검증 현황](#현재-main-구현-및-검증-현황) · [코어 라이브러리 빌드](#코어-라이브러리-및-cli-예제-빌드) · [English Quick Start](#english-quick-start)

---

## 현재 `main` 구현 및 검증 현황

현재 `main` 브랜치에 실제로 포함·검증된 기능과 범위는 다음과 같습니다.

- **통합 데스크톱 앱 UI (Phase 6C-1)**: 고가독성 Light-first Navy 디자인 시스템, 3D 청취실 큐보이드 뷰, Dirac ART 스타일 `Fsiso 120 Hz`·Support Groups 룸 보정 UI, 일원화된 음향 측정 흐름, SPARC XTC 모드 선택 및 장치·머리추적 분리 구성.
- **실시간 DSP 엔진 (`AudioEngine` / `xtc_core`)**:
  - **스피커 XTC**: 2채널 `BeatBacch R3` · 다채널 `R14Bounded` · `MasterFlagshipXtc` · `AsymmetricRoomXtc` · `MultiListener3PersonXtc` 등 인과·구동 상한 기반 크로스톡 캔슬레이션.
  - **헤드폰 가상 공간 & BRIR 처리**: `HeadphoneRoomSimulation`, `EtcEnvelope`(주파수별 감쇠 목표 추종), `ImpulseTailConditioning`(고립 공진 억제), `BrirVoicing`, `VocalLockUpmixer`, `HeadphoneHpTfProcessor`.
  - **실시간 안전성 및 입력 경계 강화**: NaN/Inf 비유한 입력의 재귀 DSP 상태 오염 차단, `seq_cst` 전송 진단 스냅샷 일관성, 콜백 락 외부 버퍼 준비, 코어 중복 소스 단일화, 비정상 JSON/WAV 가져오기 거부.
- **자동화 회귀 검증 결과 (`main` 기준)**:
  - Windows x64 공개 Release 빌드 (`SPARC_PUBLIC_RELEASE=ON`, `SPARC_ENABLE_ASIO=OFF`): **오류 0건**
  - 데스크톱 CTest 전수 실행: **33/33 PASS** (`desktop_listening_room` 포함)
  - 실시간 통합 회귀 (`AudioEngineRdIntegrationTest`): **콜백 동적 할당 `new = 0`**
  - 오디오 회귀 가드레일(기준 출력 대조) 및 비정상 입력 경계 회귀 통과
- **현재 범위 및 제한 사항**:
  - Windows WASAPI 공유 모드 루프백 기반 PCM 경로를 지원합니다(ASIO·FDRP 미지원, 보호된 오디오/비트스트림 패스스루 제외).
  - 실험적 MAT 2.1 기능은 별도 호환 Virtual AVR 환경이 필요하며, [macOS 이식](https://github.com/Neu5Gc/SPARC-DSP/pull/18)은 진행 중입니다.
  - 자동화 회귀 통과 외의 실제 오디오 장치 장시간 구동 및 청감 평가는 사용자 환경별 확인이 필요합니다.

![3D 청취실에서 청취자의 정면 방향과 가상 스피커의 위치, 방위각, 고도를 확인하는 화면](docs/images/spatial.png)

*오디오 장치를 연결하기 전의 화면입니다. 위쪽 미터는 입력을 기다리고 있습니다.*

<details>
<summary>스피커 XTC와 양 귀 측정 화면 보기</summary>

![물리 스피커 XTC의 BRIR 가져오기와 필터 설계 화면](docs/images/xtc.png)

![양 귀 측정의 마이크 채널과 스윕 설정 화면](docs/images/measurement.png)

</details>

---

## Windows x64 데스크톱 앱 직접 빌드

### 사전 준비

- **OS**: Windows 10 / 11 (x64)
- **컴파일러**: Visual Studio 2022 이상 (C++ 데스크톱 개발 워크로드, MSVC C++20)
- **빌드 도구**: CMake 3.22 이상
- **프레임워크**: JUCE **8.0.12** (로컬 JUCE 경로를 `-DJUCE_DIR=...` 또는 CMake Fetch/패키지 경로로 지정, 상세 안내는 [desktop/README.md](desktop/README.md) 참고)

### PowerShell 빌드 및 CTest 검증

Visual Studio x64 개발자 PowerShell에서 저장소 루트 기준으로 실행합니다.

```powershell
cmake -S desktop -B desktop/build-release `
  -DSPARC_PUBLIC_RELEASE=ON `
  -DSPARC_ENABLE_ASIO=OFF `
  -DBUILD_TESTING=ON

cmake --build desktop/build-release --config Release --parallel
ctest --test-dir desktop/build-release -C Release --output-on-failure
```

빌드가 완료되면 `desktop/build-release/apps/processor/SPARCDSP_artefacts/Release/SPARC DSP.exe`가 생성됩니다. 처음 실행할 때는 **출력 음량을 낮춘 상태에서** [처음 소리 내기 안내](docs/first-playback.ko.md)를 따라 입력·출력 장치를 연결하세요.

---

## 코어 라이브러리 및 CLI 예제 빌드

루트 저장소의 독립 C++20 분석 라이브러리(`SPARC::dsp`)와 명령줄 예제(`sparc_curve`, `sparc_decay`)는 JUCE나 오디오 장치 없이 Windows 및 Linux에서 단독 빌드할 수 있습니다.

### Windows (PowerShell)

```powershell
cmake -S . -B build
cmake --build build --config Release --parallel
ctest --test-dir build -C Release --output-on-failure
.\build\Release\sparc_curve.exe -1 3 | Set-Content -Encoding ascii curve.csv
.\build\Release\sparc_decay.exe | Set-Content -Encoding ascii decay.csv
```

### Linux (GCC + Ninja)

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
./build/sparc_curve -1 3 > curve.csv
./build/sparc_decay > decay.csv
```

### CMake 하위 프로젝트로 통합하기

```cmake
add_subdirectory(vendor/SPARC-DSP)
target_link_libraries(my_app PRIVATE SPARC::dsp)
```

```cpp
#include <Measurements/RoomCorrectionTargetCurve.h>
#include <iostream>

int main()
{
    auto curve = xtc::measurements::TargetCurveModel::makeFlat();
    curve.tiltDbPerOctave = -1.0;
    std::cout << curve.evaluateDb(2000, 48000, 20, 20000) << '\n'; // -1 dB
}
```

### 주요 공개 코어 모듈

| 목적 | 헤더 경로 | 비고 |
| --- | --- | --- |
| 목표곡선 및 주파수 평활화 | [RoomCorrectionTargetCurve.h](src/core/Measurements/RoomCorrectionTargetCurve.h) · [RoomCorrectionSmoothing.h](src/core/Measurements/RoomCorrectionSmoothing.h) · [RoomCorrectionLogSmoothing.h](src/core/Measurements/RoomCorrectionLogSmoothing.h) · [DenseGaussianSmoothing.h](src/core/Measurements/DenseGaussianSmoothing.h) | 오름차순 주파수·동일 길이 배열 |
| 직접음·잔향 감쇠·공진 억제 | [RoomCorrectionDirectSound.h](src/core/Measurements/RoomCorrectionDirectSound.h) · [EtcEnvelope.h](src/core/Measurements/EtcEnvelope.h) · [ImpulseTailConditioning.h](src/core/Measurements/ImpulseTailConditioning.h) | 48 kHz 전용 분석/처리 |
| 직접음 도달 추정 & 마이크 보정 | [DirectArrival.h](src/core/Measurements/DirectArrival.h) · [MicrophoneCorrection.h](src/core/Measurements/MicrophoneCorrection.h) · [SweepAlignment.h](src/core/Measurements/SweepAlignment.h) | 48 kHz 모노/양귀 응답 |
| 양귀 BRIR 처리 & 회전/행렬 | [BrirPeakCorrespondence.h](src/core/Spatialization/BrirPeakCorrespondence.h) · [BrirVoicing.h](src/core/Measurements/BrirVoicing.h) · [YawCellSelector.h](src/core/HeadTracking/YawCellSelector.h) · [RelativeOrientation.h](src/core/HeadTracking/RelativeOrientation.h) · [ComplexMatrix2x2.h](src/core/Math/ComplexMatrix2x2.h) | 분석·설계 함수는 오디오 콜백 외부 실행 |

상세 문서: [앱 빌드 및 구조 안내](desktop/README.md) · [처음 소리 내기](docs/first-playback.ko.md) · [각도별 BRIR 준비](docs/measured-yaw.ko.md) · [동적 객체 렌더링](docs/objects.ko.md) · [기여 안내](CONTRIBUTING.md)

---

## English Quick Start

**[Download v0.8.0 for Windows x64 (portable ZIP)](https://github.com/Neu5Gc/SPARC-DSP/releases/download/v0.8.0/SPARC-DSP-0.8.0-win64-portable.zip)** · [Release notes and SHA-256](https://github.com/Neu5Gc/SPARC-DSP/releases/tag/v0.8.0)

> **Alpha** · This pre-release is unsigned. Hardware testing is ongoing. Extract the entire ZIP and run `SPARC DSP.exe`.
> For Shared Dummy Head, download [AizuEleWOF@48000.sofa](https://raw.githubusercontent.com/Neu5Gc/SPARC-DSP/2fc9c213bd7f3b52c244c8e6825d554917c82499/desktop/AizuEleWOF%4048000.sofa) and place it beside the executable.

SPARC DSP is an open-source C++20 spatial audio desktop application and DSP library for Windows, combining headphone virtual room rendering (BRIR), stereo/multi-channel speaker crosstalk cancellation (XTC), room correction, and acoustic measurement.

### Verified on `main`
- **Desktop UI (Phase 6C-1)** and real-time `AudioEngine` / `xtc_core` (XTC `BeatBacch R3` & `R14Bounded`, headphone BRIR room simulation, `EtcEnvelope`, `ImpulseTailConditioning`, `BrirVoicing`, speaker/headphone protection).
- **Hardening & regression gates**: NaN/Inf state protection, `seq_cst` diagnostic snapshots, off-lock transport buffer preparation, deduplicated core sources, malformed JSON/WAV rejection, Release build 0 errors (`ASIO OFF`), desktop CTest **33/33 PASS**, `AudioEngineRdIntegrationTest` `new = 0`.
- **Scope**: Windows WASAPI shared-mode PCM path (no ASIO/FDRP; protected audio and bitstream passthrough excluded; live hardware/listening verification depends on user setup).

### Build on Windows x64 (PowerShell)

```powershell
# Desktop app (requires Visual Studio C++20, CMake >= 3.22, JUCE 8.0.12)
cmake -S desktop -B desktop/build-release -DSPARC_PUBLIC_RELEASE=ON -DSPARC_ENABLE_ASIO=OFF -DBUILD_TESTING=ON
cmake --build desktop/build-release --config Release --parallel
ctest --test-dir desktop/build-release -C Release --output-on-failure

# Standalone C++20 library & CLI examples (no JUCE required)
cmake -S . -B build
cmake --build build --config Release --parallel
ctest --test-dir build -C Release --output-on-failure
```

See [desktop/README.md](desktop/README.md) for JUCE configuration and detailed setup instructions.

---

## 라이선스

SPARC DSP의 앱, 라이브러리와 예제 코드는 [GNU AGPLv3](LICENSE)로 제공합니다. 외부 라이브러리와 측정 자료의 출처 및 조건은 [제3자 고지](THIRD_PARTY_NOTICES.md)를 참고하세요.
