# SPDX-License-Identifier: AGPL-3.0-only
# Stage the public Windows assets from a tested Release build. No upload or installation.
[CmdletBinding()]
param(
    [Parameter(Mandatory)][ValidatePattern('^[0-9a-fA-F]{40}$')][string]$Revision,
    [Parameter(Mandatory)][ValidatePattern('^[A-Za-z0-9_-][A-Za-z0-9._-]{0,119}$')][string]$Tag,
    [Parameter(Mandatory)][string]$OutputDirectory,
    [Parameter(Mandatory)][string]$Juce,
    [Parameter(Mandatory)][string]$SignTool,
    [Parameter(Mandatory)][string]$Inf2Cat,
    [string]$Program
)
$ErrorActionPreference = 'Stop'
$Revision = $Revision.ToLowerInvariant()
$root = (Get-Item -LiteralPath "$PSScriptRoot\..\..").FullName
if (-not $Program) {
    $Program = Join-Path $root 'desktop\build\apps\processor\SPARCDSP_artefacts\Release\SPARC DSP.exe'
}
$app = Get-Item -LiteralPath $Program
$sdk = Get-Item -LiteralPath $Juce
$destination = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($OutputDirectory).TrimEnd('\', '/')
if ($destination -notmatch '^[A-Za-z]:\\.+' -or (Test-Path -LiteralPath $destination)) {
    throw 'Supply a new local output directory.'
}
$parent = Get-Item -LiteralPath (Split-Path -Parent $destination)

function Assert-ReleaseSources {
    $unexpected = & git -C $root ls-files --others --exclude-standard
    if ($LASTEXITCODE -ne 0 -or $unexpected) { throw 'Use a clean source directory without untracked files.' }
    & git -C $root diff --quiet --no-ext-diff $Revision --
    if ($LASTEXITCODE -ne 0) { throw "Tracked sources differ from $Revision or Git failed." }
}

& git -C $root cat-file -e "${Revision}^{commit}"
if ($LASTEXITCODE -ne 0) { throw "Unknown release commit $Revision." }
Assert-ReleaseSources

# Keep partial files outside the destination. Directory.Move refuses an existing target.
$stage = Join-Path $parent.FullName ('sparc-release-' + [Guid]::NewGuid().ToString('N'))
$archive = Join-Path $stage 'SPARC-DSP-Windows-x64.zip'
$setup = Join-Path $stage 'SPARC-DSP-Setup-x64.exe'
$manifest = Join-Path $stage 'SHA256SUMS'
$trial = Join-Path $stage 'Virtual-AVR-Test.zip'
New-Item -ItemType Directory -Path $stage | Out-Null
try {
    & python -I -B "$PSScriptRoot\package.py" $app.FullName $sdk.FullName $Revision $archive "--release-tag=$Tag" --installer-trial $trial --signtool $SignTool --inf2cat $Inf2Cat
    if ($LASTEXITCODE -ne 0) { throw 'ZIP creation or extracted application checks failed.' }
    & "$PSScriptRoot\..\installer\build.ps1" -Archive $archive -Output $setup -TrialArchive $trial
    $check = Start-Process -FilePath $setup -ArgumentList '--self-test' -Wait -PassThru -WindowStyle Hidden
    if ($check.ExitCode -ne 0) { throw "Installer self-test failed ($($check.ExitCode))." }
    & python -I -B "$PSScriptRoot\verify_windows_release.py" --trial-resource $trial $stage $Revision $Tag
    if ($LASTEXITCODE) { throw 'Optional driver payload verification failed.' }
    Remove-Item -LiteralPath $trial
    Assert-ReleaseSources

    $lines = foreach ($asset in @($archive, $setup)) {
        $hash = (Get-FileHash -LiteralPath $asset -Algorithm SHA256).Hash.ToLowerInvariant()
        "$hash  $([IO.Path]::GetFileName($asset))"
    }
    [IO.File]::WriteAllText($manifest, ($lines -join "`n") + "`n", [Text.Encoding]::ASCII)
    & python -I -B "$PSScriptRoot\verify_windows_release.py" $stage $Revision $Tag
    if ($LASTEXITCODE) { throw 'Windows release verification failed.' }
    [IO.Directory]::Move($stage, $destination)
    $lines
} finally {
    if (Test-Path -LiteralPath $stage -PathType Container) {
        foreach ($path in @($manifest, $setup, $archive, $trial)) {
            if (Test-Path -LiteralPath $path -PathType Leaf) { Remove-Item -LiteralPath $path }
        }
        [IO.Directory]::Delete($stage)
    }
}
