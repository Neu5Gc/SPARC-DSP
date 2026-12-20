param(
    [ValidateSet("Debug", "Release")]
    [string]$Config = "Release",
    [ValidateSet("Public", "Asio")]
    [string]$Flavor = "Public",
    [string[]]$Target = @("SPARCDSP"),
    [switch]$NoConfigure,
    # Optional candidate output for a running app; prerequisites must already be built.
    [string]$CandidateOutputDirectory = "",
    # Aggregate cap for this build tree, including internal linker threads.
    [ValidateRange(1, 50)]
    [int]$CpuLimitPercent = 10,
    # Supplying CpuLimitPercent retains the fixed QA policy. Normal builds adapt.
    [ValidateSet('Adaptive', 'Fixed')]
    [string]$CpuPolicy = 'Adaptive',
    # CMake dependency jobs within the same aggregate CPU-capped build tree.
    [ValidateRange(1, 32)]
    [int]$ParallelJobs = 1,
    # Optional persistent JSON receipt; stdout always reports the same controls.
    [string]$BuildControlReceiptPath = "",
    # Lightweight control check only: never configures, compiles or packages.
    [switch]$ValidateCpuLimitOnly
)

$ErrorActionPreference = "Stop"
$adaptive = $CpuPolicy -eq 'Adaptive' -and -not $PSBoundParameters.ContainsKey('CpuLimitPercent')
if ($adaptive -and -not $PSBoundParameters.ContainsKey('ParallelJobs')) { $ParallelJobs = 16 }
if (-not $adaptive -and $ParallelJobs -gt 4) { throw 'Fixed QA policy retains a maximum of four requested CMake jobs.' }
$expectedCpuPercent = if ($adaptive) { 100 } else { $CpuLimitPercent }
$codegenThreads = if ($adaptive) { 8 } else { 1 }

# Isolate the job from the caller's shell/Codex and any future unrelated work.
# Encoded CLIXML preserves Target arrays, switches and paths without shell quoting.
$budgetReady = $env:SPARC_BUILD_BUDGET_PID -eq [string]$PID -and
    ('Sparc.BuildCpuBudget' -as [type])
