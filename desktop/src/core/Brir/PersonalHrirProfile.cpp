#include "PersonalHrirProfile.h"

#include "BrirConditioning.h"
#include "Dsp/FractionalDelay.h"
#include "mysofa.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <memory>

namespace xtc
{
namespace
{
constexpr double duplicateAngleToleranceDegrees = 0.01;
constexpr double maximumAbsoluteDelaySeconds = 0.25;
constexpr double maximumSampleRateHz = 768000.0;
constexpr int maximumRenderedHrirSamples = 1 << 20;
constexpr std::size_t maximumSofaMeasurementCount = 32768;
constexpr std::size_t maximumImportedSofaDataIrElements = 1u << 24;
constexpr double distanceRelativeTolerance = 1.0e-3;
constexpr float usableEnergyFloor = 1.0e-12f;

bool checkedMultiply (std::size_t left,
                      std::size_t right,
                      std::size_t& product) noexcept
{
    if (left != 0
        && right > std::numeric_limits<std::size_t>::max() / left)
        return false;
    product = left * right;
    return true;
}

bool samplesAreFinite (const std::vector<float>& samples) noexcept
{
    return ! samples.empty()
        && std::all_of (samples.begin(), samples.end(),
                        [] (float value) { return std::isfinite ((double) value); });
}

bool samplesHaveEnergy (const std::vector<float>& samples) noexcept
{
    return std::any_of (samples.begin(), samples.end(),
                        [] (float value) { return std::abs (value) > usableEnergyFloor; });
}

bool isMetreUnit (const juce::String& unit)
{
    const auto normalised = unit.trim().toLowerCase();
    return normalised == "metre" || normalised == "metres"
        || normalised == "meter" || normalised == "meters";
}

bool isDegreeUnit (const juce::String& unit)
{
    const auto normalised = unit.trim().toLowerCase();
    return normalised == "degree" || normalised == "degrees";
}

bool hasSupportedSourceCoordinateMetadata (const juce::String& coordinateType,
                                           const juce::String& coordinateUnits)
{
    const auto type = coordinateType.trim().toLowerCase();
    juce::StringArray units;
    units.addTokens (coordinateUnits, ",", {});
    units.trim();
    units.removeEmptyStrings();

    if (type == "spherical")
        return units.size() == 3
            && isDegreeUnit (units[0])
            && isDegreeUnit (units[1])
            && isMetreUnit (units[2]);

    if (type != "cartesian")
        return false;

    if (units.size() == 1)
        return isMetreUnit (units[0]);
    return units.size() == 3
        && isMetreUnit (units[0])
        && isMetreUnit (units[1])
        && isMetreUnit (units[2]);
}

juce::String mysofaErrorToString (int errorCode)
{
    switch (errorCode)
    {
        case MYSOFA_OK: return "OK";
        case MYSOFA_INTERNAL_ERROR: return "libmysofa internal error";
        case MYSOFA_INVALID_FORMAT: return "invalid SOFA format";
        case MYSOFA_UNSUPPORTED_FORMAT: return "unsupported SOFA format";
        case MYSOFA_NO_MEMORY: return "out of memory while loading SOFA";
        case MYSOFA_READ_ERROR: return "read error while loading SOFA";
        case MYSOFA_INVALID_ATTRIBUTES: return "invalid SOFA attributes";
        case MYSOFA_INVALID_DIMENSIONS: return "invalid SOFA dimensions";
        case MYSOFA_INVALID_DIMENSION_LIST: return "invalid SOFA dimension list";
        case MYSOFA_INVALID_COORDINATE_TYPE: return "invalid coordinate type";
        case MYSOFA_ONLY_EMITTER_WITH_ECI_SUPPORTED: return "unsupported emitter layout";
        case MYSOFA_ONLY_DELAYS_WITH_IR_OR_MR_SUPPORTED: return "unsupported delay layout";
        case MYSOFA_ONLY_THE_SAME_SAMPLING_RATE_SUPPORTED: return "mixed sampling rates";
        case MYSOFA_RECEIVERS_WITH_RCI_SUPPORTED: return "unsupported receiver layout";
        case MYSOFA_RECEIVERS_WITH_CARTESIAN_SUPPORTED: return "unsupported receiver coordinates";
        case MYSOFA_INVALID_RECEIVER_POSITIONS: return "invalid receiver positions";
        case MYSOFA_ONLY_SOURCES_WITH_MC_SUPPORTED: return "unsupported source layout";
        default: return "unknown libmysofa error";
    }
}

juce::String readAttribute (MYSOFA_ATTRIBUTE* attributes, const char* name)
{
    if (attributes == nullptr)
        return {};
    if (auto* value = mysofa_getAttribute (attributes, const_cast<char*> (name)))
        return juce::String::fromUTF8 (value);
    return {};
}

double normaliseAzimuth (double degrees) noexcept
{
    auto value = std::fmod (degrees, 360.0);
    if (value <= -180.0)
        value += 360.0;
    else if (value > 180.0)
        value -= 360.0;
    return value;
}

struct RenderLayout
{
    int leadPaddingSamples = 0;
    int trailPaddingSamples = 0;
    int renderedSamples = 0;
    double distanceMetres = 0.0;
    bool circularCoverage = false;
};

bool calculateRenderLayout (const std::vector<PersonalHrirDirection>& directions,
                            double sampleRate,
                            int irLength,
                            RenderLayout& layout,
                            juce::String& error)
{
    auto minimumDelaySamples = std::numeric_limits<double>::infinity();
    auto maximumDelaySamples = -std::numeric_limits<double>::infinity();
    auto minimumArrivalSample = std::numeric_limits<double>::infinity();
    auto maximumArrivalSample = -std::numeric_limits<double>::infinity();
    layout.distanceMetres = directions.front().distanceMetres;

    for (const auto& direction : directions)
    {
        const auto distanceTolerance = juce::jmax (
            1.0e-4, std::abs (layout.distanceMetres) * distanceRelativeTolerance);
        if (! std::isfinite (direction.distanceMetres)
            || direction.distanceMetres <= 0.0
            || std::abs (direction.distanceMetres - layout.distanceMetres)
                   > distanceTolerance)
        {
            error = "Personal HRIR directions must belong to one consistent source-distance layer.";
            return false;
        }

        for (int ear = 0; ear < 2; ++ear)
        {
            const auto delaySeconds = ear == 0
                ? direction.leftDelaySeconds : direction.rightDelaySeconds;
            if (! std::isfinite (delaySeconds)
                || std::abs (delaySeconds) > maximumAbsoluteDelaySeconds)
            {
                error = "Personal HRIR delay exceeds the supported +/-250 ms safety limit.";
                return false;
            }
            const auto& samples = ear == 0 ? direction.leftEar : direction.rightEar;
            const auto delaySamples = delaySeconds * sampleRate;
            const auto arrivalSample = (double) findPeakIndex (samples) + delaySamples;
            minimumDelaySamples = juce::jmin (minimumDelaySamples, delaySamples);
            maximumDelaySamples = juce::jmax (maximumDelaySamples, delaySamples);
            minimumArrivalSample = juce::jmin (minimumArrivalSample, arrivalSample);
            maximumArrivalSample = juce::jmax (maximumArrivalSample, arrivalSample);
        }
    }

    const auto arrivalSpread = juce::jmax (
        0.0, maximumArrivalSample - minimumArrivalSample);
    if (! std::isfinite (arrivalSpread)
        || arrivalSpread > maximumRenderedHrirSamples)
    {
        error = "Personal HRIR arrival spread would require unsafe render storage.";
        return false;
    }
    const auto alignmentPadding = (int) std::ceil (arrivalSpread);
    const auto lead = std::ceil (juce::jmax (0.0, -minimumDelaySamples))
                    + alignmentPadding + 16.0;
    const auto trail = std::ceil (juce::jmax (0.0, maximumDelaySamples))
                     + alignmentPadding + 16.0;
    if (! std::isfinite (lead) || ! std::isfinite (trail)
        || lead > maximumRenderedHrirSamples
        || trail > maximumRenderedHrirSamples
        || (double) irLength + lead + trail > maximumRenderedHrirSamples)
    {
        error = "Personal HRIR delay layout would require unsafe render storage.";
        return false;
    }
    layout.leadPaddingSamples = (int) lead;
    layout.trailPaddingSamples = (int) trail;
    layout.renderedSamples = irLength + layout.leadPaddingSamples
                           + layout.trailPaddingSamples;

    if (directions.size() >= 3)
    {
        auto maximumInternalGap = 0.0;
        for (size_t index = 1; index < directions.size(); ++index)
            maximumInternalGap = juce::jmax (
                maximumInternalGap,
                directions[index].azimuthDegrees
                    - directions[index - 1].azimuthDegrees);
        const auto span = directions.back().azimuthDegrees
                        - directions.front().azimuthDegrees;
        const auto seamGap = directions.front().azimuthDegrees + 360.0
                           - directions.back().azimuthDegrees;
        layout.circularCoverage = span >= 270.0
            && maximumInternalGap > duplicateAngleToleranceDegrees
            && seamGap <= maximumInternalGap * 1.5
            && seamGap > duplicateAngleToleranceDegrees;
    }
    return true;
}

std::vector<float> renderStoredEar (const PersonalHrirDirection& direction,
                                    bool left,
                                    double sampleRate,
                                    const RenderLayout& layout)
{
    const auto& stored = left ? direction.leftEar : direction.rightEar;
    std::vector<float> padded ((size_t) layout.renderedSamples, 0.0f);
    std::copy (stored.begin(), stored.end(),
               padded.begin() + layout.leadPaddingSamples);
    return dsp::applyFractionalDelaySeconds (
        padded,
        sampleRate,
        left ? direction.leftDelaySeconds : direction.rightDelaySeconds);
}

std::vector<float> interpolateEar (const PersonalHrirDirection& first,
                                   const PersonalHrirDirection& second,
                                   bool left,
                                   double sampleRate,
                                   double weight,
                                   const RenderLayout& layout)
{
    auto a = renderStoredEar (first, left, sampleRate, layout);
    auto b = renderStoredEar (second, left, sampleRate, layout);
    const auto peakA = (double) findPeakIndex (a);
    const auto peakB = (double) findPeakIndex (b);
    const auto targetPeak = (1.0 - weight) * peakA + weight * peakB;
    a = dsp::applyFractionalDelaySamples (a, targetPeak - peakA);
    b = dsp::applyFractionalDelaySamples (b, targetPeak - peakB);

    std::vector<float> output (a.size());
    for (size_t index = 0; index < output.size(); ++index)
        output[index] = (float) ((1.0 - weight) * a[index] + weight * b[index]);
    return output;
}

bool validateDirections (double sampleRate,
                         std::vector<PersonalHrirDirection>& directions,
                         int& irLength,
                         juce::String& error)
{
    if (! std::isfinite (sampleRate) || sampleRate <= 0.0
        || sampleRate > maximumSampleRateHz)
    {
        error = "Personal HRIR sample rate is invalid.";
        return false;
    }
    if (directions.empty())
    {
        error = "Personal HRIR profile has no horizontal directions.";
        return false;
    }

    for (const auto& direction : directions)
    {
        if (! std::isfinite (direction.azimuthDegrees)
            || ! std::isfinite (direction.elevationDegrees))
        {
            error = "Personal HRIR profile contains a non-finite direction.";
            return false;
        }
    }
    for (auto& direction : directions)
        direction.azimuthDegrees = normaliseAzimuth (direction.azimuthDegrees);
    std::sort (directions.begin(), directions.end(),
               [] (const auto& a, const auto& b) { return a.azimuthDegrees < b.azimuthDegrees; });
    if (directions.front().leftEar.size() < 8
        || directions.front().leftEar.size() > (size_t) maximumRenderedHrirSamples)
    {
        error = "Personal HRIR response length is outside the supported range.";
        return false;
    }
    irLength = (int) directions.front().leftEar.size();

    for (size_t index = 0; index < directions.size(); ++index)
    {
        auto& direction = directions[index];
        if (! std::isfinite (direction.azimuthDegrees)
            || ! std::isfinite (direction.elevationDegrees)
            || ! std::isfinite (direction.leftDelaySeconds)
            || ! std::isfinite (direction.rightDelaySeconds)
            || (int) direction.leftEar.size() != irLength
            || (int) direction.rightEar.size() != irLength
            || ! samplesAreFinite (direction.leftEar)
            || ! samplesAreFinite (direction.rightEar)
            || ! samplesHaveEnergy (direction.leftEar)
            || ! samplesHaveEnergy (direction.rightEar)
            || ! std::isfinite (direction.distanceMetres)
            || direction.distanceMetres <= 0.0)
        {
            error = "Personal HRIR profile contains invalid or inconsistent responses.";
            return false;
        }
        if (index > 0
            && std::abs (direction.azimuthDegrees
                         - directions[index - 1].azimuthDegrees)
                   <= duplicateAngleToleranceDegrees)
        {
            error = "Personal HRIR profile contains duplicate horizontal azimuths.";
            return false;
        }
    }
    if (directions.size() > 1
        && directions.front().azimuthDegrees + 360.0
               - directions.back().azimuthDegrees
               <= duplicateAngleToleranceDegrees)
    {
        error = "Personal HRIR profile contains duplicate horizontal azimuths across the circular seam.";
        return false;
    }
    return true;
}
} // namespace

personal_hrir_sofa::DatasetLayoutResult
personal_hrir_sofa::preflightDatasetLayout (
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
    const juce::String& dataDelayDimensionList)
{
    DatasetLayoutResult result;
    const auto dataIrDimensions =
        dataIrDimensionList.removeCharacters (" []").toUpperCase();
    const auto sourceDimensions =
        sourcePositionDimensionList.removeCharacters (" []").toUpperCase();
    const auto receiverDimensions =
        receiverPositionDimensionList.removeCharacters (" []").toUpperCase();
    const auto delayDimensions =
        dataDelayDimensionList.removeCharacters (" []").toUpperCase();
    if (measurementCount == 0
        || (std::size_t) measurementCount > maximumSofaMeasurementCount
        || receiverCount != 2 || coordinateCount != 3
        || irLength < 8 || irLength > (unsigned) maximumRenderedHrirSamples)
    {
        result.error = "SOFA dimensions exceed the supported personal-HRIR safety limits.";
        return result;
    }
    if (dataIrDimensions != "M,R,N"
        || sourceDimensions != "M,C"
        || (receiverDimensions != "R,C,I"
            && receiverDimensions != "R,C,M"))
    {
        result.error = "SOFA source/receiver dimension lists are unsupported.";
        return result;
    }
    if (! hasSupportedSourceCoordinateMetadata (
            sourcePositionCoordinateType, sourcePositionCoordinateUnits))
    {
        result.error = "SOFA SourcePosition coordinate type or units are unsupported.";
        return result;
    }

    std::size_t expectedDataIrElements = 0;
    std::size_t expectedSourceElements = 0;
    std::size_t expectedReceiverElements = 0;
    if (! checkedMultiply ((std::size_t) receiverCount,
                           (std::size_t) irLength,
                           result.samplesPerMeasurement)
        || ! checkedMultiply ((std::size_t) measurementCount,
                              result.samplesPerMeasurement,
                              expectedDataIrElements)
        || ! checkedMultiply ((std::size_t) measurementCount,
                              (std::size_t) receiverCount,
                              result.measurementReceiverElements)
        || ! checkedMultiply ((std::size_t) measurementCount,
                              (std::size_t) coordinateCount,
                              expectedSourceElements))
    {
        result.error = "SOFA dimensions overflow addressable storage.";
        return result;
    }

    result.receiverPositionsVaryByMeasurement =
        receiverDimensions == "R,C,M";
    std::size_t receiverCoordinateElements = 0;
    if (! checkedMultiply ((std::size_t) receiverCount,
                           (std::size_t) coordinateCount,
                           receiverCoordinateElements)
        || (result.receiverPositionsVaryByMeasurement
            && ! checkedMultiply (receiverCoordinateElements,
                                  (std::size_t) measurementCount,
                                  expectedReceiverElements)))
    {
        result.error = "SOFA receiver dimensions overflow addressable storage.";
        return result;
    }
    if (! result.receiverPositionsVaryByMeasurement)
        expectedReceiverElements = receiverCoordinateElements;

    if (expectedDataIrElements > maximumImportedSofaDataIrElements)
    {
        result.error = "SOFA impulse data exceeds the supported import budget.";
        return result;
    }
    const auto delayLayoutMatches = dataDelayElements == 0
        || (dataDelayElements == receiverCount && delayDimensions == "I,R")
        || (dataDelayElements == result.measurementReceiverElements
            && delayDimensions == "M,R");
    if (dataIrElements != expectedDataIrElements
        || sourcePositionElements != expectedSourceElements
        || receiverPositionElements != expectedReceiverElements
        || ! delayLayoutMatches)
    {
        result.error = "SOFA array element counts do not match their dimensions.";
        return result;
    }
    return result;
}

personal_hrir_sofa::ReceiverOrderResult
personal_hrir_sofa::resolveReceiverOrder (
    const std::vector<float>& positions,
    int measurementCount,
    const juce::String& dimensionList,
    const juce::String& coordinateType,
    const juce::String& coordinateUnits)
{
    ReceiverOrderResult result;
    const auto dimensions = dimensionList.removeCharacters (" []").toUpperCase();
    const auto type = coordinateType.trim().toLowerCase();
    const auto units = coordinateUnits.trim().toLowerCase();
    if (measurementCount < 1
        || (dimensions != "R,C,I" && dimensions != "R,C,M"))
    {
        result.error = "SOFA ReceiverPosition must use R,C,I or R,C,M dimensions.";
        return result;
    }
    if (type != "cartesian")
    {
        result.error = "SOFA ReceiverPosition must use cartesian coordinates.";
        return result;
    }
    if (units != "metre" && units != "metres"
        && units != "meter" && units != "meters")
    {
        result.error = "SOFA ReceiverPosition must use metre units.";
        return result;
    }

    const auto measurementStride = dimensions == "R,C,M"
        ? measurementCount : 1;
    const auto expectedElements = 2 * 3 * measurementStride;
    if ((int) positions.size() != expectedElements)
    {
        result.error = "SOFA ReceiverPosition element count does not match its dimensions.";
        return result;
    }

    for (const auto value : positions)
    {
        if (! std::isfinite ((double) value))
        {
            result.error = "SOFA ReceiverPosition contains non-finite coordinates.";
            return result;
        }
    }

    auto resolvedLeft = -1;
    for (int measurement = 0; measurement < measurementStride; ++measurement)
    {
        const auto y0 = positions[(size_t) (1 * measurementStride + measurement)];
        const auto y1 = positions[(size_t) (4 * measurementStride + measurement)];
        if (std::abs (y0 - y1) <= 1.0e-9f)
        {
            result.error = "SOFA receiver order cannot be resolved from equal Y coordinates.";
            return result;
        }
        const auto left = y0 > y1 ? 0 : 1;
        if (resolvedLeft < 0)
            resolvedLeft = left;
        else if (left != resolvedLeft)
        {
            result.error = "SOFA R,C,M receiver order changes between measurements.";
            return result;
        }
    }

    result.leftReceiver = resolvedLeft;
    result.rightReceiver = resolvedLeft == 0 ? 1 : 0;
    return result;
}

PersonalHrirProfileResult PersonalHrirProfile::create (
    juce::String description,
    double newSampleRate,
    std::vector<PersonalHrirDirection> newDirections)
{
    return createInternal ({}, std::move (description), newSampleRate,
                           std::move (newDirections));
}

PersonalHrirProfileResult PersonalHrirProfile::createInternal (
    juce::File newSourceFile,
    juce::String description,
    double newSampleRate,
    std::vector<PersonalHrirDirection> newDirections)
{
    PersonalHrirProfileResult result;
    auto profile = std::shared_ptr<PersonalHrirProfile> (new PersonalHrirProfile());
    if (! validateDirections (newSampleRate, newDirections, profile->irLength, result.error))
        return result;
    RenderLayout layout;
    if (! calculateRenderLayout (
            newDirections, newSampleRate, profile->irLength, layout, result.error))
        return result;

    profile->sourceFile = std::move (newSourceFile);
    profile->sourceDescription = std::move (description);
    profile->sampleRate = newSampleRate;
    profile->renderedIrLength = layout.renderedSamples;
    profile->renderLeadPaddingSamples = layout.leadPaddingSamples;
    profile->renderTrailPaddingSamples = layout.trailPaddingSamples;
    profile->distanceMetres = layout.distanceMetres;
    profile->circularHorizontalCoverage = layout.circularCoverage;
    profile->directions = std::move (newDirections);
    result.profile = std::move (profile);
    return result;
}

PersonalHrirProfileResult PersonalHrirProfile::loadSimpleFreeFieldSofa (
    const juce::File& source,
    double maximumAbsoluteElevationDegrees)
{
    PersonalHrirProfileResult result;
    if (! source.existsAsFile())
    {
        result.error = "Personal HRIR SOFA file does not exist.";
        return result;
    }
    if (! std::isfinite (maximumAbsoluteElevationDegrees)
        || maximumAbsoluteElevationDegrees < 0.0
        || maximumAbsoluteElevationDegrees > 45.0)
    {
        result.error = "Personal HRIR horizontal-layer tolerance is invalid.";
        return result;
    }

    juce::FileInputStream input (source);
    const auto length = input.getTotalLength();
    if (! input.openedOk() || length <= 0 || length > 256 * 1024 * 1024)
    {
        result.error = juce::String::fromUTF8 ("SOFA 파일을 확인하세요. 0 byte 또는 256 MiB 초과 파일은 읽을 수 없습니다.");
        return result;
    }
    juce::MemoryBlock bytes;
    if (input.readIntoMemoryBlock (bytes, (int) length) != (size_t) length
        || input.getStatus().failed() || ! input.isExhausted())
    {
        result.error = juce::String::fromUTF8 ("SOFA 파일을 끝까지 읽지 못했습니다. 원본을 다시 복사하세요.");
        return result;
    }

    int loadError = MYSOFA_OK;
    std::unique_ptr<MYSOFA_HRTF, decltype (&mysofa_free)> hrtf (
        mysofa_load_data (static_cast<const char*> (bytes.getData()), bytes.getSize(), &loadError),
        &mysofa_free);
    if (hrtf == nullptr)
    {
        result.error = "Personal HRIR SOFA load failed: "
                     + mysofaErrorToString (loadError) + ".";
        return result;
    }

    const auto layout = personal_hrir_sofa::preflightDatasetLayout (
        hrtf->M,
        hrtf->R,
        hrtf->C,
        hrtf->N,
        hrtf->DataIR.elements,
        hrtf->SourcePosition.elements,
        hrtf->ReceiverPosition.elements,
        hrtf->DataDelay.elements,
        readAttribute (hrtf->DataIR.attributes, "DIMENSION_LIST"),
        readAttribute (hrtf->SourcePosition.attributes, "DIMENSION_LIST"),
        readAttribute (hrtf->SourcePosition.attributes, "Type"),
        readAttribute (hrtf->SourcePosition.attributes, "Units"),
        readAttribute (hrtf->ReceiverPosition.attributes, "DIMENSION_LIST"),
        readAttribute (hrtf->DataDelay.attributes, "DIMENSION_LIST"));
    if (! layout)
    {
        result.error = "Personal HRIR SOFA layout validation failed: "
                     + layout.error;
        return result;
    }
    if (hrtf->DataSamplingRate.values == nullptr
        || hrtf->DataSamplingRate.elements != 1
        || hrtf->DataIR.values == nullptr
        || hrtf->SourcePosition.values == nullptr
        || hrtf->ReceiverPosition.values == nullptr
        || (hrtf->DataDelay.elements != 0
            && hrtf->DataDelay.values == nullptr))
    {
        result.error = "Personal HRIR SOFA contains a missing or inconsistent required array.";
        return result;
    }

    const auto checkError = mysofa_check (hrtf.get());
    if (checkError != MYSOFA_OK)
    {
        result.error = "Personal HRIR SOFA validation failed: "
                     + mysofaErrorToString (checkError) + ".";
        return result;
    }
    if (readAttribute (hrtf->attributes, "SOFAConventions") != "SimpleFreeFieldHRIR"
        || readAttribute (hrtf->attributes, "DataType") != "FIR")
    {
        result.error = "Personal HRIR SOFA must be a two-receiver SimpleFreeFieldHRIR FIR dataset.";
        return result;
    }

    const auto sampleRate = (double) hrtf->DataSamplingRate.values[0];
    if (! std::isfinite (sampleRate) || sampleRate <= 0.0)
    {
        result.error = "Personal HRIR SOFA sampling rate is invalid.";
        return result;
    }
    auto delayScaleSeconds = 1.0;
    if (hrtf->DataDelay.values != nullptr && hrtf->DataDelay.elements != 0)
    {
        auto units = readAttribute (hrtf->DataDelay.attributes, "Units").trim().toLowerCase();
        // SOFA defines Data.Delay in samples (the N axis), normally without a
        // Units attribute. Accept an explicit seconds tag only as a defensive
        // compatibility extension for non-conforming files.
        if (units.isEmpty() || units == "sample" || units == "samples")
        {
            delayScaleSeconds = 1.0 / sampleRate;
        }
        else if (units == "second" || units == "seconds" || units == "s")
        {
            delayScaleSeconds = 1.0;
        }
        else
        {
            result.error = "Personal HRIR SOFA Data.Delay uses unsupported units: "
                         + units + ".";
            return result;
        }
    }

    const std::vector<float> receiverPositions (
        hrtf->ReceiverPosition.values,
        hrtf->ReceiverPosition.values + hrtf->ReceiverPosition.elements);
    const auto receiverOrder = personal_hrir_sofa::resolveReceiverOrder (
        receiverPositions,
        (int) hrtf->M,
        readAttribute (hrtf->ReceiverPosition.attributes, "DIMENSION_LIST"),
        readAttribute (hrtf->ReceiverPosition.attributes, "Type"),
        readAttribute (hrtf->ReceiverPosition.attributes, "Units"));
    if (! receiverOrder)
    {
        result.error = "Personal HRIR SOFA: " + receiverOrder.error;
        return result;
    }
    const auto leftReceiver = (unsigned) receiverOrder.leftReceiver;
    const auto rightReceiver = (unsigned) receiverOrder.rightReceiver;

    const auto readDelay = [&hrtf, &layout, delayScaleSeconds] (
        unsigned measurement, unsigned receiver)
    {
        if (hrtf->DataDelay.values == nullptr || hrtf->DataDelay.elements == 0)
            return 0.0;
        if (hrtf->DataDelay.elements == hrtf->R)
            return (double) hrtf->DataDelay.values[receiver] * delayScaleSeconds;
        if (hrtf->DataDelay.elements == layout.measurementReceiverElements)
            return (double) hrtf->DataDelay.values[(size_t) measurement * hrtf->R + receiver]
                 * delayScaleSeconds;
        return std::numeric_limits<double>::quiet_NaN();
    };

    mysofa_tospherical (hrtf.get());
    std::vector<PersonalHrirDirection> directions;
    directions.reserve (hrtf->M);
    for (unsigned measurement = 0; measurement < hrtf->M; ++measurement)
    {
        const auto* position = hrtf->SourcePosition.values + (size_t) measurement * hrtf->C;
        const auto elevation = (double) position[1];
        if (! std::isfinite (elevation)
            || std::abs (elevation) > maximumAbsoluteElevationDegrees)
            continue;

        const auto base = (size_t) measurement
                        * layout.samplesPerMeasurement;
        PersonalHrirDirection direction;
        direction.azimuthDegrees = normaliseAzimuth ((double) position[0]);
        direction.elevationDegrees = elevation;
        direction.distanceMetres = (double) position[2];
        direction.leftEar.assign (
            hrtf->DataIR.values + base + (size_t) leftReceiver * hrtf->N,
            hrtf->DataIR.values + base + (size_t) (leftReceiver + 1) * hrtf->N);
        direction.rightEar.assign (
            hrtf->DataIR.values + base + (size_t) rightReceiver * hrtf->N,
            hrtf->DataIR.values + base + (size_t) (rightReceiver + 1) * hrtf->N);
        direction.leftDelaySeconds = readDelay (measurement, leftReceiver);
        direction.rightDelaySeconds = readDelay (measurement, rightReceiver);
        directions.push_back (std::move (direction));
    }

    result = createInternal (
        source,
        readAttribute (hrtf->attributes, "ListenerShortName"),
        sampleRate,
        std::move (directions));
    if (! result)
        result.error = "Personal HRIR SOFA horizontal layer: " + result.error;
    return result;
}

PersonalHrirSample PersonalHrirProfile::sampleHorizontal (double azimuthDegrees) const
{
    PersonalHrirSample result;
    if (! std::isfinite (azimuthDegrees) || directions.empty())
    {
        result.error = "Requested personal HRIR azimuth is invalid.";
        return result;
    }

    const auto requested = normaliseAzimuth (azimuthDegrees);
    result.azimuthDegrees = requested;
    const RenderLayout layout {
        renderLeadPaddingSamples,
        renderTrailPaddingSamples,
        renderedIrLength,
        distanceMetres,
        circularHorizontalCoverage
    };
    const auto validateOutput = [&result]
    {
        if (! samplesAreFinite (result.leftEar)
            || ! samplesAreFinite (result.rightEar)
            || ! samplesHaveEnergy (result.leftEar)
            || ! samplesHaveEnergy (result.rightEar))
        {
            result.leftEar.clear();
            result.rightEar.clear();
            result.error = "Personal HRIR interpolation produced an invalid or silent response.";
        }
    };
    if (requested < directions.front().azimuthDegrees - duplicateAngleToleranceDegrees
        || requested > directions.back().azimuthDegrees + duplicateAngleToleranceDegrees)
    {
        if (! circularHorizontalCoverage)
        {
            result.error = "Requested azimuth is outside the measured personal HRIR span.";
            return result;
        }

        const auto& first = directions.back();
        const auto& second = directions.front();
        double firstAngle = first.azimuthDegrees;
        double secondAngle = second.azimuthDegrees + 360.0;
        auto unwrappedRequest = requested;
        if (requested < directions.front().azimuthDegrees)
        {
            firstAngle -= 360.0;
            secondAngle -= 360.0;
        }
        else if (unwrappedRequest < firstAngle)
        {
            unwrappedRequest += 360.0;
        }
        const auto weight = (unwrappedRequest - firstAngle)
                          / (secondAngle - firstAngle);
        result.leftEar = interpolateEar (
            first, second, true, sampleRate, weight, layout);
        result.rightEar = interpolateEar (
            first, second, false, sampleRate, weight, layout);
        validateOutput();
        return result;
    }

    const auto upper = std::lower_bound (
        directions.begin(), directions.end(), requested,
        [] (const PersonalHrirDirection& direction, double value)
        {
            return direction.azimuthDegrees < value;
        });
    if (upper == directions.begin()
        || (upper != directions.end()
            && std::abs (upper->azimuthDegrees - requested)
                   <= duplicateAngleToleranceDegrees))
    {
        const auto& exact = upper == directions.end() ? directions.back() : *upper;
        result.leftEar = renderStoredEar (exact, true, sampleRate, layout);
        result.rightEar = renderStoredEar (exact, false, sampleRate, layout);
        validateOutput();
        return result;
    }
    if (upper == directions.end())
    {
        const auto& exact = directions.back();
        result.leftEar = renderStoredEar (exact, true, sampleRate, layout);
        result.rightEar = renderStoredEar (exact, false, sampleRate, layout);
        validateOutput();
        return result;
    }

    const auto& first = *(upper - 1);
    const auto& second = *upper;
    const auto weight = (requested - first.azimuthDegrees)
                      / (second.azimuthDegrees - first.azimuthDegrees);
    result.leftEar = interpolateEar (
        first, second, true, sampleRate, weight, layout);
    result.rightEar = interpolateEar (
        first, second, false, sampleRate, weight, layout);
    validateOutput();
    return result;
}
} // namespace xtc
