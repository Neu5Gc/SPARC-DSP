#pragma once
#include "AvrDecode.h"
namespace xtc::avr {
class ObjectDecoder {
public:
 explicit ObjectDecoder(PcmSink,EpochSink={});~ObjectDecoder();
 void push(std::span<const std::uint8_t>);void finish();
 ObjectDecoder(const ObjectDecoder&)=delete;ObjectDecoder& operator=(const ObjectDecoder&)=delete;
private:struct Impl;std::unique_ptr<Impl> impl;
};
}
