#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "Audio/Routing/OutputChainProcessor.h"
#include "Audio/Engine/PlaybackOutputLevels.h"
#include "CallbackAllocationProbe.h"
#include "MimoTestWav.h"
#include "Spatialization/SpatialPostEq.h"
#include "AdaptiveXtc/R14BoundedXtcRenderer.h"
#include "SoakMemory.h"
#include <limits>
#include <chrono>
#include <cstdio>
#include <stdexcept>

namespace
{
using namespace xtc;
using Artifact = LowbandMimoArtifact;
using C = std::complex<double>;
constexpr int block = 128, length = 32768;
constexpr double omega = juce::MathConstants<double>::twoPi / 48000;
void require(bool ok, const char* message)
{
    if (!ok) throw std::runtime_error(message);
}

// Fixed two-channel symmetric test plant. The common mode has a 60 Hz resonance,
// the differential mode does not. Both have a 2.5 kHz colouration.
Artifact::Sos bell(double hz, double q, double db)
{
    const double a = std::pow(10., db / 40), alpha = std::sin(omega * hz) / (2 * q);
    const double b = -2 * std::cos(omega * hz), d = 1 + alpha / a;
    return {(1 + alpha*a)/d, b/d, (1 - alpha*a)/d, 1, b/d, (1 - alpha/a)/d};
}

C response(const Artifact::Sos& s, C z)
{
    return (s[0]+z*(s[1]+z*s[2])) / (1.+z*(s[4]+z*s[5]));
}

std::shared_ptr<Artifact> fixture(bool direct)
{
    auto a = std::make_shared<Artifact>();
    a->inputIds = a->outputIds = {"FL","FR"};
    a->primaryOutputs = {0,1};
    a->pathDelaySamples.resize(4);
    a->stageId = "synthetic-matrix";
    a->offlineQualified = a->timingQualified = true;
    a->status = "offline_validated_pending_physical_acceptance";
    a->backend = Artifact::Backend::iir;
    a->feed.resize(4);
    a->parallelSections = 1;
    auto correction = bell(60, 4, -6);
    for (size_t i=0; i<3; ++i) correction[i] = (correction[i]-correction[i+3]) / 2;
    a->parallel.assign(4, correction);
    a->direct.resize(2);
    if (direct) for (auto& row : a->direct) row.push_back(bell(2500, 1, -3));
    return a;
}

// Exercise the live DSP objects directly so an outer limiter cannot mask a fault.
void boundaryChecks()
{
    spatial::SpatialEqCascade eq;
    juce::String error;
    require(eq.prepare({{.9, 0, 0, -.1, 0}}, error), "post EQ fixture");
    LowbandMimoCorrection matrix[2];
    auto iir = fixture(true);
    auto fir = std::make_shared<Artifact>(*iir);
    fir->backend = Artifact::Backend::fir;
    fir->feed.clear();
    fir->parallel.clear();
    fir->parallelSections = 0;
    fir->direct.clear();
    fir->firLength = 512;
    fir->declaredNewBufferSamples = 256;
    fir->fir.resize(4 * fir->firLength);
    fir->fir[0] = fir->fir[3 * fir->firLength] = 1;
    LowbandMimoCorrection::Binding binding;
    binding.inputIds = iir->inputIds;
    binding.outputIds = iir->outputIds;
    std::string reason;
    require(matrix[0].prepare(iir, 48000, 4096, binding, reason), "IIR fixture");
    require(matrix[1].prepare(fir, 48000, 4096, binding, reason), "FIR fixture");
    float left[4096], right[4096]{}, a[4096], b[4096];
    const float* in[]{left, right};
    float* out[]{a, b};
    int frames = 0;
    for (int n : {0, 1, 16, 32, 64, 128, 512, 4096})
    for (float value : {NAN, INFINITY, -INFINITY, std::numeric_limits<float>::denorm_min(), .1f})
    {
        std::fill_n(left, n, .01f);
        left[0] = value;
        const bool valid = !n || std::isfinite(value);
        counting = true;
        for (auto& m : matrix)
        {
            m.reset();
            std::fill_n(a, n, NAN);
            std::fill_n(b, n, NAN);
            require(m.process(in, 2, out, 2, n) == valid, "matrix boundary status");
            for (int i = 0; i < n; ++i)
                require(valid ? std::isfinite(a[i]) && std::isfinite(b[i]) : a[i] == 0 && b[i] == 0,
                        "matrix finite or fail-silent");
        }
        require(eq.process(left, n) == valid, "post EQ boundary status");
        for (int i = 0; i < n; ++i)
            require(valid ? std::isfinite(left[i]) : left[i] == 0, "post EQ finite or fail-silent");
        counting = false;
        frames += n;
    }
    std::printf("IIR/FIR/EQ framesEach=%d bad=0 new=%u\n", frames, allocations);
}

struct Rig
{
    juce::AudioFormatManager formats;
    OutputChainProcessor chain{formats};
    std::vector<OutputChannelConfig> channels{3};
    juce::AudioBuffer<float> input{3,block}, output{3,block};
    std::array<std::atomic<float>,32> gains{};
    std::array<float,32> current{};
    Rig()
    {
        channels[0].speakerPosition="FL";
        channels[1].speakerPosition="FR";
        channels[2].speakerPosition="C";
        for (auto& c : channels)
            c.dsp.peqBands[0] = {true,PeqBandType::bell,2500,-3,1};
        chain.prepare(48000,block,channels.size());
        chain.setConfig(channels);
        for (auto& g : gains) g.store(1);
        current.fill(1);
    }

