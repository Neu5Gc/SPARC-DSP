// SPDX-License-Identifier: AGPL-3.0-only
#include "Audio/Spatial/SceneRuntime.h"
#include "Audio/VirtualAvr/RoomCoordinates.h"
#include "Audio/VirtualAvr/ObjectTimeline.h"
#include "Audio/VirtualAvr/PcmQueue.h"
#include "Ui/Spatial/ListeningRoomProjection.h"
#include "../tools/virtual_avr_input_smoke/truehd_object_fixture.h"
#include <stdexcept>
#include "CallbackAllocationProbe.h"

// Route a single decoded object through the same panner and output matrix as
// playback. Identity FIR paths make each speaker's output directly observable.
void checkRender(const std::vector<xtc::avr::Frame>& pcm)
{
    using namespace xtc::spatial;
    const auto layout = makeLayout(LayoutKind::atmos714);
    const int width = int(layout.channels.size());
    const int count = int(pcm.size());
    std::vector<MimoConvolver::Path> paths;
    for (int i = 0; i < width; ++i)
        paths.push_back({i, i, {1.f}});
    auto scene = std::make_unique<SceneRuntime>();
    juce::String why;
    if (!scene->prepare(pcmScene(8, false), layout, 32, width, count, paths, why))
        throw std::runtime_error("Scene setup: " + why.toStdString());
    juce::AudioBuffer<float> input(32, count), output(width, count);
    input.clear();
    output.clear();
    for (int i = 0; i < count; ++i)
        input.setSample(12, i, pcm[size_t(i)][12]);
    if (!scene->process(input, output, count, pcm.data()))
        throw std::runtime_error("Scene rejected decoded MAT");
    const auto& dot=scene->liveSources.slots[12];
    const auto polar=xtc::avr::roomPolar(pcm[1023].points[12]);
    if(!dot.object||std::abs(dot.rms-.5*std::sqrt(960./count))>1.e-6||std::abs(dot.azimuth-polar[0])>1.e-5)
        throw std::runtime_error("Live MAT position or energy diverged from decoder");
    const auto lateral = [&](int sample)
    {
        double balance = 0, sum = 0;
        for (int i = 0; i < width; ++i)
        {
            const auto value = output.getSample(i, sample);
            if (!std::isfinite(value) || value < 0)
                throw std::runtime_error("Non-finite or negative gain");
            sum += value;
            // Scene azimuth increases to the left. Report right minus left.
            balance -= value * std::sin(layout.channels[size_t(i)].azimuthDegrees * juce::MathConstants<double>::pi / 180.);
        }
        if (std::abs(sum - .5) > 1.e-5)
            throw std::runtime_error("Scene changed the isolated object's summed amplitude");
        return balance;
    };
    if (!(lateral(320) < -.01 && lateral(1023) > .01))
        throw std::runtime_error("Object did not travel left to right in the speaker feeds");

    auto sources=pcmScene(2,false);
    sources[0].kind=SceneSourceKind::object;
    if(!scene->prepare(sources,layout,32,width,count,paths,why))
        throw std::runtime_error("Object setup: "+why.toStdString());
    input.clear();
    for(int i=0;i<count;++i)input.setSample(0,i,.5f);
    for(double az:{-60.,0.,45.})
    {
        if(!scene->enqueue({0,-1,{az,20.,1.5},.5f,0.f})||!scene->process(input,output,count))
            throw std::runtime_error("Authored scene rejected event");
        const auto& point=scene->liveSources.slots[0];
        if(!point.object||point.azimuth!=az||point.elevation!=20||point.distance!=1.5||point.rms!=.25f)
            throw std::runtime_error("Authored object pose or RMS did not follow event");
    }
}

// Exercise the decoder clock, renderer, lock-free handoff and UI projection
// without creating a window or connecting an audio device.
void checkDecodedMotion()
{
    using namespace xtc::avr;
    using namespace xtc::spatial;
    constexpr int count = 40;
    const auto layout = makeLayout(LayoutKind::atmos714);
    const int width = int(layout.channels.size());
    std::vector<MimoConvolver::Path> paths;
    for (int i=0; i<width; ++i) paths.push_back({i,i,{1.f}});
    auto scene = std::make_unique<SceneRuntime>();
    juce::String why;
    if (!scene->prepare(pcmScene(8,false), layout, 32, width, 128, paths, why))
        throw std::runtime_error(why.toStdString());
    juce::AudioBuffer<float> input(32,count), output(width,count);
    LiveSourcePort port;
    ListeningRoomProjection room;
    room.bounds={0,0,600,600};
    ListeningRoomProjection::Trail trail;
    auto queue=std::make_unique<PcmQueue>();
    std::array<Frame,count> aligned{};
    const auto render = [&](std::span<const Frame> frames) {
        input.clear();
        output.clear();
        // Surround each observation with constant PCM so the sinc filter
        // and 128-sample startup fade cannot change the expected RMS.
        queue->reset();
        for (int i=0;i<8;++i)
            if (!queue->push(frames)) throw std::runtime_error("Object queue refused frames");
        queue->finish();
        allocations=0;
        counting=true;
        for (int i=0;i<5;++i)
            queue->pull(input.getArrayOfWritePointers(),32,count,aligned.data());
        const bool ok=scene->process(input,output,count,aligned.data());
        if (ok) port.publish(scene->liveSources);
        counting=false;
        if (!ok || allocations!=0)
            throw std::runtime_error("Decoded object render failed or allocated");
        LiveSources snapshot;
        if (!port.take(snapshot) || snapshot.slots[0].rms!=0 || snapshot.slots[2].rms!=0)
            throw std::runtime_error("LFE or silent lane leaked into trail");
        const auto& dot=snapshot.slots[1];
        const auto polar=roomPolar(frames.back().points[1]);
        if (aligned.back().trueHd!=frames.back().trueHd || !dot.object || std::abs(dot.rms-.25f)>1.e-6f ||
            std::abs(dot.azimuth-polar[0])>1.e-5 || std::abs(dot.elevation-polar[1])>1.e-5 ||
            std::abs(dot.distance-polar[2])>1.e-5)
            throw std::runtime_error("Decoded pose or energy changed");
        trail.advance(dot);
    };
    const auto moved = [&] {
        if (trail.count<2 || room.project(trail.history[0]).getDistanceFrom(room.project(trail.history[1]))<1.f)
            throw std::runtime_error("Stationary projected object");
    };
    ObjectTimeline joc;
    std::array<float,count*16> samples{};
    samples.fill(.25f);
    std::array<Frame,count> frames{};
    for (unsigned i=0; i<2; ++i) {
        const std::array events{
            ObjectEvent{i*count,0,0,3,63,.5,.5,0,1,0,0,0,0,1},
            ObjectEvent{i*count,1,i*32,1,63,double(i),.25,.5*i,1,0,0,0,0,1}};
        joc.process(i*count,samples,events,frames);
        render(frames);
    }
    moved();
    trail={};
    TrueHdScene truehd(render);
    auto block=truehd_fixture::block();
    truehd.accept(block);
    const auto next=truehd_fixture::points(2,62,62,15);
    block.info.base.sequence=1;
    block.info.base.firstSample=count;
    block.packets[0].length=block.info.bytes=unsigned(next.size());
    std::copy(next.begin(),next.end(),block.metadata.begin());
    truehd.accept(block);
    moved();
    input.clear();
    if (!scene->process(input,output,count,frames.data()) || scene->liveSources.slots[1].rms!=0)
        throw std::runtime_error("Silent object retained stale energy");
    std::printf("JOC timeline + TrueHD OAMD -> Scene -> live projection PASS new=0\n");
}
