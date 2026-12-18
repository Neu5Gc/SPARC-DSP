#pragma once

#include "JuceIncludes.h"

#include <array>
#include <optional>
#include <vector>

namespace xtc
{
enum class ChannelLayer
{
    inputSource = 0,
    hardwareOutput = 2
};

enum class OutputSourceSelect
{
    off = 0,
    programBusLeft,
    programBusRight,
    both,
    // Values 4..17 select input channels 3..16 after the first L/R SP pair.
    inputChannel3 = 4,
    // Additional feed sets use a flag; existing serialized values 0..17 are unchanged.
    inputSetFlag = 0x10000
};

enum class OutputRole
{
    speaker = 0,
    lfe,
    tr,
    headphone,
    none, // Unused hardware lane.
    custom
};

juce::String toDisplayString (OutputRole);
juce::String toPersistentString (OutputRole);
std::optional<OutputRole> outputRoleFromPersistentString (const juce::String&);
bool isTrOutput (OutputRole) noexcept;

enum class InputConvolutionMode
{
    off = 0,
    customFile = 4,
    matrixFile = 5
};

enum class PeqBandType
{
    bell = 0,
    lowShelf,
    highShelf,
    notch,
    highPass,
    lowPass
};

inline constexpr size_t defaultPeqBandCount = 10;
inline constexpr size_t maximumPeqBandCount = 32;
inline constexpr int programBusWidth = 2;
inline constexpr int maximumProcessorInputChannels = 16;

struct PeqBandConfig
{
    bool enabled = false;
    PeqBandType type = PeqBandType::bell;
    double frequencyHz = 1000.0;
    double gainDb = 0.0;
    double q = 1.0;
    bool operator==(const PeqBandConfig&) const = default;
};

std::vector<PeqBandConfig> makeDefaultPeqBands (size_t count = defaultPeqBandCount);
void sanitisePeqBandList (std::vector<PeqBandConfig>& bands);

// Common programme tone, independent of physical output and headphone correction.
struct InputToneConfig
{
    bool enabled = false;
    double gainDb = 0.0;
    std::vector<PeqBandConfig> peqBands = makeDefaultPeqBands();
    bool operator==(const InputToneConfig&) const = default;
};

bool validInputToneConfig (const InputToneConfig&) noexcept;

struct TrSlopeShapingConfig
{
    bool enabled = false;
    double pivotFrequencyHz = 80.0;
    double slopeDbPerOct = 0.0;
    double maxBoostDb = 12.0;
    double minCutDb = -120.0;
    bool operator==(const TrSlopeShapingConfig&) const = default;
};

struct TrCompressorConfig
{
    bool enabled = false;
    double thresholdDb = -18.0;
    double ratio = 4.0;
    double kneeDb = 6.0;
    double makeupDb = 0.0;
    double attackMs = 10.0;
    double releaseMs = 100.0;
    bool operator==(const TrCompressorConfig&) const = default;
};

struct ChannelDspConfig
{
    double gainDb = 0.0;
    double delayMs = 0.0;
    std::vector<PeqBandConfig> peqBands = makeDefaultPeqBands();
    TrSlopeShapingConfig trSlope;
    TrCompressorConfig trCompressor;
    double trDeviceGainDb = 0.0; // Post-compressor preference level per tactile device.
    bool operator==(const ChannelDspConfig&) const = default;
};

struct InputConvolutionConfig
{
    InputConvolutionMode mode = InputConvolutionMode::off;
    juce::String filePath;
    // -1 preserves legacy whole-file routing. Non-negative values select one
    // channel from a shared multichannel FIR for a mono processing path.
    int sourceChannelIndex = -1;
    bool operator==(const InputConvolutionConfig&) const = default;
};

struct InputChannelConfig
{
    ChannelDspConfig dsp;
    InputConvolutionConfig convolution;
};

// Physical device response, independent of room correction. The two retained
// instances below belong to different transducer roles and never migrate with
// a role change. FIRs use the same portable asset contract as output FIRs.
struct OutputResponseCalibration
{
    bool enabled = false;
    double gainDb = 0.0;
    std::vector<PeqBandConfig> peqBands = makeDefaultPeqBands();
    InputConvolutionConfig convolution;
    bool operator==(const OutputResponseCalibration&) const = default;
};

bool validOutputResponseCalibration(const OutputResponseCalibration&) noexcept;
juce::var serialiseOutputResponseCalibration(const OutputResponseCalibration&);
bool deserialiseOutputResponseCalibration(const juce::var&, OutputResponseCalibration&);

struct OutputChannelConfig
{
    struct SceneEndpoint
    {
        juce::String id;
        bool positioned=false;
        double azimuth=0,elevation=0,distance=1;
        double lowHz=20,highHz=20000;
        bool redirectBass=true,bassSupport=false;
        double bassWeight=1,direct=1,early=1,late=1,lfe=1;
        bool operator==(const SceneEndpoint&) const = default;
    };
    OutputSourceSelect source = OutputSourceSelect::off;
    OutputRole role = OutputRole::speaker;
    juce::String speakerPosition; // Empty is an unassigned legacy layout.
    SceneEndpoint endpoint;
    ChannelDspConfig dsp;
    InputConvolutionConfig convolution;
    OutputResponseCalibration speakerCalibration;
    OutputResponseCalibration trCalibration;
};

inline const OutputResponseCalibration* physicalResponseCalibration(const OutputChannelConfig& channel) noexcept
{
    if(channel.role==OutputRole::speaker || channel.role==OutputRole::lfe) return &channel.speakerCalibration;
    if(channel.role==OutputRole::tr) return &channel.trCalibration;
    return nullptr;
}

bool validSceneEndpoint(const OutputChannelConfig::SceneEndpoint&) noexcept;
juce::var serialiseSceneEndpoint(const OutputChannelConfig::SceneEndpoint&);
bool deserialiseSceneEndpoint(const juce::var&,OutputChannelConfig::SceneEndpoint&);
inline bool sameRenderedEndpoint(const OutputChannelConfig& a,const OutputChannelConfig& b)
{return a.role==b.role&&a.speakerPosition==b.speakerPosition&&a.endpoint==b.endpoint;}

struct LinkGroup
{
    ChannelLayer layer = ChannelLayer::inputSource;
    int hostChannel = -1;
    std::vector<int> memberChannels;
    int colourId = 0;
};

struct RoutingPreset
{
    juce::String name;
    double inputPreampDb = 0.0;
    InputToneConfig inputTone;
    std::vector<InputChannelConfig> inputChannels;
    std::vector<OutputChannelConfig> outputChannels;
    std::vector<LinkGroup> linkGroups;
    double atmosGainDb = 0.0;

