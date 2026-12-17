# 고개를 돌려 측정한 BRIR을 가상공간과 XTC에 쓰기

각 측정 폴더에 있는 `layout-response.json`과 원본 WAV를 함께 두세요. [prepare_yaw.py](../tools/measurements/prepare_yaw.py)는 머리를 돌린 각도마다 **가상공간의 방향별 응답**과 **전면 두 스피커에서 두 귀까지의 응답**을 분리합니다. Python 3.8 이상에서 별도 패키지 없이 실행할 수 있습니다.

## 측정 폴더 준비

1. 정면 중앙에서 머리 추적의 기준을 한 번 잡습니다. 의자와 마이크, 스피커를 그대로 두고 고개만 돌립니다. 각도마다 기준을 다시 잡으면 한 묶음으로 사용할 수 없습니다.
2. SPARC DSP의 스피커·방 양이 측정에서 직접 인터페이스 출력과 자세 안내를 사용합니다. 좌우 및 앞뒤 이동 목표는 0 cm로 두세요. 왼쪽 회전이 양수입니다.
3. 정면을 포함해 한 자세씩 측정하고 매번 **원본 응답 내보내기**를 실행합니다. 아래 예시는 목표가 −20°, 0°, +20°인 폴더 세 개를 각각 `right`, `front`, `left`로 부릅니다. 실제 폴더 이름이나 인수 순서가 달라도 됩니다.

## 각도별 파일 만들기

저장소 루트에서 실행합니다. `prepared`에는 아직 존재하지 않는 새 폴더 이름을 지정하세요. 전면과 중앙, 양쪽 서라운드를 모두 측정했다면 다음처럼 다섯 방향을 선택할 수 있습니다.

```powershell
python tools/measurements/prepare_yaw.py -o prepared --scene "FL,FR,FC,SL,SR" right front left
```

전면 두 스피커만 사용할 때는 `--scene`을 생략하세요. 다른 배치에서는 입력 음원의 채널 순서대로 스피커 역할을 1~16개 지정합니다. 공개판 업믹싱의 중앙 C는 측정 파일의 FC에 대응합니다. SUB와 LFE는 채널 매핑을 검증하되 방향별 응답에서 제외합니다.

| 결과 | 의미 |
| --- | --- |
| `yaw-index.json` | `poses`를 실측 각도 `yawDegrees` 오름차순으로 나열합니다. `targetYawDegrees`는 목표각이며 `neutralIndex`는 목표 0° 항목의 0부터 시작하는 번호입니다. |
| `pose-01-scene.wav` | 위 세 자세 중 정면의 가상공간용 응답입니다. `sceneRoles` 순서로 각 방향의 왼귀와 오른귀를 차례로 기록합니다. 다섯 방향이면 10채널입니다. |
| `pose-01-front.wav` | 같은 자세의 전면 스피커 실측 BRIR입니다. 채널 순서는 FLL, FLR, FRL, FRR입니다. XTC 설계 입력이나 헤드폰에서 전면 스피커를 재현하는 용도로 사용합니다. |

원본 샘플의 시간, 레벨과 극성을 유지합니다. `sparc_listen`이 읽는 필터는 최대 65,536샘플입니다. 원본이 더 길면 변환을 멈춥니다. 잔향 끝을 잘라도 될 때만 `--frames 65536`을 추가하세요. 모든 각도에서 첫 샘플부터 같은 길이를 보존하며 별도 페이드나 정규화는 적용하지 않습니다. 원본 길이는 `originalSamples`, 저장한 길이는 `wavSamples`로 확인할 수 있습니다.

## 헤드폰용 WAV로 들어 보기

[청취 예제 PR의 빌드](https://github.com/Neu5Gc/SPARC-DSP/pull/7)를 마친 뒤 48 kHz 스테레오 파일을 준비하세요. 예시는 위 다섯 방향을 선택한 경우입니다.

```powershell
$listen = ".\build\listening\Release\sparc_listen.exe"
& $listen stereo.wav front-phones.wav original --headphones prepared/pose-01-front.wav
& $listen stereo.wav left-phones.wav upmix --headphones prepared/pose-02-scene.wav
```

첫 파일은 정면을 본 상태로 두 스피커를 들을 때의 응답을, 둘째 파일은 왼쪽을 본 상태로 다섯 방향을 들을 때의 응답을 사용합니다. 실측에는 이미 머리 회전에 따른 귀별 차이가 들어 있으므로 같은 회전을 한 번 더 적용하지 마세요.

**`--xtc`에는 별도로 설계한 4경로 상쇄 FIR이 필요합니다.** `pose-01-front.wav`의 실측 전달 응답을 그대로 넣으면 상쇄 효과를 얻을 수 없습니다. 다음 예시는 정면 측정에 맞춘 상쇄 필터 `bank-front.wav`를 가지고 있을 때 가상공간 → XTC → 전면 두 스피커 재생을 헤드폰으로 모의합니다.

```powershell
& $listen stereo.wav virtual-phones.wav upmix-xtc --scene prepared/pose-01-scene.wav --xtc bank-front.wav --headphones prepared/pose-01-front.wav
```

이 도구는 각도별 파일을 준비합니다. 추적 장치 연결과 실시간 자세 선택은 호출하는 앱에서 처리합니다. 여러 자세를 미리 렌더링해 같은 시각에 재생할 경우 [PreparedSwitch](https://github.com/Neu5Gc/SPARC-DSP/pull/7)로 전환할 수 있습니다. 가상공간과 XTC에 모두 추적을 적용하려면 같은 시각의 자세로 장면 응답과 그 자세에 맞춰 설계한 상쇄 필터를 선택하세요. 측정 기준과 실제 출력 배치가 일치하는지는 별도로 확인해야 합니다.

## 준비에 실패할 때

마이크 보정을 적용했다면 모든 측정의 `microphoneFR` 표시가 같아야 합니다. 이 표시는 프로필 이름과 보정 방향만 담으므로 같은 이름의 다른 보정 파일을 섞지 마세요. 프로필 이름은 출력 목록에 저장하지 않습니다.

- 각도는 정면을 포함한 2~13개입니다. 목표와 실측은 각각 −180°~+180°에서 같은 순서를 유지하며 인접 간격이 1° 이상이어야 합니다. 한 바퀴 경계에서도 중복을 허용하지 않습니다. 목표와 실측 차이는 2° 이내이며 ±180° 경계를 넘는 측정은 제외합니다.
- 측정 시작 위치의 좌우와 앞뒤는 각각 ±3 cm, 높이는 ±4 cm, 고개 숙임과 기울기는 각각 ±5° 이내여야 합니다. 이동을 따로 측정한 폴더는 함께 넣지 마세요.
- 모든 자세의 배치, 추적 방식, 스피커 역할과 방 좌표, 물리 출력과 좌우 마이크, 트림, 스윕 레벨·대역·시간, 시간 기준과 응답 길이가 맞아야 합니다. 마이크 번호가 없는 자료, 복제된 WAV 샘플, 가상 비교용 자료는 제외합니다.
- 원본은 48 kHz float32 양이 측정 WAV와 `SPARC-layout-response-v1` 목록이어야 합니다. 측정 및 출력 파일에는 개인의 음향 정보가 남습니다. 공유하기 전에 공개 범위를 확인하세요.
