#include "MonoCorrection.h"
#include "Xtc/Unavailable.h"
#include <algorithm>
#include <cmath>

namespace xtc
{
namespace
{
void hashBytes(std::uint64_t& h,const void* p,size_t n) noexcept
{const auto* b=static_cast<const unsigned char*>(p);while(n--){h^=*b++;h*=1099511628211ull;}}
template<class T>void hash(std::uint64_t& h,const T& v) noexcept{hashBytes(h,&v,sizeof(v));}
}
std::uint64_t monoCorrectionParentFingerprint(const std::array<std::vector<float>,4>& taps,float trim,double sampleRate) noexcept
{
    std::uint64_t h=1469598103934665603ull;hash(h,trim);hash(h,sampleRate);
    for(const auto& path:taps){const auto size=std::uint64_t(path.size());hash(h,size);hashBytes(h,path.data(),path.size()*sizeof(float));}return h;
}

// Profiles are XTC-specific. Read their metadata but do not apply them.
bool MonoCorrectionProfile::valid() const noexcept { return false; }
int MonoCorrectionProfile::latencySamples() const noexcept { return 0; }
std::uint64_t MonoCorrectionProfile::fingerprint() const noexcept { return 0; }
juce::String MonoCorrectionProfile::description() const { return xtcUnavailable; }

std::shared_ptr<const MonoCorrectionProfile> buildMonoCorrectionProfile (
    const DesignedFilterSet& filter, juce::String& error, const std::function<bool()>&)
{
    error.clear();
    if (filter.generatorSettings.monoCorrection != generation::MonoCorrectionMode::off)
        error = xtcUnavailable;
    return {};
}

struct MonoCorrection::State
{
    int maximum = 0;
    bool fault = false;
};
MonoCorrection::MonoCorrection() = default;
MonoCorrection::~MonoCorrection() = default;
MonoCorrection::MonoCorrection (MonoCorrection&&) noexcept = default;
MonoCorrection& MonoCorrection::operator= (MonoCorrection&&) noexcept = default;

bool MonoCorrection::prepare (std::shared_ptr<const MonoCorrectionProfile> profile,
                              int maximum, juce::String& error)
{
    if (profile)
    {
        error = xtcUnavailable;
        return false;
    }
    if (maximum < 1 || maximum > 8192)
    {
        error = "Invalid block size.";
        return false;
    }
    error.clear();
    state = std::make_unique<State>();
    state->maximum = maximum;
    return true;
}

void MonoCorrection::reset() noexcept
{
    if (state) state->fault = false;
}

// The ordinary stereo path remains sample-identical when no profile is present.
bool MonoCorrection::process(const float* l,const float* r,float* ol,float* oright,int samples) noexcept
{
    if(!state||samples<0||samples>state->maximum|| (samples&&(!l||!r||!ol||!oright||ol==oright)))return false;
    if(samples)
    {
        const auto overlaps=[&](const float* a,const float* b){const auto x=reinterpret_cast<std::uintptr_t>(a),y=reinterpret_cast<std::uintptr_t>(b);const auto bytes=size_t(samples)*sizeof(float);return x<y+bytes&&y<x+bytes;};
        if(overlaps(ol,oright)||(l!=r&&overlaps(l,r)))return false;
        for(const auto* out:{ol,oright})for(const auto* in:{l,r})if(out!=in&&overlaps(out,in))return false;
    }
    auto& s=*state;
    for(int j=0;j<samples;++j)if(!std::isfinite(l[j])||!std::isfinite(r[j]))s.fault=true;
    if(s.fault){std::fill_n(ol,samples,0);std::fill_n(oright,samples,0);return false;}
    for (int j = 0; j < samples; ++j)
    {
        const float a = l[j], b = r[j];
        ol[j] = a;
        oright[j] = b;
    }
    return true;
}
bool MonoCorrection::hasFault() const noexcept { return state && state->fault; }
int MonoCorrection::latencySamples() const noexcept { return 0; }
int MonoCorrection::warmupSamples() const noexcept { return 0; }
size_t MonoCorrection::memoryBytes() const noexcept { return state ? sizeof(State) : 0; }
}