if ($budgetReady) { $budgetReady = [Sparc.BuildCpuBudget]::ReadPercent() -eq $expectedCpuPercent }
if ($budgetReady) {
    $budgetReady = $env:SPARC_BUILD_AFFINITY_PID -eq [string]$PID -and ('Sparc.BuildL3Affinity' -as [type])
    if ($budgetReady) { $budgetReady = [Sparc.BuildL3Affinity]::CurrentMatches() }
}
if (-not $budgetReady) {
    $forward = @{}
    foreach ($key in $PSBoundParameters.Keys) {
        $value = $PSBoundParameters[$key]
        if ($value -is [Management.Automation.SwitchParameter]) { $value = [bool]$value }
        $forward[$key] = $value
    }
    if (-not $adaptive) { $forward['CpuLimitPercent'] = $CpuLimitPercent }
    $forward['CpuPolicy'] = if ($adaptive) { 'Adaptive' } else { 'Fixed' }
    $forward['ParallelJobs'] = $ParallelJobs
    $serialized = [Convert]::ToBase64String([Text.Encoding]::UTF8.GetBytes(
        [Management.Automation.PSSerializer]::Serialize($forward)))
    $budgetPath = (Join-Path $PSScriptRoot 'build-cpu-budget.ps1').Replace("'", "''")
    $affinityPath = (Join-Path $PSScriptRoot 'build-l3-affinity.ps1').Replace("'", "''")
    $entryPath = $PSCommandPath.Replace("'", "''")
    $bootstrap = @"
`$ErrorActionPreference = 'Stop'
`$ProgressPreference = 'SilentlyContinue'
`$parameters = [Management.Automation.PSSerializer]::Deserialize([Text.Encoding]::UTF8.GetString([Convert]::FromBase64String('$serialized')))
. '$budgetPath'
if (`$parameters['CpuPolicy'] -eq 'Adaptive') { Enter-SparcBuildCpuBudget -Percent 25 -Adaptive -AdaptiveJobs `$parameters['ParallelJobs'] }
else { Enter-SparcBuildCpuBudget -Percent `$parameters['CpuLimitPercent'] }
`$env:SPARC_BUILD_BUDGET_PID = [string]`$PID
. '$affinityPath'
`$null = Enter-SparcBuildL3Affinity -Adaptive:(`$parameters['CpuPolicy'] -eq 'Adaptive')
`$env:SPARC_BUILD_AFFINITY_PID = [string]`$PID
& '$entryPath' @parameters
exit `$LASTEXITCODE
"@
    $encoded = [Convert]::ToBase64String([Text.Encoding]::Unicode.GetBytes($bootstrap))
    $hostExecutable = [Diagnostics.Process]::GetCurrentProcess().MainModule.FileName
    & $hostExecutable -NoProfile -NonInteractive -InputFormat Text -OutputFormat Text -ExecutionPolicy Bypass -EncodedCommand $encoded
    exit $LASTEXITCODE
}

$repoRoot = Split-Path -Parent $PSScriptRoot
if ($adaptive) { $ParallelJobs = [int]$env:SPARC_BUILD_ADAPTIVE_JOBS }
function Test-SparcMsvcLinkControl {
    foreach ($value in @($env:LINK, $env:_LINK_)) {
        if ($value -notmatch "(?i)(?:^|\s)/CGTHREADS:$codegenThreads\s*`$") {
            throw "Scoped LINK and _LINK_ must both end with /CGTHREADS:$codegenThreads."
        }
    }
    $cache = Join-Path $repoRoot $(if ($Flavor -eq 'Asio') { 'out/asio/CMakeCache.txt' } else { 'build/CMakeCache.txt' })
    $linker = $null
    if (Test-Path -LiteralPath $cache -PathType Leaf) {
        $line = Get-Content -LiteralPath $cache | Where-Object { $_ -match '^CMAKE_LINKER:FILEPATH=' } | Select-Object -First 1
        if ($line) { $linker = $line.Substring($line.IndexOf('=') + 1) }
    }
    if (-not $linker) {
        $installer = Join-Path ([Environment]::GetEnvironmentVariable('ProgramFiles(x86)')) 'Microsoft Visual Studio/Installer/vswhere.exe'
        if (Test-Path -LiteralPath $installer -PathType Leaf) {
            $available = @(& $installer -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -find 'VC\Tools\MSVC\**\bin\Hostx64\x64\link.exe')
            if ($LASTEXITCODE -eq 0) { $linker = $available | Sort-Object -Descending | Select-Object -First 1 }
        }
    }
    if (-not $linker -or -not (Test-Path -LiteralPath $linker -PathType Leaf)) {
        throw 'Cannot verify the selected MSVC linker before building.'
    }
    $tool = Get-Item -LiteralPath $linker
    if ($tool.VersionInfo.CompanyName -ne 'Microsoft Corporation' -or $tool.VersionInfo.OriginalFilename -ine 'LINK.EXE' -or
        $tool.VersionInfo.FileDescription -notmatch 'Incremental Linker') {
        throw 'Selected linker does not identify as the Microsoft MSVC linker.'
    }
    # Help only: no object input/output and no compilation or link job. MSVC
    # 14.51 returns 1100 for help; retain that observed exit in the receipt.
    $help = @(& $tool.FullName "/CGTHREADS:$codegenThreads" /? 2>&1)
    $helpCode = $LASTEXITCODE
    $helpText = $help -join "`n"
    if ($helpCode -notin @(0, 1100) -or $helpText -notmatch 'Microsoft.*Incremental Linker' -or
        $helpText -match '(?i)LNK4044|D9002|unrecognized option|unknown option') {
        throw "Selected MSVC linker rejected the control/help probe (exit $helpCode)."
    }
    [ordered]@{
        path = $tool.FullName; fileVersion = $tool.VersionInfo.FileVersion;
        sha256 = (Get-FileHash -LiteralPath $tool.FullName -Algorithm SHA256).Hash;
        helpProbeExitCode = $helpCode; codegenThreads = $codegenThreads;
        environmentPrefix = $env:LINK; environmentSuffix = $env:_LINK_;
        optionReference = 'https://learn.microsoft.com/en-us/cpp/build/reference/cgthreads-compiler-threads';
        environmentReference = 'https://learn.microsoft.com/en-us/cpp/build/reference/linking';
        scope = 'Documented MSVC LTCG codegen control; help/identity verified. This is not an observed live LTCG thread-count measurement.'
    }
}
$affinity = [Sparc.BuildL3Affinity]::ReadApplied()
$controlReceipt = [ordered]@{
    schemaVersion = 3; phase = 'controls-ready'; utc = [DateTime]::UtcNow.ToString('o'); processId = $PID;
    cpuPolicy = if ($adaptive) { 'Adaptive' } else { 'Fixed' };
    cpuLimitPercent = [Sparc.BuildCpuBudget]::ReadPercent(); hardCap = $true;
    affinityPolicy = if ($adaptive) { 'busy-four-normal-ccd-cores-idle-both-ccds' } else { 'normal-l3-ccd-four-physical-cores' }; affinity = $affinity;
    jobPriorityClass = [Sparc.BuildCpuBudget]::ReadPriorityClass();
    processPriorityClass = [string][Diagnostics.Process]::GetCurrentProcess().PriorityClass;
    jobAffinityMaskHex = [Sparc.BuildCpuBudget]::ReadAffinityMaskHex();
    affinityReadbackHex = [Sparc.BuildL3Affinity]::ReadMaskHex([Diagnostics.Process]::GetCurrentProcess().Handle);
    buildStarted = $false; config = $Config; flavor = $Flavor; targets = @($Target);
    noConfigure = [bool]$NoConfigure; requestedBuildParallelism = $ParallelJobs;
    candidateOutputDirectory = $CandidateOutputDirectory; compilerOptions = $env:_CL_;
    parallelLevel = $env:CMAKE_BUILD_PARALLEL_LEVEL;
    linkerEnvironmentPrefix = $env:LINK; linkerEnvironmentSuffix = $env:_LINK_;
    linkerCodegenThreads = $codegenThreads;
    adaptiveSample = if ($adaptive) { [Sparc.AdaptiveBuildPolicy]::Snapshot() } else { $null };
    adaptiveMemoryBudget = if ($adaptive) { $env:SPARC_BUILD_ADAPTIVE_MEMORY } else { $null };
    controllerSha256 = (Get-FileHash -LiteralPath $PSCommandPath -Algorithm SHA256).Hash;
    budgetHelperSha256 = (Get-FileHash -LiteralPath (Join-Path $PSScriptRoot 'build-cpu-budget.ps1') -Algorithm SHA256).Hash;
    affinityHelperSha256 = (Get-FileHash -LiteralPath (Join-Path $PSScriptRoot 'build-l3-affinity.ps1') -Algorithm SHA256).Hash
    adaptiveHelperSha256 = (Get-FileHash -LiteralPath (Join-Path $PSScriptRoot 'build-adaptive-policy.cs') -Algorithm SHA256).Hash
}
function Write-SparcBuildControlReceipt {
    param([switch]$JsonOnly)
    $json = $controlReceipt | ConvertTo-Json -Depth 10
    if ($BuildControlReceiptPath) {
        $receiptPath = [IO.Path]::GetFullPath($BuildControlReceiptPath)
        $null = [IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($receiptPath))
        [IO.File]::WriteAllText($receiptPath, $json, [Text.UTF8Encoding]::new($false))
    }
    if ($JsonOnly) { Write-Output $json }
    else { Write-Host ('SPARC_BUILD_CONTROL ' + ($controlReceipt | ConvertTo-Json -Depth 10 -Compress)) }
}
function Complete-SparcBuild {
    param([int]$ExitCode)
    if ($adaptive) { [Sparc.AdaptiveBuildPolicy]::Stop(); $controlReceipt['finalAdaptiveSample'] = [Sparc.AdaptiveBuildPolicy]::Snapshot() }
    $controlReceipt['phase'] = if ($ExitCode -eq 0) { 'completed' } else { 'failed' }
    $controlReceipt['exitCode'] = $ExitCode
    $controlReceipt['finishedUtc'] = [DateTime]::UtcNow.ToString('o')
    $controlReceipt['finalCpuLimitPercent'] = [Sparc.BuildCpuBudget]::ReadPercent()
    $controlReceipt['finalJobAffinityMaskHex'] = [Sparc.BuildCpuBudget]::ReadAffinityMaskHex()
    $controlReceipt['finalAffinityReadbackHex'] = [Sparc.BuildL3Affinity]::ReadMaskHex([Diagnostics.Process]::GetCurrentProcess().Handle)
    $controlReceipt['finalJobPriorityClass'] = [Sparc.BuildCpuBudget]::ReadPriorityClass()
    if ($controlReceipt.finalCpuLimitPercent -ne $expectedCpuPercent -or (-not [Sparc.BuildL3Affinity]::CurrentMatches()) -or
        ((-not $adaptive) -and $controlReceipt.finalJobAffinityMaskHex -ne $controlReceipt.jobAffinityMaskHex)) {
        $controlReceipt['phase'] = 'control-readback-failed'
        $controlReceipt['exitCode'] = 1
        Write-SparcBuildControlReceipt
        throw 'Build CPU/normal-CCD control read-back changed during the build.'
    }
    Write-SparcBuildControlReceipt
    exit $ExitCode
}
trap {
    $failure = $_
    if ($adaptive -and ('Sparc.AdaptiveBuildPolicy' -as [type])) { [Sparc.AdaptiveBuildPolicy]::Stop() }
    if ($null -ne $controlReceipt) {
        $controlReceipt['phase'] = 'failed'
        $controlReceipt['error'] = $_.Exception.Message
        $controlReceipt['finishedUtc'] = [DateTime]::UtcNow.ToString('o')
        try { Write-SparcBuildControlReceipt }
        catch { Write-Warning ('Cannot write build failure receipt: ' + $_.Exception.Message) }
    }
    throw $failure
}

