# [아예 신규] 다중 헤드폰 → IEM 역보정 EQ

**실제로 나아진 점** — 헤드폰 EQ 창에서 개인·공개 측정 쌍을 누적하고 IEM 공개 FR을 읽어 기존 프리셋에 저장 가능한 9밴드 공통 PEQ를 만든다. 동일 합성 귀의 4–12 kHz 보정 후 RMS 오차가 본판 단일 기종 0.90049 dB에서 4기종 0.10810 dB로 줄었다. 강한 고역 딥 조건에서 최대 이득은 +2.994255 dB였다.

**아직 안 된 것·한계** — 같은 방향의 측정 바이어스는 남는다. 부하 오차의 부호가 섞인 합성 귀 하나로 비교했다. 개인별 수렴, 실제 착용·좌우차·실청, 수동 파일 선택과 실기 전환은 검증하지 않았다. Wave 52-B의 240귀·12단 결과를 재현한 수치가 아니다. 정적 EQ의 상한은 재생 신호의 무클리핑이나 다른 보정과의 합산 상한을 보장하지 않는다.

## 사용과 범위

- 격리 브랜치 feat/builtin-player-51-714-rc, 출발점 3989a75. public 112db37의 SpatialPostEq.cpp와 같은 기존 단일 기종 경로를 읽고 분리했다. 두 커밋 각각에 대해 git diff --exit-code로 해당 파일 변경 0을 확인했다. 공개판·야간 RC·연구판·데이터·일상 앱 수정과 push·Release는 없다.
- 헤드폰 EQ 관리 창에서 기존 설정을 먼저 저장한다. ‘다중 헤드폰 → IEM 역보정…’에서 기종별 개인 실측과 동일 기종의 공개 측정을 순서대로 추가하고, 같은 측정 환경의 IEM 공개 응답을 선택한다. 마지막 입력 취소가 가능하다. ‘역보정 생성 · 현재 EQ 교체’는 기존 자동·수동 설정을 새 공통 수동 EQ로 바꾼다. 이후 기존 자동 적용 또는 명시적 적용과 이름 지정 저장을 쓴다. 원본 파일은 프리셋에 복사하지 않는다.
- Squiglink·AutoEQ·REW의 2열 텍스트 전용이다. 공백·탭·쉼표, # 및 * 주석 행, UTF-8 BOM과 frequency,raw 등 제한된 헤더를 지원한다. 위상 열·다열 CSV·URL 직접 수집은 제외했다. 파일당 4 MiB, 2~65,536점, 1~24,000 Hz 엄격한 오름차순, ±240 dB 이내 유한값, 공통 500~12,000 Hz 포함이 필요하다. 기종·측정 장비 일치 여부는 사용자가 확인한다. 대량 파일 처리와 피팅은 메시지 스레드에서 수행하므로 일시적으로 UI가 지연될 수 있다.

## 설계와 비교

- 20 Hz~20 kHz 안의 공통 범위에서 로그 보간하고 500~1,000 Hz 평균으로 각 FR의 레벨을 맞춘다. 기종별 개인 − 공개의 가중 평균을 공통 성분으로 보고 IEM 공개 FR에 더해 반전한다.
- Wave 52-B의 정밀도 가중을 단일 측정 파일에 맞췄다. 가중치는 prior / (0.35 + 반복 평균 분산 + 국소 잔차 제곱의 평활값)이다. UI에서는 기종을 추측하지 않고 prior 1, 반복 분산 0으로 두며 0.12옥타브 가우스 평활 잔차로 불확실성을 근사한다. 실제 귀의 좁은 공진도 낮게 평가할 수 있다.
- 3~6 kHz에서 가우스 폭 0.085→0.205옥타브, 4~12 kHz에서 강도 100→84%를 로그 축 smoothstep으로 혼합한다. 부호 불일치 컷오프가 없다. 목표를 −18~+3 dB로 제한한 뒤 48 kHz 9단 벨을 잔차에 피팅한다. 각 1 Hz 구간의 양 끝과 밴드 중심을 이용해 구한 합산 상계로 공통 게인을 낮춘다. 9단은 HeadphoneHpTfProcessor의 고정 크기에 맞췄다. 실제 앱은 기존 JUCE 수동 뱅크를 사용한다.

