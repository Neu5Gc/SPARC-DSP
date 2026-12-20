#pragma once

#include "Xtc/Generation/GeneratorSettings.h"
#include "Brir/BrirConditioning.h"
#include "Brir/BrirData.h"
#include "Brir/BrirHeadModelItd.h"
#include "JuceIncludes.h"
#include "Math/ComplexMatrix2x2.h"
#include "Xtc/Design/Models/XtcDesignContext.h"

#include <complex>
#include <memory>
#include <vector>

namespace xtc::adaptive
{
using Complex = std::complex<double>;

inline constexpr double publicStaticMinimumRegularizationOffDb = -120.0;
inline constexpr double publicStaticMaximumMinimumRegularizationDb = -20.0;
inline constexpr double publicStaticDefaultMinimumRegularizationDb = -50.0;

enum class StaticDesignSource
{
    sharedDummySymmetric,
    personalizedMeasuredBrir,
    sharedGeometryAsymmetric,
    // Same asymmetric solve; explicit endpoint policy for geometry-linked
    // band-limited 5128 HRIRs. Legacy shared tracking retains the value above.
    sharedGeometryBandLimited
};

struct Settings
{
    generation::Settings generator;
    double outputGainDb = -6.0;
    double bypassGainOffsetDb = 0.0;
    int filterLength = 4096;
    int designDelaySamples = 2048;
    xtc::BrirConditioningMode designConditioningMode = xtc::BrirConditioningMode::original;
    bool designFdwEnabled = false;
    double designFdwCycles = 6.0;
    double designTimeWindowMs = 10.0;
    bool averageLeftRightItdForDesign = false; // Legacy explicit API only; no visible control.
    bool headModelItdCorrection = false;
    std::shared_ptr<const BrirData> headModelItdReference;
    juce::String headModelItdUnavailableReason;
    double publicStaticMaximumColorationDb = 5.0;
    double publicStaticMinimumRegularizationDb =
        publicStaticDefaultMinimumRegularizationDb;
};

struct Design
{
    Settings settings;
    StaticDesignSource staticDesignSource = StaticDesignSource::personalizedMeasuredBrir;
    std::shared_ptr<BrirData> designMeasurement;
    std::shared_ptr<xtc::design::XtcDesignContext> context;
    std::vector<double> frequenciesHz;
    std::vector<xtc::ComplexMatrix2x2> systemMatrices;
    juce::String summary;
    HeadModelItdReport headModelItdReport;

    bool isValid() const noexcept
    {
        return context != nullptr && ! frequenciesHz.empty();
    }
};

struct StaticFrequencyData
{
    std::vector<double> frequenciesHz;
    std::vector<xtc::ComplexMatrix2x2> systemMatrices;
};

constexpr double epsilon = 1.0e-9;

xtc::ComplexMatrix2x2 sampleSystemMatrix (const Design&, double frequencyHz);
std::shared_ptr<BrirData> buildDesignMeasurement (const BrirData&, const Settings&, HeadModelItdReport* = nullptr);
std::shared_ptr<Design> createDesign (const BrirData&,
                                      const Settings&,
                                      StaticDesignSource);
StaticFrequencyData buildStaticFrequencyData (const Design&, double sampleRate, int fftSize);
} // namespace xtc::adaptive