    void install(int mode)
    {
        juce::String error;
        std::unique_ptr<OutputMimoRuntime> next;
        if (mode)
        {
            next = OutputMimoRuntime::prepare(fixture(mode==2),channels,block,error);
            require(next!=nullptr,error.toRawUTF8());
        }
        counting=true;
        auto retired = chain.exchangeMimo(next);
        counting=false;
    }

    void setMonoEnabled(bool enabled)
    {
        // Mirror control-thread preparation, then count publication, reset
        // and reclamation separately from construction and destruction.
        using Chain=OutputChainProcessor;
        std::vector<std::unique_ptr<Chain::PreparedOutputRuntime>> batch;
        std::vector<Chain::RetiredOutputRuntime> retired;
        retired.reserve(channels.size());
        std::vector<OutputChannelConfig> old;
        juce::String error;
        for (int i=0;i<int(channels.size());++i)
        {
            channels[i].dsp.peqBands[0].enabled=enabled;
            batch.push_back(chain.prepareOutputRuntime(i,channels[i],48000,block,error));
            require(batch.back()!=nullptr,error.toRawUTF8());
        }
        auto next=channels;
        counting=true;
        const bool ok=chain.takeCompletedOutputRuntimeTransitions(retired)
            && chain.installPreparedOutputRuntimesAndConfig(batch,next,old,error);
        chain.reset();
        counting=false;
        require(ok,"mono publication failed");
    }

    void render(bool held=false)
    {
        counting=true;
        chain.render(channels,input,1,output.getArrayOfWritePointers(),3,block,false,&input);
        applyPlaybackOutputLevels(output,block,gains,current,held);
        counting=false;
        require(!chain.matrixCorrection() || !chain.matrixCorrection()->fault,"matrix fault");
    }

