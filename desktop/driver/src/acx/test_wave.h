#pragma once
#include "format_policy.h"
#include <array>
struct Wave {
 std::array<uint8_t,64> bytes{};uint32_t size=40;SparcGuid guid{};
 void put(unsigned offset,uint32_t value,unsigned count){for(unsigned i=0;i<count;++i)bytes[offset+i]=uint8_t(value>>(8*i));}
 Wave(uint32_t subtype,unsigned channels,unsigned rate,unsigned mask,bool extended=false){
  size=extended?52:40;const auto bits=subtype==3?32u:16u,space=subtype==1||subtype==3?0u:0xceau;
  put(0,0xfffe,2);put(2,channels,2);put(4,rate,4);put(8,rate*channels*(bits/8),4);
  put(12,channels*(bits/8),2);put(14,bits,2);put(16,extended?34:22,2);put(18,bits,2);put(20,mask,4);
  guid={subtype,uint16_t(space),0x10,{0x80,0,0,0xaa,0,0x38,0x9b,0x71}};memcpy(bytes.data()+24,&guid,16);
  if(extended){put(40,48000,4);put(44,channels==2?6:8,4);}
 }
 bool accept(SparcFormat& f)const{return sparc_acx::acceptWave(bytes.data(),size,guid,f);}
};
