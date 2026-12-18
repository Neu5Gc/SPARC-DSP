#pragma once

#include "JuceIncludes.h"

#include <cstddef>
#include <memory>
#include <vector>

namespace xtc
{
struct PersonalHrirDirection
{
    double azimuthDegrees = 0.0;
    double elevationDegrees = 0.0;
    double distanceMetres = 1.0;
    std::vector<float> leftEar;
    std::vector<float> rightEar;
    double leftDelaySeconds = 0.0;
    double rightDelaySeconds = 0.0;
};

namespace personal_hrir_sofa
{
struct DatasetLayoutResult
{
    std::size_t samplesPerMeasurement = 0;
    std::size_t measurementReceiverElements = 0;
    bool receiverPositionsVaryByMeasurement = false;
    juce::String error;

    explicit operator bool() const noexcept { return error.isEmpty(); }
};

/**
    Validates every size product before the loader or profile builder indexes
    SOFA-owned arrays. Exposed as a pure helper for hostile-dimension tests.
*/
DatasetLayoutResult preflightDatasetLayout (
    unsigned measurementCount,
    unsigned receiverCount,
    unsigned coordinateCount,
    unsigned irLength,
    std::size_t dataIrElements,
    std::size_t sourcePositionElements,
    std::size_t receiverPositionElements,
    std::size_t dataDelayElements,
    const juce::String& dataIrDimensionList,
    const juce::String& sourcePositionDimensionList,
    const juce::String& sourcePositionCoordinateType,
    const juce::String& sourcePositionCoordinateUnits,
    const juce::String& receiverPositionDimensionList,
    const juce::String& dataDelayDimensionList);

struct ReceiverOrderResult
{
    int leftReceiver = -1;
    int rightReceiver = -1;
    juce::String error;

    explicit operator bool() const noexcept
    {
        return leftReceiver >= 0 && rightReceiver >= 0 && error.isEmpty();
    }
};

/**
    Resolves SOFA +Y-left receiver order without mutating coordinates.
    Exposed as a pure helper so both R,C,I and R,C,M layouts can be regressed
    without manufacturing an HDF5 fixture.
*/
ReceiverOrderResult resolveReceiverOrder (
    const std::vector<float>& receiverPositions,
    int measurementCount,
    const juce::String& dimensionList,
    const juce::String& coordinateType,
    const juce::String& coordinateUnits);
} // namespace personal_hrir_sofa

struct PersonalHrirSample
{
    std::vector<float> leftEar;
    std::vector<float> rightEar;
    double azimuthDegrees = 0.0;
    juce::String error;

    explicit operator bool() const noexcept
    {
        return error.isEmpty() && ! leftEar.empty() && ! rightEar.empty();
    }
};

class PersonalHrirProfile;

struct PersonalHrirProfileResult
{
    std::shared_ptr<const PersonalHrirProfile> profile;
    juce::String error;

    explicit operator bool() const noexcept { return profile != nullptr; }
};

/**
    Immutable horizontal personal-HRIR field.

    Data.Delay is baked into query results. Interior directions are interpolated
    after aligning each ear independently to its interpolated total arrival, so
    sparse directional HRIRs do not create a double impulse merely because their
    delays differ.
*/
class PersonalHrirProfile
{
public:
    static PersonalHrirProfileResult create (
        juce::String sourceDescription,
        double sampleRate,
        std::vector<PersonalHrirDirection> directions);

    /** Loads the horizontal layer of a SimpleFreeFieldHRIR SOFA file. */
    static PersonalHrirProfileResult loadSimpleFreeFieldSofa (
        const juce::File& source,
        double maximumAbsoluteElevationDegrees = 1.0);

    PersonalHrirSample sampleHorizontal (double azimuthDegrees) const;

    double getSampleRate() const noexcept { return sampleRate; }
    int getIrLength() const noexcept { return irLength; }
    int getRenderedIrLength() const noexcept { return renderedIrLength; }
    double getDistanceMetres() const noexcept { return distanceMetres; }
    bool hasCircularHorizontalCoverage() const noexcept { return circularHorizontalCoverage; }
    const juce::String& getSourceDescription() const noexcept { return sourceDescription; }
    const juce::File& getSourceFile() const noexcept { return sourceFile; }
    const std::vector<PersonalHrirDirection>& getDirections() const noexcept { return directions; }

private:
    static PersonalHrirProfileResult createInternal (
        juce::File sourceFile,
        juce::String sourceDescription,
        double sampleRate,
        std::vector<PersonalHrirDirection> directions);

    juce::File sourceFile;
    juce::String sourceDescription;
    double sampleRate = 0.0;
    int irLength = 0;
    int renderedIrLength = 0;
    int renderLeadPaddingSamples = 0;
    int renderTrailPaddingSamples = 0;
    double distanceMetres = 0.0;
    bool circularHorizontalCoverage = false;
    std::vector<PersonalHrirDirection> directions;
};
} // namespace xtc
