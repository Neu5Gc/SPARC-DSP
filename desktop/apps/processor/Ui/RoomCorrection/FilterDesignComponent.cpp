#include "FilterDesignComponent.h"

#include "Measurements/OmnidirectionalMeasurementPolicy.h"
#include "Measurements/CorrectionFilterExporter.h"
#include "Measurements/RoomCorrectionApplyRequest.h"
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
        return { false, 0.0, "The selected measurement is no longer available." };
    const auto selectedReference = selectedPath->acousticTiming.referenceOutputIndex;
    if (! measurements::isUsableAcousticTiming (selectedPath->acousticTiming)
        || (selectedPath->acousticTiming.status == measurements::AcousticTimingStatus::referenceAligned && selectedPath->outputRole != OutputRole::lfe)
        || selectedReference < 0 || ! std::isfinite (selectedPath->acousticTiming.relativeDelayMs))
        return { false, 0.0, "Selected output timing is invalid. Remeasure timing before Preview or Apply." };

    auto latestArrivalMs = -std::numeric_limits<double>::infinity();
    for (const auto& entry : designs)
    {
        if (! entry.included) continue;
        const auto* path = measurements.findPath (entry.key);
        if (path == nullptr)
            return { false, 0.0, "A measured output is missing. Refresh measurements before Preview or Apply." };
        if (! measurements::isUsableAcousticTiming (path->acousticTiming)
            || (path->acousticTiming.status == measurements::AcousticTimingStatus::referenceAligned && path->outputRole != OutputRole::lfe)
            || path->acousticTiming.referenceOutputIndex < 0
            || ! std::isfinite (path->acousticTiming.relativeDelayMs))
            return { false, 0.0, "All measured outputs need valid timing before Preview or Apply." };
        if (path->acousticTiming.referenceOutputIndex != selectedReference)
            return { false, 0.0, "Measured outputs use different timing references. Remeasure them with one reference." };
        if (path->acousticTiming.status == measurements::AcousticTimingStatus::valid)
            latestArrivalMs = std::max (latestArrivalMs, path->acousticTiming.relativeDelayMs);
    }
    // The LFE search works from its common reference phase, never an ambiguous peak.
    if (selectedPath->acousticTiming.status == measurements::AcousticTimingStatus::referenceAligned)
        return { true, 0.0, {} };
    if (! std::isfinite (latestArrivalMs))
        return { false, 0.0, "No valid timing group is available for Preview or Apply." };
    return { true, juce::jmax (0.0, latestArrivalMs - selectedPath->acousticTiming.relativeDelayMs), {} };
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
juce::String validateCompleteMeasurementCatalog (
    const measurements::MeasurementResultSet& catalog,
    const std::vector<measurements::RoomCorrectionDesignEntry>& designs,
    const juce::String& positionId,
    const measurements::RoomCorrectionTargetSnapshot& topology, bool requireIncluded)
{
    if (topology.outputChannelCount <= 0 || topology.outputRoles.size() != (size_t) topology.outputChannelCount)
        return "The current output topology is incomplete.";
    int eligible = 0;
    for (int output = 0; output < topology.outputChannelCount; ++output)
    {
        const auto role = topology.outputRoles[(size_t) output];
        if (role != OutputRole::speaker && role != OutputRole::lfe) continue;
        ++eligible;
        const measurements::MeasurementPathKey key {
            { measurements::MeasurementTargetDomain::hardwareOutput, output },
            measurements::MeasurementReceiverRole::omnidirectionalMicrophone };
        const auto* path = catalog.findPath (key);
        const auto prefix = "Output " + juce::String (output + 1) + ": ";
        if (path == nullptr || path->impulseSamples.empty()) return prefix + "measure this Speaker/LFE before designing the system.";
        if (!measurements::responseCalibrationMatches(path->responseCalibrationIdentity, topology.responseCalibrationIdentity))
            return prefix + juce::String::fromUTF8("스피커 보정이 달라졌습니다. 현재 보정으로 다시 측정하세요.");
        if (path->routingOutputIndex != output || path->outputRole != role
            || path->capturedOutputChannelCount != topology.outputChannelCount
            || path->capturedOutputRoles != topology.outputRoles
            || (! topology.topologyIdentifier.isEmpty() && path->capturedTopologyIdentifier != topology.topologyIdentifier)
            || path->measurementPositionId != positionId)
            return prefix + "remeasure for the current output topology and listening position.";
        if (path->sampleRate != 48000.0 || ! measurements::isUsableAcousticTiming (path->acousticTiming)
            || (path->acousticTiming.status == measurements::AcousticTimingStatus::referenceAligned && path->outputRole != OutputRole::lfe)
            || path->acousticTiming.referenceOutputIndex < 0 || ! std::isfinite (path->acousticTiming.relativeDelayMs))
            return prefix + "a valid 48 kHz measurement with acoustic timing is required.";
        const auto entry = std::find_if (designs.begin(), designs.end(),
            [&] (const auto& e) { return e.key == key; });
        if (entry == designs.end()) return prefix + "the correction design entry is missing.";
        if (requireIncluded && ! entry->included)
            return prefix + "include every Speaker/LFE for one complete correction set. Exclusion is available for preview only.";
    }
    return eligible > 0 ? juce::String() : juce::String ("No Speaker or LFE outputs are available.");
}

