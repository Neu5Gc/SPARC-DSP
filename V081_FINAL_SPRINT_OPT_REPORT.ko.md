# 0.8.1 최종 스퍼트 · 4,096탭 저지연 컨볼루션

**실제로 나아진 점**　740e19d 대비 비균일 분할 p99 52.40→26.85 µs(−48.8%), p99.9 67.65→34.75 µs(−48.6%). 균일 분할도 63.80→18.90, 71.65→25.10 µs다. 두 모드 각각 두 지표 모두 5세트 전승이고 정상·이상 입력 PCM이 비트 단위로 일치했다.

**아직 안 된 것·폐기 및 한계**　비균일 분할 단발 최대는 330.0→400.1 µs로 늘었다. 이 클래스는 desktop 코어 빌드와 전용 테스트에서 확인했으며 앱의 직접 호출은 찾지 못했다. 앱 전체의 가속이나 다른 CPU·실기·실청 결과로 일반화할 수 없다. 이 PC에서 강제 폴백을 확인했다. 폐기한 후보는 없다.

## [기존 개선] 선대조 및 선정

최신 채택 기준표와 Nearfield·Next Bottleneck 보고서의 채택·기각 경계를 유지했다. public 112db37과 740e19d의 LowLatencyPartitionedConvolver.cpp는 같았다. 기존 Tier::fft와 Tier::compute의 복소수 연산만 변경했다. API·지연·헤더·테스트 상한과 블록 수는 유지했다.

기준선에서 FrontalExternalizationProcessor p99/p99.9 4.6/8.6 µs, MasterFlagship 8.1/11.2, V2 6.4/10.2(스트림 프로브 합성 계수), MimoSisoTest 60전환 p99 14.7, DualPath 22.2의 가장 느린 평균 8.708이었다. 각 테스트 부하와 통계량은 다르다. LowbandMimoCorrection과 OutputChainProcessor는 체인 시험으로 확인했다. 최대 길이 필터의 컨볼루션 사전 측정은 균일 46.3/56.7, 비균일 52.9/82.1이었다. 이 중 비균일 분할을 주 대상으로 선정하고 같은 커널을 쓰는 균일 분할까지 검증했다.

MSVC x64에서 CPUID 최대 leaf, OSXSAVE·AVX, XGETBV 0xe6 및 AVX512F를 확인한다. noinline 함수에서 FFT 폭 4 이상과 직접·거울 스펙트럼 누산을 복소수 4개씩 처리한다. 곱셈과 덧셈 순서, DC 및 끝 3개 빈, 입력 isfinite 방어를 보존했다. 다른 경로는 기존 스칼라 처리다.

## CPU 비고정 ABBA × 5

MSVC /O2 /MD /EHsc /std:c++20 /DNDEBUG. 48 kHz, 최대 512, 인플레이스 128프레임, 준비 512블록 뒤 12,000블록. mt19937(529), uniform_real_distribution<float>(−.001,.001)로 4096×4 탭을 채우고 첫 탭은 (.85,.03,−.02,.92), 이어서 블록·채널 순서로 같은 난수×160. 마지막 512블록을 준비에 먼저 사용하고 그 출력 버퍼를 본 측정 마지막 512블록 입력으로 재사용했다. process만 steady_clock으로 측정하고 정렬 인덱스 11879/11987을 사용했다. 각 세트 A 두 값과 B 두 값의 평균 비교, 요약은 각각 10회 중앙값이다. 아래는 각 실행 p99/p99.9/최대(µs)다.

|분할·세트|A|B|B|A|
|---|---|---|---|---|
|비균일1|64.5/81.5/94.7|27.6/34.0/68.0|25.9/34.8/400.1|53.3/72.7/196.5|
|비균일2|50.5/62.3/93.3|27.2/33.7/43.0|26.0/35.8/320.8|50.7/63.6/91.9|
|비균일3|49.9/63.3/72.4|26.7/33.6/274.9|26.3/38.2/65.7|52.4/69.8/139.7|
|비균일4|52.5/67.7/91.2|28.0/35.0/54.3|27.9/34.6/45.4|56.6/82.3/124.7|
|비균일5|52.4/67.6/330.0|25.9/34.7/74.7|27.0/38.0/56.4|51.4/64.0/90.8|
|균일1|70.5/98.7/368.8|18.5/24.7/87.9|17.8/25.6/69.5|59.9/68.8/449.1|
|균일2|63.3/72.5/517.6|19.3/23.8/39.8|18.1/21.4/324.7|64.3/70.8/342.3|
|균일3|57.1/70.6/85.0|21.0/21.8/297.2|17.7/21.2/85.4|57.9/63.8/331.5|
|균일4|74.7/78.2/347.9|20.8/31.6/77.3|20.0/27.2/55.9|62.4/77.7/303.8|
|균일5|68.7/75.1/339.8|18.4/25.5/56.7|19.3/26.7/282.9|64.6/68.2/329.1|

