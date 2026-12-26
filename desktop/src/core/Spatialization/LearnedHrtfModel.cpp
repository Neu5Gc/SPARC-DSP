#include "LearnedHrtfModel.h"
#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <numeric>
#include <stdexcept>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <bcrypt.h>
#elif defined(__APPLE__)
#include <CommonCrypto/CommonDigest.h>
#else
#include <juce_cryptography/juce_cryptography.h>
#endif

namespace xtc::spatial { namespace {
using Z=std::complex<double>;using V=std::vector<double>;constexpr double pi=3.14159265358979323846;constexpr int N=2048,K=1025;
void need(bool b,const char* s){if(!b)throw std::runtime_error(s);}
std::array<unsigned char,32> hash(const unsigned char* p,std::size_t n){
#ifdef _WIN32
BCRYPT_ALG_HANDLE a{};need(BCryptOpenAlgorithmProvider(&a,BCRYPT_SHA256_ALGORITHM,nullptr,0)>=0,"SHA256 provider failed");std::array<unsigned char,32> h{};auto status=BCryptHash(a,nullptr,0,const_cast<PUCHAR>(p),(ULONG)n,h.data(),32);BCryptCloseAlgorithmProvider(a,0);need(status>=0,"SHA256 failed");return h;
#elif defined(__APPLE__)
std::array<unsigned char,32> h{};CC_SHA256(p,(CC_LONG)n,h.data());return h;
#else
const auto raw=juce::SHA256(p,n).getRawData();need(raw.getSize()==32,"SHA256 failed");std::array<unsigned char,32> h{};std::memcpy(h.data(),raw.getData(),32);return h;
#endif
}
std::string hex(const std::array<unsigned char,32>& h){const char* d="0123456789abcdef";std::string s;for(auto v:h){s+=d[v>>4];s+=d[v&15];}return s;}
// Double-precision scalar variant of the repository PreparedWorkerFft radix-2
// path. Prepared bit reversal/twiddles, identical forward and 1/N inverse signs.
// This keeps the reference's double cepstrum/low-band peak numerics; no FFT is
// created on a callback, and no algorithm/measurement policy is inferred here.
struct Fft {
 int n;std::vector<unsigned> rev;std::vector<Z> tw;
 explicit Fft(int size):n(size),rev(size),tw(size/2){need(size>=2&&(size&(size-1))==0,"Invalid FFT");int bits=0;for(int t=n;t>1;t>>=1)++bits;for(unsigned i=0;i<(unsigned)n;++i){unsigned a=i,r=0;for(int b=0;b<bits;++b){r=r*2+(a&1);a>>=1;}rev[i]=r;}for(int k=0;k<n/2;++k)tw[k]=std::polar(1.,-2*pi*k/n);}
 std::vector<Z> run(const std::vector<Z>& input,bool inverse=false)const{need(input.size()==(size_t)n,"FFT dimension mismatch");std::vector<Z> out(n);for(int i=0;i<n;++i)out[rev[i]]=input[i];for(int width=2;width<=n;width*=2){int half=width/2;for(int first=0;first<n;first+=width)for(int j=0;j<half;++j){Z w=tw[(size_t)j*n/width];if(inverse)w=std::conj(w);const Z a=out[first+j],b=out[first+half+j]*w;out[first+j]=a+b;out[first+half+j]=a-b;}}if(inverse)for(auto& z:out)z/=n;return out;}
 std::vector<Z> real(const double* p,int length)const{std::vector<Z> in(n);for(int i=0;i<length&&i<n;++i)in[i]=p[i];auto out=run(in);out.resize(n/2+1);return out;}
 V inverse(const std::vector<Z>& half)const{need(half.size()==(size_t)n/2+1,"IFFT dimension mismatch");std::vector<Z> in(n);for(int k=0;k<=n/2;++k)in[k]=half[k];in[0].imag(0);in[n/2].imag(0);for(int k=1;k<n/2;++k)in[n-k]=std::conj(in[k]);auto out=run(in,true);V h(n);for(int i=0;i<n;++i)h[i]=out[i].real();return h;}
};
double interpolate(const V& a,double at){at=std::clamp(at,0.,(double)a.size()-1);int lo=(int)std::floor(at);int hi=std::min(lo+1,(int)a.size()-1);return a[lo]+(a[hi]-a[lo])*(at-lo);}
struct Block {std::vector<std::uint32_t> dims;V values;};
struct Cursor {const std::vector<unsigned char>& b;size_t pos=0,end=0;void bytes(void* dst,size_t n){need(n<=end-pos,"Truncated artifact");std::memcpy(dst,b.data()+pos,n);pos+=n;}template<class T>T get(){T t;bytes(&t,sizeof t);return t;}std::string text(size_t n){need(n<=end-pos,"Truncated text");std::string s((const char*)b.data()+pos,n);pos+=n;return s;}};
}

struct LearnedHrtfModel::Data {
 Metadata meta;int m=0,n=0,policy=0;double alpha=0,amount=0,meanAdv=0,spreadAdv=0;std::map<std::string,Block> blocks;std::vector<unsigned char> original,rawContainer;
 std::map<int,std::shared_ptr<Fft>> plans;std::vector<Z> residualFft;V denseResidual,anchorLog;
 const V& a(const std::string& key)const{auto p=blocks.find(key);need(p!=blocks.end(),"Missing model tensor");return p->second.values;}
 void shape(const std::string& key,std::initializer_list<std::uint32_t> dims)const{auto p=blocks.find(key);need(p!=blocks.end()&&p->second.dims==std::vector<std::uint32_t>(dims),"Invalid tensor shape");}
 const Fft& fft(int size)const{return *plans.at(size);}
 void weights(const std::array<double,3>& q,V& w,V& local,double& gap,int& anchor)const{
  w.resize(m);local.resize(m);double s=0,t=0,best=-1;anchor=-1;
  for(int i=0;i<m;++i){double dot=0,dist=0;for(int j=0;j<3;++j){dot+=q[j]*a("v")[i*3+j];dist+=std::pow(q[j]-a("v")[i*3+j],2);}dot=std::clamp(dot,-1.,1.);best=std::max(best,dot);double d=1e-5+1-dot;w[i]=1/(d*d);local[i]=1/d;s+=w[i];t+=local[i];if(std::sqrt(dist)<1e-10)anchor=i;}
  for(int i=0;i<m;++i){w[i]/=s;local[i]/=t;double dot=0;for(int j=0;j<3;++j)dot+=q[j]*a("v")[i*3+j];if(dot>1-1e-12){std::fill(w.begin(),w.end(),0);std::fill(local.begin(),local.end(),0);w[i]=local[i]=1;break;}}
  gap=std::acos(std::clamp(best,-1.,1.))*180/pi;
 }
 double prior(const std::array<double,3>& q)const{return interpolate(a("offsets"),(1-q[1])*32)-interpolate(a("offsets"),(1+q[1])*32);}
 V base(const std::array<double,3>& q,const V& w,const V& local)const{
  double mixing=alpha;if(policy==2){double adv=0;for(int i=0;i<m;++i)adv+=local[i]*a("advantage")[i];mixing=std::clamp(alpha+.25*(adv-meanAdv)/std::max(1.,spreadAdv),0.,1.);}V basis(25),lm(2*K);
  for(int i=0;i<25;++i)basis[i]=std::pow(q[0],(int)a("powers")[3*i])*std::pow(q[1],(int)a("powers")[3*i+1])*std::pow(q[2],(int)a("powers")[3*i+2]);
  for(int f=0;f<2*K;++f){double fields[2]{};for(int c=0;c<2;++c){for(int j=0;j<25;++j)fields[c]+=basis[j]*a("poly")[(c*25+j)*2*K+f];for(int i=0;i<m;++i)fields[c]+=w[i]*a("residual")[(c*m+i)*2*K+f];}lm[f]=(1-mixing)*fields[0]+mixing*fields[1];}return lm;
 }
 V linear(const V& x,const std::string& prefix)const{const auto& b=a(prefix+".bias");const auto& weight=a(prefix+".weight");need(weight.size()==b.size()*x.size(),"Neural linear shape mismatch");V y=b;for(size_t i=0;i<y.size();++i)for(size_t j=0;j<x.size();++j)y[i]+=weight[i*x.size()+j]*x[j];return y;}
 V norm(V x,const std::string& prefix,bool relu=true)const{double mean=std::accumulate(x.begin(),x.end(),0.)/x.size(),var=0;for(double z:x)var+=(z-mean)*(z-mean);var=std::sqrt(var/x.size()+1e-5);for(size_t i=0;i<x.size();++i){x[i]=(x[i]-mean)/var*a(prefix+".weight")[i]+a(prefix+".bias")[i];if(relu)x[i]=std::max(0.,x[i]);}return x;}
 V generator(const V& coord,const std::string& prefix)const{return linear(norm(linear(norm(linear(coord,prefix+".0"),prefix+".1"),prefix+".4"),prefix+".5"),prefix+".8");}
 V neural(const std::array<double,3>& q)const{
  V x=a("latent"),coord{q[0]*1.47,q[1]*1.47,q[2]*1.47};
  for(int layer=0;layer<2;++layer){std::string p="Decoder_z."+std::to_string(layer);V w=generator(coord,p+".hyperlinear.weight_layers"),bias=generator(coord,p+".hyperlinear.bias_layers");need(w.size()==x.size()*bias.size(),"Invalid generated neural matrix");V y=bias;for(size_t i=0;i<y.size();++i)for(size_t j=0;j<x.size();++j)y[i]+=w[i*x.size()+j]*x[j];x=layer==0?norm(std::move(y),p+".layers_post.0"):std::move(y);}
  V out(2*K);for(int e=0;e<2;++e){V db(128);for(int k=0;k<128;++k)db[k]=(x[e*128+k]*.5688-.3187)*20-20*std::log10(2./3);for(int k=0;k<K;++k)out[e*K+k]=interpolate(db,(k*48000./N)/125-1);}return out;
 }
 V target(const std::array<double,3>& q,const V& w,const V& local)const{
  V lm=base(q,w,local),nn=neural(q);double confidence=0;for(int i=0;i<m;++i)confidence+=local[i]*a("confidence")[i];
  for(int e=0;e<2;++e){V delta(K);for(int k=0;k<K;++k){double residual=0;for(int i=0;i<m;++i)residual+=w[i]*a("neural_residual")[(i*2+e)*K+k];double hz=k*48000./N,taper=std::min(std::clamp((hz-200)/300,0.,1.),std::clamp((18000-hz)/2000,0.,1.));delta[k]=(nn[e*K+k]+residual-lm[e*K+k])*taper;}double offset=0;for(double index:a("bins"))offset+=delta[(size_t)index];offset/=a("bins").size();for(int k=0;k<K;++k)lm[e*K+k]+=.5*delta[k]+amount*confidence*offset;}
  return lm;
 }
 std::vector<Z> minimumSpectrum(const V& db,int size)const{
  need(db.size()==(size_t)size/2+1,"Minimum spectrum grid mismatch");std::vector<Z> full(size);for(int k=0;k<=size/2;++k)full[k]=db[k]*std::log(10.)/20;for(int k=1;k<size/2;++k)full[size-k]=full[k];auto cep=fft(size).run(full,true);for(int k=1;k<size/2;++k)cep[k]+=std::conj(cep[size-k]);for(int k=size/2+1;k<size;++k)cep[k]=0;auto spec=fft(size).run(cep);spec.resize(size/2+1);for(auto& z:spec)z=std::exp(z);return spec;
 }
 double itd(const std::array<V,2>& h)const{
  auto left=fft(8192).real(h[0].data(),(int)h[0].size()),right=fft(8192).real(h[1].data(),(int)h[1].size());std::vector<Z> cross(65537);for(int k=0;k<(int)left.size();++k){double hz=k*48000./8192;if(hz>=300&&hz<=1500)cross[k]=right[k]*std::conj(left[k]);}auto corr=fft(131072).inverse(cross);int best=-1536;double highest=-1e300;for(int lag=-1536;lag<=1536;++lag){double z=corr[(lag+131072)%131072];if(z>highest){highest=z;best=lag;}}double l=corr[(best-1+131072)%131072],mid=corr[(best+131072)%131072],r=corr[(best+1+131072)%131072],den=l-2*mid+r,adjust=std::abs(den)>1e-30?.5*(l-r)/den:0;return (best+std::clamp(adjust,-.5,.5))/16.;
 }
 V grid(const V& lm,int ear)const{V x(K);std::copy_n(lm.data()+ear*K,K,x.data());V y(n/2+1);for(int k=0;k<=n/2;++k)y[k]=interpolate(x,k*2048./n);return y;}
 std::array<V,2> minimum(const V& lm,double delay)const{
  std::array<std::vector<Z>,2> spectra;for(int e=0;e<2;++e){spectra[e]=minimumSpectrum(grid(lm,e),n);spectra[e].back()=0;}double shift=0;std::array<V,2> out;
  for(int iteration=0;iteration<6;++iteration){for(int e=0;e<2;++e){auto s=spectra[e];double at=512+shift*(e==0?-.5:.5);for(int k=0;k<=n/2;++k)s[k]*=std::polar(1.,-2*pi*k*at/n);out[e]=fft(n).inverse(s);}shift+=delay-itd(out);}return out;
 }
 double delay(const std::array<double,3>& q,const V& w,double gap)const{double residual=0;for(int i=0;i<m;++i){std::array<double,3> v{a("v")[3*i],a("v")[3*i+1],a("v")[3*i+2]};residual+=w[i]*(a("anchor_time")[i]-prior(v));}return prior(q)+std::exp(-std::pow(gap/60,2))*residual;}
 void prepare(){
  for(int size:{2048,n,8192,131072})if(!plans.count(size))plans[size]=std::make_shared<Fft>(size);
  meanAdv=std::accumulate(a("advantage").begin(),a("advantage").end(),0.)/m;for(double v:a("advantage"))spreadAdv+=(v-meanAdv)*(v-meanAdv);spreadAdv=std::sqrt(spreadAdv/m);
  const int bins=n/2+1;residualFft.resize((size_t)m*2*bins);denseResidual.resize((size_t)m*2*bins);anchorLog.resize(m*2*K);
  for(int j=0;j<m;++j){std::array<double,3> q{a("v")[j*3],a("v")[j*3+1],a("v")[j*3+2]};V w,local;double gap;int anchor;weights(q,w,local,gap,anchor);V lm=base(q,w,local);auto min=minimum(lm,a("anchor_time")[j]);
   for(int e=0;e<2;++e){const double* h=a("h").data()+(j*2+e)*N;auto coarse=fft(N).real(h,N),dense=fft(n).real(h,N);V residual(n),logcoarse(K);for(int k=0;k<K;++k)anchorLog[(j*2+e)*K+k]=logcoarse[k]=20*std::log10(std::max(1e-8,std::abs(coarse[k])));for(int i=0;i<n;++i)residual[i]=(i<N?h[i]:0)-min[e][i];auto rs=fft(n).real(residual.data(),n);for(int k=0;k<bins;++k){residualFft[(j*2+e)*bins+k]=rs[k];denseResidual[(j*2+e)*bins+k]=20*std::log10(std::max(1e-8,std::abs(dense[k])))-interpolate(logcoarse,k*2048./n);}}
  }
 }
 // Shared arithmetic only: neither this candidate nor its private source recipe
 // is a qualified public Response. Keep legacy qualification in evaluate below.
 std::array<V,2> phaseCandidate(const V& lm,double predictedItd,const V& w,double gap)const{
  auto h=minimum(lm,predictedItd);const int bins=n/2+1;double gamma=std::exp(-std::pow(gap/7.5,2));
  for(int e=0;e<2;++e){std::vector<Z> rs(bins);for(int j=0;j<m;++j){double d=(predictedItd-a("anchor_time")[j])*(e==0?-.5:.5);for(int k=0;k<bins;++k)rs[k]+=w[j]*residualFft[(j*2+e)*bins+k]*std::polar(1.,-2*pi*k*d/n);}auto extra=fft(n).inverse(rs);for(int i=0;i<n;++i)h[e][i]+=gamma*extra[i];auto raw=fft(n).real(h[e].data(),n);V targetDense=grid(lm,e),delta(bins);for(int k=0;k<bins;++k){if(n!=N)for(int j=0;j<m;++j)targetDense[k]+=w[j]*denseResidual[(j*2+e)*bins+k];delta[k]=targetDense[k]-20*std::log10(std::max(1e-8,std::abs(raw[k])));}auto correction=minimumSpectrum(delta,n);for(int k=0;k<bins;++k)raw[k]*=correction[k];h[e]=fft(n).inverse(raw);}
  return h;
 }
 Response evaluate(std::array<double,3> q)const{
  Response out;double norm=0;for(double v:q){need(std::isfinite(v),"Nonfinite direction");norm+=v*v;}need(norm>1e-24&&std::isfinite(norm),"Zero direction");for(double& v:q)v/=std::sqrt(norm);V w,local;int anchor;double gap;weights(q,w,local,gap,anchor);out.nearestMeasuredDegrees=gap;out.measuredAnchor=anchor>=0;
  if(anchor>=0){out.targetLogMagnitude.assign(anchorLog.begin()+anchor*2*K,anchorLog.begin()+(anchor+1)*2*K);out.predictedItdSamples=out.renderedItdSamples=a("anchor_time")[anchor];for(int e=0;e<2;++e){out.ears[e].resize(n);for(int k=0;k<N;++k)out.ears[e][k]=(float)a("h")[(anchor*2+e)*N+k];}return out;}
  V lm=target(q,w,local);out.targetLogMagnitude=lm;out.predictedItdSamples=delay(q,w,gap);auto h=phaseCandidate(lm,out.predictedItdSamples,w,gap);
  double worst=0;for(int e=0;e<2;++e){double total=0,edge=0;out.ears[e].resize(n);for(int i=0;i<n;++i){need(std::isfinite(h[e][i])&&std::isfinite((float)h[e][i]),"Nonfinite synthesized float HRIR");total+=h[e][i]*h[e][i];if(i<64||i>=n-64)edge+=h[e][i]*h[e][i];out.ears[e][i]=(float)h[e][i];}need(std::isfinite(total)&&total>1e-25,"Invalid synthesized HRIR energy");worst=std::max(worst,edge/total);}out.edgeEnergyRatio=worst;need(worst<1e-5,"Learned HRIR support gate failed; no crop or automatic fallback");out.renderedItdSamples=itd(h);return out;
 }
 PhaseReplacementSource phaseReplacementSource(std::array<double,3> q)const{
  need(n==8192,"Phase replacement requires 8192-sample source support");
  PhaseReplacementSource out;double norm=0;for(double v:q){need(std::isfinite(v),"Nonfinite direction");norm+=v*v;}need(norm>1e-24&&std::isfinite(norm),"Zero direction");for(double& v:q)v/=std::sqrt(norm);V w,local;int anchor;double gap;weights(q,w,local,gap,anchor);out.nearestMeasuredDegrees=gap;out.measuredAnchor=anchor>=0;
  // Preserve the anchor branch's stored timing and exact float conversion.
  // Re-estimating itd(h) here would change the original bank's source controls.
  if(anchor>=0){out.sourceItdSamples=a("anchor_time")[anchor];for(int e=0;e<2;++e){out.timeBacking[e].resize(n);for(int k=0;k<N;++k)out.timeBacking[e][k]=(float)a("h")[(anchor*2+e)*N+k];}return out;}
  V lm=target(q,w,local);const double predictedItd=delay(q,w,gap);auto h=phaseCandidate(lm,predictedItd,w,gap);
  for(int e=0;e<2;++e){double total=0;out.timeBacking[e].resize(n);for(int i=0;i<n;++i){need(std::isfinite(h[e][i])&&std::isfinite((float)h[e][i]),"Nonfinite phase-replacement source");total+=h[e][i]*h[e][i];out.timeBacking[e][i]=(float)h[e][i];}need(std::isfinite(total)&&total>1e-25,"Invalid phase-replacement source energy");}
  // Same double candidate timing as legacy render, not predictedItd. This is
  // only a source recipe: Bank still checks its float FFT and ALL final filters.
  out.sourceItdSamples=itd(h);need(std::isfinite(out.sourceItdSamples),"Invalid phase-replacement source ITD");return out;
 }
};

LearnedHrtfModel::Load LearnedHrtfModel::load(const std::string& path){try{std::ifstream in(std::filesystem::u8path(path),std::ios::binary|std::ios::ate);need(bool(in),"Cannot open .sparchrtf");auto length=in.tellg();need(length>=104&&length<=512ll*1024*1024,"Invalid artifact length");std::vector<unsigned char> bytes((size_t)length);in.seekg(0);in.read((char*)bytes.data(),(std::streamsize)length);need(bool(in),"Cannot read artifact");return loadBytes(bytes.data(),bytes.size());}catch(const std::exception& e){return {nullptr,e.what()};}}
LearnedHrtfModel::Load LearnedHrtfModel::loadBytes(const void* bytes,std::size_t size){Load result;try{
 need(bytes!=nullptr&&size>=104&&size<=512u*1024u*1024u,"Invalid artifact byte span");auto d=std::make_shared<Data>();d->original.assign((const unsigned char*)bytes,(const unsigned char*)bytes+size);auto digest=hash(d->original.data(),d->original.size()-32);need(std::equal(digest.begin(),digest.end(),d->original.end()-32),"Artifact SHA256 mismatch");d->meta.artifactSha256=hex(hash(d->original.data(),d->original.size()));Cursor c{d->original,0,d->original.size()-32};need(c.text(8)=="SPHRTF10","Invalid artifact magic");need(c.get<std::uint32_t>()==2&&c.get<std::uint32_t>()==0x01020304,"Unsupported artifact schema/endian");d->m=(int)c.get<std::uint32_t>();d->n=(int)c.get<std::uint32_t>();d->meta.rawLength=(int)c.get<std::uint32_t>();d->meta.rawSampleRate=(int)c.get<std::uint32_t>();d->policy=(int)c.get<std::uint32_t>();auto count=c.get<std::uint32_t>();d->alpha=c.get<double>();d->amount=c.get<double>();auto json=c.get<std::uint64_t>();need(d->m>=4&&d->m<=32&&d->policy>=0&&d->policy<=2,"Invalid context/policy");need(d->n==2048||d->n==4096||d->n==8192||d->n==16384,"Unsupported synthesis FFT");need(d->meta.rawLength>0&&d->meta.rawLength<=1048576&&d->meta.rawSampleRate>=8000&&d->meta.rawSampleRate<=192000,"Invalid raw response dimensions");need(count==55&&json<=8*1024*1024&&std::isfinite(d->alpha)&&d->alpha>=0&&d->alpha<=1&&(d->amount==0||d->amount==-.25||d->amount==.25||d->amount==.5),"Invalid model metadata");d->meta.provenanceJson=c.text((size_t)json);
 for(unsigned i=0;i<count;++i){auto len=c.get<std::uint32_t>(),rank=c.get<std::uint32_t>();need(len>0&&len<128&&rank>0&&rank<=5,"Invalid tensor descriptor");auto name=c.text(len);need(!d->blocks.count(name),"Duplicate tensor");Block b;size_t product=1;for(unsigned j=0;j<rank;++j){auto dim=c.get<std::uint32_t>();need(dim>0&&product<=64u*1024u*1024u/dim,"Tensor dimension overflow");product*=dim;b.dims.push_back(dim);}need(c.get<std::uint64_t>()==product&&product<=(c.end-c.pos)/8,"Invalid tensor byte count");b.values.resize(product);c.bytes(b.values.data(),product*8);for(double x:b.values)need(std::isfinite(x),"Nonfinite tensor");d->blocks.emplace(name,std::move(b));}auto rawBytes=c.get<std::uint64_t>();need(rawBytes>0&&rawBytes<=128u*1024u*1024u&&rawBytes<=c.end-c.pos,"Invalid original source container");d->rawContainer.resize((size_t)rawBytes);c.bytes(d->rawContainer.data(),(size_t)rawBytes);need(c.pos==c.end,"Trailing artifact bytes");unsigned m=(unsigned)d->m;
 d->shape("v",{m,3});d->shape("h",{m,2,2048});d->shape("raw",{m,2,(unsigned)d->meta.rawLength});d->shape("poly",{2,25,2,1025});d->shape("residual",{2,m,2,1025});for(const char* name:{"advantage","anchor_time","confidence"})d->shape(name,{m});d->shape("offsets",{65});d->shape("latent",{64});d->shape("neural_residual",{m,2,1025});d->shape("powers",{25,3});need(d->blocks.at("bins").dims.size()==1,"Invalid log bins");for(double k:d->a("bins"))need(k>=1&&k<1024&&k==std::floor(k),"Invalid log frequency bin");need(!d->a("bins").empty(),"Empty log bins");
 for(int i=0;i<d->m;++i){double norm=0;for(int j=0;j<3;++j)norm+=std::pow(d->a("v")[3*i+j],2);need(std::abs(norm-1)<1e-8,"Nonunit anchor direction");need(d->a("confidence")[i]>=0&&d->a("confidence")[i]<=1&&std::abs(d->a("anchor_time")[i])<=96,"Invalid confidence/ITD");for(int old=0;old<i;++old){double dist=0;for(int j=0;j<3;++j)dist+=std::pow(d->a("v")[3*i+j]-d->a("v")[3*old+j],2);need(dist>1e-16,"Duplicate anchor");}}
 for(int i=0;i<d->m*2;++i){double energy=0;for(int k=0;k<N;++k){double value=d->a("h")[i*N+k];need(std::isfinite((float)value),"Anchor exceeds float HRIR range");energy+=value*value;}need(std::isfinite(energy)&&energy>1e-25,"Invalid measured HRIR energy");}
 int term=0;for(int z=0;z<2;++z)for(int x=0;x<5;++x)for(int y=0;y<5-x-z;++y){need(d->a("powers")[3*term]==x&&d->a("powers")[3*term+1]==y&&d->a("powers")[3*term+2]==z,"Wrong polynomial basis order");++term;}
 for(int layer=0;layer<2;++layer){unsigned ni=layer==0?64:128,no=layer==0?128:256;std::string p="Decoder_z."+std::to_string(layer);for(const char* kind:{"weight_layers","bias_layers"}){std::string pre=p+".hyperlinear."+kind;unsigned last=std::string(kind)=="weight_layers"?ni*no:no;d->shape(pre+".0.weight",{64,3});d->shape(pre+".0.bias",{64});d->shape(pre+".1.weight",{64});d->shape(pre+".1.bias",{64});d->shape(pre+".4.weight",{64,64});d->shape(pre+".4.bias",{64});d->shape(pre+".5.weight",{64});d->shape(pre+".5.bias",{64});d->shape(pre+".8.weight",{last,64});d->shape(pre+".8.bias",{last});}if(layer==0){d->shape(p+".layers_post.0.weight",{128});d->shape(p+".layers_post.0.bias",{128});}}
 d->meta.anchors=d->m;d->meta.synthesisFft=d->n;d->prepare();result.model=std::shared_ptr<const LearnedHrtfModel>(new LearnedHrtfModel(d));
 }catch(const std::exception& e){result.error=e.what();}return result;}
LearnedHrtfModel::~LearnedHrtfModel()=default;
const LearnedHrtfModel::Metadata& LearnedHrtfModel::metadata()const noexcept{return data->meta;}
const std::vector<unsigned char>& LearnedHrtfModel::encodedBytes()const noexcept{return data->original;}
const std::vector<unsigned char>& LearnedHrtfModel::originalRawContainerBytes()const noexcept{return data->rawContainer;}
bool LearnedHrtfModel::save(const std::string& path,std::string& error)const{try{std::ofstream out(std::filesystem::u8path(path),std::ios::binary);out.write((const char*)data->original.data(),(std::streamsize)data->original.size());need(bool(out),"Cannot save artifact");error.clear();return true;}catch(const std::exception& e){error=e.what();return false;}}
std::array<double,3> LearnedHrtfModel::anchorDirection(size_t i)const{if(i>=(size_t)data->m)throw std::out_of_range("anchor");return {data->a("v")[i*3],data->a("v")[i*3+1],data->a("v")[i*3+2]};}
LearnedHrtfModel::Response LearnedHrtfModel::anchor(size_t i)const{return queryDirection(anchorDirection(i));}
std::array<std::vector<double>,2> LearnedHrtfModel::rawAnchor(size_t i)const{if(i>=(size_t)data->m)throw std::out_of_range("raw anchor");std::array<V,2> out;int n=data->meta.rawLength;for(int e=0;e<2;++e)out[e].assign(data->a("raw").begin()+(i*2+e)*n,data->a("raw").begin()+(i*2+e+1)*n);return out;}
LearnedHrtfModel::Response LearnedHrtfModel::query(double az,double el)const{if(!std::isfinite(az)||!std::isfinite(el)||el< -90||el>90){Response r;r.error="Invalid query angles";return r;}az*=pi/180;el*=pi/180;return queryDirection({std::cos(az)*std::cos(el),std::sin(az)*std::cos(el),std::sin(el)});}
LearnedHrtfModel::Response LearnedHrtfModel::queryDirection(std::array<double,3> q)const{try{return data->evaluate(q);}catch(const std::exception& e){Response r;r.error=e.what();return r;}}
LearnedHrtfModel::PhaseReplacementSource LearnedHrtfModel::sourceForPhaseReplacement(double az,double el)const{if(!std::isfinite(az)||!std::isfinite(el)||el< -90||el>90){PhaseReplacementSource r;r.error="Invalid query angles";return r;}az*=pi/180;el*=pi/180;return sourceDirectionForPhaseReplacement({std::cos(az)*std::cos(el),std::sin(az)*std::cos(el),std::sin(el)});}
LearnedHrtfModel::PhaseReplacementSource LearnedHrtfModel::sourceDirectionForPhaseReplacement(std::array<double,3> q)const{try{return data->phaseReplacementSource(q);}catch(const std::exception& e){PhaseReplacementSource r;r.error=e.what();return r;}}
}
