# DSP 입력 경계 감사와 실측 BRIR 제약 완화 대결

**실제로 나아진 점** — 같은 13개 DSP 경로에서 비유한 출력 프레임 합계가 217,590/285,180에서 0으로 줄었다. 별도 Virtual AVR PCM 리샘플러의 오염도 384/4,849에서 0으로 줄었다. 정상 신호는 두 시험 모두 SHA-256이 일치했고 콜백 new는 0이었다. 기존 MasterFlagship은 출력에서 결함을 재현하지 못해 수정하지 않았다.

**아직 안 된 것·폐기 및 한계** — 저역 보정량 분리와 직접음 1/3옥타브 평활은 실측 적격이 각각 0/5였다. 저역 안은 합성 방도 두 개 모두 탈락했다. 두 실험은 제거했고 설계기와 적격 조건, 배포 필터는 유지했다. 손상 PCM을 0으로 치환할 때 0.005 이상 스텝 54건이 남았다. 정상 전환 시험과 별개이며 손상 신호의 청감 복원은 미해결이다. 실제 다좌석 측정, 장치 및 실청, sanitizer 검사는 하지 않았다. 이산 입력 시험으로 모든 UB나 모든 전환의 무클릭을 보장할 수 없다.

## [기존 개선] 기준 대조

기준표와 직전 V081_REAL_BRIR_FUZZ_REPORT.ko.md를 읽고 public 112db37(O), 격리 4d396a9(N)의 process·setConfig·입력 이력, Mimo/Native의 Dataset·Filters·Optimizer를 대조했다. 아래 13개 모듈과 PCM 큐, MIMO 런타임, 공간 EQ의 해당 원본은 O와 N이 같다. O의 C++ 소스를 Git 객체에서 따로 컴파일해 새 시험을 적용했다. N의 BeatBacch 방어와 기존 설계 개선은 유지했다. 새 알고리즘이나 별도 청취 모드를 넣지 않았다.

## 실시간 경계

DspBoundaryTest의 48 kHz 시험에서 어느 한 출력이라도 비유한 프레임을 한 번 센다. 가변 크기는 0·1·16·32·64·128·512·4096에 각 12회, 고정 API는 규정된 hop으로 96회 호출했다. 크기를 인자로 받는 R14는 128만, Master2는 1~128, 두 Planar와 Master는 32·64·128만 수락하는지 확인했다. 고정 포인터 API에 짧은 배열을 넘기지 않았다. 처음 네 블록에 NaN, +Inf, −Inf, float 최저 양의 서브노멀을 차례로 주입하고 이후 이력까지 관찰했다. 비유한 입력만 이력·에너지 누적 전에 0으로 대체한다. VocalLock의 NaN ambience도 직전 설정을 유지한다.

|경로|수정 전 비유한|검사 프레임|정상 최대 인접 차이|
|---|---:|---:|---:|
|R14Bounded|1,219|1,536|0.0039601|
|Reverberant|75|58,188|0.0009900|
|MasterFlagshipV2|2,892|2,892|0.0028096|
|MultiRate 48 kHz|257|3,072|0.0001625|
|MasterFlagship|0|2,688|0.0009900|
|AsymmetricRoom|1,225|2,688|0.0020360|
|MultiListener3Person 7출력|527|2,688|0.0020417|
|SpeakerHeadphoneBridge|58,188|58,188|0.0013025|
|VocalLock|58,188|58,188|0.0006500|
|DualPath|12,288|12,288|0.0038962|
|AutoCalibrationProcessor|58,188|58,188|0.0013000|
|NearfieldDistance|12,287|12,288|0.0036764|
|DynamicVirtualRoom|12,256|12,288|0.0003172|

