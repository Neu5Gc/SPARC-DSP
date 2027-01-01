#pragma once
#include "VirtualAvr/TrueHdScene.h"
#include <algorithm>
#include <vector>
namespace truehd_fixture {
inline std::vector<std::uint8_t> points(unsigned channels,unsigned x=31,unsigned y=0,unsigned z=0,unsigned ramp=0,bool locked=false){
    using Bits=std::vector<bool>;
    const auto put=[](Bits& bits,unsigned value,unsigned width){for(unsigned i=width;i>0;--i)bits.push_back((value>>(i-1))&1);};
    Bits body;put(body,0,1); // element's discard-unknown control
    put(body,0,2);put(body,0,3);put(body,0,6);put(body,ramp?3:0,2);
    if(ramp){put(body,0,1);put(body,ramp,11);}put(body,1,1); // no reserved data
    for(unsigned object=0;object<channels;++object){
        put(body,0,1);put(body,0,2);put(body,1,1); // active,0dB,default priority
        if(object){
            put(body,x,6);put(body,y,6);put(body,1,1);put(body,z,4);put(body,0,1); // position,inside room
            put(body,0,3);put(body,1,1);put(body,0,2);put(body,0,1);put(body,locked?1:0,1); // all zones,point,room,lock
        }
        put(body,0,1); // no additional tables
    }
    const auto byteCount=unsigned((body.size()+7)/8);body.resize(byteCount*8);
    Bits bits;put(bits,0,2);put(bits,channels-1,5);put(bits,1,1);put(bits,1,1);put(bits,0,1);put(bits,1,4);
    put(bits,1,4); // Objects element
    std::vector<unsigned> groups;for(unsigned value=byteCount-1;;value=(value>>4)-1){groups.push_back(value&15);if(value<16)break;}
    for(std::size_t i=groups.size();i>0;--i){put(bits,groups[i-1],4);put(bits,i>1?1:0,1);}
    bits.insert(bits.end(),body.begin(),body.end());while(bits.size()%8)bits.push_back(false);
    std::vector<std::uint8_t> bytes(bits.size()/8);for(std::size_t i=0;i<bits.size();++i)if(bits[i])bytes[i/8]|=std::uint8_t(0x80>>(i%8));return bytes;
}
inline xtc::avr::TrueHdObjectBlock block(unsigned channels=2,unsigned norm=31){
    xtc::avr::TrueHdObjectBlock value;auto& info=value.info;auto& base=info.base;
    base.version=1;base.samples=40;base.rate=48000;base.channels=channels;base.presentation=3;base.labels[0]=xtc::avr::TrueHdChannel::LFE;
    info.extra[1]=std::uint8_t(norm);info.extra[3]=std::uint8_t(channels-1);info.extra[4]=info.extra[5]=1;
    const auto metadata=points(channels);info.packets=1;info.bytes=std::uint32_t(metadata.size());value.packets[0].length=info.bytes;
    std::copy(metadata.begin(),metadata.end(),value.metadata.begin());
    for(unsigned n=0;n<40;++n)for(unsigned ch=0;ch<channels;++ch)value.pcm[n][ch]=ch?2097152:1048576;
    return value;
}
}
