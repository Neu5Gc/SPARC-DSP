# v0.8.0 출력 MIMO와 개별 보정 검증

**개선** — 기준 커밋 `112db37`에서 재현한 공개 검사 15/16을 **16/16**으로 복구했다. 같은 4지점 합성 측정을 본판 설계기에 넣었을 때 물리 FIR의 최악 주 경로 프리링잉이 **−39.796 → −40.355 dB**로 줄었다. 최악 지점의 크기·위상 RMS 오차도 감소했다. Release 빌드 오류 0건, CTest **35/35**, 오디오 가드 **4/4 PASS**.

**한계** — 48 kHz 오프라인 합성 측정과 실제 앱의 장치 미연결 경로를 검증했다. 실청·실기 및 다른 방 전체에 대한 보장은 없다. −40 dB는 이번 두 주 경로의 회귀 기준이며 여유는 최소 0.355 dB다. 독립적으로 공진을 이동한 조건에는 −1.401 dB 잔차가 남았다. 첫 비고정 실행은 기존 BeatBacch 전환 p99.9가 31.3 µs로 30 µs를 넘어 34/35였다. 동일 기준으로 테스트 프로세스만 CPU 14에 고정한 최종 실행은 9.1 µs, 35/35였다. 운영 프로세스와 시스템 설정은 바꾸지 않았다.

## 1. 메뉴와 진단의 불일치

[기존 개선] `ProcessorApplication.cpp::ReviewCapture`가 마지막 프레임에서 읽는 진단은 `ProcessorWindow.cpp::advanceReviewRouteCheck`에서 실패했다. 2번째 단계에서 실제·예상 페이지 모두 12, legacy 탭 2, 내부 탭 4, 알림 0, 선택·활성 true였다. `SignalWorkbench.h::layoutFunctions`는 출력 행렬을 보정 메뉴의 전용 화면으로 표시하며 `outputSections[2]`를 항상 숨긴다. 기존 판정은 이 내부 식별 버튼에도 일반 탭 가시성을 요구했다.

- 프로그램 이동은 `navigateWorkbench(page,false)`로 편집기를 열지 않는다. 이제 숨은 섹션의 선택·활성, 표시된 보정 메뉴의 선택, 활성 복귀 버튼과 영역, 상태 문구, 기존 호스트 및 인라인 편집기의 비표시를 함께 요구한다. 페이지·소유 탭·알림·파일 동작·별칭 검사는 유지했다.
- 이 수정 뒤 8단계는 통과했지만 860×620 측정 검사에서 두 화면이 실패했다. 폐기된 `studio.sweep.expert`와 분리된 구형 컨트롤을 탐색하고 있었다. 실제 Studio 준비 → 다음 → 측정 → 이전을 따라 두 화면의 설정, 레벨 확인, 대역, 시작, 상태, 탐색 버튼을 검사한다. 캡처를 실행하지 않는다. 여섯 측정 경로가 모두 통과했다.
- `WorkbenchRoute.cmake`에서 실제 앱의 16개 경로와 별도 `--rail-review` 5개 경로를 모두 실행한다. 후자는 사용자가 출력 MIMO를 열었을 때 실제 인라인 편집기가 활성화되는지도 검사한다. 두 검사 모두 `hardwareConnected=false`. 최종 영수증에서 MIMO 단계 1·4·6(0부터 시작)은 `taskVisible=false`, `matrixPresentation=true`, `canonicalPredicatePassed=true`였다.

## 2. 보정이 적용되는 위치

