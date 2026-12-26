# 원본 배치와 업믹싱을 같은 구간에서 비교하기

익숙한 곡에서 보컬이 어디에 맺히는지, 악기가 양옆으로 얼마나 퍼지는지 비교해 보세요. 헤드폰과 직접 준비한 스테레오 WAV 한 개가 필요합니다. 가상 오디오 드라이버를 설치하거나 Windows 소리 설정을 바꿀 필요가 없습니다.

## Windows에서 먼저 들어 보기

1. `sparc_compare.exe`를 두 번 클릭하고 WAV 파일을 고릅니다. 32~96 kHz의 PCM 16·24·32비트 또는 32비트 부동소수점 WAV를 사용할 수 있습니다.
2. 내 PC에 비교 페이지를 저장할 위치와 새 파일 이름을 고릅니다. 기본 이름은 `SPARC 비교.html`입니다. 기존 파일은 덮어쓰지 않습니다. 파일 선택이나 저장 창에서 취소하면 그대로 종료됩니다.
3. 계산이 끝나면 HTML 파일이 기본 연결 앱에서 열립니다. 자동으로 열리지 않으면 저장한 파일을 브라우저로 열어 주세요.
4. 헤드폰 음량을 낮추고 **재생**을 누릅니다. **1**과 **3**으로 전면과 업믹싱 배치를 비교하고, **3**과 **4**로 같은 배치에서 초기 반사의 차이를 들어 보세요.

**비교 페이지 안에 원곡의 첫 30초까지가 네 가지 방식으로 저장됩니다.** 이 도구는 파일을 업로드하지 않습니다. 개인 녹음은 공유 폴더나 자동 동기화 폴더를 피해 저장하세요. 나중에 같은 HTML을 열면 다시 계산하지 않고 들을 수 있습니다.

## 소스에서 빌드하거나 명령줄로 실행하기

[Listening.h](../src/core/Listening/Listening.h)는 C++20 오프라인 렌더러의 진입점입니다. 입력 음상, 스피커 신호를 만드는 방법, 최종 출력, 초기 반사를 따로 선택합니다.

저장소 루트에서 청취 예제만 빌드할 수 있습니다. Windows PowerShell에서 아래 명령을 실행하면 `build\listening\Release`에 파일 선택용 `sparc_compare.exe`와 명령줄용 `sparc_listen.exe`가 생깁니다.

```powershell
cmake -S src/core/Listening -B build/listening -A x64 -DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreaded
cmake --build build/listening --config Release --parallel 2
ctest --test-dir build/listening -C Release --output-on-failure
cmake -DPROGRAM=build/listening/Release/sparc_compare.exe -P src/core/Listening/package.cmake
```

명령줄에서 같은 비교 페이지를 만들려면 아래처럼 입력합니다. 이 경우에는 저장한 파일을 직접 여세요.

```powershell
$listen = ".\build\listening\Release\sparc_listen.exe"
& $listen stereo.wav compare.html compare
```

Linux와 macOS의 단일 구성 빌드에서는 `cmake -S src/core/Listening -B build/listening -DCMAKE_BUILD_TYPE=Release`와 `cmake --build build/listening --parallel 2`를 실행합니다. 실행 파일은 `./build/listening/sparc_listen`입니다.

`stereo.wav`는 직접 준비한 전면 좌우 스테레오 파일입니다. 생성한 `compare.html`을 로컬 브라우저에서 열고 헤드폰 음량을 낮춘 뒤 재생하세요. 같은 시간축에서 1–4 키나 버튼으로 비교합니다. 전환은 이미 계산한 신호 간의 35 ms 선형 교차 페이드입니다.

| 키 | 음상 | 추가 초기 반사 |
| --- | --- | --- |
| 1 | 전면 두 가상 스피커 | 끔 |
| 2 | 전면 두 가상 스피커 | 65% |
| 3 | 전면·중앙·측면 다섯 가상 스피커 | 끔 |
| 4 | 전면·중앙·측면 다섯 가상 스피커 | 65% |

네 결과의 전체 RMS를 가장 작은 값에 맞추고 필요하면 공통 피크가 0.8 이하가 되도록 줄인 후 16비트로 저장합니다. 지각 음량은 다를 수 있습니다. 미리 듣기는 양쪽 귀 사이의 시간차와 반대 귀의 고역 감쇠를 단순화한 합성 모델입니다. 개인별 정위나 실제 방의 XTC 성능을 판단하는 용도로는 적합하지 않습니다.

## WAV로 출력하기