- 정상 입력은 진폭 0.025 사인, 채널별 인접 차이 절댓값 0.005 이상을 검출했다. R14 활성·범위 밖 키, 잔향 뱅크 1↔0.25, Master2 위치 이탈, 브리지 모드, 보컬 및 가상 거리 ±10⁶, 니어필드 거리 0.3↔3 m와 좌우 극단을 포함한다. 고정 뱅크 모듈은 연속 처리했다. DualPath의 잘못된 방위각, 보정 프로필의 무한 이득, 니어필드의 잘못된 거리·방향 거부도 확인했다. 콜백 안의 일반·배열·정렬 new를 계수했다. 오프라인 인증·객체 생성·제어 스레드 준비와 malloc 직접 호출은 계수 범위 밖이다.
- 수정 후 전 행 비유한 0, 정상 스텝 초과 0, new 0. 정상 float32 1,204,080개를 프레임·채널 순으로 기록했다. O 및 수정판 SHA-256 `74b4a65510c95d54d4b5227f14ba79d6ad069fca64ff0eee773f6108895fee49`.
- PcmQueue의 128탭 sinc 보간은 세 오염 샘플 각각을 128프레임으로 확산했다. push 때 큐 내부 PCM만 정리해 메타데이터·위상과 원본 프레임을 유지했다. 정상 4,849샘플 SHA-256 `ca1a90389a42fe95a5624634b37835c5534140d48e4bbf51ed59fd1d2d3db16d`. 단일 PCM 레인, 초기 프라임 및 가변 pull 시험이다. MultiRateXtcRenderer는 레이트별 FIR이며 실제 클록 보간은 이 큐에서 수행한다.
- LowbandMimoCorrection의 IIR·512탭 FIR과 SpatialEqCascade는 기존 실패 시 무음 계약을 유지했다. 8크기 × 5입력, 각각 24,245프레임에서 비유한 출력 0. 유효하지 않은 블록은 false와 전체 무음을 확인했다. MIMO는 케이스마다 reset했다. 오프라인 AutoRoomCalibrator와 CorrectionEq의 실시간 대응 경로는 각각 AutoCalibrationProcessor와 출력 체인의 PEQ다.

## C++ 설계 대결 28회

v4 manifest에서 WAV 20개의 SHA-256을 확인했다. LR001·H1562는 (66,6)(67,7), CR1은 (6,66)(11,71), Surrey A·B는 (12,24)(13,25)를 좌우 열로 배치했다. 각 쌍의 귀 순으로 p0~p3을 만들고 p3은 보류했다. 첫 12,288프레임과 after.onset+96 종료, 48 kHz, 직접 FIR 1,024탭, 물리 FIR 16×96, 800회, 정칙화 0.02, 464+256 샘플 지연, 120 Hz 지원 상한을 유지했다. NativeMimoTest의 기본 및 보류석 300→330 Hz 방도 같은 DesignJob으로 실행했다.

- O는 112db37의 Dataset.cpp·Filters.cpp·Optimizer.cpp를 직접 링크했다. N은 4d396a9다. A는 N의 Optimizer makeSeat에서 120 Hz 미만의 복소 목표 잔차 y를 0으로 두었다. 그 대역의 추가 보정을 억제하는 비용이며 FIR 출력의 하드 바이패스와는 다르다.
- B는 N의 Filters에서 직접음 측정 평활을 ±1/12에서 ±1/6옥타브로 넓혀 설계 목표와의 차이를 계산했다. 심사 창이나 목표를 바꿔 점수를 올리지 않았다. 두 안은 직전 고정 심사 하한 자체를 해소하지 못했다.
- 각 칸은 review.curves 20 Hz~20 kHz 로그 표본에서 보정 후와 목표 dB 차이 RMS의 경로 최댓값 / 별도 25~78 Hz 심사 크기 RMS 최댓값이다. 단위는 dB다.

