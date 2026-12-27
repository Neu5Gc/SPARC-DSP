# 0.8.1 마감 · Virtual AVR 128탭 sinc

**실제로 나아진 점**　c687e2e 대비 일반 16레인 p99 69.60→32.45 µs(−53.4%), p99.9 86.05→38.00 µs(−55.8%). MAT 32레인은 118.65→50.15 µs(−57.7%), 147.20→60.40 µs(−59.0%). 양쪽 모두 두 지표 각각 5/5 승리. 출력 SHA-256 일치, new=0, 정상 입력 클릭 0.

**아직 안 된 것·폐기 및 한계**　AVX-512F를 지원하는 이 PC의 큐 단독 결과다. 콜백 전체의 가속률, 다른 CPU, 실기 전송·청취 및 네이티브 DPI는 검증하지 않았다. 기존 경로를 쓰는 CPU와 부분 창의 가속은 목표에 포함하지 않았다. 첫 프로파일의 합성 입력 경계가 1,024프레임 어긋나 생긴 13개 단차는 입력의 다음 시작점을 맞춘 후 기준선부터 재측정했다. ABBA 세트 제외는 없었다. 비유한 입력을 강제로 넣은 PcmBoundaryTest의 0.005 이상 단차 54건은 기준선과 동일하게 남는다.

## [기존 개선] 선대조와 1순위

- CANONICAL_FEATURE_REGISTRY의 공간·XTC 채택 경계를 유지한다. V081_FINAL_SPRINT_OPT_REPORT에서 앱 직접 호출이 확인되지 않았던 LowLatencyPartitionedConvolver와 별개다. public 112db37 대비 c687e2e의 PcmQueue::push에는 비유한 PCM 방어가 이미 추가돼 있다. 이를 유지한 c687e2e를 A로 삼았다.
- desktop/apps/processor/Audio 아래 Engine/AudioEngine.cpp:3109 콜백에서 3235·3253 VirtualAvrInput::read → VirtualAvr/VirtualAvrInput.cpp:82 queue.pull → VirtualAvr/PcmQueue.h의 128탭 보간. 리시버가 동작할 때 실행한다.
- 같은 콜백 3648 OutputChainProcessor::render → Routing/OutputChainProcessor.cpp:424 → desktop/src/core/Routing/LowbandMimoCorrection.cpp:216 → MimoConvolver::process. FIR은 256샘플 분할을 사용한다.
- 128프레임 사전 측정 p50/p99/p99.9는 2입력×4출력 512탭 FIR 커널 18.3/19.7/25.3 µs(8경로 각 계수 .0001, 4,000블록), 일반 큐 51.6/58.7/71.3 µs(12,000블록). 비교한 두 부하에서 더 비싼 큐를 선정했다. 모든 앱 모드의 병목 순위를 의미하지 않는다.
- MSVC x64 전용으로 CPUID 최대 leaf, OSXSAVE·AVX, XGETBV(0) 마스크 0xe6, AVX512F를 초기화 시 확인한다. 완전한 창에서만 noinline 함수가 채널 8개씩 double로 처리한다. 위상 보간, 탭 순서, fade, 메타데이터, 드리프트, 큐 경계, 비유한 방어를 유지했다. 전역 ISA 옵션, 클래스 인스턴스 크기, 기존 테스트 및 상한 변경 없음.

## CPU 비고정 ABBA × 5

MSVC x64 /O2 /MD /EHsc /std:c++20 /DNDEBUG. 각 실행마다 리셋 후 48 kHz, 5,120프레임 선입력. 채널 c와 프레임 i에서 0.15 sin(2π ((i(c+3)) mod 5120)/5120). 128프레임씩 push 후 32개 출력 포인터와 장면 버퍼로 pull한다. 준비 512블록 뒤 12,000블록, steady_clock으로 pull만 측정. 정렬 인덱스 11879·11987. 세트별 A 두 값과 B 두 값의 평균을 비교하고 상단은 각 10회 중앙값이다. 표는 p99/p99.9/최대 µs다.

|레인 · 세트|A|B|B|A|
|---|---|---|---|---|
|16 · 1|80.5/91.7/396.1|33.8/38.2/72.9|31.9/36.9/453.7|67.5/84.4/359.6|
|16 · 2|68.6/83.8/563.9|32.2/36.6/345.6|31.8/38.1/321.4|76.7/93.2/610.9|
|16 · 3|69.3/84.6/414.9|32.7/37.9/58.7|31.2/36.5/479.8|67.6/84.1/527.5|
|16 · 4|69.9/85.1/515.5|33.8/40.5/112.8|31.9/37.9/55.6|71.7/87.0/448.8|
|16 · 5|64.3/87.7/347.8|36.6/46.9/468.7|34.8/41.1/48.5|80.8/92.2/510.3|
|MAT 32 · 1|131.1/154.7/499.4|50.8/64.0/183.0|50.4/63.1/419.3|136.6/163.0/570.0|
|MAT 32 · 2|111.7/135.4/573.8|50.9/61.1/476.4|45.6/56.6/442.9|114.5/147.4/568.2|
|MAT 32 · 3|132.8/164.1/511.2|54.3/63.8/524.6|44.2/54.3/417.8|126.0/165.3/733.3|
|MAT 32 · 4|121.6/147.0/553.9|49.9/61.6/295.7|51.0/59.7/303.5|107.7/132.5/372.9|
|MAT 32 · 5|107.3/132.1/624.6|45.2/53.2/408.0|42.4/49.5/100.6|115.7/145.1/528.9|

