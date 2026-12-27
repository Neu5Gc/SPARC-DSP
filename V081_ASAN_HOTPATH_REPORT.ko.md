# MSVC ASan 전수 검사와 R14 실시간 지연 대결

**실제로 나아진 점** — R14의 AVX2 커널 한 곳을 채택했다. ASan 종료 후 같은 프로세스에서 3·5·7출력을 블록마다 교대했을 때 p95는 10.4–17.8%, p99.9는 4.1–12.5% 단축됐다. 두 지표 모두 18/18회 개선됐고 전체 출력이 비트 동일했다. new=0, Release 39/39, 시간 판정을 분리한 ASan 39/39, general 4/4와 R14 추가 1건을 통과했다.

**아직 안 된 것·폐기 및 한계** — 원래 시간 제한을 적용한 ASan은 28/39였다. 메모리 오류 진단은 없었지만 ASan은 일반적인 미초기화 값 사용이나 모든 경쟁 상태를 검출하지 못한다. 별도 엔진 시험의 일시 실패와 병행 부하에서의 꼬리 지연 변동이 남았다. 가상 룸 후보는 폐기했다. 실기·실청, 무부하 밖에서의 지연 보장, 모든 경로의 무결성을 주장하지 않는다.

## [기존 개선] 대조 범위와 변경

CANONICAL_FEATURE_REGISTRY.md, V081_DSP_AUDIT_BRIR_RELAX_REPORT.ko.md, desktop/CMakeLists.txt, WindowsTestErrorMode.h, DspBoundaryTest.cpp, DynamicVirtualRoomProcessor.cpp, R14BoundedXtcRenderer.cpp, AnchorXtcRenderer.cpp의 실행 경로를 대조했다. 일반 공개판 112db37의 같은 R14 커널과 직전 경계 보강판 c84884b를 구분했다. 모든 수치의 A는 c84884b이다.

R14BoundedXtcRenderer::convolve의 기존 AVX2 분기에서 한 계수를 32프레임 대신 64프레임에 공유한다. 8개 벡터 누산기를 독립적으로 진행한다. 각 샘플의 채널·탭 순서와 FMA는 같다. 128프레임 블록이 64의 배수인지 컴파일 시 검사한다. 마지막 벡터는 i=64, k=0에서 이력의 마지막 8개 값만 읽는다. 가장 이른 읽기는 taps−959=1이다. 스칼라 경로, ISA 조건, 유한값 치환, 필터 인증, 384프레임 전환과 메일박스, 헤더와 ABI는 유지했다.

## MSVC ASan

