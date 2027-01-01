// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "Audio/Routing/RoutingDsp.h"
#include "Brir/BrirData.h"

namespace xtc
{
// Immutable tap snapshots from the installed mono paths. Never reopen a file
// during design: its contents may have changed since the routing transaction.
struct BrirPlant
{
    using Fir = std::shared_ptr<const spatial::RmsOutputFir>;
    struct Lane
    {
        ChannelDspConfig room, device;
        Fir roomFir, deviceFir;
        int physical = -1;
        bool operator==(const Lane&) const = default;
    };
    std::array<Lane,2> lanes;
    bool valid = false;
    bool operator==(const BrirPlant&) const = default;

    static BrirPlant capture(const std::vector<OutputChannelConfig>& outputs,
                             const std::vector<Fir>& room, const std::vector<Fir>& device)
    {
        BrirPlant result;
        for (size_t i=0;i<outputs.size();++i)
        {
            const auto& o=outputs[i];
            if (o.role!=OutputRole::speaker || o.source==OutputSourceSelect::off) continue;
            const bool right=o.source==OutputSourceSelect::programBusRight;
            if (!right && o.source!=OutputSourceSelect::programBusLeft) return {};
            auto& lane=result.lanes[right ? 1 : 0];
            if (lane.physical>=0) return {};
            lane.physical=int(i);
            lane.room=o.dsp;
            if (o.convolution.mode!=InputConvolutionMode::off)
            {
                if (i>=room.size() || !room[i]) return {};
                lane.roomFir=room[i];
            }
            const auto& c=o.speakerCalibration;
            if (c.enabled)
            {
                lane.device.gainDb=c.gainDb;
                lane.device.peqBands=c.peqBands;
                if (c.convolution.mode!=InputConvolutionMode::off)
                {
                    if (i>=device.size() || !device[i]) return {};
                    lane.deviceFir=device[i];
                }
            }
        }
        result.valid=result.lanes[0].physical>=0 && result.lanes[1].physical>=0;
        return result;
    }

    // Design worker only. Match the live gain, fractional delay, PEQ and FIR
    // resampler. Keep linear support and a two-second IIR decay allowance.
    std::shared_ptr<BrirData> effective(const std::shared_ptr<BrirData>& raw) const
    {
        if (!raw || !raw->isPreEq()) return raw;
        if (!valid || raw->getSampleRate()!=48000 || raw->getNumSamples()<=0) return {};
        const int n=raw->getNumSamples();
        double supportSamples=n;
        for (const auto& lane:lanes)
        {
            double end=n+std::ceil(lane.room.delayMs*48);
            for (const auto* dsp:{&lane.room,&lane.device})
                if (std::any_of(dsp->peqBands.begin(),dsp->peqBands.end(),[](auto& b){return b.enabled;}))
                    end+=96000;
            for (const auto& f:{lane.roomFir,lane.deviceFir}) if (f)
            {
                if (f->taps.empty() || !(f->sampleRate>=8000)) return {};
                end+=std::ceil(f->taps.size()*48000./f->sampleRate);
            }
            if (!(end>=n && end<=4194304)) return {};
            supportSamples=std::max(supportSamples,end);
        }
        std::array<std::vector<float>,4> paths;
        for (int p=0;p<4;++p)
        {
            const auto& lane=lanes[p/2];
            auto& samples=paths[p];
            samples=raw->getChannel(ResponseChannel(p));
            if (int(samples.size())!=n) return {};
            samples.resize(size_t(supportSamples));
            auto apply=[&](const ChannelDspConfig& config,const Fir& f)
            {
                MonoDspChain dsp;
                dsp.prepare(48000,512);
                dsp.setConfig(config);
                juce::dsp::Convolution conv;
                if (f && f->taps.size()>1)
                {
                    juce::AudioBuffer<float> taps(1,int(f->taps.size()));
                    taps.copyFrom(0,0,f->taps.data(),taps.getNumSamples());
                    using Conv=juce::dsp::Convolution;
                    conv.loadImpulseResponse(std::move(taps),f->sampleRate,Conv::Stereo::no,Conv::Trim::no,Conv::Normalise::no);
                    conv.prepare({48000,512,1});
                }
                for (int k=0;k<int(supportSamples);k+=512)
                {
                    auto* ptr=samples.data()+k;
                    juce::AudioBuffer<float> buffer(&ptr,1,std::min(512,int(supportSamples)-k));
                    dsp.process(buffer);
                    if (!f) continue;
                    if (f->taps.size()==1) buffer.applyGain(f->taps.front());
                    else
                    {
                        juce::dsp::AudioBlock<float> audioBlock(buffer);
                        conv.process(juce::dsp::ProcessContextReplacing<float>(audioBlock));
                    }
                }
            };
            apply(lane.room,lane.roomFir);
            apply(lane.device,lane.deviceFir);
            for (float x:samples) if (!std::isfinite(x)) return {};
        }
        return raw->withOutputEq(std::move(paths));
    }
};
}
