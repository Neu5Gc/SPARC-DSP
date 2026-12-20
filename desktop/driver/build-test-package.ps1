# SPDX-License-Identifier: AGPL-3.0-only
# Windows test lab only. Never sign an arbitrary input path or alter machine trust.
#requires -Version 5.1
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$SignTool,
    [Parameter(Mandatory)][string]$Inf2Cat,
    [Parameter(Mandatory)][string]$Destination
)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest

function Get-SparcToolPath([string]$Path, [string]$Name) {
    $item = Get-Item -LiteralPath $Path
    if ($item.PSIsContainer -or $item.Name -ne $Name) { throw "Expected $Name" }
    return $item.FullName
}

function Assert-SparcSameFile([string]$File, [string]$Original) {
    if ((Get-Item -LiteralPath $File).Length -eq 0 -or
        (Get-FileHash -LiteralPath $File -Algorithm SHA256).Hash -ne
        (Get-FileHash -LiteralPath $Original -Algorithm SHA256).Hash) {
        throw "Missing or stale driver input: $File. Run build.ps1 first."
    }
}

$SignTool = Get-SparcToolPath $SignTool 'signtool.exe'
$Inf2Cat = Get-SparcToolPath $Inf2Cat 'Inf2Cat.exe'
$build = Join-Path (Split-Path -Parent $PSScriptRoot) 'build/virtual-avr'
$src = Join-Path $PSScriptRoot 'src/acx'
$unsigned = Join-Path $build 'unsigned'
Assert-SparcSameFile "$unsigned/SPARCACX.inf" "$src/SPARCACX.inf"
Assert-SparcSameFile "$unsigned/SPARCACX.sys" "$build/driver/SPARCACX.sys"
if ($Destination -notmatch '^[A-Za-z]:[\\/]') { throw 'An absolute local destination is required.' }
$out = [IO.Path]::GetFullPath($Destination)
$parent = Get-Item -LiteralPath (Split-Path -Parent $out)
if (!$parent.PSIsContainer -or (Test-Path -LiteralPath $out)) {
    throw 'Choose a new folder name under an existing directory.'
}
foreach ($reserved in @($unsigned, "$build/submission", "$build/driver", $src)) {
    if ($out.StartsWith([IO.Path]::GetFullPath($reserved) + '\', [StringComparison]::OrdinalIgnoreCase)) {
        throw 'The trial package must be separate from driver inputs and submission files.'
    }
}

# Check the signed files without importing a test certificate into a trust store.
# A signature valid up to an unknown root is expected for a fresh test signer.
# Check that exact signer separately and use Windows catalog hashes (not raw PE hashes).
if (-not ('SparcTrialVerifier' -as [type])) {
    Add-Type -TypeDefinition @'
using System;
using System.IO;
using System.Runtime.InteropServices;
using Microsoft.Win32.SafeHandles;

public static class SparcTrialVerifier {
    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
    struct FileInfo {
        public uint size;
        public string path;
        public IntPtr handle, subject;
    }
    [StructLayout(LayoutKind.Sequential)]
    struct TrustData {
        public uint size;
        public IntPtr policy, client;
        public uint ui, revocation, choice;
        public IntPtr info;
        public uint stateAction;
        public IntPtr state, url;
        public uint flags, context;
        public IntPtr settings;
    }
    [DllImport("wintrust.dll", ExactSpelling = true)]
    static extern int WinVerifyTrust(IntPtr hwnd, ref Guid action, ref TrustData data);
    [DllImport("wintrust.dll", ExactSpelling = true, CharSet = CharSet.Unicode)]
    static extern bool CryptCATAdminAcquireContext2(out IntPtr admin, IntPtr subsystem, string algorithm, IntPtr policy, uint flags);
    [DllImport("wintrust.dll", ExactSpelling = true)]
    static extern bool CryptCATAdminReleaseContext(IntPtr admin, uint flags);
    [DllImport("wintrust.dll", ExactSpelling = true)]
    static extern bool CryptCATAdminCalcHashFromFileHandle2(IntPtr admin, SafeFileHandle file, ref uint length, [Out] byte[] hash, uint flags);
    [DllImport("wintrust.dll", ExactSpelling = true, CharSet = CharSet.Unicode)]
    static extern IntPtr CryptCATOpen(string path, uint flags, IntPtr provider, uint version, uint encoding);
    [DllImport("wintrust.dll", ExactSpelling = true, CharSet = CharSet.Unicode)]
    static extern IntPtr CryptCATGetMemberInfo(IntPtr catalog, string tag);
    [DllImport("wintrust.dll", ExactSpelling = true)]
    static extern bool CryptCATClose(IntPtr catalog);

    public static void VerifySignature(string path) {
        var file = new FileInfo { size = (uint)Marshal.SizeOf(typeof(FileInfo)), path = path };
        var data = new TrustData {
            size = (uint)Marshal.SizeOf(typeof(TrustData)), ui = 2, choice = 1,
            flags = 0x1000, // WTD_CACHE_ONLY_URL_RETRIEVAL
            info = Marshal.AllocHGlobal((int)file.size)
        };
        Guid action = new Guid("00AAC56B-CD44-11D0-8CC2-00C04FC295EE");
        Marshal.StructureToPtr(file, data.info, false);
        try {
            int result = WinVerifyTrust(new IntPtr(-1), ref action, ref data);
            if (result != 0 && result != unchecked((int)0x800B0109))
                throw new InvalidDataException("Signature failed: " + path + " 0x" + result.ToString("X8"));
        } finally {
            Marshal.DestroyStructure(data.info, typeof(FileInfo));
            Marshal.FreeHGlobal(data.info);
        }
    }
    public static void VerifyMember(string catalog, string path) {
        IntPtr admin;
        if (!CryptCATAdminAcquireContext2(out admin, IntPtr.Zero, "SHA256", IntPtr.Zero, 0))
            throw new InvalidOperationException("SHA256 catalog context unavailable");
        try {
            var hash = new byte[32];
            uint length = (uint)hash.Length;
            using (var file = File.OpenRead(path)) {
                if (!CryptCATAdminCalcHashFromFileHandle2(admin, file.SafeFileHandle, ref length, hash, 0) || length != hash.Length)
                    throw new InvalidDataException("Catalog hash failed: " + path);
            }
            var handle = CryptCATOpen(catalog, 4, IntPtr.Zero, 0x200, 0);
            if (handle == IntPtr.Zero || handle == new IntPtr(-1))
                throw new InvalidDataException("Could not open catalog");
            try {
                string tag = BitConverter.ToString(hash).Replace("-", "");
                if (CryptCATGetMemberInfo(handle, tag) == IntPtr.Zero)
                    throw new InvalidDataException("Missing SHA256 catalog member: " + path);
            } finally { CryptCATClose(handle); }
        } finally { CryptCATAdminReleaseContext(admin, 0); }
    }
}
'@
}

$names = 'SPARCACX.inf', 'SPARCACX.sys', 'SPARCACX.cat', 'SPARCACX-Test.cer', 'TESTING.ko.md', 'LICENSE.Microsoft'
$stage = Join-Path $parent.FullName ('sparc-trial-' + [Guid]::NewGuid().ToString('N'))
$null = New-Item -ItemType Directory -Path $stage
try {
    $sys = Join-Path $stage 'SPARCACX.sys'
    $inf = Join-Path $stage 'SPARCACX.inf'
    $cat = Join-Path $stage 'SPARCACX.cat'
    Copy-Item -LiteralPath "$unsigned/SPARCACX.sys" -Destination $sys
    Copy-Item -LiteralPath "$unsigned/SPARCACX.inf" -Destination $inf
    Assert-SparcSameFile $sys "$build/driver/SPARCACX.sys"
    Assert-SparcSameFile $inf "$src/SPARCACX.inf"

    $key = [Security.Cryptography.RSACng]::new(3072)
    $cert = $null
    $pfx = Join-Path ([IO.Path]::GetTempPath()) ('sparc-' + [Guid]::NewGuid().ToString('N') + '.pfx')
    try {
        $request = [Security.Cryptography.X509Certificates.CertificateRequest]::new(
            'CN=SPARC Virtual AVR TEST ONLY', $key, [Security.Cryptography.HashAlgorithmName]::SHA256,
            [Security.Cryptography.RSASignaturePadding]::Pkcs1)
        $usage = [Security.Cryptography.OidCollection]::new()
        $null = $usage.Add([Security.Cryptography.Oid]::new('1.3.6.1.5.5.7.3.3'))
        $request.CertificateExtensions.Add([Security.Cryptography.X509Certificates.X509EnhancedKeyUsageExtension]::new($usage, $true))
        $request.CertificateExtensions.Add([Security.Cryptography.X509Certificates.X509KeyUsageExtension]::new('DigitalSignature', $true))
        $now = [DateTimeOffset]::UtcNow
        $cert = $request.CreateSelfSigned($now.AddMinutes(-5), $now.AddDays(90))
        $password = [Guid]::NewGuid().ToString('N')
        [IO.File]::WriteAllBytes($pfx, $cert.Export([Security.Cryptography.X509Certificates.X509ContentType]::Pfx, $password))
        [IO.File]::WriteAllBytes("$stage/SPARCACX-Test.cer", $cert.Export([Security.Cryptography.X509Certificates.X509ContentType]::Cert))
        & $SignTool sign /fd SHA256 /f $pfx /p $password $sys
        if ($LASTEXITCODE -ne 0) { throw 'Driver test signing failed' }
        & $Inf2Cat "/driver:$stage" /os:10_NI_X64 /uselocaltime
        if ($LASTEXITCODE -ne 0) { throw 'Catalog generation failed' }
        & $SignTool sign /fd SHA256 /f $pfx /p $password $cat
        if ($LASTEXITCODE -ne 0) { throw 'Catalog test signing failed' }
        foreach ($file in @($sys, $cat)) {
            [SparcTrialVerifier]::VerifySignature($file)
            $signature = Get-AuthenticodeSignature -LiteralPath $file
            if (!$signature.SignerCertificate -or $signature.SignerCertificate.Thumbprint -ne $cert.Thumbprint) {
                throw "Wrong test signer: $file"
            }
        }
    } finally {
        $password = $null
        if ($cert) { $cert.Dispose() }
        $key.Dispose()
        if (Test-Path -LiteralPath $pfx) { Remove-Item -LiteralPath $pfx -Force }
    }
    [SparcTrialVerifier]::VerifyMember($cat, $sys)
    [SparcTrialVerifier]::VerifyMember($cat, $inf)
    Assert-SparcSameFile $inf "$src/SPARCACX.inf"
    Copy-Item -LiteralPath "$PSScriptRoot/TESTING.ko.md", "$src/LICENSE.Microsoft" -Destination $stage
    $actual = @(Get-ChildItem -LiteralPath $stage -Force)
    if (($actual.Count -ne $names.Count) -or (Compare-Object $names $actual.Name)) {
        throw 'Unexpected trial package contents'
    }
    [IO.Directory]::Move($stage, $out)
} finally {
    if (Test-Path -LiteralPath $stage) {
        foreach ($name in $names) {
            $file = Join-Path $stage $name
            if (Test-Path -LiteralPath $file -PathType Leaf) { Remove-Item -LiteralPath $file -Force }
        }
        [IO.Directory]::Delete($stage, $false)
    }
}
Write-Output 'TEST ONLY. No Microsoft signature. No certificate trusted and no driver installed.'
Get-ChildItem -LiteralPath $out -File | Get-FileHash -Algorithm SHA256 | Format-List
