#include "SharedDummyHeadSofaSource.h"

#include "mysofa.h"
#include <juce_cryptography/juce_cryptography.h>

#include <array>
#include <algorithm>
#include <cmath>
#include <mutex>

namespace xtc::shared_dummy_head
{
namespace
{
constexpr double expectedSampleRateHz = 48000.0;
constexpr juce::int64 maximumSofaBytes = 16 * 1024 * 1024;
constexpr double angleToleranceDegrees = 0.25;
constexpr double elevationToleranceDegrees = 0.25;
constexpr int minimumSupportedAngleDeg = 5;
constexpr int maximumSupportedAngleDeg = 90;
constexpr int angleStepDeg = 5;
constexpr std::array<int, 3> supportedElevationAnglesDeg { -30, 0, 30 };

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
        case MYSOFA_INVALID_COORDINATE_TYPE: return "invalid SOFA coordinate type";
        case MYSOFA_ONLY_EMITTER_WITH_ECI_SUPPORTED: return "unsupported emitter layout";
        case MYSOFA_ONLY_DELAYS_WITH_IR_OR_MR_SUPPORTED: return "unsupported SOFA delay layout";
        case MYSOFA_ONLY_THE_SAME_SAMPLING_RATE_SUPPORTED: return "unsupported mixed sampling rates";
        case MYSOFA_RECEIVERS_WITH_RCI_SUPPORTED: return "unsupported receiver coordinate layout";
        case MYSOFA_RECEIVERS_WITH_CARTESIAN_SUPPORTED: return "unsupported receiver coordinates";
        case MYSOFA_INVALID_RECEIVER_POSITIONS: return "invalid receiver positions";
        case MYSOFA_ONLY_SOURCES_WITH_MC_SUPPORTED: return "unsupported source coordinate layout";
        default: return "unknown libmysofa error";
    }
}

juce::String readAttribute (MYSOFA_ATTRIBUTE* attributes, const char* name)
{
    if (attributes == nullptr || name == nullptr)
        return {};

    if (auto* value = mysofa_getAttribute (attributes, const_cast<char*> (name)))
        return juce::String::fromUTF8 (value);

    return {};
}

double normaliseSignedAzimuth (double azimuthDegrees)
{
    auto value = std::fmod (azimuthDegrees, 360.0);
    if (value <= -180.0)
        value += 360.0;
    else if (value > 180.0)
        value -= 360.0;
    return value;
}

bool isSupportedAngle (int angleDeg) noexcept
{
    return std::abs (angleDeg) >= minimumSupportedAngleDeg
        && std::abs (angleDeg) <= maximumSupportedAngleDeg
        && (std::abs (angleDeg) % angleStepDeg) == 0;
}

bool isSupportedElevationAngle (int elevationDeg) noexcept
{
    return std::find (supportedElevationAnglesDeg.begin(),
                      supportedElevationAnglesDeg.end(),
                      elevationDeg) != supportedElevationAnglesDeg.end();
}

bool floatArrayContainsOnlyFiniteValues (const float* values, size_t count) noexcept
{
    if (values == nullptr || count == 0)
        return false;

    for (size_t index = 0; index < count; ++index)
        if (! std::isfinite ((double) values[index]))
            return false;

    return true;
}

std::vector<juce::File> builtInSourceCandidates (const juce::File& exeDir, const juce::File& workingDirectory)
{
    std::vector<juce::File> candidates;
    const auto fileName = juce::String ("AizuEleWOF@48000.sofa");

    const auto addSearchRoots = [&candidates, &fileName] (const juce::File& start)
    {
        auto current = start;
        for (int depth = 0; depth < 8 && current.isDirectory(); ++depth)
        {
            const auto candidate = current.getChildFile (fileName);
            if (std::find (candidates.begin(), candidates.end(), candidate) == candidates.end() && candidate.existsAsFile())
                candidates.push_back (candidate);
            current = current.getParentDirectory();
        }
    };

   #if JUCE_MAC
    addSearchRoots (exeDir.getSiblingFile ("Resources"));
    addSearchRoots (exeDir);
   #else
    addSearchRoots (exeDir);
    addSearchRoots (exeDir.getSiblingFile ("Resources"));
   #endif
    addSearchRoots (workingDirectory);
    return candidates;
}

