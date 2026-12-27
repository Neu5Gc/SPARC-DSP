# v0.8.1 격리 RC 룸 보정·잔향 XTC 지연 개선

**실제로 나아진 점**　CPU 비고정 ABBA 5세트에서 p99.9 중앙값이 #19 10.30→7.50 µs(−27.2%), #20 11.20→6.35 µs(−43.3%)로 줄었다. 두 모듈 모두 정상 PCM 전량이 비트 동일했다. 클린 빌드 원본 테스트도 각 10회 연속 통과했다. p99.9 상한 초과 각 0/10, CTest 39/39, 포터블 재검증 통과.

**아직 안 된 것·폐기 및 한계**　#20의 배열 누산 루프 시안은 첫 대조 p99.9 11.3→11.5 µs로 폐기했다. Ryzen 9 9950X3D 한 대의 결과다. 별도 PCM 수집 때 A #19가 32.5 µs로 실패했지만 정식 ABBA에서는 A도 모두 통과했다. 과거 간헐 초과의 원인이 OS 선점인지 캐시 경합인지는 확정할 수 없다. 단발 최대 지연은 30 µs를 넘는다. 다른 CPU·실장치·실청·네이티브 DPI는 미검증이다. 공개판 반영과 게시를 하지 않았다.

## [기존 개선] 기준과 구현

research/CANONICAL_FEATURE_REGISTRY.md, V081_FINAL_RC_REHEARSAL_REPORT.ko.md, 두 모듈의 헤더·구현 및 테스트를 대조했다. 공개 112db37 대비 night/mimo-siso-public-check의 793305c는 두 구현에서 입력을 FiniteAudio로 정리한다. 이 방어와 API·구조체·테스트를 유지했다.

- AutoCalibrationProcessor::process는 128프레임 × 7단 × 6개 SSE2 쌍을 처리하고 매 단마다 values를 다시 읽고 썼다. MSVC x64에서 CPU AVX 및 OS XMM/YMM 보존을 확인한 12채널에 한해 4채널씩 세 벡터를 7단에 걸쳐 전달한다. 프레임당 42회에서 21회로 줄었다. 곱셈과 뺄셈, 서브 합산 순서, 분수 지연과 이력은 유지했다. 다른 채널 수는 기존 경로다.
- ReverberantXtcRenderer::convolve는 최대 768탭 × 두 입력을 32프레임씩 네 번 순회한다. 60블록마다 갱신하며 384샘플 동안 두 뱅크를 계산한다. MSVC x64에서 FMA·AVX512F와 OS 확장 상태를 확인하고 128프레임 전체에 한해 계수를 한 번씩 방송한다. 좌우 각 8개 누산기를 명시적으로 펼쳤다. 입력·탭 순서와 FMA, 256샘플 지연, 페이드, 이력 이동, 짧은 블록의 기존 경로는 유지했다. opt-code.log에서 최종 오브젝트의 YMM 곱셈과 ZMM FMA를 확인했다. 캐시 미스는 직접 계측하지 않았다.

## 동일 입력 비교

MSVC x64 /O2 /Ob2 /MD /EHsc /std:c++17, WindowsTestErrorMode.cpp 링크. 원본 테스트의 임시 사본에 정렬 후 p99(오름차순 29,700번째 및 142,560번째)를 추가했다. 원래 p99.9 판정과 최대 블록 마감 검사를 유지했다. CPU 고정·우선순위 조정 없이 매번 새 프로세스로 #19→#20 순서, ABBA × 5. 각 실행은 12채널 30,000블록 또는 2채널 144,000블록이다. 아래는 실행별 백분위의 중앙값(µs)이다.

|모듈|A p99|B p99|개선|A p99.9|B p99.9|B p99.9 범위|
|---|---:|---:|---:|---:|---:|---:|
|#19|8.50|5.55|34.7%|10.30|7.50|6.6–9.0|
|#20|10.70|5.50|48.6%|11.20|6.35|5.9–6.7|

두 지표 모두 모듈별 B 최댓값이 A 최솟값보다 낮았다. 양쪽 new=0. 별도 실행에서 타이머 밖으로 전 블록을 복사해 float32 원시 바이트 SHA-256을 대조했다. A·B·클린 빌드 코어 오브젝트 재링크본 모두 일치했다.

