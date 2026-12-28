#include "Measurements/MultiHeadphoneIemBridgeEq.h"
#include "Spatialization/SpatialPostEq.h"
#include "MimoTestWav.h"
#include "CallbackAllocationProbe.h"
#include <chrono>
#include <complex>
#include <fstream>

#define REQUIRE(x) do { if (!(x)) { std::fprintf(stderr,"failed line %d: %s\n",__LINE__,#x); return 1; } } while(false)

using namespace xtc;
using namespace xtc::iem;

static double ear(double f)
{
    return 1.7*std::exp(-std::pow(std::log2(f/5400)/0.65,2));
}

static double gain(const Design& d, double hz)
{
    auto z = std::polar(1.,-6.283185307179586*hz/48000);
    std::complex<double> h = d.profile.taps[0][0];
    for (auto& s : d.profile.sos)
        h *= (s[0][0]+z*(s[1][0]+z*s[2][0]))/(1.+z*(s[3][0]+z*s[4][0]));
    return 20*std::log10(std::abs(h));
}

int main(int argc, char** argv)
{
    Curve c;
    REQUIRE(parse("# Squig\r\n20\t+1.2\n* REW\n1000  -3\n20000, 0",c) && c.size()==3);
    REQUIRE(parse("frequency,raw\n20,90\n2e4,88",c));
    for (auto s : {"", "# only", "20 0", "nan 1\n200 2", "20 inf\n100 1", "1 1\n24001 2",
                   "0 0\n100 0", "100 1\n100 2", "30 0\n20 0", "20,,1\n40 2", "1 0 3\n50 1"})
        REQUIRE(!parse(s,c));
    Curve flat, iemFr;
    std::vector<Reference> refs;
    for (int k=0;k<=480;++k)
    {
        double f = std::min(20000.,20*std::exp2(k/48.));
        flat.push_back({f,85});
        iemFr.push_back({f,94+1.2*std::exp(-std::pow(std::log2(f/2500)/0.6,2))});
        if (f>=20000) break;
    }
    Design d;
    REQUIRE(!design({},flat,d));
    double previous=100, previousRealised=100;
    for (double load : {2.,-0.6,-1.2,-0.2})
    {
        auto personal=flat;
        for (auto& p : personal)
            p.db += 6+ear(p.hz)+load*std::exp(-std::pow(std::log2(p.hz/7200)/0.38,2));
        refs.push_back({personal,flat});
        if (refs.size()==3) continue;
        REQUIRE(design(refs,iemFr,d));
        double error=0, realised=0, jump=0;
        int n=0;
        for (size_t i=1;i+1<d.common.size();++i)
        {
            double f=d.common[i].hz;
            if (f>=3000 && f<=6000)
                jump=std::max(jump,48*std::abs(d.target[i-1].db-2*d.target[i].db+d.target[i+1].db));
            if (f<4000 || f>12000) continue;
            error+=std::pow(d.common[i].db-ear(f),2);
            realised+=std::pow(gain(d,f)+ear(f)+iemFr[i].db-94,2);
            ++n;
        }
        std::printf("N=%zu common=%.5f realised=%.5f jump=%.5f\n",refs.size(),std::sqrt(error/n),std::sqrt(realised/n),jump);
        REQUIRE(n>60 && error<previous && realised<previousRealised && jump<5);
        previous=error;
        previousRealised=realised;
    }
    // Head-to-head with the unmodified single-reference implementation.
    auto folder = juce::File::getCurrentWorkingDirectory().getNonexistentChildFile("iem-test",{},false);
    REQUIRE(folder.createDirectory().wasOk());
    auto save = [&](const char* name,const Curve& curve)
    {
        auto file=folder.getChildFile(name);
        std::ofstream stream(file.getFullPathName().toWideCharPointer());
        stream.precision(16);
        for (auto p : curve) stream<<p.hz<<","<<p.db<<"\n";
        return file.getFullPathName();
    };
    spatial::SpatialPostEqSettings single;
    auto& h=single.headphone;
    single.enabled=h.enabled=h.referencePairEnabled=h.managedPolicy=true;
    h.referenceIdentity="fixture 1";
    h.referenceSite="synthetic";
    h.impulseFile=save("iem.csv",iemFr);
    h.referenceSiteFile=save("public.csv",flat);
    h.personalReferenceFile=save("personal.csv",refs.front().personal);
    auto original=spatial::designSpatialPostEq(single,true);
    REQUIRE(folder.deleteRecursively());
    if (!original) std::fprintf(stderr,"%s\n",original.error.toRawUTF8());
    REQUIRE(original && !original.filters[0].empty());
    double baseline=0;
    int points=0;
    for (size_t i=1;i+1<d.common.size();++i)
    {
        const double f=d.common[i].hz;
        if (f<4000 || f>12000) continue;
        auto z=std::polar(1.,-6.283185307179586*f/48000);
        std::complex<double> transfer=1;
        for (auto s : original.filters[0])
            transfer*=(s.b0+z*(s.b1+z*s.b2))/(1.+z*(s.a1+z*s.a2));
        baseline+=std::pow(20*std::log10(std::abs(transfer))+ear(f)+iemFr[i].db-94,2);
        ++points;
    }
    std::printf("single managed=%.5f\n",std::sqrt(baseline/points));
    REQUIRE(previousRealised<baseline);
    Design stress;
    auto dip=flat;
    for (auto& p : dip) if (p.hz>3500) p.db-=15;
    REQUIRE(design(refs,dip,stress));
    double peak=-100;
    for (int i=0;i<=96000;++i) peak=std::max(peak,gain(stress,i*0.25));
    REQUIRE(peak>2.8 && peak<=3);
    auto weighted=refs;
    weighted.front().variance=100;
    REQUIRE(design(weighted,iemFr,stress));
    REQUIRE(std::abs(stress.common[408].db-d.common[408].db)>0.1);

    spatial::SpatialPostEqSettings settings, loaded;
    settings.enabled=true;
    settings.manual[0].gainDb=d.gainDb;
    for (auto b : d.bands) settings.manual[0].bands.push_back({true,PeqBandType::bell,b.hz,b.gainDb,b.q});
    juce::String why;
    REQUIRE(spatial::deserialisePostEq(spatial::serialisePostEq(settings),loaded,why));
    auto bank=spatial::designSpatialPostEq(loaded,true);
    spatial::SpatialEqCascade cascade;
    REQUIRE(bank && cascade.prepare(bank.filters[0],why));
    spatial::HeadphoneHpTfProcessor processor;
    processor.prepare(d.profile);
    constexpr int blocks=750;
    juce::AudioBuffer<float> reference(2,blocks*128), candidate(2,blocks*128);
    std::array<double,blocks> times {};
    unsigned seed=17;
    double maxDiff=0;
    for (int b=0;b<blocks;++b)
    {
        double in[256],out[256];
        float mono[128];
        for (int i=0;i<256;++i)
        {
            seed=1664525u*seed+1013904223u;
            in[i]=float(int(seed>>16)-32768)*0.000002f;
            if (!(i%2)) mono[i/2]=float(in[i]);
            reference.setSample(i%2,b*128+i/2,float(in[i]));
        }
        counting=true;
        auto start=std::chrono::steady_clock::now();
        processor.process(in,out,128);
        times[b]=std::chrono::duration<double,std::micro>(std::chrono::steady_clock::now()-start).count();
        REQUIRE(cascade.process(mono,128));
        counting=false;
        for (int i=0;i<256;++i)
        {
            REQUIRE(std::isfinite(out[i]));
            if (!(i%2)) maxDiff=std::max(maxDiff,std::abs(mono[i/2]-out[i]));
            candidate.setSample(i%2,b*128+i/2,float(out[i]));
        }
    }
    std::sort(times.begin(),times.end());
    std::printf("peak=%.6f new=%u nonfinite=0 diff=%g p99_us=%.3f\n",peak,allocations,maxDiff,times[742]);
    REQUIRE(allocations==0 && maxDiff<1e-5);
    if (argc==2 && std::string(argv[1])=="--render")
    {
        test::writeMimoWav(reference,"iem-ref.wav");
        test::writeMimoWav(candidate,"iem.wav");
        std::ofstream("iem.csv")<<"new,p99_us,budget_us\n"<<allocations<<","<<times[742]<<",2666.66\n";
    }
}