최대는 일반 610.9→479.8 µs, MAT 733.3→524.6 µs. 개별 실행 최대가 항상 감소하진 않았다. 정상 연속 신호 최대 단차 0.00331423 / 0.00625988, 절대 단차 >0.05 건수 0. 이상 입력은 주기 내 (40,1), (1024,2), (5119,3)에 NaN, +Inf, −Inf를 주입해 두 구성 모두 최대 단차 0.02825906. 측정 구간 블록·채널·샘플 순 float32 PCM SHA-256은 다음과 같다.

|조건|A와 B 공통 SHA-256|
|---|---|
|일반|`6bb80c2dca99ac679686820f27acaa8b32d701fba290fc021b3f68d31cf79331`|
|일반 이상|`943fe1545677a58eb675463c776ebb34070adef2221a3487cb508e7373656e67`|
|MAT|`4d7a70bc9fedf2ed3d3015bf12a36c4487bc91659aec62478e5fe8f3a8379511`|
|MAT 이상|`e9989496443f339bc1915ac859f4826b9604c3d9ba1a85b52892b1e64eb57876`|

별도 mt19937(581) 가변 1~400프레임·링 순환·EOF·이상 입력 시험에서 176,674프레임의 전 채널 PCM과 장면 필드가 A, B, 강제 폴백에서 일치했다. 이 PC에서 wide=1 확인. 임시 벤치도 WindowsTestErrorMode.h 포함 및 PE 검사 후 실행했다.

## 최종 검증

- MSVC 14.51 x64 Ninja Release 전체 --clean-first. SPARC_PUBLIC_RELEASE=ON, SPARC_ENABLE_ASIO=OFF, SPARC_GUARD_REVIEW_APP=ON. 오류 0건. 0.8.1 리허설 후 소스 0.8.0 복원. 별도 AudioEngineRdIntegrationTest도 이번 앱 오브젝트로 재링크했다. PE 32/32 SetErrorMode, SetThreadErrorMode, _set_abort_behavior, SetUnhandledExceptionFilter, _exit 확인.
- CPU 비고정 CTest 39/39 PASS(31.47초). AudioEngineRdIntegrationTest 32/64/128/가변 p99.9 각각 105.30/111.90/128.90/241.00 µs, 모두 new=0. DspBoundaryTest 13경로 bad=0, new=0.
- PcmBoundaryTest 4,849샘플 정상 A/B steps=0, SHA-256 `ca1a90389a42fe95a5624634b37835c5534140d48e4bbf51ed59fd1d2d3db16d`. 오염 입력은 A/B 모두 bad=0, new=0, peak 0.107333, steps=54. 이 단차 검출 기준은 정상 전환 클릭 검사와 다르다.
- 60회 전환 peak 0.2, maxStep 0.00222966, clicks=0, new=0, p99 14.5 µs. guardrail.py --profile general 4/4 PASS. 공통 전환 RT 로그로 dry 대비 siso/mimo/combined 및 native-base 대비 native를 검사했다. 4개 모두 기존 WAV와 바이트 일치. 큐 자체는 위 별도 PCM 비교로 확인했다.
- 빌드본과 ZIP 해제본 각각 오프스크린 public 16/16, rail 5/5, DPI 80/80. CheckDpiReview.py 각 2,743컨트롤, 스크롤 19, 오류 0.
- desktop/build/SPARC-DSP-0.8.1-win64-portable.zip 7,291,687 B, SHA-256 `2973d1e06b87db185464a40f971db4292e5b3dd6d5824298d054573d6717ca26`. EXE `9fa67a2865c0420e698c3ad37cfe13db5bb2fa66de619897b9fce05dd8179f30`. 기존 ZIP은 .zip.c687e2e로 보존했다.
- EXE·LICENSE·고지문·CRT 4개 CRC 및 SHA-256 7/7 일치. audit-rc.py 기준 유출 0건. RIFF 두 건은 공개 기본 WAV, 이메일 형태 문자열은 공개 SOFA 파일명이다. 표식 검사는 임의 인코딩까지 보장하지 않는다.
- 검토 근거는 격리 desktop/build/closing-* 로그 및 JSON에 남겼다. 임시 벤치·WAV·PNG·해제본은 정리했다. 원본·일상 실행본 수정과 push·게시 없음.
