<h1>
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="desktop/branding/white.svg">
    <img alt="SPARC DSP" src="desktop/branding/signature.svg" width="390">
  </picture>
</h1>

**SPARC DSP는 영화와 공연 실황, 음악, 게임의 공간감을 조절하고 내 방과 스피커를 측정해 소리를 보정하는 Windows·macOS 앱입니다.** 헤드폰으로 콘서트를 들을 때 가상 스피커를 무대처럼 펼쳐 보세요. 영화의 대사와 주변 소리가 어느 방향에서 들리는지 같은 장면을 일반 재생과 공간 재생으로 바꿔 가며 비교할 수 있습니다.

[**Windows x64 다운로드**](https://github.com/Neu5Gc/SPARC-DSP/releases) · [처음 소리 내기](docs/first-playback.ko.md) · [English](#english-quick-start)

첫 Windows 릴리스의 **Assets**에서 파일 하나를 고르세요. 현재 배포 중인 Windows 설치기는 서명되지 않은 사전 출시판입니다.

| 원하는 방식 | 받을 파일 | 시작 방법 |
| --- | --- | --- |
| 설치해서 사용하기 | `SPARC-DSP-Setup-x64.exe` | 현재 Windows 계정에 설치합니다. 웹캠 트래커는 나중에 설정에서 추가할 수 있습니다. |
| 설치 없이 사용하기 | `SPARC-DSP-Windows-x64.zip` | 새 폴더에 전부 풀고 **SPARC DSP.exe**를 실행합니다. |

**Code → Download ZIP**은 개발용 소스입니다. 예전 ZIP 사용자는 새 파일을 따로 받으세요. 이후 Windows에서는 **장치 설정 → 장치·환경 설정 → 업데이트 확인**에서 새 버전을 확인할 수 있습니다. [설치·업데이트·제거 안내](desktop/installer/README.md)

## 처음 듣는다면

영화, 음악, 게임을 재생하는 장치와 실제로 들을 장치를 따로 준비하세요. 예를 들어 게임 소리를 HDMI 모니터로 보내고, SPARC DSP가 그 소리를 받아 USB 헤드폰으로 내보내게 할 수 있습니다. **음량을 낮추고** [입력과 출력을 연결](docs/first-playback.ko.md)한 뒤 일반 재생부터 확인하세요.

**영화·공연 블루레이**도 PC 재생기가 오디오를 PCM으로 풀어 Windows 공유 모드로 출력하고 루프백으로 받을 수 있으면 사용할 수 있습니다. 디스크는 재생기에서 여세요. 보호된 오디오는 입력이 차단될 수 있고, 독점 출력이나 압축 비트스트림 패스스루는 이 경로에서 처리할 수 없습니다. [영화·공연 재생 설정](docs/first-playback.ko.md#movie)

![재생의 공간 구성 화면. 위에서 본 가상 스피커를 드래그하고 방위각과 고도를 조절합니다.](docs/images/spatial.png)

*오디오 장치를 연결하기 전의 화면입니다. 위쪽 미터는 입력을 기다리고 있습니다.*

| 하고 싶은 일 | 앱에서 시작할 곳 |
| --- | --- |
| 어느 채널에 소리가 들어오는지 보기 | **재생 → 입력 모니터**에서 채널별 레벨을 확인합니다. |
| 헤드폰에서 가상 스피커 듣기 | **재생 → 공간 구성**에서 소스를 추가하고 위치를 바꿉니다. |
| 내 방과 스피커 측정하기 | **측정**에서 마이크와 출력을 고르고 레벨을 확인한 다음 스윕을 녹음합니다. |
| 좌우 스피커의 소리가 반대편 귀로 새는 정도 줄이기 | **재생 → 물리 스피커 XTC → 설계·적용**에서 청취 위치의 48 kHz 4채널 응답이나 공유 더미 헤드를 선택합니다. [XTC와 머리 추적](desktop/README.md#stereo-xtc) |
| 저역 잔향 조절하기 | [양귀 BRIR 전처리](desktop/README.md#binaural-brir)는 앱에서 바로 쓸 수 있습니다. [물리 출력·가상 소스용 저역 MIMO 필터](desktop/README.md#low-band-mimo)도 추가 설치 없이 앱에서 설계하고 결과를 확인한 뒤 적용할 수 있습니다. |

<details>
<summary>스피커 XTC와 양 귀 측정 화면 보기</summary>

![물리 스피커 XTC의 BRIR 가져오기와 필터 설계 화면](docs/images/xtc.png)

![양 귀 측정의 마이크 채널과 스윕 설정 화면](docs/images/measurement.png)

</details>

## 게임 공간 음향과 지원 범위

일반 Windows 오디오 재생에는 가상 AVR이 필요 없습니다. **MAT 2.1은 실험 기능**입니다. 호환 [SPARC Virtual AVR](desktop/driver/README.md)이 이미 동작하는 PC에서 입력을 선택하고 **재생 → 재생 환경·출력 배정 → MAT 2.1 실험**을 켭니다. 고정 7.1.4 채널과 최대 20개 동적 슬롯을 처리합니다. 실제 게임에서의 객체 위치와 음질은 검증 중입니다. [시험 범위](docs/development/mat21.ko.md)

Windows 설치기에서 **가상 AVR 시험 드라이버 파일 포함**을 선택하면 [전용 시험 PC용 파일과 안내](desktop/driver/TESTING.ko.md)를 앱 옆에 풉니다. 기본값은 꺼짐입니다. 장치 등록과 일반 계정용 SPARCAVRAccess 서비스 설치는 별도입니다. 휴대용 ZIP에는 시험 파일이 없습니다. ASIO와 FDRP는 지원하지 않습니다. macOS 14.2 이상의 Apple silicon Mac에서도 [직접 빌드해](desktop/README.md#macos) 시스템 재생음 처리와 측정을 쓸 수 있습니다. 가상 AVR, MAT 2.1과 웹캠 추적은 Windows 전용이며 내려받을 Mac 파일은 아직 없습니다.

[앱 빌드 및 검증](desktop/README.md) · [출시 절차](docs/development/desktop-release.ko.md) · [기여 안내](CONTRIBUTING.md) · [라이선스](#라이선스)

## 개발용 오프라인 음악 비교 예제

아래 예제와 분석 도구는 소스에서 따로 빌드합니다.

Windows에서 **`sparc_compare.exe`**를 열고 곡과 저장 위치를 고르세요. 브라우저에서 **1**과 **3**을 번갈아 눌러 같은 구간의 전면 스테레오와 5.0 업믹싱을 비교합니다. **4**를 누르면 5.0 배치에 초기 반사가 더해집니다. 드라이버 설치나 오디오 장치 변경은 필요 없습니다.

[Windows 실행 및 빌드 방법](docs/listening.ko.md) · [릴리스 확인](https://github.com/Neu5Gc/SPARC-DSP/releases)

GitHub의 **Code → Download ZIP**은 소스 코드입니다. 릴리스에 Windows 실행 파일이 없으면 위 빌드 방법을 따라 주세요. 생성한 비교 페이지에는 원곡이 최대 30초 포함되므로 공유할 때 주의하세요.

## 측정값을 분석하려면

C++20으로 만든 두 명령줄 도구를 사용합니다. 두 도구 모두 오디오 장치나 외부 DSP 라이브러리 없이 실행됩니다.

| 예제 | 입력 | CSV에서 확인할 수 있는 값 |
| --- | --- | --- |
| `sparc_curve` | 기울기와 저역 셸프 이득 | 주파수별 목표 레벨 121개 |
| `sparc_decay` | 동봉된 DTU·Surrey 응답 | 각 주파수 대역에서 직접음 대비 시간별 에너지 목표 |

`sparc_decay --clarity`는 동봉 자료의 귀별 C50·C80을 수식 감쇠 처리 전후로 비교합니다. 직접음 기준점부터 50 ms 또는 80 ms 전까지의 에너지를 이후 녹음 구간의 에너지로 나눈 dB 값입니다. 어느 구간이 무음이거나 너무 짧으면 빈칸으로 둡니다. `protected_samples`는 녹음 시작부터 변경하지 않은 샘플 수이며, `applied`는 감쇠 적용 여부입니다. 녹음 길이에 영향을 받는 광대역 진단값입니다. CSV를 공유할 때 [원본 출처와 분석 내역](THIRD_PARTY_NOTICES.md)을 함께 밝혀 주세요.

개발자는 [동적 객체 렌더링](docs/objects.ko.md)을 사용해 위치가 바뀌는 음원 최대 20개를 7.1.4 채널에 섞을 수 있습니다. MAT 수신에는 호환 드라이버가 별도로 필요합니다.

## 시작하기

[각도별 BRIR 준비](docs/measured-yaw.ko.md)에서 측정 폴더를 가상공간용 WAV와 전면 스피커 쌍의 4채널 응답으로 나누는 방법을 확인할 수 있습니다. 전면 응답을 앱의 XTC 설계 입력으로 쓰고, 내보낸 필터 WAV를 오프라인 도구에 넣을 수 있습니다.

64비트 Windows, Linux 또는 macOS에서 CMake 3.20 이상과 C++20 컴파일러를 준비합니다. 예제는 리틀 엔디언 환경을 사용합니다. macOS는 26 이상이 필요합니다. 소스와 측정 파일을 내려받은 뒤 저장소 루트에서 실행하세요. 빌드 도중 네트워크를 사용하지 않습니다.

### Windows

Visual Studio 2026의 C++ 데스크톱 개발 도구와 CMake 4.2 이상을 사용한 PowerShell 예시입니다.

```powershell
cmake -S . -B build
cmake --build build --config Release --parallel 2
ctest --test-dir build -C Release --output-on-failure
.\build\Release\sparc_curve.exe -1 3 | Set-Content -Encoding ascii curve.csv
.\build\Release\sparc_decay.exe | Set-Content -Encoding ascii decay.csv
```

### Linux와 macOS

GCC 또는 Clang과 Ninja를 사용한 예시입니다.

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel 2
ctest --test-dir build --output-on-failure
./build/sparc_curve -1 3 > curve.csv
./build/sparc_decay > decay.csv
```

### 측정 마이크 주파수 보정

[correctMicrophone](src/core/Measurements/MicrophoneCorrection.h)은 48 kHz 모노 또는 양귀 응답을 받아 보정한 사본을 반환합니다. 주파수 오름차순으로 **더할 이득**을 지정하세요. 마이크가 1 kHz에서 3 dB 높게 측정한다면 해당 지점의 보정값은 −3 dB입니다. 입력 범위는 1~24,000 Hz, ±36 dB입니다. 곡선이 없으면 원본을 유지하고 하나면 양귀 공통, 두 개면 좌우에 따로 적용합니다. 좌우 개별 보정은 귀 사이 위상과 레벨 차이를 바꿀 수 있습니다.

최소위상 방식으로 만든 4,096탭 필터를 적용해 뒤에 4,095샘플을 추가합니다. 범위 밖에서는 보정량을 부드럽게 줄입니다. 아주 좁은 변화와 저주파에서는 실제 적용량이 목표와 다를 수 있습니다. 요청한 보정량이 8,192점 주파수 격자에서 전부 사라지면 빈 결과를 반환합니다. [합성 시험](tests/microphone.cpp)에서 주파수별 이득과 도달 시차를 확인할 수 있습니다.

### 결과 읽기

**목표곡선**　첫 번째 인수는 1 kHz 기준 기울기(−3~3 dB/oct), 두 번째는 100 Hz 저역 셸프 이득(−12~12 dB)입니다. 48 kHz, Q 0.8 조건에서 20 Hz부터 20 kHz까지 121개 지점의 목표 레벨을 출력합니다. 예를 들어 `-1 0`이면 500 Hz에서 +1 dB, 1 kHz에서 0 dB, 2 kHz에서 −1 dB입니다. 실제 방에 필요한 보정 이득은 별도 측정이 필요합니다.

**시간별 감쇠**　DTU의 양귀 응답과 Surrey IoSR의 왼쪽 귀 응답에서 직접음 대비 상대 에너지 목표를 계산합니다. 처음 8 ms는 보호하고 −70 dB에서 하한을 둡니다. 각 대역의 10,000 ms 행은 마지막 값을 연장한 목표점입니다. 실제 측정 길이는 DTU 약 171 ms, IoSR 약 1.33초입니다. 출력값은 절대 음압이나 RT60이 아닙니다. 이 예제는 동봉한 파일의 형식과 직접음 위치에 맞춰져 있습니다. 임의의 WAV를 넣는 용도로 사용하지 마세요.

### 독립 녹음의 시간축 복원

[측정 준비 예제](tests/sweep.cpp)는 실제 스피커와 활성 서브우퍼의 물리 출력 번호를 유지하고, 재생 구간 안의 스윕 이득을 찾습니다. [SweepAlignment](src/core/Measurements/SweepAlignment.h)는 각 채널에서 같은 길이의 시작·끝 마커로 얻은 피크 쌍과 신뢰도를 받습니다. 두 마커 사이 재생 샘플 수를 지정하면 ±400 ppm 안에서 가장 신뢰도가 높은 쌍을 골라 모든 귀에 동일한 시간축을 적용합니다. 역필터 지연은 스윕 길이의 절반을 내림한 값입니다. 비율이 1이면 원본이 그대로 나오고, 그 외에는 64탭 보간에 필요한 양끝 여백을 확보하세요. 입력 범위를 벗어난 구간은 0입니다.

## 모듈

| 목적 | 시작점 | 입력과 경계 |
| --- | --- | --- |
| 목표곡선과 주파수 평활화 | [목표곡선](src/core/Measurements/RoomCorrectionTargetCurve.h) · [선형 축](src/core/Measurements/RoomCorrectionSmoothing.h) · [로그 축](src/core/Measurements/RoomCorrectionLogSmoothing.h) · [가우스](src/core/Measurements/DenseGaussianSmoothing.h) | 증가하는 주파수와 같은 길이의 레벨 배열 |
| 직접음과 잔향 분석 | [직접음](src/core/Measurements/RoomCorrectionDirectSound.h) · [감쇠 곡선](src/core/Measurements/EtcEnvelope.h) · [잔류 공진](src/core/Measurements/ImpulseTailConditioning.h) | 직접음 분석과 공진 처리는 48 kHz 전용 |
| [직접음 위치 추정](src/core/Measurements/DirectArrival.h) | [모노·양귀 예제](tests/arrivals.cpp) | 48 kHz, 첫 64샘플 대부분이 조용한 녹음. 양귀 피크 차이 67샘플 초과 시 거절. 6 ms 이하에서는 한 귀의 초기 후보를 추가 비교하며 파형은 이동하지 않습니다 |
| 양귀 임펄스 응답 처리 | [피크 대응](src/core/Spatialization/BrirPeakCorrespondence.h) · [저역과 잔향](src/core/Measurements/BrirVoicing.h) | 48 kHz 기준. 피크 대응 거절 시 이동량을 적용하지 않습니다 |
| 방향 선택과 행렬 | [회전각](src/core/HeadTracking/YawCellSelector.h) · [복소행렬](src/core/Math/ComplexMatrix2x2.h) | 회전각은 도 단위이며 새 관측값으로 전환을 확정합니다 |

분석 함수는 메모리를 할당할 수 있습니다. 오디오 콜백 밖에서 실행하세요. [테스트](tests/core.cpp)에 합성 입력과 오류 처리 예제가 있습니다.

## 내 프로젝트에서 사용하기

저장소를 `vendor/SPARC-DSP`에 두고 상위 프로젝트에서 다음 두 줄을 추가합니다. `my_app`은 기존 실행 대상의 이름으로 바꾸세요. 하위 프로젝트로 사용할 때는 라이브러리만 빌드하므로 예제와 동봉 측정 자료는 필요하지 않습니다.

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

### 기준 자세가 기울어져 있을 때

[relativeOrientation](src/core/HeadTracking/RelativeOrientation.h)은 기준 자세와 현재 자세의 쿼터니언을 받아 상대 회전과 수평각을 함께 계산합니다. 좌표는 오른손 기준이며 앞은 +X, 위는 +Z입니다. 좌우 반전은 마지막 인수에 -1을 한 번만 지정하세요. 반환값의 select는 같은 각도로 방향 셀을 선택합니다. 수직을 향하거나 유효하지 않은 자세라면 값이 없으므로 마지막 유효 상태를 유지하세요.

## English quick start

[Windows x64 downloads](https://github.com/Neu5Gc/SPARC-DSP/releases) · [Setup and portable ZIP](docs/first-playback.ko.md)

In the newest Windows release, choose **SPARC-DSP-Setup-x64.exe** for a per-user install or extract **SPARC-DSP-Windows-x64.zip** and run **SPARC DSP.exe**. Both are unsigned previews. The interface is primarily in Korean. Start at low volume. Select a WASAPI loopback source and a different output device, check the input meters, then assign the playback channels. The same app handles measurement, virtual speakers and stereo crosstalk cancellation.

For films and concert Blu-rays, use a PC player that decodes to PCM on a shared Windows audio device. Protected audio may block loopback. Exclusive output and bitstream passthrough are outside this PCM path.

Experimental MAT 2.1 needs a working SPARC Virtual AVR. Windows Setup can optionally extract test-signed driver files for a dedicated test PC. Device registration and the access service are separate. The portable ZIP omits these files. Live game coordinates and listening quality remain unverified. See the [desktop build instructions](desktop/README.md) and [library examples](#시작하기).

## 라이선스

SPARC DSP의 앱, 라이브러리와 예제 코드는 [GNU AGPLv3](LICENSE)로 제공합니다. 외부 라이브러리와 측정 자료의 출처와 조건은 [제3자 고지](THIRD_PARTY_NOTICES.md)를 참고하세요.

## 활용 사례 공유 (선택)

SPARC DSP를 어디에 활용하셨나요? 공개할 수 있는 프로젝트라면 GitHub Issues의 **활용 사례** 양식으로 프로젝트 이름과 사용한 기능을 한 줄로 남겨 주세요. 링크는 선택 사항입니다.

> 예시 — RoomScope에서 SPARC DSP의 주파수 평활화 기능으로 스피커 측정 그래프를 그렸습니다.

제품 설명서나 연구 논문에도 프로젝트 이름과 사용한 기능을 소개해 주시면 감사하겠습니다. 사례 등록과 추가 소개는 모두 자율이며 사용·배포 조건에 포함되지 않습니다. 위 라이선스의 고지 의무는 그대로 적용됩니다.

**Optional acknowledgment** — If you can share your work publicly, we welcome a short GitHub issue naming your project and explaining how you used SPARC DSP. A link or a mention in your documentation or paper is appreciated. These requests are voluntary and do not change the license terms.
