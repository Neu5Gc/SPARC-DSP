# Loaded only in the fresh build shell, before launching CMake or its children.
# Enter installs no termination, affinity, breakaway or persistent machine policy.
# The build wrapper alone may explicitly request the job-wide affinity extension.
function Enter-SparcBuildCpuBudget {
    param([ValidateRange(1, 50)][int]$Percent, [switch]$Adaptive,
          [ValidateRange(1,32)][int]$AdaptiveJobs = 16)

    if ($env:OS -ne 'Windows_NT') { throw 'The build CPU hard cap requires Windows.' }
    if (-not ('Sparc.BuildCpuBudget' -as [type])) {
        $nativeSource = @'
using System;
using System.ComponentModel;
using System.Runtime.InteropServices;
namespace Sparc {
    public static class BuildCpuBudget {
        [StructLayout(LayoutKind.Sequential)]
        private struct CpuRate { public uint Flags; public uint Rate; }
        [StructLayout(LayoutKind.Sequential)]
        private struct BasicLimits {
            public long PerProcessUserTimeLimit, PerJobUserTimeLimit;
            public uint LimitFlags;
            public UIntPtr MinimumWorkingSetSize, MaximumWorkingSetSize;
            public uint ActiveProcessLimit;
            public UIntPtr Affinity;
            public uint PriorityClass, SchedulingClass;
        }
        private static IntPtr job;
        private static bool adaptive;
        private static ulong adaptiveCeiling, adaptiveBusy;
        [StructLayout(LayoutKind.Sequential)] private struct MemoryStatus {
            public uint Length,Load; public ulong TotalPhysical,AvailablePhysical,TotalPage,AvailablePage,TotalVirtual,AvailableVirtual,AvailableExtended;
        }
        [DllImport("kernel32.dll",SetLastError=true)] private static extern bool GlobalMemoryStatusEx(ref MemoryStatus status);
        public static ulong[] ReadMemoryBudget() {
            MemoryStatus status=new MemoryStatus { Length=(uint)Marshal.SizeOf(typeof(MemoryStatus)) };
            Check(GlobalMemoryStatusEx(ref status));
            ulong reserve=Math.Max(8UL*1024*1024*1024,status.TotalPhysical/5);
            ulong capacity=status.AvailablePhysical>reserve?status.AvailablePhysical-reserve:0;
            ulong jobs=Math.Max(1UL,Math.Min(16UL,capacity/(6UL*1024*1024*1024)));
            return new ulong[] { status.AvailablePhysical,status.TotalPhysical,reserve,jobs };
        }
        [DllImport("kernel32.dll", CharSet=CharSet.Unicode, SetLastError=true)]
        private static extern IntPtr CreateJobObject(IntPtr attributes, string name);
        [DllImport("kernel32.dll", SetLastError=true)]
        private static extern bool SetInformationJobObject(IntPtr job, int kind, ref CpuRate value, uint size);
        [DllImport("kernel32.dll", SetLastError=true)]
        private static extern bool QueryInformationJobObject(IntPtr job, int kind, out CpuRate value, uint size, IntPtr returned);
        [DllImport("kernel32.dll", SetLastError=true)]
        private static extern bool SetInformationJobObject(IntPtr job, int kind, ref BasicLimits value, uint size);
        [DllImport("kernel32.dll", SetLastError=true)]
        private static extern bool QueryInformationJobObject(IntPtr job, int kind, out BasicLimits value, uint size, IntPtr returned);
        [DllImport("kernel32.dll", SetLastError=true)]
        private static extern bool AssignProcessToJobObject(IntPtr job, IntPtr process);
        [DllImport("kernel32.dll", SetLastError=true)]
        private static extern bool IsProcessInJob(IntPtr process, IntPtr job, out bool member);
        [DllImport("kernel32.dll")]
        private static extern IntPtr GetCurrentProcess();
        [DllImport("kernel32.dll")]
        private static extern bool CloseHandle(IntPtr handle);
        private static void Check(bool ok) {
            if (!ok) throw new Win32Exception(Marshal.GetLastWin32Error());
        }
        public static void Enter(int percent) {
            if (percent < 1 || percent > 50 || job != IntPtr.Zero)
                throw new InvalidOperationException("Invalid or repeated build CPU budget.");
            IntPtr candidate = CreateJobObject(IntPtr.Zero, null);
            if (candidate == IntPtr.Zero) throw new Win32Exception(Marshal.GetLastWin32Error());
            try {
                // ENABLE | HARD_CAP; rate is percent * 100, not a priority weight.
                CpuRate rate = new CpuRate { Flags = 5, Rate = (uint)(percent * 100) };
                Check(SetInformationJobObject(candidate, 15, ref rate, 8));
                CpuRate actual;
                Check(QueryInformationJobObject(candidate, 15, out actual, 8, IntPtr.Zero));
                if (actual.Flags != 5 || actual.Rate != rate.Rate)
                    throw new InvalidOperationException("Build CPU hard cap read-back mismatch.");
                BasicLimits priority=new BasicLimits { LimitFlags=0x20, PriorityClass=0x4000 };
                Check(SetInformationJobObject(candidate, 2, ref priority, (uint)Marshal.SizeOf(typeof(BasicLimits))));
                Check(AssignProcessToJobObject(candidate, GetCurrentProcess()));
                job = candidate; // Keep the handle alive until this dedicated shell exits.
                candidate = IntPtr.Zero;
                if (!Contains(GetCurrentProcess())) throw new InvalidOperationException("Build job membership missing.");
            } finally { if (candidate != IntPtr.Zero) CloseHandle(candidate); }
        }
        public static int ReadPercent() {
            if (job == IntPtr.Zero) return 0;
            CpuRate actual;
            Check(QueryInformationJobObject(job, 15, out actual, 8, IntPtr.Zero));
            if (actual.Flags != 5 || actual.Rate == 0 || actual.Rate > 10000)
                throw new InvalidOperationException("Build CPU hard cap is not active.");
            return (int)(actual.Rate / 100);
        }
        public static bool Contains(IntPtr process) {
            if (job == IntPtr.Zero) return false;
            bool member;
            Check(IsProcessInJob(process, job, out member));
            return member;
        }
        public static string ReadAffinityMaskHex() {
            if (job == IntPtr.Zero) throw new InvalidOperationException("Build CPU budget job is missing.");
            BasicLimits actual;
            Check(QueryInformationJobObject(job, 2, out actual, (uint)Marshal.SizeOf(typeof(BasicLimits)), IntPtr.Zero));
            return "0x" + ((actual.LimitFlags & 0x10) != 0 ? actual.Affinity.ToUInt64() : 0UL).ToString("X16");
        }
        public static string ReadPriorityClass() {
            if(job==IntPtr.Zero) throw new InvalidOperationException("Build CPU budget job is missing.");
            BasicLimits actual;
            Check(QueryInformationJobObject(job, 2, out actual, (uint)Marshal.SizeOf(typeof(BasicLimits)), IntPtr.Zero));
            if((actual.LimitFlags & 0x20)==0 || actual.PriorityClass!=0x4000)
                throw new InvalidOperationException("Build job BelowNormal priority limit is not active.");
            return "BelowNormal";
        }
        public static void SetAffinityMaskHex(string maskHex) {
            if (job == IntPtr.Zero || IntPtr.Size != 8 || maskHex == null || !maskHex.StartsWith("0x"))
                throw new InvalidOperationException("An explicit 64-bit build-job affinity request is required.");
            ulong mask=Convert.ToUInt64(maskHex.Substring(2), 16);
            if (mask == 0) throw new InvalidOperationException("Empty build-job affinity is not allowed.");
            BasicLimits limits;
            uint size=(uint)Marshal.SizeOf(typeof(BasicLimits));
            Check(QueryInformationJobObject(job, 2, out limits, size, IntPtr.Zero));
            if ((limits.LimitFlags & 0x10) != 0 && limits.Affinity.ToUInt64() != mask)
                throw new InvalidOperationException("A different job affinity is already active.");
            limits.LimitFlags |= 0x10; // JOB_OBJECT_LIMIT_AFFINITY; applies to every process in this job.
            limits.Affinity=new UIntPtr(mask);
            Check(SetInformationJobObject(job, 2, ref limits, size));
            if (ReadAffinityMaskHex() != "0x" + mask.ToString("X16"))
                throw new InvalidOperationException("Build job affinity read-back mismatch.");
        }
        public static void EnableAdaptive(string busyHex, string ceilingHex) {
            if(job==IntPtr.Zero || adaptive) throw new InvalidOperationException("Fresh build job required.");
            adaptiveBusy=Convert.ToUInt64(busyHex.Substring(2),16);
            adaptiveCeiling=Convert.ToUInt64(ceilingHex.Substring(2),16);
            if(adaptiveBusy==0 || (adaptiveBusy & adaptiveCeiling)!=adaptiveBusy)
                throw new InvalidOperationException("Invalid adaptive affinity ceiling.");
            adaptive=true; UpdateAdaptive(false);
        }
        public static void UpdateAdaptive(bool idle) {
            if(!adaptive) throw new InvalidOperationException("Adaptive control was not enabled for this job.");
            ulong mask=idle?adaptiveCeiling:adaptiveBusy;
            BasicLimits limits; uint size=(uint)Marshal.SizeOf(typeof(BasicLimits));
            Check(QueryInformationJobObject(job,2,out limits,size,IntPtr.Zero));
            limits.LimitFlags|=0x10; limits.Affinity=new UIntPtr(mask);
            Check(SetInformationJobObject(job,2,ref limits,size));
            CpuRate rate=new CpuRate { Flags=5, Rate=10000 };
            Check(SetInformationJobObject(job,15,ref rate,8));
            if(ReadAffinityMaskHex()!="0x"+mask.ToString("X16") || ReadPercent()!=100)
                throw new InvalidOperationException("Adaptive job control read-back failed.");
        }
    }
}
'@
        $adaptiveSource = Get-Content -LiteralPath (Join-Path $PSScriptRoot 'build-adaptive-policy.cs') -Raw
        Add-Type -TypeDefinition ($nativeSource + "`n" + $adaptiveSource)
    }
    [Sparc.BuildCpuBudget]::Enter($Percent)
    [Diagnostics.Process]::GetCurrentProcess().PriorityClass = 'BelowNormal'
    # Override inherited /MP2 and CMAKE_BUILD_PARALLEL_LEVEL=2 inside this shell.
    # The job cap also covers internal linker threads and all build descendants.
    if ($Adaptive) {
        $memory = [Sparc.BuildCpuBudget]::ReadMemoryBudget()
        $jobs = [Math]::Min($AdaptiveJobs, [int]$memory[3])
        $compileThreads = [Math]::Max(2, [int][Math]::Floor(16.0 / $jobs))
        $env:SPARC_BUILD_ADAPTIVE_JOBS = [string]$jobs
        $env:SPARC_BUILD_ADAPTIVE_MEMORY = ($memory -join ',')
        # No serial compiler/linker suffix can prevent the idle policy using both CCDs.
        $env:_CL_ = ([regex]::Replace($env:_CL_, '(?i)(?:^|\s)/MP\d*\b', ' ') + " /MP$compileThreads").Trim()
        $env:LINK = ([regex]::Replace($env:LINK, '(?i)(?:^|\s)/CGTHREADS:\d+\b', ' ') + ' /CGTHREADS:8').Trim()
        $env:_LINK_ = ([regex]::Replace($env:_LINK_, '(?i)(?:^|\s)/CGTHREADS:\d+\b', ' ') + ' /CGTHREADS:8').Trim()
        $env:CMAKE_BUILD_PARALLEL_LEVEL = [string]$jobs
    } else {
    $env:_CL_ = ($env:_CL_ + ' /MP1').Trim()
    # MSVC prepends LINK and appends _LINK_; the final suffix constrains LTCG
    # even if a project command/response file requests more codegen threads.
    $env:LINK = ($env:LINK + ' /CGTHREADS:1').Trim()
    $env:_LINK_ = ($env:_LINK_ + ' /CGTHREADS:1').Trim()
    $env:CMAKE_BUILD_PARALLEL_LEVEL = '1'
    }
    $env:MSBUILDDISABLENODEREUSE = '1'
}
