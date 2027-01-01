#include "format_policy.h"
#include <array>
#include <iostream>
#include <stdexcept>
void need(bool b,const char* why){if(!b)throw std::runtime_error(why);}
#include "test_wave.h"
int main(){try{
 SparcFormat f{};unsigned cases=0;
 for(unsigned ch:{2u,6u,8u})for(unsigned sub:{1u,3u}){
  Wave w(sub,ch,48000,ch==2?3:ch==6?0x60f:0x63f);
  need(w.accept(f)&&f.transport==SparcPcm&&f.content_rate==48000,"PCM regression");++cases;
 }
 for(bool extended:{false,true}){
  Wave w(0x30c,8,192000,0x63f,extended);
  need(w.accept(f)&&f.transport==SparcMat21,"MAT 2.1 carrier rejected");
  need(f.carrier_rate==192000&&f.content_rate==(extended?48000u:0u)&&
       f.wave_bytes==w.size&&!memcmp(w.bytes.data(),f.wave,w.size),"actual negotiated bytes/rates lost");
  need(f.block_align==16u,"carrier geometry");++cases;
  auto truncated=w;truncated.size=w.size-1;need(!truncated.accept(f),"truncated descriptor");
  auto wrongKs=w;wrongKs.guid.data2^=1;need(!wrongKs.accept(f),"KS/WFX mismatch");
  auto badAvg=w;badAvg.put(8,1,4);need(!badAvg.accept(f),"carrier byte rate mismatch");
  auto badBits=w;badBits.put(14,32,2);need(!badBits.accept(f),"encoded float alias");
  if(extended){auto badContent=w;badContent.put(40,44100,4);need(!badContent.accept(f),"unsupported content/carrier family");}
 }
 for(unsigned subtype:{0xau,0x10au,0x10cu}){
  Wave w(subtype,8,192000,0x63f);need(!w.accept(f),"unsupported transport accepted");
  for(bool ext:{false,true}){
   Wave ddp(subtype,2,192000,3,ext);
   if(subtype==0x10c)need(!ddp.accept(f),"MAT2 accepted");
   else need(ddp.accept(f)&&f.transport==(subtype==0xa?SparcDdp:SparcDdpAtmos),"DD+ transport");
   Wave mat1(0xc,8,192000,0x63f,ext);
   need(mat1.accept(f)&&f.transport==SparcMat10,"MAT1 transport");
   if(ext){mat1.put(44,17,4);need(!mat1.accept(f),"MAT1 channel overflow");}
   ddp.put(20,0x63f,4);need(!ddp.accept(f),"DD+ mask mismatch");
  }
 }
 Wave legacy(0xa,6,48000,0x3f);need(!legacy.accept(f),"legacy passthrough");
 Wave pcm(1,2,48000,3);pcm.put(16,34,2);pcm.size=52;need(!pcm.accept(f),"PCM IEC extension");
 Wave mismatch(0x30c,8,192000,0xff,true);need(!mismatch.accept(f),"mask not supported by receiver");
 Wave mat(0x30c,8,192000,0x63f,true);mat.put(44,0,4);need(!mat.accept(f),"empty encoded channel count");
 Wave bad(0x70c,8,192000,0x63f);need(!bad.accept(f),"unsupported MAT profile");
 need(!sparc_acx::acceptWave(nullptr,40,bad.guid,f),"null");bad.size=65;need(!bad.accept(f),"oversized");
 std::cout<<"PASS "<<cases<<" PCM/MAT 2.1 admission cases and size/GUID/rate/mask rejection\n";return 0;
}catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}}