```powershell
& $listen stereo.wav front.wav original
& $listen stereo.wav five.wav upmix --centre 0.75 --surround 0.70
& $listen stereo.wav early.wav original --room 0.65
& $listen five.wav preview.wav original --preview
& $listen stereo.wav phones.wav upmix --headphones five-speakers.wav
& $listen stereo.wav speakers.wav stereo-xtc --xtc bank.wav
& $listen five.wav virtual.wav binaural-xtc --scene scene.wav --xtc bank.wav
& $listen stereo.wav virtual-phones.wav upmix-xtc --scene scene.wav --xtc bank.wav --headphones pair.wav
```

- `original`은 추가 처리를 끄면 입력 채널을 그대로 유지합니다. `upmix`는 스테레오를 FL, FR, C, SL, SR 순서의 5.0으로 바꿉니다. LFE는 만들지 않습니다. 방 설정은 두 모드 모두 기본 0입니다. `--room`은 원신호를 유지하면서 각 채널에 11 또는 13 ms, 그 두 배, 37 ms의 초기 반사를 더합니다. 이 짧은 효과에는 다른 측정의 잔향 이식이나 실측 감쇠 목표가 필요하지 않습니다.
- `stereo-xtc`는 양귀 목표로 사용할 원 스테레오를 2×2 필터에 직접 보냅니다. `binaural-xtc`는 입력 장면을 먼저 양귀로 렌더링합니다. `upmix-xtc`는 그 앞에 5.0 업믹싱을 넣습니다. 세 경로 모두 `--xtc`가 필요합니다.
- `--headphones`는 최종 스피커 피드마다 양쪽 귀의 응답을 적용합니다. XTC 뒤에서는 두 가상 재생 스피커의 네 경로를 모두 사용합니다. `--preview`는 이 마지막 단계만 합성 모델로 대체합니다. 두 옵션은 함께 쓰지 않습니다.
- `--scene`은 방향별 **가상 장면 BRIR**입니다. `--xtc`는 **재생 시스템 BRIR을 기준으로 미리 설계한 상쇄 FIR**입니다. 원본 측정 BRIR을 상쇄 FIR 자리에 넣지 마세요. 헤드폰에서 가상 XTC를 시뮬레이션하려면 상쇄 FIR과 이에 대응하는 두 가상 스피커의 재생 BRIR을 준비해야 합니다. 이 예제는 상쇄 필터를 설계하거나 개인 측정값을 제공하지 않습니다.

모든 필터 WAV는 입력 한 채널마다 출력 L과 R 한 쌍을 넣습니다. 스테레오면 L→L, L→R, R→L, R→R입니다. 다섯 방향이면 10채널입니다. 각 응답을 같은 길이로 맞추고 시작 지연을 유지하세요. 각각 1–65,536 샘플을 지원합니다. 신호와 필터의 표본화 주파수는 같아야 하며 물리적 방향과 순서 일치는 사용자가 확인해야 합니다.

지원 형식은 32–96 kHz 리틀 엔디언 PCM 16/24/32비트와 IEEE float32 WAV입니다. 입력 1–16채널, 모든 채널 합계 6,400만 샘플까지 읽습니다. 2채널 입력의 채널 마스크는 미지정 또는 FL/FR을 사용합니다. 다채널을 그대로 전달할 때는 원래 순서를 유지하므로 LFE가 있는 자료에는 해당 채널을 어떻게 취급할지 정한 필터를 공급하세요. 예제는 메모리에 전체 신호를 올리며 표본화 주파수를 변환하지 않습니다.

WAV 결과는 별도 자동 감쇠나 클리핑 없이 float32로 저장합니다. 표시한 피크가 1을 넘으면 재생 전에 레벨을 낮추세요. 모든 출력은 기존 파일을 덮어쓰지 않습니다.

## 라이브러리에서 경로 선택하기

```cpp
#include "Listening/Listening.h"

sparc::listening::Audio mix(const sparc::listening::Audio& stereo, unsigned rate)
{
    using namespace sparc::listening;
    Settings settings;
    settings.image = Image::surround;
    const auto route = plan(settings, stereo.size());
    // route.sourceChannels == 2, route.sceneChannels == route.outputChannels == 5
    return render(stereo, rate, settings);
}
```

`plan`은 조합이 맞지 않으면 거절하며 필요한 방향 수와 장면 BRIR, 상쇄 FIR, 재생 BRIR 여부를 반환합니다. `render`에 공급하는 `Audio`는 채널별 배열입니다. 사용하지 않는 필터는 무시하므로 준비된 `Filters`를 여러 설정에서 재사용할 수 있습니다. `render`는 메모리를 할당하고 전체 신호를 처리합니다. 실시간 콜백에서 호출하지 마세요.

## 재생 중에 준비한 경로 바꾸기

