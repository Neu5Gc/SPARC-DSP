# SPARC DSP Open

**Spatial Processing and Room Correction** · [English quick start](#english-quick-start) · [기여 안내](CONTRIBUTING.md) · [라이선스](#라이선스)

측정한 임펄스 응답을 분석하고 룸 보정 목표곡선을 설계하는 C++20 라이브러리입니다. 오디오 장치나 외부 DSP 라이브러리 없이 목표곡선을 계산하고, 동봉된 실측 자료로 주파수별 에너지 감쇠를 확인할 수 있습니다.

| 예제 | 입력 | CSV에서 확인할 수 있는 값 |
| --- | --- | --- |
| `sparc_curve` | 기울기와 저역 셸프 이득 | 주파수별 목표 레벨 121개 |
| `sparc_decay` | 동봉된 DTU·Surrey 응답 | 각 주파수 대역에서 직접음 대비 시간별 에너지 목표 |

초기 공개 범위는 오프라인 분석 코드와 예제입니다. 데스크톱 앱, 장치 드라이버, 실시간 필터 설치 기능은 포함하지 않습니다.

## 시작하기

64비트 Windows 또는 Linux에서 CMake 3.20 이상과 C++20 컴파일러를 준비합니다. 예제는 리틀 엔디언 환경을 사용합니다. 소스와 측정 파일을 내려받은 뒤 저장소 루트에서 실행하세요. 빌드 도중 네트워크를 사용하지 않습니다.

### Windows

Visual Studio 2026의 C++ 데스크톱 개발 도구와 CMake 4.2 이상을 사용한 PowerShell 예시입니다.

```powershell
cmake -S . -B build
cmake --build build --config Release --parallel 2
ctest --test-dir build -C Release --output-on-failure
.\build\Release\sparc_curve.exe -1 3 | Set-Content -Encoding ascii curve.csv
.\build\Release\sparc_decay.exe | Set-Content -Encoding ascii decay.csv
```

### Linux

GCC와 Ninja를 사용한 예시입니다.

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel 2
ctest --test-dir build --output-on-failure
./build/sparc_curve -1 3 > curve.csv
./build/sparc_decay > decay.csv
```

### 결과 읽기

**목표곡선**　첫 번째 인수는 1 kHz 기준 기울기(−3~3 dB/oct), 두 번째는 100 Hz 저역 셸프 이득(−12~12 dB)입니다. 48 kHz, Q 0.8 조건에서 20 Hz부터 20 kHz까지 121개 지점의 목표 레벨을 출력합니다. 예를 들어 `-1 0`이면 500 Hz에서 +1 dB, 1 kHz에서 0 dB, 2 kHz에서 −1 dB입니다. 실제 방에 필요한 보정 이득은 별도 측정이 필요합니다.

**시간별 감쇠**　DTU의 양귀 응답과 Surrey IoSR의 왼쪽 귀 응답에서 직접음 대비 상대 에너지 목표를 계산합니다. 처음 8 ms는 보호하고 −70 dB에서 하한을 둡니다. 각 대역의 10,000 ms 행은 마지막 값을 연장한 목표점입니다. 실제 측정 길이는 DTU 약 171 ms, IoSR 약 1.33초입니다. 출력값은 절대 음압이나 RT60이 아닙니다. 이 예제는 동봉한 파일의 형식과 직접음 위치에 맞춰져 있습니다. 임의의 WAV를 넣는 용도로 사용하지 마세요.

## 모듈

| 목적 | 시작점 | 입력과 경계 |
| --- | --- | --- |
| 목표곡선과 주파수 평활화 | [목표곡선](src/core/Measurements/RoomCorrectionTargetCurve.h) · [선형 축](src/core/Measurements/RoomCorrectionSmoothing.h) · [로그 축](src/core/Measurements/RoomCorrectionLogSmoothing.h) · [가우스](src/core/Measurements/DenseGaussianSmoothing.h) | 증가하는 주파수와 같은 길이의 레벨 배열 |
| 직접음과 잔향 분석 | [직접음](src/core/Measurements/RoomCorrectionDirectSound.h) · [감쇠 곡선](src/core/Measurements/EtcEnvelope.h) · [잔류 공진](src/core/Measurements/ImpulseTailConditioning.h) | 직접음 분석과 공진 처리는 48 kHz 전용 |
| 양귀 임펄스 응답 처리 | [피크 대응](src/core/Spatialization/BrirPeakCorrespondence.h) · [저역과 잔향](src/core/Measurements/BrirVoicing.h) | 48 kHz 기준. 피크 대응 거절 시 이동량을 적용하지 않습니다 |
| 방향 선택과 행렬 | [회전각](src/core/HeadTracking/YawCellSelector.h) · [복소행렬](src/core/Math/ComplexMatrix2x2.h) | 회전각은 도 단위이며 새 관측값으로 전환을 확정합니다 |

분석 함수는 메모리를 할당할 수 있습니다. 오디오 콜백 밖에서 실행하세요. [테스트](tests/core.cpp)에 합성 입력과 오류 처리 예제가 있습니다.

## 내 프로젝트에서 사용하기

저장소를 `vendor/SPARCDSP-Open`에 두고 상위 프로젝트에서 다음 두 줄을 추가합니다. `my_app`은 기존 실행 대상의 이름으로 바꾸세요. 하위 프로젝트로 사용할 때는 라이브러리만 빌드하므로 예제와 동봉 측정 자료는 필요하지 않습니다.

```cmake
add_subdirectory(vendor/SPARCDSP-Open)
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

### 외부 저역 잔향과 실측 감쇠 목표

기본값은 원본 유지입니다. 모드 1은 직접음 중심 저역, 2는 같은 응답의 후기 저역을 사용합니다. 모드 3은 [voiceBrirSetWithDonor](src/core/Measurements/BrirVoicing.h)에 48 kHz 스테레오 BRIR을 별도로 전달할 때만 동작합니다. 귀별 직접음 위치를 맞춰 외부 저역 잔향을 더하고 두 귀와 모든 방향에 공통 배율을 사용합니다. 상위 대역은 입력에서 가져옵니다. 외부 응답의 직접음은 이식하지 않습니다.

[감쇠 처리](src/core/Measurements/EtcEnvelope.h)는 아래처럼 참조 측정값의 대역과 목표점을 함께 지정할 수 있습니다. 빈 목표 목록이면 내장 수식을 사용합니다. 보호 구간 뒤에서 두 귀에 동일한 감쇠를 적용하며, 부족한 잔향을 증폭하거나 새로 생성하지 않습니다. 측정 실패 시 오류를 처리한 뒤 중단하세요.

~~~cpp
// reference와 input은 48 kHz의 채널별 float 배열입니다.
const auto ref = acoustic::measureEtcTarget(reference, 48000, referencePeak);
if (!ref) throw std::runtime_error(ref.error);
acoustic::EtcSettings settings;
settings.enabled = true;
settings.target = ref.target;
settings.targetMinimumHz = 125;
settings.targetMaximumHz = 20000;
const auto result = acoustic::matchEtcEnvelope(input, 48000, inputPeak, settings);
if (!result) throw std::runtime_error(result.error);
~~~

실제 배열과 오류 처리 예시는 [회귀 시험](tests/core.cpp)에 있습니다. 자동으로 장치에 적용되는 기능은 없습니다.

## English quick start

SPARC DSP Open is a C++20 library for offline impulse response analysis and room correction target design. Run the [Windows](#windows) or [Linux](#linux) commands from the repository root. The examples require a little-endian system and no audio device. Use `sparc_curve -1 0` for a tilt of −1 dB per octave with the bass shelf disabled. The target at 2 kHz is −1 dB. `sparc_decay` reads only the bundled responses. The 10,000 ms endpoint holds the last target level and does not represent ten seconds of recorded audio.

To use the library alone, add this directory with CMake's `add_subdirectory` and link `SPARC::dsp`. Run analysis outside the audio callback. Code and examples use [Apache-2.0](LICENSE). Measurement data use [CC BY 4.0](THIRD_PARTY_NOTICES.md) with separate credits and change notices.

## 라이선스

이 저장소의 코드와 예제 프로그램은 [Apache License 2.0](LICENSE)으로 제공합니다. 개인 연구, 상용 제품, 비공개 프로젝트에서도 사용하고 수정할 수 있습니다.

코드나 바이너리를 재배포할 때는 라이선스 사본을 함께 제공하고, 변경한 파일에 수정 사실을 명확히 표시하세요. 파생물을 배포할 때는 [NOTICE](NOTICE)의 관련 출처 표시를 고지 파일, 함께 제공하는 소스나 문서, 또는 통상적인 제3자 고지 화면 중 한 곳에 읽을 수 있게 유지하세요. 소스 형태의 파생물에는 해당하는 기존 권리 고지도 유지해야 합니다. 자세한 조건은 [라이선스 제4조](LICENSE)를 확인하세요.

`assets/ResponseDefaults`의 측정 자료에는 별도로 [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/)이 적용됩니다. 자료를 공유할 때는 [저작자, 원본 출처, 변경 내역과 고지](THIRD_PARTY_NOTICES.md)를 함께 확인하세요.

## 활용 사례 공유 (선택)

SPARC DSP Open을 어디에 활용하셨나요? 공개할 수 있는 프로젝트라면 GitHub Issues의 **활용 사례** 양식으로 프로젝트 이름과 사용한 기능을 한 줄로 남겨 주세요. 링크는 선택 사항입니다.

> 예시 — RoomScope에서 SPARC DSP Open의 주파수 평활화 기능으로 스피커 측정 그래프를 그렸습니다.

제품 설명서나 연구 논문에도 프로젝트 이름과 사용한 기능을 소개해 주시면 감사하겠습니다. 사례 등록과 추가 소개는 모두 자율이며 사용·배포 조건에 포함되지 않습니다. 위 라이선스의 고지 의무는 그대로 적용됩니다.

**Optional acknowledgment** — If you can share your work publicly, we welcome a short GitHub issue naming your project and explaining how you used SPARC DSP Open. A link or a mention in your documentation or paper is appreciated. These requests are voluntary and do not change the license terms.
