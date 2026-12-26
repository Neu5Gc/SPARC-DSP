#pragma once
#include "ContinuousHrtfField.h"
#include "FftPlanCache.h"
#include <juce_cryptography/juce_cryptography.h>
#include <algorithm>
#include <complex>
#include <cstring>
#include <stdexcept>

namespace xtc::spatial
{
// Immutable sparse full-Direct decoder. A convex mixture of delay-aligned
// measured complex responses cannot acquire inverse-notch gain. All FFT samples
// are retained; the short timing model supplies direction/ITD, never magnitude.
// Only preparation and the existing pose worker call these allocating methods.
class SparseDirectHrtf final
{
    using Z=std::complex<float>;
    struct Node
    {
        double az=0,el=0,itd=0;
        std::array<double,3> unit{};
        std::array<std::vector<Z>,2> aligned;
        std::array<std::vector<float>,2> original;
        int commonDelay=0;
    };
    std::vector<Node> nodes;
    std::shared_ptr<const ContinuousHrtfField> timing;
    juce::MemoryBlock timingState;
    int length=0,reference=512,finiteSupport=0,representation=2;
    static constexpr double pi=juce::MathConstants<double>::pi;
    static void require(bool value,const char* message){if(!value)throw std::runtime_error(message);}
    static std::array<double,3> unit(double az,double el)
    {az*=pi/180;el*=pi/180;return {std::cos(az)*std::cos(el),std::sin(az)*std::cos(el),std::sin(el)};}
    static double dot(const std::array<double,3>& a,const std::array<double,3>& b)
    {return a[0]*b[0]+a[1]*b[1]+a[2]*b[2];}
public:
    static constexpr int maximumSupport=131072,maximumAnchors=24;
    static constexpr juce::int64 maximumSerializedBytes=64ll*1024*1024;
    struct Build{std::shared_ptr<const SparseDirectHrtf> field;juce::String error;explicit operator bool()const noexcept{return bool(field);}};
    int support()const noexcept{return representation==1?length:finiteSupport;}
    int formatVersion()const noexcept{return representation;}
    int referenceSample()const noexcept{return reference;}
    size_t anchorCount()const noexcept{return nodes.size();}
    static Build create(const std::vector<StereoBrir>& retained,std::shared_ptr<const ContinuousHrtfField> shortTiming,
                        const std::function<bool()>& cancel={})
    {
        Build result;
        try
        {
            require(bool(shortTiming)&&retained.size()>=3&&retained.size()<=maximumAnchors,"Sparse Direct requires 3..24 retained directions and its timing model.");
            auto field=std::make_shared<SparseDirectHrtf>();field->timing=std::move(shortTiming);
            const auto saved=field->timing->snapshot(cancel);require(bool(saved),"Cannot snapshot sparse Direct timing model.");field->timingState=saved.bytes;
            std::vector<double> centres;size_t required=0;
            for(const auto& h:retained)
            {
                require(h.sampleRate==48000&&!h.direction.lowFrequencyEffects&&h.ears[0].size()>=64
                    &&h.ears[0].size()==h.ears[1].size()&&h.ears[0].size()<=maximumSupport,"Invalid retained sparse Direct support/rate.");
                std::array<int,2> peaks{};
                for(int ear=0;ear<2;++ear)
                {
                    for(float x:h.ears[(size_t)ear])require(std::isfinite(x),"Nonfinite retained Direct.");
                    const auto arrival=detectBrirDirectArrival(h.ears[(size_t)ear],12,cancel);
                    require(bool(arrival),"Sparse Direct requires trusted arrivals; silence has no directional decoder.");peaks[(size_t)ear]=arrival.peakSample;
                }
                const double centre=std::floor(.5*(peaks[0]+peaks[1]));centres.push_back(centre);
                field->reference=std::max(field->reference,(int)centre+640);
            }
            for(size_t i=0;i<retained.size();++i)
                required=std::max(required,retained[i].ears[0].size()+(size_t)(field->reference-centres[i]-128)+256+192);
            require(required<=maximumSupport,"Complete finite sparse Direct exceeds supported capacity; no source samples were cropped.");
            field->finiteSupport=(int)required;
            field->length=2048;while((size_t)field->length<required&&field->length<maximumSupport)field->length*=2;
            require(required<=(size_t)field->length,"Complete sparse Direct exceeds supported capacity; no source samples were cropped.");
            const FftPlanCache::Lease fftPlan((int)std::log2(field->length));const auto& fft=fftPlan.fft();std::vector<Z> time((size_t)field->length),spectrum(time.size());
            for(size_t i=0;i<retained.size();++i)
            {
                require(!cancel||!cancel(),"Sparse Direct preparation cancelled.");const auto& h=retained[i];Node node;
                node.az=h.direction.azimuthDegrees;node.el=h.direction.elevationDegrees;
                require(std::isfinite(node.az)&&std::isfinite(node.el)&&node.el>=-90&&node.el<=90,"Invalid sparse Direct direction.");node.unit=unit(node.az,node.el);
                for(const auto& previous:field->nodes)require(dot(previous.unit,node.unit)<1-1.e-10,"Duplicate sparse Direct direction.");
                const auto q=field->timing->query(node.az,node.el);require(bool(q),"Sparse Direct timing query failed.");node.itd=q.itdSamples;
                require(q.measuredAnchor&&std::isfinite(node.itd)&&std::abs(node.itd)<=192,"Sparse Direct must share its timing model's measured anchors.");
                node.original=h.ears;node.commonDelay=field->reference-(int)centres[i]-128;
                for(int ear=0;ear<2;++ear)
                {
                    std::fill(time.begin(),time.end(),Z{});for(size_t n=0;n<h.ears[(size_t)ear].size();++n)time[n]=h.ears[(size_t)ear][n];
                    fft.perform(time.data(),spectrum.data(),false);auto& aligned=node.aligned[(size_t)ear];aligned.resize((size_t)field->length/2+1);
                    const double delay=node.commonDelay-(ear==0?-.5:.5)*node.itd;
                    const auto kernel=finiteDelaySpectrum(delay,field->length,fft);
                    for(size_t k=0;k<aligned.size();++k)aligned[k]=spectrum[k]*kernel[k];
                    aligned.front().imag(0);aligned.back().imag(0);
                }
                field->nodes.push_back(std::move(node));
            }
            require(field->serializedSize()<=maximumSerializedBytes,"Sparse Direct serialized budget exceeded.");result.field=std::move(field);
        }
        catch(const std::exception& e){result.error=e.what();}return result;
    }
    ContinuousHrtfField::Query query(double az,double el)const
    {
        ContinuousHrtfField::Query result;
        try
        {
            require(std::isfinite(az)&&std::isfinite(el)&&el>=-90&&el<=90,"Invalid sparse Direct query.");
            const auto guidance=timing->query(az,el);require(bool(guidance),"Sparse Direct timing query failed.");
            result.itdSamples=guidance.itdSamples;result.nearestMeasuredDegrees=guidance.nearestMeasuredDegrees;
            if(representation==2)require(std::isfinite(result.itdSamples)&&std::abs(result.itdSamples)<=192,"Finite sparse Direct timing exceeds its prepared support guard.");
            result.measuredAnchor=guidance.measuredAnchor;result.response.direction={"sparse-full-direct",az,el,1,false};
            const auto direction=unit(az,el);std::array<double,maximumAnchors> weights{};double sum=0;
            int exact=-1;
            for(size_t j=0;j<nodes.size();++j)
            {
                const double cosine=std::clamp(dot(direction,nodes[j].unit),-1.,1.);
                if(cosine>1-1.e-12){weights.fill(0);weights[j]=1;sum=1;exact=(int)j;break;}
                weights[j]=1/std::pow(1.e-5+1-cosine,2);sum+=weights[j];
            }
            require(sum>0&&std::isfinite(sum),"Invalid sparse Direct interpolation weights.");for(auto& w:weights)w/=sum;
            if(representation==2&&exact>=0)
            {
                const auto& node=nodes[(size_t)exact];
                for(int ear=0;ear<2;++ear)
                {auto& output=result.response.ears[(size_t)ear];output.resize((size_t)finiteSupport);std::copy(node.original[(size_t)ear].begin(),node.original[(size_t)ear].end(),output.begin()+node.commonDelay+128);}
                return result;
            }
            const FftPlanCache::Lease fftPlan((int)std::log2(length));const auto& fft=fftPlan.fft();std::vector<Z> spectrum((size_t)length),time(spectrum.size());
            for(int ear=0;ear<2;++ear)
            {
                std::fill(spectrum.begin(),spectrum.end(),Z{});
                for(size_t j=0;j<nodes.size();++j)if(weights[j]>0)
                    for(size_t k=0;k<nodes[j].aligned[(size_t)ear].size();++k)spectrum[k]+=(float)weights[j]*nodes[j].aligned[(size_t)ear][k];
                const double offset=(ear==0?-.5:.5)*result.itdSamples;
                if(representation==1)for(int k=0;k<=length/2;++k)spectrum[(size_t)k]*=std::polar(1.f,(float)(-2*pi*k*offset/length));
                else
                {const auto kernel=finiteDelaySpectrum(offset,length,fft);for(int k=0;k<=length/2;++k)spectrum[(size_t)k]*=kernel[(size_t)k];}
                spectrum[0].imag(0);spectrum[(size_t)length/2].imag(0);
                for(int k=1;k<length/2;++k)spectrum[(size_t)(length-k)]=std::conj(spectrum[(size_t)k]);
                fft.perform(spectrum.data(),time.data(),true);auto& output=result.response.ears[(size_t)ear];output.resize((size_t)support());
                // v2 has a finite 129-tap interpolation kernel on each side.
                // Its full linear support is known before the FFT; zero padding
                // is not another audible tail and is never installed as taps.
                for(int n=0;n<support();++n){output[(size_t)n]=time[(size_t)n].real();require(std::isfinite(output[(size_t)n]),"Nonfinite sparse Direct synthesis.");}
            }
        }
        catch(const std::exception& e){result.response.ears={};result.error=e.what();}return result;
    }
    juce::int64 serializedSize()const noexcept
    {
        juce::int64 size=32+(juce::int64)timingState.getSize()+(juce::int64)nodes.size()*(24+2ll*(length/2+1)*8);
        if(representation==2){size+=8;for(const auto& node:nodes)size+=8+2ll*(juce::int64)node.original[0].size()*4;}return size;
    }
    size_t bytes()const noexcept
    {
        size_t result=sizeof(*this)+nodes.capacity()*sizeof(Node)+timingState.getSize();
        const auto storage=timing->retainedStorage();size_t native=0;if(storage.accountedBytes(native))result+=native;
        for(const auto& node:nodes){for(const auto& ear:node.aligned)result+=ear.capacity()*sizeof(Z);for(const auto& ear:node.original)result+=ear.capacity()*sizeof(float);}return result;
    }
private:
    static std::vector<Z> finiteDelaySpectrum(double delay,int count,const juce::dsp::FFT& fft)
    {
        const int whole=(int)std::floor(delay);const double fraction=delay-whole;
        std::array<double,129> kernel{};double sum=0;
        if(fraction==0){kernel[64]=1;sum=1;}
        else for(int n=0;n<129;++n)
        {const double x=n-64-fraction,window=.42-.5*std::cos(2*pi*n/128)+.08*std::cos(4*pi*n/128);kernel[(size_t)n]=(std::abs(x)<1.e-12?1.:std::sin(pi*x)/(pi*x))*window;sum+=kernel[(size_t)n];}
        require(std::isfinite(sum)&&std::abs(sum)>.9,"Invalid finite fractional delay kernel.");
        std::vector<Z> time((size_t)count),spectrum((size_t)count);
        for(int n=0;n<129;++n)time[(size_t)((whole+n+count)%count)]=(float)(kernel[(size_t)n]/sum);
        fft.perform(time.data(),spectrum.data(),false);spectrum.resize((size_t)count/2+1);return spectrum;
    }
public:
    // Wire v1: 8-byte magic, i64 total, i32 FFT/ref/count/timing bytes,
    // native timing snapshot, then az/el/ITD f64 + L/R positive complex-f32.
    // Outer graph archive authenticates these exact prepared coefficients.
    bool write(juce::OutputStream& out)const
    {
        if(!out.write(representation==1?"SPDR0001":"SPDR0002",8)||!out.writeInt64(serializedSize())||!out.writeInt(length)||!out.writeInt(reference)
            ||!out.writeInt((int)nodes.size())||!out.writeInt((int)timingState.getSize()))return false;
        if(representation==2&&(!out.writeInt(finiteSupport)||!out.writeInt(0)))return false;
        if(!out.write(timingState.getData(),timingState.getSize()))return false;
        for(const auto& node:nodes)
        {if(!out.writeDouble(node.az)||!out.writeDouble(node.el)||!out.writeDouble(node.itd))return false;
            if(representation==2)
            {if(!out.writeInt(node.commonDelay)||!out.writeInt((int)node.original[0].size()))return false;for(const auto& ear:node.original)for(float x:ear)if(!out.writeFloat(x))return false;}
            for(const auto& ear:node.aligned)for(auto x:ear)if(!out.writeFloat(x.real())||!out.writeFloat(x.imag()))return false;}
        return true;
    }
    static Build read(juce::InputStream& in)
    {
        Build result;
        try
        {
            char magic[8]{};require(in.read(magic,8)==8&&(std::memcmp(magic,"SPDR0001",8)==0||std::memcmp(magic,"SPDR0002",8)==0),"Invalid sparse Direct payload magic.");
            const auto total=in.readInt64();require(total>=32&&total<=maximumSerializedBytes,"Invalid sparse Direct payload size.");
            const auto start=in.getPosition()-16;auto field=std::make_shared<SparseDirectHrtf>();
            field->representation=magic[7]=='1'?1:2;
            field->length=in.readInt();field->reference=in.readInt();const int count=in.readInt(),native=in.readInt();
            require(field->length>=2048&&field->length<=maximumSupport&&(field->length&(field->length-1))==0
                &&field->reference>=512&&field->reference<field->length&&count>=3&&count<=maximumAnchors
                &&native>0&&native<=(int)ContinuousHrtfField::maximumStateBytes,"Invalid sparse Direct dimensions.");
            require(in.getTotalLength()-in.getPosition()>=total-32,"Truncated sparse Direct payload.");
            if(field->representation==1)require(total==32+native+(juce::int64)count*(24+2ll*(field->length/2+1)*8),"Invalid legacy sparse Direct byte count.");
            else
            {
                field->finiteSupport=in.readInt();const int reserved=in.readInt();
                require(field->finiteSupport>=64&&field->finiteSupport<=field->length&&reserved==0
                    &&total>=40+native+(juce::int64)count*(32+2ll*(field->length/2+1)*8+128*4),"Invalid finite sparse Direct header.");
            }
            field->timingState.setSize((size_t)native);require(in.read(field->timingState.getData(),native)==native,"Truncated sparse timing state.");
            auto restored=ContinuousHrtfField::restoreSnapshot(field->timingState);require(bool(restored),"Invalid sparse Direct timing state.");field->timing=std::move(restored.field);
            require(field->timing->measuredDirects().size()==(size_t)count,"Sparse Direct timing anchor count mismatch.");
            for(int j=0;j<count;++j)
            {
                Node node;node.az=in.readDouble();node.el=in.readDouble();node.itd=in.readDouble();
                require(std::isfinite(node.az)&&std::abs(node.az)<=360&&std::isfinite(node.el)&&node.el>=-90&&node.el<=90
                    &&std::isfinite(node.itd)&&std::abs(node.itd)<=192,"Invalid sparse Direct anchor.");node.unit=unit(node.az,node.el);
                for(const auto& previous:field->nodes)require(dot(previous.unit,node.unit)<1-1.e-10,"Duplicate sparse Direct payload anchor.");
                const auto guidance=field->timing->query(node.az,node.el);
                require(guidance&&guidance.measuredAnchor&&std::abs(guidance.itdSamples-node.itd)<1.e-9,"Sparse Direct payload/timing anchor mismatch.");
                if(field->representation==2)
                {
                    node.commonDelay=in.readInt();const int samples=in.readInt();
                    require(samples>=64&&samples<=maximumSupport&&node.commonDelay>=0
                        &&node.commonDelay<=field->finiteSupport-128-samples
                        &&(juce::int64)samples*8+2ll*(field->length/2+1)*8<=start+total-in.getPosition(),"Invalid finite sparse Direct anchor support.");
                    for(auto& ear:node.original){ear.resize((size_t)samples);double power=0;for(float& x:ear){x=in.readFloat();require(std::isfinite(x),"Nonfinite sparse Direct source.");power+=(double)x*x;}require(power>1.e-24,"Silent sparse Direct original.");}
                }
                for(auto& ear:node.aligned)
                {
                    ear.resize((size_t)field->length/2+1);double power=0;
                    for(auto& x:ear){const float real=in.readFloat(),imag=in.readFloat();require(std::isfinite(real)&&std::isfinite(imag),"Nonfinite sparse Direct spectrum.");x={real,imag};power+=std::norm(x);}
                    require(power>1.e-24&&ear.front().imag()==0&&ear.back().imag()==0,"Invalid sparse Direct real/energy endpoints.");
                }
                field->nodes.push_back(std::move(node));
            }
            require(in.getPosition()-start==total&&field->serializedSize()==total,"Sparse Direct byte count mismatch.");result.field=std::move(field);
        }
        catch(const std::exception& e){result.error=e.what();}return result;
    }
};
}
