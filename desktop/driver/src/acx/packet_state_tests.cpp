#include "packet_state.h"
#include <iostream>
#include <stdexcept>
using namespace sparc_acx;
void check(bool ok,const char* why){if(!ok)throw std::runtime_error(why);}
int main(){try {
 PacketState s;
 check(!s.configure(0,4,48000,10000000),"zero buffer");
 check(!s.configure(100,12,48000,10000000),"split frame");
 check(s.configure(1920,4,48000,10000000),"prepare");
 check(s.submit(0,false,0)==Submit::ok&&s.submit(1,false,0)==Submit::ok,"two prefill");
 check(s.submit(1,false,0)==Submit::duplicate,"duplicate");
 check(s.submit(2,false,0)==Submit::ahead,"bounded future");
 check(s.run(1000),"run");
 for(int i=0;i<10000;++i){(void)s.position(50000);check(s.count==0,"query advanced completion");}
 auto first=s.complete(101000);check(first.completed&&first.valid&&first.index==0&&first.bytes==1920,"first completion");
 check(s.submit(2,false,0)==Submit::ok,"next producer slot");
 check(s.submit(18,false,0)==Submit::ahead,"padding-like counter jump not silently accepted");
 check(s.submit(0,false,0)==Submit::late,"backward");
 s.pause(126000);auto position=s.position(999999);check(position==600,"paused fractional position");
 check(s.run(200000),"resume");check(!s.complete(274999).completed,"resume remaining period");
 auto second=s.complete(275000);check(second.valid&&second.index==1,"resume completion");
 check(s.submit(3,true,128)==Submit::ok,"aligned EOS");
 check(s.submit(4,false,0)==Submit::state,"after EOS");
 check(s.complete(375000).valid,"packet2");
 auto tail=s.complete(475000);check(tail.valid&&tail.eos&&tail.bytes==128&&!s.running,"EOS tail");
 check(s.position(999999)==1472,"EOS presentation tail");
 check(!s.complete(999999).completed,"no post-EOS fake completion");
 check(s.configure(1920,4,48000,10000000),"reset");check(s.submit(0,true,1930)==Submit::invalid,"EOS overflow");
 check(s.submit(0,true,3)==Submit::invalid,"EOS partial frame");
 // RUN transfers the initial DMA packet even when no SetRenderPacket(0)
 // arrived. Every later unsubmitted packet must still count as an underrun.
 check(s.run(0),"initial DMA run");auto initial=s.complete(100000);
 check(initial.completed&&initial.valid&&initial.index==0&&s.underruns==0,"RUN owns initial DMA packet");
 auto missing=s.complete(1100000);
 check(missing.completed&&!missing.valid&&s.count==2&&s.underruns==1&&s.latePeriods==9,"bounded late tick and real missing next packet");
 check(!s.complete(1100000).completed,"no recursive catchup");
 s.protect();check(!s.complete(2000000).completed&&s.submit(2,false,0)==Submit::state,"protected gate");
 s.configure(1920,4,48000,10000000);s.count=0xffffffffull;
 check(s.submit(0xffffffffu,false,0)==Submit::ok&&s.submit(0,false,0)==Submit::ok,"wrap prefill");
 s.run(0);check(s.complete(100000).index==0xffffffffull&&s.count==0x100000000ull,"64bit completion wrap");
 s.configure(1920,4,48000,10000000);
 check(s.submit(0,true,128)==Submit::ok,"short EOS first");
 s.run(0);unsigned long long last=0;
 for(unsigned long long t=0;t<=100000;++t){auto pos=s.position(t);check(pos>=last&&pos<=32,"EOS monotonic bounded");last=pos;}
 s.pause(90000);check(s.position(999999)==32,"EOS paused tail");
 s.run(200000);check(s.position(209999)==32,"EOS resume tail");s.complete(210000);
 check(s.position(999999)==32,"EOS completion stays monotonic");
 s.configure(1920,4,48000,10000000);
 check(s.submit(0,false,0xffffffffu)==Submit::ok,"ignore tail unless EOS");
 s.configure(1920,4,48000,10000000);s.submit(0,true,0);s.run(0);
 check(s.position(99999)==0&&s.complete(100000).eos&&s.position(100001)==0,"empty EOS stays zero");
 // Replay actual0.23 startup trace, without suppressing any missing period.
 s.configure(1920,4,48000,10000000);
 check(s.submit(1,false,0)==Submit::ok&&s.ready[0]&&!s.ready[1],"ACX initial pre-roll owns slot0");
 check(s.count==0&&s.run(0),"pre-roll must not rebase counter");
 check(s.submit(1,false,0)==Submit::ok&&s.ready[1],"first live packet1 is not a duplicate");
 auto pre=s.complete(100000);
 check(pre.valid&&pre.slot==0&&pre.index==0&&pre.bytes==1920&&!s.underruns,"copy actual first bytes");
 check(s.submit(2,false,0)==Submit::ok&&s.complete(200000).valid,"normal progression after pre-roll");
 // Actual spatial-engine trace: RUN, then submit1 with its own slot1 data.
 s.configure(30720,16,192000,10000000);s.run(0);
 check(s.ready[0]&&!s.ready[1],"initial spatial DMA slot0 ownership");
 check(s.submit(1,false,0)==Submit::ok&&s.ready[0]&&s.ready[1],"running packet1 stays in slot1");
 check(s.complete(100000).valid&&s.count==1,"spatial initial packet captured");
 check(s.submit(2,false,0)==Submit::ok&&s.complete(200000).valid,"spatial packet1 follows");
 check(s.complete(300000).valid&&!s.complete(400000).valid&&s.underruns==1,"later starvation remains an underrun");
 s.configure(1920,4,48000,10000000);s.run(0);s.pause(1);
 check(s.submit(1,false,0)==Submit::ok&&s.ready[0]&&s.ready[1],"pause never remaps packet1 to slot0");
 s.run(2);check(s.complete(100001).valid&&s.complete(200001).valid,"resume preserves queued slots");
 s.pause(200002);s.run(300000);
 check(!s.complete(399999).valid&&s.underruns==1,"resume never silently seeds missing slots");
 s.configure(1920,4,48000,10000000);
 check(s.submit(1,true,128)==Submit::ok&&!s.ready[0]&&s.ready[1],"EOS packet number is never normalized");
 std::cout<<"PASS: real ACX packet model; queries, prefill, bounds, duplicates, wrap, EOS, pause, bounded lateness, protection.\n";return 0;
}catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}}
