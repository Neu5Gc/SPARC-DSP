#include "SpatialBrir.h"
namespace xtc::spatial {
PreparedSpatialBrir voicePreparedHeadphoneBrirs(const PreparedSpatialBrir& source,
 const acoustic::BrirVoicingSettings& settings,const juce::String& donorFile,const std::function<bool()>& cancel)
{
 if(settings.mode==0)return source;
 auto fail=[](const juce::String& error){PreparedSpatialBrir r;r.error=error;return r;};
 if(!source||source.timing.size()!=source.responses.size())return fail("BRIR voicing requires a complete aligned set.");
 std::vector<acoustic::BrirVoicingInput> inputs;
 for(size_t i=0;i<source.responses.size();++i){const auto& r=source.responses[i];const auto& t=source.timing[i];
  if(std::abs(r.sampleRate-48000)>0.01)return fail("BRIR voicing supports 48 kHz only.");
  acoustic::BrirVoicingInput x;x.id=r.direction.id.toStdString();x.ears=r.ears;x.excluded=r.direction.lowFrequencyEffects||!t.valid;
  for(size_t e=0;e<2;++e)x.directSamples[e]=t.directPeakSamples[e]+(source.itdSymmetrised?t.appliedEarShiftSamples[e]:t.appliedShiftSamples);
  inputs.push_back(std::move(x));
 }
 std::optional<acoustic::BrirVoicingInput> donor;
 if(settings.mode==3){
  juce::AudioFormatManager formats;formats.registerBasicFormats();const juce::File file(donorFile);
  std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(file));
  if(!reader||reader->numChannels!=2||std::abs(reader->sampleRate-48000)>0.01)return fail("Donor room requires a stereo 48 kHz BRIR WAV.");
  reader.reset();auto loaded=loadStereoBrir({"donor"},file,formats);if(!loaded)return fail(loaded.error);
  acoustic::BrirVoicingInput d;d.id="donor";d.ears=std::move(loaded.response.ears);
  for(size_t e=0;e<2;++e){auto arrival=detectBrirDirectArrival(d.ears[e],12,cancel);if(!arrival)return fail("Donor direct arrival: "+arrival.error);d.directSamples[e]=arrival.peakSample;}
  // The interpolation guard is a coordinate change, not additional rendered delay.
  const int pad=std::max(0,32-(int)std::floor(std::min(d.directSamples[0],d.directSamples[1])));
  if(pad)for(size_t e=0;e<2;++e){d.ears[e].insert(d.ears[e].begin(),(size_t)pad,0.f);d.directSamples[e]+=pad;}
  donor=std::move(d);
 }
 auto voiced=acoustic::voiceBrirSet(inputs,settings,donor,cancel);if(!voiced)return fail(juce::String(voiced.error));
 auto result=source;for(size_t i=0;i<result.responses.size();++i)result.responses[i].ears=std::move(voiced.responses[i].ears);
 result.voicingQa=std::move(voiced.qa);result.voicingReport=juce::String(voiced.report)+"\nETC curves precede voicing; impulse/magnitude show the final voiced BRIR. Timing table remains the alignment reference.\n";
 return result;
}
}
