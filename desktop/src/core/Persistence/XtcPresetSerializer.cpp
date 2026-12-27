#include "PresetNumbers.h"
#include "XtcPresetSerializer.h"
#include "SharedTrackingSettingsSerializer.h"
#include "GeneratorSettingsSerializer.h"
#include "Xtc/XtcModeIds.h"

namespace xtc::persistence
{
namespace
{
bool validXtcNumbers (const juce::DynamicObject& object)
{
    return detail::validPresetNumbers (object,
        { "outputGainDb", "bypassGainOffsetDb", "trGainOffsetDb", "designFdwCycles", "designTimeWindowMs",
          "speakerResponseCeilingDb", "publicStaticMaximumColorationDb",
          "publicStaticMinimumRegularizationDb", "publicStaticZeroTargetTransitionHz",
          "publicStaticZeroTargetHighCutoffHz", "publicStaticConditionLimitTopPercent",
          "staticPhaseFreedomLowCutoffHz", "staticPhaseFreedomHighCutoffHz",
          "staticDirectPhaseFreedomDegrees", "staticCrossPhaseFreedomDegrees",
          "adaptiveWindowMs", "adaptiveHopMs", "searchAWeight", "searchCWeight",
          "searchDWeight", "searchContinuityWeight", "searchRGridFloorDb",
          "searchRGridStepDb", "searchBetaGridFloorDb", "searchBetaGridCeilingDb",
          "searchBetaGridStepDb", "searchMaxColorationDb", "searchMaxDirectDeviationDb",
          "searchCoarseMagnitudeJumpDb", "searchCoarsePhaseJumpDegrees",
          "searchFineMagnitudeJumpDb", "searchFinePhaseJumpDegrees",
          "searchRiskSegmentFractionPercent", "searchBaseCorridorRDb",
          "searchBaseCorridorBetaDb", "searchRiskCorridorRDb", "searchRiskCorridorBetaDb" },
        { "version", "xtcModeIndex", "filterLength", "designMeasurementConditioningModeIndex",
          "sharedDummySymmetrizeReferenceIndex", "sharedDummyElevationAngleDeg",
          "sharedDummyIpsilateralAngleDeg", "sharedDummyContralateralAngleDeg",
          "sharedDummyCrossEarItdOffsetUs", "publicStaticSolverRegularizationIndex",
          "designDelaySamples", "searchRCouplingModeIndex", "searchBetaCandidateModeIndex",
          "searchBeamWidth", "searchTopK", "searchPreferredPathIndex" },
        "residualCrossTargetBandsDb");
}

constexpr int publicStaticResidualSolveModeOptimalIdentityId = 4;
}

juce::String serialiseXtcPresets (const std::vector<XtcPreset>& presets)
{
    juce::Array<juce::var> presetArray;

    for (const auto& preset : presets)
    {
        if (preset.filterLength <= 0 || !generation::valid (preset.generator)) continue;
        auto object = std::make_unique<juce::DynamicObject>();
        object->setProperty ("generator", serialiseGeneratorSettings (preset.generator));
        object->setProperty ("version", preset.version);
        object->setProperty ("xtcModeIndex", preset.xtcModeIndex);
        object->setProperty ("name", preset.name);
        object->setProperty ("outputGainDb", preset.outputGainDb);
        object->setProperty ("bypassGainOffsetDb", preset.bypassGainOffsetDb);
        object->setProperty ("trGainOffsetDb", preset.trGainOffsetDb);
        object->setProperty ("filterLength", preset.filterLength);
        object->setProperty ("designMeasurementConditioningModeIndex", preset.designMeasurementConditioningModeIndex);
        object->setProperty ("designFdwEnabled", preset.designFdwEnabled);
        object->setProperty ("designFdwCycles", preset.designFdwCycles);
        object->setProperty ("designTimeWindowMs", preset.designTimeWindowMs);
        object->setProperty ("averageLeftRightItdForDesign", preset.averageLeftRightItdForDesign);
        object->setProperty ("headModelItdCorrection", preset.headModelItdCorrection);
        object->setProperty ("speakerResponseCeilingDb", preset.speakerResponseCeilingDb);
        object->setProperty ("publicStaticMaximumColorationDb", preset.publicStaticMaximumColorationDb);
        object->setProperty ("publicStaticMinimumRegularizationDb",
                             preset.publicStaticMinimumRegularizationDb);
        object->setProperty ("publicStaticResidualSolveModeIndex", publicStaticResidualSolveModeOptimalIdentityId);
        object->setProperty ("publicStaticZeroTargetTransitionHz", preset.publicStaticZeroTargetTransitionHz);
        object->setProperty ("publicStaticZeroTargetHighCutoffHz", preset.publicStaticZeroTargetHighCutoffHz);
        object->setProperty ("publicStaticConditionLimitTopPercent", preset.publicStaticConditionLimitTopPercent);
        object->setProperty ("sharedDummySymmetrizeReferenceIndex", preset.sharedDummySymmetrizeReferenceIndex);
        object->setProperty ("sharedDummyElevationAngleDeg", preset.sharedDummyElevationAngleDeg);
        object->setProperty ("sharedDummyIpsilateralAngleDeg", preset.sharedDummyIpsilateralAngleDeg);
        object->setProperty ("sharedDummyContralateralAngleDeg", preset.sharedDummyContralateralAngleDeg);
        object->setProperty ("sharedDummyCrossEarItdOffsetUs", preset.sharedDummyCrossEarItdOffsetUs);
        object->setProperty ("sharedTrackingGeometry", serialiseSharedTrackingSettings (preset.sharedTrackingSettings));
        object->setProperty ("publicStaticSolverRegularizationIndex", preset.publicStaticSolverRegularizationIndex);
        object->setProperty ("staticPhaseFreedomEnabled", preset.staticPhaseFreedomEnabled);
        object->setProperty ("staticPhaseFreedomLowCutoffHz", preset.staticPhaseFreedomLowCutoffHz);
        object->setProperty ("staticPhaseFreedomHighCutoffHz", preset.staticPhaseFreedomHighCutoffHz);
        object->setProperty ("staticDirectPhaseFreedomDegrees", preset.staticDirectPhaseFreedomDegrees);
        object->setProperty ("staticCrossPhaseFreedomDegrees", preset.staticCrossPhaseFreedomDegrees);
        object->setProperty ("adaptiveWindowMs", preset.adaptiveWindowMs);
        object->setProperty ("adaptiveHopMs", preset.adaptiveHopMs);
        object->setProperty ("designDelaySamples", preset.designDelaySamples);
        juce::Array<juce::var> residualTargetArray;
        for (const auto valueDb : preset.residualCrossTargetBandsDb)
            residualTargetArray.add (valueDb);
        object->setProperty ("residualCrossTargetBandsDb", residualTargetArray);
        object->setProperty ("searchAWeight", preset.searchAWeight);
        object->setProperty ("searchCWeight", preset.searchCWeight);
        object->setProperty ("searchDWeight", preset.searchDWeight);
        object->setProperty ("searchContinuityWeight", preset.searchContinuityWeight);
        object->setProperty ("searchRGridFloorDb", preset.searchRGridFloorDb);
        object->setProperty ("searchRGridStepDb", preset.searchRGridStepDb);
        object->setProperty ("searchBetaGridFloorDb", preset.searchBetaGridFloorDb);
        object->setProperty ("searchBetaGridCeilingDb", preset.searchBetaGridCeilingDb);
        object->setProperty ("searchBetaGridStepDb", preset.searchBetaGridStepDb);
        object->setProperty ("searchRCouplingModeIndex", preset.searchRCouplingModeIndex);
        object->setProperty ("searchBetaCandidateModeIndex", preset.searchBetaCandidateModeIndex);
        object->setProperty ("searchMaxColorationDb", preset.searchMaxColorationDb);
        object->setProperty ("searchMaxDirectDeviationDb", preset.searchMaxDirectDeviationDb);
        object->setProperty ("searchBeamWidth", preset.searchBeamWidth);
        object->setProperty ("searchTopK", preset.searchTopK);
        object->setProperty ("searchPreferredPathIndex", preset.searchPreferredPathIndex);
        object->setProperty ("searchCoarseMagnitudeJumpDb", preset.searchCoarseMagnitudeJumpDb);
        object->setProperty ("searchCoarsePhaseJumpDegrees", preset.searchCoarsePhaseJumpDegrees);
        object->setProperty ("searchFineMagnitudeJumpDb", preset.searchFineMagnitudeJumpDb);
        object->setProperty ("searchFinePhaseJumpDegrees", preset.searchFinePhaseJumpDegrees);
        object->setProperty ("searchRiskSegmentFractionPercent", preset.searchRiskSegmentFractionPercent);
        object->setProperty ("searchBaseCorridorRDb", preset.searchBaseCorridorRDb);
        object->setProperty ("searchBaseCorridorBetaDb", preset.searchBaseCorridorBetaDb);
        object->setProperty ("searchRiskCorridorRDb", preset.searchRiskCorridorRDb);
        object->setProperty ("searchRiskCorridorBetaDb", preset.searchRiskCorridorBetaDb);
        if (validXtcNumbers (*object))
            presetArray.add (juce::var (object.release()));
    }

    return juce::JSON::toString (juce::var (presetArray));
}

std::vector<XtcPreset> deserialiseXtcPresets (const juce::String& json)
{
    std::vector<XtcPreset> presets;
    const auto parsed = juce::JSON::parse (json);
    auto* array = parsed.getArray();
    if (array == nullptr)
        return presets;

    presets.reserve ((size_t) array->size());

    for (const auto& value : *array)
    {
        auto* object = value.getDynamicObject();
        if (object == nullptr)
            continue;

        if (!validXtcNumbers (*object)) continue;
        XtcPreset preset;
        preset.generator = legacyGeneratorSettings();
        if (object->hasProperty ("generator")
            && !deserialiseGeneratorSettings (object->getProperty ("generator"), preset.generator)) continue;
        preset.version = object->hasProperty ("version") ? (int) object->getProperty ("version") : preset.version;
        preset.xtcModeIndex = object->hasProperty ("xtcModeIndex")
            ? (int) object->getProperty ("xtcModeIndex")
            : (preset.version < 3 ? xtc_mode::defaultLegacyPresetMode() : preset.xtcModeIndex);
        preset.name = object->getProperty ("name").toString().trim();
        preset.outputGainDb = object->hasProperty ("outputGainDb") ? (double) object->getProperty ("outputGainDb") : preset.outputGainDb;
        preset.bypassGainOffsetDb = object->hasProperty ("bypassGainOffsetDb") ? (double) object->getProperty ("bypassGainOffsetDb") : preset.bypassGainOffsetDb;
        preset.trGainOffsetDb = object->hasProperty ("trGainOffsetDb") ? (double) object->getProperty ("trGainOffsetDb") : 0.0;
        preset.filterLength = object->hasProperty ("filterLength") ? (int) object->getProperty ("filterLength") : preset.filterLength;
        if (preset.filterLength <= 0) continue;
        preset.designMeasurementConditioningModeIndex = object->hasProperty ("designMeasurementConditioningModeIndex")
            ? (int) object->getProperty ("designMeasurementConditioningModeIndex")
            : ((object->hasProperty ("designFdwEnabled") ? (bool) object->getProperty ("designFdwEnabled") : preset.designFdwEnabled)
                   ? conditioningModeComboId (BrirConditioningMode::fdw)
                   : conditioningModeComboId (BrirConditioningMode::original));
        preset.designFdwEnabled = object->hasProperty ("designFdwEnabled") ? (bool) object->getProperty ("designFdwEnabled") : preset.designFdwEnabled;
        preset.designFdwCycles = object->hasProperty ("designFdwCycles") ? (double) object->getProperty ("designFdwCycles") : preset.designFdwCycles;
        preset.designTimeWindowMs = object->hasProperty ("designTimeWindowMs") ? (double) object->getProperty ("designTimeWindowMs") : preset.designTimeWindowMs;
        // Legacy useMonoBrirForDesign is intentionally ignored: preserve all four measured paths.
        preset.averageLeftRightItdForDesign = object->hasProperty ("averageLeftRightItdForDesign") ? (bool) object->getProperty ("averageLeftRightItdForDesign") : preset.averageLeftRightItdForDesign;
        preset.headModelItdCorrection = object->hasProperty ("headModelItdCorrection") && (bool) object->getProperty ("headModelItdCorrection");
        preset.speakerResponseCeilingDb = object->hasProperty ("speakerResponseCeilingDb") ? (double) object->getProperty ("speakerResponseCeilingDb") : preset.speakerResponseCeilingDb;
        preset.publicStaticMaximumColorationDb = object->hasProperty ("publicStaticMaximumColorationDb") ? (double) object->getProperty ("publicStaticMaximumColorationDb") : preset.publicStaticMaximumColorationDb;
        preset.publicStaticMinimumRegularizationDb = object->hasProperty ("publicStaticMinimumRegularizationDb")
            ? (double) object->getProperty ("publicStaticMinimumRegularizationDb")
            : preset.publicStaticMinimumRegularizationDb;
        preset.publicStaticResidualSolveModeIndex = publicStaticResidualSolveModeOptimalIdentityId;
        preset.publicStaticZeroTargetTransitionHz = object->hasProperty ("publicStaticZeroTargetTransitionHz") ? (double) object->getProperty ("publicStaticZeroTargetTransitionHz") : preset.publicStaticZeroTargetTransitionHz;
        preset.publicStaticZeroTargetHighCutoffHz = object->hasProperty ("publicStaticZeroTargetHighCutoffHz") ? (double) object->getProperty ("publicStaticZeroTargetHighCutoffHz") : preset.publicStaticZeroTargetHighCutoffHz;
        preset.publicStaticConditionLimitTopPercent = object->hasProperty ("publicStaticConditionLimitTopPercent") ? (double) object->getProperty ("publicStaticConditionLimitTopPercent") : preset.publicStaticConditionLimitTopPercent;
        preset.sharedDummySymmetrizeReferenceIndex = object->hasProperty ("sharedDummySymmetrizeReferenceIndex") ? (int) object->getProperty ("sharedDummySymmetrizeReferenceIndex") : preset.sharedDummySymmetrizeReferenceIndex;
        preset.sharedDummyElevationAngleDeg = object->hasProperty ("sharedDummyElevationAngleDeg") ? (int) object->getProperty ("sharedDummyElevationAngleDeg") : preset.sharedDummyElevationAngleDeg;
        preset.sharedDummyIpsilateralAngleDeg = object->hasProperty ("sharedDummyIpsilateralAngleDeg") ? (int) object->getProperty ("sharedDummyIpsilateralAngleDeg") : preset.sharedDummyIpsilateralAngleDeg;
        preset.sharedDummyContralateralAngleDeg = object->hasProperty ("sharedDummyContralateralAngleDeg") ? (int) object->getProperty ("sharedDummyContralateralAngleDeg") : preset.sharedDummyContralateralAngleDeg;
        preset.sharedDummyCrossEarItdOffsetUs = object->hasProperty ("sharedDummyCrossEarItdOffsetUs") ? (int) object->getProperty ("sharedDummyCrossEarItdOffsetUs") : preset.sharedDummyCrossEarItdOffsetUs;
        preset.sharedTrackingSettings = deserialiseSharedTrackingSettings (object->getProperty ("sharedTrackingGeometry"));
        preset.publicStaticSolverRegularizationIndex = object->hasProperty ("publicStaticSolverRegularizationIndex") ? (int) object->getProperty ("publicStaticSolverRegularizationIndex") : preset.publicStaticSolverRegularizationIndex;
        preset.staticPhaseFreedomEnabled = object->hasProperty ("staticPhaseFreedomEnabled") ? (bool) object->getProperty ("staticPhaseFreedomEnabled") : preset.staticPhaseFreedomEnabled;
        preset.staticPhaseFreedomLowCutoffHz = object->hasProperty ("staticPhaseFreedomLowCutoffHz") ? (double) object->getProperty ("staticPhaseFreedomLowCutoffHz") : preset.staticPhaseFreedomLowCutoffHz;
        preset.staticPhaseFreedomHighCutoffHz = object->hasProperty ("staticPhaseFreedomHighCutoffHz") ? (double) object->getProperty ("staticPhaseFreedomHighCutoffHz") : preset.staticPhaseFreedomHighCutoffHz;
        preset.staticDirectPhaseFreedomDegrees = object->hasProperty ("staticDirectPhaseFreedomDegrees") ? (double) object->getProperty ("staticDirectPhaseFreedomDegrees") : preset.staticDirectPhaseFreedomDegrees;
        preset.staticCrossPhaseFreedomDegrees = object->hasProperty ("staticCrossPhaseFreedomDegrees") ? (double) object->getProperty ("staticCrossPhaseFreedomDegrees") : preset.staticCrossPhaseFreedomDegrees;
        preset.adaptiveWindowMs = object->hasProperty ("adaptiveWindowMs") ? (double) object->getProperty ("adaptiveWindowMs") : preset.adaptiveWindowMs;
        preset.adaptiveHopMs = object->hasProperty ("adaptiveHopMs") ? (double) object->getProperty ("adaptiveHopMs") : preset.adaptiveHopMs;
        preset.designDelaySamples = object->hasProperty ("designDelaySamples") ? (int) object->getProperty ("designDelaySamples") : preset.designDelaySamples;
        if (object->hasProperty ("residualCrossTargetBandsDb"))
        {
            if (const auto* targetBands = object->getProperty ("residualCrossTargetBandsDb").getArray())
            {
                preset.residualCrossTargetBandsDb.clear();
                preset.residualCrossTargetBandsDb.reserve ((size_t) targetBands->size());
                for (const auto& bandDb : *targetBands)
                    preset.residualCrossTargetBandsDb.push_back ((double) bandDb);
            }
        }
        preset.searchAWeight = object->hasProperty ("searchAWeight") ? (double) object->getProperty ("searchAWeight") : preset.searchAWeight;
        preset.searchCWeight = object->hasProperty ("searchCWeight") ? (double) object->getProperty ("searchCWeight") : preset.searchCWeight;
        preset.searchDWeight = object->hasProperty ("searchDWeight") ? (double) object->getProperty ("searchDWeight") : preset.searchDWeight;
        preset.searchContinuityWeight = object->hasProperty ("searchContinuityWeight") ? (double) object->getProperty ("searchContinuityWeight") : preset.searchContinuityWeight;
        preset.searchRGridFloorDb = object->hasProperty ("searchRGridFloorDb") ? (double) object->getProperty ("searchRGridFloorDb") : preset.searchRGridFloorDb;
        preset.searchRGridStepDb = object->hasProperty ("searchRGridStepDb") ? (double) object->getProperty ("searchRGridStepDb") : preset.searchRGridStepDb;
        preset.searchBetaGridFloorDb = object->hasProperty ("searchBetaGridFloorDb") ? (double) object->getProperty ("searchBetaGridFloorDb") : preset.searchBetaGridFloorDb;
        preset.searchBetaGridCeilingDb = object->hasProperty ("searchBetaGridCeilingDb") ? (double) object->getProperty ("searchBetaGridCeilingDb") : preset.searchBetaGridCeilingDb;
        preset.searchBetaGridStepDb = object->hasProperty ("searchBetaGridStepDb") ? (double) object->getProperty ("searchBetaGridStepDb") : preset.searchBetaGridStepDb;
        preset.searchRCouplingModeIndex = object->hasProperty ("searchRCouplingModeIndex") ? (int) object->getProperty ("searchRCouplingModeIndex") : preset.searchRCouplingModeIndex;
        preset.searchBetaCandidateModeIndex = object->hasProperty ("searchBetaCandidateModeIndex") ? (int) object->getProperty ("searchBetaCandidateModeIndex") : preset.searchBetaCandidateModeIndex;
        preset.searchMaxColorationDb = object->hasProperty ("searchMaxColorationDb") ? (double) object->getProperty ("searchMaxColorationDb") : preset.searchMaxColorationDb;
        preset.searchMaxDirectDeviationDb = object->hasProperty ("searchMaxDirectDeviationDb") ? (double) object->getProperty ("searchMaxDirectDeviationDb") : preset.searchMaxDirectDeviationDb;
        preset.searchBeamWidth = object->hasProperty ("searchBeamWidth") ? (int) object->getProperty ("searchBeamWidth") : preset.searchBeamWidth;
        preset.searchTopK = object->hasProperty ("searchTopK") ? (int) object->getProperty ("searchTopK") : preset.searchTopK;
        preset.searchPreferredPathIndex = object->hasProperty ("searchPreferredPathIndex") ? (int) object->getProperty ("searchPreferredPathIndex") : preset.searchPreferredPathIndex;
        preset.searchCoarseMagnitudeJumpDb = object->hasProperty ("searchCoarseMagnitudeJumpDb") ? (double) object->getProperty ("searchCoarseMagnitudeJumpDb") : preset.searchCoarseMagnitudeJumpDb;
        preset.searchCoarsePhaseJumpDegrees = object->hasProperty ("searchCoarsePhaseJumpDegrees") ? (double) object->getProperty ("searchCoarsePhaseJumpDegrees") : preset.searchCoarsePhaseJumpDegrees;
        preset.searchFineMagnitudeJumpDb = object->hasProperty ("searchFineMagnitudeJumpDb") ? (double) object->getProperty ("searchFineMagnitudeJumpDb") : preset.searchFineMagnitudeJumpDb;
        preset.searchFinePhaseJumpDegrees = object->hasProperty ("searchFinePhaseJumpDegrees") ? (double) object->getProperty ("searchFinePhaseJumpDegrees") : preset.searchFinePhaseJumpDegrees;
        preset.searchRiskSegmentFractionPercent = object->hasProperty ("searchRiskSegmentFractionPercent") ? (double) object->getProperty ("searchRiskSegmentFractionPercent") : preset.searchRiskSegmentFractionPercent;
        preset.searchBaseCorridorRDb = object->hasProperty ("searchBaseCorridorRDb") ? (double) object->getProperty ("searchBaseCorridorRDb") : preset.searchBaseCorridorRDb;
        preset.searchBaseCorridorBetaDb = object->hasProperty ("searchBaseCorridorBetaDb") ? (double) object->getProperty ("searchBaseCorridorBetaDb") : preset.searchBaseCorridorBetaDb;
        preset.searchRiskCorridorRDb = object->hasProperty ("searchRiskCorridorRDb") ? (double) object->getProperty ("searchRiskCorridorRDb") : preset.searchRiskCorridorRDb;
        preset.searchRiskCorridorBetaDb = object->hasProperty ("searchRiskCorridorBetaDb") ? (double) object->getProperty ("searchRiskCorridorBetaDb") : preset.searchRiskCorridorBetaDb;

        if (preset.name.isNotEmpty())
            presets.push_back (std::move (preset));
    }

    return presets;
}
} // namespace xtc::persistence
