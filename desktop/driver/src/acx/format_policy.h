#pragma once
#include "../../include/sparc_avr/protocol.h"
#include <string.h>
namespace sparc_acx {
inline uint32_t read16(const uint8_t* p){return uint32_t(p[0])|(uint32_t(p[1])<<8);}
inline uint32_t read32(const uint8_t* p){return read16(p)|(read16(p+2)<<16);}
inline bool guidTail(const uint8_t* p){
 static const uint8_t tail[]={0x10,0,0x80,0,0,0xaa,0,0x38,0x9b,0x71};
 return !memcmp(p+6,tail,sizeof(tail));
}
// Parse negotiated bytes, never reinterpret a compressed carrier as PCM.
// KS subtype must match the WFX subtype, including the IEC 0x0cea namespace.
inline bool acceptWave(const uint8_t* w,uint32_t available,const SparcGuid& ks,SparcFormat& output){
 if(!w||available<40||available>64||read16(w)!=0xfffe)return false;
 const auto extra=read16(w+16),size=18+extra;
 if((extra!=22&&extra!=34)||size>available||!guidTail(w+24)||memcmp(w+24,&ks,16))return false;
 const auto channels=read16(w+2),rate=read32(w+4),average=read32(w+8);
 const auto align=read16(w+12),bits=read16(w+14),valid=read16(w+18),mask=read32(w+20);
 const auto subtype=read32(w+24),space=read16(w+28);
 uint32_t transport=SparcUnknown,contentRate=0;
 if(space==0&&(subtype==1||subtype==3)){
  if(extra!=22||rate!=48000||(channels!=2&&channels!=6&&channels!=8)||
     bits!=(subtype==1?16u:32u)||valid!=bits||align!=channels*(bits/8)||
     mask!=(channels==2?3u:channels==6?0x60fu:0x63fu))return false;
  transport=SparcPcm;contentRate=rate;
 }else if(space==0xcea&&(subtype==0xa||subtype==0x10a||subtype==0xc)){
  const bool mat1=subtype==0xc;
  if(rate!=192000||bits!=16||valid!=16||align!=channels*2||
     (mat1?(channels!=8||(mask!=0x63f&&mask!=0xff)):(channels!=2||mask!=3)))return false;
  transport=mat1?SparcMat10:(subtype==0xa?SparcDdp:SparcDdpAtmos);
  if(extra==34){
   contentRate=read32(w+40);const auto decodedChannels=read32(w+44);
   if(!decodedChannels||decodedChannels>16||contentRate!=48000)return false;
  }
 }else if(space==0xcea&&subtype==0x30c){
  if(rate!=192000||channels!=8||bits!=16||valid!=16||align!=16||
     mask!=0x63f)return false;
  transport=SparcMat21;
  if(extra==34){
   contentRate=read32(w+40);const auto decodedChannels=read32(w+44);
   if(!decodedChannels||decodedChannels>32||contentRate!=48000)return false;
  }
 }else return false;
 if(!align||uint64_t(rate)*align!=average)return false;
 output={};output.transport=transport;output.carrier_rate=rate;output.content_rate=contentRate;
 output.channels=channels;output.bits=bits;output.valid_bits=valid;output.block_align=align;output.channel_mask=mask;
 output.subformat=ks;output.wave_bytes=size;memcpy(output.wave,w,size);return true;
}
}
