#include "TrackedStereoXtc.h"
#include "Xtc/Unavailable.h"

namespace xtc::spatial
{
std::shared_ptr<const TrackedStereoXtcDesign> TrackedStereoXtcDesign::create (
    const std::vector<StereoBrir>&, ContinuousHrtfField::Settings,
    const PerceptualFieldSettings&, const HeadphoneRoomSettings&, const acoustic::EtcSettings&,
    double, juce::String& error, const std::function<bool()>&,
    std::shared_ptr<const LearnedHrtfModel>)
{
    error = xtcUnavailable;
    return {};
}

TrackedStereoXtcDesign::Snapshot TrackedStereoXtcDesign::design (
    const ListenerPose&, const std::function<bool()>&) const
{
    Snapshot failed;
    failed.error = xtcUnavailable;
    return failed;
}

void TrackedStereoXtcDesign::prepareLateCache() const {}
size_t TrackedStereoXtcDesign::lateCacheBytes() const noexcept { return 0; }

TrackedStereoXtc::~TrackedStereoXtc() = default;
bool TrackedStereoXtc::prepare (std::shared_ptr<const TrackedStereoXtcDesign>, int,
                                juce::String& error)
{
    error = xtcUnavailable;
    return false;
}
bool TrackedStereoXtc::enqueue (const ListenerPose&) noexcept { return false; }
bool TrackedStereoXtc::process (const float*const*, float*const*, int) noexcept { return false; }
size_t TrackedStereoXtc::memoryBytes() const noexcept { return 0; }
TrackedStereoXtc::Stats TrackedStereoXtc::stats() const noexcept { return {}; }
juce::String TrackedStereoXtc::detail() const { return xtcUnavailable; }
}