$controlReceipt['linkerVerification'] = Test-SparcMsvcLinkControl

if ($ValidateCpuLimitOnly) {
    # A sleeping descendant checks inheritance without a CPU stress test/build.
    $expectedAffinity = if ($affinity.Applicable) { $affinity.AllowedMaskHex } else { $affinity.InitialProcessMaskHex }
    $probeReceiptPath = if ($BuildControlReceiptPath) { [IO.Path]::GetFullPath($BuildControlReceiptPath) + '.probe.json' }
        else { Join-Path ([IO.Path]::GetTempPath()) "sparc-build-affinity-probe-$PID.json" }
    $null = [IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($probeReceiptPath))
    $probeReceiptLiteral = $probeReceiptPath.Replace("'", "''")
    $probeHelperLiteral = (Join-Path $PSScriptRoot 'build-l3-affinity.ps1').Replace("'", "''")
    # This new sleeping child also attempts to widen its own mask. The job limit
    # must keep it on the selected CCD; no existing process is changed.
    $probeCommand = if ($affinity.Applicable) { @"
`$process = [Diagnostics.Process]::GetCurrentProcess()
. '$probeHelperLiteral'
Initialize-SparcBuildL3Affinity
`$nativeBefore = [Sparc.BuildL3Affinity]::ReadMaskHex(`$process.Handle)
`$changeAccepted = `$false
try { `$process.ProcessorAffinity = [IntPtr][Convert]::ToInt64('$($affinity.SystemMaskHex)'.Substring(2),16) } catch { }
`$cachedAfter = '0x' + `$process.ProcessorAffinity.ToInt64().ToString('X16')
`$nativeAfter = [Sparc.BuildL3Affinity]::ReadMaskHex(`$process.Handle)
`$priority = [string]`$process.PriorityClass
`$linkControl = `$env:LINK -match '(?i)(?:^|\s)/CGTHREADS:$codegenThreads\s*$' -and `$env:_LINK_ -match '(?i)(?:^|\s)/CGTHREADS:$codegenThreads\s*$'
`$retained = `$nativeBefore -eq '$expectedAffinity' -and `$nativeAfter -eq '$expectedAffinity' -and `$priority -eq 'BelowNormal' -and `$linkControl
`$observation = [ordered]@{ pid = `$PID; expectedMaskHex = '$expectedAffinity'; attemptedMaskHex = '$($affinity.SystemMaskHex)'; nativeBeforeMaskHex = `$nativeBefore; cachedAfterMaskHex = `$cachedAfter; nativeAfterMaskHex = `$nativeAfter; retained = `$retained; priorityClass = `$priority; linkControlInherited = `$linkControl; linkerEnvironmentPrefix = `$env:LINK; linkerEnvironmentSuffix = `$env:_LINK_ }
[IO.File]::WriteAllText('$probeReceiptLiteral', (`$observation | ConvertTo-Json), [Text.UTF8Encoding]::new(`$false))
Start-Sleep -Seconds 3
if (`$retained) { exit 23 } else { exit 24 }
"@ } else { 'Start-Sleep -Seconds 3; exit 23' }
    $probeEncoded = [Convert]::ToBase64String([Text.Encoding]::Unicode.GetBytes($probeCommand))
    $probe = Start-Process -FilePath ([Diagnostics.Process]::GetCurrentProcess().MainModule.FileName) `
        -ArgumentList @('-NoProfile', '-NonInteractive', '-EncodedCommand', $probeEncoded) `
        -WindowStyle Hidden -PassThru
    $member = [Sparc.BuildCpuBudget]::Contains($probe.Handle)
    $descendantAffinity = [Sparc.BuildL3Affinity]::ReadMaskHex($probe.Handle)
    $probe.WaitForExit()
    $controlReceipt['descendantMember'] = $member
    $controlReceipt['descendantAffinityReadbackHex'] = $descendantAffinity
    $controlReceipt['descendantAffinityMatches'] = $descendantAffinity -eq $expectedAffinity
    $controlReceipt['descendantCannotWidenJobAffinity'] = $affinity.Applicable -and $probe.ExitCode -eq 23
    $controlReceipt['reservedPhysicalCoresExcluded'] = $affinity.Applicable -and $affinity.ReservedCores.Length -ge 2 -and $controlReceipt.descendantAffinityMatches
    if ($affinity.Applicable -and (Test-Path -LiteralPath $probeReceiptPath -PathType Leaf)) {
        $controlReceipt['descendantWidenProbe'] = Get-Content -LiteralPath $probeReceiptPath -Raw | ConvertFrom-Json
        $controlReceipt['descendantWidenProbePath'] = $probeReceiptPath
    }
    $controlReceipt['probeExitCode'] = $probe.ExitCode
    $controlReceipt['phase'] = 'control-validation'
    $controlReceipt['passed'] = $member -and $probe.ExitCode -eq 23 -and $controlReceipt.descendantAffinityMatches
    Write-SparcBuildControlReceipt -JsonOnly
    if (-not $controlReceipt.passed) { throw 'Build CPU/normal-CCD descendant control check failed.' }
    exit 0
}
Write-SparcBuildControlReceipt
Write-Host "Build policy: $($controlReceipt.cpuPolicy); CPU rate $expectedCpuPercent%; initial job affinity $($controlReceipt.jobAffinityMaskHex); requested parallel jobs: $ParallelJobs; MSVC LTCG threads: $codegenThreads."

Set-Location $repoRoot

function Repair-ProcessPathEnvironment {
    $vars = [System.Environment]::GetEnvironmentVariables("Process")
    $pathValue = $vars["Path"]

    if ([string]::IsNullOrEmpty($pathValue)) {
        $pathValue = $vars["PATH"]
    }

    if ([string]::IsNullOrEmpty($pathValue)) {
        return
    }

    # Codex App can inject both Path and PATH. MSBuild/CL may crash when both
    # spellings exist in the same process environment, so keep the Windows-style
    # Path entry only before launching CMake/MSBuild.
    [System.Environment]::SetEnvironmentVariable("PATH", $null, "Process")
    [System.Environment]::SetEnvironmentVariable("Path", $pathValue, "Process")
}

Repair-ProcessPathEnvironment

# MSBuild launches Windows PowerShell for POST_BUILD packaging through cmd.exe.
# Unlike a direct pwsh -> powershell invocation, that path does not remove PS7
# modules from the inherited PSModulePath. Utility7 shadows Utility3.1 there,
# making built-in Get-FileHash unavailable. Configure only this process's child
# environment; neither installed modules nor persistent settings are changed.
if ($PSVersionTable.PSEdition -eq 'Core' -and $env:OS -eq 'Windows_NT') {
    $windowsModuleRoot = Join-Path $env:SystemRoot 'System32/WindowsPowerShell/v1.0/Modules'
    if (-not (Test-Path -LiteralPath $windowsModuleRoot -PathType Container)) {
        throw 'Windows PowerShell modules required for build packaging are unavailable.'
    }
    $windowsModulePaths = @(
        (Join-Path ([Environment]::GetFolderPath('MyDocuments')) 'WindowsPowerShell/Modules'),
        (Join-Path $env:ProgramFiles 'WindowsPowerShell/Modules'),
        $windowsModuleRoot
    )
    $env:PSModulePath = $windowsModulePaths -join [IO.Path]::PathSeparator
}

$configurePreset = if ($Flavor -eq "Asio") { "vs2026-asio" } else { "vs2026" }
$controlReceipt['buildStarted'] = $true
$controlReceipt['phase'] = 'running'
Write-SparcBuildControlReceipt
if (-not $NoConfigure) {
    cmake --preset $configurePreset
    if ($LASTEXITCODE -ne 0) {
        Complete-SparcBuild -ExitCode $LASTEXITCODE
    }
}

$buildPreset = if ($Flavor -eq "Asio") {
    if ($Config -eq "Debug") { "debug-asio" } else { "release-asio" }
} else {
    if ($Config -eq "Debug") { "debug" } else { "release" }
}
$buildArguments = @("--build", "--preset", $buildPreset, "--parallel", [string]$ParallelJobs)
if ($Target.Count -gt 0) {
    $buildArguments += "--target"
    $buildArguments += $Target
}

if (-not [string]::IsNullOrWhiteSpace($CandidateOutputDirectory)) {
    if ($Target.Count -ne 1 -or $Target[0] -ne "SPARCDSP") {
        throw "CandidateOutputDirectory is only supported for the SPARCDSP target. Build its prerequisites first."
    }
    $candidatePath = [System.IO.Path]::GetFullPath($CandidateOutputDirectory)
    $buildArguments += @("--", "/p:OutDir=$candidatePath\", "/p:BuildProjectReferences=false")
}

cmake @buildArguments
if ($LASTEXITCODE -ne 0) { Complete-SparcBuild -ExitCode $LASTEXITCODE }
Complete-SparcBuild -ExitCode 0
