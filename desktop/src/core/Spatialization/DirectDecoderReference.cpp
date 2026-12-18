#include "DirectDecoderReference.h"
#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace xtc::spatial
{
DirectDecoderReference prepareDirectDecoderReference(const StereoBrir& source,
    const std::array<BrirDirectArrival,2>& arrivals,double windowMs,
    const std::function<bool()>& cancelled)
{
    bool wasCancelled=false;
    try
    {
        const auto check=[&]
        {if(cancelled&&cancelled()){wasCancelled=true;throw std::runtime_error("Decoder reference preparation cancelled.");}};
        const auto require=[](bool ok,const char* why){if(!ok)throw std::runtime_error(why);};
        check();
        const auto count=source.ears[0].size();
        require(source.sampleRate==48000&&count>=64&&count<=262144&&source.ears[1].size()==count,
            "Decoder reference requires equal 64..262144-sample ears at 48 kHz.");
        require(std::isfinite(windowMs)&&windowMs>=.5&&windowMs<=10,"Invalid decoder reference window (0.5..10ms).");
        for(std::size_t ear=0;ear<2;++ear)
        {
            const auto& a=arrivals[ear];
            require(bool(a)&&a.onsetSample<(int)count&&a.peakSample<(int)count,
                "Decoder reference requires bounded trusted arrivals in both ears.");
            for(std::size_t n=0;n<count;++n)
            {if(n%1024==0)check();require(std::isfinite(source.ears[ear][n]),"Non-finite decoder reference source.");}
        }
        const int onset=std::min(arrivals[0].onsetSample,arrivals[1].onsetSample);
        const int crop=std::max(0,onset-32);
        require(onset-crop>=16,"Decoder reference requires 16 pre-onset samples for its fixed prefix ramp.");
        const int end=std::max(arrivals[0].peakSample,arrivals[1].peakSample)+(int)std::lround(windowMs*48);
        DirectDecoderReference candidate;
        candidate.ears=source.ears;candidate.commonCropSamples=crop;
        candidate.windowEndSample=end;candidate.sourceSamples=(int)count;
        candidate.anchorSamples=.5*(arrivals[0].peakSample+arrivals[1].peakSample)-crop;
        constexpr double pi=juce::MathConstants<double>::pi;
        for(std::size_t ear=0;ear<2;++ear)
        {
            check();auto& samples=candidate.ears[ear];
            // Exact existing linked-ear gate, followed by its common crop.
            samples.resize((std::size_t)std::min(end+48,(int)samples.size()));
            for(int n=end;n<(int)samples.size();++n)
                samples[(std::size_t)n]*=(float)(.5+.5*std::cos(pi*(n-end)/48.0));
            for(int n=0;n<crop;++n)
            {if(n%1024==0)check();candidate.removedPrefixEnergy+=(double)samples[(std::size_t)n]*samples[(std::size_t)n];}
            samples.erase(samples.begin(),samples.begin()+crop);check();
            for(int n=0;n<16&&n<(int)samples.size();++n)
                samples[(std::size_t)n]*=(float)(.5-.5*std::cos(pi*n/16.));
            candidate.peakSamples[ear]=arrivals[ear].peakSample-crop;
        }
        check();return candidate;
    }
    catch(const std::exception& e)
    {DirectDecoderReference failed;failed.cancelled=wasCancelled;failed.error=e.what();return failed;}
}
}
