#pragma once
// Two-packet, event-driven comparison only. No user mappings or framework types.
// The caller serializes all mutations with its stream lock.
namespace sparc_acx {
using u32=unsigned int;using u64=unsigned long long;
static_assert(sizeof(u32)==4&&sizeof(u64)==8,"fixed width types");
enum class Submit { ok, invalid, state, late, ahead, duplicate };
struct Completion { bool completed, valid, eos; u32 slot, bytes; u64 index; };
struct PacketState {
    u64 count=0, due=0, period=0, remaining=0, frequency=0;
    u64 underruns=0, latePeriods=0, pausedFrames=0, finalFrames=0;
    u32 size=0, align=0, frames=0, lengths[2]{};
    bool ready[2]{}, ends[2]{}, started=false, running=false, configured=false, eosQueued=false, finished=false, denied=false;
    bool configure(u32 bytes,u32 block,u32 rate,u64 hz) {
        if (!block || !rate || bytes<block || bytes>262144 || bytes%block || !hz || hz>1000000000ull) return false;
        *this={};size=bytes;align=block;frames=bytes/block;frequency=hz;
        period=(u64(frames)*hz+rate-1)/rate;
        if (!period) return false;
        remaining=period;configured=true;return true;
    }
    Submit submit(u32 packet,bool eos,u32 tail) {
        if (!configured || denied || finished || eosQueued) return Submit::state;
        if (eos && (tail>size || tail%align)) return Submit::invalid;
        const auto current=u32(count);
        const auto delta=u32(packet-current);
        if (delta>=0x80000000u) return Submit::late;
        if (delta>=2) return Submit::ahead;
        if (running && delta==0) return Submit::late;
        // Observed ACX/AudioKSE initial pre-roll: before the first RUN the
        // client fills slot0 but reports packet1; the RUN's immediate event
        // then fills/reports packet1 again. Do not mark that future slot ready
        // from the initial notification, or discard the actual slot0 bytes.
        // This bounded startup normalization never rebases the clock/count and
        // does not apply to EOS, later pause/resume, or an explicit slot0 prefill.
        const bool initialPreroll=!started&&!running&&count==0&&packet==1&&
            !eos&&!ready[0]&&!ready[1];
        const auto slot=initialPreroll?0u:packet%2;
        if (ready[slot]) return Submit::duplicate;
        ready[slot]=true;lengths[slot]=eos?tail:size;ends[slot]=eos;eosQueued=eos;
        return Submit::ok;
    }
    bool run(u64 now) {
        if (!configured || denied || finished || running) return false;
        // RUN starts transfer from initial DMA slot0. SetRenderPacket describes
        // the NEXT packet (current+1), so an engine may RUN then submit1 without
        // ever notifying packet0. Capture the actual existing DMA bytes; do not
        // synthesize silence or shift the packet counter/clock. Explicit prefill
        // and EOS retain their lengths, and resume never grants new ownership.
        if (!started && count==0 && !ready[0] && !ready[1] && !eosQueued) {
            ready[0]=true;lengths[0]=size;
        }
        started=true;running=true;due=now+remaining;return true;
    }
    u64 position(u64 now) const {
        if (!configured) return 0;
        if (finished) return finalFrames;
        u64 fraction=pausedFrames;
        if (running) {
            auto left=due>now?due-now:0;
            if(left>period)left=period;
            fraction=(period-left)*frames/period;
        }
        const auto slot=u32(count%2);
        if(ready[slot]&&ends[slot]&&fraction>lengths[slot]/align)fraction=lengths[slot]/align;
        return count*frames+fraction;
    }
    void pause(u64 now) {
        if (!running)return;
        pausedFrames=position(now)-count*frames;
        remaining=due>now?due-now:1;
        if(remaining>period)remaining=period;
        running=false;
    }
    void protect() { denied=true;running=false;ready[0]=ready[1]=false;lengths[0]=lengths[1]=0; }
    Completion complete(u64 now) {
        if (!running || denied || finished || now<due) return {};
        const auto slot=u32(count%2);
        Completion out{true,ready[slot],ready[slot]&&ends[slot],slot,ready[slot]?lengths[slot]:0,count};
        if(!ready[slot])++underruns;
        ready[slot]=false;lengths[slot]=0;ends[slot]=false;++count;pausedFrames=0;
        if(now-due>=period){latePeriods+=(now-due)/period;due=now+period;}else due+=period;
        remaining=period;
        if(out.eos){finalFrames=(count-1)*frames+out.bytes/align;finished=true;running=false;}
        return out;
    }
};
}