- #19 46,080,000샘플 4f13a6f190b762560f9b00f2b2f9f75983bde9e74e21efb710907ab1a0ebff8b
- #20 36,864,000샘플 e07257b3758ac846cd66728c280331a94d21e2b25fa2a5a4a776dee9b2a6f3fa

클린 빌드 오브젝트에 매 블록 NaN 또는 무한대를 주입한 별도 측정에서도 위와 같은 샘플 수를 검사해 비유한 출력 각 0, new=0이었다. #19 3/6/12채널 최소 SNR 151.575/151.563/151.602 dB, EQ 선행 샘플 0. #20 driveBound 0.99019917 (제한 1.32), 독립 FMA 기준과 일치했다.

## 최종 게이트

MSVC x64 Ninja Release, PUBLIC_RELEASE ON, ENABLE_ASIO OFF, GUARD_REVIEW_APP ON (모두 SPARC_ 접두사). 0.8.1로 configure 후 --clean-first로 500개 정리 및 전체 빌드 종료 0. 소스 0.8.0 복원. 가드 소스와 dumpbin imports에서 32/32 확인 후 실행했다. CPU 비고정 원본 테스트 10회 연속 p99.9(µs)는 다음과 같다.

- #19 6.9 / 6.6 / 8.4 / 6.6 / 7.4 / 7.4 / 7.6 / 8.5 / 7.3 / 6.7. 단발 최대 47.9 µs.
- #20 6.3 / 6.4 / 6.2 / 6.3 / 6.3 / 6.4 / 6.0 / 6.2 / 6.2 / 6.5. 단발 최대 364.5 µs.
- ctest -V -j 1 비고정 39/39 PASS (32.43초), #19 6.9, #20 7.6 µs. DspBoundaryTest 통과, Cal·Reverb 각 bad=0/58188. 별도 AudioEngineRdIntegrationTest 32/64/128/가변 p99.9 122/126.2/143.3/276.8 µs, new=0.
- desktop_mimo_siso_test --render 60전환, peak 0.2, maxStep 0.00222966, clicks=0, new=0, p99 14.7 µs. desktop_receiver_test --native-mimo도 SPARC_MIMO_RENDER=1로 렌더했다. guardrail.py --profile general로 dry 대비 siso/mimo/combined 및 기존 native-base 대비 native 4/4 PASS. 공통 opt-rt.csv는 60전환 측정값이다. 두 최적화 경로 자체는 별도 PCM 전량 대조로 검증했다.

## 격리 포터블

desktop/build/SPARC-DSP-0.8.1-win64-portable.zip (7,289,731 B), SHA-256 c3ac581fb51b1285c88afd4b474e971c4f8898146bf6eecd9fcfea0e6db0c9bf. 직전 ZIP은 .zip.793305c로 보존했다. 빌드·해제본 EXE 0.8.1, SHA-256 cd5f8e0579032da5fb714fc83f70df0a93a1f6e92b45570c8c6210a4e18bcffb. 각각 오프스크린 public-check 16/16, rail-review 5/5, dpi-review 80/80. CheckDpiReview.py 각 2,743컨트롤, 스크롤 19, 오류 0, hardwareConnected=false.

EXE·LICENSE·THIRD_PARTY_NOTICES.md·MSVC 14.51 x64 CRT 4개만 포함했다. CRC 검사 및 원본·ZIP·해제본 바이트와 SHA-256 7/7 일치. 계정·개인 자료·로컬 작업 경로·토큰·음원 유출 검출 0건. Windows SDK와 libmysofa 기본 경로, CRT 제작사 PDB 경로는 남아 있다. 내장 WAV 둘은 공개 기본 리소스와 일치했다. 메일 형태의 SOFA 이름과 FLAC/Ogg/HDF 표식은 공개 이름·코드·유효하지 않은 헤더였다. 임의 인코딩까지 보장하지 않는다.

근거는 격리 desktop/build/opt- 접두사의 abba, pcm, parity, code, config, build, guards, ten, ctest, engine, render, native, ui, audit, paths 로그와 rt.csv, 네 오디오 및 여섯 화면 JSON이다. 임시 측정 코드와 바이너리·PCM·WAV·PNG·해제본을 정리했다.
