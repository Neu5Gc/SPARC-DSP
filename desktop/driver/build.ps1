# Build and validate only. Does not install devices, add certificates or sign code.
param([string]$KitRoot = (Join-Path $PSScriptRoot 'packages'))
$ErrorActionPreference = 'Stop'
$kit = (Resolve-Path -LiteralPath $KitRoot).Path
$src = Join-Path $PSScriptRoot 'src/acx'
$out = Join-Path (Split-Path -Parent $PSScriptRoot) 'build/virtual-avr'
$wdk = Join-Path $kit 'Microsoft.Windows.WDK.x64.10.0.28000.2526/c'
$vswhere = Join-Path ([Environment]::GetFolderPath('ProgramFilesX86')) 'Microsoft Visual Studio/Installer/vswhere.exe'
$vs = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (!$vs) { throw 'Visual Studio 2026 C++ required' }
function Assert-SparcResult($step) { if ($LASTEXITCODE -ne 0) { throw "$step failed ($LASTEXITCODE)" } }

cmake -S $src -B "$out/tests" -G 'Visual Studio 18 2026' -A x64
Assert-SparcResult Configure
cmake --build "$out/tests" --config Release --parallel 2
Assert-SparcResult 'Contract build'
ctest --test-dir "$out/tests" -C Release --output-on-failure
Assert-SparcResult 'Contract tests'
& "$vs/MSBuild/Current/Bin/MSBuild.exe" "$src/SPARCACX.vcxproj" /m:1 /v:minimal /p:Configuration=Release /p:Platform=x64 "/p:SparcKitRoot=$kit"
Assert-SparcResult 'Kernel build'
$package = Join-Path $out 'unsigned'
New-Item -ItemType Directory -Force -Path $package | Out-Null
Copy-Item -LiteralPath "$out/driver/SPARCACX.sys","$src/SPARCACX.inf" -Destination $package -Force
$verifier = Get-ChildItem $wdk -Recurse -Filter InfVerif.exe | Where-Object FullName -Match 'x64' | Select-Object -First 1
$catalog = Get-ChildItem $wdk -Recurse -Filter Inf2Cat.exe | Select-Object -First 1
if (!$verifier -or !$catalog) { throw 'Missing WDK INF or catalog tools' }
& $verifier.FullName /w "$package/SPARCACX.inf"
Assert-SparcResult 'INF validation'
& $catalog.FullName "/driver:$package" /os:10_NI_X64 /uselocaltime
Assert-SparcResult Catalog
$cab = Join-Path $out 'submission'
New-Item -ItemType Directory -Force -Path $cab | Out-Null
Push-Location -LiteralPath $cab
try {
    Copy-Item -LiteralPath "$PSScriptRoot/SPARCACX.ddf" -Destination $cab -Force
    & "$env:SystemRoot/System32/makecab.exe" /F SPARCACX.ddf
    Assert-SparcResult 'Local CAB'
    & "$env:SystemRoot/System32/expand.exe" -D SPARCACX.cab
    Assert-SparcResult 'CAB list'
    Get-FileHash -LiteralPath SPARCACX.cab | Format-List
} finally { Pop-Location }
Get-ChildItem $package -File | Get-FileHash | Format-List
Write-Output 'Unsigned build only. Microsoft signing required before distribution.'
