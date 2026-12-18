#pragma once
#include "Mat21Lfe.h"
#include "SceneFrames.h"
#include <Objects/Mat21Input.h>
#include <algorithm>
#include <stdexcept>

namespace xtc::avr::mat2
{
// The app pans the sources in its own scene graph. Do not collapse them
// into a 7.1.4 bed or apply speaker gains at this boundary.
class Receiver
{
    using Input = sparc::objects::Mat21Input;
    using Bytes = std::span<const std::uint8_t>;
    static constexpr unsigned latency = LfeInterpolator::delay;
    static_assert(matDynamicChannels == sparc::objects::slots);
    static_assert(latency == Input::delay);
public:
    void startLive(bool joining, bool objects) noexcept
    {
        allowPartial=joining;
        dynamic=objects;
    }
    std::size_t pending() const noexcept { return used; }

    template<class Sink> void drain(Sink&& sink)
    {
        if (!locked) return;
        unsigned count=0;
        while(count<2*latency)
            for (const float sample : lfe.push(0.f))
                emit(output[count++],sample,{});
        sink(std::span<const Frame>(output.data(),count));
    }

    template<class Sink> void push(Bytes data, Sink&& sink)
    {
        constexpr std::uint8_t sync[]{0x72,0xf8,0x1f,0x4e,0x16,0};
        while (!data.empty())
        {
            // Only look for a word-aligned preamble when joining a stream.
            // Once locked, every period has to start at the predicted byte.
            if (!locked && !used)
            {
                if (data.size()<16) throw std::runtime_error("Unaligned MAT carrier.");
                if (!std::equal(std::begin(sync),std::end(sync),data.begin()))
                {
                    skipped+=16;
                    if (skipped>=Input::bytes || (!allowPartial &&
                        std::any_of(data.begin(),data.begin()+16,[](auto b){ return b!=0; })))
                        throw std::runtime_error("No aligned MAT 2.1 input.");
                    data=data.subspan(16);
                    continue;
                }
            }
            const auto n=std::min(data.size(),buffer.size()-used);
            std::copy_n(data.begin(),n,buffer.begin()+used);
            used+=n;
            data=data.subspan(n);
            if (used!=buffer.size()) continue;
            used=0;
            unsigned index=0;
            std::array<float,4> bass{};
            const auto result=Input::inspectPeriod(buffer,Input::Access::clear,
                [&](unsigned i,std::uint32_t mask,const sparc::objects::Positions& positions,
                    const sparc::objects::Bed& bed,const sparc::objects::Samples& sources)
                {
                    if (!i)
                    {
                        if (!dynamic && (mask || std::any_of(positions.begin(),positions.end(),
                                [](auto p){return p!=sparc::objects::Point{};})))
                            throw std::runtime_error("MAT 2.1 object playback disabled.");
                        if (!motion.begin(mask,positions,Input::frames/2))
                            throw std::runtime_error("Invalid MAT 2.1 position data.");
                    }
                    Frame incoming{};
                    incoming.mat.dynamicMask=mask;
                    // Wire FL FR C LFE SL SR BL BR ... becomes LFE FL FR C SL SR BL BR ...
                    for (unsigned k=0;k<matStaticChannels;++k)
                        if (k!=sparc::objects::LFE) incoming[k<3 ? k+1 : k]=bed[k];
                    sparc::objects::Positions points{};
                    if (!motion.next(points)) throw std::runtime_error("Missing object positions.");
                    for (unsigned k=0;k<matDynamicChannels;++k)
                    {
                        if (!(mask&(1u<<k))) continue;
                        const auto point=points[k];
                        incoming[matStaticChannels+k]=sources[k];
                        incoming.points[matStaticChannels+k]={point.right,point.back,point.height,1.f};
                    }
                    if (i%4==0) bass=lfe.push(bed[sparc::objects::LFE]);
                    emit(output[index++],bass[i%4],incoming);
                });
            if (result!=Input::Status::ok)
            {
                // A driver may send up to four setup periods before PCM.
                // They never authorize output. A full pair must validate and
                // no partial state may have been produced by the parser.
                if (!locked && !index && ++startup<=4) continue;
                throw std::runtime_error("Unsupported or damaged MAT 2.1 period.");
            }
            if (index!=output.size()) throw std::runtime_error("Incomplete MAT 2.1 period.");
            locked=true;
            sink(std::span<const Frame>(output));
        }
    }
private:
    void emit(Frame& out,float low,const Frame& current) noexcept
    {
        out=delay[cursor];
        delay[cursor]=current;
        cursor=(cursor+1)%latency;
        out.mat.staticMask=0xfff;
        out.mat.version=1;
        out.objects=true;
        out[0]=low;
    }
    bool dynamic=false,locked=false,allowPartial=false;
    unsigned skipped=0,startup=0,cursor=0;
    std::size_t used=0;
    std::array<std::uint8_t,Input::bytes> buffer{};
    std::array<Frame,latency> delay{};
    std::array<Frame,Input::frames> output{};
    sparc::objects::Motion motion;
    LfeInterpolator lfe;
};
}