    bool isValid() const noexcept
    {
        return name.trim().isNotEmpty();
    }
};

struct RoutingState
{
    double inputPreampDb = 0.0;
    InputToneConfig inputTone;
    std::vector<InputChannelConfig> inputChannels;
    std::vector<OutputChannelConfig> outputChannels;
    std::vector<LinkGroup> linkGroups;
    double atmosGainDb = 0.0; // Explicit decoded-Atmos trim; PCM is unchanged.
};

OutputSourceSelect outputSourceForInputChannel (int zeroBasedChannel) noexcept;
int inputChannelForOutputSource (OutputSourceSelect) noexcept;
bool isValidOutputSource (OutputSourceSelect) noexcept;
unsigned int outputSourceInputMask (OutputSourceSelect) noexcept;

juce::String toDisplayString (ChannelLayer);
juce::String toDisplayString (OutputSourceSelect);
juce::String toDisplayString (InputConvolutionMode);
juce::String toDisplayString (PeqBandType);
bool outputSourceIncludesProgramBus (OutputSourceSelect, int busIndex) noexcept;
OutputSourceSelect setOutputSourceProgramBusAssignment (OutputSourceSelect,
                                                        int busIndex,
                                                        bool shouldFeedOutput) noexcept;
InputConvolutionMode sanitiseInputConvolutionMode (int rawValue) noexcept;
}
