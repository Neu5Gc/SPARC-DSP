# MAT 2.1 입력을 검증하는 방법

[Mat21Input.h](../../src/core/Objects/Mat21Input.h)는 Windows 시험 신호에서 관측한 한 가지 PCM 형식만 읽는다. 입력을 이미 받는 호스트가 [객체 렌더러](../objects.ko.md)에 연결할 때 쓰는 실험용 C++20 모듈이다. 장치를 등록하거나 게임 소리를 가져오는 기능은 포함하지 않는다. 이 문서와 시험은 라이브러리를 사용하는 데 필요하지 않다.

## Windows 앱에서 확인하기

[SPARC DSP](../../desktop/README.md)는 이미 설치된 SPARC Virtual AVR에서 입력을 받는다. ‘재생’ 화면의 MAT 2.1 실험 옵션으로 허용한 신호만 [수신기](../../desktop/apps/processor/Audio/VirtualAvr/Mat21Receiver.h)를 거친다. 수신기는 아래 독립 예제의 출력 믹스를 재사용하지 않고 고정 채널 12개와 최대 20개의 객체 신호 및 위치를 [기존 공간 처리 엔진](../../desktop/apps/processor/Audio/Spatial/SceneRuntime.cpp)에 전달한다. 객체를 들으려면 전면 두 채널만 추출하는 모드 대신 공간 처리를 사용한다.

[수신 시험](../../desktop/tests/ReceiverTest.cpp)은 분할 패킷, 채널 순서, 위치 보간, 손상된 입력과 동기화 소실을 검사한다. [출력 시험](../../desktop/tests/RenderTest.cpp)은 합성 객체 하나를 분리해 실제 7.1.4 렌더러의 좌우 출력 분포와 합산 진폭을 확인한다. 실제 게임의 좌표 규약과 청취 품질은 별도 검증 대상이다.

## 호스트에서 호출하기

스트림마다 수신기 하나를 유지한다. 호스트가 보호 여부를 확인한 뒤 16비트 단어가 리틀 엔디언 순서로 들어 있는 61,440바이트를 주기 경계에 맞춰 전달한다. 보호 여부를 확인하지 못했다면 `unknown`을 전달한다. 보호 상태는 바이트만 보고 판정할 수 없다.

```cpp
#include <Objects/Mat21Input.h>

using Input = sparc::objects::Mat21Input;
struct Stream {
    Input receiver;
    Input::Output audio{};
    bool accept(std::span<const std::uint8_t> period, Input::Access access) {
        return receiver.render(period, access, audio) == Input::Status::ok;
    }
};
```

- 반환값이 참이면 48 kHz에서 960프레임을 얻는다. 각 프레임은 FL, FR, C, LFE, SL, SR, BL, BR, TFL, TFR, TBL, TBR 순서다. 여러 음원이 더해지면 절댓값이 1을 넘을 수 있다. 호스트에서 출력 여유를 확보한다.
- 거짓이면 해당 주기의 출력은 모두 0이고 이전 소리와 위치 이력도 지운다. 호스트는 손실, 탐색, 입력 전환 시 직접 `reset()`을 호출한다. 이 모듈은 주기 사이의 누락이나 재전송을 검출할 수 없다.
- 12 kHz LFE를 네 위상으로 보간하고 다른 채널을 64샘플 늦춰 맞춘다. 정상 종료 때만 `Input::Tail tail{}; receiver.finish(tail);`로 128프레임을 회수한다. 입력과 같은 길이로 저장하려면 처음 64프레임을 건너뛰고 꼬리의 앞 64프레임까지 쓴다.

## 근거와 한계

| 대상 | 확인한 범위 |
| --- | --- |
| 고정 채널 | 자체 생성한 시험음 녹음 4개, 10 ms 블록 47,966개에서 채널 순서, 극성, 크기, 시간 정렬을 대조했다. LFE는 녹음에 있는 12 kHz 표본 시점에서 비교했다. 원본 녹음은 동봉하지 않는다. |
| 동적 음원 | 합성 입력으로 20개 동시 합산, 두 음원 분리, 이동, 무음 뒤의 시작을 시험한다. 실제 게임에서 슬롯 순서, 방향, 높이, 보조 필드의 의미는 미확인이다. |
| 오류 | 두 블록의 길이와 CRC, 채널 배치, 지원하는 제어값을 확인하고 둘 중 하나라도 실패하면 20 ms 전체를 거부한다. CRC는 출처를 인증하지 않는다. |

[SpatialAudioLab의 공개 관측 기록](https://github.com/barralutz/spatial-audio-lab/blob/main/docs/TECHNICAL_NOTES.md#resultado-mat-21-y-primer-extractor-712)을 참고했다. 좌우와 앞뒤 코드는 0~62, 높이는 32~62를 각각 0~1로 변환해 패닝에 사용한다. 이 값의 물리적 거리나 공식 렌더러와의 일치는 확인하지 않았다. 각 10 ms 구간에서 PCM 전체가 0인 슬롯은 비활성으로 본다. 보조값은 4, 3, 31 조합만 허용한다. 마지막 슬롯이 중앙에 있고 무음인 경우에 한해 녹음에서 관측한 4, 0, 0도 허용한다.

## 시험과 후속 확인

```sh
cmake -S . -B build -DBUILD_TESTING=ON
cmake --build build --config Release --target mat21_input_test object_scene_test
ctest --test-dir build -C Release -R "mat21_input|object_scene" --output-on-failure
```

[자동 시험](../../tests/mat21.cpp)은 메모리에서 시험 신호를 만든다. 실제 동적 신호를 검증할 때는 한 음원을 앞, 오른쪽, 뒤, 왼쪽, 위로 이동시키며 원래 위치와 출력 채널별 에너지를 비교한다. 두 번째 음원은 다른 주파수로 고정해 슬롯이 바뀌거나 음원이 섞이는지도 확인한다. 결과를 공유할 때는 환경과 측정값을 적고 원본 게임 오디오나 장치 식별자는 제외한다.
