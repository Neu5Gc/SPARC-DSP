# v0.8.1 최종 격리 포터블 RC 리허설

**실제로 나아진 점**　7e0d9d8 이후 승인된 네 커밋을 한 ZIP으로 재검증했다. 빌드본과 해제본 모두 16개 화면 × 5개 크기에서 배치 오류가 없었다. v3 경고 7건은 별도 FFT 합성만으로 같은 샘플에 재현해 원인을 분리했다.

**아직 안 된 것·한계**　오프스크린·장치 미연결 검사다. 새 PC, 실장치, 네이티브 DPI, 별도 SOFA가 필요한 기능과 실제 청감은 확인하지 않았다. 타이밍 검사에서 CPU 비고정 시 상한 초과가 반복됐다. 아래에 실패 기록도 포함했다. 배포·게시하지 않았다.

## [기존 개선] v3 XTC OFF 선대조

research/CANONICAL_FEATURE_REGISTRY.md, V081_UI_SOAK_FINAL_REPORT.ko.md, V081_REAL_BRIR_RC_REPORT.ko.md 및 데모 REPORT.ko.md와 direct.csv를 대조했다. 공개 112db37과 격리 320049e 사이 desktop/src/core의 Spatialization/HeadphoneRoomSimulation 및 Measurements/EtcEnvelope는 동일하다. 전자는 양 귀 직접음 중 늦은 피크를 기준으로 matchEtcEnvelope를 호출하고 후자는 직접음 보호 구간 뒤 IR의 대역별 에너지를 조절한다. AdaptiveXtc/BeatBacchXtcRenderer.cpp의 process에는 비유한 입력 치환 및 항등 뱅크 복사 최적화 등이 추가됐다.

v3 build.py의 render는 키에 -x가 있어야 native를 호출한다. 네 키 모두 이 분기를 타지 않으며 위 C++ 룸 처리도 호출하지 않는다. ie-dry와 an-dry는 공통 Dry에 각각 4096탭 이어폰 EQ를 적용한다. ie-room-off는 Dry 대비 원본 룸, ie-near-off는 원본 룸 대비 니어필드다. 둘 다 EQ를 우회한다. 고정된 2×2 룸 응답은 공통 240샘플을 잘라내도 채널 간 합산과 위상·주파수별 지연이 달라진다.

guard.py는 이 네 파일에 hrtf를 사용한다. guardrail.py → detectors.scan 기본 stage 5 → edges에서 잔차는 후보 − 기준 × clip(내적/기준 에너지, 0.75, 1.25)다. 1차 차분 절댓값(step), 그 차분 절댓값의 절반(HF) 순으로 검사한다. 48샘플 구간 피크가 0.0025 FS를 넘고 전후 포함 144샘플 RMS 대비 5.5배 초과이며, 7배 초과 또는 피크 0.04 FS 초과면 검출한다. 채널별 최초 성립 종류의 최대 피크만 남긴다. 아래 5.5는 반올림된 표시값이다.

|파일|채널|초|샘플|종류|잔차 FS|배율|Dry ±96샘플 최대 인접차 FS|
|---|---|---:|---:|---|---:|---:|---:|
|ie-dry|R|90.892542|4362842|step|0.05786|5.5|0.23258|
|ie-dry|L|102.735771|4931317|HF|0.00624|7.2|0.09300|
|an-dry|R|33.748979|1619951|step|0.05311|6.2|0.21241|
|an-dry|L|73.749479|3539975|step|0.05991|5.5|0.24418|
|ie-room-off|L|12.911750|619764|step|0.41986|5.8|0.24146|
|ie-room-off|R|90.892500|4362840|step|0.46986|5.7|0.23258|
|ie-near-off|R|91.002083|4368100|HF|0.04928|5.5|0.09916|

독립 대조는 48 kHz dry.wav에서 env.npy와 meta.js의 Dry gain을 나누고 scipy.signal.fftconvolve로 전곡을 재합성했다. EQ는 ie.npy 또는 an.npy, 룸은 rooms.npz의 귀 i와 i+4 열을 좌·우 입력에 각각 적용해 합하고 240샘플 뒤부터 잘랐다. 공통 env와 해당 gain을 다시 곱했다. 경고 채널 7개의 전곡 최대 오차는 3.676×10⁻⁷ FS 미만이었다. 같은 직접 기준에 edges를 적용하면 샘플·종류·표시값 7/7 일치, 재합성 기준과 실제 WAV 사이에는 0건이다. 기존 match JSON도 네 파일 모두 PASS다. 직접 비교 FAIL은 유지한다. 소스 과도음에 서로 다른 고정 필터를 적용하면 단일 이득으로 제거되지 않는 잔차가 생긴다. 본판 결함 근거가 없어 DSP·CTest·검출 기준은 변경하지 않았다.

## 리허설 빌드와 검증

