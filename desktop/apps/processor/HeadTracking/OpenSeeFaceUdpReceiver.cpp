#include "OpenSeeFaceUdpReceiver.h"

#include <array>

namespace xtc::head_tracking
{
namespace
{
constexpr int receiveWaitTimeoutMs = 100;
constexpr std::size_t maximumUdpPayloadBytes = 65535;
}

OpenSeeFaceUdpReceiver::OpenSeeFaceUdpReceiver()
    : juce::Thread ("SPARC DSP OpenSeeFace UDP receiver")
{
}

OpenSeeFaceUdpReceiver::~OpenSeeFaceUdpReceiver()
{
    stopListening();
    if (isThreadRunning())
    {
        waitForThreadToExit (-1);
        const juce::ScopedLock lock (stateLock);
        socket.reset();
        listening = false;
        boundPort = 0;
    }
}

bool OpenSeeFaceUdpReceiver::startListening (juce::String& error)
{
    error = {};
    stopListening();
    if (isThreadRunning())
    {
        error = "OpenSeeFace UDP receiver is still stopping.";
        setLifecycleError (error, false);
        return false;
    }

    auto newSocket = std::make_unique<juce::DatagramSocket>();
    if (! newSocket->bindToPort (0, "127.0.0.1"))
    {
        error = "Could not bind an ephemeral OpenSeeFace UDP port on 127.0.0.1.";
        setLifecycleError (error, false);
        return false;
    }

    const auto resolvedPort = newSocket->getBoundPort();
    if (resolvedPort <= 0)
    {
        newSocket->shutdown();
        error = "OpenSeeFace UDP receiver did not obtain a valid loopback port.";
        setLifecycleError (error, false);
        return false;
    }

    {
        const juce::ScopedLock lock (stateLock);
        socket = std::move (newSocket);
        listening = true;
        boundPort = resolvedPort;
        latestPose.reset();
        latestFrame.reset();
        acceptedDatagrams = 0;
        rejectedDatagrams = 0;
        receivedFaceRecords = 0;
        lastParseError = OpenSeeFacePacketError::none;
        lastLifecycleError = {};
    }

    startThread (juce::Thread::Priority::normal);
    return true;
}

void OpenSeeFaceUdpReceiver::stopListening()
{
    signalThreadShouldExit();

    juce::DatagramSocket* socketToShutdown = nullptr;
    {
        const juce::ScopedLock lock (stateLock);
        socketToShutdown = socket.get();
    }

    if (socketToShutdown != nullptr)
        socketToShutdown->shutdown();

    if (isThreadRunning() && ! waitForThreadToExit (1500))
    {
        setLifecycleError ("OpenSeeFace UDP receiver did not stop within 1500 ms.",
                           false);
        return;
    }

    const juce::ScopedLock lock (stateLock);
    socket.reset();
    listening = false;
    boundPort = 0;
    lastLifecycleError = {};
}

OpenSeeFaceUdpReceiverSnapshot OpenSeeFaceUdpReceiver::snapshot() const
{
    const juce::ScopedLock lock (stateLock);
    return {
        listening,
        boundPort,
        latestPose,
        latestFrame,
        acceptedDatagrams,
        rejectedDatagrams,
        receivedFaceRecords,
        lastParseError,
        lastLifecycleError
    };
}

double OpenSeeFaceUdpReceiver::nowSeconds() noexcept
{
    return juce::Time::getMillisecondCounterHiRes() * 0.001;
}

void OpenSeeFaceUdpReceiver::setLifecycleError (const juce::String& error,
                                                bool listeningState) noexcept
{
    const juce::ScopedLock lock (stateLock);
    listening = listeningState;
    lastLifecycleError = error;
}

void OpenSeeFaceUdpReceiver::run()
{
    std::array<std::byte, maximumUdpPayloadBytes> buffer {};

    while (! threadShouldExit())
    {
        juce::DatagramSocket* activeSocket = nullptr;
        {
            const juce::ScopedLock lock (stateLock);
            activeSocket = socket.get();
        }

        if (activeSocket == nullptr)
            return;

        const auto ready = activeSocket->waitUntilReady (true, receiveWaitTimeoutMs);
        if (threadShouldExit())
            return;
        if (ready == 0)
            continue;
        if (ready < 0)
        {
            setLifecycleError ("OpenSeeFace UDP receiver wait failed.", false);
            return;
        }

        const auto bytesRead = activeSocket->read (buffer.data(),
                                                   (int) buffer.size(),
                                                   false);
        if (threadShouldExit())
            return;
        if (bytesRead < 0)
        {
            setLifecycleError ("OpenSeeFace UDP receiver read failed.", false);
            return;
        }
        if (bytesRead == 0)
            continue;

        const auto parsed = OpenSeeFacePacketParser::parseDatagram (
            std::span<const std::byte> { buffer.data(), (std::size_t) bytesRead });
        const juce::ScopedLock lock (stateLock);
        receivedFaceRecords += parsed.faceCount;
        if (! parsed.succeeded())
        {
            ++rejectedDatagrams;
            lastParseError = parsed.error;
            continue;
        }

        ++acceptedDatagrams;
        lastParseError = OpenSeeFacePacketError::none;
        latestFrame = parsed.selectedFrame;
        latestPose = PoseSample {
            parsed.selectedFrame.sparcPose,
            nowSeconds(),
            ++nextSequence,
            LateralCoordinate {
                parsed.selectedFrame.meanNormalizedImageX,
                LateralCoordinateSpace::openSeeFaceNormalizedImageX
            },
            CameraPoseObservation {
                { parsed.selectedFrame.rawTranslation[0], parsed.selectedFrame.rawTranslation[1],
                  parsed.selectedFrame.rawTranslation[2] },
                parsed.selectedFrame.meanNormalizedImageX, parsed.selectedFrame.meanNormalizedImageY
            }
        };
    }
}
} // namespace xtc::head_tracking
