#pragma once
#include <array>
#include <cstdint>

namespace xtc::spatial
{
// Positive x forward, y left, z up. Quaternion rotates local into room coordinates.
struct ListenerPose; // SphericalHrtfBank.h
struct PosePort
{
    virtual bool latest(ListenerPose&,std::uint64_t& monotonicNs) const noexcept=0;
    virtual ~PosePort()=default;
};

struct ListeningPlan
{
    enum Room { original, tidy, redesign };
    enum Output { inherited, xtcPair, surround, direct };
    enum Content { music, multichannel, cinema };
    int room=original, preset=1, output=inherited, content=music;
    bool immersive=false, measuredTail=true;
    // Relative octave levels, not paths to a user's measurements.
    std::array<float,7> omniDb{};
    bool calibrated=false;
    int sendPercent=100;
    bool upmix() const noexcept {return output==surround;}
    bool physicalDirect(bool phones) const noexcept {return !phones&&output==direct;}
    bool canDesign(bool phones) const noexcept {return phones||output==xtcPair;}
    bool valid() const noexcept
    {
        for(float x:omniDb)if(!(x>=-120&&x<=120))return false;
        return sendPercent>=50&&sendPercent<=100&&room>=0&&room<=2&&preset>=0&&preset<=2&&output>=0&&output<=3&&content>=0&&content<=2;
    }
};
}
