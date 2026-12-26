#pragma once
#include "PreparedOutputMatrices.h"
#include "Spatialization/TrackedBrirField.h"
#include <complex>
#include <map>

namespace xtc::spatial
{
inline juce::String composedFirLengthError()
{
    return juce::String::fromUTF8("합성한 FIR이 ")+juce::String(MimoConvolver::maxTapsPerPath)
        +juce::String::fromUTF8("샘플을 초과했습니다. 연결한 필터의 길이를 줄이세요.");
}
// Control/worker only. Preserve D*C and complete FIR support.
// PreparedOutputMatrices retains the legacy partition delay separately.
// Archive coefficients remain separate for exact migration.
inline bool composeRendererOutputs(const OutputMatrixFilters& filters,
    std::vector<MimoConvolver::Path>& paths,juce::String& error,
    const std::function<bool()>& cancelled)
{
    std::map<std::pair<int,int>,std::vector<float>> sums;
    size_t bytes=0;
    for(const auto& d:filters.d)for(const auto& c:filters.c)
    {
        if(c.output!=d.input)continue;
        if(cancelled&&cancelled()){error="Renderer output composition superseded.";return false;}
        const auto full=c.taps.size()+d.taps.size()-1;
        const auto size=full;
        if(size>MimoConvolver::maxTapsPerPath){error=composedFirLengthError();return false;}
        auto& sum=sums[{d.output,c.input}];
        if(size>sum.size())
        {
            bytes+=(size-sum.size())*sizeof(float);
            if(bytes>64u*1024u*1024u){error=juce::String::fromUTF8("합성 FIR 메모리 한도(64 MiB)를 초과했습니다. 필터 길이나 연결 수를 줄이세요.");return false;}
            sum.resize(size,0.f);
        }
        if(c.taps.size()==1||d.taps.size()==1)
        {
            const auto& signal=c.taps.size()==1?d.taps:c.taps;
            const float gain=c.taps.size()==1?c.taps[0]:d.taps[0];
            for(size_t n=0;n<signal.size();++n)sum[n]+=gain*signal[n];
        }
        else
        {
            int order=0,n=1;while((size_t)n<full){n*=2;++order;}
            juce::dsp::FFT fft(order);
            std::vector<std::complex<float>> x((size_t)n),y((size_t)n),z((size_t)n);
            for(size_t i=0;i<c.taps.size();++i)x[i]=c.taps[i];
            for(size_t i=0;i<d.taps.size();++i)y[i]=d.taps[i];
            fft.perform(x.data(),z.data(),false);fft.perform(y.data(),x.data(),false);
            for(int i=0;i<n;++i)z[(size_t)i]*=x[(size_t)i];
            fft.perform(z.data(),y.data(),true);
            for(size_t i=0;i<full;++i)sum[i]+=y[i].real();
        }
    }
    for(auto& [key,taps]:sums)
    {
        for(float sample:taps)if(!std::isfinite(sample)){error="Non-finite composed room/output coefficient.";return false;}
        paths.push_back({key.second,key.first,std::move(taps)});
    }
    return true;
}
// Cached offline FFT composition for the modelled bank only. Reuse decoder
// transforms and inverse-transform each matrix sum once. Legacy composition
// remains unchanged; bounded workspace falls back to that exact full-support path.
inline bool composeModelledStage(const OutputMatrixFilters& filters,std::vector<MimoConvolver::Path>& result,
    juce::String& error,const std::function<bool()>& cancel)
{
    using Z=std::complex<float>;using Key=std::pair<int,int>;
    size_t maximum=0,pairs=0;bool allScalar=true;std::map<Key,size_t> lengths;
    for(const auto& c:filters.c)for(const auto& d:filters.d)if(c.output==d.input&&!c.taps.empty()&&!d.taps.empty())
    {const auto length=c.taps.size()+d.taps.size()-1;if(length>(size_t)MimoConvolver::maxTapsPerPath){error=composedFirLengthError();return false;}
        maximum=std::max(maximum,length);++pairs;allScalar&=c.taps.size()==1||d.taps.size()==1;auto& used=lengths[{d.output,c.input}];used=std::max(used,length);}
    if(pairs<16||allScalar)return composeRendererOutputs(filters,result,error,cancel);
    int order=0,n=1;while((size_t)n<maximum){n*=2;++order;}
    if((filters.d.size()+lengths.size()+2)*(size_t)n*sizeof(Z)>64u*1024u*1024u)return composeRendererOutputs(filters,result,error,cancel);
    juce::dsp::FFT fft(order);std::vector<Z> time((size_t)n),spectrum((size_t)n);
    std::vector<std::vector<Z>> decode(filters.d.size(),std::vector<Z>((size_t)n));
    std::map<Key,std::vector<Z>> sums;for(const auto& [key,length]:lengths){(void)length;sums[key].resize((size_t)n);}
    for(size_t j=0;j<filters.d.size();++j)
    {if(cancel&&cancel()){error="Modelled composition superseded.";return false;}std::fill(time.begin(),time.end(),Z{});const auto& h=filters.d[j].taps;if(h.size()>(size_t)n)continue;for(size_t k=0;k<h.size();++k)time[k]=h[k];fft.perform(time.data(),decode[j].data(),false);}
    for(const auto& c:filters.c)if(!c.taps.empty())
    {
        if(cancel&&cancel()){error="Modelled composition superseded.";return false;}
        if(c.taps.size()>(size_t)n)continue;std::fill(time.begin(),time.end(),Z{});for(size_t k=0;k<c.taps.size();++k)time[k]=c.taps[k];fft.perform(time.data(),spectrum.data(),false);
        for(size_t j=0;j<filters.d.size();++j)if(c.output==filters.d[j].input&&!filters.d[j].taps.empty())
        {auto& sum=sums[{filters.d[j].output,c.input}];for(int k=0;k<n;++k)sum[(size_t)k]+=spectrum[(size_t)k]*decode[j][(size_t)k];}
    }
    for(const auto& [key,length]:lengths)
    {
        if(cancel&&cancel()){error="Modelled composition superseded.";return false;}fft.perform(sums[key].data(),time.data(),true);std::vector<float> h(length);
        for(size_t k=0;k<length;++k){h[k]=time[k].real();if(!std::isfinite(h[k])){error="Nonfinite modelled transfer.";return false;}}
        result.push_back({key.second,key.first,std::move(h)});
    }
    return true;
}
// Control worker only. Keep the shared 8-port late network factored until ear
// decoding, instead of repeating its long convolution for every source port.
inline bool composeTrackedBrirOutputs(const TrackedBrirFieldDesign& field,const ListenerRotation& pose,
    std::vector<MimoConvolver::Path>& result,juce::String& error,const std::function<bool()>& cancel={})
{
    using Paths=std::vector<MimoConvolver::Path>;
    Paths directDecoder,lateDecoder,early,lateEars,lateSources;
    const auto head=field.decoder(pose);if(head.size()!=32){error="Cannot decode tracked HRTF bank.";return false;}
    for(int i=0;i<32;++i)for(int ear=0;ear<2;++ear)
        (i<24?directDecoder:lateDecoder).push_back({i<24?i:i-24,ear,head[(size_t)i].ears[(size_t)ear]});
    if(!field.lateColour.empty())
    {
        if(field.lateColour.size()!=25){error="Invalid late source colour count.";return false;}
    }
    if(!composeModelledStage({field.room,directDecoder},early,error,cancel)
        ||!composeModelledStage({field.late,lateDecoder},lateEars,error,cancel)
        ||!composeRendererOutputs({field.lateInjection,lateEars},lateSources,error,cancel))return false;
    // The colour is common to all eight sends of ONE source. Apply it after
    // their scalar sum, once per source/ear, using the same finite recurrence.
    // This avoids hundreds of redundant long FFT convolutions during export.
    if(!field.lateColour.empty())for(auto& p:lateSources)
    {if(p.input<0||p.input>=25){error="Invalid late source index.";return false;}
        p.taps=perceptualRoomColourResponse(p.taps,field.lateColour[(size_t)p.input]);}
    std::map<std::pair<int,int>,std::vector<float>> sum;
    for(const auto* paths:{&early,&lateSources})for(const auto& path:*paths)
    {auto& h=sum[{path.output,path.input}];h.resize(std::max(h.size(),path.taps.size()));for(size_t n=0;n<path.taps.size();++n)h[n]+=path.taps[n];}
    Paths unfiltered;for(auto& [key,h]:sum)unfiltered.push_back({key.second,key.first,std::move(h)});
    Paths ingress;for(int i=0;i<25;++i)ingress.push_back({i,i,i==24?field.lfeFilter:std::vector<float>{1}});
    return composeRendererOutputs({ingress,unfiltered},result,error,cancel);
}
}