    std::vector<float> impulse(float l,float r)
    {
        std::vector<float> y(length);
        counting=true;
        chain.resetInputHistory();
        counting=false;
        input.clear();
        input.setSample(0,0,l);
        input.setSample(1,0,r);
        input.setSample(2,0,l);
        for (int t=0;t<length;t+=block)
        {
            render();
            std::copy_n(output.getReadPointer(0),block,y.begin()+t);
            if (!t) require(std::abs(output.getSample(2,0)-l*bell(2500,1,-3)[0])<1e-6,"unowned PEQ lost");
            input.clear();
        }
        return y;
    }
};

void compare(Rig& rig,int mode)
{
    rig.install(mode);
    const auto left=rig.impulse(.25f,0), right=rig.impulse(0,.25f), sum=rig.impulse(.25f,.25f);
    double add=0, pre=0, rms=0, worst=0, bass=0, drift=0, dip=0;
    const auto peak=std::max_element(sum.begin(),sum.end(),[](float x,float y){return std::abs(x)<std::abs(y);});
    require(*peak>.2,"silent impulse");
    for (int t=0;t<length;++t)
    {
        require(std::isfinite(sum[t]+left[t]+right[t]),"non-finite impulse");
        add=std::max(add,std::abs(double(sum[t])-left[t]-right[t]));
        if (sum.begin()+t<peak) pre+=sum[t]*sum[t];
    }
    for (int k=0;k<=180;++k)
    {
        const double f=k==180?60.:20*std::pow(1000.,k/179.);
        const C z=std::polar(1.,-omega*f);
        C h{},diff{};
        for (int t=length-1;t>=0;--t)
        {
            h=h*z+4.*sum[t];
            diff=diff*z+4.*(left[t]-right[t]);
        }
        const auto direct=mode==1?C(1):response(bell(2500,1,-3),z);
        const auto low=mode==0?C(1):response(bell(60,4,-6),z);
        require(std::abs(diff-direct)<.001 && std::abs(h-low*direct)<.001,"complex transfer or duplicate EQ");
        const double db=20*std::log10(std::abs(h*response(bell(60,4,6),z)*response(bell(2500,1,3),z)));
        // Independent holdout with shifted modal frequencies and different Q.
        const double shifted=20*std::log10(std::abs(h*response(bell(63,3.5,5.5),z)*response(bell(2400,.9,2.7),z)));
        if (k<180)
        {
            drift+=shifted*shifted;
            dip=std::min(dip,shifted);
        }
        if (k==180) bass=db;
        else { rms+=db*db; worst=std::max(worst,std::abs(db)); }
    }
    rms=std::sqrt(rms/180);
    drift=std::sqrt(drift/180);
    std::printf("holdoutRms=%g dip=%g ",drift,dip);
    require(mode!=2 || (drift<.5 && dip>-2.5),"shifted plant regression");
    const double preDb=10*std::log10(std::max(1e-30,pre/(*peak * *peak)));
    std::printf("mode=%d bassResidual=%g rms=%g maxAbs=%g pre=%g add=%g\n",mode,bass,rms,worst,preDb,add);
    require(add<1e-6 && preDb<=-40 && std::abs(bass-(mode?0:6))<.02,"impulse gate");
    require(mode==2 ? worst<.02 : rms>.1,"flatness or inactive fixture");
}

// Optional offline WAVs for the shared guardrail. Reuse identical bounded
// stereo programme material across the dry reference and all three renders.
void renderWavs(Rig& rig)
{
    for (int mode=0;mode<3;++mode)
    {
        rig.install(mode);
        juce::AudioBuffer<float> dry(2,96000), wet(2,96000);
        juce::Random random(8921);
        for (int t=0;t<dry.getNumSamples();t+=block)
        {
            rig.input.clear();
            for (int i=0;i<block;++i)
                for (int c=0;c<2;++c)
                {
                    const float x=.18f*(random.nextFloat()-.5f)+.04f*float(std::sin(omega*(t+i)*(c?71:60)));
                    dry.setSample(c,t+i,x);
                    rig.input.setSample(c,i,x);
                }
            rig.render();
            for (int c=0;c<2;++c) wet.copyFrom(c,t,rig.output,c,0,block);
        }
        if (!mode) xtc::test::writeMimoWav(dry,"dry.wav");
        xtc::test::writeMimoWav(wet,mode==0?"siso.wav":mode==1?"mimo.wav":"combined.wav");
    }
}

void soak(Rig& rig)
{
    using R14 = adaptive::R14BoundedXtcRenderer;
    static R14 renderer;
    static float keys[40]{}, taps[24*960]{};
    for(int j=0;j<4;++j)
    {
        keys[10*j]=float(j);
        taps[j*5760+200]=taps[j*5760+5*960+200]=.8f;
        taps[j*5760+2*960+208]=.05f*j;
    }
    require(renderer.prepare(R14::Bank::certify(keys,40,taps,24*960,3)), "R14 prepare");
    juce::AudioBuffer<float> speakers(3,block);
    float last[6]{}, jump[2]{}, recovery[2]{};
    constexpr int blocks=225000, period=375;
    for(int b=-3000;b<blocks+128;++b)
    {
        if(b%period==0)
        {
            const int mode=(b/period+12)%3;
            rig.install(mode);
            R14::Config config;
            config.key[0]=float(mode+1);
            config.enabled=mode!=0;
            counting=true;
            require(renderer.setConfig(config),"R14 config");
            counting=false;
        }
        for(int i=0;i<block;++i)
            for(int c=0;c<3;++c)
                rig.input.setSample(c,i,float(.2*std::sin(omega*61*(block*b+i))));
        rig.render((b+1)%period==0);
        if(b==blocks)
        {
            rig.output.setSample(0,10,std::numeric_limits<float>::quiet_NaN());
            rig.output.setSample(1,20,-std::numeric_limits<float>::infinity());
        }
        counting=true;
        require(renderer.process(rig.output.getArrayOfReadPointers(),speakers.getArrayOfWritePointers(),block),"R14 render");
        counting=false;
        for(int c=0;c<6;++c)
            for(int i=0;i<block;++i)
            {
                if(b==blocks && c<3) continue; // deliberately damaged R14 input
                const auto x=(c<3?rig.output:speakers).getSample(c%3,i);
                require(std::isfinite(x),"nonfinite");
                if(b>=0 && b<blocks) jump[c/3]=std::max(jump[c/3],std::abs(x-last[c]));
                if(b==blocks+127) recovery[c/3]=std::max(recovery[c/3],std::abs(x));
                last[c]=x;
            }
        if((b+1)%37500==0) require(soakMemory(b+1),"memory");
    }
    std::printf("chain frames=28800000 maxStep=%g R14=%g recovery=%g/%g new=%u\n",
                jump[0],jump[1],recovery[0],recovery[1],allocations);
    for(int i=0;i<2;++i)
        require(jump[i]>0 && jump[i]<.005f && recovery[i]>.01f,"click or silent");
}

void transitions(Rig& rig)
{
    // 50 ms runtime fade plus settled samples before the next hold.
    constexpr int period=24;
    std::array<double,60*period> times{};
    std::array<float,3> last{};
    float jump=0, peak=0;
    int clicks=0;
    bool bypass=false;
    for (int b=0;b<int(times.size());++b)
    {
        for (int i=0;i<block;++i)
            for (int c=0;c<3;++c)
                rig.input.setSample(c,i,float(.2*std::sin(omega*61*(block*b+i))));
        const auto start=std::chrono::steady_clock::now();
        rig.render(b%period==period-1);
        times[b]=std::chrono::duration<double,std::micro>(std::chrono::steady_clock::now()-start).count();
        for (int c=0;c<3;++c)
        for (int i=0;i<block;++i)
        {
            const float x=rig.output.getSample(c,i);
            require(std::isfinite(x),"transition nonfinite");
            peak=std::max(peak,std::abs(x));
            const auto step=std::abs(x-last[c]);
            if (step>=.005f) ++clicks;
            jump=std::max(jump,step);
            last[c]=x;
        }
        if (bypass && b%period==period-2)
            for (int c=0;c<3;++c)
                for (int i=0;i<block;++i)
                    require(rig.output.getSample(c,i)==rig.input.getSample(c,i),"bypass not transparent");
        if (b%period==period-1)
        {
            const int mode=(b/period)%4;
            if (bypass) rig.setMonoEnabled(true);
            bypass=mode==0;
            rig.install(bypass?0:mode-1);
            if (bypass) rig.setMonoEnabled(false);
        }
    }
    std::sort(times.begin(),times.end());
    std::printf("exchanges=60 peak=%g maxStep=%g clicks=%d new=%u p99_us=%g\n",peak,jump,clicks,allocations,times[times.size()*99/100]);
    require(peak>.15f && clicks==0 && allocations==0,"hold, reset or allocation regression");
}
}

#include "BrirBassChecks.h"
int main(int argc,char** argv) try
{
    if (argc==2 && std::string(argv[1])=="--raw-brir") return checkRaw();
    if (argc==2 && std::string(argv[1])=="--adaptive-bass") return checkBass();
    boundaryChecks();
    Rig rig;
    for (int mode=0;mode<3;++mode) compare(rig,mode);
    transitions(rig);
    if(argc==2 && std::string(argv[1])=="--soak") soak(rig);
    if (argc==2 && std::string(argv[1])=="--render") renderWavs(rig);
    require(allocations==0,"render allocated");
    return 0;
}
catch (const std::exception& e) { std::fprintf(stderr,"%s\n",e.what()); return 1; }
