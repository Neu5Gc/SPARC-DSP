# 내장 멀티채널 플레이어 실앱 통합 · 2026-12-28

**실제로 나아진 점** — [아예 신규] 장치 입력이 없는 실앱 AudioEngine 콜백에서 5.1 및 7.1.4 파일을 재생한다. WAV, FLAC, MKV 8개 조건에서 채널 순서, 실제 시크, 미터 폭, 공간 그래프 입력과 출력 신호를 확인했다. CPU 비고정 CTest 40/40, 화면 16/5/80, general 8/8 통과. 기존 룸·XTC 통합 시험의 3개 출력은 기준 실행 파일과 바이트 단위로 일치했다.

**아직 안 된 것·한계** — 격리 RC다. WASAPI Exclusive·ASIO 실기, 실청, 사용자 파일 선택 대화상자의 수동 조작, 영상 재생·A/V 동기는 검증 범위 밖이다. FFmpeg 실행 파일이나 DLL을 포함하지 않는다. 설치된 외부 프로그램을 별도 프로세스로 사용하며 재배포 시 선택한 FFmpeg 빌드와 코덱의 라이선스를 별도로 검토해야 한다. 네 기존 모드의 모든 장치 조합을 보장하지 않는다.

## 기준판과 입력 계약

- 공용 기준표 CANONICAL_FEATURE_REGISTRY와 2026-12-28 야간 audioengine-proto 및 e2e-stream-spatial 원본을 확인했다. public 112db37과 db0cc95의 Audio/Engine은 동일했다. 장치 패널은 출력 0채널 방어 변경을 유지했다. 작업 위치는 db0cc95에서 만든 feat/builtin-player-51-714-rc다. public의 별도 테스트 변경 20건은 그대로 두었다.
- 기준 AudioEngine.h 108의 0~3 값·초기 선택을 유지하고 filePlayer=4를 추가했다. 장치 패널에서 ‘파일 재생 · 5.1 / 7.1.4’와 ‘열기’를 선택한다. 기존 장치 행에서 처음부터 재생, ±10초, 정지를 선택한다. 모드만 저장하고 파일 경로는 저장하지 않는다.
- 기준 AudioEngine.cpp 1768, 1874, 3896의 활성 폭·라우팅 컴파일·사전 할당을 사용한다. 워커가 폭을 확인하면 엔진 타이머가 장치 재준비 경계를 사용한다. 3109 이후 측정 대체 신호가 우선한다. 기존 물리 복사 분기 앞에서 파일 신호를 받아 입력 미터, frontEndRuntime, 공간 그래프로 전달한다. Virtual AVR 전용 16/32레인 및 MAT 메타데이터 경로는 사용하지 않는다.
- 같은 PCM을 물리 입력 복사 함수에 넣은 경우와 정상 구간 마지막 블록이 비트 일치했다. 같은 함수의 null 입력은 무음이고 파일 경로는 null 입력에서 전 채널 신호를 공급했다. 이 차이가 채택 근거다. 기존 렌더러의 음질이나 처리량 향상은 주장하지 않는다.

## 지원 범위와 검증

