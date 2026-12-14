#include "ImpulseTailConditioning.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <limits>
#include <set>
#include <iomanip>
#include <sstream>

namespace xtc::measurements
{
namespace
{
constexpr int windowSize = 8192, hop = 512, bins = windowSize / 2 + 1;
constexpr double fs = 48000.0, pi = 3.14159265358979323846;
using Channels = std::vector<std::vector<float>>;

// Double precision keeps detection in very quiet tails independent of a
// float FFT's numerical noise floor. Fixed size, worker-owned scratch only.
class TailFft
{
public:
    TailFft()
    {
        for (int i = 0; i < windowSize; ++i)
        {
            int x = i, r = 0;
            for (int bit = 0; bit < 13; ++bit) { r = (r << 1) | (x & 1); x >>= 1; }
            reverse[(size_t)i] = r;
            roots[(size_t)i] = std::polar(1.0, -2.0*pi*i/windowSize);
            window[(size_t)i] = .5 - .5*std::cos(2.0*pi*i/windowSize); // periodic Hann
        }
    }
    void transform(std::vector<std::complex<double>>& data, bool inverse) const
    {
        for (int i=0;i<windowSize;++i) if (i<reverse[(size_t)i])
            std::swap(data[(size_t)i],data[(size_t)reverse[(size_t)i]]);
        for (int length=2;length<=windowSize;length*=2)
            for (int start=0;start<windowSize;start+=length)
                for (int k=0;k<length/2;++k)
                {
                    const auto w=roots[(size_t)(k*windowSize/length)];
                    const auto even=data[(size_t)(start+k)];
                    const auto odd=data[(size_t)(start+k+length/2)]*(inverse?std::conj(w):w);
                    data[(size_t)(start+k)]=even+odd;
                    data[(size_t)(start+k+length/2)]=even-odd;
                }
        if(inverse)for(auto& v:data)v/=windowSize;
    }
    void analyse(const std::vector<float>& input, int frame, std::vector<std::complex<double>>& data) const
    {
        const int start=frame*hop-windowSize/2;
        for(int i=0;i<windowSize;++i)
        {
            const int n=start+i;
            data[(size_t)i]=n>=0&&n<(int)input.size()?(double)input[(size_t)n]*window[(size_t)i]:0.0;
        }
        transform(data,false);
    }
    std::array<double,windowSize> window {};
private:
    std::array<int,windowSize> reverse {};
    std::array<std::complex<double>,windowSize> roots {};
};

// Exact medians in monotonically sliding frequency neighbourhoods. Four
// windows per time frame avoid sorting thousands of overlapping HF bands.
class SlidingMedian
{
public:
    void move(int begin,int end,const std::vector<double>& values,int frame,int frames)
    {
        while(last<end) { insert(values[(size_t)last*frames+frame]); ++last; }
        while(first<begin) { erase(values[(size_t)first*frames+frame]); ++first; }
    }
    double median() const
    {
        if(low.empty())return 0.0;
        return low.size()==high.size()?(*low.rbegin()+*high.begin())*.5:*low.rbegin();
    }
private:
    void balance()
    {
        while(low.size()>high.size()+1){auto i=std::prev(low.end());high.insert(*i);low.erase(i);}
        while(high.size()>low.size()){auto i=high.begin();low.insert(*i);high.erase(i);}
    }
    void insert(double v){if(low.empty()||v<=*low.rbegin())low.insert(v);else high.insert(v);balance();}
    void erase(double v){const auto i=low.find(v);if(i!=low.end())low.erase(i);else {const auto j=high.find(v);if(j!=high.end())high.erase(j);}balance();}
    std::multiset<double> low,high;
    int first=0,last=0;
};

bool valid(const Channels& a)
{
    if(a.empty()||a.size()>2||a.front().size()<512||a.front().size()>131072)return false;
    for(const auto& c:a)if(c.size()!=a.front().size()||!std::all_of(c.begin(),c.end(),[](float v){return std::isfinite(v);}))return false;
    return true;
}
int anchor(const Channels& input)
{
    const int count=(int)input.front().size();
    std::vector<double> energy((size_t)count),envelope((size_t)count);
    double quiet=0.0,maximum=0.0;
    for(const auto& c:input)
        for(int i=0;i<count;++i){const double p=(double)c[(size_t)i]*c[(size_t)i];energy[(size_t)i]=std::max(energy[(size_t)i],p);if(i<32)quiet+=p;}
    for(int i=0;i<count;++i)
    {
        double sum=0.0;for(int n=std::max(0,i-6);n<std::min(count,i+6);++n)sum+=energy[(size_t)n];
        envelope[(size_t)i]=sum/12;maximum=std::max(maximum,envelope[(size_t)i]);
    }
    if(maximum==0)return -1;
    const double threshold=std::max(maximum*.001,quiet/(32*input.size())*16);
    for(int i=0;i<count;++i)if(envelope[(size_t)i]>=threshold)return i;
    return -1;
}
double energyChange(const Channels& a,const Channels& b,int begin)
{
    double before=0.0,after=0.0;
    for(size_t c=0;c<a.size();++c)for(size_t n=(size_t)begin;n<a[c].size();++n)
    {before+=(double)a[c][n]*a[c][n];after+=(double)b[c][n]*b[c][n];}
    return 10*std::log10(std::max(after,1e-300)/std::max(before,1e-300));
}
}

ImpulseTailConditioningResult attenuateIsolatedRinging(const Channels& input,double sampleRate,
    const std::function<bool()>& shouldCancel,const Channels* analysisChannels)
{
    ImpulseTailConditioningResult result;
    const auto stop=[&]{if(shouldCancel&&shouldCancel()){result.cancelled=true;result.channels.clear();return true;}return false;};
    if(!std::isfinite(sampleRate)||sampleRate!=fs||!valid(input)
       ||(analysisChannels&&(!valid(*analysisChannels)||analysisChannels->size()!=input.size()||analysisChannels->front().size()!=input.front().size())))
    {result.error="Isolated ringing requires finite, equal-length mono/stereo IRs, 512..131072 samples at 48 kHz.";return result;}
    if(stop())return result;
    result.channels=input;
    const auto& source=analysisChannels?*analysisChannels:input;
    const int onset=anchor(input),count=(int)input.front().size();
    result.onsetSample=onset;
    if(onset<0){result.reason="Silent or no reliable onset; unchanged.";return result;}
    result.protectedSamples=std::min(count,onset+3841);
    const double duration=(count-onset)/fs;
    if(duration<.25){result.reason="Insufficient observed tail; unchanged.";return result;}
    const int frames=(count+hop-1)/hop+1;
    const size_t cells=(size_t)bins*frames;
    const auto at=[frames](int k,int t){return (size_t)k*frames+t;};
    TailFft fft;
    std::vector<std::complex<double>> spectrum(windowSize);
    std::vector<double> power(cells),level(cells),decay(cells),contrast(cells),slower(cells),cut(cells);
    std::vector<double> times((size_t)frames),frequencies(bins);
    for(int t=0;t<frames;++t)
    {
        if(stop())return result;
        times[(size_t)t]=(t*hop-onset)/fs;
        for(const auto& channel:source)
        {
            fft.analyse(channel,t,spectrum);
            for(int k=0;k<bins;++k)power[at(k,t)]=std::max(power[at(k,t)],std::norm(spectrum[(size_t)k]));
        }
    }
    double maximum=0.0;
    for(int k=0;k<bins;++k)
    {
        frequencies[(size_t)k]=k*fs/windowSize;
        double previous=power[at(k,0)];
        for(int t=0;t<frames;++t)
        {
            const double current=power[at(k,t)];
            power[at(k,t)]=(previous+current+power[at(k,std::min(frames-1,t+1))])/3.0;
            previous=current;maximum=std::max(maximum,power[at(k,t)]);
        }
    }
    const double floor=std::max(maximum*1e-16,std::numeric_limits<double>::min());
    for(int k=0;k<bins;++k)
    {
        double early=0.0;int samples=0;
        for(int t=0;t<frames;++t)if(times[(size_t)t]>=-.02&&times[(size_t)t]<=.08){early+=power[at(k,t)];++samples;}
        const double reference=10*std::log10(std::max(early/std::max(1,samples),floor));
        for(int t=0;t<frames;++t){level[at(k,t)]=10*std::log10(std::max(power[at(k,t)],floor));decay[at(k,t)]=level[at(k,t)]-reference;}
    }
    std::array<std::array<int,4>,bins> neighbours {};
    for(int k=0;k<bins;++k)
    {
        const double f=frequencies[(size_t)k],df=fs/windowSize;
        const double inner=std::max(2.5*df,f*(std::pow(2.0,1.0/6)-1)),outer=std::max(5.5*df,f*(std::sqrt(2.0)-1));
        const auto lower=[&](double x){return (int)(std::lower_bound(frequencies.begin(),frequencies.end(),x)-frequencies.begin());};
        const auto upper=[&](double x){return (int)(std::upper_bound(frequencies.begin(),frequencies.end(),x)-frequencies.begin());};
        neighbours[(size_t)k]={lower(std::max(5.0,f-outer)),std::max(lower(std::max(5.0,f-outer)),upper(f-inner)),lower(f+inner),upper(f+outer)};
    }
    for(int t=0;t<frames;++t)
    {
        if(stop())return result;
        SlidingMedian left,right,leftDecay,rightDecay;
        for(int k=0;k<bins;++k)
        {
            const auto n=neighbours[(size_t)k];
            left.move(n[0],n[1],level,t,frames);right.move(n[2],n[3],level,t,frames);
            leftDecay.move(n[0],n[1],decay,t,frames);rightDecay.move(n[2],n[3],decay,t,frames);
            if(n[1]-n[0]<2||n[3]-n[2]<2)continue;
            contrast[at(k,t)]=std::min(level[at(k,t)]-left.median(),level[at(k,t)]-right.median());
            slower[at(k,t)]=std::min(decay[at(k,t)]-leftDecay.median(),decay[at(k,t)]-rightDecay.median());
        }
    }
    const double dt=hop/fs,pole=std::exp(-dt/.025);
    std::vector<bool> active(bins,false);
    for(int k=0;k<bins;++k)
    {
        if((k&63)==0&&stop())return result;
        const double f=frequencies[(size_t)k];if(f<20||f>20000)continue;
        const double minimum=std::max({.16,windowSize/fs,3/f}),earliest=std::max(.12,4/f);
        const auto candidate=[&](int t){return times[(size_t)t]>=earliest&&times[(size_t)t]<=duration-.03&&contrast[at(k,t)]>=8&&slower[at(k,t)]>=6;};
        for(int t=0;t<frames;)
        {
            if(!candidate(t)){++t;continue;}
            int begin=t;while(t<frames&&candidate(t))++t;const int end=t;
            if((end-begin)*dt<minimum)continue;
            int peak=begin;for(int j=begin+1;j<end;++j)if(power[at(k,j)]>power[at(k,peak)])peak=j;
            std::vector<double> first;for(int j=begin;j<std::min(end,begin+3);++j)first.push_back(power[at(k,j)]);
            std::sort(first.begin(),first.end());const double firstMedian=first.size()==2?(first[0]+first[1])*.5:first[first.size()/2];
            if(power[at(k,peak)]>firstMedian*4){begin=peak;if((end-begin)*dt<minimum)continue;}
            double cumulative=0.0,smoothed=0.0;
            for(int j=begin;j<frames;++j)
            {
                const double desired=times[(size_t)j]<=duration-.03?std::clamp(std::min(contrast[at(k,j)]-3,slower[at(k,j)]-3),0.0,18.0):0.0;
                cumulative=std::max(cumulative,desired);
                const double ramp=std::clamp((times[(size_t)j]-times[(size_t)begin])/std::max(.06,3/f),0.0,1.0);
                smoothed=pole*smoothed+(1-pole)*cumulative*(.5-.5*std::cos(pi*ramp));
                cut[at(k,j)]=std::max(cut[at(k,j)],smoothed);
                if(cut[at(k,j)]>.1)active[(size_t)k]=true;
            }
        }
    }
    if(std::none_of(active.begin(),active.end(),[](bool b){return b;})){result.reason="No sustained isolated slow-decay band; unchanged.";return result;}
    // Cover adjacent Hann skirts, then soften the edges with sigma .7 bins.
    std::vector<double> dilated(cells);
    for(int k=0;k<bins;++k)for(int t=0;t<frames;++t)
        dilated[at(k,t)]=std::max({cut[at(std::max(0,k-1),t)],cut[at(k,t)],cut[at(std::min(bins-1,k+1),t)]});
    std::array<double,7> kernel {};double weight=0.0;
    for(int j=-3;j<=3;++j){kernel[(size_t)(j+3)]=std::exp(-.5*j*j/(.7*.7));weight+=kernel[(size_t)(j+3)];}
    for(auto& v:kernel)v/=weight;
    for(int k=0;k<bins;++k)for(int t=0;t<frames;++t)
    {
        double value=0.0;
        if(frequencies[(size_t)k]>=15&&frequencies[(size_t)k]<=21000)
            for(int j=-3;j<=3;++j)value+=kernel[(size_t)(j+3)]*dilated[at(std::clamp(k+j,0,bins-1),t)];
        cut[at(k,t)]=value;
    }
    for(int k=0;k<bins;)
    {
        if(!active[(size_t)k]){++k;continue;}
        const int begin=k;while(k<bins&&active[(size_t)k])++k;
        IsolatedRingingBand band;band.lowHz=frequencies[(size_t)begin];band.highHz=frequencies[(size_t)(k-1)];int strongest=begin;
        for(int b=begin;b<k;++b)for(int t=0;t<frames;++t)if(cut[at(b,t)]>band.maximumCutDb){band.maximumCutDb=cut[at(b,t)];strongest=b;}
        band.peakHz=frequencies[(size_t)strongest];
        for(int t=0;t<frames;++t)if(cut[at(strongest,t)]>.5){band.startMs=times[(size_t)t]*1000;break;}
        result.bands.push_back(band);
    }
    std::vector<double> normalisation((size_t)count);
    for(int t=0;t<frames;++t)for(int i=0;i<windowSize;++i)
    {const int n=t*hop-windowSize/2+i;if(n>=0&&n<count)normalisation[(size_t)n]+=fft.window[(size_t)i]*fft.window[(size_t)i];}
    for(size_t c=0;c<input.size();++c)
    {
        std::vector<double> reconstructed((size_t)count);
        for(int t=0;t<frames;++t)
        {
            if(stop())return result;
            fft.analyse(input[c],t,spectrum);
            for(int k=0;k<bins;++k){spectrum[(size_t)k]*=std::pow(10.0,-cut[at(k,t)]/20);if(k>0&&k<bins-1)spectrum[(size_t)(windowSize-k)]=std::conj(spectrum[(size_t)k]);}
            fft.transform(spectrum,true);
            for(int i=0;i<windowSize;++i){const int n=t*hop-windowSize/2+i;if(n>=0&&n<count)reconstructed[(size_t)n]+=spectrum[(size_t)i].real()*fft.window[(size_t)i];}
        }
        for(int n=result.protectedSamples;n<count;++n)
        {
            const double ramp=std::clamp(((n-onset)/fs-.08)/.06,0.0,1.0),blend=.5-.5*std::cos(pi*ramp);
            const double v=input[c][(size_t)n]+blend*(reconstructed[(size_t)n]/normalisation[(size_t)n]-input[c][(size_t)n]);
            if(!std::isfinite(v)||std::abs(v)>std::numeric_limits<float>::max()){result.channels.clear();result.error="Non-finite ringing reconstruction; no result applied.";return result;}
            result.channels[c][(size_t)n]=(float)v;
        }
    }
    if(stop())return result;
    result.totalEnergyChangeDb=energyChange(input,result.channels,0);
    result.lateEnergyChangeDb=energyChange(input,result.channels,std::min(count,std::max(onset+12000,count*3/4)));
    if(result.totalEnergyChangeDb>.1||result.lateEnergyChangeDb>.1)
    {
        std::ostringstream message;
        message << "Reconstruction energy guard: original retained; rejected candidate total / late change "
                << std::fixed << std::setprecision(3) << result.totalEnergyChangeDb << " / "
                << result.lateEnergyChangeDb << " dB (increase >0.1 dB).";
        result.reason=message.str();
        result.channels=input;result.bands.clear();
        result.totalEnergyChangeDb=result.lateEnergyChangeDb=0.0;
        return result;
    }
    result.applied=true;result.reason="Sustained spectral isolation and slower decay; linked-ear late attenuation.";
    return result;
}
}
