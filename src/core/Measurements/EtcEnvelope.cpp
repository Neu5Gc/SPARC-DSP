#include "EtcEnvelope.h"
#include <algorithm>
#include <cmath>
#include <complex>
#include <sstream>
#include <limits>
#include <map>
#include <iterator>
namespace acoustic { namespace {
constexpr double pi=3.14159265358979323846;
constexpr int fftSize=4096,hop=256,bins=fftSize/2+1;
using Complex=std::complex<double>;
struct Transform {
 std::vector<int> reverse;std::vector<Complex> twiddle;
 Transform():reverse(fftSize),twiddle(fftSize/2){for(int i=0;i<fftSize;++i){int x=i,y=0;for(int b=fftSize;b>1;b>>=1){y=(y<<1)|(x&1);x>>=1;}reverse[i]=y;}for(int i=0;i<fftSize/2;++i)twiddle[i]=std::polar(1.0,-2*pi*i/fftSize);}
 void run(std::vector<Complex>& a,bool inverse=false)const{
  for(int i=0;i<fftSize;++i)if(i<reverse[i])std::swap(a[i],a[reverse[i]]);
  for(int size=2;size<=fftSize;size*=2)for(int base=0;base<fftSize;base+=size)for(int i=0;i<size/2;++i){auto w=twiddle[i*(fftSize/size)];if(inverse)w=std::conj(w);const auto x=a[base+i],y=a[base+i+size/2]*w;a[base+i]=x+y;a[base+i+size/2]=x-y;}
  if(inverse)for(auto& x:a)x/=fftSize;
 }
};
double analyticTargetDb(double frequency, double timeMs, const EtcSettings& settings)
{
    const double t60 = std::clamp(90.0 * std::pow(std::max(20.0, frequency) / 250.0, -.35), 18.0, 210.0);
    return std::clamp(-60 * std::max(0.0, timeMs - settings.protectMs) / t60, -150.0, 0.0);
}
struct Envelope
{
    std::map<double, std::vector<EtcKnot>> bands;

    static double atTime(const std::vector<EtcKnot>& curve, double time)
    {
        if(time <= curve.front().timeMs) return curve.front().levelDb;
        if(time >= curve.back().timeMs) return curve.back().levelDb;
        const auto b = std::upper_bound(curve.begin(), curve.end(), time,
            [](double t, const EtcKnot& k){ return t < k.timeMs; });
        const auto& a = *std::prev(b);
        return a.levelDb + (b->levelDb - a.levelDb) * (time - a.timeMs) / (b->timeMs - a.timeMs);
    }

