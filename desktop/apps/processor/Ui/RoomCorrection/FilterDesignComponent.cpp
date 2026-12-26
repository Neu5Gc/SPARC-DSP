#include "FilterDesignComponent.h"

#include "Measurements/OmnidirectionalMeasurementPolicy.h"
#include "Measurements/CorrectionFilterExporter.h"
#include "Measurements/RoomCorrectionApplyRequest.h"
#include "Measurements/RoomCorrectionPrediction.h"
#include "Persistence/AppStateStore.h"
#include "Routing/CorrectionEq.h"
#include "Ui/Common/MeasurementResultPlotModel.h"
#include "Ui/Routing/RoutingComponent.h"
#include "UiTheme.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <initializer_list>
#include <limits>
#include <mutex>

namespace xtc
{
namespace
{
constexpr int headerHeight = 84;
constexpr int settingsWidth = 320;
constexpr int plotHeight = 820;

void setFrequencyRange (juce::Slider& slider, double minimum, double maximum, double interval)
{
    maximum = std::max (maximum, minimum + 0.001);
    auto range = juce::NormalisableRange<double> {
        minimum, maximum,
        [] (double low, double high, double proportion)
        { return low * std::pow (high / low, proportion); },
        [] (double low, double high, double value)
        { return std::log (value / low) / std::log (high / low); },
        [interval] (double low, double high, double value)
        { return juce::jlimit (low, high, low + interval * std::round ((value - low) / interval)); }
    };
    range.interval = interval;
    slider.setNormalisableRange (std::move (range));
}

juce::String correctionResponseLabel (const measurements::MeasurementPath& path)
{
    if (path.key.target.domain == measurements::MeasurementTargetDomain::hardwareOutput
        && path.key.receiver == measurements::MeasurementReceiverRole::omnidirectionalMicrophone)
        return measurements::formatOmnidirectionalOutputDisplayLabel (path.routingOutputIndex, path.outputRole, false);
    return path.stableLabel;
}

struct TimingGroupValidation
{
    bool valid = false;
    double selectedDelayMs = 0.0;
    juce::String error;
};

TimingGroupValidation validateSelectedTimingGroup (
    const measurements::MeasurementResultSet& measurements,
    const std::vector<measurements::RoomCorrectionDesignEntry>& designs,
    const measurements::RoomCorrectionDesignEntry& selected)
{
    const auto* selectedPath = measurements.findPath (selected.key);
    if (selectedPath == nullptr)
        return { false, 0.0, juce::String::fromUTF8 ("측정 응답을 다시 선택하세요.") };
    const auto selectedReference = selectedPath->acousticTiming.referenceOutputIndex;
    if (! measurements::isUsableAcousticTiming (selectedPath->acousticTiming)
        || (selectedPath->acousticTiming.status == measurements::AcousticTimingStatus::referenceAligned && selectedPath->outputRole != OutputRole::lfe)
        || selectedReference < 0 || ! measurements::hasConsistentRelativeDelay (selectedPath->acousticTiming, selectedPath->sampleRate))
        return { false, 0.0, juce::String::fromUTF8 ("선택한 출력의 타이밍을 다시 측정하세요.") };

    // The persisted ms field can be rounded by half a sample. Do not feed
    // that rounding error into the Mix fractional-delay interpolator.
    const auto arrivalMs = [] (const measurements::MeasurementPath& path)
    { return path.acousticTiming.relativeDelaySamples * 1000.0 / path.sampleRate; };
    auto latestArrivalMs = -std::numeric_limits<double>::infinity();
    for (const auto& entry : designs)
    {
        if (! entry.included) continue;
        const auto* path = measurements.findPath (entry.key);
        if (path == nullptr)
            return { false, 0.0, juce::String::fromUTF8 ("누락된 출력을 다시 측정하세요.") };
        if (! measurements::isUsableAcousticTiming (path->acousticTiming)
            || (path->acousticTiming.status == measurements::AcousticTimingStatus::referenceAligned && path->outputRole != OutputRole::lfe)
            || path->acousticTiming.referenceOutputIndex < 0
            || ! measurements::hasConsistentRelativeDelay (path->acousticTiming, path->sampleRate))
            return { false, 0.0, juce::String::fromUTF8 ("모든 출력의 타이밍을 확인하세요.") };
        if (path->acousticTiming.referenceOutputIndex != selectedReference)
            return { false, 0.0, juce::String::fromUTF8 ("모든 출력을 같은 기준으로 다시 측정하세요.") };
        if (path->acousticTiming.status == measurements::AcousticTimingStatus::valid)
            latestArrivalMs = std::max (latestArrivalMs, arrivalMs (*path));
    }
    // The LFE search works from its common reference phase, never an ambiguous peak.
    if (selectedPath->acousticTiming.status == measurements::AcousticTimingStatus::referenceAligned)
        return { true, 0.0, {} };
    if (! std::isfinite (latestArrivalMs))
        return { false, 0.0, juce::String::fromUTF8 ("타이밍 기준을 확인하고 다시 측정하세요.") };
    return { true, juce::jmax (0.0, latestArrivalMs - arrivalMs (*selectedPath)), {} };
}

TimingGroupValidation validateSelectedTimingGroup (
    const measurements::RoomCorrectionWorkspace::Snapshot& snapshot,
    const measurements::RoomCorrectionDesignEntry& selected)
{
    return validateSelectedTimingGroup (
        snapshot.measurements, snapshot.designs, selected);
}

MagnitudePreviewSeries magnitudeFromComplex (const std::vector<double>& frequencies,
                                             const std::vector<std::complex<double>>& values)
{
    MagnitudePreviewSeries result;
    const auto count = juce::jmin (frequencies.size(), values.size());
    result.frequenciesHz.assign (frequencies.begin(), frequencies.begin() + (ptrdiff_t) count);
    result.rawValuesDb.reserve (count);
    for (size_t index = 0; index < count; ++index)
        result.rawValuesDb.push_back (20.0 * std::log10 (juce::jmax (1.0e-12, std::abs (values[index]))));
    return result;
}

MagnitudePreviewSeries magnitudeFromDb (const std::vector<double>& frequencies,
                                        const std::vector<double>& values)
{
    MagnitudePreviewSeries result;
    const auto count = juce::jmin (frequencies.size(), values.size());
    result.frequenciesHz.assign (frequencies.begin(), frequencies.begin() + (ptrdiff_t) count);
    result.rawValuesDb.assign (values.begin(), values.begin() + (ptrdiff_t) count);
    return result;
}

bool writeMonoWav (const juce::File& file, const std::vector<float>& samples, double sampleRate,
                   juce::String& error, double alignmentDelayMs)
{
    // Applied and exported FIRs must retain coefficients above unity exactly.
    return measurements::exportCorrectionFilter (
        { samples, sampleRate, alignmentDelayMs, "Room correction" }, file, error);
}

int nextPowerOfTwo (int value)
{
    auto result = 1;
    while (result < value && result < (1 << 30)) result <<= 1;
    return result;
}
} // namespace

class FilterDesignComponent::StableConditioningCache final
{
public:
    std::shared_ptr<const std::vector<float>> getOrPrepare (
        const measurements::MeasurementPath& path,
        const measurements::CorrectionSettings& settings,
        std::uint64_t measurementContextRevision,
        const std::vector<float>& preparedImpulse,
        juce::String& error,
        const std::function<bool()>& shouldCancel)
    {
        if (shouldCancel && shouldCancel())
        {
            error = "Correction preview cancelled.";
            return {};
        }
        if (settings.conditioningMode == measurements::CorrectionConditioningMode::referenceAligned)
        {
            error.clear();
            return std::make_shared<const std::vector<float>> (preparedImpulse);
        }
        const auto key = makeKey (
            path, settings, measurementContextRevision);
        {
            const std::scoped_lock lock (mutex);
            for (auto& entry : entries)
                if (entry.key == key)
                {
                    entry.lastUse = ++useCounter;
                    return entry.impulse;
                }
        }

        auto conditioned = std::make_shared<const std::vector<float>> (
            measurements::prepareStableCorrectionConditioningCancellable (
                preparedImpulse, path.sampleRate, path.validatedDirectPeakSample,
                settings.stableFdwCycles, error, shouldCancel));
        if (error.isNotEmpty())
            return {};

        const auto bytes = conditioned->size() * sizeof (float);
        if (bytes > maximumBytes)
            return conditioned;

        const std::scoped_lock lock (mutex);
        for (auto& entry : entries)
            if (entry.key == key)
            {
                entry.lastUse = ++useCounter;
                return entry.impulse;
            }
        while (! entries.empty() && (entries.size() >= maximumEntries || totalBytes + bytes > maximumBytes))
        {
            const auto oldest = std::min_element (entries.begin(), entries.end(),
                [] (const auto& left, const auto& right) { return left.lastUse < right.lastUse; });
            totalBytes -= oldest->bytes;
            entries.erase (oldest);
        }
        entries.push_back ({ key, conditioned, bytes, ++useCounter });
        totalBytes += bytes;
        return conditioned;
    }

private:
    struct Entry
    {
        juce::String key;
        std::shared_ptr<const std::vector<float>> impulse;
        size_t bytes = 0;
        std::uint64_t lastUse = 0;
    };

    static juce::String makeKey (const measurements::MeasurementPath& path,
                                 const measurements::CorrectionSettings& settings,
                                 std::uint64_t measurementContextRevision)
    {
        const auto& window = path.impulseWindow;
        return juce::String (measurementContextRevision) + ":"
             + measurements::measurementPathStableId (path.key) + ":" + juce::String (path.analysisRevision)
             + ":" + juce::String (path.sampleRate, 12) + ":" + juce::String ((int) window.type)
             + ":" + juce::String ((int) window.referenceMode) + ":" + juce::String (window.referenceSample)
             + ":" + juce::String (window.leftMs, 12) + ":" + juce::String (window.rightMs, 12)
             + ":" + juce::String ((int) settings.conditioningMode) + ":" + juce::String (settings.stableFdwCycles, 12)
             + ":" + juce::String (path.validatedDirectPeakSample);
    }

