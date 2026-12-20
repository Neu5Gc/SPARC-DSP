# SPARC Virtual AVR 시험판 · Windows 11 x64

**격리된 드라이버 시험용 PC에서만 사용하세요.** 이 커널 드라이버는 시험 인증서로 서명했습니다. Microsoft 하드웨어 서명과 실제 게임 검증은 남아 있습니다. 일반 PCM 루프백이나 웹캠 추적만 쓸 때는 설치할 필요가 없습니다.

시험 서명 모드는 이 장치 외의 커널 코드에도 영향을 줍니다. 시험 인증서를 신뢰하면 그 인증서의 다른 서명도 신뢰할 수 있습니다. 개인용·업무용 PC에는 설치하지 마세요. 전용 시험 환경을 준비할 수 없다면 정식 서명판을 기다리세요.

## 시험 전 확인

1. 복구 가능한 시스템 이미지 또는 스냅샷을 만들고 기존 부팅 설정과 기본 오디오 장치를 기록하세요. BitLocker 복구 키도 사용할 수 있는지 확인하세요. Secure Boot 또는 조직 정책이 시험 서명을 차단하면 중단하세요. 보호 기능을 해제하거나 무결성 검사를 우회하지 마세요.
2. 배포자가 제공한 신뢰할 수 있는 별도 기록에서 패키지의 SHA-256을 확인하세요. 출처를 확인할 수 없으면 인증서를 설치하지 마세요. 아래 명령으로 세 파일의 지문과 인증서 만료일을 대조하세요. 두 서명자의 지문이 공개 인증서와 모두 같아야 합니다. 이름만으로 확인하지 마세요.

   ```powershell
   Get-PfxCertificate -FilePath .\SPARCACX-Test.cer | Select-Object Thumbprint,NotAfter
   Get-AuthenticodeSignature -LiteralPath .\SPARCACX.sys,.\SPARCACX.cat |
       ForEach-Object { $_.SignerCertificate | Select-Object Thumbprint,NotAfter }
   ```

3. 시험 PC 관리자가 Microsoft의 [시험 서명 모드 안내](https://learn.microsoft.com/windows-hardware/drivers/install/the-testsigning-boot-configuration-option)를 따라 시험 서명 사용 여부를 결정하고, 설정을 바꾼 경우 재부팅하세요. 메모리 무결성이 켜져 있으면 SYS 파일 자체에도 서명이 필요합니다. 이 시험판은 SYS와 CAT을 모두 서명합니다.
4. [Microsoft 시험 인증서 설치 안내](https://learn.microsoft.com/windows-hardware/drivers/install/installing-a-test-certificate-on-a-test-computer)에 따라 시험 PC의 **로컬 컴퓨터**에서만 `SPARCACX-Test.cer`를 신뢰할 수 있는 루트 인증 기관과 신뢰할 수 있는 게시자에 등록하세요. 시험 서명 모드만으로 설치가 끝나지는 않습니다. 설치 후 [서명 검증 안내](https://learn.microsoft.com/windows-hardware/drivers/install/verifying-the-test-signature)에 따라 카탈로그와 두 파일의 연결을 확인하세요.

## 장치 등록과 재생

관리자 권한과 Microsoft WDK의 DevGen이 필요합니다. 시험 패키지 폴더에서 [Microsoft의 루트 장치 등록 방법](https://learn.microsoft.com/windows-hardware/drivers/devtest/devcon-install)을 따르세요. 장치 관리자에서 같은 하드웨어 ID가 없는 경우에만 첫 줄을 한 번 실행하세요. 새 장치의 인스턴스 ID와 게시된 드라이버 이름(`oem숫자.inf`)을 기록하세요.

```powershell
devgen.exe /add /bus ROOT /hardwareid "ROOT\SPARCAVRACX"
pnputil.exe /add-driver .\SPARCACX.inf /install
```

- 장치 관리자에서 **SPARC Virtual AVR ACX**가 오류 없이 시작되고 기본 출력이 바뀌지 않았는지 확인하세요. 오류가 있으면 추가 등록을 반복하지 말고 아래 절차로 복원하세요.
- 일반 사용자로 SPARC DSP를 실행하려면 승인된 **SPARCAVRAccess** 서비스가 이미 작동해야 합니다. 이 시험 패키지는 서비스를 설치하지 않습니다. 원시 장치는 관리자와 SYSTEM에만 열립니다. 접근 권한이 없으면 여기서 중단하세요.
- 음량을 낮추고 게임의 출력만 **SPARC Virtual AVR**로 지정하세요. SPARC DSP에서 해당 입력과 별도의 실제 출력을 고른 뒤 PCM부터 확인하세요. MAT 2.1은 재생 화면의 실험 옵션으로 켜고 채널과 객체 표시를 확인하세요. 음소거 상태에서 음량을 올리지 마세요.

## 시험 후 복원

1. 게임 출력을 원래 장치로 되돌리고 시험 앱을 종료하세요. [PnPUtil 안내](https://learn.microsoft.com/windows-hardware/drivers/devtest/pnputil-command-syntax)에 따라 기록한 인스턴스 ID의 시험 장치만 제거하고, 해당 시험판의 게시된 INF만 제거하세요. 기존 다른 버전의 드라이버나 서비스는 유지하세요.
2. 이번에 추가한 인증서의 지문을 대조하고 두 인증서 저장소에서 해당 항목만 삭제하세요.
3. 위 Microsoft 부팅 설정 안내에 따라 시험 서명 모드를 원래 상태로 복원하고 재부팅하세요. 기본 오디오 장치, 보안 설정과 인증서 제거 상태를 확인하세요. 확신할 수 없다면 시험 전 이미지로 복원하세요.

## 개발자가 시험 파일을 만들 때

저장소의 `desktop/driver`에서 `build.ps1`로 현재 소스를 빌드한 후 Windows PowerShell 5.1에서 실행하세요. `$signTool`과 `$inf2Cat`에는 각각 SDK의 SignTool.exe와 WDK의 Inf2Cat.exe 경로를 지정하세요. 결과 폴더는 새 이름이어야 합니다.

```powershell
.\build-test-package.ps1 -SignTool $signTool -Inf2Cat $inf2Cat -Destination (Join-Path $PWD 'SPARCACX-TestOnly')
```

매번 새로 만든 90일짜리 시험용 키를 사용합니다. 스크립트는 임시 PFX를 정리하고 공개 CER만 결과에 남깁니다. 인증서 신뢰, 부팅 설정, 장치 등록은 변경하지 않습니다. 시험판은 관리되는 시험 환경에만 제공하고 일반 배포 ZIP 또는 Microsoft 제출용 CAB에 섞지 마세요.
