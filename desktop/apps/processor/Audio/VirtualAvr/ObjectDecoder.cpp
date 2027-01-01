#include "ObjectDecoder.h"
#include "ObjectTimeline.h"
#include <algorithm>
#include <cmath>
#include <string>
namespace xtc::avr {
namespace {
using Event=ObjectEvent;
struct Info {std::uint32_t version,samples,channels,events;std::uint64_t firstSample;std::uint32_t latency,profile;TrimState trim;};
static_assert(sizeof(Event)==96&&sizeof(Info)==120);
extern "C" void* sparc_joc_create();
extern "C" void sparc_joc_destroy(void*);
extern "C" int sparc_joc_process(void*,const std::uint8_t*,size_t,float*,size_t,Event*,size_t,Info*,char*,size_t);
}
struct ObjectDecoder::Impl {
 void* decoder=sparc_joc_create();PcmSink sink;EpochSink onEpoch;
 std::vector<float> pcm=std::vector<float>(1536*16);
 std::vector<Event> events=std::vector<Event>(768);
 std::vector<Frame> output=std::vector<Frame>(1536);
 ObjectTimeline timeline;std::uint64_t expected=0;bool finished=false;
 explicit Impl(PcmSink s,EpochSink e):sink(std::move(s)),onEpoch(std::move(e)){if(!decoder)throw std::runtime_error("Cannot allocate JOC decoder.");}
 ~Impl(){sparc_joc_destroy(decoder);}
 void process(std::span<const std::uint8_t> bytes){
  if(finished)throw std::runtime_error("Object input after drain.");
  Info info{};std::array<char,512> error{};
  const auto decode=[&]{return sparc_joc_process(decoder,bytes.data(),bytes.size(),pcm.data(),pcm.size(),events.data(),events.size(),&info,error.data(),error.size());};
  auto result=decode();
  if(result==1&&!bytes.empty())
  {
   // Only an admitted codec sequence/topology splice has this typed result.
   // Discard old QMF/metadata history and retry this same complete AU once.
   sparc_joc_destroy(decoder);decoder=sparc_joc_create();
   if(!decoder)throw std::runtime_error("Cannot restart JOC decoder.");
   timeline={};expected=0;
   if(onEpoch)onEpoch();
   result=decode();
  }
  if(result!=0)
   throw std::runtime_error(std::string("JOC: ")+error.data());
  if(bytes.empty())finished=true;
  if(!info.samples)return;
  if(info.version!=2||info.samples!=1536||info.channels!=16||info.events>768||info.firstSample!=expected||!validTrim(info.trim))
   throw std::runtime_error("JOC output clock/ABI mismatch.");
  timeline.process(info.firstSample,pcm,std::span(events.data(),info.events),output);
  for(auto& frame:output)frame.trim=info.trim;
  expected+=info.samples;sink(output);
 }
};
ObjectDecoder::ObjectDecoder(PcmSink s,EpochSink e):impl(std::make_unique<Impl>(std::move(s),std::move(e))){}
ObjectDecoder::~ObjectDecoder()=default;
void ObjectDecoder::push(std::span<const std::uint8_t> bytes){impl->process(bytes);}
void ObjectDecoder::finish(){if(!impl->finished)impl->process({});}
}