- 개별 보정은 `StagedRoomCorrectionComponent`와 `FilterDesignComponent`가 `RoomCorrectionApplyRequest`를 쓰고 `RoutingComponent`가 검증·적용한다. 일반 출력은 각 채널의 DSP·컨볼루션을 사용한다.
- 물리 행렬은 `PlaybackOutputController::prepareSelectedMatrix → OutputMimoRuntime::prepare → AudioEngine::installMatrixCorrection`을 거친다. 출력 ID, 주 출력 포함 여부, 48 kHz, 블록 크기, 라우팅 리비전, 음량 하강 완료, 물리 스피커 XTC 충돌을 검사한다.
- `OutputChainProcessor::render`는 행렬 소유 행에서 기존 모노 PEQ와 FIR를 건너뛴다. 외부 행에는 모노 처리를 유지하고 행렬 지연만 정렬한다. 물리 장치 응답 보정과 보호는 그 뒤 한 번 적용한다. 기존 개별 룸 FIR가 자동으로 행렬의 고역 필터로 이식되지는 않는다.
- `LowbandMimoCorrection`의 IIR은 저역 행렬 합을 저역 통과시켜 주 입력에 더한 뒤 출력별 DirectEQ를 통과시킨다. FIR는 `Native/Solve.cpp::realize`에서 저역 보정과 지연된 주 입력을 더하고 해당 출력 DirectEQ를 컨볼루션해 한 번에 굽는다. 중복 적용 플래그도 준비 단계에서 거부한다.
- 기본 설정은 저역 25 Hz부터 지원 상한 120 Hz까지이며 78~120 Hz에서 목표 가중치가 감소한다. DirectEQ의 기본 설계 범위는 700 Hz~16 kHz다. Fsiso가 모든 주파수를 두 개의 상보 필터로 나누거나 120 Hz부터 개별 보정을 보장하지 않는다. 저역 필터 꼬리와 120~700 Hz의 실제 응답은 설계별로 확인해야 한다.

## 3. 동일 입력 비교와 채택 근거

`NativeMimoTest`의 2×2, 65 Hz 감쇠 공진, 훈련 3지점과 보류 1지점으로 설계했다. 저장 후 다시 읽은 계수를 실제 프로세서에 넣고 각 입력에 단위 임펄스를 주어 8,192샘플에서 주 출력별 10 log10(최대 절댓값 이전 에너지 / 피크²)을 계산했다. −300 dB는 0의 표시 하한이다.

| 물리 FIR 설계 | 왼쪽 / 오른쪽 사전 에너지 dB | 최악 크기 RMS dB | 최악 위상 RMS ° | 최대 행 이득 dB |
|---|---:|---:|---:|---:|
| 112db37 | −39.796 / −44.371 | 0.644032 | 4.05209 | 5.74434 |
| 채택 | −40.355 / −44.829 | 0.637561 | 3.98939 | 5.74358 |

`Native/Optimizer.cpp::configure`에서 물리 FIR 주 경로에 한해 저역 기저와 DirectEQ를 결합한 주 도착 전 구간의 에너지 이차항을 기존 목적함수에 더했다. 기존 정규화와 기저 변환을 그대로 적용한다. 지연, 출력 보호, 적격 판정, 실시간 연산은 유지한다. IIR은 양쪽 −300 dB, 크기 0.71248 dB, 위상 8.6241°로 동일했다. 주 경로 시작을 기준 지연까지 미룬 실험은 0.838808 dB와 8.37388°로 악화되어 폐기했다. 부분 지연도 왼쪽 −39.578 또는 −36.309 dB로 탈락했다.

### 실제 출력 체인의 세 조건

`MimoSisoTest.cpp`는 같은 3출력 체인의 첫 두 채널에 60 Hz 공통 모드 +6 dB, 2.5 kHz +3 dB의 합성 방을 가정한다. SISO는 실제 모노 PEQ, MIMO 단독은 DirectEQ가 항등인 저역 행렬, 통합은 주파수 응답을 포함한 행렬이다. 행렬 동작 중 모노 PEQ를 남겨 두어 이중 적용을 검출한다. 세 번째 채널은 모노 PEQ 유지 여부를 확인한다. 이는 설계기의 성능 비교와 별개로 경로별 효과를 분리하기 위한 고정 계수 시험이다.

