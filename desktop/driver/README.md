# SPARC Virtual AVR · Windows 11 x64

게임에서 PCM, MAT 2.1 또는 호환 비트스트림을 받아 SPARC DSP의 공간 처리 엔진에 전달하는 가상 재생 장치입니다. 설치된 장치는 **장치 설정 → 장치·환경 설정**에서 선택합니다.

**일반 설치는 아직 지원하지 않습니다.** Windows 설치기에서 전용 시험 PC용 파일을 선택할 수 있습니다. 휴대용 ZIP에는 드라이버가 없습니다. 빌드하면 Microsoft 서명을 받기 전의 개발용 파일이 생성됩니다. 일반 사용 환경에서 테스트 인증서 추가나 Windows 보안 설정 변경을 권장하지 않습니다.

## 시험용 선택 구성

[전용 시험 PC 안내](TESTING.ko.md)를 먼저 읽으세요. 설치기에서 **가상 AVR 시험 드라이버 파일 포함**을 선택하면 본 앱 옆에 시험 서명 파일이 추가됩니다. Windows 장치가 자동으로 등록되지는 않습니다. 앱의 장치·환경 설정에서 **가상 AVR / Windows 시작**을 열면 시험 파일 위치와 현재 부팅 모드를 확인할 수 있습니다. 다음 시작 모드 변경은 경고 확인과 Windows 관리자 승인을 거쳐 별도로 수행됩니다. 자동 재부팅이나 Secure Boot 변경은 없습니다. 시험 서명은 시스템 전반에 영향을 미치며, 일반 재생에는 필요하지 않습니다.

## 연결 조건

- 이 소스로 빌드한 엔드포인트는 비보호 DD+ / DD+ Atmos(192 kHz 2채널 캐리어)와 TrueHD MAT 1.0(192 kHz 8채널 캐리어)도 받습니다. 이전 PCM·MAT 2.1 전용 드라이버에는 이 형식이 없습니다.
- 호환 플레이어의 비트스트림 출력을 사용하세요. 실험용 객체 재생은 48 kHz 콘텐츠와 지원하는 객체 구성에 한정합니다. Windows 게임용 MAT 2.1 설정과 독립적입니다. Dolby 인증과 키는 포함하지 않습니다.

- PCM 48 kHz 2·6·8채널과 MAT 2.1의 192 kHz 8채널 전송 형식(0x63f, 48 kHz 콘텐츠)을 수신합니다. 앱과 같은 프로토콜 헤더를 사용합니다.
- 기본 출력으로 선정되지 않도록 구성했습니다. 게임별로 출력 장치를 지정하세요. 기본 장치를 요구하는 게임이나 공간 음향 공급자에서의 동작은 아직 확인하지 않았습니다.
- 보호된 신호는 전달하지 않습니다. 공개 인터페이스는 상태와 승인된 오디오만 받으며 실험용 진단 요청을 거부합니다.
- 원시 장치는 SYSTEM과 관리자만 열 수 있습니다. 일반 계정에서는 해당 사용자에게 허용된 SPARCAVRAccess 서비스가 이미 동작해야 합니다. 이 프로젝트는 서비스를 설치하지 않습니다.

## 빌드 및 검증

Visual Studio 2026 C++ x64, CMake 4.2 이상, NuGet과 Python이 필요합니다. 전체 저장소를 받은 뒤 desktop/driver에서 실행합니다.

```powershell
nuget install Microsoft.Windows.WDK.x64 -Version 10.0.28000.2526 -OutputDirectory packages
nuget install Microsoft.Windows.SDK.CPP -Version 10.0.28000.1721 -OutputDirectory packages
nuget install Microsoft.Windows.SDK.CPP.x64 -Version 10.0.28000.1721 -OutputDirectory packages
powershell.exe -NoProfile -ExecutionPolicy Bypass -File build.ps1
$tool = (Resolve-Path 'packages/Microsoft.Windows.SDK.CPP.10.0.28000.1721/c/bin/10.0.28000.0/x64/signtool.exe').Path
python test_package.py $tool
```

기존 패키지 폴더는 -KitRoot로 지정할 수 있습니다. 도구는 장치에 접근하지 않고 CTest, x64 드라이버 빌드, InfVerif, Inf2Cat과 CAB 생성을 수행합니다. 결과는 desktop/build/virtual-avr 아래에 있습니다. submission/SPARCACX.cab은 디버그 심볼을 포함한 **서명 전 제출 후보**입니다. 일반 사용자에게 배포하지 마세요.

## 배포 조건

[Microsoft 커널 서명 정책](https://learn.microsoft.com/windows-hardware/drivers/install/kernel-mode-code-signing-policy--windows-vista-and-later-)에 따라 서명한 후 앱 패키징 명령에 `--signed-avr <폴더> --signtool <SDK 도구 절대 경로>`를 추가합니다. 원본 INF 일치, SYS·INF의 카탈로그 포함, 커널 서명 정책과 Microsoft 하드웨어 게시자를 확인합니다. 이 옵션은 검증된 파일을 ZIP에 넣으며 설치나 등록은 수행하지 않습니다.

출시 전에 깨끗한 Windows에서 ROOT\SPARCAVRACX 등록, 일반 계정용 접근 서비스 설치와 다른 계정의 접근 거부, 기본 출력 유지, PCM·MAT 전환, 장치 재연결 및 제거를 검증하세요. 실제 게임의 좌표와 청취 품질도 확인해야 합니다.

Microsoft의 [AudioCodec 예제](https://github.com/microsoft/Windows-driver-samples/tree/2dc3fd3a0cc84a2933f2194e7ec0871584979071/audio/Acx/Samples/AudioCodec)를 API 참고 자료로 사용했습니다. [MS-PL 고지](src/acx/LICENSE.Microsoft)를 포함합니다.
