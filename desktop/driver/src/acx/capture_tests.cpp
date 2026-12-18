#include "capture_core.h"
#include <iostream>
#include <memory>
#include <stdexcept>
#include <vector>
void need(bool value,const char* why){if(!value)throw std::runtime_error(why);}
int main(){try{
 auto c=std::make_unique<sparc_acx::CaptureCore>();
 auto out=std::make_unique<SparcPacket>();
 int owner=0,stale=0;
 c->initialize(10000000);
 for(unsigned channels:{2u,6u,8u})for(unsigned bits:{16u,32u}){
  SparcFormat f{};f.transport=SparcPcm;f.channels=channels;f.bits=f.valid_bits=bits;
  f.carrier_rate=f.content_rate=48000;f.channel_mask=channels==2?3:channels==6?0x60f:0x63f;
  f.block_align=channels*bits/8;f.period_bytes=(262144/f.block_align)*f.block_align;f.dma_bytes=2*f.period_bytes;
  f.subformat={bits==16?1u:3u,0,0x10,{0x80,0,0,0xaa,0,0x38,0x9b,0x71}};
  f.wave_bytes=40;for(unsigned i=0;i<f.wave_bytes;++i)f.wave[i]=uint8_t(i+channels);
  need(!c->begin(&owner,f),"offline begin accepted");
  c->availability(true);need(c->begin(&owner,f),"online begin rejected");
  need(!c->begin(&stale,f),"second stream replaced owner");
  c->running(&owner,true);
  const auto generation=c->generation;
  std::vector<uint8_t> input(f.period_bytes+128,0xa5);
  auto* source=input.data()+64;
  for(unsigned i=0;i<f.period_bytes;++i)source[i]=uint8_t((i*17+channels*7)%251);
  c->publish(&owner,source,f.period_bytes,0,12345,true,0);
  uint64_t position=0,seq=0;unsigned packets=0;
  while(c->queue.front()){
   auto n=c->queue.pop(out.get(),sizeof(*out));const auto& h=out->header;
   need(n==sizeof(h)+h.payload_bytes,"invalid packet length");
   need(h.generation==generation&&h.sequence==seq++&&h.byte_position==position,"sequence/position/generation");
   need(h.qpc==12345&&h.qpc_frequency==10000000,"timestamps");
   need(h.payload_bytes&&h.payload_bytes%f.block_align==0,"partial frame split");
   need(memcmp(&h.format,&f,sizeof(f))==0,"negotiated format changed");
   need(memcmp(out->payload,source+position,h.payload_bytes)==0,"payload not byte exact");
   need((h.flags&SparcDiscontinuity)==(packets?0u:uint32_t(SparcDiscontinuity)),"generation boundary");
   position+=h.payload_bytes;++packets;
  }
  need(position==f.period_bytes&&packets>=4,"did not capture whole maximum period");
  c->publish(&stale,source,f.block_align,0,0,true,0);need(!c->queue.front(),"stale stream exported");
  c->running(&owner,false);c->publish(&owner,source,f.block_align,0,0,true,0);
  need(!c->queue.front(),"paused export");c->running(&owner,true);
  c->publish(&owner,nullptr,0,f.period_bytes,22345,false,3);
  auto st=c->status();need(st.underruns==1&&st.clock_gaps==3&&st.dropped_bytes==f.period_bytes,"underrun/lateness");
  c->loss(f.period_bytes,1,2);
  need(c->status().underruns==2&&c->status().clock_gaps==5,"contended completion diagnostics");
  c->publish(&owner,source,f.block_align,2*f.period_bytes,32345,true,0);
  c->queue.pop(out.get(),sizeof(*out));
  need((out->header.flags&(SparcUnderrun|SparcClockGap|SparcDiscontinuity))==
       (SparcUnderrun|SparcClockGap|SparcDiscontinuity),"loss marker missing");
  c->availability(false);need(!c->status().active&&c->queue.count()==0,"offline purge");
  c->running(&owner,false);c->running(&owner,true); // Audio resumes before child D0.
  c->availability(true);need(c->status().active,"child reconnect lost running state");
  c->publish(&owner,source,f.block_align,0,42345,true,0);
  need(c->queue.front()&&c->queue.front()->header.generation>generation,"reconnect epoch");
  c->protect(&owner);need(c->queue.count()==0&&c->status().protected_content&&!c->status().active,"protect must purge");
  c->availability(false);c->availability(true);c->running(&owner,true);
  c->publish(&owner,source,f.block_align,0,0,true,0);
  need(!c->queue.front()&&c->status().protected_content,"protection lost on reconnect/resume");
  c->end(&stale);need(c->owner==&owner,"stale teardown");
  c->end(&owner);need(c->begin(&stale,f),"new unprotected stream after release");
  c->running(&stale,true);
  for(unsigned i=0;i<SPARC_AVR_SLOTS+2;++i)c->publish(&stale,source,f.block_align,uint64_t(i)*f.block_align,i,true,0);
  need(c->queue.count()==SPARC_AVR_SLOTS&&c->status().dropped_packets==2,"bounded full queue");
  c->queue.pop(out.get(),sizeof(*out));need(out->header.byte_position==0,"overwrote unread bytes");
  c->end(&stale);need(c->queue.count()==SPARC_AVR_SLOTS-1,"stop destroyed completed tail");
  c->availability(false);need(c->queue.count()==0,"offline retained old data");
 }
 SparcFormat invalid{};c->availability(true);need(!c->begin(&owner,invalid),"invalid geometry");
 std::cout<<"PASS: exact bytes + masks/negotiated metadata for 6 PCM formats, 256KiB splitting, owner/generation, stop tail, protection/reconnect, underrun/late/drop boundaries.\n";
 return 0;
}catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}}
