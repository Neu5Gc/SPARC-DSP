# v0.8.1 격리 후보 UI·가속 소크

**실제로 나아진 점**

150%에서 1280×720에 해당하는 853×480 논리 창을 요청하면 기존에는 16개 경로 모두 크기가 달라 실패했다. 수정 후 16개 모두 요청 크기로 열렸다. 작업대에서 숨긴 가져오기 행의 예약을 최대 84 논리 px 줄였고, 작은 창의 공간 구성 본문이 우측 경계를 2px 넘는 문제도 고쳤다. 출력 채널이 없는 장치를 연결됨으로 표시하지 않는다. 실제 콜백과 룸 보정→R14에서 각각 600초를 검사하는 재현 경로를 추가했다.

**아직 안 된 것·제외 및 한계**

실제 Windows 150% 모니터, 작업 표시줄과 네이티브 테두리, 실장치, 청취는 미검증이다. JUCE 오프스크린 검사에서 초기 화면 일부는 스크롤해야 한다. 모든 글리프와 뜨지 않은 다이얼로그의 가독성까지 보증하지 않는다. 장시간 누수 부재나 OS 스케줄링 최악 시간도 보증하지 않는다. 별도 RC의 4모드와 웹 데모는 이식하지 않았다. 본판 반영·게시 없음.

## 1. [기존 개선] 선대조와 선별 결정

CANONICAL_FEATURE_REGISTRY.md와 2026-12-28-night-3persona-ui-audit의 REPORT.ko.md·ui-cleanup.patch를 기준으로 public 112db37 및 night/mimo-siso-public-check d17235b를 대조했다. 감사 패치 원본은 wave38 RC와 시연 웹이다. 두 기준판 사이 세 패치 대상 cpp는 동일했고 ProcessorWindow.cpp의 기존 경로 검사 수정과 860×620 하한을 따로 확인했다. 공개판에 없는 연구 DSP, 세션 토글, 필터를 추가하지 않았다.

|감사 순위|실제 경로 및 판정|
|---|---|
|3|SpatialRendererComponent의 작업대에서 importButton은 숨겨지고 후보가 둘 이상일 때만 목록이 보인다. 내부 폭 619에서 단일 132→48, 복수 132→92, 620~879에서 92→48, 880 이상 48 유지. 장면이 늘어날 수 있어 전체 스크롤 84px 감소를 뜻하지 않는다. 비작업대 가져오기 유지.|
|3 추가|원패치에는 창 하한 수정이 없다. ProcessorWindow 840×400과 SignalWorkbench 본문 경계 교집합을 함께 적용했다. JUCE 폰트·확대율·내비게이션·Phase 6C-1 기능은 유지했다.|
|5·7|JSON 전용 버튼·선택창·확인 후 미적용 표시와 BRIR/ORIR 빈 상태를 한국어로 정리했다. 재적용도 같은 실패 분기를 사용하므로 패키지 읽기 실패로 표현하고 상세 원인을 유지했다. JSON 구문과 스키마 오류 분리, 상태 우선순위 개편은 패치에도 없고 이번 변경에 포함하지 않았다.|
|6|listeningRoom 및 roomListening 세션 선택기가 두 기준판 모두에 없어 툴팁 제외.|
|8|SpatialImpulseImport.h가 실제 반환하는 읽기 중단·비유한 샘플·폴더 부재·파일명 불일치 안내를 반영했다. 검증 로직과 파일명은 유지했다.|
|9|AudioDevicePanelComponent에서 기존 장치 오류가 우선한다. 장치 객체가 있어도 활성 출력 0개면 비작동 상태로 안내한다. 물리 장치 분기는 코드 대조만 했다.|
|1·2·4·10|player.js의 요청 실패·재시도·캐시 보호·경로 문구, HTML 탭 순서·배치·대비는 data 웹 전용이다. 데스크톱에 해당 구현이 없어 제외했다.|

## 2. 레이아웃 검증

세 판의 presetHeight 식과 후보·버튼 배치 코드를 추출해 MSVC /Zs constexpr 정적 검사로 비교했다. 내부 폭 320~1920 정수 전수 × 후보 1·2개, 각 판 3,202조건이다. 버튼 폭 190 이상, 높이 34 이상, 경계와 목록·장면 비중첩을 검사했다. 최대 잔여 간격은 92→12px, 단일 행은 8px다. 초기 정적 검사의 복수 행 예상 간격을 실제 y=52, 높이 34 기준으로 정정했다.

리뷰 앱에서 --ux-lab-review DIR에 --public-check를 붙여 16/16, --public-check --rail-review로 5/5, --dpi-review 단독으로 80/80을 확인했다. DIR은 실행 파일 옆 TestProfile/Review/Screens/Desktop/processor 아래에 둔다. python desktop/tests/CheckDpiReview.py DIR/review-profile.json으로 재검사한다.

16경로 × 840×400·853×480·1280×720(1.5배), 860×620·1920×1080(1배). 기록된 버튼·콤보박스·텍스트 편집기 2,743개 중 초기 부분 노출 19개는 상위 뷰포트에서 스크롤로 전체 표시 가능한 치수였다. 상호 겹침·스크롤 불가 잘림·본문 경계 이탈 0건. 수정 전 64장에 같은 경계 검사를 적용하면 홈과 공간 구성 853·860 폭 4건 실패였다. 스크롤 가능성은 좌표 계산이며 마우스 조작 시험은 아니다. 큰 그래프·패널과 853×480의 project.status 표시 영역(424×332)은 한 번에 전부 보이지 않는다. 이들은 조작 컨트롤 수에 넣지 않았다.

