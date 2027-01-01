// SPDX-License-Identifier: AGPL-3.0-only
#include "Audio/Spatial/SceneRuntime.h"
#include "Audio/VirtualAvr/RoomCoordinates.h"
#include <stdexcept>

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