bool validateContentSignature (MYSOFA_HRTF* hrtf, juce::String& error)
{
    const auto conventions = readAttribute (hrtf->attributes, "Conventions");
    const auto sofaConventions = readAttribute (hrtf->attributes, "SOFAConventions");
    const auto dataType = readAttribute (hrtf->attributes, "DataType");
    const auto listenerShortName = readAttribute (hrtf->attributes, "ListenerShortName");

    if (! conventions.equalsIgnoreCase ("SOFA"))
    {
        error = "Unsupported SOFA source: Conventions must be SOFA.";
        return false;
    }

    if (sofaConventions != "SimpleFreeFieldHRIR")
    {
        error = "Unsupported SOFA source: only SimpleFreeFieldHRIR is accepted for Shared Dummy Head.";
        return false;
    }

    if (dataType != "FIR")
    {
        error = "Unsupported SOFA source: only FIR datasets are accepted for Shared Dummy Head.";
        return false;
    }

    if (! listenerShortName.containsIgnoreCase ("5128"))
    {
        error = "Unsupported SOFA source: expected the built-in 5128 dummy-head dataset.";
        return false;
    }

    if (hrtf->R != 2)
    {
        error = "Unsupported SOFA source: receiver count must be exactly 2.";
        return false;
    }

    if (hrtf->DataSamplingRate.values == nullptr
        || hrtf->DataSamplingRate.elements == 0
        || ! std::isfinite ((double) hrtf->DataSamplingRate.values[0])
        || std::abs ((double) hrtf->DataSamplingRate.values[0] - expectedSampleRateHz) > 1.0e-3)
    {
        error = "Unsupported SOFA source: sampling rate must be exactly 48000 Hz.";
        return false;
    }

    if (hrtf->DataIR.values == nullptr || hrtf->DataIR.elements != hrtf->M * hrtf->R * hrtf->N)
    {
        error = "Unsupported SOFA source: Data.IR dimensions do not match M x R x N.";
        return false;
    }

    if (! floatArrayContainsOnlyFiniteValues (hrtf->DataIR.values, (size_t) hrtf->DataIR.elements))
    {
        error = "Unsupported SOFA source: Data.IR contains non-finite samples.";
        return false;
    }

    if (hrtf->DataDelay.values != nullptr
        && hrtf->DataDelay.elements != 0
        && hrtf->DataDelay.elements != hrtf->R
        && hrtf->DataDelay.elements != hrtf->M * hrtf->R)
    {
        error = "Unsupported SOFA source: Data.Delay must be empty, R, or M x R.";
        return false;
    }

    if (hrtf->DataDelay.values != nullptr
        && hrtf->DataDelay.elements != 0
        && ! floatArrayContainsOnlyFiniteValues (hrtf->DataDelay.values, (size_t) hrtf->DataDelay.elements))
    {
        error = "Unsupported SOFA source: Data.Delay contains non-finite values.";
        return false;
    }

    if (hrtf->SourcePosition.values == nullptr || hrtf->SourcePosition.elements != hrtf->M * hrtf->C)
    {
        error = "Unsupported SOFA source: SourcePosition must be M x C.";
        return false;
    }

    if (! floatArrayContainsOnlyFiniteValues (hrtf->SourcePosition.values, (size_t) hrtf->SourcePosition.elements))
    {
        error = "Unsupported SOFA source: SourcePosition contains non-finite values.";
        return false;
    }

    return true;
}

