#pragma once
#include "LayoutSessionManifest.h"
#include "Measurements/LayoutSweepSequence.h"
#include <stdexcept>

namespace xtc::measurements
{
inline void populateSweeps(spatial::measurement::Take& take, const LayoutSweepSequence& sequence,
                           const std::vector<spatial::measurement::Observation>& observations, bool binaural)
{
    namespace pose = spatial::measurement;
    if (!take.sweeps.empty()) throw std::logic_error("Take already contains original sweeps");
    take.takeId=juce::Uuid().toString();
    for (const auto& event : sequence.events)
    {
        if (event.kind!=LayoutSweepEventKind::target) continue;
        const auto index=static_cast<size_t>(event.targetIndex);
        const auto& route=sequence.mapping.at(index);
        const int end=event.startSample+static_cast<int>(layoutSweepEventSignal(sequence,event).size());
        pose::Sweep sweep;
        sweep.sweepId=take.takeId+"-"+juce::String(event.targetIndex+1);
        sweep.physicalSpeakerId="output-"+juce::String(route.outputChannel+1);
        sweep.speaker=sequence.layout.channels.at(static_cast<size_t>(spatial::findChannel(sequence.layout,route.channelId)));
        sweep.firstWavChannel=1+event.targetIndex*(binaural ? 2 : 1);
        sweep.receiverKind=binaural ? pose::ReceiverKind::earPairBrir : pose::ReceiverKind::omniOrir;
        sweep.audioStartSec=event.startSample/sequence.settings.sampleRate;
        sweep.audioEndSec=end/sequence.settings.sampleRate;
        if (take.trackingEnabled)
            sweep.stats=pose::statistics(observations,event.startSample,end,
                                         static_cast<int>(.3*sequence.settings.sampleRate));
        take.sweeps.push_back(std::move(sweep));
    }
}
}
