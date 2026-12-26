# 통합 앱 출시 준비

두 스크립트는 로컬에서 출시 파일을 준비합니다. GitHub에 게시하거나 태그를 만들지 않습니다. 공개할 커밋을 먼저 정하고 깨끗한 작업본에서 빌드하세요. 컴파일된 앱의 출처는 파일 이름만으로 확인할 수 없으므로 빌드 기록과 커밋, 실행 파일 SHA-256을 함께 보관합니다.

## Windows x64

[Windows 빌드](../../desktop/README.md#build)와 루트·desktop의 Release 시험을 마친 뒤 저장소 루트에서 PowerShell로 실행합니다. JUCE 8.0.12 경로를 `JUCE_DIR`에 설정하세요. 빌드에는 Eigen 3.4.0 헤더가 필요하고 패키징에는 Python 3과 .NET Framework 4.8이 필요합니다. MIMO 설계 변경 시 [C++·Python 대조 시험](../../desktop/README.md#low-band-mimo)을 실행하세요. 사용자용 패키지에는 설정 스키마만 포함하며 Python 계산 스크립트는 넣지 않습니다. 아래 태그 예시는 실제로 게시할 이름으로 바꾸세요.

```powershell
$revision = git rev-parse HEAD
$tag = 'desktop-preview-YYYYMMDD'
powershell.exe -NoProfile -ExecutionPolicy Bypass -File desktop/scripts/release_windows.ps1 -Revision $revision -Tag $tag -Juce $env:JUCE_DIR -SignTool $env:SIGNTOOL -Inf2Cat $env:INF2CAT -OutputDirectory "desktop/build/$tag"
if ($LASTEXITCODE -ne 0) { throw 'Release staging failed' }
```

기존 폴더를 덮어쓰지 않습니다. ZIP을 다시 풀어 장치 연결 없이 재생 화면과 측정 창을 검사하고, 그 ZIP을 내장한 설치기의 임시 설치·업데이트·복구 시험이 끝나면 다음 파일을 한 폴더에 둡니다.

| 파일 | 용도 |
| --- | --- |
| `SPARC-DSP-Setup-x64.exe` | 권장 설치기. 사용자별 설치와 선택형 웹캠 트래커 |
| `SPARC-DSP-Windows-x64.zip` | 압축을 전부 풀고 실행하는 휴대용 앱 |
| `SHA256SUMS` | 위 두 파일을 대조하는 해시 목록 |

먼저 [드라이버 빌드](../../desktop/driver/README.md)를 마치고 SIGNTOOL과 INF2CAT에 SDK·WDK 도구의 절대 경로를 지정하세요. 설치기는 ZIP 원본과 [전용 시험 PC](../../desktop/driver/TESTING.ko.md) 선택 파일 6개를 서로 다른 리소스로 내장합니다. 시험 파일의 생성이나 검증이 실패하면 게시하지 않습니다. 일반 설치와 ZIP에는 시험 파일이 풀리지 않습니다. 설치기 생성 단계에서 제작자 서명은 추가되지 않습니다. 별도 서명을 하면 최종 파일로 설치기 자체 시험과 해시 생성을 다시 수행하세요.

## macOS arm64

[macOS 빌드](../../desktop/README.md#macos)와 시험을 마칩니다. 실제 Mac에서 마이크·시스템 오디오 권한을 승인한 뒤 다른 앱의 신호가 들어오는지, 자기 출력이 되먹임되지 않는지, 장치를 바꿀 수 있는지와 측정 창에서 스윕이 동작하는지 확인하세요. 무음 입력만으로는 수신을 검증할 수 없습니다.

Developer ID로 서명하고 공증한 뒤 티켓을 붙입니다. 공증에는 강화된 런타임이 필요합니다. 이때 빌드가 만든 권한 파일을 함께 지정하지 않으면 macOS가 마이크를 묻지도 않고 막고, 다른 회사의 VST3 플러그인도 열리지 않습니다. `$TAG`는 게시할 릴리스 태그이며 앱의 업데이트 확인에 쓰입니다. 서명 전에 넣어야 합니다. `$IDENTITY`와 `$PROFILE`은 본인의 서명 이름과 `notarytool`에 저장한 프로필 이름입니다.

```sh
cd desktop/build/apps/processor/SPARCDSP_artefacts
printf %s "$TAG" > "Release/SPARC DSP.app/Contents/Resources/RELEASE-TAG.txt"
codesign --force --options runtime --timestamp --entitlements JuceLibraryCode/SPARCDSP.entitlements --sign "$IDENTITY" "Release/SPARC DSP.app"
ditto -c -k --keepParent "Release/SPARC DSP.app" notarize.zip
xcrun notarytool submit notarize.zip --keychain-profile "$PROFILE" --wait
xcrun stapler staple "Release/SPARC DSP.app"
```

아래 명령은 키나 인증 정보를 받지 않습니다. 앱과 출력 폴더는 저장소 밖에 두세요.

```sh
python3 -B desktop/scripts/test_package_macos.py
python3 -B desktop/scripts/test_release_files.py
python3 -B desktop/scripts/package_macos.py "/path/SPARC DSP.app" "/path/JUCE" "$(git rev-parse HEAD)" "/path/SPARC-DSP-macOS-arm64.zip" --release-tag "$TAG"
shasum -a 256 "/path/SPARC-DSP-macOS-arm64.zip"
```

원본과 압축 해제본의 arm64 실행 파일, 최소 macOS 버전, 아이콘, 권한 설명과 권한 파일, SOFA·MIMO 리소스, 서명, 공증 티켓, Gatekeeper 평가를 대조하고 장치 연결 없이 모든 화면을 그려 봅니다. 합성 시험은 실제 Mac에서의 검사를 대신할 수 없습니다. 새 리소스가 필요하면 목록과 시험을 함께 갱신하세요.

## 게시 전 점검

- [ ] 출시 태그와 동봉 `SOURCE.txt`가 같은 공개 커밋을 가리키고 JUCE 소스 링크를 열 수 있다.
- [ ] 실제 설치 및 제거, 이전 프로젝트 다시 열기, 재생과 측정, 선택 구성 요소를 대상 OS에서 확인했다.
- [ ] 시험한 OS, 서명 상태, 미검증 기능을 릴리스 설명에 적었다. 실제 게임의 MAT 2.1 객체 위치와 청취 결과를 자동 시험과 구분했다.
- [ ] 각 플랫폼에서 검증한 파일만 첨부했다. Windows와 Mac을 한 릴리스에 제공할 경우 최종 해시 목록에 양쪽 파일을 모두 넣었다.
- [ ] 게시 뒤 내려받은 바이트를 해시와 대조하고, README의 다운로드 링크를 검증했다. Windows에서는 설치된 앱의 업데이트 확인도 검증했다.

## Windows 다운로드가 뒤처지지 않도록 관리하기

재생·측정·설치 동작이 바뀐 PR을 병합하면, 새 Windows 배포가 필요한지 같은 작업에서 확인합니다. [Releases](https://github.com/Neu5Gc/SPARC-DSP/releases)에서 가장 최근에 공개한 Windows 설치기와 ZIP의 태그를 찾습니다. 사전 출시판도 포함합니다. GitHub의 기본 소스 ZIP과 초안은 제외합니다.

1. 태그가 가리키는 커밋과 현재 공개 main을 대조합니다. `git diff --stat <태그> origin/main -- desktop src assets CMakeLists.txt`로 시작하고, 패키지 스크립트가 읽는 공용 파일과 의존성도 확인합니다. PR을 미리 배포한 경우 태그 쪽에만 있는 기능이 사라지지 않는지 확인합니다. 문서만 바뀌거나 이미 배포한 내용과 같으면 재빌드하지 않습니다.
2. 변경이 있으면 공개 커밋과 고유 태그로 위의 Windows 절차를 수행합니다. 기존 태그의 파일을 교체하지 않습니다. 지원 범위, 달라진 점과 미검증 항목을 적고 승인된 범위에서 설치기·ZIP·SHA256SUMS를 함께 게시합니다. 검증이 막히면 원인과 다음 확인 항목을 PR에 남깁니다.
3. 게시 전과 게시 후 각각 아래 명령을 실행합니다. 게시 후에는 빈 폴더로 세 파일을 다시 내려받고, **게시 전 보관한 SHA256SUMS와 다시 받은 목록이 같은지도** 확인합니다. 검증기는 설치기 안의 ZIP, ZIP 내부 파일별 체크섬, 대응 소스 커밋과 앱의 업데이트 태그를 검사합니다. 파일 서명이나 장치 동작을 검증하는 명령은 아닙니다.

```powershell
python -I -B desktop/scripts/verify_windows_release.py $directory $revision $tag
if ($LASTEXITCODE -ne 0) { throw 'Windows release verification failed' }
```

README의 공통 다운로드 링크는 릴리스 목록을 가리킵니다. 릴리스별 설치기와 ZIP 링크에는 그 릴리스의 태그를 씁니다. 앱의 **업데이트 확인**은 공개된 Windows 파일의 게시 시각과 설치 폴더의 `RELEASE-TAG.txt`를 사용합니다. 게시 뒤 새 태그가 표시되는지 확인하세요.
