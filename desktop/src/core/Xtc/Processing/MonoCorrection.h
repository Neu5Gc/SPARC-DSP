#pragma once
#include <functional>
#include "Xtc/Design/FilterDesignTypes.h"
#include <memory>

namespace xtc
{
// Canonical original-W identity available to both prepared and archived graphs.
std::uint64_t monoCorrectionParentFingerprint(const std::array<std::vector<float>,4>&,float trim,double sampleRate) noexcept;
// Immutable worker-built data. Original W remains separate and unchanged.
// x' = delayed(x) + [1,1] * convolve(c, delta); then the existing W/BRIR stage.
struct MonoCorrectionProfile
{
    static constexpr int version = 1; // Legacy wire identity; never reinterpret old profiles.
    int profileVersion = 1;
    generation::MonoCorrectionQuality quality = generation::MonoCorrectionQuality::legacy;
    int referenceDelaySamples = 0, overlapFactor = 2;
    generation::MonoCorrectionMode mode = generation::MonoCorrectionMode::off;
    double sampleRate = 0, budgetMs = 0;
    int analysisSize = 0;
    double detectorSeconds = .05, confidenceThreshold = .5;
    double levelGainDb = 0, energyGainUpper = 1;
    std::uint64_t parentFingerprint = 0;
    // v1: historical causal EQ minus unit at0. v2: symmetric EQ minus unit
    // at referenceDelaySamples; dry stereo includes that same reference delay.
    std::vector<float> delta;
    bool valid() const noexcept;
    int latencySamples() const noexcept;
    std::uint64_t fingerprint() const noexcept;
    juce::String description() const;
};

// OFF returns null without an error. Failure is distinct: nonempty error.
std::shared_ptr<const MonoCorrectionProfile> buildMonoCorrectionProfile(
    const DesignedFilterSet&, juce::String& error, const std::function<bool()>& cancelled = {});

// Control-thread prepare/destruction. Callback process/reset allocate nothing,
// take no locks and do no file/device work. No concurrent preparation permitted.
// Exact in-place/cross-lane alias is supported; shifted overlap is rejected.
class MonoCorrection final
{
public:
    MonoCorrection();
    ~MonoCorrection();
    MonoCorrection(MonoCorrection&&) noexcept;
    MonoCorrection& operator=(MonoCorrection&&) noexcept;
    bool prepare(std::shared_ptr<const MonoCorrectionProfile>, int maximumBlockSize, juce::String& error);
    void reset() noexcept;
    bool process(const float* left, const float* right, float* outputLeft, float* outputRight, int samples) noexcept;
    bool hasFault() const noexcept;
    int latencySamples() const noexcept;
    int warmupSamples() const noexcept;
    size_t memoryBytes() const noexcept;
private:
    struct State;
    std::unique_ptr<State> state;
};
}
