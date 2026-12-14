#include "BrirVoicing.h"
#include <algorithm>
#include <cmath>
#include <complex>
#include <limits>
#include <sstream>
#include <stdexcept>
namespace acoustic { namespace {
constexpr double pi=3.14159265358979323846,rate=48000;
constexpr size_t maximumSamples=524288,maximumTotal=16777216;
using Signal=std::vector<float>;using Complex=std::complex<double>;
void require(bool b,const char* message){if(!b)throw std::runtime_error(message);}
void stop(const std::function<bool()>& c){if(c&&c())throw std::runtime_error("BRIR voicing cancelled.");}
bool within(double v,double a,double b){return std::isfinite(v)&&v>=a&&v<=b;}
double db(double a,double b=1){return 10*std::log10(std::max(a,1e-30)/std::max(b,1e-30));}
size_t nextPower(size_t n){size_t v=1;while(v<n)v*=2;return v;}
void fft(std::vector<Complex>& x,bool inverse=false){
 const size_t n=x.size();for(size_t i=1,j=0;i<n;++i){size_t b=n>>1;for(;j&b;b>>=1)j^=b;j^=b;if(i<j)std::swap(x[i],x[j]);}
 for(size_t m=2;m<=n;m*=2){const auto step=std::polar(1.,(inverse?2:-2)*pi/m);for(size_t p=0;p<n;p+=m){Complex w=1;for(size_t k=0;k<m/2;++k){const auto a=x[p+k],b=x[p+k+m/2]*w;x[p+k]=a+b;x[p+k+m/2]=a-b;w*=step;}}}
 if(inverse)for(auto& v:x)v/=double(n);
}
std::vector<Complex> spectrum(const Signal& s,size_t n=0){if(!n)n=nextPower(std::max<size_t>(16384,s.size()));std::vector<Complex>x(n);for(size_t i=0;i<std::min(n,s.size());++i)x[i]=s[i];fft(x);return x;}
double energy(const Signal& s,int begin=0,int end=-1){double e=0;const int n=end<0?(int)s.size():std::min(end,(int)s.size());for(int i=std::max(0,begin);i<n;++i)e+=(double)s[(size_t)i]*s[(size_t)i];return e;}
double median(std::vector<double> x){require(!x.empty(),"Cannot establish common virtual-bass level.");std::sort(x.begin(),x.end());return .5*(x[(x.size()-1)/2]+x[x.size()/2]);}
bool valid(const BrirVoicingInput& x){for(int e=0;e<2;++e){const auto& v=x.ears[(size_t)e];if(v.size()<64||v.size()>maximumSamples||!std::all_of(v.begin(),v.end(),[](float f){return std::isfinite(f);}))return false;if(!x.excluded&&(!within(x.directSamples[(size_t)e],32,double(v.size()-1))||energy(v)<1e-28))return false;}return true;}
double level(const std::vector<BrirVoicingInput>& set,double hz,const std::function<bool()>& cancel){
 std::vector<double> levels;for(const auto& x:set)if(!x.excluded)for(const auto& ear:x.ears){stop(cancel);const auto f=spectrum(ear);std::vector<double> anchors;
  for(int a=0;a<17;++a){double h=hz*std::pow(2.,-.5+a/16.);const int lo=std::max(1,(int)std::floor(h/std::pow(2.,1./12)*f.size()/rate)),hi=std::min((int)f.size()/2,(int)std::ceil(h*std::pow(2.,1./12)*f.size()/rate));double sum=0;for(int k=lo;k<=hi;++k)sum+=std::norm(f[(size_t)k]);anchors.push_back(db(sum/std::max(1,hi-lo+1)));}levels.push_back(median(anchors));}
 const double v=median(levels);require(within(v,-180,120),"Unusable common virtual-bass reference.");return v;
}
struct Biquad{double b0=0,b1=0,b2=0,a1=0,a2=0,z1=0,z2=0;double tick(double x){const double y=b0*x+z1;z1=b1*x-a1*y+z2;z2=b2*x-a2*y;return y;}};
Signal filtered(const Signal& in,double hz,bool high,size_t count=0){
 if(!count)count=in.size();const double w=2*pi*hz/rate,c=std::cos(w),a=std::sin(w)/std::sqrt(2.),d=1+a;
 Biquad b;b.b0=(high?1+c:1-c)/2/d;b.b1=(high?-(1+c):1-c)/d;b.b2=b.b0;b.a1=-2*c/d;b.a2=(1-a)/d;auto q=b;Signal out(count);
 for(size_t n=0;n<count;++n)out[n]=(float)q.tick(b.tick(n<in.size()?in[n]:0.));return out;
}
// Windowed sinc has at most 16 samples of interpolation support, no block delay.
void addShifted(Signal& out,const Signal& signal,double shift,double gain=1){
 const int base=(int)std::floor(shift);const double fraction=shift-base;std::array<double,33> kernel{};double sum=0;
 for(int k=-16;k<=16;++k){double t=k-fraction;double sinc=std::abs(t)<1e-12?1:std::sin(pi*t)/(pi*t);double win=.42+.5*std::cos(pi*t/17)+.08*std::cos(2*pi*t/17);kernel[(size_t)(k+16)]=sinc*win;sum+=sinc*win;}
 for(int k=-16;k<=16;++k){double g=gain*kernel[(size_t)(k+16)]/sum;if(std::abs(g)<1e-15)continue;for(size_t n=0;n<signal.size();++n){const auto p=(long long)base+k+(long long)n;if(p>=0&&p<(long long)out.size())out[(size_t)p]+=(float)(g*signal[n]);}}
}
struct Direct {Signal original,minimum;int start=0,minimumPeak=0;double errorDb=0;bool accepted=false;};
Direct directPart(const Signal& s,double arrival,double ms){
 Direct d;d.start=std::max(0,(int)std::floor(arrival)-32);const int length=std::min((int)s.size()-d.start,(int)std::ceil(arrival+ms*48)-d.start+1);d.original.resize((size_t)length);
 for(int i=0;i<length;++i){const double t=(d.start+i-arrival)/(ms*48);const double win=t<=.65?1:t>=1?0:.5+.5*std::cos(pi*(t-.65)/.35);d.original[(size_t)i]=(float)(s[(size_t)(d.start+i)]*win);}
 constexpr size_t n=8192;auto target=spectrum(d.original,n);double maximum=0;for(auto v:target)maximum=std::max(maximum,std::abs(v));if(maximum<1e-15)return d;
 std::vector<Complex> c(n);for(size_t k=0;k<n;++k)c[k]=std::log(std::max(std::abs(target[k]),maximum*1e-6));fft(c,true);
 for(size_t k=1;k<n/2;++k)c[k]*=2;for(size_t k=n/2+1;k<n;++k)c[k]=0;fft(c);for(auto& v:c)v=std::exp(v);fft(c,true);
 d.minimum.resize((size_t)length);for(int i=0;i<length;++i){const double t=double(i)/std::max(1,length-1);const double win=t<.9?1:.5+.5*std::cos(pi*(t-.9)/.1);d.minimum[(size_t)i]=(float)(c[(size_t)i].real()*win);}
 // Canonical minimum phase has positive DC. A dominant negative IR sample is
 // not evidence of inverted LF polarity; retaining that sign can cancel delta bass.
 d.minimumPeak=(int)std::distance(d.minimum.begin(),std::max_element(d.minimum.begin(),d.minimum.end(),[](float a,float b){return std::abs(a)<std::abs(b);}));
 auto actual=spectrum(d.minimum,n);double error=0;int count=0;
 for(int k=4;k<(int)(20000*n/rate);++k)if(std::abs(target[(size_t)k])>maximum*.001){double delta=20*std::log10(std::max(std::abs(actual[(size_t)k]),1e-30)/std::abs(target[(size_t)k]));error+=delta*delta;++count;}
 d.errorDb=std::sqrt(error/std::max(1,count));d.accepted=d.minimumPeak<=16&&d.errorDb<=.5;return d;
}
Signal tail(const Signal& s,double direct,double window,double decay){
 Signal out=s;for(size_t i=0;i<out.size();++i){double t=(i-direct)/48.;const double rise=std::clamp((t-window)/5.,0.,1.);double g=.5-.5*std::cos(pi*rise);g*=std::pow(10.,-3*std::max(0.,t-80)/decay);out[i]=(float)(out[i]*g);}return out;
}
double iacc(const std::array<Signal,2>& ears,double direct){
 const int start=std::max(0,(int)std::ceil(direct)+3840),end=std::min({(int)ears[0].size(),(int)ears[1].size(),start+9600});if(end-start<64)return 0;
 double maximum=0;for(int lag=-48;lag<=48;++lag){double a=0,b=0,c=0;for(int n=start;n<end;++n){int m=n+lag;if(m<0||m>=(int)ears[1].size())continue;double x=ears[0][(size_t)n],y=ears[1][(size_t)m];a+=x*x;b+=y*y;c+=x*y;}if(a*b>1e-40)maximum=std::max(maximum,std::abs(c)/std::sqrt(a*b));}return std::clamp(maximum,0.,1.);
}
}
bool validBrirVoicingSettings(const BrirVoicingSettings& s,std::string& error){
 if(s.mode<0||s.mode>3||!within(s.bassHz,40,250)||!within(s.directWindowMs,1,10)||!within(s.bassGainDb,-12,12)||!within(s.ambienceGainDb,-24,6)||!within(s.decayMs,100,2000)){error="Invalid BRIR voicing profile, bass crossover, direct window, gains or decay.";return false;}error.clear();return true;
}
static BrirVoicingResult voiceImpl(const std::vector<BrirVoicingInput>& input,const BrirVoicingSettings& s,const BrirVoicingInput* donor,const std::function<bool()>& cancel){
 BrirVoicingResult result;try{
  if(!validBrirVoicingSettings(s,result.error))throw std::runtime_error(result.error);require(!input.empty()&&input.size()<=128,"BRIR voicing requires 1..128 channels.");size_t total=0;
  for(const auto& x:input){stop(cancel);require(valid(x),"BRIR voicing requires finite 48k aligned stereo IRs and credible direct references.");total+=x.ears[0].size()+x.ears[1].size();}require(total<=maximumTotal,"BRIR voicing input exceeds memory budget.");
  result.responses=input;result.qa.resize(input.size());if(s.mode==0){result.report="Original BRIR voicing retained exactly.";return result;}
  result.commonLevelDb=level(input,s.bassHz,cancel)+s.bassGainDb;
  double donorGain = 1;
  if(s.mode == 3){
   require(donor && !donor->excluded && valid(*donor),
           "Donor mode requires a valid stereo BRIR with direct arrivals.");
   donorGain = std::pow(10., (result.commonLevelDb - s.bassGainDb - level({*donor}, s.bassHz, cancel)) / 20);
   require(within(donorGain, .001, 1000), "Donor level matching exceeds +/-60 dB.");
  }
  size_t outputTotal=0;for(size_t index=0;index<input.size();++index){stop(cancel);const auto& x=input[index];auto& out=result.responses[index];auto& q=result.qa[index];if(x.excluded){outputTotal+=x.ears[0].size()+x.ears[1].size();require(outputTotal<=maximumTotal,"Voiced BRIR set exceeds output memory budget.");q.report="Untimed/LFE channel retained.";continue;}
   const auto l=directPart(x.ears[0],x.directSamples[0],s.directWindowMs),r=directPart(x.ears[1],x.directSamples[1],s.directWindowMs);const std::array<Direct,2> dirs{l,r};q.phaseApplied=s.directMinimumPhase&&l.accepted&&r.accepted;q.directMagnitudeErrorDb=std::max(l.errorDb,r.errorDb);q.bassItdSamples=x.directSamples[1]-x.directSamples[0];
   size_t count=std::max(x.ears[0].size(),x.ears[1].size());
   if(donor){
    for(size_t ear = 0; ear < 2; ++ear){
     const double end = donor->ears[ear].size() - donor->directSamples[ear] + x.directSamples[ear];
     count = std::max(count, static_cast<size_t>(std::ceil(end)) + 32);
    }
   }
   count+=(size_t)std::ceil(8*rate/s.bassHz);require(count<=maximumSamples,"Voiced BRIR exceeds maximum impulse length.");outputTotal+=count*2;require(outputTotal<=maximumTotal,"Voiced BRIR set exceeds output memory budget.");
   std::array<Signal,2> lowBefore,lowAfter;double beforePre=0,afterPre=0,beforeTotal=0,afterTotal=0,beforeLate=0,afterLate=0;
   for(size_t e=0;e<2;++e){stop(cancel);auto corrected=x.ears[e];corrected.resize(count);const auto& d=dirs[e];
    if(q.phaseApplied){for(size_t n=0;n<d.original.size();++n)corrected[(size_t)d.start+n]-=d.original[n];addShifted(corrected,d.minimum,x.directSamples[e]-d.minimumPeak);}
    auto high=filtered(corrected,s.bassHz,true,count);Signal bass(count);addShifted(bass,Signal{1},x.directSamples[e],std::pow(10.,result.commonLevelDb/20));
    if(s.mode==2){auto ambience=tail(x.ears[e],x.directSamples[e],s.directWindowMs,s.decayMs);for(size_t n=0;n<ambience.size();++n)bass[n]+=(float)(ambience[n]*std::pow(10.,s.ambienceGainDb/20));}
    if(donor){
     const auto ambience = tail(donor->ears[e], donor->directSamples[e], s.directWindowMs, s.decayMs);
     addShifted(bass, ambience, x.directSamples[e] - donor->directSamples[e],
                donorGain * std::pow(10., s.ambienceGainDb / 20));
    }
    auto low=filtered(bass,s.bassHz,false,count);out.ears[e].resize(count);for(size_t n=0;n<count;++n){const double value=(double)high[n]+low[n];require(std::isfinite(value)&&std::abs(value)<1e12,"BRIR voicing produced non-finite or excessive coefficients.");out.ears[e][n]=(float)value;}
    // No global trim/normalization. Before/after energy ratios are reported.
    beforePre+=energy(x.ears[e],0,(int)std::floor(x.directSamples[e])-32);afterPre+=energy(out.ears[e],0,(int)std::floor(x.directSamples[e])-32);beforeTotal+=energy(x.ears[e]);afterTotal+=energy(out.ears[e]);
    lowBefore[e]=filtered(x.ears[e],s.bassHz,false,count);lowAfter[e]=filtered(out.ears[e],s.bassHz,false,count);beforeLate+=energy(lowBefore[e],(int)x.directSamples[e]+3840);afterLate+=energy(lowAfter[e],(int)x.directSamples[e]+3840);
   }
   q.preEnergyBeforeDb=db(beforePre,beforeTotal);q.preEnergyAfterDb=db(afterPre,afterTotal);q.lateEnergyChangeDb=db(afterLate,beforeLate);const double peak=std::max(x.directSamples[0],x.directSamples[1]);q.lateIaccBefore=iacc(lowBefore,peak);q.lateIaccAfter=iacc(lowAfter,peak);
   std::ostringstream report;report<<x.id<<": virtual bass ITD target "<<q.bassItdSamples/rate*1000<<" ms; common direct bass "<<result.commonLevelDb<<" dB; direct phase "<<(q.phaseApplied?"minimum-phase approximation":s.directMinimumPhase?"original retained (magnitude/support acceptance failed)":"retained")<<"; direct candidate magnitude RMS "<<q.directMagnitudeErrorDb<<" dB; pre-energy fraction "<<q.preEnergyBeforeDb<<" -> "<<q.preEnergyAfterDb<<" dB; late low-band energy "<<q.lateEnergyChangeDb<<" dB; late low-band IACC "<<q.lateIaccBefore<<" -> "<<q.lateIaccAfter<<".";q.report=report.str();
  }
  std::ostringstream report;report<<"BRIR voicing profile "<<s.mode<<": causal LR4 bass split "<<s.bassHz<<" Hz; zero added bulk FIR delay (frequency-dependent crossover group delay remains). One common delta-bass level "<<result.commonLevelDb<<" dB; per-direction aligned ITD retained in bass source. Direct-only canonical minimum-phase (positive-DC, excess polarity removed) window "<<s.directWindowMs<<" ms; measured torso/pinna magnitude retained approximately; later mid/high reflections are not independently phase-altered. No anatomical body simulation. "<<(s.mode==1?"Tight virtual bass.":s.mode==2?"Original measured stereo late bass retained with decay envelope.":"Donor measured stereo late bass; one shared donor scale, no ear-by-ear normalisation.")<<" Envelopment is a listening choice, not inferred from IACC alone.";result.report=report.str();
 }catch(const std::exception& e){result.error=e.what();result.cancelled=cancel&&cancel();result.responses.clear();result.qa.clear();}return result;
}

BrirVoicingResult voiceBrirSet(const std::vector<BrirVoicingInput>& input,
    const BrirVoicingSettings& settings, const std::function<bool()>& cancel)
{
    return voiceImpl(input, settings, nullptr, cancel);
}

BrirVoicingResult voiceBrirSetWithDonor(const std::vector<BrirVoicingInput>& input,
    const BrirVoicingSettings& settings, const BrirVoicingInput& donor,
    const std::function<bool()>& cancel)
{
    if(settings.mode != 3){
        BrirVoicingResult result;
        result.error = "Select mode 3 to use a donor BRIR.";
        return result;
    }
    return voiceImpl(input, settings, &donor, cancel);
}
}
