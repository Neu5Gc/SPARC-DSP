# v0.8.1 격리 RC 잔여 실시간 DSP 병목

**실제로 나아진 점**　가상 룸의 AVX-512 필터 한 곳을 개선했다. CPU 비고정 ABBA × 5에서 가상 룸 p99 중앙값은 210.95→184.95 µs(12.3% 감소), p99.9는 248.90→220.90 µs(11.2% 감소)였다. 두 지표 모두 5세트 전승이다. 이 경로를 쓰는 가변 블록 NextGen도 p99.9가 369.25→331.35 µs(10.3% 감소)였다. 가상 룸과 NextGen 네 조건에서 출력이 비트 단위로 일치했다.

**아직 안 된 것·폐기 및 한계**　4프레임 시안은 첫 측정 가상 룸 p99.9가 238.1→242.0 µs로 늘어 폐기했다. 채택한 2프레임 구현도 NextGen 가변 블록 단발 최고치는 661.8→692.5 µs로 늘었다. 32프레임과 가변 조건의 p99.9는 각각 한 세트에서 졌다. 별도 PCM 수집 중 룸 마감 초과 1건과 엔진 32프레임 단발 예산 초과를 관측했다. 단발 지연 개선은 보장하지 않는다. #19·#20의 과거 스파이크 원인은 추적하지 않았다. 단일 PC의 합성 입력 기준이며 다른 CPU 실기, 개인 BRIR, 장치 연결, 실청과 네이티브 DPI는 미검증이다. 공개 반영·배포는 하지 않았다.

## [기존 개선] 선정 근거

research/CANONICAL_FEATURE_REGISTRY.md 및 V081_AUTOCAL_REVERB_OPT_REPORT.ko.md를 대조했다. 공개 112db37 대비 격리 3eff681의 DynamicVirtualRoomProcessor.cpp는 FiniteAudio 입력 복사를 추가했다. 이 기준선과 원본 테스트를 유지했다. UnifiedRdPipeline은 테스트에서 tracker→upmix→Fine32→Anchor를 묶는다. UnifiedNextGenPipeline은 NextGenStereoPipeline::processSpace에서 128프레임마다 니어필드와 가상 룸을 함께 실행한다. 가변 호출(32/63/128/257/512/33/92, 장면 경계 절단)은 룸을 여러 번 처리할 수 있다.

초기 계측은 CPU 비고정, 시간 단위 µs다. 독립 테스트와 포함 구간이 섞여 있어 행 간 합산은 불가능하다. Anchor는 RD 내부 setConfig와 process를 감쌌다. RD 전체 시간에는 이 추가 시계 읽기가 포함된다.

|3eff681 경로|블록 수|p99|p99.9|최대|
|---|---:|---:|---:|---:|
|NextGen 가변|3582|346.5|357.3|434.3|
|DynamicVirtualRoom|12000|204.2|238.1|726.7|
|NextGen 128|4096|104.7|121.6|409.4|
|NextGen 32|16384|100.6|117.2|133.3|
|NextGen 64|8192|88.2|107.6|331.1|
|UnifiedRd|12000|90.4|108.4|406.4|
|AnchorXtc|12000|42.4|50.4|361.9|
|NearfieldDistance 16음원|16000|34.9|45.9|311.2|

## 구현과 정면 대결

DynamicVirtualRoomProcessor.cpp의 filterWide에서 인접 두 프레임에 같은 계수 벡터를 사용한다. 프레임 쌍의 32탭당 명시적 계수 로드를 8→4로 줄였다. 실제 캐시 미스는 측정하지 않았다. Fine32의 384탭 분할 누산과 Balance의 192탭 순차 누산 각각에 대해 FMA 순서와 수평 합산, 보간, 출력 간격을 유지했다. 마지막 읽기도 기존 마지막 프레임과 같다. noinline 경계와 CPUID·OSXSAVE·XGETBV 검사, AVX2·스칼라 경로, 헤더와 상태 크기에 변경이 없다. 현 CPU에서 lanes=16 확인. 전체 탭과 입력을 난수로 채운 별도 비교도 두 규격 각각 4096회 비트 동일했다.

MSVC x64 /O2 /Ob2 /MD /std:c++17. WindowsTestErrorMode를 연결하고 PE imports를 확인한 임시 테스트 사본에 NextGen·RD p99(올림 순위)와 별도 PCM 저장을 추가했다. 룸은 기존 보간 백분위를 썼다. 정식 측정에서는 PCM 저장을 끄고 매번 새 프로세스로 룸→NextGen 순서로 실행했다. 블록 수와 상한은 유지했다. 각 열은 실행별 지표 10개의 중앙값이며 최고치는 10회 전체 최대다. 세트 승수는 ABBA 안의 A 두 값 평균보다 B 두 값 평균이 작은 횟수다.

