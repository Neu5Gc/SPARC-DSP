// Compiled with build-cpu-budget.ps1 into the dedicated, descendant-only build shell.
// Reads activity summaries only: no window titles, keystrokes or audio sample capture.
namespace Sparc {
    using System;
    using System.Diagnostics;
    using System.Runtime.InteropServices;
    using System.Threading;

    public static class AdaptiveBuildPolicy {
        private static readonly object sync=new object();
        private static Timer timer;
        private static DateTime quietSince;
        private static bool idle;
        private static bool fullForThisBuild;
        private static string reason="starting conservatively busy";
        private static int transitions;
        private static string lastError="";
        private static uint[] controllerPackets=new uint[4];
        private static bool[] controllerPresent=new bool[4];
        [StructLayout(LayoutKind.Sequential)] private struct LastInput { public uint size,time; }
        [StructLayout(LayoutKind.Sequential)] private struct Rect { public int left,top,right,bottom; }
        [StructLayout(LayoutKind.Sequential)] private struct Monitor { public uint size; public Rect bounds,work; public uint flags; }
        [StructLayout(LayoutKind.Sequential)] private struct XState { public uint packet; public ushort buttons; public byte leftTrigger,rightTrigger; public short lx,ly,rx,ry; }
        [DllImport("user32.dll")] private static extern bool GetLastInputInfo(ref LastInput input);
        [DllImport("user32.dll")] private static extern IntPtr GetForegroundWindow();
        [DllImport("user32.dll")] private static extern uint GetWindowThreadProcessId(IntPtr window,out uint pid);
        [DllImport("user32.dll")] private static extern bool GetWindowRect(IntPtr window,out Rect rect);
        [DllImport("user32.dll")] private static extern IntPtr MonitorFromWindow(IntPtr window,uint flags);
        [DllImport("user32.dll",CharSet=CharSet.Unicode)] private static extern bool GetMonitorInfo(IntPtr monitor,ref Monitor info);
        [DllImport("user32.dll")] private static extern bool IsIconic(IntPtr window);
        [DllImport("shell32.dll")] private static extern int SHQueryUserNotificationState(out int state);
        [DllImport("xinput1_4.dll")] private static extern uint XInputGetState(uint index,out XState state);