bool sameCorrectionPlant (const RoutingState& a, const RoutingState& b)
{
    if (a.outputChannels.size() != b.outputChannels.size()) return false;
    for (size_t i = 0; i < a.outputChannels.size(); ++i)
    {
        const auto& x = a.outputChannels[i]; const auto& y = b.outputChannels[i];
        if (x.source != y.source || x.role != y.role || x.dsp.peqBands.size() != y.dsp.peqBands.size()) return false;
        for (size_t j = 0; j < x.dsp.peqBands.size(); ++j)
        {
            const auto& p = x.dsp.peqBands[j]; const auto& q = y.dsp.peqBands[j];
            if (p.enabled != q.enabled || p.type != q.type || p.frequencyHz != q.frequencyHz
                || p.gainDb != q.gainDb || p.q != q.q) return false;
        }
    }
    return true;
}
}

class FilterDesignComponent::SystemDesignJob final : public juce::ThreadPoolJob
{
public:
    SystemDesignJob (juce::Component::SafePointer<FilterDesignComponent> ui,
        std::shared_ptr<std::atomic<std::uint64_t>> latest, std::uint64_t id,
        measurements::RoomCorrectionWorkspace::Snapshot input, RoutingState route,
        bool recommend, double range)
        : juce::ThreadPoolJob ("Room correction system design"), owner (ui), latestGeneration (std::move (latest)),
          generation (id), snapshot (std::move (input)), routingState (std::move (route)),
          recommendCrossover (recommend), searchRange (range) {}
    JobStatus runJob() override
    {
        const auto cancelled = [this] { return shouldExit() || latestGeneration->load() != generation; };
        const auto originalRevision = snapshot.revision;
        juce::String error;
        std::vector<std::vector<float>> inputs, conditioned;
        std::vector<size_t> indices;
        std::vector<measurements::TechnicalCorrectionMeasurement> seedInputs;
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
            { error = "Every included response must map to a current Speaker or LFE output."; break; }
            if ((int) routingState.outputChannels[(size_t) path->routingOutputIndex].source > 3)
            { error = "System correction currently requires L, R or L+R sources. Input mapping is in Playback; output routing is in RC > Outputs."; break; }
            if (! validateSelectedTimingGroup (snapshot, entry).valid || path->sampleRate != 48000.0)
            { error = "Every included response needs valid 48 kHz timing on the same reference."; break; }
            std::vector<float> input;
            if (! measurements::prepareCorrectionInput (*path, input, error)) break;
            input = applyCorrectionEq (input, routingState.outputChannels[(size_t) path->routingOutputIndex].dsp, path->sampleRate);
            hasSub |= path->outputRole == OutputRole::lfe;
            seedInputs.push_back ({ input, path->sampleRate, path->outputRole == OutputRole::lfe });
            conditioned.push_back (path->acousticTiming.status == measurements::AcousticTimingStatus::referenceAligned
                ? input : measurements::prepareStableCorrectionConditioningCancellable (
                    input, path->sampleRate, path->validatedDirectPeakSample,
                    measurements::stableDefaultFdwCycles, error, cancelled));
            if (error.isNotEmpty()) break;
            inputs.push_back (std::move (input)); indices.push_back (i);
        }
        if (indices.empty() && error.isEmpty()) error = "Select at least one measured Speaker or LFE response.";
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
                    settings.crossoverType = path.outputRole == OutputRole::lfe ? measurements::CrossoverType::lowPass
                        : hasSub ? measurements::CrossoverType::highPass : measurements::CrossoverType::off;
                    settings.crossoverFrequencyHz = candidate.first; settings.linkwitzRileyOrder = candidate.second;
                }
                measurements::RoomCorrectionDesignPreview preview;
                preview.sourceRevision = path.analysisRevision;
                preview.appliedDelayMs = validateSelectedTimingGroup (trial, entry).selectedDelayMs;
                preview.design = measurements::designMinimumPhaseCorrectionCancellable (
                    inputs[j], path.sampleRate, settings, trial.targetCurve, path.validatedDirectPeakSample,
                    preview.appliedDelayMs, &conditioned[j], cancelled, &trial.microphoneCalibration);
                if (! preview.design.valid) { error = preview.design.error; valid = false; break; }
                preview.appliedGainDb = measurements::roomCorrectionHeadroomGainDb (preview.design,
                    routingState.outputChannels[(size_t) path.routingOutputIndex].dsp, settings.maximumBoostDb);
                if (! std::isfinite (preview.appliedGainDb))
                { error = "The combined correction EQ/FIR headroom could not be validated."; valid = false; break; }
                const auto headroomGain = std::pow (10.0, preview.appliedGainDb / 20.0);
                for (auto& x : preview.design.predictedComplex) x *= headroomGain;
                for (auto& x : preview.design.predictedDb) x += preview.appliedGainDb;
                preview.design.summary += "; output gain " + juce::String (preview.appliedGainDb, 2)
                    + " dB for combined correction EQ/FIR headroom budget";
                double penalty = 0.0; int bins = 0;
                for (size_t b = 0; b < preview.design.frequenciesHz.size() && b < preview.design.requestedFilterDb.size(); ++b)
                    if (preview.design.frequenciesHz[b] >= candidate.first / 2 && preview.design.frequenciesHz[b] <= candidate.first * 2)
                    { penalty += std::max (0.0, preview.design.requestedFilterDb[b] - settings.maximumBoostDb); ++bins; }
                boostPenalty += penalty / std::max (1, bins);
                responses.push_back (measurements::makeRoomCorrectionSystemResponse (path, preview.design,
                    routingState.outputChannels[(size_t) path.routingOutputIndex].source, preview.appliedDelayMs, preview.appliedGainDb));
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
                for (size_t b = 0; b < preview.design.filterComplex.size(); ++b)
                {
                    preview.design.filterComplex[b] *= sign;
                    preview.design.predictedComplex[b] *= sign * std::polar (1.0, -juce::MathConstants<double>::twoPi
                        * preview.design.frequenciesHz[b] * added * 0.001);
                }
                preview.design.summary += "; system delay " + juce::String (preview.appliedDelayMs, 2) + " ms"
                    + (sign < 0.0 ? "; LFE polarity inverted" : "");
            }
            bestCost = cost; bestSnapshot = std::move (trial); bestAlignment = std::move (alignment);
        }
        if (cancelled()) return jobHasFinished;
        if (! std::isfinite (bestCost) && error.isEmpty()) error = "No feasible crossover recommendation; review usable range and correction limits.";
        if (std::isfinite (bestCost))
        {
            error.clear();
            if (hasSub) bestAlignment.warning = "L/R vector average + LFE: RMS " + juce::String (bestAlignment.smoothedErrorDb, 2)
                + " dB; cancellation " + juce::String (bestAlignment.cancellationDb, 2) + " dB; "
                + juce::String (rejected) + " rejected candidate(s). " + bestAlignment.warning;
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
    RoutingState routingState;
    bool recommendCrossover;
    double searchRange;
};