| 조건 | 60 Hz 잔차 dB | 20 Hz~20 kHz RMS dB | 공진 이동 시 RMS dB | 이동 시 최저 dB | 가산 오차 |
|---|---:|---:|---:|---:|---:|
| SISO | 6.00001 | 1.00536 | 0.98868 | −0.349 | 0 |
| MIMO | 0.00173 | 0.96540 | 0.94808 | −1.399 | 8.46e−9 |
| 통합 | 3.32e−8 | 1.98e−8 | 0.27557 | −1.401 | 2.26e−9 |

180개 로그 주파수와 60 Hz에서 공통·차동 복소 응답을 검사했다. 기준 방은 역필터와 일치하므로 통합 잔차가 수치 오차 수준이다. 63 Hz와 2.4 kHz로 이동하고 Q와 이득을 바꾼 방에서는 완전 상쇄되지 않는다. 세 조건의 프리링잉은 모두 −300 dB였다. 선형 처리만 사용했고 가산 오차는 1e−6 미만이다. 보호기가 작동하는 과입력이나 임의 신호의 수학적 선형성을 보증하지 않는다.

## 4. 실행과 재검증

- Windows x64 MSVC 19.51, Ninja Release, JUCE 8.0.12, Eigen 3.4.0. `desktop`에서 `cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DSPARC_PUBLIC_RELEASE=ON -DSPARC_ENABLE_ASIO=OFF -DBUILD_TESTING=ON`에 로컬 JUCE_DIR, SPARC_EIGEN_DIR를 지정한 뒤 `cmake --build build`, `ctest --test-dir build -C Release --output-on-failure`를 실행한다. 기존 33건에 `desktop_mimo_siso`와 `workbench-route-context-check`를 더했다.
- `desktop_mimo_siso_test --render`는 48 kHz 128프레임, 61 Hz, 진폭 0.2에서 전체 우회·SISO·MIMO·통합을 60회 교체한다. 실제 음량 램프로 하강 후 공개하고 50 ms 전환 뒤 우회 샘플 일치를 확인한다. 3채널 인접 샘플 차이 ≥0.005를 클릭으로 센 결과 최대 0.00222966, 0건이었다. 준비·소멸은 제어 측에서 하고 공개·리셋·렌더·회수에서 스레드별 C++ new 0건이었다. 별도 렌더 실행 p99 14.3 µs, 예산 2666.66 µs. 실제 장치 가청 시험은 포함하지 않았다.
- `AudioEngineRdIntegrationTest`는 Release 앱의 컴파일 설정과 링크 입력을 재사용해 Main 객체를 테스트로 교체하고 콘솔로 링크했다. 32/64/128/가변 블록 p99.9는 116.0/135.9/142.1/277.4 µs, 모두 new=0, 원복 0.125였다.
- 빌드 디렉터리에서 위 렌더와 환경변수 `SPARC_MIMO_RENDER=1`을 지정한 `desktop_receiver_test --native-mimo`로 2초 float32 WAV를 생성한다. 공용 `guardrail.py --profile general`에서 dry.wav 대비 siso/mimo/combined.wav에 전환 측정 rt.csv를 함께 넣어 3/3 PASS. 별도로 같은 시드의 본판 FIR 렌더 native-base.wav 대비 native.wav도 PASS. 네 검사 모두 이벤트 0건이다. 본판 렌더는 동일 테스트의 WAV 출력을 사용해 최적화기만 112db37로 되돌린 격리 빌드에서 얻었다. 원본 SHA-256은 `F6C8907259C50BA2FDDEDA4AF8536268AB2DD2BFA9B616EEC29E620C932664BE`, 수정본은 `999CB85887DFA3DDC21B0D2EF97097B227617C876EF6BAAEE9707F9237F8DF4C`다.
- 로컬 증빙은 Git 제외 `desktop/build/`의 baseline.json, public-check.json, rail-review.json, Testing/Temporary/LastTest.log, ctest-release.log, engine.txt, compare.txt, reference.txt, native-final.txt, WAV 및 검사 JSON에 유지한다. 경로 정보가 포함된 앱 영수증은 배포하지 않는다. 본판 작업 트리와 실행 중인 앱은 변경하지 않았으며 원격 게시도 하지 않았다.
