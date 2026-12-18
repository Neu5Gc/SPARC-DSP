#pragma once

#include "JuceIncludes.h"
#include "HeadTracking/HeadTrackingTypes.h"
#include "HeadTracking/OpenTrackUdpParser.h"

#include <cstdint>
#include <memory>
#include <optional>

namespace xtc::head_tracking
{
// A control-path-only loopback receiver for OpenTrack's UDP output. It retains
// source coordinates (centimetres/degrees); source-to-renderer conversion is a
// later policy layer.
struct OpenTrackUdpReceiverSnapshot
{
    bool listening = false;
    int boundPort = 0;
    std::optional<PoseSample> latestPose;
    std::uint64_t acceptedPackets = 0;
    std::uint64_t rejectedPackets = 0;
    OpenTrackUdpParseError lastParseError = OpenTrackUdpParseError::none;
    juce::String lastLifecycleError;
    // Advances only when a replacement listener is successfully published.
    // Packet sequence remains monotonic across sessions and cannot identify one.
    std::uint64_t sessionGeneration = 0;
};

class OpenTrackUdpReceiver final : private juce::Thread
{
public:
    OpenTrackUdpReceiver();
    ~OpenTrackUdpReceiver() override;

    // Binds only to loopback. Port zero asks the OS to choose an available
    // port, exposed through snapshot(). Calls are made from the control path.
    bool startListening (int requestedPort, juce::String& error);
    void stopListening();

    [[nodiscard]] OpenTrackUdpReceiverSnapshot snapshot() const;
    [[nodiscard]] static double nowSeconds() noexcept;

private:
    void run() override;
    void setLifecycleError (const juce::String& error, bool listening) noexcept;
    void recordStartFailure (const juce::String& error) noexcept;

    mutable juce::CriticalSection stateLock;
    std::unique_ptr<juce::DatagramSocket> socket;
    bool listening = false;
    int boundPort = 0;
    std::optional<PoseSample> latestPose;
    std::uint64_t nextSequence = 0;
    std::uint64_t sessionGeneration = 0;
    std::uint64_t acceptedPackets = 0;
    std::uint64_t rejectedPackets = 0;
    OpenTrackUdpParseError lastParseError = OpenTrackUdpParseError::none;
    juce::String lastLifecycleError;
};
} // namespace xtc::head_tracking