- Visual Studio 18 Community x64 14.51.36231, Ninja, JUCE 8.0.12. desktop/build-asan의 CMAKE_CXX_FLAGS_RELEASE에 /O2 /DNDEBUG /Zi /fsanitize=address, EXE 링크에 /DEBUG:FULL /INCREMENTAL:NO를 사용했다. ASAN_OPTIONS=abort_on_error=0:halt_on_error=1:symbolize=1. C++ 계측이며 C 전용 파일과 외부 DLL의 모든 접근을 검사하지 않는다.
- WindowsTestErrorMode.h의 0x8003, SetThreadErrorMode, _set_abort_behavior(0,…), SetUnhandledExceptionFilter → _exit(3) 경로와 각 PE의 함수 참조를 실행 전 확인했다. ASan PE에서는 clang_rt.asan과 __asan_report 참조도 확인했다. 벤치도 같은 WindowsTestErrorMode.cpp를 링크했다. custom new 계수기 충돌이나 제외는 없었다.
- **원본 c84884b 39종 실행, 28 PASS / 11 FAIL, 588.02초**. RobustPoseTracker, DualPath, Fine32, Anchor, UnifiedRd, BeatBacch, DynamicVirtualRoom, AutoRoomCalibrator, Reverberant, UnifiedNextGen의 시간 판정 10건과 workbench의 2초 제한 1건이다. 예를 들어 UnifiedRd는 12,000블록에서 p99.9 8,300.7 µs, 클릭 0, new=0이었다. DspBoundaryTest, desktop_dsp_transitions, desktop_pcm_boundaries, desktop_loader_boundaries, desktop_mimo_siso와 R14는 원본 판정 그대로 통과했다.
- **채택 코드의 메모리 검사**는 빌드 폴더 안 임시 테스트 사본으로 실행했다. 위 10종과 BayesianHrtfSelector의 시간 상한만 분리하고 앱 경로·레이아웃 대기는 2초에서 30초로 늘렸다. 테스트의 샘플 수와 오디오·할당 검증은 유지했다. 앱은 16 MiB 스택과 짧은 격리 경로를 사용했다. 중간 실행에서 Nearfield 마감 초과, Auto 보정 마감 초과, 앱 영수증 누락 및 중복 실행 잠금이 있었다. Nearfield는 기존 시간 조건 그대로 단독 실행했다. 최종 CTest -j 7은 39/39 PASS(155.41초), 제외 0건이었다. ASan의 OOB·UAF 등 진단은 0건이었다. 재현된 메모리 결함이 없어 별도 결함 회귀 테스트는 추가하지 않았다.
- 별도 AudioEngineRdIntegrationTest는 원본 ASan에서 32프레임 예산 비율 8.014로 중단됐다. 예산만 분리한 첫 실행은 wet/fine 차이 검사에서 실패했다. 같은 바이너리 재실행에서 해당 검사와 32·64·128·가변 블록 전체가 new=0으로 통과했다. 이 간헐 실패의 원인은 확정하지 못했다. Release 시간 기준을 ASan 결과로 대체하지 않았다.

## Release 정면 대결

DspBoundaryTest의 13개 fixture를 이용해 steady_clock으로 호출 전후를 측정했다. 정상 입력 500블록 예열 뒤 12,000블록, 128프레임(MultiRate만 32), 콜백 내 구성 변경 포함. 4회 스크리닝에서 p50이 가상 룸 72.5–73.0 µs, R14 35.0–35.5 µs로 가장 컸다. 모든 앱 조합의 순위는 아니다.

CPU 14 고정, ABBA 4세트에서 각 구현 8회 측정한 분위수의 중앙값(µs)이다. A와 B는 같은 fixture·컴파일 옵션을 썼다. 가상 룸 후보는 블록 내 자세와 예측 속도가 변하지 않을 때 직전 필터를 재사용했다.

| 경로 | p50 A→B | p95 A→B | p99.9 A→B | 판정 |
|---|---:|---:|---:|---|
| R14 3출력, 활성·우회·범위 밖 요청 | 35.3→29.1 | 41.15→35.10 | 44.75→38.60 | 두 분위수 모두 8/8 개선 |
| 가상 룸 1소스, 거리 변경 | 74.6→70.9 | 76.65→72.95 | 84.55→83.20 | p99.9 4/8 개선, 폐기 |

R14 SHA-256 dcd663319737c73f323cdbf940e9daded30da688f74bb9ab0aff4bdb49e985b3, 가상 룸 0a87f780dde332109fa1a401e7a32d21853aa7a214cf4c58e862825a872e18b2. 각 A/B의 출력은 같고 new=0이었다.

### 960탭 전체 활성, process 단독

48 kHz, 128프레임, 4셀, 계수 (i % 17 − 8) × 0.00002, LCG 초기값 42, 3블록마다 key[0] = 1.5 + 1.4 sin(0.017 k)로 갱신했다. 구성 변경은 할당 감시에 포함하고 지연 측정에서는 제외했다. 출력별 500블록 예열과 16,000블록 측정, 최근접 순위 p95와 p99.9를 사용했다. 두 차례의 별도 프로세스 ABBA 각 4세트에서 3·5·7출력 모두 p95와 p99.9 중앙값은 단축됐다. 첫 실험의 p99.9는 각각 42.8→38.15, 66.3→58.1, 89.15→84.3 µs였다. 두 번째는 71→61.25, 114→106.2, 97.95→92.5 µs였다. 개별 승수는 각각 6·6·4/8과 4·6·6/8에 그쳤다.

