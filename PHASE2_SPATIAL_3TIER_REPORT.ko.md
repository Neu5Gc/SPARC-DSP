# 2단계 공간음향 통합 검증

## 변경과 한계

후단을 먼저 선택해 렌더링 경로를 정하고, 방향 ID로 전면 두 채널을 확장한다. 1점 Omni 응답을 세션에 보존하고 직접음과 방의 음색을 제어한다. 기존 프로젝트는 선택이 없을 때 과거 경로를 유지한다. 공개판에 병합하지 않은 격리 브랜치다.

- **적용 한계**는 고정 48 kHz, 전면 FL/FR 필수, 가상 방향 수는 활성 배치에 종속된다는 점이다. 21방향 전체에는 combined 배치와 해당 응답이 필요하다. 부족한 외곽 방향은 같은 쪽 가까운 스피커로 모은다. 실측 밖의 고도는 연속 HRTF 모델의 추정이다.
- **검증 한계**는 합성 입력과 장치 없는 앱 시험이다. 개인 방 자료·게임 중 장치·실청·외부 배포는 사용하지 않았다. 청취 우위나 NN 업믹싱, 위치 추정, 다점 룸 코렉션, 커플러 신규 보정의 완료를 의미하지 않는다.
- **연구판과 차이**가 있다. 개인 측정에서 최적화한 Steering.inc는 가져오지 않았다. 연구 설계의 측정 전 진폭·위상 가중치를 주파수별로 정규화해 사용한다. 따라서 시연 v4와 같은 소리라는 보장은 없다.

## 사용과 상태

1. 청취 컨트롤에서 원본 그대로를 유지하거나 원본 방 정돈 또는 HRTF 새 방을 선택한다. 가공할 때 A 스튜디오 모니터, B 균형 청취실(기본), C 파필드·잔향 위주를 선택한다.
2. 가공에는 청취점 Omni 직접음 구간을 분리한 Hz/dB 두 열 TXT 또는 CSV가 필요하다. 125 Hz부터 8 kHz까지 옥타브 중심 ±¼옥타브에 각각 한 값 이상 있어야 한다. 1 kHz 기준 상대 레벨만 세션에 저장한다. 새 방에서 실측 꼬리를 선택하면 방향별 원본 BRIR도 필요하다.
3. XTC는 FL/FR 한 쌍 또는 앞단의 양귀 렌더 결과를 받는다. 업믹싱은 2ch 음악, 멀티채널 음악, 영화에 각각 기본 확장량의 100%, 82%, 68%를 쓴다. A 정면 앵커+측면 확장과 적극 포위를 제공한다. 고급에서 포위량을 50~100%로 조정한다. 직결은 헤드폰 BRIR 또는 물리 출력 채널로 연결한다.
4. 버전 1 listeningPlan은 SpatialConfiguration 안에 저장한다. SpatialSession에서 작업 중인 초안과 설치된 그래프를 구분한다. PosePort는 기존 ListenerPose와 단조 시각(ns)을 공유한다. 좌표는 전방 +X, 좌측 +Y, 위 +Z, 단위 m다.

## 구현 근거

- Enveloping21chUpmixer는 1024점 변환에 128프레임 홉을 사용한다. EnvelopingBus가 나머지 베드·객체·LFE를 같은 1024샘플(21.33 ms)만큼 지연시킨다. 새 선택이 없는 세션의 DualPathUpmixer를 보존했다.
- OmniRoom은 양귀에 공통인 7개 피킹 필터로 보정한다. 각 밴드 이득은 −6~+2 dB로 제한한다. Harman/Toole의 반사 음색과 Griesinger의 명료도·포위감 관점을 참고해 직접음 이후 3~6 ms와 55~80 ms에서 반사·후기 이득을 전환한다. 계수는 이 구현의 설계값이다. 단일 FR만으로 유익한 반사를 개별 판별하지 않는다.
- 새 방은 SOFA 또는 연속 HRTF와 기존 방향별 초기반사 합성기를 사용한다. 양귀 공통 피크를 기준으로 실측 꼬리의 시간과 크기를 맞춘 뒤 30~50 ms 구간에서 교차 전환한다. 꼬리를 끄면 합성 후기장을 쓴다. 구 3대역 FDW를 사용하지 않는다.

## Release 검증 · 2026-12-28

기준 커밋 `1e287b81794bfa9c8b453d0ce53dc91315f6aa64`에서 분기했다. 빌드 디렉터리 `build/final`에 실행 증거와 검토용 검증 래퍼를 남겼다. 모두 Git 제외다.

