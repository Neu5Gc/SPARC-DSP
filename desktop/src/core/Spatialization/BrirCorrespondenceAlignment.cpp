#include "BrirCorrespondenceAlignment.h"
#include "FftPlanCache.h"
#include "BrirPeakCorrespondence.h"
#include <algorithm>
#include <cmath>
#include <complex>
#include <limits>
#include <set>
#include <stdexcept>

namespace xtc::spatial
{
namespace
{
using Cancel=std::function<bool()>;
constexpr double pi=3.14159265358979323846;
constexpr size_t maximumSamples=262144;
void check(const Cancel& c){if(c&&c())throw std::runtime_error("BRIR correspondence cancelled.");}
void require(bool b,const char* message){if(!b)throw std::runtime_error(message);}
// Numerical Recipes/Cephes-style I0 approximation; relative error < 2e-7.
double i0(double x)
{
    x=std::abs(x);
    if(x<3.75){double y=x/3.75;y*=y;return 1+y*(3.5156229+y*(3.0899424+y*(1.2067492+y*(.2659732+y*(.0360768+y*.0045813)))));}
    const double y=3.75/x;
    return std::exp(x)/std::sqrt(x)*(.39894228+y*(.01328592+y*(.00225319+y*(-.00157565+y*(.00916281+y*(-.02057706+y*(.02635537+y*(-.01647633+y*.00392377))))))));
}
double sinc(double x){return std::abs(x)<1e-12?1:std::sin(pi*x)/(pi*x);}
juce::String reasons(const std::vector<std::string>& r)
{juce::StringArray s;for(const auto& a:r)s.add(a);return s.joinIntoString(", ");}
const correspondence::Feature& firstFeature(const correspondence::Features& f)
{
    for(const auto& p:f.peaks)if(p.ratio>=.2&&p.prominence>=.05&&p.afterMs>=0)return p;
    throw std::runtime_error("No first significant feature (height 0.2, prominence 0.05); alignment not applied.");
}
juce::String label(const correspondence::Feature& p)
{return juce::String(p.polarity>0?"P":"N")+(p.ordinal>0?juce::String(p.ordinal):juce::String("(local)"));}
correspondence::Feature centralPositive(const std::vector<float>& x,double expected)
{
    const int lo=std::max(0,(int)std::floor(expected)-2),hi=std::min((int)x.size(),(int)std::ceil(expected)+13);
    double reference=0;
    for(int n=std::max(0,lo-12);n<std::min((int)x.size(),hi+32);++n)reference=std::max(reference,std::abs((double)x[(size_t)n]));
    // S22 positive_anchor: raw local maxima (including plateau midpoint),
    // local 20% amplitude gate, independent of general feature prominence.
    for(int n=lo+1;n+1<hi;++n)
    {
        if(x[(size_t)n]<=x[(size_t)n-1])continue;
        int end=n;while(end+1<hi&&x[(size_t)end+1]==x[(size_t)n])++end;
        if(end+1<hi&&x[(size_t)end+1]<x[(size_t)n]&&x[(size_t)n]>=.2*reference&&x[(size_t)n]>0)
        {correspondence::Feature p;p.time=(n+end)/2;p.polarity=1;p.ordinal=0;return p;}
        n=end;
    }
    throw std::runtime_error("Central alignment has no significant positive early lobe; disable alignment or inspect this response.");
}
std::vector<float> place(const std::vector<float>& input,double delay,size_t length,const Cancel& cancel)
{
    require(std::isfinite(delay)&&delay>=512&&length<=maximumSamples,"Invalid complete-support correspondence delay.");
    const int integer=(int)std::nearbyint(delay);const double fraction=delay-integer;
    std::vector<float> output(length,0);
    if(std::abs(fraction)<1e-10){std::copy(input.begin(),input.end(),output.begin()+integer);return output;}
    const size_t convolutionLength=input.size()+1024;
    int order=0;size_t size=1;while(size<convolutionLength){size*=2;++order;}
    const FftPlanCache::Lease fftPlan(order);const auto& fft=fftPlan.fft();std::vector<std::complex<float>> time(size),a(size),b(size);
    for(size_t n=0;n<input.size();++n)time[n]=input[n];
    fft.perform(time.data(),a.data(),false);check(cancel);
    std::fill(time.begin(),time.end(),std::complex<float>{});
    std::array<double,1025> kernel{};double sum=0;
    for(int k=-512;k<=512;++k){double v=sinc(k-fraction)*i0(12*std::sqrt(std::max(0.,1.-double(k*k)/(512.*512.))))/i0(12);kernel[(size_t)(k+512)]=v;sum+=v;}
    for(size_t n=0;n<kernel.size();++n)time[n]=(float)(kernel[n]/sum);
    fft.perform(time.data(),b.data(),false);for(size_t n=0;n<size;++n)a[n]*=b[n];
    fft.perform(a.data(),time.data(),true);check(cancel);
    const auto start=(size_t)(integer-512);require(start+convolutionLength<=length,"Correspondence render would crop the impulse support.");
    for(size_t n=0;n<convolutionLength;++n)output[start+n]=time[n].real();
    return output;
}
}

double brirCorrespondingContinuousPeak(const std::vector<float>& x,double expected,int polarity,const Cancel& cancel)
{
    require(std::isfinite(expected)&&expected>=0&&expected<(double)x.size()&&(polarity==1||polarity==-1),"Invalid corresponding continuous peak reference.");
    const int centre=(int)std::nearbyint(expected),lo=std::max(0,centre-515),hi=std::min((int)x.size()-1,centre+515);
    const auto value=[&](double t){double sum=0,weight=0;for(int n=lo;n<=hi;++n){const double d=t-n,u=d/512.;if(std::abs(u)>=1)continue;const double w=sinc(d)*i0(12*std::sqrt(1-u*u));sum+=w*x[(size_t)n];weight+=w;}return sum/weight*polarity;};
    std::array<double,257> ys{};
    for(int n=0;n<=256;++n){if(n%32==0)check(cancel);ys[(size_t)n]=value(expected+(n-128)/64.);}
    int selected=-1;double distance=1e30;
    for(int n=1;n<256;++n)if(ys[(size_t)n]>0&&ys[(size_t)n]>ys[(size_t)n-1]&&ys[(size_t)n]>=ys[(size_t)n+1])
    {const auto d=std::abs(n-128);if(d<distance){distance=d;selected=n;}}
    require(selected>=0,"Selected same-polarity local lobe disappeared; correspondence not replaced with an absolute maximum.");
    double left=expected+(selected-129)/64.,right=expected+(selected-127)/64.;
    // Bounded golden-section maximisation of this already-selected lobe.
    constexpr double golden=.6180339887498948482;
    double a=right-golden*(right-left),b=left+golden*(right-left),va=value(a),vb=value(b);
    for(int n=0;n<42&&right-left>1e-9;++n)
    {if(va>vb){right=b;b=a;vb=va;a=right-golden*(right-left);va=value(a);}else{left=a;a=b;va=vb;b=left+golden*(right-left);vb=value(b);}}
    return .5*(left+right);
}

BrirCorrespondenceAlignment alignBrirCorrespondence(const std::vector<StereoBrir>& source,const Cancel& cancel)
{
    BrirCorrespondenceAlignment result;
    try
    {
        require(!source.empty()&&source.size()<=32,"Correspondence alignment requires 1..32 directions.");
        std::set<juce::String> ids;
        const size_t count=source.size();
        std::vector<std::array<correspondence::Features,2>> features(count);
        std::vector<std::array<correspondence::Feature,2>> anchors(count);
        std::vector<std::array<double,2>> shifts(count);
        std::vector<bool> done(count,false);
        // Give an edge peak the same left support as the rendered sinc. Only
        // analysis sees the guard. All timing and placement use file coordinates.
        constexpr int guard=512;
        std::vector<std::array<std::vector<float>,2>> padded(count);
        const auto offset=[&](size_t j,size_t e){return padded[j][e].empty()?0:guard;};
        const auto signal=[&](size_t j,size_t e)->const std::vector<float>&
        {return offset(j,e)?padded[j][e]:source[j].ears[e];};
        const auto peak=[&](size_t j,size_t e)
        {
            const auto& a=anchors[j][e];
            return brirCorrespondingContinuousPeak(signal(j,e),a.time+offset(j,e),a.polarity,cancel)-offset(j,e);
        };
        result.prepared.timing.resize(count);result.renderedPeaks.resize(count);
        result.report="Feature alignment: signed ordered peak correspondence -> ipsilateral local 8-20 kHz energy -> contralateral mean. Effective source after optional EQ; no historical D18 FIR or participant-specific offsets.\n";
        for(size_t j=0;j<count;++j)
        {
            check(cancel);const auto& s=source[j];auto& t=result.prepared.timing[j];t.directionId=s.direction.id;
            require(ids.insert(s.direction.id).second,"Duplicate correspondence direction ID.");
            require(!s.direction.lowFrequencyEffects&&std::abs(s.sampleRate-48000)<1e-6,"Directional correspondence requires 48 kHz non-LFE responses.");
            require(std::isfinite(s.direction.azimuthDegrees)&&std::isfinite(s.direction.elevationDegrees),"Invalid correspondence direction.");
            for(size_t e=0;e<2;++e)
            {
                require(s.ears[e].size()>=64&&s.ears[e].size()<=maximumSamples,"Invalid correspondence source length.");
                for(float v:s.ears[e])require(std::isfinite(v),"Nonfinite correspondence input sample.");
                // A prefix crop can put the direct response inside the
                // historical first-20ms noise window. Use only the available
                // pre-arrival samples in that explicitly reported case.
                auto onset=detectBrirDirectArrival(s.ears[e],12,cancel);
                if(!onset||onset.onsetSample<96)
                {
                    check(cancel);
                    auto& x=padded[j][e];
                    x.resize(guard);
                    x.insert(x.end(),s.ears[e].begin(),s.ears[e].end());
                    const auto early=detectBrirDirectArrival(x,12,cancel);
                    if(early&&early.onsetSample>=guard&&early.onsetSample<guard+96)
                        onset=early;
                    else x.clear();
                }
                const auto& analysis=signal(j,e);
                const bool shortPrefix=onset&&onset.onsetSample<960;
                const int noiseSamples=shortPrefix?std::clamp(onset.onsetSample-12,32,960):960;
                auto f=correspondence::detectFeatures(analysis,cancel,shortPrefix,noiseSamples);
                if(offset(j,e))t.warning+="Zero-extended start for early feature analysis. ";
                else if(shortPrefix)
                    t.warning+="Short recording prefix: original envelope with " + juce::String(noiseSamples) + " available pre-arrival noise samples. ";
                if(!f.error.empty())
                {
                    check(cancel);
                    if(!shortPrefix)throw std::runtime_error(s.direction.id.toStdString()+": "+f.error);
                    // Single spikes lack the original sustained envelope.
                    // The existing native gate supplies a credible start;
                    // one sample retains the centred-envelope look-ahead.
                    // SNR/invalid-input failures are never relaxed here.
                    if(f.error!="no_sustained_response_above_noise"&&f.error!="insufficient_noise_baseline_and_response")
                        throw std::runtime_error(s.direction.id.toStdString()+": "+f.error);
                    f=correspondence::extractFeatures(analysis,std::max(0,onset.onsetSample-1),cancel,noiseSamples);
                    t.warning+="Native short/single-event onset gate with one-sample envelope lead; signed matcher retained. ";
                }
                require(f.error.empty(),f.error.c_str());
                f.onset=std::max(0,f.onset-offset(j,e));
                for(auto& p:f.peaks)p.time-=offset(j,e);
                anchors[j][e]=firstFeature(f);
                t.directOnsetSamples[e]=f.onset;t.confidence[e]=0;
                features[j][e]=std::move(f);
            }
            const bool right=std::sin(s.direction.azimuthDegrees*pi/180)<-1e-6;
            shifts[j].fill(-anchors[j][right?1:0].time);
            t.valid=true;t.directSoundWindow=false;
        }
        for(size_t j=0;j<count;++j)
        {
            if(done[j])continue;check(cancel);
            const auto& d=source[j].direction;
            const double side=std::sin(d.azimuthDegrees*pi/180)*std::cos(d.elevationDegrees*pi/180);
            if(std::abs(side)<1e-6)
            {
                // Original central policy: first significant positive local
                // feature near the first feature, L retained and R adjusted.
                for(size_t e=0;e<2;++e)
                {
                    anchors[j][e]=centralPositive(signal(j,e),anchors[j][e].time+offset(j,e));
                    anchors[j][e].time-=offset(j,e);
                }
                shifts[j][0]=-anchors[j][0].time;
                const auto l=peak(j,0);
                const auto r=peak(j,1);
                require(std::abs(l-r)<8,"Central positive-feature correction exceeds the original eight-sample guard; inspect this response or disable alignment.");
                shifts[j][1]=shifts[j][0]+l-r;
                result.prepared.timing[j].timingSource="Central positive early feature; R aligned to L";done[j]=true;continue;
            }
            int other=-1;
            for(size_t k=0;k<count;++k)if(k!=j&&std::abs(d.azimuthDegrees+source[k].direction.azimuthDegrees)<.01&&std::abs(d.elevationDegrees-source[k].direction.elevationDegrees)<.01)
            {require(other<0,"Ambiguous mirror pair for feature correspondence.");other=(int)k;}
            if(other<0){auto& t=result.prepared.timing[j];t.timingSource="Unpaired direction: common shift only, measured ear timing retained";t.warning+="No mirror response; no head-model replacement. ";done[j]=true;continue;}
            const size_t left=side>0?j:(size_t)other,right=side>0?(size_t)other:j;
            const auto ipsi=correspondence::decide(features[left][0],shifts[left][0],features[right][1],shifts[right][1],cancel);
            juce::String status="first significant feature fallback";
            if(ipsi.selected)
            {
                anchors[left][0]=ipsi.selected->left;anchors[right][1]=ipsi.selected->right;
                shifts[left].fill(-anchors[left][0].time);shifts[right].fill(-anchors[right][1].time);
                const auto energy=correspondence::optimiseEnergy(signal(left,0),anchors[left][0].time+offset(left,0),
                    signal(right,1),anchors[right][1].time+offset(right,1),cancel);
                status=ipsi.accepted?"qualified peak fallback":"selected peak applied with warning";
                if(energy.accepted){for(auto& s:shifts[right])s+=energy.shiftSamples;status+="; energy aligned ("+juce::String(energy.shiftSamples,6)+" samples to right speaker)";}
                else status+="; "+reasons(energy.reasons);
            }
            else status+="; "+reasons(ipsi.reasons);
            const auto contra=correspondence::decide(features[left][1],shifts[left][1],features[right][0],shifts[right][0],cancel);
            juce::String contraStatus="no candidate; original ear difference retained";
            if(contra.selected)
            {
                anchors[left][1]=contra.selected->left;anchors[right][0]=contra.selected->right;
                const double lag=contra.selected->lagUs*48000/1e6;
                shifts[left][1]+=lag/2;shifts[right][0]-=lag/2;
                contraStatus=juce::String(contra.accepted?"correspondence accepted":"selected correspondence applied with warning")+"; "+label(anchors[left][1])+" / "+label(anchors[right][0])+" averaged";
            }
            for(auto k:{left,right})
            {
                auto& t=result.prepared.timing[k];t.timingSource="Paired feature correspondence; "+status+"; contra "+contraStatus;
                if(!ipsi.accepted)t.warning+="Ipsi review: "+reasons(ipsi.reasons)+". ";
                if(!contra.accepted)t.warning+="Contra review: "+reasons(contra.reasons)+". ";
                t.warning+="13-condition perturbation qualification not run during playback preparation. ";
                for(auto& c:t.confidence)c=(ipsi.accepted&&contra.accepted)?1.:0.;
                done[k]=true;
            }
            result.report<<source[left].direction.id<<"/"<<source[right].direction.id<<": ipsi "<<status<<"; contra "<<contraStatus<<".\n";
        }
        // One common offset preserves every planned relative shift and the
        // entire 1025-tap interpolation support, including recorded prefixes.
        double minimum=0;for(const auto& s:shifts)for(double v:s)minimum=std::min(minimum,v);
        const double common=std::ceil(512-minimum);result.prepared.commonHeadCentreSample=common;
        size_t length=0;
        for(size_t j=0;j<count;++j)for(size_t e=0;e<2;++e)
        {shifts[j][e]+=common;length=std::max(length,source[j].ears[e].size()+(size_t)std::nearbyint(shifts[j][e])+512);}
        require(length<=maximumSamples,"Complete correspondence/interpolation support exceeds 262144 samples; shorten the explicit source recording.");
        result.prepared.responses=source;
        for(size_t j=0;j<count;++j)
        {
            auto& t=result.prepared.timing[j];std::array<double,2> before{};
            for(size_t e=0;e<2;++e)
            {
                check(cancel);const auto& a=anchors[j][e];t.directPeakSamples[e]=a.time;t.appliedEarShiftSamples[e]=shifts[j][e];
                before[e]=peak(j,e);
                auto& out=result.prepared.responses[j].ears[e];out=place(source[j].ears[e],shifts[j][e],length,cancel);
                const double expected=before[e]+shifts[j][e];
                const auto actual=brirCorrespondingContinuousPeak(out,expected,a.polarity,cancel);
                require(std::abs(actual-expected)<.025,"Same-lobe rendered displacement differs by over 0.025 sample.");
                result.renderedPeaks[j][e]=actual;
            }
            t.measuredItdSamples=before[1]-before[0];t.targetItdSamples=t.measuredItdSamples+shifts[j][1]-shifts[j][0];
            t.appliedShiftSamples=.5*(shifts[j][0]+shifts[j][1]);
            result.report<<t.directionId<<": selected "<<label(anchors[j][0])<<"/"<<label(anchors[j][1])<<" at "<<juce::String(t.directPeakSamples[0],6)<<"/"<<juce::String(t.directPeakSamples[1],6)
                <<"; shifts "<<juce::String(shifts[j][0],6)<<"/"<<juce::String(shifts[j][1],6)<<"; continuous output "<<juce::String(result.renderedPeaks[j][0],6)<<"/"<<juce::String(result.renderedPeaks[j][1],6)<<". "<<t.timingSource<<". "<<t.warning<<"\n";
        }
        result.prepared.itdSymmetrised=true;
        result.report<<"Complete support retained with common offset "<<juce::String(common,3)<<" samples and 512-sample sinc support. No ear gain, polarity inversion or tail crop. Continuous displacement QA checks the same lobe, not a new absolute maximum.\n";
    }
    catch(const std::exception& e){result.prepared.error=e.what();result.prepared.responses.clear();result.renderedPeaks.clear();}
    return result;
}
}
