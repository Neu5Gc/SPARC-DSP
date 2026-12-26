# SPARC DSP 통합 앱 병합 안내

기존 Windows 앱과 측정 창을 한 실행 파일로 제공합니다. 루트의 C++ 라이브러리와 명령줄 도구도 같은 저장소에서 계속 빌드할 수 있습니다. [빌드 안내](../../desktop/README.md)와 [소스 라이선스](../../LICENSE)를 함께 확인해 주세요.

**통합 변경은 2026년 12월 20일 [#19](https://github.com/Neu5Gc/SPARC-DSP/pull/19)로 main에 병합됐습니다.** 아래 표와 병합 순서는 당시의 기록입니다. 지금 필요한 절차는 [빌드 안내](../../desktop/README.md)와 [출시 준비](desktop-release.ko.md)를 보세요.

## 검토할 변경

| 순서 | 검토 범위 | 확인할 점 |
| --- | --- | --- |
| [#13](https://github.com/Neu5Gc/SPARC-DSP/pull/13) | 앱, 측정, 입력과 객체 렌더링, Virtual AVR 소스 | 측정 창은 본 앱에서 열립니다. 실험용 MAT 입력은 기본으로 꺼져 있습니다. |
| [#15](https://github.com/Neu5Gc/SPARC-DSP/pull/15) | 스테레오 XTC와 저역 MIMO | 지원하지 않는 필터를 자동 변환하지 않습니다. |
| [#16](https://github.com/Neu5Gc/SPARC-DSP/pull/16) | 설치기, 선택 구성 요소, 업데이트 확인 | 기본 설치에서 드라이버를 등록하거나 웹캠을 켜거나 부팅 설정을 변경하지 않습니다. |

세 변경은 부모 커밋을 따라 순서대로 포함돼 있습니다. 통합 브랜치를 한 번에 병합할 때는 **Create a merge commit**으로 이력을 유지해 주세요. 각 PR의 기준 브랜치가 다르므로 병합 후에도 열려 있다면 먼저 포함된 커밋을 확인하세요.

## 이전 PR과 후속 작업

- #1–#11은 독립 코어 시절의 변경입니다. 측정·청취·객체 시험을 확인한 뒤 대체된 PR에 통합 경로를 남겨 주세요. BRIR 음색 조정에는 공용 FFT와 외부 저역 응답이 함께 들어갔고, MAT 시험 데이터는 `tests/MatFixture.h`로 분리됐습니다.
- [#14](https://github.com/Neu5Gc/SPARC-DSP/pull/14)의 양귀 저역 설계는 앱 연결 변경에서 별도로 검토합니다. 기존 직접음 시험과 양귀 시험을 모두 유지합니다.
- [#17](https://github.com/Neu5Gc/SPARC-DSP/pull/17)의 Mac 참여 요청에 이어 [#18](https://github.com/Neu5Gc/SPARC-DSP/pull/18)에서 macOS 구현을 검토합니다. 두 PR의 기준은 #16입니다. 기준을 main으로 옮기기 전까지 기존 브랜치를 유지해 주세요.

## 병합과 출시 확인

저장소 루트에서 Release로 구성한 뒤 CTest를 실행하고, desktop에서도 [통합 빌드와 자동 시험](../../desktop/README.md#build)을 실행합니다. 실제 입력·출력, 저장한 프로젝트, 측정 창과 오디오 장치 전환을 확인합니다. 출시할 때에는 검증한 커밋과 내려받을 파일이 일치하는지 확인합니다. 실제 게임의 객체 방향과 청취 결과는 자동 시험과 구분해 기록합니다.