[PreparedSwitch.h](../src/core/Listening/PreparedSwitch.h)의 `PreparedSwitch`는 이미 계산한 1–4개 경로를 같은 시각에 읽어 선형 교차 페이드합니다. 모든 경로에 같은 표본화 주파수와 채널 배치(1–16채널)를 사용하세요. 먼저 경로별 처리 지연과 비교 음량을 맞추고 짧은 경로의 끝은 필요에 따라 0으로 채웁니다. 서로 다른 귀 사이의 시간차는 유지하세요. 전환기에서 레벨이나 지연을 자동 보정하지 않습니다.

다음 예제에서는 48 kHz 스테레오 원본과 미리 계산한 스테레오 XTC 결과를 번갈아 재생합니다. 재생 전에 `prepare`를 호출하고, 매 블록마다 `next`에 선택한 경로 번호(원본 0, XTC 1)와 같은 곡에서 읽을 시작 프레임을 넘깁니다.

```cpp
#include "Listening/PreparedSwitch.h"
#include <array>

struct Player
{
    using Audio = sparc::listening::Audio;
    sparc::listening::PreparedSwitch mixer;
    Audio block = Audio(2, sparc::listening::Signal(256));

    bool prepare() { return mixer.prepare(2, 2, 256, 1680, 0); }

    bool next(const std::array<Audio, 2>& paths, std::size_t selected,
              std::size_t offset, std::size_t frames) noexcept
    {
        return mixer.process(paths, block, selected, frames, offset);
    }
};
```

`prepare` 인수는 차례대로 경로 수, 채널 수, 최대 블록 길이, 페이드 길이, 초기 경로 번호입니다. 길이는 프레임 단위입니다. 1,680프레임은 48 kHz에서 35 ms입니다. 전환은 직전 프레임의 혼합 비율에서 시작해 1,680번째 프레임에서 선택한 경로에 정확히 도달합니다. 도중에 다시 바꾸면 현재 혼합 비율에서 새 전환을 시작합니다. 같은 번호를 계속 보내도 전환 시간이 늘어나지 않습니다. `reset()`은 설정을 유지하면서 초기 경로로 즉시 돌아가므로 재생을 멈춘 상태에서 사용하세요.

`process`는 모든 경로의 `[offset, offset + frames)`를 읽고 별도 출력 버퍼의 앞 `frames`만 씁니다. 경로별로 매번 새 블록을 공급하면 오프셋을 0으로 둡니다. 한 스레드가 전환기를 소유하고 경로 순서는 고정하세요. 전환기 자체는 메모리를 할당하거나 잠금을 걸지 않습니다.

`prepare`와 `process`는 실패하면 `false`를 반환하며 기존 설정과 전환 상태, 출력은 유지됩니다. 블록 길이가 0이거나 최대 길이를 넘는 경우, 채널 수나 버퍼 크기가 맞지 않는 경우, 읽을 구간에 무한대나 NaN이 있는 경우 등입니다. 실패한 블록에서는 이전 출력이 반복되지 않도록 호출자가 무음을 내보내세요.

## 업믹싱과 수치 확인

1,024 샘플 창과 256 샘플 간격으로 좌우 성분을 분석합니다. 주파수별 공통 성분을 중앙에 배분하고, 나머지 중 좌우 차이가 큰 성분을 같은 쪽 측면으로 옮깁니다. 한쪽 단독음과 동상음의 현재 방향은 과거의 큰 소리에 끌리지 않게 합니다. 100 Hz 이하의 주파수 빈은 측면으로 보내지 않으며 250 Hz까지 부드럽게 늘립니다. 음원 분리나 악기 종류 판별은 하지 않습니다.

공간·필터 적용 전 `L = FL + (C + SL) / sqrt(2)`, `R = FR + (C + SR) / sqrt(2)`로 복원하도록 전면 잔여분을 계산합니다. 다른 계수의 다운믹스나 실제 방에서의 음압 보존을 보장하지 않습니다. 기본 설정, 48 kHz, 1.5 kHz 정현파 시험의 채널 RMS를 입력 한 채널 대비로 표시했습니다.

| 입력 | 업믹스 전 FL | 업믹스 후 FL | C | SL |
| --- | ---: | ---: | ---: | ---: |
| 같은 좌우 | 1 | 0.25 | 1.06066 | 0 |
| 왼쪽만 | 1 | 0.30002 | 0 | 0.98993 |

[경로 시험](../src/core/Listening/tests/listening.cpp)은 좌우 대칭, 선행 중앙음 직후 작은 단측음, 부호 반전, 네 가지 표본화 주파수와 짧은 입력의 복원, FIR 경로 순서 및 끝부분을 확인합니다. 합성 시험의 최대 복원 오차는 약 6.3×10⁻⁹입니다. 이 결과만으로 청감상 정위, 둘러싸임이나 선호도를 판단하지 않습니다.