별도 전량 수집은 조건당 3,072,000 float32 샘플이다. 매 블록 NaN·±Inf·1e−40f 주입도 비유한 출력 0, 전 실행 new=0. A/B SHA-256은 다음과 같다.

- 비균일 정상 2d7cc3db364bcfb599d0b5c3ed9c59d3b96797e3c60b3e9109b7437c8bef5f23
- 균일 정상 a61985728b90f388170c8227c5312b910fd07ba721d33588ad7937e84dc051b6
- 두 모드 스트레스 4113f35c1419a6c397af170d9c358f9ec94d390623e4ee6088a21cfc397f46e6

강제 폴백과 A/B의 정상 출력 3자 일치, A/B의 16비트 WAV general 추가 2/2 PASS. 빌드 병행 중 이 추가 대조의 A 최대 4,736.5 µs, B 최대 245.3 µs로 시간 보장은 어렵다. 최초 A는 RealtimeTestSupport.h를 통해 WindowsTestErrorMode.h를 링크했다. Python 실행 별칭 오류로 사전 PE 확인이 실패했는데도 셸 조건이 실행을 허용했다. 직후 5개 심벌을 확인했고 이후 ABBA와 회귀는 검사 실패 시 실행을 차단했다.

## 최종 게이트

- MSVC x64 Ninja Release --clean-first, SPARC_PUBLIC_RELEASE ON, SPARC_ENABLE_ASIO OFF, SPARC_GUARD_REVIEW_APP ON. 0.8.1 리허설 오류 0, 소스 0.8.0 복원. PE 32/32에서 SetErrorMode, SetThreadErrorMode, SetUnhandledExceptionFilter, _set_abort_behavior, _exit 확인.
- CPU 비고정 CTest 39/39 PASS(31.63초). 전용 가변 블록 시험 두 모드 SNR 151.78 dB, new=0. AudioEngineRdIntegrationTest 32/64/128/가변 new=0, DspBoundaryTest 13경로 bad=0.
- desktop_mimo_siso_test --render 60전환 peak 0.2, maxStep 0.00222966, clicks=0, new=0, p99 14.5 µs. SPARC_MIMO_RENDER=1 desktop_receiver_test --native-mimo. 공통 전환 RT 로그와 dry 대비 siso/mimo/combined, native-base 대비 native로 guardrail.py --profile general 4/4 PASS. 이전 WAV와 각각 동일.
- 빌드·ZIP 해제본 각각 --public-check 16/16, --public-check --rail-review 5/5, --dpi-review 80/80. CheckDpiReview.py 각 2,743컨트롤, 스크롤 19, 오류 0. 해제본 public 통과 후 정리 경로 검사에서 중단되어 같은 해제본의 EXE 해시를 재확인하고 rail·DPI를 이어서 실행했다.
- desktop/build/SPARC-DSP-0.8.1-win64-portable.zip 7,290,969 B, SHA-256 0d5a7db4a7907f0b37e92ed78cab2c3d6aed79ab6538977db104cb50aee89ce9. EXE 9f50d8fd715380f3d79f8e7a948ee0a8856f704b37abdae7d9e536ee20de9cab. 기존 ZIP은 .zip.740e19d로 보존.
- EXE·라이선스·고지문·CRT 4개 CRC 및 SHA-256 7/7 일치. audit-rc.py 기준 유출 0건. RIFF 두 개는 공개 기본 WAV, 이메일 형태 문자열은 공개 SOFA 파일명이다. 표식 검사는 임의 인코딩까지 보장하지 않는다.
- 검토 근거는 격리 desktop/build/sprint-* 로그와 JSON에 보존했다. 원본 트리·일상 실행본 변경, push 및 게시 없음.
