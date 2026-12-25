#include "ResponseDefaults.h"
#include "SpatialBrir.h"
#include "ResponseDefaultsData.h"
#include <algorithm>
#include <cmath>
namespace xtc::spatial
{
namespace
{
using Reader=std::unique_ptr<juce::AudioFormatReader>;
Reader readerFor(const juce::String& source,juce::String& error)
{
 juce::WavAudioFormat format;
 const void* data=nullptr;int size=0;
 if(source==builtInAnechoicTarget){data=SparcResponseData::default_anechoic_wav;size=SparcResponseData::default_anechoic_wavSize;}
 else if(source==builtInBassTarget){data=SparcResponseData::default_bass_wav;size=SparcResponseData::default_bass_wavSize;}
 else if(source.startsWith("builtin:")){error="Unknown built-in response identifier.";return {};}
 juce::InputStream* stream=data?static_cast<juce::InputStream*>(new juce::MemoryInputStream(data,(size_t)size,false))
                             :static_cast<juce::InputStream*>(juce::File(source).createInputStream().release());
 if(stream==nullptr){error="Response WAV is missing or cannot be opened.";return {};}
 Reader reader(format.createReaderFor(stream,true));
 if(!reader){error="Response is not a supported WAV.";return {};}
 if(reader->sampleRate!=48000||reader->lengthInSamples<64||reader->lengthInSamples>262144||reader->numChannels<1||reader->numChannels>1024)
 {error="Response WAV must be 48 kHz, 64..262144 samples, 1..1024 channels.";return {};}
 return reader;
}
bool readChannels(juce::AudioFormatReader& reader,const std::vector<int>& indices,
 std::vector<std::vector<float>>& output,juce::String& error,const std::function<bool()>& cancelled)
{
 for(int index:indices)if(index<0||index>=(int)reader.numChannels){error="Response WAV channel is unavailable.";return false;}
 const int count=(int)reader.lengthInSamples;
 output.assign(indices.size(),std::vector<float>((size_t)count));
 juce::AudioBuffer<float> buffer((int)reader.numChannels,4096);
 for(int offset=0;offset<count;offset+=4096)
 {
  if(cancelled&&cancelled()){error="Response loading superseded.";output.clear();return false;}
  const int length=std::min(4096,count-offset);
  if(!reader.read(buffer.getArrayOfWritePointers(),buffer.getNumChannels(),offset,length))
  {error="Cannot read complete response WAV.";output.clear();return false;}
  for(size_t channel=0;channel<indices.size();++channel)for(int sample=0;sample<length;++sample)
  {const auto value=buffer.getSample(indices[channel],sample);if(!std::isfinite(value)){error="Response WAV contains nonfinite samples.";output.clear();return false;}output[channel][(size_t)(offset+sample)]=value;}
 }
 return true;
}
}
bool loadBassResponseTarget(const juce::String& source,int channel,std::vector<float>& target,
 juce::String& report,juce::String& error,const std::function<bool()>& cancelled)
{
 target.clear();report.clear();error.clear();
 if(cancelled&&cancelled()){error="Response loading superseded.";return false;}
 if(source==builtInAnechoicTarget){error="Select the bass response, not the anechoic target.";return false;}
 auto reader=readerFor(source,error);if(!reader)return false;
 std::vector<std::vector<float>> channels;
 if(!readChannels(*reader,{channel},channels,error,cancelled))return false;
 target=std::move(channels.front());
 report=source==builtInBassTarget
   ?"Built-in bass: Surrey IoSR bass-managed FC left, CC BY 4.0. 63814 samples; 2 ms before direct peak, complete post-peak tail retained. Original leading transport trimmed 35.875 ms (-44.93 dB removed energy); no gain/EQ/phase conversion. Useful from about 25 Hz; 20 Hz rolls off strongly.\n"
   :"User bass target: loaded complete "+juce::String((int)target.size())+" samples independently of BRIR import length.\n";
 return true;
}
static bool loadEtcResponseTarget(const juce::String& source,acoustic::EtcSettings& settings,
 juce::String& report,juce::String& error,const std::function<bool()>& cancelled)
{
 report.clear();error.clear();
 if(cancelled&&cancelled()){error="ETC target loading superseded.";return false;}
 auto next=settings;next.target.clear();next.targetMinimumHz=0;next.targetMaximumHz=0;
 if(source.isEmpty()){settings=std::move(next);report="Analytic frequency/time decay model; not a measured chamber response.\n";return true;}
 if(!isMeasuredEtcTarget(source))
 {
  if(source.startsWith("builtin:")){error="Unknown or incompatible built-in ETC target.";return false;}
  if(!loadHeadphoneEtcTarget(juce::File(source),next,error,cancelled))return false;
  settings=std::move(next);report="User frequency/time ETC CSV.\n";return true;
 }
 auto reader=readerFor(source,error);if(!reader)return false;
 if(reader->numChannels>2){error="Measured ETC reference WAV must be mono or stereo.";return false;}
 std::vector<std::vector<float>> channels;
 if(!readChannels(*reader,reader->numChannels==1?std::vector<int>{0}:std::vector<int>{0,1},channels,error,cancelled))return false;
 int direct=0;
 if(source==builtInAnechoicTarget)
 {
  // Published DTU IRs are already aligned close to the direct peak. They do
  // not satisfy the capture detector's quiet 32-sample prefix. Use only this
  // versioned asset's audited peaks; never weaken capture/onset validation or
  // interpret its published origin as an absolute propagation time.
  for(size_t ear=0;ear<channels.size();++ear)
  {
   const auto& values=channels[ear];
   const int peak=(int)std::distance(values.begin(),std::max_element(values.begin(),values.end(),
       [](float a,float b){return std::abs(a)<std::abs(b);}));
   if(peak!=(ear==0?34:35)){error="Built-in anechoic direct-peak identity changed.";return false;}
   direct=std::max(direct,peak);
  }
 }
 else for(const auto& channel:channels)
 {const auto arrival=detectBrirDirectArrival(channel,12,cancelled);if(!arrival){error="Measured ETC reference direct peak: "+arrival.error;return false;}direct=std::max(direct,arrival.peakSample);}
 const auto measured=acoustic::measureEtcTarget(channels,48000,direct,next.protectMs,125,20000,-70,cancelled);
 if(!measured){error=juce::String(measured.cancelled?"Measured ETC target superseded.":measured.error);return false;}
 next.target=measured.target;next.targetMinimumHz=125;next.targetMaximumHz=20000;
 report=(source==builtInAnechoicTarget
   ?"Built-in anechoic reference: DTU Ahrens/Marschall frontal B&K HATS, CC BY 4.0. Published direct anchors34/35 (aligned file origin, not propagation time). Full published8192 samples/48k retained; head/transducer/equalizer response included, not a chamber-only IR.\n"
   :"User measured reference WAV; its anechoic provenance is user-supplied.\n")+juce::String(measured.report)+"\n";
 settings=std::move(next);return true;
}
// The loaders do not name the file. The caller must know that it is not a BRIR.
bool resolveEtcResponseTarget(const juce::String& source,acoustic::EtcSettings& settings,
 juce::String& report,juce::String& error,const std::function<bool()>& cancelled)
{
 if(loadEtcResponseTarget(source,settings,report,error,cancelled))return true;
 if(!(cancelled&&cancelled()))error="Decay reference: "+error;
 return false;
}
void appendDecayOrderReport(const acoustic::EtcSettings& settings,bool bassEnabled,juce::String& report)
{
 report+=bassEnabled
   ?"Processing order: bass replacement -> frequency-dependent decay -> XTC. Replaced bass is included in decay within the target validity band; no crossover-based exemption.\n"
   :"Processing order: frequency-dependent decay -> XTC.\n";
 if(settings.targetMinimumHz>0||settings.targetMaximumHz>0)
  report+="Measured target validity "+juce::String(settings.targetMinimumHz,1)+".."
    +juce::String(settings.targetMaximumHz,1)+" Hz, with 1/6-octave band-edge ramps. No measured decay goal is inferred outside this range.\n";
 report+="Direct sound protection, strength and optional attenuation cap are unchanged. XTC, when enabled, is generated from the same processed BRIR used for room playback.\n";
}
}