    static constexpr size_t maximumEntries = 8;
    static constexpr size_t maximumBytes = 64u * 1024u * 1024u;
    std::mutex mutex;
    std::vector<Entry> entries;
    size_t totalBytes = 0;
    std::uint64_t useCounter = 0;
};


namespace
{
bool wornBank (const measurements::RoomCorrectionTargetSnapshot& topology)
{
    return std::count (topology.outputRoles.begin(), topology.outputRoles.end(), OutputRole::headphone) == 2
        && std::find (topology.outputRoles.begin(), topology.outputRoles.end(), OutputRole::speaker) == topology.outputRoles.end();
}

juce::String validateCompleteMeasurementCatalog (
    const measurements::MeasurementResultSet& catalog,
    const std::vector<measurements::RoomCorrectionDesignEntry>& designs,
    const juce::String& positionId,
    const measurements::RoomCorrectionTargetSnapshot& topology, bool requireIncluded)
{
    if (topology.outputChannelCount <= 0 || topology.outputRoles.size() != (size_t) topology.outputChannelCount)
        return juce::String::fromUTF8 ("재생 구성에서 출력 배정을 확인하세요.");
    const bool worn = wornBank (topology);
    const measurements::MeasurementPath* first = nullptr;
    int eligible = 0;
    for (int output = 0; output < topology.outputChannelCount; ++output)
    {
        const auto role = topology.outputRoles[(size_t) output];
        if (role != OutputRole::speaker && role != OutputRole::lfe) continue;
        ++eligible;
        measurements::MeasurementPathKey key {
            { measurements::MeasurementTargetDomain::hardwareOutput, output },
            measurements::MeasurementReceiverRole::omnidirectionalMicrophone };
        const auto prefix = juce::String::fromUTF8 ("출력 ") + juce::String (output + 1) + " · ";
        if (worn)
        {
            int included = 0;
            for (const auto& e : designs)
                if (e.included && e.key.target == key.target) { key = e.key; ++included; }
            if (included != 1 || key.receiver == measurements::MeasurementReceiverRole::omnidirectionalMicrophone)
                return prefix + juce::String::fromUTF8 ("헤드폰 착용 상태에서 SUB를 측정한 뒤 기준 귀 하나만 포함하세요.");
        }
        const auto* path = catalog.findPath (key);
        if (path == nullptr || path->impulseSamples.empty()) return prefix + juce::String::fromUTF8 ("이 스피커 또는 SUB를 먼저 측정하세요.");
        if (worn && (path->captureCondition != "headphones-worn" || path->headphoneIdentifier.trim().isEmpty()
            || ! juce::isPositiveAndBelow (path->acousticTiming.referenceOutputIndex, topology.outputChannelCount)
            || topology.outputRoles[(size_t) path->acousticTiming.referenceOutputIndex] != OutputRole::headphone
            || (first && (first->headphoneIdentifier != path->headphoneIdentifier || first->key.receiver != key.receiver))))
            return prefix + juce::String::fromUTF8 ("동일한 헤드폰과 기준 귀로 다시 측정하세요.");
        if (first && first->physicalMicChannel != path->physicalMicChannel)
            return prefix + juce::String::fromUTF8 ("같은 마이크 입력으로 다시 측정하세요.");
        first = path;
        if (!measurements::responseCalibrationMatches(path->responseCalibrationIdentity, topology.responseCalibrationIdentity))
            return prefix + juce::String::fromUTF8("스피커 보정이 달라졌습니다. 현재 보정으로 다시 측정하세요.");
        if (path->routingOutputIndex != output || path->outputRole != role
            || path->capturedOutputChannelCount != topology.outputChannelCount
            || path->capturedOutputRoles != topology.outputRoles
            || (! topology.topologyIdentifier.isEmpty() && path->capturedTopologyIdentifier != topology.topologyIdentifier)
            || path->measurementPositionId != positionId)
            return prefix + juce::String::fromUTF8 ("현재 출력 구성과 청취 위치에서 다시 측정하세요.");
        if (path->sampleRate != 48000.0 || ! measurements::isUsableAcousticTiming (path->acousticTiming)
            || (path->acousticTiming.status == measurements::AcousticTimingStatus::referenceAligned && path->outputRole != OutputRole::lfe)
            || path->acousticTiming.referenceOutputIndex < 0
            || ! measurements::hasConsistentRelativeDelay (path->acousticTiming, path->sampleRate))
            return prefix + juce::String::fromUTF8 ("타이밍을 포함해 48 kHz로 다시 측정하세요.");
        const auto entry = std::find_if (designs.begin(), designs.end(),
            [&] (const auto& e) { return e.key == key; });
        if (entry == designs.end()) return prefix + juce::String::fromUTF8 ("측정 응답을 다시 선택하세요.");
        if (requireIncluded && ! entry->included)
            return prefix + juce::String::fromUTF8 ("적용하려면 모든 스피커와 SUB를 포함하세요.");
    }
    if (worn)
        for (const auto& e : designs)
            if (e.included && (e.key.target.domain != measurements::MeasurementTargetDomain::hardwareOutput
                || ! juce::isPositiveAndBelow (e.key.target.logicalIndex, topology.outputChannelCount)
                || topology.outputRoles[(size_t)e.key.target.logicalIndex] != OutputRole::lfe))
                return juce::String::fromUTF8 ("헤드폰 착용 보정에는 측정한 SUB만 포함하세요.");
    return eligible > 0 ? juce::String() : juce::String (juce::String::fromUTF8 ("스피커 또는 SUB를 배정하세요."));
}

bool sameCorrectionPlant (const RoutingState& a, const RoutingState& b)
{
    return roomCorrectionPlantSignature (a) == roomCorrectionPlantSignature (b);
}

// Applying a design never raises an output gain, so a gain above 0 dB does not count as kept.
double keptOutputGainDb (const ChannelDspConfig& dsp) { return std::min (0.0, dsp.gainDb); }

constexpr double shownGainStepDb = 0.005; // Smaller differences are rounding.

/** True if a preview raises an output above its present gain although that gain is the user's own by now. */
bool raisesUserGain (const measurements::RoomCorrectionWorkspace& workspace, const RoutingState& live)
{
    const auto user = workspace.withUserGains (live);
    const auto& entries = workspace.designEntriesForUi();
    return std::any_of (entries.begin(), entries.end(), [&] (const auto& entry)
    {
        const auto output = entry.key.target.logicalIndex;
        return entry.included && entry.preview && juce::isPositiveAndBelow (output, (int) live.outputChannels.size())
            && entry.preview->appliedGainDb > live.outputChannels[(size_t) output].dsp.gainDb + shownGainStepDb
            && entry.preview->appliedGainDb > keptOutputGainDb (user.outputChannels[(size_t) output].dsp) + shownGainStepDb;
    });
}

/** Designs the FIR so that response x EQ x FIR x installed gain reaches the target.
    The gain drops only as far as the EQ and FIR need at the boost limit. A design that
    starts from the installed gain gives the same result, so repeated runs do not walk down. */
template <typename Design>
bool designForKeptGain (measurements::RoomCorrectionDesignPreview& preview, const ChannelDspConfig& dsp,
                        double maximumBoostDb, const Design& design)
{
    constexpr double toleranceDb = 0.005;
    const auto kept = keptOutputGainDb (dsp);
    double offset = 0.0, headroom = 0.0;
    const auto attempt = [&] (double offsetDb)
    {
        offset = offsetDb;
        preview.design = design (offset);
        headroom = preview.design.valid
            ? measurements::roomCorrectionHeadroomGainDb (preview.design, dsp, maximumBoostDb) : 0.0;
        return preview.design.valid && std::isfinite (headroom);
    };
    auto usable = attempt (-kept);
    preview.appliedGainDb = kept;
    if (usable && headroom < kept - toleranceDb)
    {
        usable = kept == 0.0 || attempt (0.0);
        preview.appliedGainDb = std::min (kept, headroom);
        const auto uncompensated = preview.design;
        // The peak rises by at most the offset, so the excess is always safe to take off.
        auto next = -preview.appliedGainDb;
        for (int pass = 0; usable; ++pass)
        {
            if (pass == 8 || next <= toleranceDb)
            {
                preview.design = uncompensated;
                offset = 0.0;
                break;
            }
            usable = attempt (next);
            const auto excess = preview.appliedGainDb - headroom;
            if (excess <= toleranceDb) break;
            next -= excess;
        }
    }
    if (! usable) return false;
    // The stored diagnostics show the acoustic target, like those rebuilt from a project.
    preview.design.referenceLevelDb -= offset;
    for (auto& value : preview.design.targetDb) value -= offset;
    return true;
}

/** Median distance below the target over the correction range that this output reproduces.
    Narrow dips do not count. */
double levelBelowTargetDb (const measurements::RoomCorrectionDesignPreview& preview,
                           const measurements::CorrectionSettings& settings)
{
    const auto& d = preview.design;
    const auto count = d.frequenciesHz.size();
    if (! settings.technicalTarget || d.targetDb.size() != count || d.designConditionedDb.size() != count
        || d.actualFilterDb.size() != count) return 0.0;
    std::vector<std::pair<double, double>> values;
    double total = 0.0;
    for (size_t i = 1; i < count; ++i)
    {
        const auto hz = d.frequenciesHz[i];
        if (hz < settings.correctionLowHz || hz > settings.correctionHighHz
            || d.targetDb[i] < d.referenceLevelDb - 6.5) continue;
        values.emplace_back (d.targetDb[i] - d.designConditionedDb[i] - d.actualFilterDb[i] - preview.appliedGainDb, 1.0 / hz);
        total += 1.0 / hz;
    }
    std::sort (values.begin(), values.end());
    double sum = 0.0;
    for (const auto& [value, weight] : values)
        if ((sum += weight) >= total * 0.5) return value;
    return 0.0;
}
}

class FilterDesignComponent::SystemDesignJob final : public juce::ThreadPoolJob
{
public:
    SystemDesignJob (juce::Component::SafePointer<FilterDesignComponent> ui,
        std::shared_ptr<std::atomic<std::uint64_t>> latest, std::uint64_t id,
        measurements::RoomCorrectionWorkspace::Snapshot input, RoutingState route, RoutingState userRoute,
        bool recommend, double range, measurements::RoomCorrectionFeedSettings feeds, bool wornSub)
        : juce::ThreadPoolJob ("Room correction system design"), owner (ui), latestGeneration (std::move (latest)),
          generation (id), snapshot (std::move (input)), routingState (std::move (route)), userRouting (std::move (userRoute)),
          recommendCrossover (recommend), searchRange (range), feedSettings (feeds), worn (wornSub) {}
    JobStatus runJob() override
    {
        const auto cancelled = [this] { return shouldExit() || latestGeneration->load() != generation; };
        const auto originalRevision = snapshot.revision;
        juce::String error;
        std::vector<std::vector<float>> inputs, conditioned;
        std::vector<size_t> indices;
        std::vector<measurements::TechnicalCorrectionMeasurement> seedInputs;
        const auto feeds = measurements::resolveRoomCorrectionFeeds (routingState, feedSettings);
        bool hasSub = false;
        for (size_t i = 0; i < snapshot.designs.size(); ++i)
        {
            if (cancelled()) return jobHasFinished;
            const auto& entry = snapshot.designs[i];
            if (! entry.included) continue;
            const auto* path = snapshot.measurements.findPath (entry.key);
            if (path == nullptr || path->routingOutputIndex < 0
                || path->routingOutputIndex >= (int) routingState.outputChannels.size()
                || (path->outputRole != OutputRole::speaker && path->outputRole != OutputRole::lfe))
            { error = juce::String::fromUTF8 ("각 측정의 스피커와 SUB 배정을 확인하세요."); break; }
            if (! worn && feeds.error.isNotEmpty()) { error = feeds.error; break; }
            if (worn && ! recommendCrossover && (entry.settings.correctionLowHz < 10 || entry.settings.correctionHighHz > 200))
            { error = juce::String::fromUTF8 ("착용 SUB 보정 대역은 측정 범위인 10~200 Hz 안에서 설정하세요."); break; }
            if (! validateSelectedTimingGroup (snapshot, entry).valid || path->sampleRate != 48000.0)
            { error = juce::String::fromUTF8 ("같은 기준으로 모든 출력을 48 kHz로 다시 측정하세요."); break; }
            std::vector<float> input;
            if (! measurements::prepareCorrectionInput (*path, input, error)) break;
            input = applyCorrectionEq (input, routingState.outputChannels[(size_t) path->routingOutputIndex].dsp, path->sampleRate);
            hasSub |= ! worn && path->outputRole == OutputRole::lfe;
            // Suggest a level for what is heard through the kept gains. An output trimmed beyond
            // the cut range counts as muted and must not pull the shared level down.
            auto heard = input;
            const auto kept = keptOutputGainDb (userRouting.outputChannels[(size_t) path->routingOutputIndex].dsp);
            if (kept > -measurements::stableDefaultMaximumCutDb)
                for (auto& x : heard) x *= juce::Decibels::decibelsToGain ((float) kept);
            seedInputs.push_back ({ std::move (heard), path->sampleRate, ! worn && path->outputRole == OutputRole::lfe });
            conditioned.push_back (path->acousticTiming.status == measurements::AcousticTimingStatus::referenceAligned
                ? input : measurements::prepareStableCorrectionConditioningCancellable (
                    input, path->sampleRate, path->validatedDirectPeakSample,
                    measurements::stableDefaultFdwCycles, error, cancelled));
            if (error.isNotEmpty()) break;
            inputs.push_back (std::move (input)); indices.push_back (i);
        }
        if (indices.empty() && error.isEmpty()) error = juce::String::fromUTF8 ("측정한 스피커나 SUB를 하나 이상 선택하세요.");
        if (recommendCrossover && error.isEmpty())
        {
            const auto seed = measurements::recommendTechnicalCorrection (seedInputs, cancelled, &snapshot.microphoneCalibration);
            if (! seed.valid) error = seed.error;
            else { snapshot.targetCurve = measurements::TargetCurveModel::makeFlat(); snapshot.targetCurve.targetLevelDb = seed.targetLevelDb; snapshot.targetCurveInitialised = true; }
        }
        auto bestSnapshot = snapshot;
        measurements::RoomCorrectionSystemAlignment bestAlignment;
        double bestCost = std::numeric_limits<double>::infinity();
        std::vector<std::pair<double, int>> candidates;
        if (recommendCrossover && hasSub)
            for (auto fc : { 50.0, 63.0, 80.0, 100.0, 125.0, 160.0 })
                for (auto order : { 2, 4, 6, 8 }) candidates.emplace_back (fc, order);
        else if (! indices.empty()) candidates.emplace_back (snapshot.designs[indices.front()].settings.crossoverFrequencyHz,
                                                             snapshot.designs[indices.front()].settings.linkwitzRileyOrder);
        int rejected = 0;
        if (error.isEmpty()) for (const auto& candidate : candidates)
        {
            if (cancelled()) return jobHasFinished;
            auto trial = snapshot;
            std::vector<measurements::RoomCorrectionSystemResponse> responses;
            double boostPenalty = 0.0;
            bool valid = true;
            for (size_t j = 0; j < indices.size(); ++j)
            {
                auto& entry = trial.designs[indices[j]];
                const auto& path = *trial.measurements.findPath (entry.key);
                auto& settings = entry.settings;
                settings.technicalTarget = true; settings.firLength = 4096;
                settings.conditioningMode = path.acousticTiming.status == measurements::AcousticTimingStatus::referenceAligned
                    ? measurements::CorrectionConditioningMode::referenceAligned : measurements::CorrectionConditioningMode::stable;
                settings.stableFdwCycles = measurements::stableDefaultFdwCycles;
                settings.maximumCutDb = measurements::stableDefaultMaximumCutDb;
                if (recommendCrossover)
                {
                    settings.maximumBoostDb = 3.0; settings.correctionLowHz = 20.0; settings.correctionHighHz = 200.0;
                    settings.crossoverType = worn ? measurements::CrossoverType::off : path.outputRole == OutputRole::lfe ? measurements::CrossoverType::lowPass
                        : hasSub ? measurements::CrossoverType::highPass : measurements::CrossoverType::off;
                    settings.crossoverFrequencyHz = candidate.first; settings.linkwitzRileyOrder = candidate.second;
                }
                measurements::RoomCorrectionDesignPreview preview;
                preview.sourceRevision = path.analysisRevision;
                const auto& dsp = userRouting.outputChannels[(size_t) path.routingOutputIndex].dsp;
                preview.appliedDelayMs = worn ? dsp.delayMs : validateSelectedTimingGroup (trial, entry).selectedDelayMs;
                if (! designForKeptGain (preview, dsp, settings.maximumBoostDb, [&] (double offsetDb)
                    {
                        auto target = trial.targetCurve;
                        target.targetLevelDb += offsetDb;
                        return measurements::designMinimumPhaseCorrectionCancellable (
                            inputs[j], path.sampleRate, settings, target, path.validatedDirectPeakSample,
                            preview.appliedDelayMs, &conditioned[j], cancelled, &trial.microphoneCalibration);
                    }))
                {
                    error = ! preview.design.valid ? preview.design.error
                        : juce::String::fromUTF8 ("EQ와 FIR의 합산 증폭을 확인할 수 없습니다. 필터를 확인하세요.");
                    valid = false;
                    break;
                }
                preview.design.summary += "; output gain " + juce::String (preview.appliedGainDb, 2)
                    + " dB for combined correction EQ/FIR headroom budget";
                double penalty = 0.0; int bins = 0;
                for (size_t b = 0; b < preview.design.frequenciesHz.size() && b < preview.design.requestedFilterDb.size(); ++b)
                    if (preview.design.frequenciesHz[b] >= candidate.first / 2 && preview.design.frequenciesHz[b] <= candidate.first * 2)
                    { penalty += std::max (0.0, preview.design.requestedFilterDb[b] - settings.maximumBoostDb); ++bins; }
                boostPenalty += penalty / std::max (1, bins);
                const auto& feed = feeds.outputs[(size_t) path.routingOutputIndex];
                const auto mask = outputSourceInputMask (feed.source) & 3u;
                if (mask != 0)
                {
                    auto response = measurements::makeRoomCorrectionSystemResponse (path, preview.design,
                        (OutputSourceSelect) mask, preview.appliedDelayMs, preview.appliedGainDb);
                    for (auto& v : response.correctedComplex) v *= feed.bassGain;
                    responses.push_back (std::move (response));
                }
                entry.preview = std::move (preview);
            }
            if (! valid) { ++rejected; continue; }
            measurements::RoomCorrectionSystemAlignment alignment;
            if (hasSub)
            {
                measurements::RoomCorrectionAlignmentSettings options; options.searchRangeMs = searchRange;
                alignment = measurements::alignRoomCorrectionSystem (responses, candidate.first, trial.targetCurve.targetLevelDb, options, cancelled);
                if (! alignment.valid) { error = alignment.error; ++rejected; continue; }
                if (recommendCrossover && (alignment.smoothedErrorDb > 12.0 || alignment.cancellationDb > 6.0 || boostPenalty > 12.0))
                { ++rejected; continue; }
            }
            const auto cost = alignment.score + 0.2 * boostPenalty;
            if (cost >= bestCost) continue;
            for (auto i : indices)
            {
                auto& entry = trial.designs[i];
                const auto& path = *trial.measurements.findPath (entry.key);
                auto& preview = *entry.preview;
                const auto added = path.outputRole == OutputRole::lfe ? std::max (0.0, alignment.relativeSubDelayMs)
                                                                     : std::max (0.0, -alignment.relativeSubDelayMs);
                preview.appliedDelayMs += added;
                const auto sign = path.outputRole == OutputRole::lfe && alignment.invertSubwoofer ? -1.0 : 1.0;
                for (auto& x : preview.design.impulseResponse) x *= (float) sign;
                for (auto& x : preview.design.filterComplex) x *= sign;
                const auto rendered = measurements::makeRoomCorrectionSystemResponse (path, preview.design,
                    OutputSourceSelect::off, preview.appliedDelayMs, preview.appliedGainDb);
                preview.design.predictedComplex = rendered.correctedComplex;
                preview.design.predictedDb = magnitudeFromComplex (rendered.frequenciesHz, rendered.correctedComplex).rawValuesDb;
                preview.design.summary += "; system delay " + juce::String (preview.appliedDelayMs, 2) + " ms"
                    + (sign < 0.0 ? "; LFE polarity inverted" : "");
            }
            bestCost = cost; bestSnapshot = std::move (trial); bestAlignment = std::move (alignment);
        }
        if (cancelled()) return jobHasFinished;
        if (! std::isfinite (bestCost) && error.isEmpty()) error = juce::String::fromUTF8 ("크로스오버를 제안할 수 없습니다. 보정 대역과 증폭 한도를 확인하세요.");
        if (std::isfinite (bestCost))
        {
            error.clear();
            if (hasSub) bestAlignment.warning = juce::String::fromUTF8 ("좌우 평균 + SUB의 RMS 오차 ") + juce::String (bestAlignment.smoothedErrorDb, 2)
                + juce::String::fromUTF8 (" dB, 상쇄 ") + juce::String (bestAlignment.cancellationDb, 2) + " dB; "
                + juce::String (rejected) + juce::String::fromUTF8 ("개 후보 제외. ") + bestAlignment.warning;
        }
        juce::MessageManager::callAsync ([safe = owner, id = generation, originalRevision,
            result = std::move (bestSnapshot), route = std::move (routingState), alignment = std::move (bestAlignment), error] () mutable
        { if (safe != nullptr) safe->handleSystemDesignResult (id, originalRevision, std::move (result), std::move (route), std::move (alignment), error); });
        return jobHasFinished;
    }
private:
    juce::Component::SafePointer<FilterDesignComponent> owner;
    std::shared_ptr<std::atomic<std::uint64_t>> latestGeneration;
    std::uint64_t generation;
    measurements::RoomCorrectionWorkspace::Snapshot snapshot;
    RoutingState routingState, userRouting; // The outputs as they play, and with the gains the user had set.
    bool recommendCrossover;
    double searchRange;
    measurements::RoomCorrectionFeedSettings feedSettings;
    bool worn;
};

void FilterDesignComponent::launchSystemDesign (bool recommend)
{
    if (workspace == nullptr || workspace->designEntriesForUi().empty() || feedback.pending()) return;
    stopTimer();
    const auto snapshot = workspace->snapshot();
    if (! recommend && ! snapshot.targetCurveInitialised) { setStatus (juce::String::fromUTF8("미리 보기 전에 목표를 설정하세요.")); return; }
    const auto topology = callbacks.currentOutputTopology ? callbacks.currentOutputTopology() : std::nullopt;
    if (! topology) { setStatus (juce::String::fromUTF8("현재 출력 구성을 사용할 수 없습니다.")); return; }
    const auto catalogError = validateCompleteMeasurementCatalog (snapshot.measurements, snapshot.designs, snapshot.measurementPositionId, *topology, false);
    if (catalogError.isNotEmpty()) { setStatus (catalogError); return; }
    observeWorkspaceRevision (snapshot.revision);
    const auto generation = ++*previewGeneration;
    activePreviewGeneration = generation; activeRecommendationGeneration = recommend ? generation : 0;
    systemAlignment = {}; previewRouting.reset();
    applyOutcome.clear();
    previewFeeds = room_ui::playbackFeeds (audioEngine);
    previewPool.removeAllJobs (true, 0);
    const auto route = audioEngine.getRoutingState();
    previewPool.addJob (new SystemDesignJob (juce::Component::SafePointer<FilterDesignComponent> (this),
        previewGeneration, generation, snapshot, route, workspace->withUserGains (route), recommend, delaySearchSlider.getValue(), previewFeeds, wornBank (*topology)), true);
    setStatus (recommend ? juce::String::fromUTF8 ("크로스오버 후보와 지연을 비교하는 중입니다.") : juce::String::fromUTF8 ("전체 출력 필터와 지연을 계산하는 중입니다."));
}
void FilterDesignComponent::suggestTechnicalSetup() { launchSystemDesign (true); }

void FilterDesignComponent::handleSystemDesignResult (std::uint64_t generation, std::uint64_t revision,
    measurements::RoomCorrectionWorkspace::Snapshot result, RoutingState route,
    measurements::RoomCorrectionSystemAlignment alignment, juce::String error)
{
    if (workspace == nullptr || generation != previewGeneration->load() || revision != workspace->revision()) return;
    activePreviewGeneration = 0; activeRecommendationGeneration = 0;
    if (! sameCorrectionPlant (route, audioEngine.getRoutingState()) || previewFeeds != room_ui::playbackFeeds (audioEngine))
    { setStatus (juce::String::fromUTF8("설계 중 출력 보정 EQ 또는 채널 배분이 변경되었습니다. 미리 보기를 다시 생성하세요.")); return; }
    if (error.isNotEmpty()) { setStatus (error); return; }
    workspace->dismissTechnicalSuggestion();
    if (! workspace->setTargetCurve (result.targetCurve, error)) { setStatus (error); return; }
    for (const auto& entry : result.designs)
        if (entry.included) workspace->setDesignSettings (entry.stableId, entry.settings);
    for (auto& entry : result.designs)
        if (entry.included && entry.preview) workspace->setDesignPreview (entry.stableId, std::move (*entry.preview));
    previewRouting = std::move (route); systemAlignment = std::move (alignment); systemAlignmentRevision = workspace->revision();
    observedWorkspaceRevision = workspace->revision(); hasObservedWorkspaceRevision = true;
    refreshFromWorkspace();
    if (systemAlignment.valid) setStatus (statusLabel.getText() + "\n" + systemAlignment.warning);
}

FilterDesignComponent::FilterDesignComponent (AppStateStore& stateStore,
                                               std::shared_ptr<measurements::RoomCorrectionWorkspace> workspaceToUse,
                                               Callbacks callbacksToUse,
                                               RoutingComponent& routingToUse,
                                               AudioEngine& audioEngineToUse)
    : appStateStore (stateStore), workspace (std::move (workspaceToUse)), callbacks (std::move (callbacksToUse)),
      routing (routingToUse), audioEngine (audioEngineToUse),
      hardwareOutputStrip (routingToUse, audioEngineToUse),
      stableConditioningCache (std::make_shared<StableConditioningCache> ())
{
    delaySearchSlider.setRange (5.0, 100.0, 1.0);
    delaySearchSlider.setValue (30.0, juce::dontSendNotification);
    delaySearchSlider.onValueChange = [this]
    {
        ++*previewGeneration;
        systemAlignment = {};
        previewRouting.reset();
        workspace->clearDesignPreviews();
        scheduleTechnicalPreview();
    };
    jassert (workspace != nullptr);
    workspace->addChangeListener (this);
    for (auto* component : std::initializer_list<juce::Component*> {
                             &responseLabel, &responseSelector, &includeToggle, &delaySearchLabel, &delaySearchSlider,
                             &restrictedRoleApprovalToggle,
                             &firLengthLabel, &firLengthSelector, &suggestButton,
                             &correctionRangeLabel, &correctionLowSlider, &correctionHighSlider, &limitsLabel,
                             &maximumBoostSlider, &crossoverLabel, &crossoverSelector,
                             &crossoverFrequencySlider, &crossoverOrderSelector, &generatePreviewButton,
                             &applyButton, &exportFirButton, &conditioningLabel, &conditioningStatusLabel, &upgradeLegacyButton,
                             &targetLevelLabel, &targetLevelSlider, &targetTiltLabel, &targetTiltSlider,
                             &bassShelfToggle, &bassShelfCornerSlider, &bassShelfGainSlider,
                             &manualPointLabel, &manualPointSelector, &manualPointFrequencySlider,
                             &manualPointDbSlider, &addManualPointButton, &updateManualPointButton,
                             &deleteManualPointButton, &placeManualPointsToggle, &statusLabel, &plot, &hardwareOutputStrip })
        addAndMakeVisible (*component);

    crossoverSelector.addItem (juce::String::fromUTF8("끔"), 1); crossoverSelector.addItem (juce::String::fromUTF8("저역통과"), 2); crossoverSelector.addItem (juce::String::fromUTF8("고역통과"), 3);
    crossoverOrderSelector.addItem (juce::String::fromUTF8("2차"), 2); crossoverOrderSelector.addItem (juce::String::fromUTF8("4차"), 4);
    crossoverOrderSelector.addItem (juce::String::fromUTF8("6차"), 6);
    crossoverOrderSelector.addItem (juce::String::fromUTF8("8차"), 8);
    for (const auto length : { 4096 })
        firLengthSelector.addItem (juce::String (length) + juce::String::fromUTF8 ("탭"), length);
    firLengthSelector.setEnabled (false);
    firLengthLabel.setText ("48 kHz FIR", juce::dontSendNotification);
    suggestButton.setComponentID ("correction-suggest");
    suggestButton.onClick = [this] { suggestTechnicalSetup(); };
    suggestButton.setTooltip (juce::String::fromUTF8("측정 응답으로 공통 기준 레벨·크로스오버·하한을 제안합니다. 이 작업공간의 기존 목표 설정을 대체하며 적용 전까지 현재 필터는 유지됩니다."));
    setFrequencyRange (correctionLowSlider, 10.0, 2000.0, 1.0); setFrequencyRange (correctionHighSlider, 20.0, 24000.0, 1.0);
    maximumBoostSlider.setRange (0.0, 18.0, 0.5);
    setFrequencyRange (crossoverFrequencySlider, 20.0, 1000.0, 1.0);
    targetLevelSlider.setRange (-60.0, 30.0, 0.1);
    targetTiltSlider.setRange (measurements::TargetCurveModel::tiltMinimumDbPerOctave,
                               measurements::TargetCurveModel::tiltMaximumDbPerOctave, 0.1);
    setFrequencyRange (bassShelfCornerSlider, measurements::TargetCurveModel::shelfMinimumHz,
                                   measurements::TargetCurveModel::shelfMaximumHz, 1.0);
    bassShelfGainSlider.setRange (measurements::TargetCurveModel::shelfMinimumGainDb,
                                 measurements::TargetCurveModel::shelfMaximumGainDb, 0.1);
    setFrequencyRange (manualPointFrequencySlider, 10.0, 24000.0, 1.0);
    manualPointDbSlider.setRange (-24.0, 24.0, 0.1);
    for (auto* slider : { &correctionLowSlider, &correctionHighSlider,
                          &maximumBoostSlider, &crossoverFrequencySlider })
        slider->setTextValueSuffix (" Hz");
    maximumBoostSlider.setTextValueSuffix (" dB");
    targetLevelSlider.setTextValueSuffix (" dB"); targetTiltSlider.setTextValueSuffix (" dB/oct");
    bassShelfCornerSlider.setTextValueSuffix (" Hz"); bassShelfGainSlider.setTextValueSuffix (" dB");
    manualPointFrequencySlider.setTextValueSuffix (" Hz"); manualPointDbSlider.setTextValueSuffix (" dB");
    for (auto* button : { &generatePreviewButton, &applyButton, &addManualPointButton,
                          &updateManualPointButton, &deleteManualPointButton, &upgradeLegacyButton, &exportFirButton, &suggestButton }) ui::styleSecondaryButton (*button);
    ui::stylePrimaryButton (generatePreviewButton);
    ui::stylePrimaryButton (applyButton);
    ui::styleDangerButton (deleteManualPointButton);
    statusLabel.setJustificationType (juce::Justification::centredLeft);
    statusLabel.setMinimumHorizontalScale (0.75f);
    conditioningStatusLabel.setJustificationType (juce::Justification::centredLeft);
    conditioningStatusLabel.setMinimumHorizontalScale (0.65f);
    hardwareOutputStrip.setComponentID("correction.individualOutputs");
    hardwareOutputStrip.onOutputSelected = [this] (int outputIndex) { selectResponseForOutput (outputIndex); };
    hardwareOutputStrip.onPreferredHeightChanged = [this]
    {
        if (preferredContentSizeChangedCallback) preferredContentSizeChangedCallback();
    };

    responseSelector.onChange = [this]
    {
        selectedManualOutputIndex=-1;
        plot.requestPreserveViewForNextDataChange();
        const auto index = responseSelector.getSelectedId() - 1;
        if (juce::isPositiveAndBelow (index, (int) responseIds.size()))
            selectedStableId = responseIds[(size_t) index];
        if (workspace != nullptr)
        {
            const auto snapshot = workspace->snapshot();
            syncControlsFromSelectedEntry(); syncSelectedOutputHighlight (snapshot);
            refreshPlot (snapshot);
        }
    };
    includeToggle.onClick = [this]
    {
        if (workspace != nullptr) workspace->setDesignIncluded (selectedStableId, includeToggle.getToggleState());
    };
    restrictedRoleApprovalToggle.onClick = [this]
    {
        if (workspace != nullptr)
            workspace->setRestrictedRoleAuthorised (
                selectedStableId, restrictedRoleApprovalToggle.getToggleState());
    };
    const auto commit = [this] { if (! synchronisingControls) commitSelectedSettings(); };
    firLengthSelector.onChange = commit; correctionLowSlider.onValueChange = commit; correctionHighSlider.onValueChange = commit;
    maximumBoostSlider.onValueChange = commit; crossoverFrequencySlider.onValueChange = commit;
    crossoverSelector.onChange = commit; crossoverOrderSelector.onChange = commit;
    const auto commitTarget = [this] { if (! synchronisingControls) commitTargetCurve(); };
    targetLevelSlider.onValueChange = commitTarget; targetTiltSlider.onValueChange = commitTarget;
    bassShelfToggle.onClick = commitTarget; bassShelfCornerSlider.onValueChange = commitTarget;
    bassShelfGainSlider.onValueChange = commitTarget;
    manualPointSelector.onChange = [this] { if (! synchronisingControls) selectManualPoint(); };
    placeManualPointsToggle.setComponentID ("correction-place-target-points");
    plot.setComponentID ("correction-target-plot");
    placeManualPointsToggle.setTooltip (juce::String::fromUTF8("그래프를 클릭해 목표점을 놓으세요. 기존 점을 끌고 놓으면 목표가 바뀝니다. Shift를 누르고 끌면 화면을 이동합니다."));
    placeManualPointsToggle.onClick = [this]
    {
        if (placeManualPointsToggle.getToggleState())
        {
            plot.setMagnitudePointCreationCallback ([this] (double frequency, double level)
            {
                addManualPointFromPlot (frequency, level);
            });
            setStatus (juce::String::fromUTF8 ("클릭해 목표점을 배치하고 끌어서 수정하세요. Shift를 누르고 끌면 화면이 이동합니다."));
        }
        else
        {
            plot.setMagnitudePointCreationCallback ({});
            setStatus (juce::String::fromUTF8 ("목표점 배치를 껐습니다. 기존 점은 끌어서 수정할 수 있습니다."));
        }
    };
    // Local analytic feedback while dragging; mutation and FIR work on release.
    plot.setMagnitudeHandleCommitOnRelease (true);
    plot.setMagnitudeHandlePreviewCallback ([this] (const auto& id, double hz, std::optional<double> db)
    { previewPlotEdit (id, hz, db); });
    for (auto* control : std::initializer_list<juce::Component*> {
             &targetTiltLabel, &targetTiltSlider, &bassShelfToggle, &bassShelfCornerSlider,
             &bassShelfGainSlider, &manualPointLabel, &manualPointSelector,
             &manualPointFrequencySlider, &manualPointDbSlider, &addManualPointButton,
             &updateManualPointButton, &deleteManualPointButton, &placeManualPointsToggle })
        control->setVisible (false);
    addManualPointButton.onClick = [this] { addManualPoint(); };
    updateManualPointButton.onClick = [this] { updateManualPoint(); };
    deleteManualPointButton.onClick = [this] { deleteManualPoint(); };
    upgradeLegacyButton.onClick = [this] { upgradeSelectedEntryToStable(); };
    generatePreviewButton.onClick = [this] { startPreview(); };
    applyButton.onClick = [this] { applyPreviews(); };
    exportFirButton.setComponentID ("correction-export-fir");
    exportFirButton.onClick = [this] { exportSelectedFir(); };
    plot.setMode (measurement_ui::MeasurementResultPlotComponent::Mode::magnitude);
    plot.setMagnitudeSmoothing (appStateStore.loadRoomCorrectionDisplaySmoothing());
    plot.setMagnitudeSmoothingSelectorVisible (true);
    plot.onMagnitudeSmoothingChanged = [this] (auto mode)
    { appStateStore.deferRoomCorrectionDisplaySmoothing (mode); };
    auto plotPresentation = plot.getPresentationOptions();
    plotPresentation.dimUnselectedSeries = true;
    plot.setPresentationOptions (plotPresentation);
    ui::applyThemeRecursively (*this);
    refreshFromWorkspace();
}

FilterDesignComponent::~FilterDesignComponent()
{
    stopTimer();
    cancelPendingUpdate();
    if (workspace != nullptr) workspace->removeChangeListener (this);
    ++*previewGeneration;
    previewPool.removeAllJobs (true, 1000);
}

int FilterDesignComponent::getPreferredContentHeight (int width) const noexcept
{
    return headerHeight + hardwareOutputStrip.getPreferredContentHeight (juce::jmax (1, width - 48))
         + 14 + plotHeight + 24;
}

void FilterDesignComponent::paint (juce::Graphics& g)
{
    g.fillAll (ui::bodyColour());
    g.setColour (ui::textColour()); g.setFont (juce::FontOptions (30.0f, juce::Font::bold));
    xtc::ui::drawText (g, juce::String::fromUTF8("측정 응답별 보정 설계"), 24, 16, getWidth() - 48, 34, juce::Justification::left);
    g.setFont (juce::FontOptions (16.0f));
    xtc::ui::drawText (g, juce::String::fromUTF8("대상 출력을 선택한 뒤 측정 응답과 목표 곡선을 비교하고 룸 보정 필터를 설계하세요."),
                26, 51, getWidth() - 52, 22, juce::Justification::left);
    const auto panel = juce::Rectangle<int> (plot.getRight() + 12, plot.getY(),
                                            getWidth() - 24 - plot.getRight() - 12, plot.getHeight());
    ui::paintCard (g, panel);
}

void FilterDesignComponent::resized()
{
    auto body = getLocalBounds().reduced (24).withTop (headerHeight);
    hardwareOutputStrip.setBounds (body.removeFromTop (hardwareOutputStrip.getPreferredContentHeight (body.getWidth())));
    body.removeFromTop (14);
    auto editor = body.removeFromTop (plotHeight);
    auto controls = editor.removeFromRight (juce::jmin (settingsWidth, editor.getWidth() / 2)).reduced (12);
    editor.removeFromRight (12);
    plot.setBounds (editor);

    const auto labelled = [&controls] (juce::Label& label, juce::Component& component)
    {
        label.setBounds (controls.removeFromTop (18));
        component.setBounds (controls.removeFromTop (28));
        controls.removeFromTop (6);
    };
    const auto paired = [&controls] (juce::Label& label, juce::Component& first, juce::Component& second)
    {
        label.setBounds (controls.removeFromTop (18));
        auto row = controls.removeFromTop (28);
        first.setBounds (row.removeFromLeft ((row.getWidth() - 8) / 2));
        row.removeFromLeft (8);
        second.setBounds (row);
        controls.removeFromTop (6);
    };
    labelled (responseLabel, responseSelector);
    includeToggle.setBounds (controls.removeFromTop (24));
    if (restrictedRoleApprovalToggle.isVisible())
        restrictedRoleApprovalToggle.setBounds (controls.removeFromTop (24));
    controls.removeFromTop (6);
    auto actions = controls.removeFromTop (30);
    generatePreviewButton.setBounds (actions.removeFromLeft ((actions.getWidth() - 8) / 2));
    actions.removeFromLeft (8);
    applyButton.setBounds (actions);
    controls.removeFromTop (8);
    paired (firLengthLabel, firLengthSelector, suggestButton);
    paired (correctionRangeLabel, correctionLowSlider, correctionHighSlider);
    labelled (limitsLabel, maximumBoostSlider);
    labelled (delaySearchLabel, delaySearchSlider);
    paired (crossoverLabel, crossoverSelector, crossoverFrequencySlider);
    crossoverOrderSelector.setBounds (controls.removeFromTop (28));
    controls.removeFromTop (6);
    labelled (targetLevelLabel, targetLevelSlider);
    conditioningLabel.setBounds (controls.removeFromTop (18));
    conditioningStatusLabel.setBounds (controls.removeFromTop (40));
    if (upgradeLegacyButton.isVisible())
        upgradeLegacyButton.setBounds (controls.removeFromTop (28));
    controls.removeFromTop (6);
    exportFirButton.setBounds (controls.removeFromTop (28));
    controls.removeFromTop (8);
    statusLabel.setBounds (controls);
}

void FilterDesignComponent::setPreferredContentSizeChangedCallback (std::function<void()> callback)
{
    preferredContentSizeChangedCallback = std::move (callback);
}

void FilterDesignComponent::visibilityChanged()
{
    if (isShowing())
        activatePage();
}

void FilterDesignComponent::activatePage()
{
    // Ancestor tab visibility does not necessarily deliver visibilityChanged.
    // Only inspect cheap revision counters here; consume changes once asynchronously.
    if (workspace != nullptr
        && (! hasObservedPlotRevision || observedPlotRevision != workspace->plotRevision()))
        workspacePlotRefreshPending = true;
    workspaceUiRefreshPending = true;
    triggerAsyncUpdate();
}

void FilterDesignComponent::changeListenerCallback (juce::ChangeBroadcaster*)
{
    feedback.refresh();
    if (workspace == nullptr)
        return;

    observeWorkspaceRevision (workspace->revision());
    if (! hasObservedPlotRevision
        || observedPlotRevision != workspace->plotRevision())
        workspacePlotRefreshPending = true;
    workspaceUiRefreshPending = true;
    if (isShowing())
        triggerAsyncUpdate();
}

void FilterDesignComponent::handleAsyncUpdate()
{
    if (! isShowing() || ! workspaceUiRefreshPending)
        return;

    workspaceUiRefreshPending = false;
    plot.setMagnitudeSmoothing (appStateStore.loadRoomCorrectionDisplaySmoothing());
    const auto refreshPlotInput = workspacePlotRefreshPending;
    workspacePlotRefreshPending = false;
    if (refreshPlotInput)
        refreshFromWorkspace();
    else
        refreshMetadataFromWorkspace();
}

void FilterDesignComponent::observeWorkspaceRevision (
    std::uint64_t revision)
{
    if (hasObservedWorkspaceRevision
        && observedWorkspaceRevision != revision)
    {
        ++*previewGeneration;
        previewPool.removeAllJobs (true, 0);
    }
    observedWorkspaceRevision = revision;
    hasObservedWorkspaceRevision = true;
}

void FilterDesignComponent::refreshFromWorkspace()
{
    if (workspace == nullptr) return;
    const auto snapshot = workspace->snapshot();
    observeWorkspaceRevision (snapshot.revision);
    responseSelector.clear (juce::dontSendNotification);
    responseIds.clear();
    for (const auto& entry : snapshot.designs)
    {
        const auto* path = snapshot.measurements.findPath (entry.key);
        responseIds.push_back (entry.stableId);
        responseSelector.addItem (path != nullptr ? correctionResponseLabel (*path) : entry.stableId,
                                  responseSelector.getNumItems() + 1);
    }
    if (selectedStableId.isEmpty() && selectedManualOutputIndex<0 && ! snapshot.designs.empty())
    {
        const auto included = std::find_if (snapshot.designs.begin(), snapshot.designs.end(), [] (const auto& entry) { return entry.included; });
        selectedStableId = (included != snapshot.designs.end() ? *included : snapshot.designs.front()).stableId;
    }
    if (workspace->findDesign (selectedStableId) == nullptr) selectedStableId = selectedManualOutputIndex>=0||snapshot.designs.empty() ? juce::String() : snapshot.designs.front().stableId;
    const auto selected = std::find (responseIds.begin(), responseIds.end(), selectedStableId);
    responseSelector.setSelectedId (selected != responseIds.end() ? (int) std::distance (responseIds.begin(), selected) + 1 : 0,
                                    juce::dontSendNotification);
    syncControlsFromSelectedEntry(); syncSelectedOutputHighlight (snapshot); syncTargetControls(); refreshPlot (snapshot);
    bool comparable = false;
    if (isShowing() && workspace->needsTechnicalSuggestion())
        room_ui::review (*workspace, false, &comparable);
    if (comparable
        && (activeRecommendationGeneration == 0 || activeRecommendationGeneration != previewGeneration->load()))
        suggestTechnicalSetup();
}

void FilterDesignComponent::refreshMetadataFromWorkspace()
{
    if (workspace == nullptr)
        return;

    syncControlsFromSelectedEntry();
    syncSelectedOutputHighlight (
        workspace->measurementResults(), workspace->designEntriesForUi(),
        workspace->hasInitialisedTargetCurve());
}

void FilterDesignComponent::syncControlsFromSelectedEntry()
{
    const juce::ScopedValueSetter<bool> syncing (synchronisingControls, true);
    const auto* entry = workspace != nullptr ? workspace->findDesign (selectedStableId) : nullptr;
    includeToggle.setEnabled (entry != nullptr);
    suggestButton.setEnabled (entry != nullptr);
    delaySearchSlider.setEnabled (entry && std::any_of (workspace->designEntriesForUi().begin(), workspace->designEntriesForUi().end(),
        [this] (const auto& d) { const auto* p = workspace->measurementResults().findPath (d.key);
            return d.included && p && p->outputRole == OutputRole::lfe && p->captureCondition != "headphones-worn"; }));
    if (entry == nullptr)
    {
        includeToggle.setToggleState (false, juce::dontSendNotification);
        for (auto* control : std::initializer_list<juce::Component*> {
            &correctionLowSlider, &correctionHighSlider, &maximumBoostSlider,
            &crossoverSelector, &crossoverFrequencySlider, &crossoverOrderSelector, &targetLevelSlider })
            control->setEnabled (false);
        setFrequencyRange (correctionLowSlider, 10, 2000, 1);
        setFrequencyRange (correctionHighSlider, 20, 21600, 1);
        correctionLowSlider.setValue (20, juce::dontSendNotification);
        correctionHighSlider.setValue (200, juce::dontSendNotification);
        maximumBoostSlider.setValue (3, juce::dontSendNotification);
        crossoverFrequencySlider.setValue (80, juce::dontSendNotification);
        crossoverOrderSelector.setSelectedId (4, juce::dontSendNotification);
        crossoverSelector.setSelectedId (1, juce::dontSendNotification);
        firLengthSelector.setSelectedId (4096, juce::dontSendNotification);
        restrictedRoleApprovalToggle.setVisible (false);
        upgradeLegacyButton.setVisible (false);
        conditioningStatusLabel.setText ({}, juce::dontSendNotification);
        return;
    }
    const auto& s = entry->settings; includeToggle.setToggleState (entry->included, juce::dontSendNotification);
    restrictedRoleApprovalToggle.setToggleState (
        entry->restrictedRoleAuthorised, juce::dontSendNotification);
    auto restricted = false;
    if (const auto* path = workspace->measurementResults().findPath (entry->key))
        restricted = measurements::isRestrictedRoomCorrectionRole (path->outputRole);
    restrictedRoleApprovalToggle.setVisible (restricted);
    restrictedRoleApprovalToggle.setEnabled (restricted);
    auto firLengthAvailable = false;
    for (auto index = 0; index < firLengthSelector.getNumItems(); ++index)
        firLengthAvailable = firLengthAvailable
                          || firLengthSelector.getItemId (index) == s.firLength;
    if (! firLengthAvailable && s.firLength > 0)
        firLengthSelector.addItem (
            juce::String (s.firLength) + juce::String::fromUTF8 ("탭 (프로젝트)"), s.firLength);
    firLengthSelector.setSelectedId (s.firLength, juce::dontSendNotification);
    refreshCorrectionCurtainBounds();
    correctionLowSlider.setValue (s.correctionLowHz, juce::dontSendNotification);
    correctionHighSlider.setValue (s.correctionHighHz, juce::dontSendNotification);
    maximumBoostSlider.setValue (s.maximumBoostDb, juce::dontSendNotification);
    crossoverSelector.setSelectedId ((int) s.crossoverType + 1, juce::dontSendNotification); crossoverFrequencySlider.setValue (s.crossoverFrequencyHz, juce::dontSendNotification);
    crossoverOrderSelector.setSelectedId (s.linkwitzRileyOrder, juce::dontSendNotification);
    const auto legacy = ! s.technicalTarget;
    upgradeLegacyButton.setButtonText (juce::String::fromUTF8 ("공통 목표로 전환"));
    const auto legacyVisibilityChanged = upgradeLegacyButton.isVisible() != legacy;
    upgradeLegacyButton.setVisible (legacy);
    conditioningStatusLabel.setText (
        s.conditioningMode == measurements::CorrectionConditioningMode::referenceAligned
            ? juce::String::fromUTF8 ("전체 응답 · 공통 타이밍 기준 · 직접음 시점 미확인 · 증폭 제한")
            : s.technicalTarget
            ? juce::String::fromUTF8 ("최소 위상 · 응답 평활화 · 증폭 제한 · 4096탭")
            : legacy
            ? juce::String::fromUTF8 ("기존 설계 호환 · ") + smoothingModeLabel (s.smoothingMode)
                  + ", -" + juce::String (s.maximumCutDb, 1) + juce::String::fromUTF8 (" dB 감쇠 한도")
            : "Stable: FDW + adaptive smoothing + null protection, -"
                  + juce::String (s.maximumCutDb, 1) + " dB safety floor",
        juce::dontSendNotification);
    for (auto* control : std::initializer_list<juce::Component*> {
             &correctionLowSlider, &correctionHighSlider, &maximumBoostSlider,
             &crossoverSelector, &crossoverFrequencySlider, &crossoverOrderSelector, &targetLevelSlider })
        control->setEnabled (! legacy);
    if (legacyVisibilityChanged)
        resized();
}

void FilterDesignComponent::refreshCorrectionCurtainBounds()
{
    const auto* entry = workspace != nullptr ? workspace->findDesign (selectedStableId) : nullptr;
    const auto* path = entry != nullptr ? workspace->measurementResults().findPath (entry->key) : nullptr;
    if (path == nullptr || path->sampleRate <= 0.0)
        return;

    const auto fftSize = nextPowerOfTwo (std::max ({ 4096, entry->settings.firLength * 4,
                                                      (int) path->impulseSamples.size() * 2 }));
    const auto binWidthHz = path->sampleRate / (double) fftSize;
    const auto highMaximumHz = path->sampleRate * 0.45;
    if (! std::isfinite (binWidthHz) || binWidthHz <= 0.0
        || ! std::isfinite (highMaximumHz) || highMaximumHz <= 20.0)
        return;
    const auto storedHighHz = juce::jlimit (
        20.0, highMaximumHz, entry->settings.correctionHighHz);
    const auto lowMaximumHz = std::max (10.0, storedHighHz - binWidthHz);
    const auto storedLowHz = juce::jlimit (
        10.0, lowMaximumHz, entry->settings.correctionLowHz);
    const auto highMinimumHz = std::max (20.0, storedLowHz + binWidthHz);
    setFrequencyRange (correctionLowSlider, 10.0, lowMaximumHz, 1.0);
    setFrequencyRange (correctionHighSlider, std::ceil (highMinimumHz), highMaximumHz, 1.0);
    setFrequencyRange (manualPointFrequencySlider, 10.0, path->sampleRate * 0.5, 1.0);
}

void FilterDesignComponent::syncTargetControls()
{
    if (workspace == nullptr)
        return;
    const juce::ScopedValueSetter<bool> syncing (synchronisingControls, true);
    const auto& target = workspace->sharedTargetCurve();
    targetLevelLabel.setText (juce::String::fromUTF8("목표 레벨"), juce::dontSendNotification);
    targetLevelSlider.setTextValueSuffix (" dB");
    targetLevelSlider.setRange (
        std::min (-60.0, target.targetLevelDb),
        std::max (30.0, target.targetLevelDb),
        0.1);
    targetLevelSlider.setValue (target.targetLevelDb, juce::dontSendNotification);
    targetTiltSlider.setValue (target.tiltDbPerOctave, juce::dontSendNotification);
    bassShelfToggle.setToggleState (target.bassShelf.enabled, juce::dontSendNotification);
    bassShelfCornerSlider.setValue (target.bassShelf.cornerHz, juce::dontSendNotification);
    bassShelfGainSlider.setValue (target.bassShelf.gainDb, juce::dontSendNotification);
    refreshManualPointSelector();
}

void FilterDesignComponent::refreshManualPointSelector()
{
    if (workspace == nullptr)
        return;
    const auto& points = workspace->sharedTargetCurve().manualOffsets;
    const auto selectedId = manualPointSelector.getSelectedId();
    manualPointSelector.clear (juce::dontSendNotification);
    for (size_t index = 0; index < points.size(); ++index)
        manualPointSelector.addItem (juce::String (points[index].frequencyHz, 1) + " Hz / "
                                     + juce::String (points[index].offsetDb, 1) + " dB", (int) index + 1);
    manualPointSelector.setSelectedId (juce::jlimit (0, (int) points.size(), selectedId), juce::dontSendNotification);
    const auto hasSelection = manualPointSelector.getSelectedId() > 0;
    updateManualPointButton.setEnabled (hasSelection);
    deleteManualPointButton.setEnabled (hasSelection);
    if (hasSelection)
        selectManualPoint();
    else
        manualPointDbSlider.setRange (-24.0, 24.0, 0.1);
}

void FilterDesignComponent::selectManualPoint()
{
    if (workspace == nullptr)
        return;
    const auto index = manualPointSelector.getSelectedId() - 1;
    const auto& points = workspace->sharedTargetCurve().manualOffsets;
    if (! juce::isPositiveAndBelow (index, (int) points.size()))
        return;
    const juce::ScopedValueSetter<bool> syncing (synchronisingControls, true);
    const auto& point = points[(size_t) index];
    setFrequencyRange (manualPointFrequencySlider, 10.0,
        std::max (manualPointFrequencySlider.getMaximum(), point.frequencyHz),
        1.0);
    manualPointDbSlider.setRange (
        std::min (-24.0, point.offsetDb),
        std::max (24.0, point.offsetDb),
        0.1);
    manualPointFrequencySlider.setValue (point.frequencyHz, juce::dontSendNotification);
    manualPointDbSlider.setValue (point.offsetDb, juce::dontSendNotification);
}

void FilterDesignComponent::selectManualPointMatching (
    double frequencyHz,
    double offsetDb)
{
    if (workspace == nullptr)
        return;
    const auto& points = workspace->sharedTargetCurve().manualOffsets;
    const auto selected = std::find_if (
        points.begin(), points.end(),
        [frequencyHz, offsetDb] (const auto& point)
        {
            return std::abs (point.frequencyHz - frequencyHz) < 0.5
                && std::abs (point.offsetDb - offsetDb) < 0.05;
        });
    manualPointSelector.setSelectedId (
        selected != points.end()
            ? (int) std::distance (points.begin(), selected) + 1
            : 0,
        juce::dontSendNotification);
    selectManualPoint();
}

void FilterDesignComponent::commitTargetCurve()
{
    if (workspace == nullptr || synchronisingControls) return;
    const auto* entry = workspace->findDesign (selectedStableId);
    if (entry == nullptr || ! entry->settings.technicalTarget) return;
    auto target = measurements::TargetCurveModel::makeFlat();
    target.targetLevelDb = targetLevelSlider.getValue();
    juce::String error;
    if (! workspace->setTargetCurve (target, error)) { setStatus (error); return; }
    workspace->dismissTechnicalSuggestion();
    scheduleTechnicalPreview();
}

void FilterDesignComponent::addManualPoint()
{
    if (workspace == nullptr)
        return;
    const auto frequencyHz = manualPointFrequencySlider.getValue();
    const auto offsetDb = manualPointDbSlider.getValue();
    auto target = workspace->sharedTargetCurve();
    target.manualOffsets.push_back ({ frequencyHz, offsetDb });
    juce::String error;
    if (! workspace->setTargetCurve (std::move (target), error))
        setStatus (juce::String::fromUTF8 ("수동 목표점 · ") + error);
    else
    {
        ++*previewGeneration;
        refreshManualPointSelector();
        selectManualPointMatching (frequencyHz, offsetDb);
        setStatus (juce::String::fromUTF8("목표 변경됨. 미리 보기를 생성하여 보정을 검토하세요."));
    }
}

void FilterDesignComponent::addManualPointFromPlot (double frequencyHz, double valueDb)
{
    const auto* entry = workspace != nullptr ? workspace->findDesign (selectedStableId) : nullptr;
    const auto* path = entry != nullptr ? workspace->measurementResults().findPath (entry->key) : nullptr;
    if (path == nullptr || path->sampleRate <= 0.0
        || ! std::isfinite (frequencyHz) || ! std::isfinite (valueDb))
        return;

    const auto fftSize = nextPowerOfTwo (std::max ({ 4096, entry->settings.firLength * 4,
                                                   (int) path->impulseSamples.size() * 2 }));
    const auto spacing = path->sampleRate / (double) fftSize;
    const auto minimum = std::max (10.0, entry->settings.correctionLowHz + spacing);
    const auto maximum = std::min (path->sampleRate * 0.45, entry->settings.correctionHighHz - spacing);
    if (maximum <= minimum)
        return;
    frequencyHz = juce::jlimit (minimum, maximum, frequencyHz);
    auto target = workspace->sharedTargetCurve();
    const auto nearby = std::find_if (target.manualOffsets.begin(), target.manualOffsets.end(),
                                     [frequencyHz, spacing] (const auto& point)
                                     { return std::abs (point.frequencyHz - frequencyHz) < spacing; });
    if (nearby != target.manualOffsets.end())
    {
        // A near-identical click edits the existing point instead of adding duplicates.
        handlePlotEdit ("target-point-" + juce::String ((int) std::distance (target.manualOffsets.begin(), nearby)),
                        nearby->frequencyHz, valueDb);
        return;
    }
    auto base = target;
    base.manualOffsets.clear();
    const auto baseDb = base.evaluateDb (frequencyHz, path->sampleRate,
                                         entry->settings.correctionLowHz, entry->settings.correctionHighHz);
    if (! std::isfinite (baseDb))
        return;
    const auto offsetDb = juce::jlimit (-24.0, 24.0, valueDb - baseDb);
    target.manualOffsets.push_back ({ frequencyHz, offsetDb });
    juce::String error;
    if (! workspace->setTargetCurve (std::move (target), error))
    {
        setStatus (juce::String::fromUTF8 ("목표점 · ") + error);
        return;
    }
    ++*previewGeneration;
    refreshManualPointSelector();
    selectManualPointMatching (frequencyHz, offsetDb);
    setStatus (juce::String::fromUTF8("목표점 배치됨. 미리 보기를 생성하여 보정을 검토하세요."));
    workspacePlotRefreshPending = true;
    activatePage();
}

void FilterDesignComponent::updateManualPoint()
{
    if (workspace == nullptr)
        return;
    const auto index = manualPointSelector.getSelectedId() - 1;
    auto target = workspace->sharedTargetCurve();
    if (! juce::isPositiveAndBelow (index, (int) target.manualOffsets.size()))
        return;
    const auto frequencyHz = manualPointFrequencySlider.getValue();
    const auto offsetDb = manualPointDbSlider.getValue();
    target.manualOffsets[(size_t) index] = { frequencyHz, offsetDb };
    juce::String error;
    if (! workspace->setTargetCurve (std::move (target), error))
        setStatus (juce::String::fromUTF8 ("수동 목표점 · ") + error);
    else
    {
        ++*previewGeneration;
        refreshManualPointSelector();
        selectManualPointMatching (frequencyHz, offsetDb);
        setStatus (juce::String::fromUTF8("목표 변경됨. 미리 보기를 생성하여 보정을 검토하세요."));
    }
}

void FilterDesignComponent::deleteManualPoint()
{
    if (workspace == nullptr)
        return;
    const auto index = manualPointSelector.getSelectedId() - 1;
    auto target = workspace->sharedTargetCurve();
    if (! juce::isPositiveAndBelow (index, (int) target.manualOffsets.size()))
        return;
    target.manualOffsets.erase (target.manualOffsets.begin() + index);
    juce::String error;
    if (! workspace->setTargetCurve (std::move (target), error))
        setStatus (juce::String::fromUTF8 ("수동 목표점 · ") + error);
    else
    {
        ++*previewGeneration;
        refreshManualPointSelector();
        const auto pointCount =
            (int) workspace->sharedTargetCurve().manualOffsets.size();
        manualPointSelector.setSelectedId (
            pointCount > 0 ? juce::jmin (index, pointCount - 1) + 1 : 0,
            juce::dontSendNotification);
        selectManualPoint();
        setStatus (juce::String::fromUTF8("목표 변경됨. 미리 보기를 생성하여 보정을 검토하세요."));
    }
}

void FilterDesignComponent::previewPlotEdit (const juce::String& id, double frequencyHz,
                                             std::optional<double> valueDb)
{
    if (! workspace || selectedStableId.isEmpty()) return;
    const auto* entry = workspace->findDesign (selectedStableId);
    const auto* path = entry ? workspace->measurementResults().findPath (entry->key) : nullptr;
    if (! entry || ! path || ! entry->settings.technicalTarget || path->sampleRate <= 0) return;
    auto settings = entry->settings;
    auto curve = workspace->sharedTargetCurve();
    if (id == "technical-level" && valueDb) curve.targetLevelDb = juce::jlimit (-120.0, 30.0, *valueDb);
    else if (id == "technical-crossover") settings.crossoverFrequencyHz = juce::jlimit (20.0, 1000.0, frequencyHz);
    else if (id == "curtain-low") settings.correctionLowHz = juce::jlimit (10.0, settings.correctionHighHz - 1, frequencyHz);
    else if (id == "curtain-high") settings.correctionHighHz = juce::jlimit (settings.correctionLowHz + 1, path->sampleRate * 0.45, frequencyHz);
    else if (id == "technical-order" && valueDb)
    {
        auto error = std::numeric_limits<double>::infinity();
        for (const auto candidate : { 2, 4, 6, 8 })
        {
            const auto distance = std::abs (*valueDb - measurements::technicalCorrectionTargetDb (frequencyHz,
                curve.targetLevelDb, settings.crossoverType, settings.crossoverFrequencyHz, candidate, path->sampleRate));
            if (distance < error) { error = distance; settings.linkwitzRileyOrder = candidate; }
        }
    }
    else return;
    for (const auto type : { measurements::CrossoverType::off, measurements::CrossoverType::lowPass, measurements::CrossoverType::highPass })
    {
        if ((type == measurements::CrossoverType::off) != (settings.crossoverType == measurements::CrossoverType::off)) continue;
        MagnitudePreviewSeries values;
        values.frequenciesHz.reserve (256); values.rawValuesDb.reserve (256);
        for (int i = 0; i < 256; ++i)
        {
            const auto hz = 10 * std::pow (path->sampleRate * 0.045, i / 255.0);
            values.frequenciesHz.push_back (hz);
            values.rawValuesDb.push_back (type == measurements::CrossoverType::off
                ? curve.evaluateDb (hz, path->sampleRate, settings.correctionLowHz, settings.correctionHighHz)
                : measurements::technicalCorrectionTargetDb (hz, curve.targetLevelDb, type,
                    settings.crossoverFrequencyHz, settings.linkwitzRileyOrder, path->sampleRate));
        }
        const auto suffix = type == measurements::CrossoverType::off ? ":target-flat"
            : type == measurements::CrossoverType::lowPass ? ":target-lp" : ":target-hp";
        plot.updateMagnitudeTarget (selectedStableId + suffix, std::move (values));
    }
    plot.setMagnitudeCorrectionRange ({ settings.correctionLowHz, settings.correctionHighHz });
}

void FilterDesignComponent::handlePlotEdit (
    const juce::String& stableId,
    double frequencyHz,
    std::optional<double> valueDb)
{
    if (workspace == nullptr || selectedStableId.isEmpty()
        || ! std::isfinite (frequencyHz))
        return;

    const auto* entry = workspace->findDesign (selectedStableId);
    const auto* path = entry != nullptr
        ? workspace->measurementResults().findPath (entry->key) : nullptr;
    if (entry == nullptr || path == nullptr || path->sampleRate <= 0.0)
        return;

    const auto fftSize = nextPowerOfTwo (
        std::max ({ 4096, entry->settings.firLength * 4,
                    (int) path->impulseSamples.size() * 2 }));
    const auto binWidthHz = path->sampleRate / (double) fftSize;
    const auto highMaximumHz = path->sampleRate * 0.45;
    if (entry->settings.technicalTarget)
    {
        if (stableId == "technical-level" && valueDb)
        { targetLevelSlider.setValue (*valueDb, juce::sendNotificationSync); return; }
        if (stableId == "technical-crossover")
        { crossoverFrequencySlider.setValue (frequencyHz, juce::sendNotificationSync); return; }
        if (stableId == "technical-order" && valueDb)
        {
            const auto level = workspace->sharedTargetCurve().targetLevelDb;
            int best = 4; double bestError = std::numeric_limits<double>::infinity();
            for (const auto order : { 2, 4, 6, 8 })
            {
                const auto type = entry->settings.crossoverType == measurements::CrossoverType::highPass
                    ? measurements::CrossoverType::highPass : measurements::CrossoverType::lowPass;
                const auto fc = entry->settings.crossoverFrequencyHz;
                const auto db = measurements::technicalCorrectionTargetDb (
                    frequencyHz, level, type, fc, order, path->sampleRate);
                if (std::abs (db - *valueDb) < bestError)
                { bestError = std::abs (db - *valueDb); best = order; }
            }
            crossoverOrderSelector.setSelectedId (best, juce::sendNotificationSync); return;
        }
    }
    if (stableId == "curtain-low")
    {
        const auto maximum = std::max (
            10.0, entry->settings.correctionHighHz - binWidthHz);
        correctionLowSlider.setValue (
            juce::jlimit (10.0, maximum, frequencyHz),
            juce::dontSendNotification);
        commitSelectedSettings();
        workspacePlotRefreshPending = true;
        activatePage();
        return;
    }
    if (stableId == "curtain-high")
    {
        const auto minimum = std::max (
            20.0, entry->settings.correctionLowHz + binWidthHz);
        correctionHighSlider.setValue (
            juce::jlimit (minimum, highMaximumHz, frequencyHz),
            juce::dontSendNotification);
        commitSelectedSettings();
        workspacePlotRefreshPending = true;
        activatePage();
        return;
    }
    if (! stableId.startsWith ("target-point-") || ! valueDb.has_value()
        || ! std::isfinite (*valueDb))
        return;

    const auto pointIndex =
        stableId.fromFirstOccurrenceOf ("target-point-", false, false)
            .getIntValue();
    auto target = workspace->sharedTargetCurve();
    if (! juce::isPositiveAndBelow (
            pointIndex, (int) target.manualOffsets.size()))
        return;

    auto pointMinimum = std::max (
        10.0, entry->settings.correctionLowHz + binWidthHz);
    auto pointMaximum = std::min (
        highMaximumHz, entry->settings.correctionHighHz - binWidthHz);
    if (pointIndex > 0)
        pointMinimum = std::max (
            pointMinimum,
            target.manualOffsets[(size_t) pointIndex - 1].frequencyHz
                + binWidthHz);
    if (pointIndex + 1 < (int) target.manualOffsets.size())
        pointMaximum = std::min (
            pointMaximum,
            target.manualOffsets[(size_t) pointIndex + 1].frequencyHz
                - binWidthHz);
    if (pointMaximum <= pointMinimum)
        return;
    const auto editedFrequency =
        juce::jlimit (pointMinimum, pointMaximum, frequencyHz);
    auto baseTarget = target;
    baseTarget.manualOffsets.clear();
    const auto baseDb = baseTarget.evaluateDb (
        editedFrequency,
        path->sampleRate,
        entry->settings.correctionLowHz,
        entry->settings.correctionHighHz);
    if (! std::isfinite (baseDb))
        return;
    target.manualOffsets[(size_t) pointIndex] = {
        editedFrequency,
        juce::jlimit (-24.0, 24.0, *valueDb - baseDb)
    };
    juce::String error;
    if (! workspace->setTargetCurve (std::move (target), error))
    {
        setStatus (juce::String::fromUTF8 ("목표점 · ") + error);
        return;
    }

    ++*previewGeneration;
    const auto& normalized = workspace->sharedTargetCurve().manualOffsets;
    const auto selected = std::find_if (
        normalized.begin(), normalized.end(),
        [editedFrequency] (const auto& point)
        {
            return std::abs (point.frequencyHz - editedFrequency) < 0.5;
        });
    manualPointSelector.setSelectedId (
        selected != normalized.end()
            ? (int) std::distance (normalized.begin(), selected) + 1 : 0,
        juce::dontSendNotification);
    selectManualPoint();
    setStatus (
        juce::String::fromUTF8 ("목표점을 변경했습니다. 미리 보기를 다시 생성하세요."));
    refreshManualPointSelector();
    workspacePlotRefreshPending = true;
    activatePage();
}

void FilterDesignComponent::commitSelectedSettings()
{
    if (workspace == nullptr || selectedStableId.isEmpty()) return;
    const auto* current = workspace->findDesign (selectedStableId);
    if (current == nullptr) return;
    measurements::CorrectionSettings s = current->settings;
    if (firLengthSelector.getSelectedId() > 0)
        s.firLength = firLengthSelector.getSelectedId();
    s.correctionLowHz = correctionLowSlider.getValue();
    const auto* path = workspace->measurementResults().findPath (current->key);
    const auto fftSize = path != nullptr ? nextPowerOfTwo (std::max ({ 4096, s.firLength * 4,
                                                                        (int) path->impulseSamples.size() * 2 })) : 4096;
    const auto binWidthHz = path != nullptr ? path->sampleRate / (double) fftSize : 1.0;
    const auto highMinimumHz = std::max (20.0, s.correctionLowHz + binWidthHz);
    const auto highMaximumHz = path != nullptr ? std::min (path->sampleRate * 0.5, path->sampleRate * 0.45)
                                                : correctionHighSlider.getMaximum();
    s.correctionHighHz = juce::jlimit (highMinimumHz, highMaximumHz, correctionHighSlider.getValue());
    setFrequencyRange (correctionHighSlider, std::ceil (highMinimumHz), highMaximumHz, 1.0);
    correctionHighSlider.setValue (s.correctionHighHz, juce::dontSendNotification);
    s.maximumBoostDb = maximumBoostSlider.getValue();
    if (juce::isPositiveAndBelow (crossoverSelector.getSelectedId(), 4))
        s.crossoverType = (measurements::CrossoverType) (
            crossoverSelector.getSelectedId() - 1);
    s.crossoverFrequencyHz = crossoverFrequencySlider.getValue();
    if (crossoverOrderSelector.getSelectedId() > 0)
        s.linkwitzRileyOrder = crossoverOrderSelector.getSelectedId();
    if (s == current->settings)
        return;
    if (s.technicalTarget)
    {
        const auto roleChanged = s.crossoverType != current->settings.crossoverType;
        commitSharedTechnicalSettings (s, roleChanged);
    }
    else
    {
        ++*previewGeneration;
        workspace->setDesignSettings (selectedStableId, s);
    }
}

void FilterDesignComponent::upgradeSelectedEntryToStable()
{
    suggestTechnicalSetup();
}

void FilterDesignComponent::scheduleTechnicalPreview()
{
    if (workspace == nullptr) return;
    observeWorkspaceRevision (workspace->revision());
    activeRecommendationGeneration = 0;
    startTimer (220);
    workspacePlotRefreshPending = true;
    activatePage();
}

void FilterDesignComponent::timerCallback()
{
    stopTimer();
    if (isShowing()) startPreview();
}

void FilterDesignComponent::commitSharedTechnicalSettings (
    measurements::CorrectionSettings settings, bool selectedRoleChanged)
{
    if (workspace == nullptr) return;
    settings.firLength = 4096;
    workspace->dismissTechnicalSuggestion();
    // Copy lightweight settings/IDs only; shared frequency/order never impose a channel count.
    std::vector<std::pair<juce::String, measurements::CorrectionSettings>> updates;
    for (const auto& entry : workspace->designEntriesForUi())
    {
        if (! entry.settings.technicalTarget) continue;
        auto value = settings;
        if (! selectedRoleChanged || entry.stableId != selectedStableId)
            value.crossoverType = entry.settings.crossoverType;
        updates.emplace_back (entry.stableId, value);
    }
    for (const auto& update : updates) workspace->setDesignSettings (update.first, update.second);
    scheduleTechnicalPreview();
}

void FilterDesignComponent::startPreview() { launchSystemDesign (false); }
void FilterDesignComponent::handlePreviewResult (std::uint64_t generation, std::uint64_t workspaceRevision,
                                                 juce::String stableId, std::uint64_t sourceRevision,
                                                 measurements::RoomCorrectionDesignPreview preview)
{
    if (workspace == nullptr || generation != previewGeneration->load() || workspace->revision() != workspaceRevision) return;
    const auto* entry = workspace->findDesign (stableId);
    const auto* path = entry != nullptr ? workspace->measurementResults().findPath (entry->key) : nullptr;
    if (path == nullptr || path->analysisRevision != sourceRevision) return;
    const auto previewValid = preview.design.valid;
    const auto previewError = preview.design.error;
    workspace->setDesignPreview (stableId, std::move (preview));
    if (! previewValid) batchPreviewError = previewError;
    if (--pendingPreviewCount <= 0) activePreviewGeneration = 0;
    syncSelectedOutputHighlight (
        workspace->measurementResults(), workspace->designEntriesForUi(),
        workspace->hasInitialisedTargetCurve());
    setStatus (
        pendingPreviewCount > 0
            ? juce::String::fromUTF8 ("나머지 응답을 계산하고 있습니다.")
            : batchPreviewError.isNotEmpty() ? juce::String::fromUTF8 ("미리 보기 실패 · ") + batchPreviewError
            : previewValid
            ? juce::String::fromUTF8 ("미리 보기 준비 완료. 적용할 때 타이밍과 구성을 다시 확인합니다.")
            : juce::String::fromUTF8 ("미리 보기 실패 · ") + (previewError.isNotEmpty()
                                         ? previewError
                                         : juce::String (juce::String::fromUTF8 ("보정 대역과 측정값을 확인하세요."))));
}

void FilterDesignComponent::exportSelectedFir()
{
    if (workspace == nullptr || exportFirChooser != nullptr)
        return;
    const auto* entry = workspace->findDesign (selectedStableId);
    const auto* path = entry != nullptr ? workspace->measurementResults().findPath (entry->key) : nullptr;
    if (path == nullptr || ! entry->preview || ! entry->preview->design.valid
        || entry->preview->sourceRevision != path->analysisRevision
        || entry->preview->design.impulseResponse.empty()
        || std::abs (entry->preview->design.sampleRate - path->sampleRate) >= 0.5)
    {
        setStatus (juce::String::fromUTF8("FIR을 내보내기 전에 현재 설정의 유효한 미리 보기를 생성하세요."));
        return;
    }
    // Preserve exactly the preview selected when the chooser was opened.
    auto snapshot = std::make_shared<const measurements::CorrectionFilterExport> (
        measurements::CorrectionFilterExport { entry->preview->design.impulseResponse,
            path->sampleRate, entry->preview->appliedDelayMs, path->stableLabel, entry->preview->appliedGainDb });
    const auto suggested = juce::File::getSpecialLocation (juce::File::userDocumentsDirectory)
        .getChildFile ("SPARC-correction-output-" + juce::String (path->routingOutputIndex + 1) + ".wav");
    exportFirChooser = std::make_unique<juce::FileChooser> (juce::String::fromUTF8("보정 FIR 내보내기 (float32 모노 WAV)"), suggested, "*.wav");
    exportFirButton.setEnabled (false);
    exportFirChooser->launchAsync (juce::FileBrowserComponent::saveMode
                                  | juce::FileBrowserComponent::canSelectFiles
                                  | juce::FileBrowserComponent::warnAboutOverwriting,
        [safe = juce::Component::SafePointer<FilterDesignComponent> (this), snapshot] (const juce::FileChooser& chooser)
        {
            if (safe == nullptr) return;
            const auto selectedFile = chooser.getResult();
            if (selectedFile != juce::File())
            {
                juce::String error;
                if (measurements::exportCorrectionFilter (*snapshot, selectedFile, error))
                    safe->setStatus (juce::String::fromUTF8 ("FIR 저장 완료 · ") + selectedFile.getFileName()
                        + juce::String::fromUTF8 (". 정렬 지연 ") + juce::String (snapshot->alignmentDelayMs, 3)
                        + (snapshot->outputGainDb != 0.0
                               ? juce::String::fromUTF8 (" ms와 출력 게인 ") + juce::String (snapshot->outputGainDb, 2) + " dB"
                               : juce::String (" ms"))
                        + juce::String::fromUTF8 ("는 메타데이터입니다. 재생 장치에서 별도로 설정하세요."));
                else
                    safe->setStatus (juce::String::fromUTF8 ("FIR 저장 실패 · ") + error);
            }
            // Do not destroy the chooser while its callback is executing.
            const auto outcome = safe->statusLabel.getText();
            juce::MessageManager::callAsync ([safe, outcome]
            {
                if (safe == nullptr) return;
                safe->exportFirChooser.reset();
                safe->refreshMetadataFromWorkspace();
                safe->setStatus (outcome);
            });
        });
}

void FilterDesignComponent::applyPreviews()
{
    if (feedback.pending()) return;
    if (workspace == nullptr || ! callbacks.currentOutputTopology) { setStatus (juce::String::fromUTF8("현재 출력 구성을 사용할 수 없습니다.")); return; }
    const auto topology = callbacks.currentOutputTopology();
    if (! topology || topology->sampleRate <= 0.0) { setStatus (juce::String::fromUTF8("현재 출력 구성을 사용할 수 없습니다.")); return; }
    if (! previewRouting || systemAlignmentRevision != workspace->revision()
        || previewFeeds != room_ui::playbackFeeds (audioEngine)
        || ! sameCorrectionPlant (*previewRouting, audioEngine.getRoutingState())
        || raisesUserGain (*workspace, *previewRouting))
    { setStatus (juce::String::fromUTF8 ("측정이나 출력 설정이 바뀌었습니다. 미리 보기를 다시 생성하세요.")); return; }
    auto snapshot = workspace->snapshot();
    const auto catalogError = validateCompleteMeasurementCatalog (snapshot.measurements, snapshot.designs, snapshot.measurementPositionId, *topology, true);
    if (catalogError.isNotEmpty()) { setStatus (catalogError); return; }
    std::vector<measurements::RoomCorrectionApplyCandidate> candidates;
    std::vector<const measurements::RoomCorrectionDesignEntry*> included;
    for (const auto& entry : snapshot.designs)
    {
        if (! entry.included) continue;
        const auto* path = snapshot.measurements.findPath (entry.key);
        if (path == nullptr || ! entry.preview || ! entry.preview->design.valid)
        { setStatus (juce::String::fromUTF8("세트를 적용하려면 포함된 모든 출력에 현재 설정의 유효한 미리 보기가 필요합니다.")); return; }
        if ((! topology->topologyIdentifier.isEmpty() && path->capturedTopologyIdentifier != topology->topologyIdentifier)
            || path->measurementPositionId != snapshot.measurementPositionId)
        { setStatus (juce::String::fromUTF8 ("현재 출력과 청취 위치에서 다시 측정하세요.")); return; }
        const auto timing = validateSelectedTimingGroup (snapshot, entry);
        if (! timing.valid) { setStatus (timing.error); return; }
        candidates.push_back ({ path->routingOutputIndex, path->outputRole, path->capturedOutputChannelCount,
            path->capturedOutputRoles, path->sampleRate, entry.preview->design.sampleRate, path->acousticTiming,
            path->analysisRevision, entry.preview->sourceRevision, entry.preview->appliedDelayMs,
            entry.preview->design.valid, entry.restrictedRoleAuthorised });
        included.push_back (&entry);
    }
    const auto validation = wornBank (*topology)
        ? measurements::validateWornSubApplyCandidates (candidates, *topology)
        : measurements::validateRoomCorrectionApplyCandidates (candidates, *topology);
    if (! validation.valid) { setStatus (validation.error); return; }
    const auto directory = appStateStore.getSharedFilterDirectory();
    if (! directory.createDirectory()) { setStatus (juce::String::fromUTF8 ("공유 필터 폴더의 쓰기 권한을 확인하세요.")); return; }
    if (measurements::pendingRoomCorrectionRequestFile (directory).existsAsFile())
    { setStatus (juce::String::fromUTF8("이전 보정 세트가 대기 중입니다. 적용 완료 뒤 다시 적용하세요.")); return; }
    measurements::RoomCorrectionApplyRequest request;
    request.sampleRate = topology->sampleRate; request.expectedOutputChannelCount = topology->outputChannelCount;
    request.expectedOutputRoles = topology->outputRoles; request.expectedTopologyIdentifier = topology->topologyIdentifier;
    request.createdUtc = juce::Time::getCurrentTime().toISO8601 (true); request.requestId = juce::Uuid().toString();
    request.expectedOutputPlantIdentifier = roomCorrectionPlantSignature(audioEngine.getRoutingState());
    std::vector<juce::File> created;
    const auto cleanup = [&] { for (const auto& file : created) file.deleteFile(); };
    juce::String error;
    for (const auto* entry : included)
    {
        const auto& path = *snapshot.measurements.findPath (entry->key);
        const auto& preview = *entry->preview;
        const auto finalFile = directory.getNonexistentChildFile ("room-correction-" + juce::File::createLegalFileName (entry->stableId), ".wav", false);
        const auto temporaryFile = finalFile.getSiblingFile (finalFile.getFileName() + ".tmp");
        created.push_back (temporaryFile); created.push_back (finalFile);
        if (! writeMonoWav (temporaryFile, preview.design.impulseResponse, topology->sampleRate, error, preview.appliedDelayMs)
            || ! temporaryFile.moveFileTo (finalFile))
        { cleanup(); setStatus (error.isNotEmpty() ? error : juce::String::fromUTF8 ("필터 저장 위치를 확인하세요.")); return; }
        request.channels.push_back ({ path.routingOutputIndex, finalFile.getFullPathName(), preview.appliedDelayMs,
            preview.design.summary, path.outputRole, false, false, entry->stableId,
            path.stableLabel.isNotEmpty() ? path.stableLabel : entry->stableId,
            path.analysisRevision, preview.sourceRevision, preview.appliedGainDb });
    }
    if (! measurements::writeRoomCorrectionApplyRequest (measurements::pendingRoomCorrectionRequestFile (directory), request, error))
    { cleanup(); setStatus (error); return; }
    workspace->recordOutputGains (snapshot, workspace->withUserGains (*previewRouting));
    workspace->stageApply (request.requestId, std::move (snapshot));
    routing.noteRoomCorrectionApplyPending (request); hardwareOutputStrip.refreshFromRouting();
    applyButton.setEnabled (false);
    generatePreviewButton.setEnabled (false);
    applyEpoch = workspace->replacementGeneration();
    feedback.watch (request, routing, *workspace, [this, id = request.requestId] (juce::String text)
    {
        applyOutcome = text;
        if (previewRouting && workspace->appliedRevision() == id)
        {
            // The installed filters, delays and gains belong to this preview. Any other edit still outdates it.
            const auto live = audioEngine.getRoutingState();
            auto installed = *previewRouting;
            for (size_t i = 0; i < std::min (installed.outputChannels.size(), live.outputChannels.size()); ++i)
            {
                installed.outputChannels[i].convolution = live.outputChannels[i].convolution;
                installed.outputChannels[i].dsp.delayMs = live.outputChannels[i].dsp.delayMs;
                installed.outputChannels[i].dsp.gainDb = live.outputChannels[i].dsp.gainDb;
            }
            if (sameCorrectionPlant (installed, live)) previewRouting = live;
        }
        workspaceUiRefreshPending = true;
        if (isShowing()) triggerAsyncUpdate();
        setStatus (text);
    });
    setStatus (juce::String::fromUTF8 ("출력 보정 세트 적용을 기다리는 중입니다."));
}
void FilterDesignComponent::refreshPlot (
    const measurements::RoomCorrectionWorkspace::Snapshot& snapshot)
{
    plot.setMagnitudeSmoothing (appStateStore.loadRoomCorrectionDisplaySmoothing());
    observedPlotRevision = snapshot.plotRevision;
    hasObservedPlotRevision = true;
    workspacePlotRefreshPending = false;
    const auto editCallback =
        [this] (const juce::String& stableId,
                double frequencyHz,
                std::optional<double> valueDb)
        {
            handlePlotEdit (stableId, frequencyHz, valueDb);
        };
    const auto calibration =
        std::make_shared<const measurements::MicrophoneCalibrationState> (
            snapshot.microphoneCalibration);
    const auto applyFr = snapshot.microphoneCalibration.applyFrequencyResponse;
    const auto selectedEntry = std::find_if (
        snapshot.designs.begin(),
        snapshot.designs.end(),
        [this] (const auto& entry)
        {
            return entry.stableId == selectedStableId;
        });
    if (selectedEntry == snapshot.designs.end())
    {
        plot.setPlotInput ({}, 0.0);
        plot.setMagnitudeEditHandles ({}, editCallback);
        return;
    }
    const auto* selectedPath =
        snapshot.measurements.findPath (selectedEntry->key);
    if (selectedPath == nullptr)
    {
        plot.setPlotInput ({}, 0.0);
        plot.setMagnitudeEditHandles ({}, editCallback);
        return;
    }

    std::vector<measurement_ui::MeasurementPlotSeries> series;
    const std::array measuredColours {
        juce::Colour (0xff2f6fa3),
        juce::Colour (0xffc84f45),
        juce::Colour (0xff4d9277),
        juce::Colour (0xff8d6aa3),
        juce::Colour (0xffb47b32),
        juce::Colour (0xff55768a)
    };
    for (size_t index = 0; index < snapshot.designs.size(); ++index)
    {
        const auto& entry = snapshot.designs[index];
        const auto* path = snapshot.measurements.findPath (entry.key);
        if (path == nullptr)
            continue;

        auto measured = measurement_ui::buildMeasurementPathPlotSeries (
            *path,
            {
                entry.stableId == selectedStableId ? juce::String::fromUTF8 ("측정") : correctionResponseLabel (*path),
                measuredColours[index % measuredColours.size()],
                entry.stableId == selectedStableId,
                entry.stableId == selectedStableId
            }).series;
        measured.stableId = entry.stableId + ":measured";
        measured.analysisContextRevision =
            snapshot.measurementContextRevision;
        if (entry.preview && entry.preview->design.valid)
        {
            measured.precomputedMagnitude = magnitudeFromComplex (
                entry.preview->design.frequenciesHz,
                entry.preview->design.measuredComplex);
        }
        else
        {
            measured.microphoneCalibration = calibration;
            measured.applyMicrophoneFrequencyResponse = applyFr;
        }
        series.push_back (std::move (measured));
    }

    const auto add = [&] (juce::String key,
                          juce::String name,
                          juce::Colour colour,
                          MagnitudePreviewSeries magnitude,
                          std::uint64_t analysisRevision)
    {
        measurement_ui::MeasurementPlotSeries item;
        item.name = std::move (name);
        item.stableId = selectedStableId + ":" + key;
        item.colour = colour;
        item.highlighted = true;
        item.precomputedMagnitude = std::move (magnitude);
        item.analysisRevision = analysisRevision;
        item.bypassMagnitudeSmoothing = key.startsWith ("target");
        series.push_back (std::move (item));
    };

    if (snapshot.targetCurveInitialised)
    {
        MagnitudePreviewSeries target;
        constexpr auto targetPointCount = 256;
        const auto lowHz = 10.0;
        const auto highHz = std::max (
            lowHz * 1.01, selectedPath->sampleRate * 0.45);
        target.frequenciesHz.reserve (targetPointCount);
        target.rawValuesDb.reserve (targetPointCount);
        for (auto point = 0; point < targetPointCount; ++point)
        {
            const auto proportion =
                (double) point / (double) (targetPointCount - 1);
            const auto frequencyHz =
                lowHz * std::pow (highHz / lowHz, proportion);
            const auto valueDb = snapshot.targetCurve.evaluateDb (
                frequencyHz,
                selectedPath->sampleRate,
                selectedEntry->settings.correctionLowHz,
                selectedEntry->settings.correctionHighHz);
            if (std::isfinite (valueDb))
            {
                target.frequenciesHz.push_back (frequencyHz);
                target.rawValuesDb.push_back (valueDb);
            }
        }
        if (! selectedEntry->settings.technicalTarget)
            add ("target", juce::String::fromUTF8 ("기존 목표"), juce::Colour (0xff6fbf73), std::move (target), snapshot.revision);
        else
        {
            const auto activeType = selectedEntry->settings.crossoverType;
            if (activeType == measurements::CrossoverType::off)
                add ("target-flat", juce::String::fromUTF8 ("목표 (크로스오버 끔)"), juce::Colour (0xff6fbf73), std::move (target), snapshot.revision);
            else for (const auto type : { measurements::CrossoverType::lowPass, measurements::CrossoverType::highPass })
            {
                auto branch = target;
                for (size_t bin = 0; bin < branch.frequenciesHz.size(); ++bin)
                    branch.rawValuesDb[bin] = measurements::technicalCorrectionTargetDb (
                        branch.frequenciesHz[bin], snapshot.targetCurve.targetLevelDb, type,
                        selectedEntry->settings.crossoverFrequencyHz, selectedEntry->settings.linkwitzRileyOrder,
                        selectedPath->sampleRate);
                const auto active = type == activeType;
                add (type == measurements::CrossoverType::lowPass ? "target-lp" : "target-hp",
                     juce::String (type == measurements::CrossoverType::lowPass ? "LP" : "HP")
                         + (active ? juce::String::fromUTF8 (" 목표 (선택)") : juce::String::fromUTF8 (" 목표 (비교)")),
                     type == measurements::CrossoverType::lowPass ? juce::Colour (0xff6fbf73) : juce::Colour (0xff36a8b5),
                     std::move (branch), snapshot.revision);
                series.back().highlighted = active;
            }
        }
    }

    if (selectedEntry->preview
        && selectedEntry->preview->design.valid)
    {
        const auto& design = selectedEntry->preview->design;
        add ("filter", juce::String::fromUTF8 ("보정 FIR"), juce::Colour (0xffe1a34e),
             magnitudeFromComplex (
                 design.frequenciesHz, design.filterComplex),
             selectedEntry->preview->sourceRevision);
        add ("predicted", juce::String::fromUTF8 ("예측"), juce::Colour (0xffd45d7a),
             magnitudeFromComplex (
                 design.frequenciesHz, design.predictedComplex),
             selectedEntry->preview->sourceRevision);
        if (selectedEntry->settings.conditioningMode == measurements::CorrectionConditioningMode::stable
            && ! design.designConditionedDb.empty())
            add ("stable-conditioned", juce::String::fromUTF8 ("평활 응답"), juce::Colour (0xff7c84cf),
                 magnitudeFromDb (design.frequenciesHz, design.designConditionedDb),
                 selectedEntry->preview->sourceRevision);
    }
    if (systemAlignment.valid && systemAlignmentRevision == snapshot.revision)
    {
        add ("system-main", juce::String::fromUTF8 ("좌우 벡터 평균"), juce::Colour (0xff70b8dd),
             magnitudeFromComplex (systemAlignment.frequenciesHz, systemAlignment.mainAverage), snapshot.revision);
        add ("system-sub", juce::String::fromUTF8 ("SUB 합산"), juce::Colour (0xffb99fe8),
             magnitudeFromComplex (systemAlignment.frequenciesHz, systemAlignment.subwoofer), snapshot.revision);
        add ("system-sum", juce::String::fromUTF8 ("좌우 평균 + SUB"), juce::Colour (0xffe8dc70),
             magnitudeFromComplex (systemAlignment.frequenciesHz, systemAlignment.combined), snapshot.revision);
        add ("system-left", juce::String::fromUTF8 ("왼쪽 + SUB"), juce::Colour (0xff81c995),
             magnitudeFromComplex (systemAlignment.frequenciesHz, systemAlignment.leftCombined), snapshot.revision);
        add ("system-right", juce::String::fromUTF8 ("오른쪽 + SUB"), juce::Colour (0xffd796aa),
             magnitudeFromComplex (systemAlignment.frequenciesHz, systemAlignment.rightCombined), snapshot.revision);
    }
    // Deep stop-band targets should not flatten the useful editing region.
    // This affects auto-fit only; coefficients and manual axis limits are untouched.
    const auto targetLevel = snapshot.targetCurve.targetLevelDb;
    plot.setMagnitudeAutomaticRangeLimits (selectedEntry->settings.technicalTarget
        ? juce::Range<double> { std::min (-72.0, targetLevel - 72.0), std::max (12.0, targetLevel + 12.0) }
        : juce::Range<double> {});
    plot.setPlotInput (std::move (series), selectedPath->sampleRate);
    plot.setMagnitudeCorrectionRange ({ selectedEntry->settings.correctionLowHz, selectedEntry->settings.correctionHighHz });

    std::vector<measurement_ui::MagnitudePlotEditHandle> handles;
    handles.push_back ({
        "curtain-low",
        juce::String::fromUTF8 ("하한"),
        selectedEntry->settings.correctionLowHz,
        std::nullopt,
        juce::Colour (0xffd59b45)
    });
    handles.push_back ({
        "curtain-high",
        juce::String::fromUTF8 ("상한"),
        selectedEntry->settings.correctionHighHz,
        std::nullopt,
        juce::Colour (0xffd59b45)
    });
    if (snapshot.targetCurveInitialised && ! selectedEntry->settings.technicalTarget)
        for (size_t index = 0;
             index < snapshot.targetCurve.manualOffsets.size(); ++index)
        {
            const auto frequencyHz =
                snapshot.targetCurve.manualOffsets[index].frequencyHz;
            const auto targetDb = snapshot.targetCurve.evaluateDb (
                frequencyHz,
                selectedPath->sampleRate,
                selectedEntry->settings.correctionLowHz,
                selectedEntry->settings.correctionHighHz);
            if (std::isfinite (targetDb))
                handles.push_back ({
                    "target-point-" + juce::String ((int) index),
                    {},
                    frequencyHz,
                    targetDb,
                    juce::Colour (0xff6fbf73)
                });
        }
    if (snapshot.targetCurveInitialised && selectedEntry->settings.technicalTarget)
    {
        const auto frequency = selectedEntry->settings.crossoverFrequencyHz;
        const auto level = snapshot.targetCurve.targetLevelDb;
        const auto order = selectedEntry->settings.linkwitzRileyOrder;
        const auto type = selectedEntry->settings.crossoverType;
        handles.push_back ({ "technical-level", juce::String::fromUTF8 ("레벨"),
            type == measurements::CrossoverType::highPass ? frequency * 3.0 : std::max (10.0, frequency / 3.0),
            level, juce::Colour (0xff6fbf73), true });
        if (type != measurements::CrossoverType::off)
        {
            handles.push_back ({ "technical-crossover", juce::String::fromUTF8 ("크로스오버"), frequency, std::nullopt, juce::Colour (0xff36a8b5) });
            const auto slopeFrequency = type == measurements::CrossoverType::highPass ? frequency / 2.0 : frequency * 2.0;
            handles.push_back ({ "technical-order", juce::String::fromUTF8 ("기울기"), slopeFrequency,
                measurements::technicalCorrectionTargetDb (slopeFrequency, level, type, frequency, order, selectedPath->sampleRate),
                juce::Colour (0xff9a78bd) });
        }
    }
    if (! selectedEntry->settings.technicalTarget) handles.clear();
    plot.setMagnitudeEditHandles (std::move (handles), editCallback);
}

void FilterDesignComponent::selectResponseForOutput (int outputIndex)
{
    if (workspace == nullptr) return;
    selectedManualOutputIndex=outputIndex;
    plot.requestPreserveViewForNextDataChange();
    const auto snapshot = workspace->snapshot();
    const auto found = std::find_if (snapshot.designs.begin(), snapshot.designs.end(),
                                     [&snapshot, outputIndex] (const auto& entry)
                                     {
                                         const auto* path = snapshot.measurements.findPath (entry.key);
                                         return path != nullptr && path->routingOutputIndex == outputIndex;
                                     });
    if (found == snapshot.designs.end())
    {
        selectedStableId.clear();
        responseSelector.setSelectedId (0, juce::dontSendNotification);
        hardwareOutputStrip.setHighlightedOutputIndex (outputIndex);
        syncControlsFromSelectedEntry();
        generatePreviewButton.setButtonText (juce::String::fromUTF8("미리 보기"));
        applyButton.setButtonText (juce::String::fromUTF8 ("보정 세트 적용"));
        setActionAvailability (false, juce::String::fromUTF8 ("측정한 출력을 선택하세요."),
                               false, juce::String::fromUTF8 ("측정한 출력을 선택하세요."));
        refreshPlot (snapshot);
        const auto identity=routing.getHardwareOutputIdentity(outputIndex);
        setStatus(identity.target+juce::String::fromUTF8 (" · ")+identity.hardware+juce::String::fromUTF8(": 연결된 측정 응답이 없습니다. 위의 개별 EQ·지연·FIR는 측정 없이 편집할 수 있습니다. 측정 기반 설계는 해당 채널을 측정한 뒤 사용하세요."));
        return;
    }
    generatePreviewButton.setEnabled (true);
    applyButton.setEnabled (true);
    selectedStableId = found->stableId;
    responseSelector.setSelectedId ((int) std::distance (snapshot.designs.begin(), found) + 1,
                                    juce::dontSendNotification);
    syncControlsFromSelectedEntry();
    syncSelectedOutputHighlight (snapshot);
    refreshPlot (snapshot);
}

void FilterDesignComponent::syncSelectedOutputHighlight (
    const measurements::RoomCorrectionWorkspace::Snapshot& snapshot)
{
    syncSelectedOutputHighlight (
        snapshot.measurements, snapshot.designs, snapshot.targetCurveInitialised);
}

void FilterDesignComponent::syncSelectedOutputHighlight (
    const measurements::MeasurementResultSet& measurements,
    const std::vector<measurements::RoomCorrectionDesignEntry>& designs,
    bool targetCurveInitialised)
{
    const auto selected = std::find_if (
        designs.begin(), designs.end(),
        [this] (const auto& entry) { return entry.stableId == selectedStableId; });
    const auto* entry = selected != designs.end() ? &*selected : nullptr;
    const auto* path = entry != nullptr ? measurements.findPath (entry->key) : nullptr;
    const auto exportAvailable = entry != nullptr && path != nullptr && entry->preview
                              && entry->preview->design.valid
                              && entry->preview->sourceRevision == path->analysisRevision
                              && ! entry->preview->design.impulseResponse.empty()
                              && std::abs (entry->preview->design.sampleRate - path->sampleRate) < 0.5;
    exportFirButton.setEnabled (exportAvailable && exportFirChooser == nullptr);
    exportFirButton.setTooltip (exportAvailable
        ? juce::String::fromUTF8 ("선택한 FIR을 32비트 부동소수점 모노 WAV로 저장합니다. 정렬 지연과 출력 게인은 메타데이터로만 기록합니다.")
        : juce::String::fromUTF8("FIR을 내보내기 전에 현재 설정의 유효한 미리 보기를 생성하세요."));
    const auto outputIndex = path != nullptr ? path->routingOutputIndex : -1;
    hardwareOutputStrip.setHighlightedOutputIndex (outputIndex>=0?outputIndex:selectedManualOutputIndex);
    if (outputIndex >= 0)
    {
        const auto identity=routing.getHardwareOutputIdentity(outputIndex);
        const auto outputName = identity.target+juce::String::fromUTF8 (" · ")+identity.hardware;
        generatePreviewButton.setButtonText (entry != nullptr && entry->settings.technicalTarget ? juce::String::fromUTF8 ("미리 보기") : juce::String::fromUTF8 ("미리 보기 · ") + outputName);
        applyButton.setButtonText (juce::String::fromUTF8 ("보정 세트 적용"));
    }
    else
    {
        generatePreviewButton.setButtonText (juce::String::fromUTF8("미리 보기"));
        applyButton.setButtonText (juce::String::fromUTF8 ("보정 세트 적용"));
    }

    if (entry == nullptr || path == nullptr || outputIndex < 0)
    {
        setActionAvailability (false, juce::String::fromUTF8 ("측정한 출력을 선택하세요."),
                               false, juce::String::fromUTF8 ("측정한 출력을 선택하세요."));
        return;
    }

    if (feedback.pending())
    {
        const auto reason = juce::String::fromUTF8 ("출력 보정 세트 적용을 기다리는 중입니다.");
        setActionAvailability (false, reason, false, reason);
        return;
    }
    if (path->sampleRate != 48000.0)
    {
        setActionAvailability (false, juce::String::fromUTF8 ("48 kHz로 다시 측정하세요."), false,
            juce::String::fromUTF8 ("저장된 응답의 표본화율이 다릅니다. 48 kHz로 다시 측정하세요."));
        return;
    }
    const auto previewInProgress = activePreviewGeneration != 0
                                && activePreviewGeneration == previewGeneration->load();
    if (previewInProgress)
    {
        setActionAvailability (false, juce::String::fromUTF8 ("미리 보기를 생성하고 있습니다."),
                               false, juce::String::fromUTF8 ("미리 보기가 끝날 때까지 기다리세요."));
        return;
    }

    const auto timing = validateSelectedTimingGroup (measurements, designs, *entry);
    if (! targetCurveInitialised)
    {
        setActionAvailability (false, juce::String::fromUTF8 ("공통 목표를 먼저 설정하세요."),
                               false, juce::String::fromUTF8 ("공통 목표를 설정하고 미리 보기를 생성하세요."));
        return;
    }
    if (! timing.valid)
    {
        setActionAvailability (false, timing.error, false, timing.error);
        return;
    }

    if (! entry->included)
    {
        setActionAvailability (true, {}, false,
                               juce::String::fromUTF8 ("적용할 스피커와 SUB 응답을 포함하세요."));
        return;
    }
    if (! entry->preview)
    {
        setActionAvailability (true, {}, false,
                               juce::String::fromUTF8 ("적용 전에 미리 보기를 생성하세요."));
        return;
    }
    if (! entry->preview->design.valid)
    {
        setActionAvailability (true, {}, false,
                               juce::String::fromUTF8 ("유효한 미리 보기를 다시 생성하세요."));
        return;
    }
    if (entry->preview->sourceRevision != path->analysisRevision)
    {
        setActionAvailability (true, {}, false,
                               juce::String::fromUTF8 ("미리 보기를 다시 생성하세요."));
        return;
    }
    if (! previewRouting || systemAlignmentRevision != workspace->revision()
        || previewFeeds != room_ui::playbackFeeds (audioEngine)
        || ! sameCorrectionPlant (*previewRouting, audioEngine.getRoutingState())
        || raisesUserGain (*workspace, *previewRouting))
    {
        setActionAvailability (true, {}, false,
                               juce::String::fromUTF8 ("출력 설정이 바뀌었습니다. 미리 보기를 다시 생성하세요."));
        return;
    }
    if (! callbacks.currentOutputTopology)
    {
        setActionAvailability (true, {}, false, juce::String::fromUTF8("현재 출력 구성을 사용할 수 없습니다."));
        return;
    }
    const auto topology = callbacks.currentOutputTopology();
    if (! topology || topology->sampleRate <= 0.0)
    {
        setActionAvailability (true, {}, false, juce::String::fromUTF8("현재 출력 구성을 사용할 수 없습니다."));
        return;
    }

    const auto catalogError = validateCompleteMeasurementCatalog (measurements, designs,
        workspace->measurementPositionId(), *topology, true);
    if (catalogError.isNotEmpty())
    { setActionAvailability (true, {}, false, catalogError); return; }

    const std::vector<measurements::RoomCorrectionApplyCandidate> candidates {{
        path->routingOutputIndex, path->outputRole, path->capturedOutputChannelCount,
        path->capturedOutputRoles, path->sampleRate, entry->preview->design.sampleRate,
        path->acousticTiming, path->analysisRevision, entry->preview->sourceRevision,
        entry->preview->appliedDelayMs, entry->preview->design.valid,
        entry->restrictedRoleAuthorised
    }};
    const auto validation = wornBank (*topology)
        ? measurements::validateWornSubApplyCandidates (candidates, *topology)
        : measurements::validateRoomCorrectionApplyCandidates (candidates, *topology);
    setActionAvailability (true, {}, validation.valid,
                           validation.valid ? juce::String() : validation.error);
}

void FilterDesignComponent::setActionAvailability (bool previewEnabled,
                                                    juce::String previewReason,
                                                    bool applyEnabled,
                                                    juce::String applyReason)
{
    generatePreviewButton.setEnabled (previewEnabled);
    applyButton.setEnabled (applyEnabled);
    generatePreviewButton.setTooltip (
        previewEnabled ? juce::String::fromUTF8 ("포함한 출력의 필터와 지연을 미리 봅니다.")
                       : previewReason);
    applyButton.setTooltip (
        applyEnabled ? juce::String::fromUTF8 ("현재 출력 구성을 확인하고 포함된 필터를 한 번에 적용합니다.")
                     : applyReason);

    if (! previewEnabled)
        setStatus (juce::String::fromUTF8 ("미리 보기 불가 · ") + previewReason);
    else if (! applyEnabled)
        setStatus (juce::String::fromUTF8 ("적용 불가 · ") + applyReason);
    else if (applyOutcome.isNotEmpty() && applyEpoch == workspace->replacementGeneration())
        setStatus (applyOutcome);
    else
    {
        auto message = juce::String::fromUTF8 ("적용 전 예측 응답과 지연을 확인하세요.");
        if (previewRouting)
        {
            const auto userRouting = workspace->withUserGains (*previewRouting);
            for (const auto& entry : workspace->designEntriesForUi())
            {
                const auto* p = workspace->measurementResults().findPath (entry.key);
                if (! p || ! entry.included || ! entry.preview
                    || ! juce::isPositiveAndBelow (p->routingOutputIndex, (int) previewRouting->outputChannels.size())) continue;
                const auto number = juce::String (p->routingOutputIndex + 1);
                const auto applied = entry.preview->appliedGainDb;
                const auto live = previewRouting->outputChannels[(size_t) p->routingOutputIndex].dsp.gainDb;
                if (applied < live - shownGainStepDb)
                    message += juce::String::fromUTF8 (" 증폭 제한으로 출력 ") + number
                        + juce::String::fromUTF8 (" 게인을 ") + juce::String (applied, 2)
                        + juce::String::fromUTF8 (" dB로 낮춥니다.");
                else if (applied > live + shownGainStepDb)
                    message += juce::String::fromUTF8 (" 이전 보정이 낮춘 출력 ") + number
                        + juce::String::fromUTF8 (" 게인을 ") + juce::String (applied, 2)
                        + juce::String::fromUTF8 (" dB로 올립니다.");
                else if (workspace->hasUnrecordedCut (*previewRouting, p->routingOutputIndex))
                    message += juce::String::fromUTF8 (" 출력 ") + number + juce::String::fromUTF8 (" 게인 ") + juce::String (live, 2)
                        + juce::String::fromUTF8 (" dB는 이전 보정이 설정한 값입니다. 더 크게 하려면 출력 게인을 직접 올리세요.");
                const auto below = levelBelowTargetDb (*entry.preview, entry.settings);
                if (below <= 1.0) continue;
                message += juce::String::fromUTF8 (" 출력 ") + number + juce::String::fromUTF8 ("의 예측 레벨이 목표보다 ")
                    + juce::String (below, 1) + juce::String::fromUTF8 (" dB 낮습니다.");
                // Raising the output gain helps only while the design kept it and did not lower it for headroom.
                const auto kept = keptOutputGainDb (userRouting.outputChannels[(size_t) p->routingOutputIndex].dsp);
                const auto trimmed = applied < -shownGainStepDb && applied > kept - shownGainStepDb;
                const auto enough = trimmed && below + applied <= 1.0;
                if (trimmed)
                    message += juce::String::fromUTF8 (" 출력 게인이 ") + juce::String (applied, 2)
                        + (enough ? juce::String::fromUTF8 (" dB입니다. 출력 게인을 올리세요.")
                                  : juce::String::fromUTF8 (" dB입니다. 출력 게인을 올리고, 그래도 낮으면"));
                if (! enough)
                    message += entry.settings.maximumBoostDb < maximumBoostSlider.getMaximum()
                        ? juce::String::fromUTF8 (" 최대 부스트를 올리거나 목표 레벨을 낮추세요.")
                        : juce::String::fromUTF8 (" 목표 레벨을 낮추세요.");
            }
        }
        setStatus (message);
    }
}

void FilterDesignComponent::setStatus (juce::String text)
{
    if (workspace)
    {
        if (applyEpoch == workspace->replacementGeneration() && applyOutcome.isNotEmpty() && !text.contains (applyOutcome))
            text = applyOutcome + "\n" + text;
        const auto review = room_ui::review (*workspace, false);
        if (! text.startsWith (review)) text = review + text;
    }
    statusLabel.setTooltip (text);
    statusLabel.setText (text, juce::dontSendNotification);
}
} // namespace xtc