void FilterDesignComponent::launchSystemDesign (bool recommend)
{
    if (workspace == nullptr || workspace->designEntriesForUi().empty()) return;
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
    previewPool.removeAllJobs (true, 0);
    previewPool.addJob (new SystemDesignJob (juce::Component::SafePointer<FilterDesignComponent> (this),
        previewGeneration, generation, snapshot, audioEngine.getRoutingState(), recommend, delaySearchSlider.getValue()), true);
    setStatus (recommend ? "Comparing actual FIR crossover candidates and system alignment..." : "Designing the complete correction set and system alignment...");
}
void FilterDesignComponent::suggestTechnicalSetup() { launchSystemDesign (true); }

void FilterDesignComponent::handleSystemDesignResult (std::uint64_t generation, std::uint64_t revision,
    measurements::RoomCorrectionWorkspace::Snapshot result, RoutingState route,
    measurements::RoomCorrectionSystemAlignment alignment, juce::String error)
{
    if (workspace == nullptr || generation != previewGeneration->load() || revision != workspace->revision()) return;
    activePreviewGeneration = 0; activeRecommendationGeneration = 0;
    if (! sameCorrectionPlant (route, audioEngine.getRoutingState()))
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
    setStatus (systemAlignment.valid ? systemAlignment.warning : "Complete correction set ready for Apply.");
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
    delaySearchSlider.onValueChange = [this] { systemAlignment = {}; previewRouting.reset(); scheduleTechnicalPreview(); };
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
        firLengthSelector.addItem (juce::String (length) + " taps", length);
    firLengthSelector.setEnabled (false);
    firLengthLabel.setText ("48 kHz FIR", juce::dontSendNotification);
    suggestButton.setComponentID ("correction-suggest");
    suggestButton.onClick = [this] { suggestTechnicalSetup(); };
    suggestButton.setTooltip (juce::String::fromUTF8("측정 응답으로 공통 기준 레벨·크로스오버·하한을 제안합니다. 이 작업공간의 기존 목표 설정을 대체하며 적용 전까지 현재 필터는 유지됩니다."));
    setFrequencyRange (correctionLowSlider, 10.0, 2000.0, 1.0); setFrequencyRange (correctionHighSlider, 20.0, 24000.0, 1.0);
    maximumBoostSlider.setRange (0.0, 18.0, 0.5);
    setFrequencyRange (crossoverFrequencySlider, 20.0, 500.0, 1.0);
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
            setStatus ("Click to place target points; drag a point and release to update. Shift-drag pans.");
        }
        else
        {
            plot.setMagnitudePointCreationCallback ({});
            setStatus ("Point placement off. Existing points can still be dragged; release to update.");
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
    if (selectedStableId.isEmpty() && selectedManualOutputIndex<0 && ! snapshot.designs.empty()) selectedStableId = snapshot.designs.front().stableId;
    if (workspace->findDesign (selectedStableId) == nullptr) selectedStableId = selectedManualOutputIndex>=0||snapshot.designs.empty() ? juce::String() : snapshot.designs.front().stableId;
    const auto selected = std::find (responseIds.begin(), responseIds.end(), selectedStableId);
    responseSelector.setSelectedId (selected != responseIds.end() ? (int) std::distance (responseIds.begin(), selected) + 1 : 0,
                                    juce::dontSendNotification);
    syncControlsFromSelectedEntry(); syncSelectedOutputHighlight (snapshot); syncTargetControls(); refreshPlot (snapshot);
    if (isShowing() && workspace->needsTechnicalSuggestion()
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
    if (entry == nullptr)
    {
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
            juce::String (s.firLength) + " taps (project)", s.firLength);
    firLengthSelector.setSelectedId (s.firLength, juce::dontSendNotification);
    refreshCorrectionCurtainBounds();
    correctionLowSlider.setValue (s.correctionLowHz, juce::dontSendNotification);
    correctionHighSlider.setValue (s.correctionHighHz, juce::dontSendNotification);
    maximumBoostSlider.setValue (s.maximumBoostDb, juce::dontSendNotification);
    crossoverSelector.setSelectedId ((int) s.crossoverType + 1, juce::dontSendNotification); crossoverFrequencySlider.setValue (s.crossoverFrequencyHz, juce::dontSendNotification);
    crossoverOrderSelector.setSelectedId (s.linkwitzRileyOrder, juce::dontSendNotification);
    const auto legacy = ! s.technicalTarget;
    upgradeLegacyButton.setButtonText ("Use technical target");
    const auto legacyVisibilityChanged = upgradeLegacyButton.isVisible() != legacy;
    upgradeLegacyButton.setVisible (legacy);
    conditioningStatusLabel.setText (
        s.conditioningMode == measurements::CorrectionConditioningMode::referenceAligned
            ? "Full response | shared timing reference | direct arrival unknown | boost protection"
            : s.technicalTarget
            ? "Minimum phase | smoothed response | boost protection | 4096 taps"
            : legacy
            ? "Legacy compatibility: " + smoothingModeLabel (s.smoothingMode)
                  + ", -" + juce::String (s.maximumCutDb, 1) + " dB cut floor"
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
        setStatus ("Manual point: " + error);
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
        setStatus ("Target point: " + error);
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
        setStatus ("Manual point: " + error);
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
        setStatus ("Manual point: " + error);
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
        setStatus ("Target point: " + error);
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
        "Target point changed. Generate Preview to review the updated correction.");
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
            ? "Calculating remaining responses..."
            : batchPreviewError.isNotEmpty() ? "Preview failed: " + batchPreviewError
            : previewValid
            ? "Preview ready. Apply will revalidate measurement timing and output topology."
            : "Preview failed: " + (previewError.isNotEmpty()
                                         ? previewError
                                         : juce::String ("The correction designer returned no usable FIR.")));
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
            path->sampleRate, entry->preview->appliedDelayMs, path->stableLabel });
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
                    safe->setStatus ("FIR exported: " + selectedFile.getFileName()
                        + ". Alignment delay " + juce::String (snapshot->alignmentDelayMs, 3)
                        + " ms is metadata only; configure it separately in the destination processor.");
                else
                    safe->setStatus ("FIR export failed: " + error);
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
    if (workspace == nullptr || ! callbacks.currentOutputTopology) { setStatus (juce::String::fromUTF8("현재 출력 구성을 사용할 수 없습니다.")); return; }
    const auto topology = callbacks.currentOutputTopology();
    if (! topology || topology->sampleRate <= 0.0) { setStatus (juce::String::fromUTF8("현재 출력 구성을 사용할 수 없습니다.")); return; }
    if (! previewRouting || systemAlignmentRevision != workspace->revision()
        || ! sameCorrectionPlant (*previewRouting, audioEngine.getRoutingState()))
    { setStatus ("System measurements, correction EQ or routing changed. Generate Preview again."); return; }
    const auto snapshot = workspace->snapshot();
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
        { setStatus ("A measurement no longer matches the current outputs or listening position."); return; }
        const auto timing = validateSelectedTimingGroup (snapshot, entry);
        if (! timing.valid) { setStatus (timing.error); return; }
        candidates.push_back ({ path->routingOutputIndex, path->outputRole, path->capturedOutputChannelCount,
            path->capturedOutputRoles, path->sampleRate, entry.preview->design.sampleRate, path->acousticTiming,
            path->analysisRevision, entry.preview->sourceRevision, entry.preview->appliedDelayMs,
            entry.preview->design.valid, entry.restrictedRoleAuthorised });
        included.push_back (&entry);
    }
    const auto validation = measurements::validateRoomCorrectionApplyCandidates (candidates, *topology);
    if (! validation.valid) { setStatus (validation.error); return; }
    const auto directory = appStateStore.getSharedFilterDirectory();
    if (! directory.createDirectory()) { setStatus ("Could not create the shared filter directory."); return; }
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
        { cleanup(); setStatus (error.isNotEmpty() ? error : "Could not publish a correction FIR."); return; }
        request.channels.push_back ({ path.routingOutputIndex, finalFile.getFullPathName(), preview.appliedDelayMs,
            preview.design.summary, path.outputRole, false, false, entry->stableId,
            path.stableLabel.isNotEmpty() ? path.stableLabel : entry->stableId,
            path.analysisRevision, preview.sourceRevision, preview.appliedGainDb });
    }
    if (! measurements::writeRoomCorrectionApplyRequest (measurements::pendingRoomCorrectionRequestFile (directory), request, error))
    { cleanup(); setStatus (error); return; }
    workspace->stageApply (request.requestId, snapshot);
    routing.noteRoomCorrectionApplyPending (request); hardwareOutputStrip.refreshFromRouting();
    setStatus ("Correction set pending for " + juce::String ((int) included.size())
        + " outputs. Applied appears after the audio runtime confirms the entire set.");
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
                entry.stableId == selectedStableId ? "Measured" : correctionResponseLabel (*path),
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
            add ("target", "Legacy target", juce::Colour (0xff6fbf73), std::move (target), snapshot.revision);
        else
        {
            const auto activeType = selectedEntry->settings.crossoverType;
            if (activeType == measurements::CrossoverType::off)
                add ("target-flat", "Target (no crossover)", juce::Colour (0xff6fbf73), std::move (target), snapshot.revision);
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
                         + (active ? " target (selected)" : " target (comparison)"),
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
        add ("filter", "Correction FIR", juce::Colour (0xffe1a34e),
             magnitudeFromComplex (
                 design.frequenciesHz, design.filterComplex),
             selectedEntry->preview->sourceRevision);
        add ("predicted", "Predicted", juce::Colour (0xffd45d7a),
             magnitudeFromComplex (
                 design.frequenciesHz, design.predictedComplex),
             selectedEntry->preview->sourceRevision);
        if (selectedEntry->settings.conditioningMode == measurements::CorrectionConditioningMode::stable
            && ! design.designConditionedDb.empty())
            add ("stable-conditioned", "Stable conditioned", juce::Colour (0xff7c84cf),
                 magnitudeFromDb (design.frequenciesHz, design.designConditionedDb),
                 selectedEntry->preview->sourceRevision);
    }
    if (systemAlignment.valid && systemAlignmentRevision == snapshot.revision)
    {
        add ("system-main", "L/R vector average", juce::Colour (0xff70b8dd),
             magnitudeFromComplex (systemAlignment.frequenciesHz, systemAlignment.mainAverage), snapshot.revision);
        add ("system-sub", "LFE group", juce::Colour (0xffb99fe8),
             magnitudeFromComplex (systemAlignment.frequenciesHz, systemAlignment.subwoofer), snapshot.revision);
        add ("system-sum", "L/R average + LFE", juce::Colour (0xffe8dc70),
             magnitudeFromComplex (systemAlignment.frequenciesHz, systemAlignment.combined), snapshot.revision);
        add ("system-left", "Left + LFE", juce::Colour (0xff81c995),
             magnitudeFromComplex (systemAlignment.frequenciesHz, systemAlignment.leftCombined), snapshot.revision);
        add ("system-right", "Right + LFE", juce::Colour (0xffd796aa),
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
        "Low",
        selectedEntry->settings.correctionLowHz,
        std::nullopt,
        juce::Colour (0xffd59b45)
    });
    handles.push_back ({
        "curtain-high",
        "High",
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
        handles.push_back ({ "technical-level", "Level",
            type == measurements::CrossoverType::highPass ? frequency * 3.0 : std::max (10.0, frequency / 3.0),
            level, juce::Colour (0xff6fbf73), true });
        if (type != measurements::CrossoverType::off)
        {
            handles.push_back ({ "technical-crossover", "Crossover", frequency, std::nullopt, juce::Colour (0xff36a8b5) });
            const auto slopeFrequency = type == measurements::CrossoverType::highPass ? frequency / 2.0 : frequency * 2.0;
            handles.push_back ({ "technical-order", "Slope", slopeFrequency,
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
        applyButton.setButtonText ("Apply system");
        setActionAvailability (false, "Select a measured output.",
                               false, "Select a measured output.");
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
        ? "Export the selected preview as float32 mono FIR WAV. Alignment delay is recorded as metadata, not baked into samples."
        : juce::String::fromUTF8("FIR을 내보내기 전에 현재 설정의 유효한 미리 보기를 생성하세요."));
    const auto outputIndex = path != nullptr ? path->routingOutputIndex : -1;
    hardwareOutputStrip.setHighlightedOutputIndex (outputIndex>=0?outputIndex:selectedManualOutputIndex);
    if (outputIndex >= 0)
    {
        const auto identity=routing.getHardwareOutputIdentity(outputIndex);
        const auto outputName = identity.target+juce::String::fromUTF8 (" · ")+identity.hardware;
        generatePreviewButton.setButtonText (entry != nullptr && entry->settings.technicalTarget ? "Preview responses" : "Preview " + outputName);
        applyButton.setButtonText ("Apply system");
    }
    else
    {
        generatePreviewButton.setButtonText (juce::String::fromUTF8("미리 보기"));
        applyButton.setButtonText ("Apply system");
    }

    if (entry == nullptr || path == nullptr || outputIndex < 0)
    {
        setActionAvailability (false, "Select a measured output.",
                               false, "Select a measured output.");
        return;
    }

    if (path->sampleRate != 48000.0)
    {
        setActionAvailability (false, "Remeasure at 48 kHz to design correction.", false,
            "SPARC DSP operates at 48 kHz. This stored measurement uses another sample rate.");
        return;
    }
    const auto previewInProgress = activePreviewGeneration != 0
                                && activePreviewGeneration == previewGeneration->load();
    if (previewInProgress)
    {
        setActionAvailability (false, "A preview is being generated.",
                               false, "Wait for the current preview to finish.");
        return;
    }

    const auto timing = validateSelectedTimingGroup (measurements, designs, *entry);
    if (! targetCurveInitialised)
    {
        setActionAvailability (false, "Set the shared target curve before generating a preview.",
                               false, "Set the shared target curve and generate a preview first.");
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
                               "Include all Speaker and LFE outputs before applying the system.");
        return;
    }
    if (! entry->preview)
    {
        setActionAvailability (true, {}, false,
                               "Generate a preview before applying correction.");
        return;
    }
    if (! entry->preview->design.valid)
    {
        setActionAvailability (true, {}, false,
                               "The current preview is invalid. Generate Preview again.");
        return;
    }
    if (entry->preview->sourceRevision != path->analysisRevision)
    {
        setActionAvailability (true, {}, false,
                               "The preview is out of date. Generate Preview again.");
        return;
    }
    if (! previewRouting || systemAlignmentRevision != workspace->revision()
        || ! sameCorrectionPlant (*previewRouting, audioEngine.getRoutingState()))
    {
        setActionAvailability (true, {}, false,
                               "Timing changed since Preview. Generate Preview again.");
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
    const auto validation = measurements::validateRoomCorrectionApplyCandidates (
        candidates, *topology);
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
        previewEnabled ? "Generate FIR previews and alignment for the included outputs."
                       : previewReason);
    applyButton.setTooltip (
        applyEnabled ? "Apply all included outputs as one correction set. Routing validates the live topology before installation."
                     : applyReason);

    if (! previewEnabled)
        setStatus ("Preview unavailable: " + previewReason);
    else if (! applyEnabled)
        setStatus ("Apply unavailable: " + applyReason);
    else
        setStatus (juce::String::fromUTF8("미리 보기 적용 준비 완료. 설치 전에 실제 출력 구성을 검증합니다."));
}

void FilterDesignComponent::setStatus (juce::String text) { statusLabel.setText (std::move (text), juce::dontSendNotification); }
} // namespace xtc
