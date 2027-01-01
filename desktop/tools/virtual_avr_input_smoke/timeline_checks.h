#pragma once
#include "VirtualAvr/ObjectTimeline.h"
#include "VirtualAvr/RoomCoordinates.h"
#include "VirtualAvr/DriftClock.h"

inline void timelineChecks()
{
    using namespace xtc::avr;
    const auto near = [](double a, double b) { return std::abs(a-b) < 2.e-5; };
    for (const auto v : std::array<std::array<float,4>,8>{{
        {0,0,0,30}, {1,0,0,-30}, {0,1,0,110}, {1,1,0,-110},
        {.5f,0,0,0}, {.5f,1,0,180}, {0,.5f,0,70}, {1,.5f,0,-70}}})
    {
        const auto polar = roomPolar({v[0],v[1],v[2],1});
        require(near(std::remainder(polar[0]-v[3],360.),0), "Room coordinates disagree with positive-left Scene contract");
        require(near(polar[1],0) && near(polar[2],1), "Room distance/elevation mismatch");
    }
    require(near(roomPolar({.5f,.5f,1,1})[1],90), "Zenith position");
    require(near(roomPolar({.5f,0,1,1})[1],30), "Room-to-polar elevation scale");

    const auto event = [](std::uint64_t at, unsigned source, unsigned ramp, float gain)
    { return ObjectEvent{at,source,ramp,source==0?3u:1u,63,1,0,0,gain,0,0,0,0,1}; };
    ObjectTimeline timeline;
    std::vector<float> pcm(1536*16,.25f);
    std::vector<Frame> out(1536);
    const std::array events{event(0,0,0,1),event(32,1,64,1),event(1024,2,2048,.5f)};
    timeline.process(0,pcm,events,out);
    require(out[31].points[1].gain==0 && out[32].points[1].x==1 && out[32].points[1].gain==0,
            "Delayed first event must install target pose silently");
    require(near(out[64].points[1].gain,.5) && out[96].points[1].gain==1, "First dynamic ramp skipped");
    require(out[0].points[0].gain==1 && out[1535].points[15].gain==0, "LFE or unannounced-object gain");
    require(near(out[1535].points[2].gain,511./4096), "Long ramp first block");
    timeline.process(1536,pcm,{},out);
    require(near(out[0].points[2].gain,512./4096) && near(out[1535].points[2].gain,2047./4096),
            "2048-sample ramp or inherited metadata lost across blocks");
    const std::array updates{event(3079,1,8,0),event(3087,1,0,.75f)};
    timeline.process(3072,pcm,updates,out);
    require(near(out[0].points[2].gain,.5) && near(out[11].points[1].gain,.5)
            && near(out[15].points[1].gain,.75), "Off-grid replacement ramp/event clock");
    auto bad=std::array{event(4610,1,0,1),event(4609,2,0,1)};
    bool rejected=false; try { timeline.process(4608,pcm,bad,out); } catch (...) { rejected=true; }
    require(rejected, "Out-of-order metadata accepted at C ABI boundary");
    bad[0]=event(4608,1,2049,1); bad[1]=event(4609,2,0,1);
    rejected=false; try { timeline.process(4608,pcm,bad,out); } catch (...) { rejected=true; }
    require(rejected, "Unsupported ramp accepted");
}

inline void driftChecks()
{
    using namespace xtc::avr;
    for (int block : {64,128}) for (double ppm : {0.,100.,-100.,500.,-500.})
    {
        DriftClock clock; double position=0, low=2, high=0, total=0; int observations=0;
        for (int n=0;n<300*48000/block;++n)
        {
            const auto w=6144.+1536.*std::floor(n*double(block)*(1+ppm*1.e-6)/1536.);
            const auto available=w-position;
            require(available>3000 && available<8000, "Drift correction failed to bound queue latency");
            const double ratio=clock.advance(available,4800,block);
            require(std::abs(ratio-1)<=.001001, "Drift correction exceeded bound");
            position+=block*ratio;
            if(n*block>290*48000){low=std::min(low,ratio);high=std::max(high,ratio);total+=ratio;++observations;}
        }
        const double measured=1.e6*(total/observations-1);
        require(std::abs(measured-ppm)<25, "Steady clock mismatch not tracked");
        if(ppm==0) require((high-low)<.02e-6, "Matched clocks still modulated by JOC packet bursts");
        std::cout << "clock block="<<block<<" input_ppm="<<ppm<<" measured_ppm="<<measured
                  <<" ratio_swing_ppm="<<1.e6*(high-low)<<'\n';
    }
}