| 항목 | 결과 | 실행 근거 |
|---|---|---|
| MSVC 14.51 x64 Ninja Release | BUILD_TESTING·SPARC_PUBLIC_RELEASE·SPARC_GUARD_REVIEW_APP ON, SPARC_ENABLE_ASIO OFF, 종료 0, 빌드 오류 0 | full-config.log, full-build.log, rebuild.log |
| 실행 전 가드 | 제품·테스트 PE 33/33, 최종 SHA-256 재대조 일치 | pe.tsv |
| 비고정 단일 순차 CTest | 44/44, 36.05초 | ctest.log |
| AudioEngineRdIntegrationTest | new=0, 비정상 입력 방어 및 복구 | engine.log, player.log |
| 장치 없는 앱 검사 | public-check 16/16, rail-review 5/5, DPI 80/80, 2,747개 컨트롤 오류 0 | public-check.json, rail-review.json, dpi-check.log |
| 기존 WAV 회귀 | general 9/9 PASS | audio.json, 각 -guard.json |
| 신규 WAV 비교 | general 2/2, spatial 2/2 PASS, 이벤트 0 | plan-general.json, plan-spatial.json, tidy-general.json, tidy-spatial.json |
| 기존 단일 EQ | SpatialPostEq.cpp 변경 0줄, 동일 blob `c1de22ba099b5e1f7fdfa5a26f37d089982499eb` | git diff 1e287b8 HEAD -- '*SpatialPostEq.cpp' |

PE 확인은 WindowsTestErrorMode.h의 SetErrorMode, SetThreadErrorMode, _set_abort_behavior, SetUnhandledExceptionFilter, _exit를 dumpbin /imports로 전수 대조했다. CMake 컴파일러 식별용 파일 4개와 JUCE 빌드 도구 juceaide는 제품·시험 대상에 포함하지 않았다. 래퍼도 프로세스 오류 모드 0x8003을 설정했다. 브라우저와 화면 제어를 사용하지 않았다.

### 비교 결과와 재현

- `desktop_listening_plan`에서 실제 ListeningControls 선택과 세션 왕복, 잘못된 프리셋 거부를 검사했다. 종전 설정에 새 키가 없으면 기존 동작을 유지한다.
- `desktop_enveloping21`에서 동일한 2초 합성 스테레오를 DualPath와 신형 A에 공급했다. 외곽 채널 합산 에너지 비는 **+4.08 dB**, 신형 p99 **195.5 µs**(128프레임 예산 2,666.7 µs), new=0이었다. 정렬 후 고정 2ch 투영으로 비교했다. 실제 청취 공간에서의 분리도나 선호도와는 다른 지표다.
- `desktop_omni_room`에서 합성 4 kHz +4 dB 편차가 +1.12 dB로 줄었다. 입력 0.1인 후기 펄스의 A/B/C 출력은 0.0251/0.0603/0.0946이다. 실제 SpatialGraph에서 원본, 정돈, 실측 꼬리 결합, 21방향 SOFA 모델을 137프레임으로 처리했고 모두 new=0이었다. 원본과 B 정돈의 2초 WAV를 비교했다. 새 방의 절대 출력은 SOFA와 실측 레벨 차이에 따라 달라진다. 새 방과 원본의 등음량 실청은 남아 있다.
- 과거 Wave9 기준에서 reference와 personal의 오디오 바이트는 동일하다. seats는 이전 본판 검증과 같이 96,000프레임 중 383프레임이 달랐다. 최대 절대 차이는 0.02703이고 general을 통과했다.
- 개발 중 첫 증분 빌드에서는 구조체 변경 전 오브젝트가 남아 native_mimo와 xtc가 실패했다. 빈 디렉터리의 전체 빌드에서 해소됐다. 추가 그래프 검사에서 LFE에 실측 꼬리를 요구하던 문제도 수정했다. 변경한 소스를 다시 링크하고 가드를 재검사한 뒤 전수를 통과했다. 테스트 기준은 완화하지 않았다.
- 같은 로컬 환경에서 워크트리 루트를 작업 경로로 두고 NumPy가 있는 Python으로 `python -B build/final/verify.py ct dpi audio guard plan compare`를 실행한다. guardrail은 공용 research/rd-program/audio-guardrail/guardrail.py와 128프레임 RT 로그를 쓴다. 별도 배포판에서는 desktop CMake의 위 설정으로 빌드하고 가드 점검 후 CTest에서 신규 세 항목을 실행할 수 있다.
