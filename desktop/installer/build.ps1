# SPDX-License-Identifier: AGPL-3.0-only
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$Archive,
    [string]$TrialArchive,
    [Parameter(Mandatory)][string]$Output
)
$ErrorActionPreference = 'Stop'
$zip = Get-Item -LiteralPath $Archive
if ($zip.PSIsContainer -or $zip.Extension -ne '.zip') { throw 'Expected a package.py zip file' }
if ($Output -notmatch '^[A-Za-z]:[\\/].+\.exe$' -or (Test-Path -LiteralPath $Output)) {
    throw 'Supply a fresh absolute EXE destination'
}
$parent = Get-Item -LiteralPath (Split-Path -Parent $Output)
$csc = Join-Path $env:WINDIR 'Microsoft.NET/Framework64/v4.0.30319/csc.exe'
$temp = Join-Path $parent.FullName ('sparc-setup-' + [Guid]::NewGuid().ToString('N') + '.exe')
try {
    $brand = Join-Path $PSScriptRoot "../branding"
    $extra = @("/win32icon:$brand/sparc-dsp.ico", "/resource:$brand/signature.png,SPARC.Signature")
    if ($TrialArchive) {
        $trial = Get-Item -LiteralPath $TrialArchive
        if ($trial.PSIsContainer -or $trial.Name -cne 'Virtual-AVR-Test.zip') { throw 'Expected test resource' }
        $extra += "/resource:$($trial.FullName),SPARC.Trial"
    }
    & $csc @extra /nologo /target:winexe /platform:x64 /codepage:65001 /optimize+ /warnaserror+ `
        /reference:System.IO.Compression.dll /reference:System.Windows.Forms.dll `
        /reference:System.Drawing.dll /reference:Microsoft.CSharp.dll `
        "/win32manifest:$PSScriptRoot\setup.manifest" "/resource:$($zip.FullName),SPARC.Payload" `
        "/out:$temp" "$PSScriptRoot\Setup.cs"
    if ($LASTEXITCODE -ne 0) { throw 'Setup compilation failed' }
    [IO.File]::Move($temp, $Output)
} finally {
    if (Test-Path -LiteralPath $temp -PathType Leaf) { Remove-Item -LiteralPath $temp }
}
Get-FileHash -LiteralPath $Output -Algorithm SHA256