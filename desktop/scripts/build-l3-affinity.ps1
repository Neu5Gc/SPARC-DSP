# Loaded only by the dedicated CPU-capped build shell. Discovery is read-only;
# Enter explicitly constrains that build job and all compiler/linker descendants.
function Initialize-SparcBuildL3Affinity {
    if ($env:OS -ne 'Windows_NT') {
        throw 'Normal-L3-CCD build affinity discovery requires Windows.'
    }
    if ('Sparc.BuildL3Affinity' -as [type]) { return }
    Add-Type -TypeDefinition @'
using System;
using System.Collections.Generic;
using System.ComponentModel;
using System.Runtime.InteropServices;
using Microsoft.Win32;
namespace Sparc {
    public sealed class BuildCoreAffinity {
        public string MaskHex;
        public int[] LogicalProcessors;
        public bool Smt;
        internal ulong Mask;
    }
    public sealed class BuildL3Ccd {
        public uint CacheBytes;
        public ushort ProcessorGroup;
        public string MaskHex;
        public int[] LogicalProcessors;
        public BuildCoreAffinity[] Cores;
        internal ulong Mask;
    }
    public sealed class BuildL3Topology {
        public string ProcessorName;
        public bool Applicable;
        public string SkippedReason;
        public string DiscoveryApi = "GetLogicalProcessorInformationEx(RelationAll)";
        public string SelectionRule = "Unique smaller unified L3; reserve two complete physical cores (both SMT siblings); remaining complete cores only";
        public BuildL3Ccd[] Ccds;
        public BuildL3Ccd Selected;
        public BuildCoreAffinity[] BuildCores;
        public BuildCoreAffinity[] ReservedCores;
        public string AllowedMaskHex;
        public string ReservedMaskHex;
        internal ulong AllowedMask;
        public string InitialProcessMaskHex;
        public string SystemMaskHex;
        public bool Adaptive;
    }
    public static class BuildL3Affinity {
        [DllImport("kernel32.dll", SetLastError=true)]
        private static extern bool GetLogicalProcessorInformationEx(int relationship, IntPtr buffer, ref uint length);
        [DllImport("kernel32.dll")]
        private static extern ushort GetActiveProcessorGroupCount();
        [DllImport("kernel32.dll")]
        private static extern uint GetActiveProcessorCount(ushort group);
        [DllImport("kernel32.dll", SetLastError=true)]
        private static extern bool GetProcessAffinityMask(IntPtr process, out UIntPtr mask, out UIntPtr system);
        [DllImport("kernel32.dll")]
        private static extern IntPtr GetCurrentProcess();
        private static ulong selected;
        private static BuildL3Topology applied;
        private static void Check(bool ok) {
            if (!ok) throw new Win32Exception(Marshal.GetLastWin32Error());
        }
        private static string Hex(ulong mask) { return "0x" + mask.ToString("X16"); }
        private static int[] Bits(ulong mask) {
            var bits = new List<int>();
            for (int bit=0; bit<64; ++bit) if ((mask & (1UL << bit)) != 0) bits.Add(bit);
            return bits.ToArray();
        }
        private static ulong Mask(IntPtr item, int offset) {
            return unchecked((ulong)Marshal.ReadInt64(item, offset));
        }
        public static string ReadMaskHex(IntPtr process) {
            UIntPtr actual, system; Check(GetProcessAffinityMask(process, out actual, out system));
            return Hex(actual.ToUInt64());
        }
        public static bool CurrentMatches() {
            if(applied==null) return false;
            if(applied.Adaptive) {
                string actual=ReadMaskHex(GetCurrentProcess());
                return actual==applied.AllowedMaskHex || actual==applied.SystemMaskHex;
            }
            return !applied.Applicable || (selected != 0 && ReadMaskHex(GetCurrentProcess()) == Hex(selected));
        }
        public static BuildL3Topology Discover() {
            return Discover(false);
        }
        public static BuildL3Topology Discover(bool adaptive) {
            string name=(Registry.GetValue(@"HKEY_LOCAL_MACHINE\HARDWARE\DESCRIPTION\System\CentralProcessor\0", "ProcessorNameString", "") as string ?? "").Trim();
            if (String.IsNullOrWhiteSpace(name)) throw new InvalidOperationException("Processor identity is unknown; cannot decide whether the PC-specific CCD policy applies.");
            UIntPtr initial, system;
            Check(GetProcessAffinityMask(GetCurrentProcess(), out initial, out system));
            if (name.IndexOf("9950X3D", StringComparison.OrdinalIgnoreCase) < 0 && adaptive)
                throw new InvalidOperationException("Adaptive policy requires the verified 9950X3D topology; no guessed core mask.");
            if (name.IndexOf("9950X3D", StringComparison.OrdinalIgnoreCase) < 0)
                return new BuildL3Topology { ProcessorName=name, Applicable=false,
                    SkippedReason="Normal-CCD policy is specific to the requested Ryzen 9 9950X3D; aggregate CPU cap retained.",
                    Ccds=new BuildL3Ccd[0], InitialProcessMaskHex=Hex(initial.ToUInt64()), SystemMaskHex=Hex(system.ToUInt64()) };
            if (IntPtr.Size != 8 || GetActiveProcessorGroupCount() != 1)
                throw new InvalidOperationException("Build affinity requires one verified 64-bit processor group; no fallback mask is allowed.");
            uint length=0;
            bool initialQuery=GetLogicalProcessorInformationEx(0xffff, IntPtr.Zero, ref length);
            int initialError=Marshal.GetLastWin32Error();
            if (initialQuery || initialError != 122 || length < 8 || length > 1048576)
                throw new InvalidOperationException("Cannot size processor topology buffer: " + initialError);
            IntPtr buffer=Marshal.AllocHGlobal((int)length);
            var cores=new List<BuildCoreAffinity>();
            var caches=new List<BuildL3Ccd>();
            try {
                Check(GetLogicalProcessorInformationEx(0xffff, buffer, ref length));
                int offset=0;
                while (offset < (int)length) {
                    if ((int)length-offset < 8) throw new InvalidOperationException("Truncated topology header.");
                    IntPtr item=IntPtr.Add(buffer, offset);
                    int relationship=Marshal.ReadInt32(item,0), size=Marshal.ReadInt32(item,4);
                    if (size < 8 || size > (int)length-offset) throw new InvalidOperationException("Invalid topology record size.");
                    if (relationship == 0) { // PROCESSOR_RELATIONSHIP: GroupCount at 22, GROUP_AFFINITY at 24.
                        if (size < 48 || Marshal.ReadInt16(item,30) != 1 || Marshal.ReadInt16(item,40) != 0)
                            throw new InvalidOperationException("Unsupported physical-core group relationship.");
                        ulong mask=Mask(item,32);
                        if (mask == 0) throw new InvalidOperationException("Empty physical-core mask.");
                        cores.Add(new BuildCoreAffinity { Mask=mask, MaskHex=Hex(mask), LogicalProcessors=Bits(mask),
                            Smt=(Marshal.ReadByte(item,8)&1) != 0 });
                    } else if (relationship == 2) { // CACHE_RELATIONSHIP: GroupCount at 30, GROUP_AFFINITY at 32.
                        if (size < 56) throw new InvalidOperationException("Truncated cache relationship.");
                        if (Marshal.ReadByte(item,8) == 3 && Marshal.ReadInt32(item,16) == 0) {
                            // GroupCount was reserved/zero before the Windows multi-group cache extension.
                            int count=Marshal.ReadInt16(item,38);
                            if (count != 0 && count != 1 || Marshal.ReadInt16(item,48) != 0)
                                throw new InvalidOperationException("Unsupported L3 processor group relationship.");
                            ulong mask=Mask(item,40);
                            uint bytes=unchecked((uint)Marshal.ReadInt32(item,12));
                            if (mask == 0 || bytes == 0) throw new InvalidOperationException("Empty L3 cache relationship.");
                            caches.Add(new BuildL3Ccd { Mask=mask, MaskHex=Hex(mask), CacheBytes=bytes,
                                ProcessorGroup=0, LogicalProcessors=Bits(mask) });
                        }
                    }
                    offset+=size;
                }
            } finally { Marshal.FreeHGlobal(buffer); }
            // On this dual-CCD X3D machine cache capacity identifies normal vs V-Cache;
            // logical CPU numbers and firmware enumeration order never select the CCD.
            if (caches.Count != 2)
                throw new InvalidOperationException("Expected the requested Ryzen 9 9950X3D dual-L3 topology; refusing an inferred affinity on another layout.");
            ulong all=0, allCores=0;
            foreach (var core in cores) {
                if ((allCores & core.Mask) != 0 || !core.Smt || core.LogicalProcessors.Length != 2)
                    throw new InvalidOperationException("Physical-core topology does not expose complete non-overlapping SMT sibling pairs.");
                allCores |= core.Mask;
            }
            foreach (var cache in caches) {
                if ((all & cache.Mask) != 0) throw new InvalidOperationException("L3 CCD masks overlap.");
                all |= cache.Mask;
                ulong siblings=0;
                var owned=new List<BuildCoreAffinity>();
                foreach (var core in cores) {
                    ulong overlap=core.Mask & cache.Mask;
                    if (overlap == 0) continue;
                    if (overlap != core.Mask) throw new InvalidOperationException("An L3 CCD splits a physical core's SMT siblings.");
                    siblings |= core.Mask; owned.Add(core);
                }
                if (siblings != cache.Mask || owned.Count == 0)
                    throw new InvalidOperationException("L3 CCD is not exactly covered by its physical cores.");
                cache.Cores=owned.ToArray();
            }
            if (all != allCores || all != system.ToUInt64() || Bits(all).Length != GetActiveProcessorCount(0)
                || caches[0].Cores.Length != caches[1].Cores.Length || caches[0].CacheBytes == caches[1].CacheBytes)
                throw new InvalidOperationException("L3 topology is incomplete or cannot distinguish the normal CCD.");
            BuildL3Ccd normal=caches[0].CacheBytes < caches[1].CacheBytes ? caches[0] : caches[1];
            // Deterministic within the discovered normal CCD, never a fixed CPU
            // number/mask. Reserve whole cores so no compiler/linker sibling can
            // compete with the audio thread on those physical cores.
            if (normal.Cores.Length < 4)
                throw new InvalidOperationException("The normal CCD cannot reserve two physical cores while retaining two build cores.");
            var ordered=new List<BuildCoreAffinity>(normal.Cores);
            ordered.Sort((a,b) => a.LogicalProcessors[0].CompareTo(b.LogicalProcessors[0]));
            // Current user policy: busy/fixed builds use at most four complete cores.
            int buildCount=4;
            if(ordered.Count<buildCount || adaptive && (all!=initial.ToUInt64() || cores.Count!=16))
                throw new InvalidOperationException("Adaptive build cannot expand a restricted parent or unverified 16-core topology.");
            var buildCores=ordered.GetRange(0,buildCount).ToArray();
            var reservedCores=ordered.GetRange(buildCount,ordered.Count-buildCount).ToArray();
            ulong allowed=0,reserved=0;
            foreach(var core in buildCores) allowed |= core.Mask;
            foreach(var core in reservedCores) reserved |= core.Mask;
            if(allowed==0 || reserved==0 || (allowed & reserved)!=0 || (allowed | reserved)!=normal.Mask)
                throw new InvalidOperationException("Build/reserved core partition does not exactly cover the normal CCD.");
            if ((allowed & initial.ToUInt64()) != allowed)
                throw new InvalidOperationException("The parent affinity omits an allowed build core; refusing to expand inherited access.");
            return new BuildL3Topology { ProcessorName=name, Applicable=true, Adaptive=adaptive, Ccds=caches.ToArray(), Selected=normal,
                SelectionRule=adaptive?"Busy: four complete normal-L3 physical cores with SMT; idle: all 16 physical cores across both CCDs":
                    "Unique smaller unified L3; four complete physical build cores; remaining normal-CCD cores reserved",
                BuildCores=buildCores, ReservedCores=reservedCores, AllowedMask=allowed,
                AllowedMaskHex=Hex(allowed), ReservedMaskHex=Hex(reserved),
                InitialProcessMaskHex=Hex(initial.ToUInt64()), SystemMaskHex=Hex(system.ToUInt64()) };
        }
        public static BuildL3Topology MarkApplied(BuildL3Topology topology) {
            if (applied != null || topology == null) throw new InvalidOperationException("Invalid or repeated build affinity assignment.");
            selected=topology.Applicable ? topology.AllowedMask : 0;
            applied=topology;
            if (!CurrentMatches()) throw new InvalidOperationException("Normal L3 CCD affinity read-back mismatch.");
            return applied;
        }
        public static BuildL3Topology ReadApplied() {
            if (applied == null || !CurrentMatches()) throw new InvalidOperationException("Build affinity is not active.");
            return applied;
        }
    }
}
'@
}

