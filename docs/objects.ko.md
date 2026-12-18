# 움직이는 음원을 7.1.4로 믹싱하기

[ObjectScene.h](../src/core/Objects/ObjectScene.h)는 디코딩한 모노 음원과 위치를 받습니다. 예를 들어 자동차가 왼쪽에서 오른쪽으로 움직이면 게임 엔진은 같은 번호의 음원에 다음 위치를 전달합니다. 이 모듈은 장치를 열거나 압축 스트림을 해석하지 않습니다.

## 음원 하나를 왼쪽에서 오른쪽으로 보내기

```cpp
#include <Objects/ObjectScene.h>

using namespace sparc::objects;
bool pan(const std::array<float, 480>& mono, std::array<Bed, 480>& output)
{
    Renderer renderer;
    Positions positions{};
    Samples input{};
    positions[0] = {0, .5f, 0};
    Bed silent{};
    if (!renderer.begin(1, positions, 1) || !renderer.mix(input, silent)) return false;
    positions[0] = {1, .5f, 0};
    if (!renderer.begin(1, positions, 480)) return false;
    for (unsigned n = 0; n < 480; ++n)
    {
        input[0] = mono[n];
        if (!renderer.mix(input, output[n])) return false;
    }
    return true;
}
```

호출 전에 `output`을 0 또는 원래 7.1.4 신호로 채우세요. 출력 순서는 FL, FR, C, LFE, SL, SR, BL, BR, TFL, TFR, TBL, TBR입니다. LFE는 그대로 둡니다. 여러 음원이 겹치면 합이 1을 넘을 수 있습니다. 출력 단계에서 여유 레벨을 확보하세요.

- 각 좌표는 0~1입니다. 오른쪽, 뒤쪽, 위쪽으로 갈수록 값이 커집니다. 귀 높이는 0, 천장은 1입니다.
- `begin`의 첫 인자는 활성 음원 비트입니다. 예를 들어 `1u << 19`는 마지막 음원을 켭니다. 새 음원은 첫 위치에서 시작합니다. 계속 활성인 음원은 지정한 샘플 수에 걸쳐 다음 위치로 이동합니다. 48 kHz에서 480샘플은 10 ms입니다.
- 콜백이 나뉘어도 같은 렌더러를 유지합니다. 마지막 샘플을 섞기 전까지 새 `begin`은 실패합니다. 탐색이나 재접속으로 시간이 끊기면 `reset`을 호출하세요.
- 수평면에서 앞쪽 중앙과 좌우 30°, 90°, 150° 방향을 기준으로 인접한 두 스피커에 분배합니다. 위쪽 네 채널에는 좌우와 앞뒤 비중을 적용합니다. 청취자 중심 반경 20% 안에서는 정면으로 부드럽게 모아 중심을 지날 때 방향이 급변하는 것을 줄입니다. 거리 감쇠와 개인별 귀 응답은 포함하지 않습니다.
- `mix`는 활성 음원의 비정상 값이나 합산 범위 초과를 거부하며 해당 샘플의 출력과 진행 위치를 보존합니다. 위치만 필요하면 `Motion`을 사용하세요.

[자동 시험](../tests/object_scene.cpp)에서 20개 동시 입력, 마지막 음원 재사용, 위치 이동, 채널별 에너지, 잘못된 입력과 초기화를 확인합니다.