같은 프로세스에서 직전 구현을 별도 클래스 이름으로 빌드하고 새 Release 라이브러리와 함께 링크해 블록마다 AB→BA 순서로 6회씩 재검사했다. 출력 전체를 블록마다 memcmp로 확인했다. ASan 병행 부하에서는 3출력 p99.9가 48.8→49.4 µs로 소폭 악화됐고 5·7출력도 72.85→72.6, 108.8→106.35 µs로 차이가 작았다. OS 선점과 다른 작업이 있는 상태의 최악 지연 단축을 보장하지 않는다.

ASan 종료 뒤 같은 조건을 다시 측정했다. 각 출력 수에서 p95와 p99.9가 각각 6/6회 개선돼 채택했다. 최대치의 중앙값은 세 조건 모두 증가했으므로 최악값 개선으로 해석할 수 없다. 각 셀은 6회 중앙값(µs)이다.

| 출력 | p50 A→B | p95 A→B | p99.9 A→B | 최대치 A→B |
|---|---:|---:|---:|---:|
| 3 | 36.00→29.50 | 36.95→33.10 | 48.45→46.45 | 274.0→294.35 |
| 5 | 59.65→48.85 | 61.55→51.45 | 78.00→73.20 | 784.2→1186.4 |
| 7 | 82.95→68.60 | 85.25→70.05 | 90.20→78.95 | 331.5→335.1 |

SHA-256은 출력 채널 순으로 인터리브한 측정 구간의 float32 전체에 대해 계산했다.

- 3출력 8e1a98c8a7458429c766d0e0ea5320ec632602db8f09d3df5852c2ad5c241597
- 5출력 6d68fdfc4474aeff8ce290f0b384ccadf32d0fb604a7507dbda67f70c157f329
- 7출력 49ef950408b00823a4481f59dfba58fc83e068e61681d38fbf014e6327b5e293

## 최종 게이트

- desktop/build MSVC x64 Ninja Release --clean-first 500파일 정리 후 빌드 종료 0. 기존 컴파일 경고는 남았다. 0.8.0, SPARC_PUBLIC_RELEASE=ON, SPARC_ENABLE_ASIO=OFF, SPARC_GUARD_REVIEW_APP=ON. 테스트·리뷰 앱·통합 32 PE 가드 확인.
- CTest 39/39 PASS(31.52초), --public-check 16/16, --rail-review 5/5, hardwareConnected=false. AudioEngineRdIntegrationTest 32·64·128·가변 블록 p99.9 103.5·146.4·153.9·300.8 µs, new=0.
- desktop_mimo_siso_test --render, SPARC_MIMO_RENDER=1 desktop_receiver_test --native-mimo. 60전환, 최대 스텝 0.00222966, 클릭 0, new=0, p99 13.9 µs. guardrail.py --profile general은 dry 대비 SISO·MIMO·결합, native-base 대비 native 4/4 PASS. 모두 이전 WAV와 바이트 동일하다. 전환 RT 기록은 네 파일 공통이다.
- 추가로 3출력 R14의 L/R WAV를 A 대비 B로 검사해 general PASS. 해당 RT 기록은 보수적으로 p99.9를 p99 상한으로 사용했다. 중앙 채널 포함 전체 출력의 동일성은 위 해시로 확인했다.
- 격리 desktop/build 아래 night-asan-tests.log, night-asan-final.log, night-memengine2.log, night-pairs-idle.log, night-ctest.log, night-engine.log, night-switch.log, night-*.json 및 public-check.json, rail-review.json에 로컬 근거를 남겼다. 임시 ASan 트리, 벤치 소스·실행본·raw·WAV·미채택 후보는 제거했다. 공개판·연구판·데이터·일상 실행본 수정, push 및 릴리스 없음.
