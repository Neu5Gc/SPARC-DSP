#pragma once
#include "JuceIncludes.h"
#include <atomic>
#include <mutex>
#include <string>
#include <vector>

namespace xtc
{
// Control/UI helper only. mpv is user supplied, never linked or redistributed.
// All child-process and named-pipe work belongs to the owned worker thread.
class AtmosFilePlayer final : private juce::Thread
{
public:
    struct Device { juce::String id, name; };
    struct Configuration
    {
        juce::File executable, media;
        juce::String deviceId; // explicit wasapi/<ID>; default is rejected
        int audioTrack = 1; // mpv track ID, not array/channel index
    };
    enum class State { stopped, preparing, ready, playing, finished, failed };
    struct Snapshot
    {
        State state = State::stopped;
        juce::String message, codec, codecProfile, outputFormat, playerVersion, mediaSha256;
        bool atmosSignalled = false, bitstreamVerified = false;
        double positionSeconds = 0, durationSeconds = 0;
        std::vector<Device> devices;
    };
    AtmosFilePlayer();
    ~AtmosFilePlayer() override;
    // Both are non-blocking. False if a worker is still retiring; retry later.
    bool discover (const juce::File& executable);
    bool prepare (Configuration);
    void play(); // ready -> playing only after output format verification
    void stop(); // asynchronous; scoped child only
    Snapshot snapshot() const;
    static bool isBitstreamFormat (const juce::String&);
    static bool isAtmosProfile (const juce::String&);
private:
    friend struct LayoutSweepMeasurementTestAccess;
    void run() override;
    void publish (Snapshot);
    mutable std::mutex mutex;
    Snapshot current;
    Configuration config;
    bool discovery = false;
    std::atomic<bool> playRequested { false }, stopRequested { false };
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (AtmosFilePlayer)
};
}
