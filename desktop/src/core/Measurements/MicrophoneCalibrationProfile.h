#pragma once

#include "JuceIncludes.h"

#include <optional>
#include <vector>

namespace xtc::measurements
{
enum class MicrophoneCalibrationCurveConvention
{
    responseToSubtract,
    correctionToAdd
};

enum class MicrophoneSensitivityKind
{
    none,
    rewSensitivityDbfsAt94,
    miniDspSensFactorDbfsAt94,
    physicalCalibrator
};

struct MicrophoneCalibrationPoint
{
    double frequencyHz = 1000.0;
    double levelDb = 0.0;
    std::optional<double> phaseDegrees;

    bool operator== (const MicrophoneCalibrationPoint&) const = default;
};

struct MicrophoneCalibrationProfile
{
    juce::String sourceName;
    juce::String sourceFormat;
    juce::String serialNumber;
    std::optional<double> analogGainDb;
    std::vector<MicrophoneCalibrationPoint> points;
    MicrophoneCalibrationCurveConvention convention = MicrophoneCalibrationCurveConvention::responseToSubtract;
    bool conventionAmbiguous = false;
    std::optional<double> sensitivityDbfsAt94DbSpl;
    MicrophoneSensitivityKind sensitivityKind = MicrophoneSensitivityKind::none;
    bool phaseAvailable = false;
    bool phaseComplete = false;

    [[nodiscard]] bool isValid (juce::String& error) const;
    [[nodiscard]] double frequencyCorrectionDbAt (double frequencyHz) const noexcept;
    [[nodiscard]] std::optional<double> fileSplOffsetDb() const noexcept;
    [[nodiscard]] juce::String describe() const;

    bool operator== (const MicrophoneCalibrationProfile&) const = default;
};

struct MicrophoneCalibrationState
{
    std::optional<MicrophoneCalibrationProfile> profile;
    bool applyFrequencyResponse = false;
    bool applySpl = false;
    std::optional<double> physicalCalibratorOffsetDb;
    std::optional<double> physicalCalibratorReferenceSpl;
    std::optional<double> physicalCalibratorMeasuredDbfs;
    double calibratorFrequencyHz = 1000.0;
    juce::String calibratedInputDeviceName;
    int calibratedPhysicalInputChannel = -1;

    [[nodiscard]] bool isValid (juce::String& error) const;
    [[nodiscard]] double effectiveFrequencyCorrectionDbAt (double frequencyHz) const noexcept;
    [[nodiscard]] std::optional<double> effectiveSplOffsetDb() const noexcept;
    [[nodiscard]] juce::String describe() const;

    bool operator== (const MicrophoneCalibrationState&) const = default;
};

struct MicrophoneCalibrationLoadResult
{
    std::optional<MicrophoneCalibrationProfile> profile;
    juce::String error;
    juce::StringArray warnings;

    explicit operator bool() const noexcept { return profile.has_value(); }
};

MicrophoneCalibrationLoadResult loadMicrophoneCalibrationFile (const juce::File&);
} // namespace xtc::measurements
