#pragma once

#include "HeadTracking/HeadTrackingTypes.h"
#include "HeadTracking/OpenSeeFacePacketParser.h"
#include "JuceIncludes.h"

#include <cstdint>
#include <memory>
#include <optional>

namespace xtc::head_tracking
{
struct OpenSeeFaceUdpReceiverSnapshot
{
    bool listening = false;
    int boundPort = 0;
    std::optional<PoseSample> latestPose;
    std::optional<OpenSeeFaceFrame> latestFrame;
    std::uint64_t acceptedDatagrams = 0;
    std::uint64_t rejectedDatagrams = 0;
    std::uint64_t receivedFaceRecords = 0;
    OpenSeeFacePacketError lastParseError = OpenSeeFacePacketError::none;
    juce::String lastLifecycleError;
};

/** Loopback-only receiver for stock OpenSeeFace v1.20.4 UDP packets. */
class OpenSeeFaceUdpReceiver final : private juce::Thread
{
public:
    OpenSeeFaceUdpReceiver();
    ~OpenSeeFaceUdpReceiver() override;

    /** Bind an OS-selected loopback port for a subsequently launched helper. */
    bool startListening (juce::String& error);
    void stopListening();

    [[nodiscard]] OpenSeeFaceUdpReceiverSnapshot snapshot() const;
    [[nodiscard]] static double nowSeconds() noexcept;

private:
    void run() override;
    void setLifecycleError (const juce::String&, bool listeningState) noexcept;

    mutable juce::CriticalSection stateLock;
    std::unique_ptr<juce::DatagramSocket> socket;
    bool listening = false;
    int boundPort = 0;
    std::optional<PoseSample> latestPose;
    std::optional<OpenSeeFaceFrame> latestFrame;
    std::uint64_t nextSequence = 0;
    std::uint64_t acceptedDatagrams = 0;
    std::uint64_t rejectedDatagrams = 0;
    std::uint64_t receivedFaceRecords = 0;
    OpenSeeFacePacketError lastParseError = OpenSeeFacePacketError::none;
    juce::String lastLifecycleError;
};
} // namespace xtc::head_tracking