function Enter-SparcBuildL3Affinity {
    param([switch]$Adaptive)
    if ($env:SPARC_BUILD_BUDGET_PID -ne [string]$PID -or -not ('Sparc.BuildCpuBudget' -as [type])) {
        throw 'Build affinity may only enter the dedicated CPU-capped build shell.'
    }
    $percent = [Sparc.BuildCpuBudget]::ReadPercent()
    if ($percent -lt 1 -or $percent -gt 50) { throw 'Build affinity requires the existing aggregate CPU hard cap at or below 50 percent.' }
    Initialize-SparcBuildL3Affinity
    $topology = [Sparc.BuildL3Affinity]::Discover([bool]$Adaptive)
    if ($Adaptive) {
        [Sparc.AdaptiveBuildPolicy]::Start($topology.AllowedMaskHex, $topology.SystemMaskHex, $true)
        return [Sparc.BuildL3Affinity]::MarkApplied($topology)
    }
    if ($topology.Applicable) {
        [Sparc.BuildCpuBudget]::SetAffinityMaskHex($topology.AllowedMaskHex)
        if ([Sparc.BuildCpuBudget]::ReadAffinityMaskHex() -ne $topology.AllowedMaskHex) {
            throw 'Normal-CCD build-job affinity does not match discovered SMT topology.'
        }
    }
    [Sparc.BuildL3Affinity]::MarkApplied($topology)
}