- 48 kHz RIFF WAV PCM16/24/32, float32 직접 읽기와 _fseeki64 시크를 구현했다. 검증 WAV는 PCM16과 float32다. 다른 레이트의 WAV와 압축·컨테이너 입력은 FFmpeg로 48 kHz 변환한다. FFMPEG 절대 경로, PATH, freac 설치 폴더 순으로 찾는다. MKV는 첫 오디오 트랙만 읽는다. 단일 12ch FLAC은 지원하지 않는다. 동기 6+6 FLAC은 파일 이름 자연순으로 앞·뒤 6레인을 연결하고 길이가 다르면 오류 처리한다. 두 파일의 시계나 시작 오프셋을 보정하지 않는다.
- 12채널은 FL FR FC LFE BL BR SL SR TFL TFR TBL TBR 순서를 가정해 SPARC의 측면 우선 순서로 바꾼다. 위치 마스크 없는 PCM도 이 규약을 전제로 한다. 5.1의 마지막 두 채널은 SL/SR 슬롯을 쓴다. 12ch PCM MKV의 1초 시크에서 밀리초 타임스탬프 반올림으로 12샘플 오차를 발견했다. 첫 패킷 길이와 밀리초가 일치하는 경계로 -ss 이동 후 잔여 샘플을 제거했다. 가변 패킷, 불연속 PTS와 임의 코덱의 샘플 정밀도는 미확인이다.
- 워커 1개, 16,384프레임 SPSC, 4,096프레임 프리롤, 세대별 폐기, 960샘플 반코사인 페이드, finiteSample을 적용했다. 시크 시 직전 출력값을 감쇠한다. 장시간 공급 고갈 시 무음이 생긴다. 제어 스레드는 재시작 전 이전 디코더 종료를 기다린다.
- desktop_builtin_player는 실제 AudioEngine에 합성 6ch WAV/FLAC/FLAC MKV, 12ch WAV/PCM MKV/동기 FLAC 두 개, 6ch NaN·Inf WAV 및 96 kHz FLAC을 공급한다. 128프레임 콜백, 0·48,000프레임 시크, 빠른 파일 교체, 317프레임 EOF와 링 게시량을 제한한 고갈·복구를 시험했다. 실제 장치 대신 테스트가 라우팅 계획과 합성 공간 그래프를 준비한다.
- 최종 CTest 1,189콜백 p99 57.2 µs, 캡처 포함 1,947콜백 p99 77.4 µs. 콜백 new=0, 비유한 출력 0, 채널 불일치 0. 정상 구간 PCM 허용 오차 1e-7 FS, 96 kHz 왕복은 2e-4 FS. 정상 합성파 입력의 인접 차 0.01 FS 초과 0건. 고의 이상값 조건에는 이 차분 판정을 적용하지 않았다. 실시간 마감 보증이나 모든 전환 실청 판정은 아니다.
- MSVC x64 Ninja Release 0.8.0, JUCE 8.0.12, SPARC_PUBLIC_RELEASE=ON, SPARC_ENABLE_ASIO=OFF, SPARC_GUARD_REVIEW_APP=ON, BUILD_TESTING=ON. 최종 오류 0, 기존 경고 있음. WindowsTestErrorMode.h의 0x8003, 스레드 모드, abort 비활성화, 예외 _exit(3) 소스와 앱·테스트 PE 32/32의 관련 심벌을 확인했다. 초기 긴 개체 경로 문제는 CMake 대상명 rdapp으로 해결했다. 로컬 MSVC 한글 포함 경로 추적 누락으로 증분 빌드에서 DPI 종료 3이 발생해 앱 소스 개체를 재생성했다. 헤더 변경 후 이 환경에서는 전체 재빌드를 권장한다.
- CPU 비고정 CTest **40/40** (34.56초), public-check **16/16**, rail-review **5/5**, dpi-review **80/80** (CheckDpiReview.py 2,743개, 스크롤 19, 오류 0). 오프스크린 기존 화면 검사다. AudioEngineRdIntegrationTest new=0, DynamicVirtualRoomProcessorTest 12,000블록 new=0, late=0, 클릭 0, 주입 9 검출. SISO/MIMO 전환 60회 클릭 0, 최대 차분 0.00222966.
- guardrail.py --profile general --block 128 --rt-log **8/8 PASS**. ① 12ch MKV의 공간 그래프 입력 L/R 96,000프레임 대 독립 생성한 페이드 기준 WAV, 최대 오차 0. ②~⑤ dry 대비 siso, mimo, combined와 기존 native-base 대비 native에 공통 60전환 로그를 사용했다. ⑥~⑧ 기준 워크트리의 AudioEngineRdIntegrationTest.exe를 격리 복사해 같은 SPARC_WAVE9_CAPTURE=1로 생성한 reference, personal, seats와 신규 출력을 각각 비교했다. 세 쌍 모두 원시 f32 일치. 플레이어 WAV 검사는 최종 장치 출력 전체에 대한 검사가 아니다.

## 재현과 인계

desktop에서 위 옵션으로 구성하고 cmake --build build, ctest --test-dir build --output-on-failure를 실행한다. build/apps/processor/AudioEngineRdIntegrationTest.exe 단독은 기존 통합 시험이며 --builtin-player는 신규 시험이다. SPARC_PLAYER_CAPTURE=1로 신규 시험을 실행하면 작업 디렉터리에 player.wav와 player-ref.wav가 생긴다. 두 파일과 캡처 콜백 로그의 new, p99_us, budget_us(2666.66)로 general을 검사한다. 검사 후 임시 WAV·FLAC·MKV·PNG·f32와 기준 실행본 복사본을 제거했다. 로컬 빌드와 JSON·로그는 검토용으로 Git에서 제외했다. 본판 반영, push, Release는 하지 않았다.
