#pragma once

#include "Capture/BrirMeasurementProcessor.h"
#include "Spatialization/SpatialLayout.h"

#include <functional>
#include <optional>

namespace xtc::measurements
{
/** Offline/control-thread sequence; PCM stems require a separately supplied
    Atmos authoring/encoding tool before consumer Atmos playback. */
struct LayoutSweepSettings
{
    double sampleRate = 48000.0;
    double durationSeconds = 5.0;
    double startHz = 10.0, endHz = 20000.0;
    double lfeStartHz = 10.0, lfeEndHz = 200.0;
    double levelDb = -18.0;
    double initialSilenceSeconds = 1.0, tailSeconds = 1.5;
    int responseSamples = 48000, responsePreSamples = 4800;
    std::string referenceChannelId = "FL";
};

struct LayoutSweepMapping
{
    std::string channelId;
    int outputChannel = -1; // Explicit zero-based physical/authoring route.
    double measurementTrimDb = 0.0; // Excitation only; recovery uses the exact emitted reference.
};

enum class LayoutSweepEventKind { preMarker, target, postMarker };

struct LayoutSweepEvent
{
    LayoutSweepEventKind kind = LayoutSweepEventKind::target;
    int targetIndex = -1, referenceIndex = 0, outputChannel = -1, startSample = 0;
};

struct LayoutSweepSequence
{
    LayoutSweepSettings settings;
    spatial::SpatialLayout layout;
    std::vector<LayoutSweepMapping> mapping;
    // Exact emitted samples, including playback gain. Indices: broad, LFE, marker.
    std::array<BrirMeasurementProcessor::PreparedSweep, 3> references;
    std::vector<LayoutSweepEvent> events;
    std::vector<std::vector<float>> eventSignals; // Frozen common level + per-output trim.
    int totalSamples = 0;
    juce::String error;
    explicit operator bool() const noexcept { return error.isEmpty() && ! events.empty(); }
};

using LayoutSweepCancel = std::function<bool()>;
// New acquisition order only. Loaded packages keep their recorded layout/order.
spatial::SpatialLayout layoutWithMeasuredSubwoofers(const spatial::SpatialLayout&, int count);
LayoutSweepSequence prepareLayoutSweepSequence (const spatial::SpatialLayout&,
    const std::vector<LayoutSweepMapping>&, const LayoutSweepSettings& = {});
const std::vector<float>& layoutSweepEventSignal (const LayoutSweepSequence&, const LayoutSweepEvent&);
bool exportLayoutSweepPackage (const LayoutSweepSequence&, const juce::File& newDirectory,
                              juce::String& error, const LayoutSweepCancel& = {});
LayoutSweepSequence loadLayoutSweepPackage (const juce::File& directory, juce::String& error,
                                           const LayoutSweepCancel& = {});

struct LayoutSweepClockMap
{
    // Recording coordinate = offsetSamples + sequence coordinate * rateRatio.
    // Automatic offset includes the fixed marker speaker's input-0 propagation.
    double offsetSamples = 0.0, rateRatio = 1.0;
};

struct LayoutSweepRecoveryOptions
{
    std::optional<LayoutSweepClockMap> knownClock;
    double maxStartOffsetSeconds = 10.0, maxDriftPpm = 400.0;
    // Isolated headphone couplers can have zero crosstalk. Only L->L
    // and R->R are measured in the simultaneous stereo headphone mode.
    bool headphoneDiagonalOnly = false;
};

bool layoutSweepChannelHasSignal (const std::vector<float>& response) noexcept;

struct LayoutSweepResponse
{
    std::string channelId;
    int outputChannel = -1;
    bool isLfe = false;
    std::vector<std::vector<float>> ears; // One omni or left then right; unchanged relative gain.
};

struct LayoutSweepRecovery
{
    std::vector<LayoutSweepResponse> responses;
    LayoutSweepClockMap clock;
    int referenceOriginSample = 0;
    bool usedKnownClock = false;
    juce::String report, error;
    explicit operator bool() const noexcept { return error.isEmpty() && ! responses.empty(); }
};

/** Common-clock, common-origin raw recovery. No per-path peak recentering,
    gain normalization, FDW, room correction or automatic ringing suppression. */
LayoutSweepRecovery recoverLayoutSweepRecording (const LayoutSweepSequence&,
    const std::vector<std::vector<float>>& monoOrStereoRecording,
    const LayoutSweepRecoveryOptions& = {}, const LayoutSweepCancel& = {});
bool readLayoutSweepRecording (const juce::File&, std::vector<std::vector<float>>&,
                               juce::String& error, const LayoutSweepCancel& = {});
}
