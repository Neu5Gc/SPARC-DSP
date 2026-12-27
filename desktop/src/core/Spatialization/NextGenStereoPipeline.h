#pragma once
#include "../AdaptiveXtc/MasterFlagshipV2Renderer.h"
#include "../AdaptiveXtc/BeatBacchXtcRenderer.h"
#include "DynamicVirtualRoomProcessor.h"
#include "NearfieldDistanceProcessor.h"

namespace xtc::spatial
{
// Optional 48 kHz stereo insert. Room includes its own distance model.
// Install banks while stopped. Their backing arrays follow VirtualRoomBank's
// lifetime contract. Config publication is single-producer, audio is sole reader.
class NextGenStereoPipeline final
{
  public:
    using Beat = adaptive::BeatBacchXtcRenderer;
    enum class Space
    {
        off,
        nearfield,
        room
    };
    struct Config
    {
        Space space = Space::off;
        bool beat = false;
        double distanceMetres = 2, leftCosine = 0;
    };
    bool prepare(double rate, int maxBlock) noexcept;
    bool installMaster(const Beat::Bank&) noexcept;
    bool installRoom(const VirtualRoomBank &) noexcept;
    bool setBeatBank(const Beat::Bank &) noexcept;
    bool setConfig(Config) noexcept;
    void reset() noexcept;
    // Audio owner. Call in order with the same frame count. processBeat
    // blends the parallel R3 result into an already rendered legacy output.
    void processSpace(float *l, float *r, int n, double yaw, double pitch) noexcept;
    void processBeat(const float *l, const float *r, float *outL, float *outR, int n, bool allowed, bool protect=false, float lateralMm=0) noexcept;
    int spaceDelay() const noexcept
    {
        return roomMix || nearMix ? 128 : 0;
    }
    bool beatSelected() const noexcept
    {
        return beatMix == fade;
    }
    bool beatActive() const noexcept
    {
        return beatMix != 0;
    }

  private:
    static constexpr int B = 128, fade = 512;
    static_assert(std::atomic<unsigned>::is_always_lock_free);
    Config pages[3]{};
    std::atomic<unsigned> mailbox{1};
    unsigned writer = 0, reader = 2;
    Beat beat;
    DynamicVirtualRoomProcessor room;
    NearfieldDistanceProcessor nearfield;
    VirtualRoomBank roomBank;
    Beat::Bank initialBeat;
    float planar[2][B]{}, pairs[2 * B]{}, nearOut[2 * B]{}, roomOut[2 * B]{};
    adaptive::MasterFlagshipV2Renderer master;
    bool useMaster=false;
    int fill = 0, warm = 0, nearMix = 0, roomMix = 0, beatMix = 0, maximum = 0;
    bool hasRoom = false, hasBeat = false, started = false, beatStarted = false;
};
} // namespace xtc::spatial
