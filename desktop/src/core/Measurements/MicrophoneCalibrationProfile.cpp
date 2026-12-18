#include "MicrophoneCalibrationProfile.h"

#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <cmath>
#include <limits>

namespace xtc::measurements
{
namespace
{
constexpr auto maximumCalibrationFileBytes = 4 * 1024 * 1024;
constexpr auto maximumCalibrationPoints = 65536;
constexpr auto maximumAbsoluteResponseDb = 240.0;
constexpr auto minimumSensitivityDbfs = -240.0;
constexpr auto maximumSensitivityDbfs = 20.0;
constexpr auto maximumAbsoluteAnalogGainDb = 120.0;
constexpr auto maximumCalibratorFrequencyHz = 200000.0;
constexpr auto minimumCalibratorReferenceSpl = 20.0;
constexpr auto maximumCalibratorReferenceSpl = 200.0;
constexpr auto minimumMeasuredDbfs = -240.0;
constexpr auto maximumMeasuredDbfs = 20.0;
constexpr auto minimumPhysicalOffsetDb = -40.0;
constexpr auto maximumPhysicalOffsetDb = 240.0;
constexpr auto maximumSourceNameCharacters = 512;
constexpr auto maximumSourceFormatCharacters = 128;
constexpr auto maximumSerialNumberCharacters = 256;
constexpr auto maximumDeviceNameCharacters = 512;

bool finite (double value) noexcept { return std::isfinite (value); }
bool positiveFinite (double value) noexcept { return finite (value) && value > 0.0; }

std::optional<double> readFirstNumber (const juce::String& text)
{
    const auto utf8 = text.toStdString();
    for (auto index = size_t { 0 }; index < utf8.size(); ++index)
    {
        const auto character = utf8[index];
        if (! ((character >= '0' && character <= '9') || character == '+' || character == '-' || character == '.'))
            continue;
        errno = 0;
        char* end = nullptr;
        const auto value = std::strtod (utf8.c_str() + index, &end);
        if (end != utf8.c_str() + index && errno != ERANGE && finite (value))
            return value;
    }
    return std::nullopt;
}

bool parseStrictNumber (const juce::String& token, double& value)
{
    const auto utf8 = token.toStdString();
    if (utf8.empty())
        return false;
    errno = 0;
    char* end = nullptr;
    value = std::strtod (utf8.c_str(), &end);
    return end == utf8.c_str() + utf8.size() && errno != ERANGE && finite (value);
}

bool parseDataRow (const juce::String& source, MicrophoneCalibrationPoint& point, bool& hasPhase)
{
    auto line = source.trim();
    if (line.isEmpty() || line.startsWithChar ('#') || line.startsWithChar (';'))
        return false;

    line = line.replaceCharacter (',', ' ').replaceCharacter ('\t', ' ');
    juce::StringArray tokens;
    tokens.addTokens (line, " ", "");
    tokens.removeEmptyStrings();
    if (tokens.size() < 2 || tokens.size() > 3)
        return false;

    if (! parseStrictNumber (tokens[0], point.frequencyHz) || ! parseStrictNumber (tokens[1], point.levelDb))
        return false;
    point.phaseDegrees.reset();
    if (tokens.size() == 3)
    {
        double phase = 0.0;
        if (! parseStrictNumber (tokens[2], phase))
            return false;
        point.phaseDegrees = phase;
        hasPhase = true;
    }
    return true;
}

bool looksLikeNumericDataRow (const juce::String& source)
{
    auto line = source.trim().replaceCharacter (',', ' ').replaceCharacter ('\t', ' ');
    juce::StringArray tokens;
    tokens.addTokens (line, " ", "");
    tokens.removeEmptyStrings();
    if (tokens.size() < 2)
        return false;
    const auto first = tokens[0].toLowerCase();
    return first.startsWithChar ('+') || first.startsWithChar ('-') || first.startsWithChar ('.')
        || (first[0] >= '0' && first[0] <= '9') || first == "nan" || first == "inf" || first == "infinity";
}

juce::String conventionDescription (MicrophoneCalibrationCurveConvention convention)
{
    return convention == MicrophoneCalibrationCurveConvention::responseToSubtract
        ? "response (subtracted)" : "correction (added)";
}
} // namespace

bool MicrophoneCalibrationProfile::isValid (juce::String& error) const
{
    if (sourceName.length() > maximumSourceNameCharacters
        || sourceFormat.length() > maximumSourceFormatCharacters
        || serialNumber.length() > maximumSerialNumberCharacters)
    {
        error = "Microphone calibration text metadata is too long.";
        return false;
    }
    if (points.empty() && ! sensitivityDbfsAt94DbSpl.has_value())
    {
        error = "Microphone calibration contains neither frequency response nor sensitivity.";
        return false;
    }
    if (convention != MicrophoneCalibrationCurveConvention::responseToSubtract
        && convention != MicrophoneCalibrationCurveConvention::correctionToAdd)
    {
        error = "Microphone calibration curve convention is invalid.";
        return false;
    }
    if (sensitivityKind < MicrophoneSensitivityKind::none
        || sensitivityKind > MicrophoneSensitivityKind::physicalCalibrator)
    {
        error = "Microphone sensitivity source is invalid.";
        return false;
    }
    if (sensitivityDbfsAt94DbSpl.has_value()
        && (! finite (*sensitivityDbfsAt94DbSpl)
            || *sensitivityDbfsAt94DbSpl < minimumSensitivityDbfs
            || *sensitivityDbfsAt94DbSpl > maximumSensitivityDbfs
            || sensitivityKind == MicrophoneSensitivityKind::none))
    {
        error = "Microphone sensitivity is outside the supported dBFS range or has no source.";
        return false;
    }
    if (! sensitivityDbfsAt94DbSpl.has_value() && sensitivityKind != MicrophoneSensitivityKind::none)
    {
        error = "Microphone sensitivity source requires a value.";
        return false;
    }
    if (analogGainDb.has_value()
        && (! finite (*analogGainDb)
            || std::abs (*analogGainDb) > maximumAbsoluteAnalogGainDb))
    {
        error = "Analog gain is outside the supported range.";
        return false;
    }
    if (phaseComplete && ! phaseAvailable)
    {
        error = "Complete phase data requires phase availability.";
        return false;
    }
    if (! points.empty() && points.size() < 2)
    {
        error = "Frequency-response calibration requires at least two points.";
        return false;
    }

    auto previousFrequency = 0.0;
    auto phaseCount = 0;
    for (const auto& point : points)
    {
        if (! positiveFinite (point.frequencyHz) || ! finite (point.levelDb)
            || point.frequencyHz > maximumCalibratorFrequencyHz
            || std::abs (point.levelDb) > maximumAbsoluteResponseDb
            || point.frequencyHz <= previousFrequency)
        {
            error = "Calibration points exceed the supported range or are not strictly increasing.";
            return false;
        }
        if (point.phaseDegrees.has_value())
        {
            if (! finite (*point.phaseDegrees))
            {
                error = "Calibration phase values must be finite.";
                return false;
            }
            ++phaseCount;
        }
        previousFrequency = point.frequencyHz;
    }
    if (phaseAvailable != (phaseCount > 0) || phaseComplete != (! points.empty() && phaseCount == (int) points.size()))
    {
        error = "Calibration phase metadata does not match the points.";
        return false;
    }
    error.clear();
    return true;
}

double MicrophoneCalibrationProfile::frequencyCorrectionDbAt (double frequencyHz) const noexcept
{
    juce::String error;
    if (! positiveFinite (frequencyHz) || points.size() < 2 || ! isValid (error)
        || frequencyHz < points.front().frequencyHz || frequencyHz > points.back().frequencyHz)
        return 0.0;

    const auto convert = [this] (double level) { return convention == MicrophoneCalibrationCurveConvention::responseToSubtract ? -level : level; };
    const auto upper = std::lower_bound (points.begin(), points.end(), frequencyHz,
                                         [] (const auto& point, double value) { return point.frequencyHz < value; });
    if (upper == points.begin())
        return convert (upper->levelDb);
    if (upper == points.end())
        return convert (points.back().levelDb);
    if (upper->frequencyHz == frequencyHz)
        return convert (upper->levelDb);
    const auto& lower = *std::prev (upper);
    const auto t = (std::log (frequencyHz) - std::log (lower.frequencyHz))
                 / (std::log (upper->frequencyHz) - std::log (lower.frequencyHz));
    const auto result = convert (lower.levelDb + t * (upper->levelDb - lower.levelDb));
    return finite (result) ? result : 0.0;
}

std::optional<double> MicrophoneCalibrationProfile::fileSplOffsetDb() const noexcept
{
    if (! sensitivityDbfsAt94DbSpl.has_value() || ! finite (*sensitivityDbfsAt94DbSpl))
        return std::nullopt;
    return 94.0 - *sensitivityDbfsAt94DbSpl;
}

juce::String MicrophoneCalibrationProfile::describe() const
{
    auto result = sourceFormat.isNotEmpty() ? sourceFormat : "Microphone calibration";
    if (points.size() >= 2)
        result << ": " << points.size() << " FR points, " << conventionDescription (convention);
    if (sensitivityDbfsAt94DbSpl.has_value())
        result << ", sensitivity " << juce::String (*sensitivityDbfsAt94DbSpl, 2) << " dBFS @ 94 dB SPL";
    if (serialNumber.isNotEmpty())
        result << ", S/N " << serialNumber;
    return result;
}

bool MicrophoneCalibrationState::isValid (juce::String& error) const
{
    if (calibratedInputDeviceName.length() > maximumDeviceNameCharacters)
    {
        error = "Calibrated input device name is too long.";
        return false;
    }
    if (profile.has_value() && ! profile->isValid (error))
        return false;
    if (! positiveFinite (calibratorFrequencyHz)
        || calibratorFrequencyHz > maximumCalibratorFrequencyHz)
    {
        error = "Calibrator frequency must be finite and positive.";
        return false;
    }
    const auto calibratorFields = physicalCalibratorOffsetDb.has_value()
                               || physicalCalibratorReferenceSpl.has_value()
                               || physicalCalibratorMeasuredDbfs.has_value();
    if (calibratorFields)
    {
        if (! physicalCalibratorOffsetDb.has_value() || ! physicalCalibratorReferenceSpl.has_value()
            || ! physicalCalibratorMeasuredDbfs.has_value() || ! finite (*physicalCalibratorOffsetDb)
            || ! finite (*physicalCalibratorReferenceSpl) || ! finite (*physicalCalibratorMeasuredDbfs)
            || *physicalCalibratorOffsetDb < minimumPhysicalOffsetDb
            || *physicalCalibratorOffsetDb > maximumPhysicalOffsetDb
            || *physicalCalibratorReferenceSpl < minimumCalibratorReferenceSpl
            || *physicalCalibratorReferenceSpl > maximumCalibratorReferenceSpl
            || *physicalCalibratorMeasuredDbfs < minimumMeasuredDbfs
            || *physicalCalibratorMeasuredDbfs > maximumMeasuredDbfs)
        {
            error = "Physical calibrator data is incomplete or outside the supported range.";
            return false;
        }
        if (calibratedInputDeviceName.isEmpty() || calibratedPhysicalInputChannel < 0)
        {
            error = "Physical calibrator data must be bound to an input device and channel.";
            return false;
        }
    }
    else if (calibratedInputDeviceName.isNotEmpty() || calibratedPhysicalInputChannel != -1)
    {
        error = "Input device binding requires physical calibrator data.";
        return false;
    }
    if (applyFrequencyResponse && (! profile.has_value() || profile->points.size() < 2))
    {
        error = "Frequency-response correction requires a loaded FR calibration.";
        return false;
    }
    if (applyFrequencyResponse && profile->conventionAmbiguous)
    {
        error = "Frequency-response correction requires an explicitly confirmed curve convention.";
        return false;
    }
    if (applySpl && ! effectiveSplOffsetDb().has_value())
    {
        error = "SPL correction requires file sensitivity or physical calibrator data.";
        return false;
    }
    error.clear();
    return true;
}

double MicrophoneCalibrationState::effectiveFrequencyCorrectionDbAt (double frequencyHz) const noexcept
{
    return applyFrequencyResponse && profile.has_value() ? profile->frequencyCorrectionDbAt (frequencyHz) : 0.0;
}

std::optional<double> MicrophoneCalibrationState::effectiveSplOffsetDb() const noexcept
{
    if (physicalCalibratorOffsetDb.has_value() && finite (*physicalCalibratorOffsetDb))
        return physicalCalibratorOffsetDb;
    if (profile.has_value())
        return profile->fileSplOffsetDb();
    return std::nullopt;
}

juce::String MicrophoneCalibrationState::describe() const
{
    juce::String result;
    if (profile.has_value())
        result = profile->describe();
    else
        result = "No microphone calibration file";
    if (physicalCalibratorOffsetDb.has_value())
        result << "; physical SPL calibrator " << juce::String (*physicalCalibratorOffsetDb, 2) << " dB"
               << " on " << calibratedInputDeviceName << " input " << (calibratedPhysicalInputChannel + 1);
    return result;
}

MicrophoneCalibrationLoadResult loadMicrophoneCalibrationFile (const juce::File& file)
{
    MicrophoneCalibrationLoadResult result;
    if (! file.existsAsFile())
    {
        result.error = "Calibration file does not exist.";
        return result;
    }
    if (file.getSize() > maximumCalibrationFileBytes)
    {
        result.error = "Calibration file exceeds the 4 MiB safety limit.";
        return result;
    }
    const auto extension = file.getFileExtension().toLowerCase();
    if (extension != ".cal" && extension != ".txt" && extension != ".csv")
    {
        result.error = "Calibration file must use .cal, .txt, or .csv.";
        return result;
    }

    auto text = file.loadFileAsString().trimStart();
    if (text.isEmpty())
    {
        result.error = "Calibration file is empty.";
        return result;
    }

    MicrophoneCalibrationProfile profile;
    profile.sourceName = file.getFileName();
    profile.sourceFormat = extension.substring (1).toUpperCase();
    profile.convention = MicrophoneCalibrationCurveConvention::responseToSubtract;
    profile.conventionAmbiguous = extension != ".cal";
    bool sawSensFactor = false;
    bool sawRewSensitivity = false;
    bool sawResponseData = false;
    bool sawPhase = false;
    bool sawNoPhase = false;
    std::optional<double> parsedSensitivity;
    MicrophoneSensitivityKind parsedSensitivityKind = MicrophoneSensitivityKind::none;

    const auto lines = juce::StringArray::fromLines (text);
    for (const auto& line : lines)
    {
        const auto lower = line.toLowerCase();
        if (lower.contains ("sensitivity"))
        {
            sawRewSensitivity = true;
            if (const auto value = readFirstNumber (line))
            {
                if (parsedSensitivity.has_value() && *parsedSensitivity != *value)
                {
                    result.error = "Calibration file contains conflicting sensitivity values.";
                    return result;
                }
                parsedSensitivity = value;
                parsedSensitivityKind = MicrophoneSensitivityKind::rewSensitivityDbfsAt94;
            }
            else
            {
                result.error = "Sensitivity metadata must contain a finite dBFS value.";
                return result;
            }
        }
        if (lower.contains ("sens factor"))
        {
            sawSensFactor = true;
            if (const auto value = readFirstNumber (line))
            {
                if (parsedSensitivity.has_value() && *parsedSensitivity != *value)
                {
                    result.error = "Calibration file contains conflicting sensitivity values.";
                    return result;
                }
                parsedSensitivity = value;
                parsedSensitivityKind = MicrophoneSensitivityKind::miniDspSensFactorDbfsAt94;
            }
            else
            {
                result.error = "Sens Factor metadata must contain a finite dBFS value.";
                return result;
            }
        }
        if (lower.contains ("again"))
            profile.analogGainDb = readFirstNumber (line.substring (lower.indexOf ("again")));
        if (lower.contains ("serno"))
        {
            const auto separator = line.indexOfChar (':');
            profile.serialNumber = (separator >= 0 ? line.substring (separator + 1) : line)
                .trim().upToFirstOccurrenceOf (",", false, false).trim().trimCharactersAtStart ("\"").trimCharactersAtEnd ("\"");
        }

        MicrophoneCalibrationPoint point;
        bool rowHasPhase = false;
        const auto parsedDataRow = parseDataRow (line, point, rowHasPhase);
        if (! parsedDataRow && looksLikeNumericDataRow (line))
        {
            result.error = "Calibration data row is malformed or non-finite.";
            return result;
        }
        if (parsedDataRow)
        {
            if (! positiveFinite (point.frequencyHz) || ! finite (point.levelDb)
                || (point.phaseDegrees.has_value() && ! finite (*point.phaseDegrees)))
            {
                result.error = "Calibration data must contain finite numeric values.";
                return result;
            }
            if (profile.points.size() >= maximumCalibrationPoints)
            {
                result.error = "Calibration file exceeds the 65536-point safety limit.";
                return result;
            }
            if (! profile.points.empty() && point.frequencyHz <= profile.points.back().frequencyHz)
            {
                result.error = "Calibration frequencies must be strictly increasing without duplicates.";
                return result;
            }
            profile.points.push_back (point);
            sawResponseData = true;
            sawPhase |= rowHasPhase;
            sawNoPhase |= ! rowHasPhase;
        }
    }

    if (sawSensFactor || sawRewSensitivity)
        profile.conventionAmbiguous = false;
    profile.sensitivityDbfsAt94DbSpl = parsedSensitivity;
    profile.sensitivityKind = parsedSensitivity.has_value() ? parsedSensitivityKind : MicrophoneSensitivityKind::none;
    profile.phaseAvailable = sawPhase;
    profile.phaseComplete = sawPhase && ! sawNoPhase;
    if (sawPhase && ! profile.phaseComplete)
        result.warnings.add ("Partial phase data was loaded but will not be applied.");
    if (profile.conventionAmbiguous && sawResponseData)
        result.warnings.add ("Curve convention is assumed to be response-to-subtract; verify the source file.");

    juce::String error;
    if (! profile.isValid (error))
    {
        result.error = error;
        return result;
    }
    if (profile.points.empty() && ! profile.sensitivityDbfsAt94DbSpl.has_value())
    {
        result.error = "Calibration file contains neither frequency response nor sensitivity.";
        return result;
    }
    result.profile = std::move (profile);
    return result;
}
} // namespace xtc::measurements
