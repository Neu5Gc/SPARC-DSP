# Windows x64 사용자별 설치 프로그램

일반 Windows 계정에서 설치 프로그램을 실행하세요. 현재 계정의 `%LOCALAPPDATA%\Programs\SPARC DSP Open` 폴더에 재생과 측정 기능을 갖춘 앱 하나를 설치합니다. 관리자 권한이 필요하지 않습니다.

- **웹캠 트래커**를 선택하면 설치한 앱이 GitHub에서 OpenSeeFace를 내려받아 검증합니다. 카메라는 켜지지 않습니다. 다운로드를 취소하거나 실패한 경우 앱의 머리 추적 설정에서 다시 시도할 수 있습니다.
- **가상 AVR 시험 드라이버 파일**은 해당 파일을 포함한 설치 프로그램에서만 선택할 수 있습니다. 이 옵션은 `Virtual AVR Test` 폴더에 파일을 추가합니다. 시험용 PC에서 [설치와 복원 안내](../driver/TESTING.ko.md)를 먼저 확인하세요. 설치 프로그램은 드라이버 등록, 인증서 신뢰, 부팅 모드 변경을 수행하지 않습니다.
- **제거**하려면 앱을 닫고 같은 설치 프로그램을 다시 실행하세요. 설치한 원본과 일치하는 파일만 제거합니다. 프로젝트와 변경한 파일, 선택 설치한 웹캠 트래커, MIMO용 Python 환경과 Windows 장치는 유지됩니다. 설치 폴더에 남아 있는 파일은 별도로 보관하세요.

## 업데이트

앱을 닫고 새 설치 프로그램에서 **업데이트**를 확인하세요. 설치본의 버전 순서는 자동으로 비교하지 않습니다. 현재 설치 목록과 파일 해시를 확인하고 사용자 파일과 겹치면 중단합니다. 이전 파일을 새 패키지가 더 이상 제공하지 않을 때도 덮어쓰지 않습니다. 이 경우 이전 설치 프로그램으로 앱을 제거하고 폴더의 남은 파일을 별도 보관한 후 새로 설치하세요.

설치 중 교체 오류가 발생하면 교체한 파일을 되돌립니다. 복구 실패 메시지가 나오면 표시된 백업 폴더를 유지하세요. 전원 차단과 강제 종료 후 자동 복구는 지원하지 않습니다.

## 개발자 빌드

Windows x64, .NET Framework 4.8 및 PowerShell 환경에서 [앱 패키지](../README.md)를 먼저 만드세요. 아래 명령은 이 폴더에서 실행합니다. 출력 파일은 새 경로여야 합니다.

```powershell
$archive = (Resolve-Path '../build/SPARC-DSP-Windows-x64.zip').Path
$setup = Join-Path (Split-Path -Parent $archive) 'SPARC-DSP-Setup-x64.exe'
.\build.ps1 -Archive $archive -Output $setup
$check = Start-Process -FilePath $setup -ArgumentList '--self-test' -Wait -PassThru -WindowStyle Hidden
if ($check.ExitCode -ne 0) { throw 'Installer self-test failed' }
```

기본 앱 ZIP과 선택형 시험 파일이 들어 있는 ZIP을 지원합니다. Microsoft 서명 드라이버의 배포 경로는 별도로 유지합니다. 설치 EXE는 그 자체로 제작자 서명을 받지 않습니다. 원본 출처와 해시를 별도로 검증하세요.

`--self-test`는 임시 폴더에만 씁니다. 기본 설치, 시험 파일이 있을 때의 추가 설치와 전체 설치, 잘못된 경로 거부, 설치 파일 대조, 시험용 이전 버전 업데이트, 오류 시 원복, 변경 파일 충돌 거부와 추가 파일 보존을 확인합니다. 바로 가기 등록, 실제 설치, 화면 조작, 트래커 실행, 네트워크, 장치 접근은 포함하지 않습니다.