- night/mimo-siso-public-check의 320049e에 4d396a9(BeatBacch·프리셋 경계), c84884b(13경로와 PCM 큐), d17235b(R14 AVX2 64프레임), 320049e(150% DPI 정리)가 포함됐다. 이전 ASan과 600초 소크는 해당 커밋의 기존 근거이며 이번에는 Release에서 검사했다.
- desktop/CMakeLists.txt를 리허설 동안만 0.8.1로 두고 MSVC x64 Ninja Release, BUILD_TESTING=ON, SPARC_PUBLIC_RELEASE=ON, SPARC_ENABLE_ASIO=OFF, SPARC_GUARD_REVIEW_APP=ON으로 구성했다. --clean-first로 500개 정리 후 빌드 종료 0, 오류 0, 기존 경고 있음. AudioEngineRdIntegrationTest는 0.8.1 정의로 별도 재컴파일해 새 앱 객체와 링크했다. 소스는 0.8.0으로 복원했다.
- 실행 전 앱과 테스트 EXE 32/32에서 dumpbin /imports로 SetErrorMode, SetThreadErrorMode, _set_abort_behavior, SetUnhandledExceptionFilter, _exit를 확인했다. WindowsTestErrorMode.h는 0x8003과 예외 시 _exit(3)을 설정한다. 앱과 CMake 테스트는 전용 번역 단위, 통합 테스트는 직접 include다. 해제 EXE도 동일 해시다.
- 첫 CTest에서 별도 UI 검사와 겹쳐 #38이 리뷰 인스턴스 잠금 코드 4로 실패했다. 이후 분리 실행에서 #38은 통과했다. 비고정 재실행 두 번은 #20 ReverberantXtcRendererTest p99.9가 31.0 및 30.1 µs로 30 µs 상한을 넘었다. 두 번 모두 new=0이다.
- 테스트 셸에만 CPU 마스크 0x5555를 적용해 ctest -V 전체 39/39 PASS(33.38초)를 확인했다. #19 AutoRoomCalibrator는 9.80 µs, #20은 11.50 µs였다. 이후 비고정 대조에서는 #20이 22.0 µs로 통과했으나 #19가 36.10 µs로 30 µs를 초과했다. 실행 파일과 상한은 바꾸지 않았다. 최종 CPU 비고정 ctest -V는 39/39 PASS(32.08초), #19 9.70 µs, #20 20.30 µs였다. 반복 실행 간 변동이 있으므로 지속적인 마감 시간 준수를 보장하지 않는다.
- AudioEngineRdIntegrationTest에서 32/64/128/가변 블록 p99.9는 각각 127.4/132.0/158.1/353.7 µs, 모두 new=0이다.
- 빌드 및 해제 디렉터리 각각 --ux-lab-review로 --public-check 16/16, --public-check --rail-review 5/5, --dpi-review 80/80 통과. 모두 hardwareConnected=false, CheckDpiReview.py는 각각 컨트롤 2,743개, 스크롤 접근 19개, 오류 0이다.
- desktop_mimo_siso_test --render에서 60회 전환, 피크 0.2, 최대 인접차 0.00222966, clicks=0, new=0, p99 15.9 µs. SPARC_MIMO_RENDER=1로 desktop_receiver_test --native-mimo도 렌더했다. guardrail.py --profile general에 dry 대비 siso/mimo/combined와 기존 native-base 대비 native를 넣어 4/4 종료 0, 이벤트 0이다. 네 검사에 공통 전환 로그 final-rt.csv를 사용했다. native 전용 할당 측정값으로 해석하지 않는다.

## ZIP 전수 감사

desktop/build/SPARC-DSP-0.8.1-win64-portable.zip · 7,289,614 B · SHA-256 `c92f34bb2aa71eaf267df2f84c9f463a7ebc1351c92be1d290b40e37ed8d47ac`. 양쪽 EXE 파일·제품 버전 0.8.1. 소스·빌드·MSVC 14.51 x64 CRT 원본과 ZIP CRC 및 해제본 SHA-256 7/7 일치.

|파일|CRC32|SHA-256|
|---|---|---|
|SPARC DSP.exe|76aaa1d7|`ffe37ae8f60ccb699d160c63692231d59ca5d6ed6fb75c4365696e5a4ec3cb57`|
|LICENSE|f5dfc0dc|`0d96a4ff68ad6d4b6f1f30f713b18d5184912ba8dd389f86aa7710db079abcb0`|
|THIRD_PARTY_NOTICES.md|43db30a4|`d3e3061ac23e7832f778d0d58695ae2227a10126279ad1aab9928731c6a1125e`|
|msvcp140.dll|2fe252cb|`7c26614e1d733892c2deac7e245ce115504b1d80592dd0a01b08e3e5a55f89ca`|
|msvcp140_atomic_wait.dll|41483a9b|`3d0cbfaa1bf3eecf5a3f4491d2960ee803cb994f30292c6adc4a07c498f60e2b`|
|vcruntime140.dll|92723758|`d1f4225df2cd877dbf130d5668a021dce3f94118455ff5ec952061c30afc9ce7`|
|vcruntime140_1.dll|9181ef53|`a7146c08f89fe5b04541ab507cdb59ff7b44534d4ba3c668a426c6450a03434e`|

7개 전체의 ASCII·UTF-16 계정·경로·개인 자료명, 토큰, 메일, 오디오·HDF 서명과 파일 목록을 검사했다. 개인정보·사용자별 로컬 경로·개인 BRIR·저작권 음원 유출 검출 0건이다. 절대경로 문자열 자체는 남아 있다. EXE 안의 표준 Program Files 경로 6개는 Windows SDK 헤더 5개와 libmysofa 기본 설치 경로 1개다. 메일 형식은 공개 SOFA 이름이다. RIFF 두 개는 112db37의 default_anechoic.wav, default_bass.wav와 바이트 단위로 일치했다. 길이 0인 FLAC 표식과 GCOL 앞 HDF는 유효 파일이 아니다. 임의 인코딩 자료까지 배제하는 검사는 아니다.

근거는 격리 desktop/build의 final-config.log, final-build.log, final-rd.log, final-guards.log, final-click.log, final-ctest.log, final-serial.log, final-all.log, final-affinity.log, final-default.log, final-confirm.log, final-engine.log, final-ui.log, final-build-*.json, final-zip-*.json, final-render.log, final-native.log, final-rt.csv, final-{siso,mimo,combined,native}.json, final-audit.log에 보관했다. 이번 임시 WAV, PNG, 해제 폴더와 보조 스크립트를 제거했다.
직전 리허설 ZIP은 같은 폴더의 .zip.previous로 보존했다.