    double db(double hz, double time, const EtcSettings& settings) const
    {
        if(bands.empty()) return analyticTargetDb(hz, time, settings);
        const auto hi = bands.lower_bound(hz);
        if(hi == bands.begin()) return atTime(hi->second, time);
        const auto lo = std::prev(hi);
        if(hi == bands.end()) return atTime(lo->second, time);
        const double mix = std::log(hz / lo->first) / std::log(hi->first / lo->first);
        return (1 - mix) * atTime(lo->second, time) + mix * atTime(hi->second, time);
    }
};

double energy(const std::vector<std::vector<float>>& c,int start){double sum=0;for(const auto& x:c)for(size_t n=(size_t)std::max(0,start);n<x.size();++n)sum+=(double)x[n]*x[n];return sum;}
double ratioDb(double a,double b){return 10*std::log10(std::max(a,1e-30)/std::max(b,1e-30));}
}
EtcResult matchEtcEnvelope(const std::vector<std::vector<float>>& channels,double rate,int direct,const EtcSettings& s,const std::function<bool()>& cancel){
 EtcResult result;const auto fail=[&](const std::string& e){result.error=e;result.channels.clear();return result;};
 const auto stopped=[&]{if(cancel&&cancel()){result.cancelled=true;result.channels.clear();return true;}return false;};
 if(stopped())return result;
 if(channels.empty()||channels.size()>2||channels.front().size()<64||channels.front().size()>524288||!std::isfinite(rate)||rate<8000||rate>192000)return fail("ETC requires one or two linked finite impulse channels, 64..524288 samples, 8..192 kHz.");
 const auto count=channels.front().size();
 for(const auto& channel:channels){if(channel.size()!=count)return fail("ETC linked channels must have equal lengths.");for(float x:channel)if(!std::isfinite(x))return fail("ETC input contains non-finite samples.");}
 if(direct<0||direct>=(int)count||!std::isfinite(s.strength)||s.strength<0||s.strength>1||!std::isfinite(s.protectMs)||s.protectMs<1||s.protectMs>80||!std::isfinite(s.transitionMs)||s.transitionMs<1||s.transitionMs>100||!std::isfinite(s.maximumCutDb)||s.maximumCutDb<0||s.maximumCutDb>60)return fail("Invalid ETC strength, protection, transition or attenuation.");
 if(!std::isfinite(s.targetMinimumHz)||!std::isfinite(s.targetMaximumHz)||s.targetMinimumHz<0||s.targetMaximumHz<0||s.targetMinimumHz>=rate/2||(s.targetMaximumHz>0&&(s.targetMaximumHz<=s.targetMinimumHz||s.targetMaximumHz>rate/2)))return fail("Invalid ETC processing band.");
 Envelope target;
 if(s.target.size() > 4096) return fail("ETC target exceeds 4096 points.");
 for(const auto& k : s.target){
    if(!std::isfinite(k.frequencyHz) || k.frequencyHz < 20 || k.frequencyHz > rate/2
        || !std::isfinite(k.timeMs) || k.timeMs < 0 || k.timeMs > 10000
        || !std::isfinite(k.levelDb) || k.levelDb < -180 || k.levelDb > 0)
        return fail("Invalid ETC target frequency, time or relative level.");
    target.bands[k.frequencyHz].push_back(k);
 }
 for(auto& entry : target.bands){
    auto& curve = entry.second;
    std::sort(curve.begin(), curve.end(), [](const auto& a, const auto& b){ return a.timeMs < b.timeMs; });
    if(curve.size() < 2 || curve.front().timeMs != 0)
        return fail("Each ETC frequency needs at least two samples starting at 0 ms.");
    for(size_t i = 1; i < curve.size(); ++i)
        if(curve[i].timeMs == curve[i-1].timeMs) return fail("Duplicate ETC time.");
 }
 result.channels=channels;result.protectedSamples=std::min((int)count,direct+(int)std::ceil(rate*s.protectMs/1000)+1);
 const int frames=((int)count+fftSize-1)/hop+1;const int first=-fftSize+hop;
 Transform fft;std::vector<double> window(fftSize);for(int n=0;n<fftSize;++n)window[n]=.5-.5*std::cos(2*pi*n/fftSize);
 std::vector<Complex> work(fftSize);std::vector<double> reference(bins,0),powers((size_t)frames*bins,0);
 const auto spectrum=[&](const std::vector<float>& input,int start,bool directOnly){
  for(int n=0;n<fftSize;++n){int pos=start+n;bool keep=pos>=0&&pos<(int)count;if(directOnly)keep=keep&&pos>=direct-(int)(.012*rate)&&pos<result.protectedSamples;work[n]=keep?(double)input[(size_t)pos]*window[n]:0.;}fft.run(work);
 };
 for(const auto& channel:channels){spectrum(channel,direct-fftSize/2,true);for(int k=0;k<bins;++k)reference[k]+=std::norm(work[k])/channels.size();}
 const auto analyse=[&](const std::vector<std::vector<float>>& input,std::vector<double>& out){
  std::fill(out.begin(),out.end(),0.);for(int frame=0;frame<frames;++frame){if(stopped())return false;for(const auto& channel:input){spectrum(channel,first+frame*hop,false);for(int k=0;k<bins;++k)out[(size_t)frame*bins+k]+=std::norm(work[k])/input.size();}}return true;
 };
 if(!analyse(channels,powers))return result;
 std::vector<double> frequencies;for(double f:{63.,125.,250.,500.,1000.,2000.,4000.,8000.,16000.})if(f<rate/2)frequencies.push_back(f);
 const auto traces=[&](const std::vector<double>& p,bool after){
  for(size_t band=0;band<frequencies.size();++band){double f=frequencies[band];int lo=std::clamp((int)std::floor(f/std::pow(2.,1./6)*fftSize/rate),1,bins-1),hi=std::clamp((int)std::ceil(f*std::pow(2.,1./6)*fftSize/rate),lo+1,bins);double ref=0;for(int k=lo;k<hi;++k)ref+=reference[k];auto& t=result.traces[band];t.frequencyHz=f;
   for(int frame=0;frame<frames;++frame){double time=(first+frame*hop+fftSize/2-direct)*1000/rate;if(time<0||time>(count-direct)*1000/rate)continue;double sum=0;for(int k=lo;k<hi;++k)sum+=p[(size_t)frame*bins+k];double db=std::clamp(ratioDb(sum,ref),-180.,60.);if(after)t.afterDb.push_back(db);else{t.timeMs.push_back(time);t.beforeDb.push_back(db);t.targetDb.push_back(target.db(f,time,s));}}
  }
 };
 result.traces.resize(frequencies.size());traces(powers,false);
 if(!s.enabled||s.strength==0||(s.limitAttenuation&&s.maximumCutDb==0)||result.protectedSamples>=(int)count){for(auto& t:result.traces)t.afterDb=t.beforeDb;result.report="ETC unchanged (disabled, zero strength/cut, or complete protected support).";return result;}
 // Frequency-smoothed linked-ear energy, then three-frame temporal smoothing.
 // Gains are amplitude sqrt(target/observed), never greater than unity.
 std::vector<double> referencePrefix(bins+1,0),prefix(bins+1),smoothed(powers.size());
 for(int k=0;k<bins;++k)referencePrefix[k+1]=referencePrefix[k]+reference[k];
 for(int frame=0;frame<frames;++frame){prefix[0]=0;for(int k=0;k<bins;++k)prefix[k+1]=prefix[k]+powers[(size_t)frame*bins+k];for(int k=0;k<bins;++k){int lo=std::max(0,(int)std::floor(k/std::pow(2.,1./12))),hi=std::min(bins,std::max(lo+1,(int)std::ceil(k*std::pow(2.,1./12))+1));smoothed[(size_t)frame*bins+k]=(prefix[hi]-prefix[lo])/(hi-lo);}}
 for(int frame=0;frame<frames;++frame){if(stopped())return result;const double time=(first+frame*hop+fftSize/2-direct)*1000/rate;for(int k=0;k<bins;++k){double observed=0;int points=0;for(int q=std::max(0,frame-1);q<=std::min(frames-1,frame+1);++q){observed+=smoothed[(size_t)q*bins+k];++points;}observed/=points;
   const int lo=std::max(0,(int)std::floor(k/std::pow(2.,1./12))),hi=std::min(bins,std::max(lo+1,(int)std::ceil(k*std::pow(2.,1./12))+1));const double ref=(referencePrefix[hi]-referencePrefix[lo])/(hi-lo);
   const double frequency=k*rate/fftSize;
   double bandWeight=1;
   if(s.targetMinimumHz>0)bandWeight*=std::clamp(6*std::log2(std::max(frequency,1e-30)/s.targetMinimumHz),0.,1.);
   if(s.targetMaximumHz>0)bandWeight*=std::clamp(6*std::log2(s.targetMaximumHz/std::max(frequency,1e-30)),0.,1.);
   double cut=0;if(time>s.protectMs&&observed>1e-30&&bandWeight>0){
       const double excess=std::max(0.,ratioDb(observed,ref)-target.db(std::max(20.,k*rate/fftSize),time,s));
       cut=(s.limitAttenuation?std::min(excess,s.maximumCutDb):excess)*s.strength*bandWeight;
   }
   result.maximumAppliedCutDb=std::max(result.maximumAppliedCutDb,cut);powers[(size_t)frame*bins+k]=std::pow(10.,-cut/20);
  }}
 std::vector<double> weights(count,0);for(int frame=0;frame<frames;++frame){const int start=first+frame*hop;for(int n=0;n<fftSize;++n)if(start+n>=0&&start+n<(int)count)weights[(size_t)(start+n)]+=window[n]*window[n];}
 for(size_t c=0;c<channels.size();++c){std::vector<double> sum(count,0);for(int frame=0;frame<frames;++frame){if(stopped())return result;const int start=first+frame*hop;spectrum(channels[c],start,false);for(int k=0;k<bins;++k)work[k]*=powers[(size_t)frame*bins+k];for(int k=1;k<fftSize/2;++k)work[fftSize-k]=std::conj(work[k]);fft.run(work,true);for(int n=0;n<fftSize;++n)if(start+n>=0&&start+n<(int)count)sum[(size_t)(start+n)]+=work[n].real()*window[n];}
  for(size_t n=(size_t)result.protectedSamples;n<count;++n){const double phase=std::clamp((n-result.protectedSamples)*1000/(rate*s.transitionMs),0.,1.);const double blend=.5-.5*std::cos(pi*phase);const double value=(1-blend)*channels[c][n]+blend*sum[n]/std::max(weights[n],1e-15);if(!std::isfinite(value)||std::abs(value)>std::numeric_limits<float>::max())return fail("ETC reconstruction is not finite.");result.channels[c][n]=(float)value;}
 }
 const double before=energy(channels,0),after=energy(result.channels,0),lateBefore=energy(channels,result.protectedSamples),lateAfter=energy(result.channels,result.protectedSamples);
 if(after>before*(1+1e-5)+1e-20||lateAfter>lateBefore*(1+1e-5)+1e-20){result.channels=channels;result.maximumAppliedCutDb=0;for(auto& t:result.traces)t.afterDb=t.beforeDb;result.report="ETC candidate rejected: overlap-add increased total or late energy; original retained without gain normalization.";return result;}
 result.energyChangeDb=ratioDb(after,before);result.lateEnergyChangeDb=ratioDb(lateAfter,lateBefore);result.applied=result.maximumAppliedCutDb>0;
 if(!analyse(result.channels,powers))return result;traces(powers,true);
 std::ostringstream report;report<<"Linked-ear frequency-dependent ETC match; STFT4096/hop256; protected through sample "<<result.protectedSamples-1<<"; max mask cut "<<result.maximumAppliedCutDb<<" dB; attenuation limit "<<(s.limitAttenuation?"ON":"OFF (target following)")<<"; late energy "<<result.lateEnergyChangeDb<<" dB. "<<(s.target.empty() ? "Analytic anechoic-like target." : "Supplied frequency/time target.")<<" Early support restored exactly; no reflection synthesis or output gain normalization. Target is a goal, not a guarantee of anechoic reconstruction.";result.report=report.str();return result;
}

MeasuredEtcTarget measureEtcTarget(const std::vector<std::vector<float>>& channels,
 double rate,int direct,double protectMs,double minimumHz,double maximumHz,double floorDb,
 const std::function<bool()>& cancel)
{
 MeasuredEtcTarget result;
 const auto fail=[&](const char* message){result.target.clear();result.error=message;return result;};
 const auto stopped=[&]{if(cancel&&cancel()){result.cancelled=true;result.target.clear();return true;}return false;};
 if(stopped())return result;
 if(channels.empty()||channels.size()>2||channels.front().size()<64||channels.front().size()>262144
    ||!std::isfinite(rate)||rate<8000||rate>192000)return fail("Measured ETC requires one or two finite impulse channels, 64..262144 samples.");
 const int count=(int)channels.front().size();
 if(direct<0||direct>=count||!std::isfinite(protectMs)||protectMs<1||protectMs>80
    ||!std::isfinite(minimumHz)||!std::isfinite(maximumHz)||minimumHz<20||maximumHz<=minimumHz||maximumHz>rate/2
    ||!std::isfinite(floorDb)||floorDb<-120||floorDb>=0||(count-direct)*1000/rate>10000)
    return fail("Invalid measured ETC direct peak, protection, processing band, target floor or support.");
 for(const auto& channel:channels){if((int)channel.size()!=count)return fail("Measured ETC channels must have equal support.");for(float x:channel)if(!std::isfinite(x))return fail("Measured ETC contains nonfinite samples.");}
 std::vector<double> frequencies;
 for(double f=minimumHz;f<maximumHz*.999;f*=std::pow(2.,1./3))frequencies.push_back(f);
 frequencies.push_back(maximumHz);
 if(frequencies.size()>64)return fail("Measured ETC band count exceeds capacity.");
 const int frames=(count+fftSize-1)/hop+1,first=-fftSize+hop;
 const int protectedEnd=std::min(count,direct+(int)std::ceil(rate*protectMs/1000)+1);
 Transform fft;std::vector<double> window(fftSize),reference(bins,0),power((size_t)frames*bins,0);
 for(int n=0;n<fftSize;++n)window[n]=.5-.5*std::cos(2*pi*n/fftSize);
 std::vector<Complex> work(fftSize);
 const auto spectrum=[&](const std::vector<float>& input,int start,bool referenceOnly){
   for(int n=0;n<fftSize;++n){const int position=start+n;bool keep=position>=0&&position<count;
     if(referenceOnly)keep=keep&&position>=direct-(int)(.012*rate)&&position<protectedEnd;
     work[n]=keep?(double)input[(size_t)position]*window[n]:0.;}
   fft.run(work);
 };
 for(const auto& channel:channels){spectrum(channel,direct-fftSize/2,true);for(int k=0;k<bins;++k)reference[k]+=std::norm(work[k])/channels.size();}
 for(int frame=0;frame<frames;++frame){if(stopped())return result;for(const auto& channel:channels){spectrum(channel,first+frame*hop,false);for(int k=0;k<bins;++k)power[(size_t)frame*bins+k]+=std::norm(work[k])/channels.size();}}
 std::vector<double> referencePrefix(bins+1,0),prefix((size_t)frames*(bins+1),0);
 for(int k=0;k<bins;++k)referencePrefix[k+1]=referencePrefix[k]+reference[k];
 for(int frame=0;frame<frames;++frame){if(stopped())return result;auto* row=prefix.data()+(size_t)frame*(bins+1);for(int k=0;k<bins;++k)row[k+1]=row[k]+power[(size_t)frame*bins+k];}
 const int maximumPoints=(int)(4096/frequencies.size())-2;
 const int stride=std::max(1,(frames+maximumPoints-1)/maximumPoints);
 for(const double frequency:frequencies)
 {
   if(stopped())return result;
   const int k=std::clamp((int)std::llround(frequency*fftSize/rate),1,bins-1);
   const int lo=std::max(0,(int)std::floor(k/std::pow(2.,1./12)));
   const int hi=std::min(bins,std::max(lo+1,(int)std::ceil(k*std::pow(2.,1./12))+1));
   const double ref=(referencePrefix[hi]-referencePrefix[lo])/(hi-lo);
   if(ref<=1e-25)return fail("Measured ETC direct reference has a silent band.");
   result.target.push_back({frequency,0,0});
   for(int frame=0;frame<frames;frame+=stride)
   {
     const double time=(first+frame*hop+fftSize/2-direct)*1000/rate;
     if(time<=0||time>(count-direct)*1000/rate)continue;
     double observed=0;int points=0;
     for(int q=std::max(0,frame-1);q<=std::min(frames-1,frame+1);++q)
     {const auto* row=prefix.data()+(size_t)q*(bins+1);observed+=(row[hi]-row[lo])/(hi-lo);++points;}
     const double level=time<=protectMs?0:std::clamp(ratioDb(observed/points,ref),floorDb,0.);
     result.target.push_back({frequency,time,level});
   }
   // A bounded goal beyond the recorded support: hold its last measured/floored
   // level. Never invent a measured exponential tail beyond the reference IR.
   const double last=result.target.back().levelDb;
   if(result.target.back().timeMs<10000)result.target.push_back({frequency,10000,last});
 }
 if(result.target.size()>4096)return fail("Measured ETC target exceeds 4096 knots.");
 std::ostringstream report;
 report<<"Measured linked-channel ETC target; Hann4096/hop256, 1/6-octave spectral and three-frame smoothing, "
       <<minimumHz<<".."<<maximumHz<<" Hz processing band (not chamber certification), "<<floorDb
       <<" dB relative-energy target floor; direct peak "<<direct<<" samples, protected "<<protectMs
       <<" ms. Each band is relative to this reference IR's direct energy. Complete IR retained; "
         "no phase/EQ/normalization. Last level held beyond measured support; no invented decay extension.";
 result.report=report.str();return result;
}
}
