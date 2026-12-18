#pragma once

#include "JuceIncludes.h"

#include <cmath>
#include <map>
#include <memory>
#include <vector>

namespace xtc
{
class BrirData;
}

namespace xtc::shared_dummy_head
{
enum class SymmetrizeReference
{
    left = 1,
    right = 2
};

struct Settings
{
    SymmetrizeReference symmetrizeReference = SymmetrizeReference::left;
    int elevationAngleDeg = 0;
    int ipsilateralAngleDeg = 30;
    int contralateralAngleDeg = 30;
    int crossEarItdOffsetUs = 0;

    void sanitise() noexcept;
};

struct BinauralResponse
{
    std::vector<float> leftEar;
    std::vector<float> rightEar;
    double leftDelaySeconds = 0.0;
    double rightDelaySeconds = 0.0;
};

struct SofaSource
{
    juce::File sourceFile;
    juce::String sourceDescription;
    juce::String listenerShortName;
    double sampleRate = 0.0;
    int irLength = 0;
    // Full reviewed rings for geometry-linked interpolation; +60 is excluded.
    std::map<int, std::map<int, BinauralResponse>> responsesByElevationAndAzimuthDeg;
    double measurementDistanceMetres = 0.0;
    bool auditedPeakAligned = false; // Exact reviewed upstream file, not a generic SOFA assumption.
    juce::String qualitySummary;
    std::map<int, std::map<int, BinauralResponse>> frontalResponsesByElevationAndAzimuthDeg;

    bool isValid() const noexcept
    {
        return std::isfinite (sampleRate)
            && sampleRate > 0.0
            && irLength > 0
            && ! frontalResponsesByElevationAndAzimuthDeg.empty();
    }
};

struct LoadResult
{
    std::shared_ptr<const SofaSource> source;
    juce::String error;

    explicit operator bool() const noexcept
    {
        return source != nullptr;
    }
};

struct BuildResult
{
    std::shared_ptr<xtc::BrirData> measurement;
    juce::String error;
    juce::String summary;

    explicit operator bool() const noexcept
    {
        return measurement != nullptr;
    }
};

struct TimingInfo
{
    double originalItdUs = 0.0;
    double adjustedItdUs = 0.0;
    juce::String error;

    explicit operator bool() const noexcept
    {
        return error.isEmpty();
    }
};
} // namespace xtc::shared_dummy_head
