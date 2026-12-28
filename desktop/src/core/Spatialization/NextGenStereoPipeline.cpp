#include "NextGenStereoPipeline.h"
#include <algorithm>
#include <cmath>

namespace xtc::spatial
{
using Pipeline = NextGenStereoPipeline;
bool Pipeline::prepare(double rate, int maxBlock) noexcept
{
    reset();
    maximum = 0;
    if (!beat.prepare(rate, maxBlock) || !nearfield.prepare(rate, B, 1) || !room.prepare(rate, B, 2))
        return false;
    if (hasRoom && !room.setBank(roomBank))
        return false;
    if (hasBeat && !beat.setConfig(initialBeat))
        return false;
    maximum = maxBlock;
    return true;
}

bool Pipeline::installRoom(const VirtualRoomBank &bank) noexcept
{
    if (!maximum || !room.setBank(bank))
        return false;
    roomBank = bank;
    hasRoom = true;
    reset();
    return true;
}

bool Pipeline::installMaster(const Beat::Bank& bank) noexcept
{
    if (!setBeatBank(bank)) return false;
    // A single BRIR only calibrates the centre. Fade to dry at the edges or on pose loss.
    constexpr int stride=4*Beat::activeTaps;
    float taps[4*stride]{};
    for (int cell : {0,1,3})
        taps[cell*stride]=taps[cell*stride+3]=1.f;
    for(int k=0;k<Beat::activeTaps;++k)
        for(int s=0;s<2;++s)
            for(int i=0;i<2;++i)
                taps[2*stride+4*k+2*s+i]=bank.coefficient(s,k,i);
    useMaster=master.prepare(48000,taps,Beat::activeTaps);
    return useMaster;
}

bool Pipeline::setBeatBank(const Beat::Bank &bank) noexcept
{
    if (!bank || bank.leftLatency() || bank.rightLatency() || !beat.setConfig(bank))
        return false;
    useMaster=false;
    initialBeat = bank;
    hasBeat = true;
    return true;
}

bool Pipeline::setConfig(Config c) noexcept
{
    if (c.space != Space::off && c.space != Space::nearfield && c.space != Space::room)
        return false;
    if (!maximum || (c.beat && !hasBeat) || (c.space == Space::room && !hasRoom) ||
        !(c.distanceMetres >= .3 && c.distanceMetres <= 3) || !(std::abs(c.leftCosine) <= 1))
        return false;
    pages[writer] = c;
    writer = mailbox.exchange(writer | 4u, std::memory_order_acq_rel) & 3u;
    return true;
}

void Pipeline::reset() noexcept
{
    started = beatStarted = false;
    nearMix = roomMix = beatMix = fill = warm = 0;
    // Histories are cleared lazily at the next activation. No work on dry blocks.
}

void Pipeline::processSpace(float *l, float *r, int n, double yaw, double pitch) noexcept
{
    if (!maximum || !l || !r || n <= 0 || n > maximum)
        return;
    if (mailbox.load(std::memory_order_acquire) & 4u)
        reader = mailbox.exchange(reader, std::memory_order_acq_rel) & 3u;
    const auto c = pages[reader];
    if (c.space == Space::off && n > (std::max)(nearMix, roomMix))
    {
        // A dry suffix has the same effect as a separate dry callback.
        n = (std::max)(nearMix, roomMix);
        started = false;
        if (!n)
            return;
    }
    else if (!started)
    {
        nearfield.reset();
        if (hasRoom)
            room.reset();
        fill = warm = 0;
        started = true;
    }
    // One hop of buffering for both fixed-128 renderers. Keep both histories
    // running during switches. Integer ramps return exactly to dry on reversal.
    for (int i = 0; i < n; ++i)
    {
        planar[0][fill] = pairs[2 * fill] = l[i];
        planar[1][fill] = pairs[2 * fill + 1] = r[i];
        if (warm >= 2)
        {
            nearMix = std::clamp(nearMix + (c.space == Space::nearfield ? 1 : -1), 0, fade);
            roomMix = std::clamp(roomMix + (c.space == Space::room ? 1 : -1), 0, fade);
            for (int s = 0; s < 2; s++)
            {
                auto &x = (s ? r : l)[i];
                const int j = 2 * fill + s;
                x = ((fade - nearMix - roomMix) * x + nearMix * nearOut[j] + roomMix * roomOut[j]) / fade;
            }
        }
        if (++fill == B)
        {
            const float *inputs[] = {planar[0], planar[1]};
            const float *pair = pairs;
            nearfield.setConfig(0, {c.distanceMetres, c.leftCosine});
            nearfield.process(&pair, nearOut);
            if (hasRoom)
            {
                DynamicVirtualRoomProcessor::Config cfg;
                cfg.distanceMetres = c.distanceMetres;
                for (auto &s : cfg.sensors)
                {
                    s.yaw = yaw;
                    s.pitch = pitch;
                }
                if (!room.setConfig(cfg) || !room.process(inputs, roomOut))
                    std::copy_n(pairs, 2 * B, roomOut);
            }
            fill = 0;
            if (warm < 2)
                ++warm;
        }
    }
}

void Pipeline::processBeat(const float *l, const float *r, float *outL, float *outR, int n, bool allowed, bool protect, float lateralMm) noexcept
{
    if (!allowed)
    {
        beatMix = 0;
        beatStarted = false;
        return;
    }
    const bool on = pages[reader].beat;
    if (!maximum || !l || !r || !outL || !outR || n <= 0 || n > maximum)
        return;
    if (!on && n > beatMix)
    {
        n = beatMix;
        beatStarted = false;
        if (!n)
            return;
    }
    else if (!beatStarted)
    {
        if(useMaster)master.reset();else beat.reset();
        beatStarted = true;
    }
    for (int pos = 0; pos < n;)
    {
        const int count = (std::min)(B, n - pos);
        float a[B], b[B];
        if (!(useMaster ? master.process(l + pos,r + pos,a,b,lateralMm,!protect,count)
                        : beat.process(l + pos, r + pos, a, b, count)))
            return;
        for (int i = 0; i < count; ++i)
        {
            beatMix = std::clamp(beatMix + (on ? 1 : -1), 0, fade);
            outL[pos + i] = ((fade - beatMix) * outL[pos + i] + beatMix * a[i]) / fade;
            outR[pos + i] = ((fade - beatMix) * outR[pos + i] + beatMix * b[i]) / fade;
        }
        pos += count;
    }
}
} // namespace xtc::spatial