LoadResult parseBuiltInSofa (const juce::File& file)
{
    LoadResult result;

    juce::FileInputStream input (file);
    const auto length = input.openedOk() ? input.getTotalLength() : 0;
    if (length > maximumSofaBytes)
        return { {}, juce::String::fromUTF8 ("내장 SOFA 파일이 16 MiB를 넘습니다. 원본 파일로 교체하세요.") };

    juce::MemoryBlock bytes;
    if (length <= 0 || input.readIntoMemoryBlock (bytes, (int) length) != (size_t) length
        || input.getStatus().failed() || ! input.isExhausted())
        return { {}, juce::String::fromUTF8 ("내장 SOFA 파일을 읽을 수 없습니다. 파일과 읽기 권한을 확인하세요.") };

    int loadError = MYSOFA_OK;
    std::unique_ptr<MYSOFA_HRTF, decltype (&mysofa_free)> hrtf (
        mysofa_load_data (static_cast<const char*> (bytes.getData()), bytes.getSize(), &loadError), &mysofa_free);
    if (hrtf == nullptr)
    {
        result.error = juce::String::fromUTF8 ("내장 SOFA 파일을 해석할 수 없습니다. 원본 파일로 교체하세요. (오류 ")
                     + juce::String (loadError) + ")";
        return result;
    }

    const auto checkError = mysofa_check (hrtf.get());
    if (checkError != MYSOFA_OK)
    {
        result.error = "Shared Dummy Head SOFA validation failed: " + mysofaErrorToString (checkError) + ".";
        return result;
    }

    if (! validateContentSignature (hrtf.get(), result.error))
        return result;

    if (hrtf->ReceiverPosition.values == nullptr || hrtf->ReceiverPosition.elements < hrtf->C * hrtf->R)
    {
        result.error = "Unsupported SOFA source: receiver positions are missing.";
        return result;
    }

    if (! floatArrayContainsOnlyFiniteValues (hrtf->ReceiverPosition.values, (size_t) hrtf->ReceiverPosition.elements))
    {
        result.error = "Unsupported SOFA source: receiver positions contain non-finite values.";
        return result;
    }

    const auto receiver0Y = hrtf->ReceiverPosition.values[1];
    const auto receiver1Y = hrtf->ReceiverPosition.values[4];
    const auto leftReceiverIndex = receiver0Y > receiver1Y ? 0 : 1;
    const auto rightReceiverIndex = leftReceiverIndex == 0 ? 1 : 0;

    if (receiver0Y == receiver1Y)
    {
        result.error = "Unsupported SOFA source: could not resolve left/right receiver order.";
        return result;
    }

    mysofa_tospherical (hrtf.get());

    auto source = std::make_shared<SofaSource>();
    source->sourceFile = file;
    source->sourceDescription = "Built-in Shared Dummy Head SOFA";
    source->listenerShortName = readAttribute (hrtf->attributes, "ListenerShortName");
    source->sampleRate = (double) hrtf->DataSamplingRate.values[0];
    source->irLength = (int) hrtf->N;

    source->auditedPeakAligned = juce::SHA256 (bytes).toHexString()
        == "de95c3838097a9e07e477bba14bcc200fa130e807798f6dbd94ea2e5c006b85e";
    source->qualitySummary = source->auditedPeakAligned
        ? "Reviewed original 5128: -30/0/+30 rings retained; +60 excluded (duplicate directions). No spectral denoising. All direction minimum peaks at sample 25; absolute timing unknown."
        : "Unreviewed 5128 file: structural validation only; model-assumed timing unavailable.";

    auto readDelaySeconds = [&hrtf] (unsigned measurementIndex, int receiverIndex) -> double
    {
        if (hrtf->DataDelay.values == nullptr || hrtf->DataDelay.elements == 0)
            return 0.0;

        if (hrtf->DataDelay.elements == hrtf->R)
            return (double) hrtf->DataDelay.values[(size_t) receiverIndex] / hrtf->DataSamplingRate.values[0];

        if (hrtf->DataDelay.elements == hrtf->M * hrtf->R)
            return (double) hrtf->DataDelay.values[(size_t) measurementIndex * hrtf->R + (size_t) receiverIndex] / hrtf->DataSamplingRate.values[0];

        return 0.0;
    };

    for (unsigned measurementIndex = 0; measurementIndex < hrtf->M; ++measurementIndex)
    {
        const auto* sourcePosition = hrtf->SourcePosition.values + (size_t) measurementIndex * hrtf->C;
        const auto azimuthDegrees = normaliseSignedAzimuth ((double) sourcePosition[0]);
        const auto elevationDegrees = (double) sourcePosition[1];

        const auto roundedElevation = (int) std::lround (elevationDegrees);
        if (! isSupportedElevationAngle (roundedElevation))
            continue;
        if (std::abs (elevationDegrees - (double) roundedElevation) > elevationToleranceDegrees)
            continue;

        const auto roundedAzimuth = (int) std::lround (azimuthDegrees);
        if (std::abs (roundedAzimuth) > 180 || roundedAzimuth % angleStepDeg != 0)
            continue;
        if (std::abs (azimuthDegrees - (double) roundedAzimuth) > angleToleranceDegrees)
            continue;

        const auto radius = (double) sourcePosition[2];
        if (! std::isfinite (radius) || radius <= 0.0
            || (source->measurementDistanceMetres > 0.0
                && std::abs (radius - source->measurementDistanceMetres) > 1.0e-4))
        {
            result.error = "Unsupported SOFA source: geometry model requires one finite positive measurement radius.";
            return result;
        }
        source->measurementDistanceMetres = radius;
        auto& elevationResponses = source->responsesByElevationAndAzimuthDeg[roundedElevation];
        if (elevationResponses.count (roundedAzimuth) != 0)
        {
            result.error = "Unsupported SOFA source: duplicate frontal HRIR entries exist for elevation "
                         + juce::String (roundedElevation) + " deg, azimuth "
                         + juce::String (roundedAzimuth) + " deg.";
            return result;
        }

        const auto baseIndex = (size_t) measurementIndex * hrtf->R * hrtf->N;
        BinauralResponse response;
        response.leftEar.assign (hrtf->DataIR.values + baseIndex + (size_t) leftReceiverIndex * hrtf->N,
                                 hrtf->DataIR.values + baseIndex + (size_t) (leftReceiverIndex + 1) * hrtf->N);
        response.rightEar.assign (hrtf->DataIR.values + baseIndex + (size_t) rightReceiverIndex * hrtf->N,
                                  hrtf->DataIR.values + baseIndex + (size_t) (rightReceiverIndex + 1) * hrtf->N);
        response.leftDelaySeconds = readDelaySeconds (measurementIndex, leftReceiverIndex);
        response.rightDelaySeconds = readDelaySeconds (measurementIndex, rightReceiverIndex);
        // Zero channels are invalid transfers; high-frequency notches are not.
        const auto nonzero = [] (const auto& samples)
        { return std::any_of (samples.begin(), samples.end(), [] (float v) { return v != 0.0f; }); };
        if (! nonzero (response.leftEar) || ! nonzero (response.rightEar))
        {
            result.error = "Unsupported SOFA source: an empty/zero ear response exists in the supported layers.";
            return result;
        }
        if (isSupportedAngle (roundedAzimuth))
            source->frontalResponsesByElevationAndAzimuthDeg[roundedElevation].emplace (roundedAzimuth, response);
        elevationResponses.emplace (roundedAzimuth, std::move (response));
    }

    for (const auto elevation : supportedElevationAnglesDeg)
    {
        const auto elevationIt = source->frontalResponsesByElevationAndAzimuthDeg.find (elevation);
        if (elevationIt == source->frontalResponsesByElevationAndAzimuthDeg.end())
        {
            result.error = "Unsupported SOFA source: missing exact frontal HRIR layer at elevation "
                         + juce::String (elevation) + " deg.";
            return result;
        }

        for (int angle = minimumSupportedAngleDeg; angle <= maximumSupportedAngleDeg; angle += angleStepDeg)
        {
            if (elevationIt->second.count (angle) == 0
                || elevationIt->second.count (-angle) == 0)
            {
                result.error = "Unsupported SOFA source: missing exact frontal HRIR at elevation "
                             + juce::String (elevation) + " deg, azimuth "
                             + juce::String (angle) + " deg / -" + juce::String (angle) + " deg.";
                return result;
            }
        }
    }

    result.source = std::move (source);
    return result;
}
} // namespace