|경로|p99 A→B|p99.9 A→B|최고치 A→B|세트 승수 p99 / p99.9|
|---|---:|---:|---:|---:|
|가상 룸|210.95→184.95|248.90→220.90|605.3→540.0|5 / 5|
|NextGen 128|98.00→86.60|115.10→108.15|435.6→427.5|5 / 5|
|NextGen 32|86.70→74.80|108.15→94.95|477.7→422.5|5 / 4|
|NextGen 64|89.85→76.85|112.15→98.95|448.0→425.3|5 / 5|
|NextGen 가변|344.95→299.70|369.25→331.35|661.8→692.5|5 / 4|

직접 변경한 룸의 세트별 p99.9 단축은 27.10 / 51.00 / 26.60 / 31.56 / 8.75 µs이며 인접 A/B 10쌍에서도 모두 개선됐다. 가변 NextGen은 10쌍 중 9쌍에서 개선됐다. 모든 실행 new=0, 클릭 0. 룸은 late=0, 양성 대조 클릭 9건 검출. 별도 float32 전량 SHA-256은 다음과 같다.

- 룸 3,072,000샘플 63c07a3bd6e58175eaa3ee6397ef36bf0e1f15972c54363f19276a0949bd8f27
- NextGen 조건별 1,048,576샘플 0d95300251d3b99046fa3b0ec03fe29dcc9cf8b28ce31aad8b8d09eb9fc03bd1

## 클린 빌드와 검증

- 첫 빌드의 Windows.Media.Audio.h 누락은 임시 INCLUDE에 SDK cppwinrt를 추가해 해결했다. MSVC x64 Ninja Release, SPARC_PUBLIC_RELEASE=ON, SPARC_ENABLE_ASIO=OFF, SPARC_GUARD_REVIEW_APP=ON. 0.8.1 리허설 --clean-first 전체 빌드 종료 0, 소스 0.8.0 복원. WindowsTestErrorMode.h와 연결 대상, dumpbin imports 32/32 확인.
- CPU 비고정 ctest -V -j 1 39/39 PASS(33.15초). #17 p99 229.90, p99.9 247.01, 최대 505.40 µs. #19·#20 p99.9 8.2 / 7.0 µs. DspBoundaryTest 비유한 출력 0, Virtual bad=0/12288, new=0. AudioEngineRdIntegrationTest 32/64/128/가변 new=0. 첫 실행 32프레임 최대 1542.7 µs로 블록 예산을 넘겼고 p99.9는 411.7 µs였다. 재검사 네 조건 p99.9는 134.4 / 157.2 / 208.9 / 287.4 µs였다.
- 클린 코어 재링크 PCM도 위 두 해시와 일치했다. 첫 별도 룸 PCM 수집에서 p99.9 454.92 µs, 최대 2929.1 µs, late=1로 실패했다. 같은 실행 파일 재검사에서 310.80 µs, 최대 606.7 µs, late=0이었다. 이후 원본 룸 테스트 5회 연속 60,000블록에서 late=0, clicks=0, new=0, p99.9 245.0~287.5 µs, 최대 629.1 µs였다. 초과 원인은 확정할 수 없다.
- guardrail.py --profile general 4/4 PASS. SISO·MIMO·combined는 dry.wav, native는 기존 native-base.wav 대비 검사했다. 동일 전환 로그 60회, 클릭 0, new=0, p99 16.8 µs. 이 4건은 룸 전용 검사가 아니며 룸은 위 전량 PCM과 클릭·비유한 검사로 확인했다.

## 격리 포터블

desktop/build/SPARC-DSP-0.8.1-win64-portable.zip 7,290,214 B, SHA-256 c4e10e9dc809406a82c86e84d2867bd71fd46f8c285123e6d4cc4cd13d31c988. 기존 ZIP은 .zip.3eff681로 보존했다. 빌드 및 해제본 EXE 모두 0.8.1, SHA-256 7c5f1f19bbeadbbb2e391376d81497cc94c5ffba9933e46684287cdf3a02380a.

양쪽 오프스크린 public-check 16/16, rail-review 5/5, dpi-review 80/80, hardwareConnected=false. CheckDpiReview.py 각각 2743컨트롤, 스크롤 19, 오류 0. EXE·LICENSE·THIRD_PARTY_NOTICES.md·MSVC 14.51 x64 CRT 4개만 포함했다. ZIP CRC와 원본·ZIP·해제본 바이트 7/7 일치. 개인·작업 경로 및 토큰 표식 검사에서 유출 검출 0건. 내장 WAV 2개는 공개 기본 파일과 같고 FLAC/Ogg/HDF·SOFA 표식 수는 이전 ZIP과 같다. 임의 인코딩까지 보장하지 않는다.

근거는 격리 desktop/build/top- 접두사의 base, first, two, abba, kernel, config, build, guards, ctest, engine, parity(실패 포함), recheck, repeat, render, native, audit 로그와 rt.csv 및 오디오·화면 JSON이다. 임시 측정 프로그램·스크립트·생성 WAV·PNG·해제본은 정리했다.
