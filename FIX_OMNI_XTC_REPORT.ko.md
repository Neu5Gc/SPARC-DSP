# Omni 성분 분리와 XTC 방 변경 회귀 검사

기준 ea054f7, 수정 6ea35ae. 정돈 모드의 직접음 전용 출력에서 80 ms 이후 잔존 에너지가 0.000621841563011에서 0으로 줄었다. 두 입력 XTC에서 방을 바꿔도 다채널·객체 다운믹스가 유지됐다. 합성 응답과 장치 없는 앱으로 검증했다. 실제 장치, 개인 측정, 실청, 방 전환 중의 오디오 연속성은 확인하지 않았다.

## 수정 전후

기준 소스에 기존 CTest 두 항목을 확장해 먼저 실패를 기록했다. 로그 경로는 별도 표시가 없으면 build/fix 기준이다. before-listening_plan.log와 before-omni_room.log는 각각 CTest 종료 8, 대응하는 after 로그는 각각 종료 0이다. 최초 수정 후 추가 검사에서 선행 여백을 발견해 6 ms 검사의 원점을 FL 피크로 바로잡았다. 최초 실패한 잔존량 검사의 구간과 기준은 그대로다.

| 검사 | 수정 전 | 수정 후 |
|---|---:|---:|
| 정돈 B, FL→L, 직접/초기/후기 1/0/0, n ≥ 3840의 탭 제곱합 | 0.000621841563011 (5706탭) | 0 (832탭) |
| 새 방 B + 실측 형식 합성 꼬리, 같은 조건 | 선행 검사 실패로 미도달 | 0 (3619탭) |
| 2입력 XTC 원본 → 정돈, 다채널·객체 다운믹스 | 1→0 | 1→1 |
| 같은 전환에서 FL/FR 전용 stereo | 0→1 | 0→0 |

- 48 kHz, 8192샘플 합성 BRIR의 첫 채널 펄스는 32, 700, 4210번이다. 잔존량은 필터 시작부터 80 ms 이후 끝까지 측정했다. 잘린 영 탭은 0으로 본다. 기준은 1e-12 미만이다. 정돈에서 피크 544 기준 6 ms 이후 직접음과 80 ms 이후 초기음 에너지도 각각 0이다.
- 정돈과 새 방 순서로 초기음 단독 전체 에너지는 0.00338558, 6.38066e-7이다. 후기음 단독 n ≥ 3840 에너지는 0.000621841563011, 9.71627e-6이다. 세 단독 출력의 0.25/0.5/0.75 가중합과 동일 계수로 설계한 출력의 전 탭 최대 절대 오차는 4.66e-10, 5.82e-11로 기준 1e-6 미만이다.
- 성분 정보 없는 측정 응답은 기존 Omni의 3–6 ms와 55–80 ms 교차 구간을 따라 분리한다. 이미 분리된 음장은 시간상 겹치는 성분을 보존하고 두 귀의 공통 시간 기준으로 각 성분에 EQ를 적용한다. 새 방의 30–50 ms 교차 구간에서 측정 꼬리는 후기에 한 번만 더한다. 콜백 변경은 없다.
- 실제 렌더러의 방 메뉴에서 원본 → 정돈 → 새 방 → 원본을 동기 선택했다. XTC 진입 기본값은 유지하고 같은 XTC 내부 편집은 현재 초안을 따른다. 화면의 다운믹스와 stereo는 반대 의미다. FL/FR 전용일 때 방 메뉴는 비활성화되므로 메뉴 시험은 다운믹스가 켜진 상태에서 했다. 물리 XTC 구동이나 저장 후 재개는 시험하지 않았다.

## 클린 Release와 회귀 범위

- desktop, MSVC x64 Ninja, BUILD_TESTING·SPARC_PUBLIC_RELEASE·SPARC_GUARD_REVIEW_APP ON, SPARC_ENABLE_ASIO OFF. cmake --build build/fix --clean-first --parallel 3으로 613개 산출물 정리 후 종료 0, 오류 0. build/config.log, build/before-build.log, build/release.log, build/gates.log 참조.
- 실행 전 dumpbin /imports로 제품·테스트 PE 33/33에서 SetErrorMode, SetThreadErrorMode, _set_abort_behavior, SetUnhandledExceptionFilter, _exit 모두 확인했다. CMake 식별기와 JUCE 빌드 도구는 제외했다. before-pe.tsv와 pe.tsv에 SHA-256을 기록했고 최종 실행 후 33개가 일치했다.
- CPU 고정 없이 ctest -j 3 전수 44/44, 32.21초. 기존 항목 확장으로 총수 유지. public-check 16/16, rail-review 5/5, DPI 80/80, 컨트롤 2747개 오류 0. 모두 장치 연결 없이 화면 밖에서 검사했다. ctest.log, public-check.json, rail-review.json, dpi.json, dpi-check.log 참조.
- AudioEngineRdIntegrationTest의 engine.log에서 new=0. 128프레임 p99.9 137.4 µs, 최대 156.7 µs. 가변 블록 포함 최대 383.1 µs. omni_room.log의 137프레임 × 80블록 네 조건도 new=0이다.
- guardrail.py --block 128, 48 kHz × 96000프레임씩. general 11/11, spatial 2/2 통과. 원본 대 정돈과 기존 대 21방향 투영은 두 프로필 모두 검사했다. IEM, 플레이어, SISO, MIMO, 결합, 네이티브, 엔진 세 조건은 general만 검사했다. 전체 보고값 중 최대 RMS 편차 1.395 dB 미만(한도 2.5), 대역 절대 피크 4.631 dB 미만(7), 콤 2.480 dB 미만(spatial 4.5, general 5), ITD 변화 0 ms(0.35). 검출 이벤트 0건. *-guard.json, *-general.json, *-spatial.json 참조.
- captures/*.csv는 각 실행의 할당 수와 p99 요약이다. 128프레임 × 750블록 정돈 p99 22.9 µs, 21방향 173.3 µs(최악), 예산 2666.66 µs, new=0. 네이티브 WAV에는 기존 검증 방식대로 행렬 시험의 rt.csv를 연결했다. 네이티브 자체의 콜백 시간은 입증하지 않는다. 두 프로필의 정돈 WAV는 기본 성분 합산 출력이다. 단독 성분의 정량 판정은 위 필터 시험에 한정한다.
- 기준 대비 SpatialPostEq.cpp 변경 0줄. 추적 변경은 구현 3개, 테스트 헤더 1개와 이 보고서뿐이다. 개인 경로·자료 추가 0건. 로컬 검사 스크립트와 경로가 포함된 원시 로그, WAV는 Git 제외 빌드 폴더에만 보존했다. 본판 병합, 푸시, 배포는 하지 않았다.
