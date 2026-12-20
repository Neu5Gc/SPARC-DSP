#include "DirectionalField.h"
#include "DirectionalLateNetwork.h"
#include <cmath>
#include <map>
#include <stdexcept>

namespace xtc::spatial
{
DirectionalField prepareDirectionalField(const SpatialLayout& basis,const PerceptualFieldSettings& s,const std::function<bool()>& cancel,bool lateNetworkPorts)
{
    DirectionalField result;
    try
    {
        auto checkpoint=[&]{if(cancel&&cancel())throw std::runtime_error("Scene field preparation superseded.");};
        if(!validPerceptualField(s))throw std::runtime_error(s.archivedRecipe.isObject()?"Legacy synthesis was removed; select a current room profile.":"Invalid directional field recipe.");
        const int count=(int)basis.channels.size();if(count<1||count>32)throw std::runtime_error("Invalid field basis.");
        if(lateNetworkPorts&&(count!=8||s.mode!=4||!s.room.profile
            ||std::any_of(basis.channels.begin(),basis.channels.end(),[](const auto& d){return d.isLfe;})))
            throw std::runtime_error("Canonical late network requires exactly eight directional ports, mode4 and a new room recipe.");
        SpatialLayout directional=basis;directional.channels.clear();std::vector<int> indices;
        for(int i=0;i<count;++i)if(!basis.channels[(size_t)i].isLfe){directional.channels.push_back(basis.channels[(size_t)i]);indices.push_back(i);}
        ScenePanner panner;juce::String error;if(!panner.prepare(directional,error))throw std::runtime_error(error.toStdString());
        const bool active=s.enabled&&s.mode>0;
        const auto gain=[](double db){return (float)std::pow(10.,db/20.);};
        for(int in=0;in<count;++in)result.components[0].push_back({in,in,{active?gain(s.directDb):1.f}});
        if(!active){result.report="Native speaker field: no added ambience.\n";return result;}
        constexpr int ports=8;constexpr double rate=48000,pi=juce::MathConstants<double>::pi;
        const auto latePolicy=perceptualLatePolicy(s.room);
        PerceptualEarlyCompiler earlyCompiler;
        constexpr std::array<int,ports> delays{641,809,1013,1187,1423,1619,1823,2017};
        std::array<ScenePanner::Gains,ports> decode;
        std::array<std::array<std::vector<float>,ports>,ports> network;
        if(fieldHasLate(s.mode))
        {
          if(s.lateModel==1)
          {
            const int predelay=(int)std::lround(s.latePredelayMs*48);
            DirectionalLateRecipe recipe;recipe.seed=s.seed;recipe.taps=s.taps-predelay;
            recipe.scattering=s.directionalScattering?DirectionalLateRecipe::Scattering::paraunitary:DirectionalLateRecipe::Scattering::none;
            recipe.meanDelayLossCompensation=s.directionalMeanCompensation;
            recipe.rtSeconds=s.directionalRtSeconds;
            const std::array<double,3> material{latePolicy.lowMultiplier,latePolicy.midMultiplier,latePolicy.highMultiplier};
            for(auto& bands:recipe.rtSeconds)for(size_t b=0;b<3;++b)
            {
                bands[b]*=material[b];
                if(bands[b]<.05||bands[b]>3)throw std::runtime_error("Material-damped directional decay must remain within0.05..3 seconds; increase reference decay or reduce absorption.");
            }
            if(recipe.taps<1024)throw std::runtime_error("Directional Late support after predelay must retain at least1024samples.");
            const auto compiled=compileDirectionalLate(recipe,cancel);if(!compiled)throw std::runtime_error(compiled.error);
            result.maximumLoopGain=compiled.maximumLossBound;
            for(int p=0;p<ports;++p)
            {
                network[(size_t)p][(size_t)p]=compiled.responses[(size_t)p];
                if(lateNetworkPorts){decode[(size_t)p].fill(0);decode[(size_t)p][(size_t)p]=1;}
                else panner.weights({-157.5+p*45.,p%2?25.:-25.,1},0,decode[(size_t)p]);
            }
          }
          else
          {
            std::uint32_t seed=(std::uint32_t)s.seed+1u;std::array<double,ports> signs,low,mid,high;
            for(int p=0;p<ports;++p)
            {
                seed^=seed<<13;seed^=seed>>17;seed^=seed<<5;signs[(size_t)p]=(seed&1)?1:-1;
                low[(size_t)p]=std::pow(10.,-3*delays[(size_t)p]/(rate*s.rtLowSeconds*latePolicy.lowMultiplier));
                high[(size_t)p]=std::pow(10.,-3*delays[(size_t)p]/(rate*s.rtHighSeconds*latePolicy.highMultiplier));
                mid[(size_t)p]=std::pow(10.,-3*delays[(size_t)p]/(rate*std::sqrt(s.rtLowSeconds*s.rtHighSeconds)*latePolicy.midMultiplier));
                result.maximumLoopGain=std::max({result.maximumLoopGain,low[(size_t)p],mid[(size_t)p],high[(size_t)p]});
                // Width continuously blends a common front direction into the
                // distributed port decoding; energy is normalized below.
                ScenePanner::Gains centre;
                panner.weights({0,0,1},0,centre);
                panner.weights({-157.5+p*45.,p%2?25.:-25.,1},0,decode[(size_t)p]);
                for(size_t k=0;k<centre.size();++k)
                    decode[(size_t)p][k]=(float)((1-s.lateWidth)*centre[k]+s.lateWidth*decode[(size_t)p][k]);
            }
            const double alpha=1-std::exp(-2*pi*s.dampingHz/rate);
            const double lowAlpha=1-std::exp(-2*pi*(s.dampingHz*.1)/rate);
            for(int input=0;input<ports;++input)
            {
                checkpoint();std::array<std::vector<float>,ports> ring;std::array<double,ports> state{},midState{};
                for(int p=0;p<ports;++p){ring[(size_t)p].resize((size_t)delays[(size_t)p]);network[(size_t)input][(size_t)p].resize((size_t)s.taps);}
                for(int n=0;n<s.taps;++n)
                {
                    if(n%1024==0)checkpoint();std::array<double,ports> y,damped;
                    for(int p=0;p<ports;++p)
                    {
                        y[(size_t)p]=ring[(size_t)p][(size_t)(n%delays[(size_t)p])];network[(size_t)input][(size_t)p][(size_t)n]=(float)y[(size_t)p];
                        if(s.room.profile&&s.room.algorithm==3)
                        {
                            // Complementary first-order bands are contractive
                            // for every gain triple in [0,1], including bass
                            // absorption. Signed Hadamard remains unitary.
                            state[(size_t)p]+=lowAlpha*(y[(size_t)p]-state[(size_t)p]);
                            midState[(size_t)p]+=alpha*(y[(size_t)p]-midState[(size_t)p]);
                            damped[(size_t)p]=high[(size_t)p]*y[(size_t)p]+(mid[(size_t)p]-high[(size_t)p])*midState[(size_t)p]+(low[(size_t)p]-mid[(size_t)p])*state[(size_t)p];
                        }
                        else {state[(size_t)p]+=alpha*(y[(size_t)p]-state[(size_t)p]);damped[(size_t)p]=high[(size_t)p]*y[(size_t)p]+(low[(size_t)p]-high[(size_t)p])*state[(size_t)p];}
                    }
                    for(int p=0;p<ports;++p)
                    {
                        double feedback=0;for(int q=0;q<ports;++q)
                        {const auto bits=(unsigned)(p&q);const int parity=(int)((bits^(bits>>1)^(bits>>2))&1);feedback+=(parity?-1:1)*signs[(size_t)p]*signs[(size_t)q]*damped[(size_t)q]/std::sqrt(8.);}
                        ring[(size_t)p][(size_t)(n%delays[(size_t)p])]=(float)(feedback+(n==0&&p==input?1:0));
                    }
                }
            }
        }
          }
        size_t coefficients=0;double firstEarly=1,lastEarly=0,worstEarlyAttenuation=0;
        for(int input=0;input<count;++input)
        {
            checkpoint();std::array<std::vector<std::vector<float>>,2> component;
            bool lateExcited=false;
            PerceptualRoomPaths roomPaths;
            if(s.room.profile&&!lateNetworkPorts)
            {roomPaths=compilePerceptualRoom(directionUnitVector(basis.channels[(size_t)input]),{0,0,0},s.room,s.seed,cancel);if(!roomPaths)throw std::runtime_error(roomPaths.error);}
            worstEarlyAttenuation=std::min(worstEarlyAttenuation,roomPaths.earlyAttenuationDb);
            if(fieldHasEarly(s.mode))for(const auto& p:roomPaths.paths)if(*std::max_element(p.bands.begin(),p.bands.end())>1e-6)
            {firstEarly=std::min(firstEarly,p.excessSeconds);lastEarly=std::max(lastEarly,p.excessSeconds);}
            for(auto& part:component)part.resize(indices.size());
            if(fieldHasEarly(s.mode)&&s.room.profile)
            {
                const auto& paths=roomPaths;
                for(const auto& path:paths.paths)
                {
                    if(s.room.algorithm==3&&std::all_of(path.bands.begin(),path.bands.end(),[](double g){return g==0;}))continue;
                    checkpoint();const auto& v=path.image;const double radius=std::sqrt(v[0]*v[0]+v[1]*v[1]+v[2]*v[2]);
                    ScenePanner::Gains weights;panner.weights({std::atan2(v[1],v[0])*180/pi,std::asin(v[2]/radius)*180/pi,1},0,weights);
                    double sum=0;for(auto w:weights)sum+=w;for(auto& w:weights)w=(float)(w/sum);
                    if(s.room.algorithm==3)
                    {
                        const auto kernel=earlyCompiler.prepare(path,s.earlyLowpassHz,s.earlyAllpass);
                        if((size_t)kernel.offset+kernel.taps.size()>(size_t)s.taps)throw std::runtime_error("Complete perceptual Early kernel exceeds selected support.");
                        for(size_t out=0;out<indices.size();++out)if(weights[out]!=0)
                        {auto& h=component[0][out];h.resize(std::max(h.size(),(size_t)kernel.offset+kernel.taps.size()));for(size_t n=0;n<kernel.taps.size();++n)h[(size_t)kernel.offset+n]+=kernel.taps[n]*weights[out];}
                        continue;
                    }
                    const auto kernel=perceptualRoomKernel(path.bands,s.earlyLowpassHz,s.earlyAllpass);
                    const double delay=path.excessSeconds*rate;const int at=(int)std::floor(delay);const float fraction=(float)(delay-at);
                    if(at+kernel.size()+1>(size_t)s.taps)throw std::runtime_error("Perceptual early response exceeds field support; no tail was cropped.");
                    for(size_t out=0;out<indices.size();++out)if(weights[out]!=0)
                    {
                        auto& h=component[0][out];h.resize(std::max(h.size(),(size_t)at+kernel.size()+1));
                        for(size_t n=0;n<kernel.size();++n){const float value=kernel[n]*weights[out];h[at+n]+=value*(1-fraction);h[at+n+1]+=value*fraction;}
                    }
                }
            }
            if(fieldHasLate(s.mode))
            {
                std::array<double,ports> inject;double norm=0;
                const auto& source=basis.channels[(size_t)input];const auto u=directionUnitVector(source);
                for(int p=0;p<ports;++p)
                {
                    const auto v=directionUnitVector({"","",-157.5+p*45.,p%2?25.:-25.,1,false});
                    const double dot=u[0]*v[0]+u[1]*v[1]+u[2]*v[2];inject[(size_t)p]=source.isLfe?1:std::pow(.1+.9*std::max(0.,dot),2);
                    norm+=inject[(size_t)p]*inject[(size_t)p];
                }
                if(s.room.profile)
                {
                    inject={};norm=1;
                    if(lateNetworkPorts)inject[(size_t)input]=1;
                    else inject=perceptualRoomLateSends(roomPaths,{0,0,0});
                }
                lateExcited=std::any_of(inject.begin(),inject.end(),[](double x){return x!=0;});
                const int predelay=(int)std::lround(s.latePredelayMs*48);
                for(size_t out=0;out<indices.size();++out)
                {
                    auto& h=component[1][out];h.resize((size_t)s.taps);
                    for(int port=0;port<ports;++port)if(decode[(size_t)port][out]!=0)
                        // Canonical Late inputs excite exactly one network
                        // port. Keep nonzero accumulation order unchanged and
                        // avoid traversing seven zero-weight FIRs per port.
                        for(int in=0;in<ports;++in)if(inject[(size_t)in]!=0)
                        {
                            const float weight=(float)(decode[(size_t)port][out]*inject[(size_t)in]/std::sqrt(norm));
                            const auto& ir=network[(size_t)in][(size_t)port];
                            if(ir.empty())continue; // new diagonal network; old64paths are unchanged
                            for(int n=0;n+predelay<s.taps;++n)h[(size_t)(n+predelay)]+=weight*ir[(size_t)n];
                        }
                }
            }
            for(int part=0;part<2;++part)
            {
                // A canonical unit-port network is still compiled for a dry
                // recipe, but its source sends are deliberately all zero.
                const bool requireLate=s.room.profile&&s.room.scattering>0&&part==1&&lateExcited;
                double energy=0;for(const auto& h:component[(size_t)part])for(float v:h)energy+=(double)v*v;
                if(energy<1.e-24)
                {
                    if(requireLate&&energy==0)throw std::runtime_error("Selected support contains no Late energy; increase field length or reduce Late predelay.");
                    if(!s.room.profile&&(part==0?fieldHasEarly(s.mode):fieldHasLate(s.mode)))throw std::runtime_error("Field support contains no reflection/reverb energy.");
                    continue;
                }
                const double nominalLoop=std::pow(10.,-3*delays[0]/(rate*s.rtLowSeconds));
                const float scale=s.room.profile
                    ?gain(s.directDb+(part==0?s.earlyDb:s.lateDb))*(part==0||s.lateModel==1?1.f:(float)std::sqrt((1-nominalLoop*nominalLoop)*latePolicy.energyMultiplier))
                    :gain(part==0?s.earlyDb:s.lateDb)/(float)std::sqrt(energy);
                bool retainedLate=false;
                for(size_t out=0;out<indices.size();++out)
                {
                    auto h=std::move(component[(size_t)part][out]);if(h.empty())continue;
                    if(part==1&&s.lateModel==1&&std::all_of(h.begin(),h.end(),[](float x){return x==0;}))continue;
                    for(size_t n=0;n<h.size();++n){auto& v=h[n];v*=scale;if(s.room.profile&&part==1)v*=(float)perceptualLateEnvelope(n/rate,latePolicy);if(!std::isfinite(v))throw std::runtime_error("Non-finite Scene field coefficient.");}
                    if(requireLate&&!retainedLate)retainedLate=std::any_of(h.begin(),h.end(),[](float x){return x!=0;});
                    if(part==1&&s.room.profile&&s.room.algorithm==3&&!lateNetworkPorts)
                        h=perceptualRoomColourResponse(h,perceptualRoomLateColour(roomPaths));
                    coefficients+=h.size();if(coefficients>32u*1024u*1024u)throw std::runtime_error("Directional field exceeds 128 MiB.");
                    result.components[(size_t)part+1].push_back({input,indices[out],std::move(h)});
                }
                if(requireLate&&!retainedLate)throw std::runtime_error("Selected support contains no Late energy after protected buildup; increase field length.");
            }
        }
        result.report="Directional Direct/Early/Late field; all Scene sources, including LFE, use the same room recipe.\n";
        if(s.room.profile)result.report+=juce::String(perceptualRoomDescription(s.room))+(s.lateModel==1
            ?"Early path losses and reserved Late sends/colour are retained. Directional reference decay is reduced by each material band; fixed input gain and smooth buildup, no output energy matching.\n"
            :"Early path losses are retained. Late uses untreated-network fixed energy budget, material damping and a smooth buildup; no post-treatment energy normalization.\n");
        if(fieldHasEarly(s.mode)&&lastEarly>0)result.report+="Surviving geometric Early path centres "+juce::String(firstEarly*1000,2)+".."+juce::String(lastEarly*1000,2)+" ms; greatest cluster attenuation "+juce::String(worstEarlyAttenuation,2)+" dB. Filter/HRTF phase and actual response peaks are inspected separately.\n";
        if(fieldHasLate(s.mode))result.report+=s.lateModel==1
            ?"Directional shelves v1:8fixed world arrivals x8feedback groups,350/3500Hz shelves,material-scaled reference decay; maximum feedback bound "+juce::String(result.maximumLoopGain,8)+" <1. Explicit Direct+Late gain, no output energy normalization. Levels may differ from Shared v5; not the paper's early tap-in model.\n"
            :"Shared 8-port signed-Hadamard FDN, maximum feedback bound "+juce::String(result.maximumLoopGain,8)+" < 1; finite FIR equivalent; not FDFDN.\n";
        result.report+="Early/Late energy is relative to each unit directional input. No measured HRTF is applied to physical speakers.\n";
    }
    catch(const std::exception& e){result.error=e.what();for(auto& p:result.components)p.clear();}
    return result;
}
}