## 3. 오디오 재현 및 판정법

- desktop/build에서 x64 Release 통합 테스트를 앱과 동일한 컴파일 정의와 객체로 다시 링크했다. 로컬 rdcl.rsp 및 rd-options.rsp 사용, cl @rdcl.rsp /DSPARC_GUARD_REVIEW_APP=1 후 link @rd-options.rsp. CTest 밖의 별도 실행이다. SPARC_SOAK=1로 AudioEngineRdIntegrationTest.exe를 실행한다. 실제 audioDeviceIOCallbackWithContext에서 61·83 Hz 스테레오와 기존 합성 BeatBacch 뱅크를 쓰며 375블록마다 적용과 해제를 교대한다.
- desktop_mimo_siso_test.exe --soak은 OutputChainProcessor의 3채널 61 Hz를 SISO·저역 MIMO·결합 순으로 바꾸고 앞 두 출력을 R14 3출력에 전달한다. 교환 직전 기존 hold, 50ms 페이드와 R14 키·활성 전환을 사용했다. 하나의 물리 기기에서 모든 처리를 직렬로 켠 시험은 아니다.
- 각 프로세스는 48 kHz, 128프레임, 예열 3,000블록 뒤 225,000블록(28,800,000프레임, 600개 1초 구간)을 측정한다. 이전 블록 마지막 샘플을 포함해 인접 차분 절댓값 ≥0.005면 실패한다. 이는 지정 신호에 한정된 클릭 판정이다. 별도 128블록에서 첫 블록에 NaN과 ±Inf를 경로별로 주입하고 유한 출력 및 마지막 블록 피크 >0.01을 요구한다. MIMO IIR·FIR과 EQ의 손상 입력은 기존 boundaryChecks로 별도 확인한다.
- CallbackAllocationProbe의 현재 스레드 C++ new·배열·정렬 할당을 센다. 제어부 필터 제작·해제, malloc과 타 스레드는 범위 밖이다. GetProcessMemoryInfo의 WorkingSetSize와 PrivateUsage를 예열 직후 및 이후 100초마다 읽었다. 값은 바이트 단위다.

|경로|전체 실행 초|최대 차분|복구 피크|WorkingSet 시작→끝|PrivateBytes 시작→끝|
|---|---:|---:|---:|---:|---:|
|AudioEngine·BeatBacch|6.11|0.000977816|0.12|185151488→185151488|170881024→170881024|
|SISO/MIMO→R14|10.44|0.00216897 / 0.00357875|0.199959 / 0.114294|22798336→22798336|17936384→17936384|

각 7시점 모두 동일해 두 메모리 지표의 증가가 0 B였다. 두 경로 모두 정상 신호 클릭 0, 비유한 출력 0프레임, new=0. 소크 전 실제 콜백 32/64/128/가변 블록 p99.9는 129.1/125.5/155.5/286.0 µs였다.

## 4. 최종 검증

- MSVC x64 Ninja Release 0.8.0, SPARC_PUBLIC_RELEASE=ON, SPARC_ENABLE_ASIO=OFF, SPARC_GUARD_REVIEW_APP=ON. 개발 중 Windows max 매크로 충돌을 NOMINMAX로 해결했다. 최종 --clean-first 500개 정리 후 오류 0, 기존 경고 있음.
- WindowsTestErrorMode.h의 0x8003 프로세스·스레드 플래그, abort 동작 및 필터의 _exit(3)를 확인했다. 실행 전 Ninja 실행 대상 31개와 별도 통합 테스트의 dumpbin /imports에서 5개 함수 모두 확인했다. 테스트 중 팝업으로 인한 중단 0건이며 OS 전체 창 이벤트를 별도로 수집하지 않았다.
- 최종 비고정 CTest 39/39 PASS 31.72초. 중간 빌드 비고정 AutoRoomCalibrator 45.6 µs(상한 30), CPU14 고정 ReverberantXtc 최대 8782.1 µs로 각 한 차례 탈락했다. 기준이나 테스트 수를 바꾸지 않았다.
- desktop_mimo_siso_test --render 전환 60회, 최대 차분 0.00222966, 클릭 0, new=0, p99 14.1 µs. SPARC_MIMO_RENDER=1 desktop_receiver_test --native-mimo도 실행했다. research/rd-program/audio-guardrail/guardrail.py --profile general --rt-log ui-rt.csv로 dry 대비 siso·mimo·combined와 112db37 native-base(기존 SHA-256 F6C89072…64BE 일치) 대비 native 4/4 PASS. RT 로그는 동일 전환 시험을 공유했다.
- desktop/build의 ui-final-build.log, ui-rd.log, ui-guards.log, ui-ctest.log, ui-engine.log, ui-chain.log, ui-render.log, ui-*.json, ui-rt.csv와 중간 실패 로그는 로컬 검토용이다. 생성 WAV·PNG와 임시 빌드 보조 파일을 제거했다. public 작업 폴더에는 별도 테스트 가드 관련 미커밋 파일들이 보이며 건드리지 않았다. lab·data·일상 실행본 무변경, push·릴리스 없음.