void Settings::sanitise() noexcept
{
    if (symmetrizeReference != SymmetrizeReference::left
        && symmetrizeReference != SymmetrizeReference::right)
    {
        symmetrizeReference = SymmetrizeReference::left;
    }

    if (elevationAngleDeg <= -15)
        elevationAngleDeg = -30;
    else if (elevationAngleDeg >= 15)
        elevationAngleDeg = 30;
    else
        elevationAngleDeg = 0;

    ipsilateralAngleDeg = juce::jlimit (minimumSupportedAngleDeg, maximumSupportedAngleDeg, ipsilateralAngleDeg);
    ipsilateralAngleDeg -= ipsilateralAngleDeg % angleStepDeg;
    if (ipsilateralAngleDeg < minimumSupportedAngleDeg)
        ipsilateralAngleDeg = minimumSupportedAngleDeg;

    contralateralAngleDeg = juce::jlimit (minimumSupportedAngleDeg, maximumSupportedAngleDeg, contralateralAngleDeg);
    contralateralAngleDeg -= contralateralAngleDeg % angleStepDeg;
    if (contralateralAngleDeg < minimumSupportedAngleDeg)
        contralateralAngleDeg = minimumSupportedAngleDeg;
    if (contralateralAngleDeg < ipsilateralAngleDeg)
        contralateralAngleDeg = ipsilateralAngleDeg;

    crossEarItdOffsetUs = juce::jlimit (-40, 40, crossEarItdOffsetUs);
}

LoadResult loadBuiltInSofaSource()
{
    return loadBuiltInSofaSource (juce::File::getSpecialLocation (juce::File::currentExecutableFile).getParentDirectory(),
                                  juce::File::getCurrentWorkingDirectory());
}

LoadResult loadBuiltInSofaSource (const juce::File& executableDirectory, const juce::File& workingDirectory)
{
    static std::mutex cacheMutex;
    static std::weak_ptr<const SofaSource> cachedSource;
    static juce::String cachedPath;

    const auto candidates = builtInSourceCandidates (executableDirectory, workingDirectory);
    if (candidates.empty())
        return { {}, "Shared Dummy Head SOFA not found. Expected built-in file AizuEleWOF@48000.sofa near the project root or next to the executable." };

    juce::String firstError;
    for (const auto& candidate : candidates)
    {
        const auto candidatePath = candidate.getFullPathName();

        {
            const std::scoped_lock lock (cacheMutex);
            if (candidatePath == cachedPath)
            {
                if (auto existing = cachedSource.lock())
                    return { existing, {} };
            }
        }

        auto parsed = parseBuiltInSofa (candidate);
        if (parsed)
        {
            const std::scoped_lock lock (cacheMutex);
            cachedPath = candidatePath;
            cachedSource = parsed.source;
            return parsed;
        }
        if (firstError.isEmpty())
            firstError = parsed.error;
    }

    return { {}, firstError };
}
} // namespace xtc::shared_dummy_head