|입력|O|N|A 저역 분리|B 평활|
|---|---:|---:|---:|---:|
|LR001|16.246 / 25.517|18.040 / 28.425|13.677 / 17.060|18.046 / 28.424|
|CR1|7.693 / 8.383|8.188 / 8.670|8.863 / 7.224|8.195 / 8.664|
|Surrey A|13.803 / 22.367|12.633 / 21.788|14.019 / 25.365|12.647 / 21.798|
|Surrey B|13.989 / 21.341|15.354 / 23.286|13.446 / 19.618|15.358 / 23.284|
|H1562|11.429 / 21.289|12.840 / 23.591|9.556 / 13.261|12.850 / 23.601|
|기본|0.617 / 0.644|0.575 / 0.635|3.539 / 8.716|0.575 / 0.635|
|이동|0.934 / 0.655|0.834 / 0.646|3.591 / 9.126|0.834 / 0.646|
|실측 적격|0/5|0/5|0/5|0/5|
|합성 적격|2/2|2/2|0/2|2/2|

A는 세 공간에서 양 기준보다 전대역 RMS를 줄였지만 CR1과 Surrey A에서 악화했다. 기본·이동 저역 위상도 N의 3.961°·3.849°에서 78.074°·78.815°로 악화했다. B는 N 대비 전대역 실측 5/5 악화했다. 실측 20건 모두 직접음 및 저역 음향 게이트가 실패했다. 보류석과 물리 구동 한도를 유지해도 이 귀·방향 대용 행렬로 실제 좌석 성능을 추론할 수 없다. 탈락 필터의 설치·청취·배포는 하지 않았다.

## 최종 검증 및 재현

- 격리 desktop/build에서 MSVC x64 Ninja Release 전체 클린 빌드 종료 0. 소스 0.8.0, SPARC_PUBLIC_RELEASE=ON, SPARC_ENABLE_ASIO=OFF, SPARC_GUARD_REVIEW_APP=ON. JUCE 등의 기존 컴파일 경고는 남았다. WindowsTestErrorMode.h의 0x8003, 스레드 모드, CRT abort 및 예외 종료 경로를 확인했다. 테스트·통합·앱 PE 32개에서 관련 함수 연결을 확인했고 별도 비교 실행본에도 같은 가드를 링크했다.
- `ctest --output-on-failure` 39/39 PASS, 30.87초. 신규 DspBoundaryTest, desktop_dsp_transitions, desktop_pcm_boundaries 및 기존 desktop_mimo_siso 확장 포함. WorkbenchRoute.cmake의 --public-check 16/16, --rail-review 5/5, hardwareConnected=false.
- AudioEngineRdIntegrationTest 재컴파일 후 32·64·128·가변 콜백 p99.9 순서대로 108.4·108.3·125.9·274.6 µs, new=0. 단일 실행이다. 엔진의 다른 시험 신호 최대 차이는 0.008737로, 아래 61 Hz 전환 기준을 모든 음원에 적용하지 않는다.
- desktop_mimo_siso_test --render, 61 Hz 60회 전환, 최대 스텝 0.00222966, 클릭 0, new=0, p99 14 µs. SPARC_MIMO_RENDER=1로 desktop_receiver_test --native-mimo도 실행했다. guardrail.py --profile general에서 SISO·MIMO·결합은 동일 dry.wav 대비, native는 기존 native-base.wav 대비 각각 EXIT 0, 총 4/4 PASS. 네 결과 WAV는 격리 빌드에 남아 있던 동명 파일과 각각 바이트 동일했다. RT 로그는 공통 60회 전환 측정값이며 네 WAV별 개별 할당 측정은 아니다. 이 검사는 채택 체인에 대한 것이며 탈락한 실측 실험 필터의 통과를 의미하지 않는다.
- 정상 비교 재현은 DspBoundaryTest --clean <출력.raw>, PcmBoundaryTest <출력.raw>로 수행한다. 격리 desktop/build의 audit-*.log, audit-*.json, public-check.json, rail-review.json을 검토 근거로 남겼다. 비교용 복제 소스·실행본·실측 입력·설계 산출물·임시 WAV와 raw는 제거했다. 공개 본판 작업 파일과 연구판, 원본 데이터, 일상 실행본 변경이나 원격 반영은 없다.
