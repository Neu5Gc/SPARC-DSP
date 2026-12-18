# SPARC DSP에 기여하기

한국어와 영어 모두 환영합니다. 질문이나 오류 제보에는 [시작하기](README.md#시작하기)의 어느 단계에서 어떤 결과가 나왔는지 적어 주세요. 개인 측정 자료 대신 합성 신호나 동봉된 공개 자료로 재현할 수 있으면 도움이 됩니다.

## 코드 변경

1. 변경하려는 동작과 예상 결과를 설명합니다. 음향 처리 방식이 달라지면 입력, 표본화 주파수, 채널 순서, 변경 전후 수치를 함께 알려 주세요.
2. 동작을 재현하는 테스트를 추가하고 [빌드와 CTest](README.md#시작하기)를 실행합니다. 확인한 플랫폼과 실행하지 못한 검사를 구분해 주세요.
3. 변경한 코드와 필요한 테스트·문서만 풀 리퀘스트에 포함합니다. 빌드 산출물, 내부 경로, 인증 정보, 비공개 녹음과 측정값은 제외합니다.

프로젝트에 포함할 목적으로 제출하는 코드에는 [GNU AGPLv3](LICENSE)가 적용됩니다. 기여할 권한이 있는 자료만 제출하세요. 외부 코드나 데이터가 포함된다면 출처, 이용 조건, 변경 내역을 알려 주세요. 동봉된 측정 자료의 [별도 고지](THIRD_PARTY_NOTICES.md)를 유지해 주세요.

## 앱 배포 전 확인

사용자가 내려받은 ZIP에서 SPARC DSP.exe 하나로 재생, 입력, 공간 처리와 측정 창을 열 수 있어야 합니다. 새 입력 형식은 기존 장치 선택과 모니터, 처리 경로에 연결합니다. [검증 절차](desktop/README.md)를 실행하고 배포 파일과 대응 소스의 커밋을 대조하세요. 장치가 필요한 검사는 자동 시험과 구분해 결과를 공개하세요.

## Contributing

Issues and pull requests are welcome in Korean or English. Describe the expected behavior, include a reproducible test where possible, and report your platform and CTest results. For DSP changes, include the sample rate, channel order and before/after measurements. Use synthetic signals or bundled fixtures instead of personal recordings. Remove private paths, credentials and build products.

Only submit contributions you have the right to share. See [GNU AGPLv3](LICENSE) for contributions intentionally submitted for inclusion. Identify the origin, licensing and modifications of any third-party materials.
