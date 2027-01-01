// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "Audio/Routing/BrirPlant.h"
#include "RoomCorrection/AutoRoomCalibrator.h"
#include "Brir/BrirProjectWav.h"

namespace
{
int checkRaw()
{
    std::array<std::vector<float>,4> h;
    for (int p=0;p<4;++p)
    {
        h[p].resize(512);
        h[p][17+p]=.2f+.03f*p;
        h[p][150-p]=-.036f;
    }
    auto legacy=BrirData::createFromChannels("legacy",48000,h);
    auto raw=legacy->taggedPreEq(true);
    Rig rig;
    rig.formats.registerBasicFormats();
    auto& o=rig.channels;
    o[0].source=OutputSourceSelect::programBusRight;
    o[1].source=OutputSourceSelect::programBusLeft;
    o[0].dsp.delayMs=.25;
    o[1].dsp.delayMs=.125;
    o[0].dsp.gainDb=-4;
    o[1].speakerCalibration.enabled=true;
    o[1].speakerCalibration.gainDb=-2;
    o[1].speakerCalibration.peqBands[0]={true,PeqBandType::bell,3600,2,1};
    rig.chain.setConfig(o);
    rig.chain.reset();
    auto plant=BrirPlant::capture(o,rig.chain.rmsCoefficients(),rig.chain.calibrationRmsCoefficients());
    require(plant.valid && plant.effective(legacy)==legacy,"legacy identity");
    auto effective=plant.effective(raw);
    require(bool(effective),"design");
    // Measure the live output chain using isolated impulses, then convolve
    // the responses with the acoustic paths independently in double precision.
    std::array<std::vector<double>,2> measured;
    double maximumUs=0;
    for (int k=0;k<8192;k+=block)
    {
        rig.input.clear();
        if (!k) for (int j=0;j<2;++j) rig.input.setSample(j,0,.25f);
        const auto start=std::chrono::steady_clock::now();
        rig.render();
        maximumUs=std::max(maximumUs,std::chrono::duration<double,std::micro>(
            std::chrono::steady_clock::now()-start).count());
        for (int j=0;j<2;++j)
            for (int i=0;i<block;++i) measured[1-j].push_back(4.*rig.output.getSample(j,i));
    }
    double worst=0;
    juce::AudioBuffer<float> actual(2,96000),synthetic(2,96000);
    actual.clear(); synthetic.clear();
    juce::Random random(7724);
    for (int p=0;p<4;++p)
    {
        const auto& samples=effective->getChannel(ResponseChannel(p));
        std::vector<double> expected(samples.size());
        for (size_t i=0;i<h[p].size();++i) if (h[p][i])
            for (size_t j=0;j<measured[p/2].size();++j) expected[i+j]+=h[p][i]*measured[p/2][j];
        // l1 bounds the maximum complex error at every frequency.
        double sum=0;
        for (size_t k=0;k<samples.size();++k) sum+=std::abs(expected[k]-samples[k]);
        worst=std::max(worst,sum);
        // Common dry source per path, identical time origin. Compare full
        // stereo programmes without normalizing their levels independently.
        std::vector<float> input(96000);
        for (auto& v:input) v=.25f*(random.nextFloat()-.5f);
        for (int t=0;t<8192;++t)
        {
            if (std::abs(expected[t])+std::abs(samples[t])<1.e-12) continue;
            actual.addFrom(p%2,t,input.data(),96000-t,float(expected[t]));
            synthetic.addFrom(p%2,t,input.data(),96000-t,samples[t]);
        }
        require(raw->getChannel(ResponseChannel(p))==h[p],"raw mutated");
    }
    std::printf("max transfer error bound %.10g\n",worst);
    require(worst<1.e-5,"post-EQ mismatch");
    require(allocations==0,"output EQ allocated");
    std::printf("output chain max_us=%g new=%u\n",maximumUs,allocations);
    auto log=juce::File::getCurrentWorkingDirectory().getChildFile("output-eq.csv");
    require(log.replaceWithText("name,new,p99_us,budget_us\noutput,"+juce::String(allocations)+","
        +juce::String(maximumUs)+",2666.66\n"),"output metrics");
    test::writeMimoWav(actual,"post-eq.wav");
    test::writeMimoWav(synthetic,"synthetic-eq.wav");
    auto fir=std::make_shared<spatial::RmsOutputFir>();
    fir->taps={.5f,-.125f};
    plant.lanes[0].roomFir=fir;
    auto revised=plant.effective(raw);
    for (int p=0;p<4;++p)
    {
        const auto& x=effective->getChannel(ResponseChannel(p));
        const auto& y=revised->getChannel(ResponseChannel(p));
        for (int i=1;i<int(x.size());++i)
            require(std::abs(y[i]-(p<2?.5*x[i]-.125*x[i-1]:x[i]))<1.e-6,"FIR channel");
    }
    juce::TemporaryFile temp(".wav");
    juce::String error;
    require(raw->saveToWavFile(temp.getFile(),rig.formats,error),"save");
    auto saved=BrirData::loadFromFile(temp.getFile(),rig.formats);
    require(saved && saved.data->isPreEq(),"raw cache tag");
    require(saveBrirProjectWav(temp.getFile(),*raw,error),"project save");
    auto project=BrirData::loadFromFile(temp.getFile(),rig.formats);
    require(project && project.data->isPreEq(),"project tag");
    for (int p=0;p<4;++p)
        require(project.data->getChannel(ResponseChannel(p))==h[p],"project samples");
    return 0;
}

int checkBass()
{
    using namespace room::bass;
    constexpr int first=60,last=130;
    Seat s{{1.,.3,.1},{.3,1.,.1},{.1,.1,.2},{.00001,0.,0.},{0.,.00001,0.},25};
    Seat hold=s;
    hold.left[2]=hold.right[2]=.101;
    Bin b{{s},{hold},{.3,.3},{.00045,-.00045},{1.,1.,1.},{1.,1.}};
    Matrix dry={{1.,0.},{0.,1.},{0.,0.}};
    std::vector<Bin> bins(last-first+1,b);
    int a=int(std::round(63/step))-first,z=int(std::round(80/step))-first;
    for (auto* seat:{&bins[z].fit[0],&bins[z].check[0]})
    {
        seat->left[1]=seat->right[0]=.99;
        seat->late={.1,.1,.2};
    }
    bins[7].check[0].snrDb=24.999;
    bins[13].fit[0].repeatLeft[0]=.3;
    bins[19].check.clear();
    bins[33].check[0].repeatRight.clear();
    bins[40].check[0].late={1.,-1.,0.};
    // The second held-out position has adequate mid pressure but an
    // asymmetric common response. D increases the seat spread over B.
    Seat side=hold;
    side.left[0]+=C(0,-.45); side.right[0]+=C(0,-.45);
    side.left[1]+=C(0,.45); side.right[1]+=C(0,.45);
    bins[59].check.push_back(side);
    bins[65].limits={.55,.55,.55};
    auto p=design(first,bins,dry);
    require(p.bins.size()==bins.size(),"plan");
    for (int i:{7,13,19,33,40,z,65})
        require(p.bins[i].scale==0 && p.bins[i].weights==p.bins[i].base,"unsafe gate");
    require(p.bins[a].scale==1,"63 Hz lost");
    require(p.bins[59].scale<1,"seat variance");
    std::vector<Capture> sweeps(2);
    sweeps[1].validation=true;
    for (auto& cap:sweeps)
    {
        cap.outputs.resize(3);
        for (int j=0;j<3;++j)
        {
            auto& sweep=cap.outputs[j];
            sweep.left.resize(24000);
            sweep.right.resize(24000);
            sweep.left[0]=float((cap.validation?hold:s).left[j].real());
            sweep.right[0]=float((cap.validation?hold:s).right[j].real());
            sweep.repeatLeft=sweep.left;
            sweep.repeatRight=sweep.right;
            sweep.repeatLeft[20]=.0001f;
        }
    }
    auto captured=measured(first,bins,dry,sweeps);
    require(!captured.paths.empty() && captured.bins[a].scale==1,"repeat acquisition");
    sweeps[1].outputs[0].repeatLeft.clear();
    captured=measured(first,bins,dry,sweeps);
    require(!captured.paths.empty() && captured.bins[a].scale==0,"missing repeat");
    for (size_t i=1;i<bins.size();++i)
        require(std::abs(p.bins[i].scale-p.bins[i-1].scale)<=.25,"unsafe smoothing");
    std::printf("scales near 80 Hz:");
    for (int i=-4;i<=4;++i) std::printf(" %.2f",p.bins[z+i].scale);
    std::printf("\n");
    for (int i=1;i<=4;++i) require(p.bins[z+i].scale==.25*i,"ramp");
    C l{},r{};
    for (int j=0;j<3;++j)
    {
        l+=hold.left[j]*p.bins[a].weights[j][0];
        r+=hold.right[j]*p.bins[a].weights[j][0];
    }
    const double us=1e6*std::arg(l*std::conj(r))/(omega*48000*(first+a)*step);
    require(std::abs(us-450)<10,"wrong phase");
    room::AutoCalibrationProcessor stream;
    std::string error;
    require(stream.prepareDirectional(p,block,error),"prepare");
    for (auto& bin:bins) bin.check.clear();
    auto base=design(first,bins,dry);
    require(stream.publishDirectional(base,error) && !stream.publishDirectional(p,error),"publication");
    float x[block]{},y[3][block]{};
    const float* in[]={x,nullptr};
    float* out[]={y[0],y[1],y[2]};
    double worst=0;
    for (int k=0;k<2*taps;k+=block)
    {
        x[0]=k==0?1.f:0.f;
        counting=true;
        const bool ok=stream.processDirectional(in,out,block);
        counting=false;
        require(ok,"render");
        for (int j=0;j<3;++j) for (int t=0;t<block;++t)
        {
            const int pos=k+t-Convolver::partitionSize;
            const double expected=pos>=0 && pos<taps?p.paths[j*2].taps[pos]:0;
            require(std::isfinite(y[j][t]),"nonfinite");
            worst=std::max(worst,std::abs(y[j][t]-expected));
        }
    }
    require(stream.publishDirectional(p,error),"retire");
    // Exercise the transition with a non-silent signal and compare against B
    // on the same input clock. Use independent programme lanes.
    room::AutoCalibrationProcessor reference;
    require(reference.prepareDirectional(base,block,error),"reference");
    constexpr int frames=96000;
    juce::AudioBuffer<float> candidate(2,frames),baseline(2,frames);
    float right[block],ref[3][block]{};
    float* refOut[]={ref[0],ref[1],ref[2]};
    in[1]=right;
    juce::Random rng(1789);
    std::vector<double> timings;
    double peak=0;
    for (int k=-stream.directionalLatency();k<frames;k+=block)
    {
        for (int t=0;t<block;++t)
        {
            x[t]=.12f*(rng.nextFloat()-.5f);
            right[t]=.12f*(rng.nextFloat()-.5f);
        }
        const auto start=std::chrono::steady_clock::now();
        counting=true;
        const bool ok=stream.processDirectional(in,out,block);
        counting=false;
        timings.push_back(std::chrono::duration<double,std::micro>(std::chrono::steady_clock::now()-start).count());
        require(ok && reference.processDirectional(in,refOut,block),"continuous render");
        if (k<0) continue;
        for (int j=0;j<3;++j)
        {
            if (j<2)
            {
                candidate.copyFrom(j,k,y[j],block);
                baseline.copyFrom(j,k,ref[j],block);
            }
            for (float v:y[j]) peak=std::max(peak,double(std::abs(v)));
        }
    }
    require(peak<.2 && peak>.01,"time peak");
    std::sort(timings.begin(),timings.end());
    const auto p99=timings[timings.size()*99/100],p999=timings[timings.size()*999/1000];
    std::printf("transition peak=%g p99=%g p999=%g us\n",peak,p99,p999);
    test::writeMimoWav(candidate,"directional.wav");
    test::writeMimoWav(baseline,"modal.wav");
    auto rt=juce::File::getCurrentWorkingDirectory().getChildFile("directional.csv");
    require(rt.replaceWithText("name,new,p99_us,p999_us,budget_us\nbass,"+juce::String(allocations)+","
        +juce::String(p99)+","+juce::String(p999)+",2666.66\n"),"rt metrics");
    std::printf("63 Hz %.2f us, 80 Hz scale %.2f, FIR error %g new=%u\n",us,p.bins[z].scale,worst,allocations);
    require(worst<1e-5 && !allocations,"bank RT");
    return 0;
}
}