        [ComImport,Guid("BCDE0395-E52F-467C-8E3D-C4579291692E")] private class Enumerator { }
        [ComImport,Guid("A95664D2-9614-4F35-A746-DE8DB63617E6"),InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
        private interface IEnumerator {
            [PreserveSig] int EnumAudioEndpoints(int flow,uint state,out IDevices devices);
        }
        [ComImport,Guid("0BD7A1BE-7A1A-44DB-8397-CC5392387B5E"),InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
        private interface IDevices {
            [PreserveSig] int GetCount(out uint count);
            [PreserveSig] int Item(uint index,out IDevice device);
        }
        [ComImport,Guid("D666063F-1587-4E43-81F1-B948E807363F"),InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
        private interface IDevice {
            [PreserveSig] int Activate(ref Guid id,uint context,IntPtr parameters,[MarshalAs(UnmanagedType.IUnknown)] out object value);
        }
        [ComImport,Guid("C02216F6-8C67-4B5B-9D00-D008E73E0064"),InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
        private interface IMeter { [PreserveSig] int GetPeakValue(out float peak); }

        private static void Release(object value) { if(value!=null && Marshal.IsComObject(value)) Marshal.ReleaseComObject(value); }
        private static bool AudioBusy() {
            object enumerator=null; IDevices devices=null;
            try {
                enumerator=new Enumerator();
                Marshal.ThrowExceptionForHR(((IEnumerator)enumerator).EnumAudioEndpoints(2,1,out devices));
                uint count; Marshal.ThrowExceptionForHR(devices.GetCount(out count));
                if(count==0) { reason="audio endpoint state unknown"; return true; }
                for(uint i=0;i<count;i++) {
                    IDevice device=null; object meterObject=null;
                    try {
                        Marshal.ThrowExceptionForHR(devices.Item(i,out device));
                        Guid id=new Guid("C02216F6-8C67-4B5B-9D00-D008E73E0064");
                        Marshal.ThrowExceptionForHR(device.Activate(ref id,23,IntPtr.Zero,out meterObject));
                        float peak; Marshal.ThrowExceptionForHR(((IMeter)meterObject).GetPeakValue(out peak));
                        if(float.IsNaN(peak) || peak>0.00001f) { reason="non-silent endpoint audio"; return true; }
                    } finally { Release(meterObject); Release(device); }
                }
                return false;
            } finally { Release(devices); Release(enumerator); }
        }
        private static bool Busy() {
            var input=new LastInput { size=(uint)Marshal.SizeOf(typeof(LastInput)) };
            if(!GetLastInputInfo(ref input)) { reason="input activity unavailable"; return true; }
            uint age=unchecked((uint)Environment.TickCount-input.time);
            // The controller below supplies the 120s quiet hysteresis. A second
            // 120s test here would accidentally turn it into a four-minute delay.
            if(age<3000) { reason="recent user input"; return true; }
            int notification;
            if(SHQueryUserNotificationState(out notification)!=0) { reason="notification state unknown"; return true; }
            if(notification==2 || notification==3 || notification==4 || notification==7) { reason="game/presentation/application activity"; return true; }
            IntPtr foreground=GetForegroundWindow();
            if(foreground==IntPtr.Zero) { reason="foreground state unknown"; return true; }
            uint pid; GetWindowThreadProcessId(foreground,out pid);
            if(pid==0) { reason="foreground process unknown"; return true; }
            using(var process=Process.GetProcessById((int)pid)) {
                // Ignore this scoped build tree as a source of apparent foreground work.
                if(!BuildCpuBudget.Contains(process.Handle) && !IsIconic(foreground)) {
                    Rect rect; var monitor=new Monitor { size=(uint)Marshal.SizeOf(typeof(Monitor)) };
                    if(!GetWindowRect(foreground,out rect) || !GetMonitorInfo(MonitorFromWindow(foreground,2),ref monitor)) {
                        reason="foreground geometry unknown"; return true;
                    }
                    string name=process.ProcessName;
                    bool shell=name.Equals("explorer",StringComparison.OrdinalIgnoreCase);
                    if(!shell && rect.left<=monitor.bounds.left+2 && rect.top<=monitor.bounds.top+2 &&
                       rect.right>=monitor.bounds.right-2 && rect.bottom>=monitor.bounds.bottom-2) {
                        reason="fullscreen foreground application"; return true;
                    }
                }
            }
            for(uint index=0;index<4;index++) {
                XState state; uint result=XInputGetState(index,out state);
                if(result==0) {
                    bool changed=!controllerPresent[index] || controllerPackets[index]!=state.packet;
                    controllerPackets[index]=state.packet; controllerPresent[index]=true;
                    if(changed || state.buttons!=0 || state.leftTrigger>30 || state.rightTrigger>30 ||
                       Math.Abs((int)state.lx)>10000 || Math.Abs((int)state.ly)>10000 ||
                       Math.Abs((int)state.rx)>10000 || Math.Abs((int)state.ry)>10000) {
                        reason="controller activity"; return true;
                    }
                    continue;
                }
                controllerPresent[index]=false;
                if(result!=1167) { reason="controller state unknown"; return true; }
            }
            // Core Audio meters cannot establish ASIO/exclusive silence. Known audio
            // hosts stay protected even if a Windows endpoint meter reads zero.
            foreach(var process in Process.GetProcesses()) {
                try {
                    string name=process.ProcessName.ToLowerInvariant();
                    if(name.Contains("sparc dsp") || name.Contains("micfx") || name.Contains("mic fx") ||
                       name=="reaper" || name=="audiodg-helper" || name.StartsWith("ableton live") ||
                       name=="fl64" || name.StartsWith("cubase") || name=="studio one") {
                        reason="audio host active; ASIO silence cannot be established"; return true;
                    }
                } finally { process.Dispose(); }
            }
            if(AudioBusy()) return true;
            reason="no input/fullscreen/controller/audio activity";
            return false;
        }
        public static void Start(string busyMask,string idleMask,bool automatic) {
            lock(sync) {
                if(timer!=null) throw new InvalidOperationException("Adaptive build policy already started.");
                BuildCpuBudget.EnableAdaptive(busyMask,idleMask);
                idle=false; quietSince=DateTime.UtcNow;
                fullForThisBuild=automatic && Environment.GetEnvironmentVariable("SPARC_BUILD_FULL_CORES")=="1";
                if(fullForThisBuild) {
                    BuildCpuBudget.UpdateAdaptive(true);
                    reason="all cores requested for this build";
                } else if(automatic) {
                    timer=new Timer(Poll,null,0,2000);
                }
            }
        }
        private static void Poll(object unused) {
            lock(sync) {
                try { ObserveLocked(Busy(),DateTime.UtcNow); }
                catch(Exception error) {
                    lastError=error.GetType().Name+": "+error.Message;
                    reason="activity unknown; conservative busy";
                    // Reapply busy even if a previous transition failed after its
                    // native call but before our managed state was committed.
                    quietSince=DateTime.UtcNow;
                    try { BuildCpuBudget.UpdateAdaptive(false); idle=false; } catch { }
                }
            }
        }
        private static void ObserveLocked(bool busy,DateTime now) {
            if(busy) quietSince=now;
            bool next=!busy && now-quietSince>=TimeSpan.FromSeconds(120);
            if(next!=idle) { BuildCpuBudget.UpdateAdaptive(next); idle=next; transitions++; }
        }
        // Injectable observation clock is used only by the no-build dedicated-child smoke.
        public static void ObserveForTest(bool busy,long utcTicks) {
            lock(sync) { if(timer!=null) throw new InvalidOperationException("Automatic policy cannot be test-driven."); ObserveLocked(busy,new DateTime(utcTicks,DateTimeKind.Utc)); }
        }
        public static object[] Snapshot() {
            lock(sync) { return new object[] { fullForThisBuild?"manual-full":(idle?"idle":"busy"),reason,transitions,lastError,BuildCpuBudget.ReadAffinityMaskHex(),BuildCpuBudget.ReadPercent() }; }
        }
        public static string InspectAudioMeter() {
            lock(sync) {
                try { return AudioBusy()?reason:"all active endpoint peak meters silent"; }
                catch(Exception error) { return "unknown; busy guard: "+error.GetType().Name+": "+error.Message; }
            }
        }
        public static void Stop() { lock(sync) { if(timer!=null) { timer.Dispose(); timer=null; } } }
    }
}