| 기종 수 | 공통 성분 RMS (dB) | 보정 후 RMS (dB) | 목표 기울기 점프 (dB/oct) |
|---|---:|---:|---:|
| 1 | 1.09686 | 0.80649 | 0.15749 |
| 2 | 0.37006 | 0.20892 | 0.10611 |
| 4 | 0.01022 | 0.10810 | 0.10304 |

기존 designSpatialPostEq의 managedPolicy·referencePairEnabled에 첫 기종과 같은 IEM을 넣었다. 신규 기종별 7.2 kHz 오차 진폭은 +2, −0.6, −1.2, −0.2 dB다. RMS는 4~12 kHz 로그 격자, 점프는 3~6 kHz의 인접 기울기 차이 최댓값이다. 별도 −15 dB 딥에서 0.25 Hz 간격으로 실현 이득을 확인했다.

## 검증과 재현

- MSVC x64 Ninja Release 0.8.0, SPARC_PUBLIC_RELEASE=ON, SPARC_ENABLE_ASIO=OFF, SPARC_GUARD_REVIEW_APP=ON, BUILD_TESTING=ON. 헤더 추가 후 전체 clean-first로 재컴파일했다. 구현 중 미완성 심벌 링크 및 테스트 문자열 변환 오류를 수정하고 최종 빌드 종료 0. WindowsTestErrorMode.h 및 PE 33/33, 복사 기준본 2/2에서 SetErrorMode, SetThreadErrorMode, _set_abort_behavior, SetUnhandledExceptionFilter, _exit 확인 후 실행했다.
- CPU 비고정 CTest **41/41** (32.66초). desktop_multi_hp_iem_bridge는 파서 거부, 수렴, 분산 가중, 상한, 경계, 기존 단일 경로와 비교, 프리셋 직렬화 왕복과 JUCE cascade 대 HpTF 비교를 수행한다. 750×128프레임, new=0, 비유한 0, 최대 차이 3.73e−9 FS, HpTF p99 10.5 µs. AudioEngineRdIntegrationTest 단독 new=0.
- desktop 구성 시 SPARC_AUDIO_GUARDRAIL에 외부 research/rd-program/audio-guardrail/guardrail.py 절대 경로, Python3_EXECUTABLE에 NumPy가 있는 Python을 지정했다. 이 구성의 ctest --test-dir desktop/build -R desktop_multi_hp_iem_bridge -V는 기준 커밋이 있을 때 git diff와 general PASS까지 검사한다. 외부 스크립트 미지정 시 C++ 시험만 실행한다.
- 오프스크린 --ux-lab-review의 public-check 16/16, rail-review 5/5, dpi-review 80/80, CheckDpiReview.py 2,743컨트롤·스크롤 19·오류 0. 기존 화면 검사이며 새 모달의 직접 조작을 포함하지 않는다.
- general --block 128 --rt-log **8/8 PASS**. MultiHpIemTest --render의 건식 대비 IEM, desktop_mimo_siso_test --render의 dry 대비 siso/mimo/combined, SPARC_MIMO_RENDER=1의 native 기준 대비 신규, SPARC_WAVE9_CAPTURE=1의 reference/personal/seats 3쌍이다. db0cc95 기준 실행본을 격리 복사해 생성한 마지막 3쌍은 원시 f32가 동일하다. 행렬 60전환 클릭 0, 최대 차분 0.00222966. native에는 행렬 전환 RT 로그를 공용으로 썼다.
- 임시 WAV·f32·PNG와 복사 실행본은 제거했다. 재검토용 Release 빌드, desktop/build/bridge-check의 JSON·CSV·로그 및 bridge-ctest.log 등은 Git 제외 상태로 유지했다.
