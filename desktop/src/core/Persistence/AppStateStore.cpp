#include "UxLabProfile.h"
#include "AppStateStore.h"
#include "AppPaths.h"
#include "FormulaPresetSerializer.h"
#include "RoutingPresetSerializer.h"
#include "RoutingStateSerializer.h"
#include "XtcPresetSerializer.h"
#include "SharedTrackingSettingsSerializer.h"
#include "GeneratorSettingsSerializer.h"

#include <cmath>
#include <limits>

namespace xtc
{
namespace
{
constexpr auto keyGenerator = "xtcGenerator";
constexpr auto keyBaseBetaDb = "baseBetaDb";
constexpr auto keyXtcModeSchemaVersion = "xtcModeSchemaVersion";
constexpr auto keyXtcModeIndex = "xtcModeIndex";
constexpr auto keyAmplitudeFreedom = "amplitudeFreedom";
constexpr auto keyOutputGainDb = "outputGainDb";
constexpr auto keyBypassGainOffsetDb = "bypassGainOffsetDb";
constexpr auto keyTrGainOffsetDb = "trGainOffsetDb";
constexpr auto keyXtcBypassed = "xtcBypassed";
// Detection only: a profile containing just this retired key is still a legacy profile.
constexpr auto keyLegacyPrivateV2GammaDb = "privateV2GammaDb";
constexpr auto keyBetaExpression = "betaExpression";
constexpr auto keyFilterLength = "filterLength";
constexpr auto keyNormaliseFirs = "normaliseFirs";
constexpr auto keyMuteLeft = "muteLeft";
constexpr auto keyMuteRight = "muteRight";
constexpr auto keyDesignMeasurementConditioningModeIndex = "designMeasurementConditioningModeIndex";
constexpr auto keyDesignFdwEnabled = "designFdwEnabled";
constexpr auto keyDesignFdwCycles = "designFdwCycles";
constexpr auto keyDesignTimeWindowMs = "designTimeWindowMs";
constexpr auto keyHeadModelItdCorrection = "headModelItdCorrection";
constexpr auto keyAverageLeftRightItdForDesign = "averageLeftRightItdForDesign";
constexpr auto keySpeakerResponseCeilingDb = "speakerResponseCeilingDb";
constexpr auto keyPublicStaticMaximumColorationDb = "publicStaticMaximumColorationDb";
constexpr auto keyPublicStaticMinimumRegularizationDb = "publicStaticMinimumRegularizationDb";
constexpr auto keySharedDummySymmetrizeReferenceIndex = "sharedDummySymmetrizeReferenceIndex";
constexpr auto keySharedDummyElevationAngleDeg = "sharedDummyElevationAngleDeg";
constexpr auto keySharedDummyIpsilateralAngleDeg = "sharedDummyIpsilateralAngleDeg";
constexpr auto keySharedDummyContralateralAngleDeg = "sharedDummyContralateralAngleDeg";
constexpr auto keySharedDummyCrossEarItdOffsetUs = "sharedDummyCrossEarItdOffsetUs";
constexpr auto keyPublicStaticSolverRegularizationIndex = "publicStaticSolverRegularizationIndex";
constexpr auto keyStaticPhaseFreedomEnabled = "staticPhaseFreedomEnabled";
constexpr auto keyStaticPhaseFreedomLowCutoffHz = "staticPhaseFreedomLowCutoffHz";
constexpr auto keyStaticPhaseFreedomHighCutoffHz = "staticPhaseFreedomHighCutoffHz";
constexpr auto keyStaticDirectPhaseFreedomDegrees = "staticDirectPhaseFreedomDegrees";
constexpr auto keyStaticCrossPhaseFreedomDegrees = "staticCrossPhaseFreedomDegrees";
constexpr auto keyAdaptiveWindowMs = "adaptiveWindowMs";
constexpr auto keyAdaptiveHopMs = "adaptiveHopMs";
constexpr auto keyDesignDelaySamples = "designDelaySamples";
constexpr auto keyTopLevelTabLayoutVersion = "topLevelTabLayoutVersion";
constexpr auto keySelectedTopLevelTabIndex = "selectedTopLevelTabIndex";
constexpr auto keySelectedXtcSubTabIndex = "selectedXtcSubTabIndex";
constexpr auto keySelectedTabIndex = "selectedTabIndex";
constexpr auto keyProcessorPhysicalCaptureDeviceId = "processorPhysicalCaptureDeviceId";
constexpr auto keyProcessorInputSourceModeIndex = "processorInputSourceModeIndex";
constexpr auto keyProcessorLoopbackDeviceId = "processorLoopbackDeviceId";
constexpr auto keyProcessorLoopbackTargetLatencyMs = "processorLoopbackTargetLatencyMs";
constexpr auto keyHeadTrackingEnabled = "headTrackingEnabled";
constexpr auto keyHeadTrackingOpenTrackPort = "headTrackingOpenTrackPort";
constexpr auto keyHeadTrackingStaleTimeoutMs = "headTrackingStaleTimeoutMs";
constexpr auto keyHeadTrackingInputSourceId = "headTrackingInputSourceId";
constexpr auto keyHeadTrackingWebcamCameraIndex = "headTrackingWebcamCameraIndex";
constexpr auto keyHeadTrackingWebcamCameraName = "headTrackingWebcamCameraName";
constexpr auto keyHeadTrackingWebcamHelperExecutableOverride = "headTrackingWebcamHelperExecutableOverride";
constexpr auto keyHeadTrackingWebcamRequestedFps = "headTrackingWebcamRequestedFps";
constexpr auto keyHeadTrackingWebcamQualityId = "headTrackingWebcamQualityId";
constexpr auto keyAuxOutputEnabled = "auxOutputEnabled";
constexpr auto keyAuxOutputDeviceCount = "auxOutputDeviceCount";
constexpr auto keyAnalysisSideIndex = "analysisSideIndex";
constexpr auto keyAnalysisSmoothingModeIndex = "analysisSmoothingModeIndex";
constexpr auto keyAnalysisSpeakerColorizationModeIndex = "analysisSpeakerColorizationModeIndex";
constexpr auto keyAnalysisCompareOverlayEnabled = "analysisCompareOverlayEnabled";
constexpr auto keyAnalysisMeasurementGatingModeIndex = "analysisMeasurementGatingModeIndex";
constexpr auto keyAnalysisMeasurementFdwCycles = "analysisMeasurementFdwCycles";
constexpr auto keyAnalysisMeasurementTimeWindowMs = "analysisMeasurementTimeWindowMs";
constexpr auto keyAnalysisFilterGatingModeIndex = "analysisFilterGatingModeIndex";
constexpr auto keyAnalysisFilterFdwCycles = "analysisFilterFdwCycles";
constexpr auto keySearchAWeight = "searchAWeight";
constexpr auto keySearchCWeight = "searchCWeight";
constexpr auto keySearchDWeight = "searchDWeight";
constexpr auto keySearchContinuityWeight = "searchContinuityWeight";
constexpr auto keySearchRGridFloorDb = "searchRGridFloorDb";
constexpr auto keySearchRGridStepDb = "searchRGridStepDb";
constexpr auto keySearchBetaGridFloorDb = "searchBetaGridFloorDb";
constexpr auto keySearchBetaGridCeilingDb = "searchBetaGridCeilingDb";
constexpr auto keySearchBetaGridStepDb = "searchBetaGridStepDb";
constexpr auto keySearchRCouplingModeIndex = "searchRCouplingModeIndex";
constexpr auto keySearchBetaCandidateModeIndex = "searchBetaCandidateModeIndex";
constexpr auto keySearchMaxColorationDb = "searchMaxColorationDb";
constexpr auto keySearchMaxDirectDeviationDb = "searchMaxDirectDeviationDb";
constexpr auto keySearchBeamWidth = "searchBeamWidth";
constexpr auto keySearchTopK = "searchTopK";
constexpr auto keySearchPreferredPathIndex = "searchPreferredPathIndex";
constexpr auto keySearchCoarseMagnitudeJumpDb = "searchCoarseMagnitudeJumpDb";
constexpr auto keySearchCoarsePhaseJumpDegrees = "searchCoarsePhaseJumpDegrees";
constexpr auto keySearchFineMagnitudeJumpDb = "searchFineMagnitudeJumpDb";
constexpr auto keySearchFinePhaseJumpDegrees = "searchFinePhaseJumpDegrees";
constexpr auto keySearchRiskSegmentFractionPercent = "searchRiskSegmentFractionPercent";
constexpr auto keySearchBaseCorridorRDb = "searchBaseCorridorRDb";
constexpr auto keySearchBaseCorridorBetaDb = "searchBaseCorridorBetaDb";
constexpr auto keySearchRiskCorridorRDb = "searchRiskCorridorRDb";
constexpr auto keySearchRiskCorridorBetaDb = "searchRiskCorridorBetaDb";

juce::String normaliseHeadTrackingInputSourceId (juce::String value)
{
    value = value.trim().toLowerCase();
    return value == "opentrack-udp" || value == "managed-webcam"
        ? value
        : juce::String ("opentrack-udp");
}

juce::String normaliseHeadTrackingWebcamQualityId (juce::String value)
{
    value = value.trim().toLowerCase();
    return value == "performance" || value == "balanced" || value == "accuracy"
        ? value
        : juce::String ("balanced");
}

int normaliseHeadTrackingWebcamRequestedFps (int value) noexcept
{
    return value >= 1 && value <= 240 ? value : 30;
}

int normaliseHeadTrackingWebcamCameraIndex (int value) noexcept
{
    return value >= -1 && value <= 4096 ? value : -1;
}

int parseHeadTrackingWebcamCameraIndex (juce::String value) noexcept
{
    value = value.trim();
    if (value == "-1")
        return -1;

    if (value.isEmpty() || ! value.containsOnly ("0123456789"))
        return -1;

    const auto parsed = value.getLargeIntValue();
    return parsed <= (juce::int64) std::numeric_limits<int>::max()
        ? normaliseHeadTrackingWebcamCameraIndex ((int) parsed)
        : -1;
}

constexpr auto keySelectedPresetName = "selectedPresetName";
constexpr auto keySelectedRoutingPresetName = "selectedRoutingPresetName";
constexpr auto keyBandOffsetsDb = "bandOffsetsDb";
constexpr auto keyResidualCrossTargetBandsDb = "residualCrossTargetBandsDb";
constexpr auto keyFormulaPresets = "formulaPresets";
constexpr auto keyXtcPresets = "xtcPresets";
constexpr auto keyRoutingState = "routingState";
constexpr auto keyRoutingPresets = "routingPresets";
constexpr auto keyMeasurementPreferences = "measurementPreferences";
constexpr auto keyAudioDeviceStateXml = "audioDeviceStateXml";
constexpr auto keyAuxOutputDeviceStateXml = "auxOutputDeviceStateXml";
constexpr auto keyAuxOutputDeviceStatesXml = "auxOutputDeviceStatesXml";
constexpr auto keyWindowState = "windowState";

void migrateLegacyFileIfNeeded (const juce::File& legacyFile, const juce::File& targetFile)
{
    if (targetFile.existsAsFile() || ! legacyFile.existsAsFile())
        return;

    targetFile.getParentDirectory().createDirectory();
    legacyFile.copyFileTo (targetFile);
}

MeasurementPreferences parseMeasurementPreferences (const juce::String& text)
{
    MeasurementPreferences preferences;
    const auto xml = juce::parseXML (text);
    if (xml == nullptr || ! xml->hasTagName ("MeasurementPreferences"))
        return preferences;
    preferences.microphoneEndpointId = xml->getStringAttribute ("microphoneEndpointId");
    preferences.microphoneEndpointName = xml->getStringAttribute ("microphoneEndpointName");

    const auto readPositive = [&] (const char* property, double fallback)
    {
        const auto value = xml->getDoubleAttribute (property, fallback);
        return std::isfinite (value) && value > 0.0 ? value : fallback;
    };
    preferences.binauralSweepStartHz =
        readPositive ("binauralSweepStartHz", preferences.binauralSweepStartHz);
    preferences.binauralSweepEndHz =
        readPositive ("binauralSweepEndHz", preferences.binauralSweepEndHz);
    preferences.omnidirectionalSweepStartHz =
        readPositive ("omnidirectionalSweepStartHz", preferences.omnidirectionalSweepStartHz);
    preferences.omnidirectionalSweepEndHz =
        readPositive ("omnidirectionalSweepEndHz", preferences.omnidirectionalSweepEndHz);

    for (auto* child : xml->getChildIterator())
    {
        if (child == nullptr || ! child->hasTagName ("TimingReferenceDistance"))
            continue;
        const auto output = child->getIntAttribute ("output", -1);
        const auto distance = child->getDoubleAttribute ("metres", -1.0);
        if (output >= 0 && std::isfinite (distance) && distance >= 0.0)
            preferences.timingReferenceDistancesMetres[output] = distance;
    }
    return preferences;
}

juce::String serialiseMeasurementPreferences (const MeasurementPreferences& preferences)
{
    juce::XmlElement xml ("MeasurementPreferences");
    xml.setAttribute ("microphoneEndpointId", preferences.microphoneEndpointId);
    xml.setAttribute ("microphoneEndpointName", preferences.microphoneEndpointName);
    xml.setAttribute ("binauralSweepStartHz", preferences.binauralSweepStartHz);
    xml.setAttribute ("binauralSweepEndHz", preferences.binauralSweepEndHz);
    xml.setAttribute ("omnidirectionalSweepStartHz", preferences.omnidirectionalSweepStartHz);
    xml.setAttribute ("omnidirectionalSweepEndHz", preferences.omnidirectionalSweepEndHz);
    for (const auto [output, distance] : preferences.timingReferenceDistancesMetres)
    {
        if (output < 0 || ! std::isfinite (distance) || distance < 0.0)
            continue;
        auto* child = xml.createNewChildElement ("TimingReferenceDistance");
        child->setAttribute ("output", output);
        child->setAttribute ("metres", distance);
    }
    return xml.toString();
}
}

AppStateStore::AppStateStore (juce::ApplicationProperties& properties, juce::File dataRoot)
    : applicationProperties (properties), sharedDataRoot (std::move (dataRoot))
{
}

MainViewState AppStateStore::loadMainViewState() const
{
    if (projectSession && projectMainState) return *projectMainState;
    MainViewState state;
    state.sharedTrackingSettings.acousticModel = 2; // Fresh app only; saved states migrate below.

    if (auto* settings = getSettingsFile())
    {
        bool invalidGenerator = false;
        if (settings->containsKey (keyGenerator))
        {
            state.generator = persistence::legacyGeneratorSettings();
            invalidGenerator = !persistence::deserialiseGeneratorSettings (
                juce::JSON::parse (settings->getValue (keyGenerator)), state.generator);
            if (invalidGenerator)
                state.generatorLoadError = "Saved XTC generator settings are invalid or unsupported; XTC remains bypassed.";
        }
        else if (settings->containsKey (keyXtcModeIndex) || settings->containsKey (keyBaseBetaDb)
                 || settings->containsKey (keyFilterLength) || settings->containsKey (keyXtcPresets)
                 || settings->containsKey (keyXtcBypassed) || settings->containsKey (keyOutputGainDb)
                 || settings->containsKey (keyDesignDelaySamples) || settings->containsKey (keyLegacyPrivateV2GammaDb)
                 || settings->containsKey (keyPublicStaticMaximumColorationDb)
                 || settings->containsKey (keyDesignMeasurementConditioningModeIndex)
                 || settings->containsKey ("sharedTrackingGeometry"))
            state.generator = persistence::legacyGeneratorSettings();
        state.baseBetaDb = settings->getDoubleValue (keyBaseBetaDb, state.baseBetaDb);
        state.xtcModeSchemaVersion = settings->getIntValue (keyXtcModeSchemaVersion, 1);
        state.xtcModeIndex = settings->getIntValue (keyXtcModeIndex, state.xtcModeIndex);
        state.amplitudeFreedom = settings->getDoubleValue (keyAmplitudeFreedom, state.amplitudeFreedom);
        state.outputGainDb = settings->getDoubleValue (keyOutputGainDb, state.outputGainDb);
        state.bypassGainOffsetDb = settings->getDoubleValue (keyBypassGainOffsetDb, state.bypassGainOffsetDb);
        state.trGainOffsetDb = settings->getDoubleValue (keyTrGainOffsetDb, state.trGainOffsetDb);
        state.xtcBypassed = invalidGenerator || settings->getBoolValue (keyXtcBypassed, state.xtcBypassed);
        state.betaExpression = settings->getValue (keyBetaExpression, state.betaExpression);
        state.filterLength = settings->getIntValue (keyFilterLength, state.filterLength);
        state.normaliseFirs = settings->getBoolValue (keyNormaliseFirs, state.normaliseFirs);
        state.muteLeft = settings->getBoolValue (keyMuteLeft, state.muteLeft);
        state.muteRight = settings->getBoolValue (keyMuteRight, state.muteRight);
        state.designMeasurementConditioningModeIndex = settings->containsKey (keyDesignMeasurementConditioningModeIndex)
            ? settings->getIntValue (keyDesignMeasurementConditioningModeIndex, state.designMeasurementConditioningModeIndex)
            : (settings->getBoolValue (keyDesignFdwEnabled, state.designFdwEnabled)
                   ? conditioningModeComboId (BrirConditioningMode::fdw)
                   : conditioningModeComboId (BrirConditioningMode::original));
        state.designFdwEnabled = settings->getBoolValue (keyDesignFdwEnabled, state.designFdwEnabled);
        state.designFdwCycles = settings->getDoubleValue (keyDesignFdwCycles, state.designFdwCycles);
        state.designTimeWindowMs = settings->getDoubleValue (keyDesignTimeWindowMs, state.designTimeWindowMs);
        state.averageLeftRightItdForDesign = settings->getBoolValue (keyAverageLeftRightItdForDesign, state.averageLeftRightItdForDesign);
        state.headModelItdCorrection = settings->getBoolValue (keyHeadModelItdCorrection, false);
        state.speakerResponseCeilingDb = settings->getDoubleValue (keySpeakerResponseCeilingDb, state.speakerResponseCeilingDb);
        state.publicStaticMaximumColorationDb = settings->getDoubleValue (keyPublicStaticMaximumColorationDb, state.publicStaticMaximumColorationDb);
        state.publicStaticMinimumRegularizationDb = settings->getDoubleValue (
            keyPublicStaticMinimumRegularizationDb,
            state.publicStaticMinimumRegularizationDb);
        state.sharedDummySymmetrizeReferenceIndex = settings->getIntValue (keySharedDummySymmetrizeReferenceIndex, state.sharedDummySymmetrizeReferenceIndex);
        state.sharedDummyElevationAngleDeg = settings->getIntValue (keySharedDummyElevationAngleDeg, state.sharedDummyElevationAngleDeg);
        state.sharedDummyIpsilateralAngleDeg = settings->getIntValue (keySharedDummyIpsilateralAngleDeg, state.sharedDummyIpsilateralAngleDeg);
        state.sharedDummyContralateralAngleDeg = settings->getIntValue (keySharedDummyContralateralAngleDeg, state.sharedDummyContralateralAngleDeg);
        state.sharedDummyCrossEarItdOffsetUs = settings->getIntValue (keySharedDummyCrossEarItdOffsetUs, state.sharedDummyCrossEarItdOffsetUs);
        if (settings->containsKey ("sharedTrackingGeometry") || settings->containsKey (keyXtcModeIndex)
            || settings->containsKey (keySharedDummyIpsilateralAngleDeg))
            state.sharedTrackingSettings = persistence::deserialiseSharedTrackingSettings (
                juce::JSON::parse (settings->getValue ("sharedTrackingGeometry")));
        state.publicStaticSolverRegularizationIndex = settings->getIntValue (keyPublicStaticSolverRegularizationIndex, state.publicStaticSolverRegularizationIndex);
        state.staticPhaseFreedomEnabled = settings->getBoolValue (keyStaticPhaseFreedomEnabled, state.staticPhaseFreedomEnabled);
        state.staticPhaseFreedomLowCutoffHz = settings->getDoubleValue (keyStaticPhaseFreedomLowCutoffHz, state.staticPhaseFreedomLowCutoffHz);
        state.staticPhaseFreedomHighCutoffHz = settings->getDoubleValue (keyStaticPhaseFreedomHighCutoffHz, state.staticPhaseFreedomHighCutoffHz);
        state.staticDirectPhaseFreedomDegrees = settings->getDoubleValue (keyStaticDirectPhaseFreedomDegrees, state.staticDirectPhaseFreedomDegrees);
        state.staticCrossPhaseFreedomDegrees = settings->getDoubleValue (keyStaticCrossPhaseFreedomDegrees, state.staticCrossPhaseFreedomDegrees);
        state.adaptiveWindowMs = settings->getDoubleValue (keyAdaptiveWindowMs, state.adaptiveWindowMs);
        state.adaptiveHopMs = settings->getDoubleValue (keyAdaptiveHopMs, state.adaptiveHopMs);
        state.designDelaySamples = settings->getIntValue (keyDesignDelaySamples, state.designDelaySamples);
        state.topLevelTabLayoutVersion = settings->getIntValue (keyTopLevelTabLayoutVersion,
                                                                state.topLevelTabLayoutVersion);
        state.selectedTopLevelTabIndex = settings->getIntValue (keySelectedTopLevelTabIndex,
                                                                settings->getIntValue (keySelectedTabIndex, state.selectedTopLevelTabIndex));
        state.selectedXtcSubTabIndex = settings->getIntValue (keySelectedXtcSubTabIndex,
                                                              settings->getIntValue (keySelectedTabIndex, state.selectedXtcSubTabIndex));
        state.processorInputSourceModeIndex = juce::jlimit (0,
                                                            4,
                                                            settings->getIntValue (keyProcessorInputSourceModeIndex,
                                                                                   state.processorInputSourceModeIndex));
        state.processorPhysicalCaptureDeviceId=settings->getValue(keyProcessorPhysicalCaptureDeviceId,state.processorPhysicalCaptureDeviceId);
        state.processorLoopbackDeviceId = settings->getValue (keyProcessorLoopbackDeviceId,
                                                              state.processorLoopbackDeviceId);
        state.processorLoopbackTargetLatencyMs = settings->getDoubleValue (keyProcessorLoopbackTargetLatencyMs,
                                                                           state.processorLoopbackTargetLatencyMs);
        state.headTrackingEnabled = settings->getBoolValue (keyHeadTrackingEnabled,
                                                            state.headTrackingEnabled);
        state.headTrackingOpenTrackPort = juce::jlimit (
            1,
            65535,
            settings->getIntValue (keyHeadTrackingOpenTrackPort,
                                   state.headTrackingOpenTrackPort));
        const auto staleTimeoutMs = settings->getDoubleValue (
            keyHeadTrackingStaleTimeoutMs,
            state.headTrackingStaleTimeoutMs);
        state.headTrackingStaleTimeoutMs = std::isfinite (staleTimeoutMs)
            ? juce::jlimit (50.0, 5000.0, staleTimeoutMs)
            : 250.0;
        state.headTrackingInputSourceId = normaliseHeadTrackingInputSourceId (
            settings->getValue (keyHeadTrackingInputSourceId,
                                state.headTrackingInputSourceId));
        state.headTrackingWebcamCameraIndex = parseHeadTrackingWebcamCameraIndex (
            settings->getValue (keyHeadTrackingWebcamCameraIndex,
                                juce::String (state.headTrackingWebcamCameraIndex)));
        state.headTrackingWebcamCameraName = settings->getValue (
            keyHeadTrackingWebcamCameraName,
            state.headTrackingWebcamCameraName).trim();
        state.headTrackingWebcamHelperExecutableOverride = settings->getValue (
            keyHeadTrackingWebcamHelperExecutableOverride,
            state.headTrackingWebcamHelperExecutableOverride).trim();
        state.headTrackingWebcamRequestedFps = normaliseHeadTrackingWebcamRequestedFps (
            settings->getIntValue (keyHeadTrackingWebcamRequestedFps,
                                   state.headTrackingWebcamRequestedFps));
        state.headTrackingWebcamQualityId = normaliseHeadTrackingWebcamQualityId (
            settings->getValue (keyHeadTrackingWebcamQualityId,
                                state.headTrackingWebcamQualityId));
        state.auxOutputEnabled = settings->getBoolValue (keyAuxOutputEnabled, state.auxOutputEnabled);
        state.auxOutputDeviceCount = juce::jmax (0,
                                                 settings->getIntValue (keyAuxOutputDeviceCount,
                                                                        state.auxOutputEnabled ? 1 : state.auxOutputDeviceCount));
        state.analysisSideIndex = settings->getIntValue (keyAnalysisSideIndex, state.analysisSideIndex);
        state.analysisSmoothingModeIndex = settings->getIntValue (keyAnalysisSmoothingModeIndex, state.analysisSmoothingModeIndex);
        state.analysisSpeakerColorizationModeIndex = settings->getIntValue (keyAnalysisSpeakerColorizationModeIndex, state.analysisSpeakerColorizationModeIndex);
        state.analysisCompareOverlayEnabled = settings->getBoolValue (keyAnalysisCompareOverlayEnabled, state.analysisCompareOverlayEnabled);
        state.analysisMeasurementGatingModeIndex = settings->getIntValue (keyAnalysisMeasurementGatingModeIndex, state.analysisMeasurementGatingModeIndex);
        state.analysisMeasurementFdwCycles = settings->getDoubleValue (keyAnalysisMeasurementFdwCycles, state.analysisMeasurementFdwCycles);
        state.analysisMeasurementTimeWindowMs = settings->getDoubleValue (keyAnalysisMeasurementTimeWindowMs, state.analysisMeasurementTimeWindowMs);
        state.analysisFilterGatingModeIndex = settings->getIntValue (keyAnalysisFilterGatingModeIndex, state.analysisFilterGatingModeIndex);
        state.analysisFilterFdwCycles = settings->getDoubleValue (keyAnalysisFilterFdwCycles, state.analysisFilterFdwCycles);
        state.searchAWeight = settings->getDoubleValue (keySearchAWeight, state.searchAWeight);
        state.searchCWeight = settings->getDoubleValue (keySearchCWeight, state.searchCWeight);
        state.searchDWeight = settings->getDoubleValue (keySearchDWeight, state.searchDWeight);
        state.searchContinuityWeight = settings->getDoubleValue (keySearchContinuityWeight, state.searchContinuityWeight);
        state.searchRGridFloorDb = settings->getDoubleValue (keySearchRGridFloorDb, state.searchRGridFloorDb);
        state.searchRGridStepDb = settings->getDoubleValue (keySearchRGridStepDb, state.searchRGridStepDb);
        state.searchBetaGridFloorDb = settings->getDoubleValue (keySearchBetaGridFloorDb, state.searchBetaGridFloorDb);
        state.searchBetaGridCeilingDb = settings->getDoubleValue (keySearchBetaGridCeilingDb, state.searchBetaGridCeilingDb);
        state.searchBetaGridStepDb = settings->getDoubleValue (keySearchBetaGridStepDb, state.searchBetaGridStepDb);
        state.searchRCouplingModeIndex = settings->getIntValue (keySearchRCouplingModeIndex, state.searchRCouplingModeIndex);
        state.searchBetaCandidateModeIndex = settings->getIntValue (keySearchBetaCandidateModeIndex, state.searchBetaCandidateModeIndex);
        state.searchMaxColorationDb = settings->getDoubleValue (keySearchMaxColorationDb, state.searchMaxColorationDb);
        state.searchMaxDirectDeviationDb = settings->getDoubleValue (keySearchMaxDirectDeviationDb, state.searchMaxDirectDeviationDb);
        state.searchBeamWidth = settings->getIntValue (keySearchBeamWidth, state.searchBeamWidth);
        state.searchTopK = settings->getIntValue (keySearchTopK, state.searchTopK);
        state.searchPreferredPathIndex = settings->getIntValue (keySearchPreferredPathIndex, state.searchPreferredPathIndex);
        state.searchCoarseMagnitudeJumpDb = settings->getDoubleValue (keySearchCoarseMagnitudeJumpDb, state.searchCoarseMagnitudeJumpDb);
        state.searchCoarsePhaseJumpDegrees = settings->getDoubleValue (keySearchCoarsePhaseJumpDegrees, state.searchCoarsePhaseJumpDegrees);
        state.searchFineMagnitudeJumpDb = settings->getDoubleValue (keySearchFineMagnitudeJumpDb, state.searchFineMagnitudeJumpDb);
        state.searchFinePhaseJumpDegrees = settings->getDoubleValue (keySearchFinePhaseJumpDegrees, state.searchFinePhaseJumpDegrees);
        state.searchRiskSegmentFractionPercent = settings->getDoubleValue (keySearchRiskSegmentFractionPercent, state.searchRiskSegmentFractionPercent);
        state.searchBaseCorridorRDb = settings->getDoubleValue (keySearchBaseCorridorRDb, state.searchBaseCorridorRDb);
        state.searchBaseCorridorBetaDb = settings->getDoubleValue (keySearchBaseCorridorBetaDb, state.searchBaseCorridorBetaDb);
        state.searchRiskCorridorRDb = settings->getDoubleValue (keySearchRiskCorridorRDb, state.searchRiskCorridorRDb);
        state.searchRiskCorridorBetaDb = settings->getDoubleValue (keySearchRiskCorridorBetaDb, state.searchRiskCorridorBetaDb);
        state.selectedPresetName = settings->getValue (keySelectedPresetName);
        state.selectedRoutingPresetName = settings->getValue (keySelectedRoutingPresetName);
        state.bandOffsetsDb = deserialiseDoubleVector (settings->getValue (keyBandOffsetsDb));
        state.residualCrossTargetBandsDb = deserialiseDoubleVector (settings->getValue (keyResidualCrossTargetBandsDb));
    }

    state.xtcModeIndex = state.xtcModeSchemaVersion >= xtc_mode::currentSchemaVersion
        ? xtc_mode::sanitiseCurrentModeIndex (state.xtcModeIndex)
        : xtc_mode::migrateLegacyModeIndex (state.xtcModeIndex);
    state.xtcModeSchemaVersion = xtc_mode::currentSchemaVersion;

    if (projectSession)
    {
        // Devices and presentation are application preferences. Audible state
        // starts fresh and is restored only by the saved Project transaction.
        MainViewState fresh;
#define KEEP_PREFERENCE(field) fresh.field = state.field
        KEEP_PREFERENCE(topLevelTabLayoutVersion); KEEP_PREFERENCE(selectedTopLevelTabIndex);
        KEEP_PREFERENCE(selectedXtcSubTabIndex); KEEP_PREFERENCE(processorInputSourceModeIndex);
        KEEP_PREFERENCE(processorPhysicalCaptureDeviceId); KEEP_PREFERENCE(processorLoopbackDeviceId); KEEP_PREFERENCE(processorLoopbackTargetLatencyMs);
        KEEP_PREFERENCE(headTrackingEnabled); KEEP_PREFERENCE(headTrackingOpenTrackPort);
        KEEP_PREFERENCE(headTrackingStaleTimeoutMs); KEEP_PREFERENCE(headTrackingInputSourceId);
        KEEP_PREFERENCE(headTrackingWebcamCameraIndex); KEEP_PREFERENCE(headTrackingWebcamCameraName);
        KEEP_PREFERENCE(headTrackingWebcamHelperExecutableOverride); KEEP_PREFERENCE(headTrackingWebcamRequestedFps);
        KEEP_PREFERENCE(headTrackingWebcamQualityId); KEEP_PREFERENCE(auxOutputEnabled); KEEP_PREFERENCE(auxOutputDeviceCount);
        KEEP_PREFERENCE(analysisSideIndex); KEEP_PREFERENCE(analysisSmoothingModeIndex);
        KEEP_PREFERENCE(analysisSpeakerColorizationModeIndex); KEEP_PREFERENCE(analysisCompareOverlayEnabled);
        KEEP_PREFERENCE(analysisMeasurementGatingModeIndex); KEEP_PREFERENCE(analysisMeasurementFdwCycles);
        KEEP_PREFERENCE(analysisMeasurementTimeWindowMs); KEEP_PREFERENCE(analysisFilterGatingModeIndex); KEEP_PREFERENCE(analysisFilterFdwCycles);
#undef KEEP_PREFERENCE
        state = std::move(fresh); projectMainState = state;
    }
    return state;
}

void AppStateStore::saveMainViewState (const MainViewState& state) const
{
    writeMainViewState (state, true);
}

void AppStateStore::deferMainViewState (const MainViewState& state) const
{
    writeMainViewState (state, false);
}

void AppStateStore::writeMainViewState (const MainViewState& state,
                                        bool forceSave) const
{
    if (projectSession) projectMainState = state;
    if (auto* settings = getSettingsFile())
    {
        // A malformed in-memory request cannot overwrite a valid saved policy.
        if (generation::valid (state.generator))
        {
            settings->setValue (keyGenerator, juce::JSON::toString (
                persistence::serialiseGeneratorSettings (state.generator)));
            settings->removeValue (keyLegacyPrivateV2GammaDb);
        }
        settings->setValue (keyBaseBetaDb, state.baseBetaDb);
        settings->setValue (keyXtcModeSchemaVersion, xtc_mode::currentSchemaVersion);
        settings->setValue (keyXtcModeIndex, state.xtcModeIndex);
        settings->setValue (keyAmplitudeFreedom, state.amplitudeFreedom);
        settings->setValue (keyOutputGainDb, state.outputGainDb);
        settings->setValue (keyBypassGainOffsetDb, state.bypassGainOffsetDb);
        settings->setValue (keyTrGainOffsetDb, state.trGainOffsetDb);
        settings->setValue (keyXtcBypassed, state.xtcBypassed);
        settings->setValue (keyBetaExpression, state.betaExpression);
        settings->setValue (keyFilterLength, state.filterLength);
        settings->setValue (keyNormaliseFirs, state.normaliseFirs);
        settings->setValue (keyMuteLeft, state.muteLeft);
        settings->setValue (keyMuteRight, state.muteRight);
        settings->setValue (keyDesignMeasurementConditioningModeIndex, state.designMeasurementConditioningModeIndex);
        settings->setValue (keyDesignFdwEnabled, state.designFdwEnabled);
        settings->setValue (keyDesignFdwCycles, state.designFdwCycles);
        settings->setValue (keyDesignTimeWindowMs, state.designTimeWindowMs);
        // Retire the old design-only symmetry flag without changing measured BRIR data.
        settings->removeValue ("useMonoBrirForDesign");
        settings->setValue (keyAverageLeftRightItdForDesign, state.averageLeftRightItdForDesign);
        settings->setValue (keyHeadModelItdCorrection, state.headModelItdCorrection);
        settings->setValue (keySpeakerResponseCeilingDb, state.speakerResponseCeilingDb);
        settings->setValue (keyPublicStaticMaximumColorationDb, state.publicStaticMaximumColorationDb);
        settings->setValue (keyPublicStaticMinimumRegularizationDb,
                            state.publicStaticMinimumRegularizationDb);
        settings->setValue (keySharedDummySymmetrizeReferenceIndex, state.sharedDummySymmetrizeReferenceIndex);
        settings->setValue (keySharedDummyElevationAngleDeg, state.sharedDummyElevationAngleDeg);
        settings->setValue (keySharedDummyIpsilateralAngleDeg, state.sharedDummyIpsilateralAngleDeg);
        settings->setValue (keySharedDummyContralateralAngleDeg, state.sharedDummyContralateralAngleDeg);
        settings->setValue (keySharedDummyCrossEarItdOffsetUs, state.sharedDummyCrossEarItdOffsetUs);
        settings->setValue ("sharedTrackingGeometry", juce::JSON::toString (
            persistence::serialiseSharedTrackingSettings (state.sharedTrackingSettings)));
        settings->setValue (keyPublicStaticSolverRegularizationIndex, state.publicStaticSolverRegularizationIndex);
        settings->setValue (keyStaticPhaseFreedomEnabled, state.staticPhaseFreedomEnabled);
        settings->setValue (keyStaticPhaseFreedomLowCutoffHz, state.staticPhaseFreedomLowCutoffHz);
        settings->setValue (keyStaticPhaseFreedomHighCutoffHz, state.staticPhaseFreedomHighCutoffHz);
        settings->setValue (keyStaticDirectPhaseFreedomDegrees, state.staticDirectPhaseFreedomDegrees);
        settings->setValue (keyStaticCrossPhaseFreedomDegrees, state.staticCrossPhaseFreedomDegrees);
        settings->setValue (keyAdaptiveWindowMs, state.adaptiveWindowMs);
        settings->setValue (keyAdaptiveHopMs, state.adaptiveHopMs);
        settings->setValue (keyDesignDelaySamples, state.designDelaySamples);
        settings->setValue (keyTopLevelTabLayoutVersion, state.topLevelTabLayoutVersion);
        settings->setValue (keySelectedTopLevelTabIndex, state.selectedTopLevelTabIndex);
        settings->setValue (keySelectedXtcSubTabIndex, state.selectedXtcSubTabIndex);
        settings->setValue(keyProcessorPhysicalCaptureDeviceId,state.processorPhysicalCaptureDeviceId);
        settings->setValue (keyProcessorInputSourceModeIndex, state.processorInputSourceModeIndex);
        settings->setValue (keyProcessorLoopbackDeviceId, state.processorLoopbackDeviceId);
        settings->setValue (keyProcessorLoopbackTargetLatencyMs, state.processorLoopbackTargetLatencyMs);
        settings->setValue (keyHeadTrackingEnabled, state.headTrackingEnabled);
        settings->setValue (keyHeadTrackingOpenTrackPort, state.headTrackingOpenTrackPort);
        settings->setValue (keyHeadTrackingStaleTimeoutMs, state.headTrackingStaleTimeoutMs);
        settings->setValue (keyHeadTrackingInputSourceId,
                            normaliseHeadTrackingInputSourceId (state.headTrackingInputSourceId));
        settings->setValue (keyHeadTrackingWebcamCameraIndex,
                            normaliseHeadTrackingWebcamCameraIndex (state.headTrackingWebcamCameraIndex));
        settings->setValue (keyHeadTrackingWebcamCameraName,
                            state.headTrackingWebcamCameraName.trim());
        settings->setValue (keyHeadTrackingWebcamHelperExecutableOverride,
                            state.headTrackingWebcamHelperExecutableOverride.trim());
        settings->setValue (keyHeadTrackingWebcamRequestedFps,
                            normaliseHeadTrackingWebcamRequestedFps (state.headTrackingWebcamRequestedFps));
        settings->setValue (keyHeadTrackingWebcamQualityId,
                            normaliseHeadTrackingWebcamQualityId (state.headTrackingWebcamQualityId));
        settings->setValue (keyAuxOutputEnabled, state.auxOutputEnabled);
        settings->setValue (keyAuxOutputDeviceCount, state.auxOutputDeviceCount);
        settings->setValue (keyAnalysisSideIndex, state.analysisSideIndex);
        settings->setValue (keyAnalysisSmoothingModeIndex, state.analysisSmoothingModeIndex);
        settings->setValue (keyAnalysisSpeakerColorizationModeIndex, state.analysisSpeakerColorizationModeIndex);
        settings->setValue (keyAnalysisCompareOverlayEnabled, state.analysisCompareOverlayEnabled);
        settings->setValue (keyAnalysisMeasurementGatingModeIndex, state.analysisMeasurementGatingModeIndex);
        settings->setValue (keyAnalysisMeasurementFdwCycles, state.analysisMeasurementFdwCycles);
        settings->setValue (keyAnalysisMeasurementTimeWindowMs, state.analysisMeasurementTimeWindowMs);
        settings->setValue (keyAnalysisFilterGatingModeIndex, state.analysisFilterGatingModeIndex);
        settings->setValue (keyAnalysisFilterFdwCycles, state.analysisFilterFdwCycles);
        settings->setValue (keySearchAWeight, state.searchAWeight);
        settings->setValue (keySearchCWeight, state.searchCWeight);
        settings->setValue (keySearchDWeight, state.searchDWeight);
        settings->setValue (keySearchContinuityWeight, state.searchContinuityWeight);
        settings->setValue (keySearchRGridFloorDb, state.searchRGridFloorDb);
        settings->setValue (keySearchRGridStepDb, state.searchRGridStepDb);
        settings->setValue (keySearchBetaGridFloorDb, state.searchBetaGridFloorDb);
        settings->setValue (keySearchBetaGridCeilingDb, state.searchBetaGridCeilingDb);
        settings->setValue (keySearchBetaGridStepDb, state.searchBetaGridStepDb);
        settings->setValue (keySearchRCouplingModeIndex, state.searchRCouplingModeIndex);
        settings->setValue (keySearchBetaCandidateModeIndex, state.searchBetaCandidateModeIndex);
        settings->setValue (keySearchMaxColorationDb, state.searchMaxColorationDb);
        settings->setValue (keySearchMaxDirectDeviationDb, state.searchMaxDirectDeviationDb);
        settings->setValue (keySearchBeamWidth, state.searchBeamWidth);
        settings->setValue (keySearchTopK, state.searchTopK);
        settings->setValue (keySearchPreferredPathIndex, state.searchPreferredPathIndex);
        settings->setValue (keySearchCoarseMagnitudeJumpDb, state.searchCoarseMagnitudeJumpDb);
        settings->setValue (keySearchCoarsePhaseJumpDegrees, state.searchCoarsePhaseJumpDegrees);
        settings->setValue (keySearchFineMagnitudeJumpDb, state.searchFineMagnitudeJumpDb);
        settings->setValue (keySearchFinePhaseJumpDegrees, state.searchFinePhaseJumpDegrees);
        settings->setValue (keySearchRiskSegmentFractionPercent, state.searchRiskSegmentFractionPercent);
        settings->setValue (keySearchBaseCorridorRDb, state.searchBaseCorridorRDb);
        settings->setValue (keySearchBaseCorridorBetaDb, state.searchBaseCorridorBetaDb);
        settings->setValue (keySearchRiskCorridorRDb, state.searchRiskCorridorRDb);
        settings->setValue (keySearchRiskCorridorBetaDb, state.searchRiskCorridorBetaDb);
        settings->setValue (keySelectedPresetName, state.selectedPresetName);
        settings->setValue (keySelectedRoutingPresetName, state.selectedRoutingPresetName);
        settings->setValue (keyBandOffsetsDb, serialiseDoubleVector (state.bandOffsetsDb));
        settings->setValue (keyResidualCrossTargetBandsDb, serialiseDoubleVector (state.residualCrossTargetBandsDb));
        if (forceSave)
            settings->saveIfNeeded();
    }
}

void AppStateStore::deferSelectedTopLevelTabState (int layoutVersion, int selectedIndex) const
{
    if(projectMainState){projectMainState->topLevelTabLayoutVersion=layoutVersion;projectMainState->selectedTopLevelTabIndex=selectedIndex;}
    if (auto* settings = getSettingsFile())
    {
        settings->setValue (keyTopLevelTabLayoutVersion, layoutVersion);
        settings->setValue (keySelectedTopLevelTabIndex, selectedIndex);
        // PropertiesFile coalesces the write on its save timer. A tab click must
        // not synchronously serialise the complete application state.
    }
}

void AppStateStore::deferSelectedSpatialTabState (int selectedIndex) const
{
    if(projectMainState)projectMainState->selectedXtcSubTabIndex=selectedIndex;
    if (auto* settings = getSettingsFile())
    {
        settings->setValue (keySelectedXtcSubTabIndex, selectedIndex);
        // The delayed PropertiesFile flush also runs during normal shutdown.
    }
}

juce::var AppStateStore::loadSpatialConfiguration() const
{
    if (projectSession) return {};
    if(auto* settings=getSettingsFile())return juce::JSON::parse(settings->getValue("multichannelSpatialConfiguration"));
    return {};
}
void AppStateStore::deferSpatialConfiguration(const juce::var& state) const
{
    if (projectSession) return;
    if(auto* settings=getSettingsFile())settings->setValue("multichannelSpatialConfiguration",juce::JSON::toString(state,false));
}

juce::File AppStateStore::recentProjectFile() const
{
    if (auto* settings = getSettingsFile())
    {
        const auto path = settings->getValue("recentProjectFile");
        if (juce::File::isAbsolutePath(path)) return juce::File(path);
    }
    return {};
}
void AppStateStore::rememberProjectFile(const juce::File& file) const
{
    if (auto* settings = getSettingsFile())
    {
        settings->setValue("recentProjectFile",file.getFullPathName());
        settings->saveIfNeeded();
    }
}

FractionalOctaveSmoothingMode AppStateStore::loadRoomCorrectionDisplaySmoothing() const
{
    if (auto* settings = getSettingsFile())
    {
        const auto id = settings->getIntValue ("roomCorrectionDisplaySmoothing", smoothingComboId (FractionalOctaveSmoothingMode::octave12));
        if (id >= 1 && id <= 6) return smoothingModeFromComboId (id);
    }
    return FractionalOctaveSmoothingMode::octave12;
}
void AppStateStore::deferRoomCorrectionDisplaySmoothing (FractionalOctaveSmoothingMode mode) const
{
    if (auto* settings = getSettingsFile()) settings->setValue ("roomCorrectionDisplaySmoothing", smoothingComboId (mode));
}

AnalysisViewState AppStateStore::loadAnalysisViewState() const
{
    AnalysisViewState state;
    if (auto* settings = getSettingsFile())
    {
        state.sideIndex = settings->getIntValue (
            keyAnalysisSideIndex, state.sideIndex);
        state.smoothingModeIndex = settings->getIntValue (
            keyAnalysisSmoothingModeIndex, state.smoothingModeIndex);
        state.measurementGatingModeIndex = settings->getIntValue (
            keyAnalysisMeasurementGatingModeIndex,
            state.measurementGatingModeIndex);
        state.measurementFdwCycles = settings->getDoubleValue (
            keyAnalysisMeasurementFdwCycles,
            state.measurementFdwCycles);
        state.measurementTimeWindowMs = settings->getDoubleValue (
            keyAnalysisMeasurementTimeWindowMs,
            state.measurementTimeWindowMs);
    }
    return state;
}

void AppStateStore::deferAnalysisViewState (
    const AnalysisViewState& state) const
{
    if(projectMainState)
    {
        projectMainState->analysisSideIndex=state.sideIndex;projectMainState->analysisSmoothingModeIndex=state.smoothingModeIndex;
        projectMainState->analysisMeasurementGatingModeIndex=state.measurementGatingModeIndex;
        projectMainState->analysisMeasurementFdwCycles=state.measurementFdwCycles;
        projectMainState->analysisMeasurementTimeWindowMs=state.measurementTimeWindowMs;
    }
    if (auto* settings = getSettingsFile())
    {
        settings->setValue (keyAnalysisSideIndex, state.sideIndex);
        settings->setValue (keyAnalysisSmoothingModeIndex,
                            state.smoothingModeIndex);
        settings->setValue (keyAnalysisMeasurementGatingModeIndex,
                            state.measurementGatingModeIndex);
        settings->setValue (keyAnalysisMeasurementFdwCycles,
                            state.measurementFdwCycles);
        settings->setValue (keyAnalysisMeasurementTimeWindowMs,
                            state.measurementTimeWindowMs);
        // PropertiesFile coalesces the write. Analysis sliders must not force
        // a complete MainViewState serialisation and disk flush per tick.
    }
}

std::vector<FormulaPreset> AppStateStore::loadFormulaPresets() const
{
    if (auto* settings = getSettingsFile())
        return persistence::deserialiseFormulaPresets (settings->getValue (keyFormulaPresets));

    return {};
}

void AppStateStore::saveFormulaPresets (const std::vector<FormulaPreset>& presets) const
{
    if (auto* settings = getSettingsFile())
    {
        settings->setValue (keyFormulaPresets, persistence::serialiseFormulaPresets (presets));
        settings->saveIfNeeded();
    }
}

std::vector<XtcPreset> AppStateStore::loadXtcPresets() const
{
    if (auto* settings = getSettingsFile())
        return persistence::deserialiseXtcPresets (settings->getValue (keyXtcPresets));

    return {};
}

void AppStateStore::saveXtcPresets (const std::vector<XtcPreset>& presets) const
{
    if (auto* settings = getSettingsFile())
    {
        settings->setValue (keyXtcPresets, persistence::serialiseXtcPresets (presets));
        settings->saveIfNeeded();
    }
}

RoutingState AppStateStore::loadRoutingState() const
{
    if (projectSession) return {};
    if (auto* settings = getSettingsFile())
        return persistence::deserialiseRoutingState (settings->getValue (keyRoutingState));

    return {};
}

void AppStateStore::saveRoutingState (const RoutingState& state) const
{
    if (projectSession) return;
    if (auto* settings = getSettingsFile())
    {
        settings->setValue (keyRoutingState, persistence::serialiseRoutingState (state));
        settings->saveIfNeeded();
    }
}

MeasurementPreferences AppStateStore::loadMeasurementPreferences() const
{
    if (auto* settings = getSettingsFile())
        return parseMeasurementPreferences (settings->getValue (keyMeasurementPreferences));
    return {};
}

void AppStateStore::saveMeasurementPreferences (const MeasurementPreferences& preferences) const
{
    if (auto* settings = getSettingsFile())
    {
        settings->setValue (keyMeasurementPreferences,
                            serialiseMeasurementPreferences (preferences));
        settings->saveIfNeeded();
    }
}

std::vector<RoutingPreset> AppStateStore::loadRoutingPresets() const
{
    if (auto* settings = getSettingsFile())
        return persistence::deserialiseRoutingPresets (settings->getValue (keyRoutingPresets));

    return {};
}

void AppStateStore::saveRoutingPresets (const std::vector<RoutingPreset>& presets) const
{
    if (auto* settings = getSettingsFile())
    {
        settings->setValue (keyRoutingPresets, persistence::serialiseRoutingPresets (presets));
        settings->saveIfNeeded();
    }
}

juce::String AppStateStore::loadAudioDeviceStateXml() const
{
    if (auto* settings = getSettingsFile())
        return settings->getValue (keyAudioDeviceStateXml);

    return {};
}

void AppStateStore::saveAudioDeviceStateXml (const juce::String& stateXml) const
{
    if (auto* settings = getSettingsFile())
    {
        settings->setValue (keyAudioDeviceStateXml, stateXml);
        settings->saveIfNeeded();
    }
}

juce::String AppStateStore::loadAuxOutputDeviceStateXml() const
{
    if (auto* settings = getSettingsFile())
        return settings->getValue (keyAuxOutputDeviceStateXml);

    return {};
}

void AppStateStore::saveAuxOutputDeviceStateXml (const juce::String& stateXml) const
{
    if (auto* settings = getSettingsFile())
    {
        settings->setValue (keyAuxOutputDeviceStateXml, stateXml);
        settings->saveIfNeeded();
    }
}

std::vector<juce::String> AppStateStore::loadAuxOutputDeviceStateXmls() const
{
    std::vector<juce::String> states;

    if (auto* settings = getSettingsFile())
    {
        if (auto xml = juce::parseXML (settings->getValue (keyAuxOutputDeviceStatesXml)))
        {
            if (xml->hasTagName ("AuxOutputDeviceStates"))
            {
                for (auto* child : xml->getChildIterator())
                    if (child != nullptr && child->hasTagName ("Device"))
                        states.push_back (child->getAllSubText());
            }
        }

        // Backwards compatibility: older builds stored one auxiliary output state
        // as a raw AudioDeviceManager XML string.
        if (states.empty())
        {
            const auto legacyState = settings->getValue (keyAuxOutputDeviceStateXml);
            if (legacyState.isNotEmpty())
                states.push_back (legacyState);
        }
    }

    return states;
}

static void setAuxiliaryDevices (juce::PropertiesFile& settings, const std::vector<juce::String>& states)
{
    juce::XmlElement root ("AuxOutputDeviceStates");
    for (const auto& state : states)
        root.createNewChildElement ("Device")->addTextElement (state);
    settings.setValue (keyAuxOutputDeviceStatesXml, root.toString());
    settings.setValue (keyAuxOutputDeviceStateXml, states.empty() ? juce::String() : states.front());
}

bool AppStateStore::saveProjectDevices (const juce::File& file, const juce::String& primary,
                                        const std::vector<juce::String>& auxiliary, const MainViewState& state) const
{
    auto* settings = getSettingsFile();
    if (settings == nullptr)
        return false;
    if (projectSession)
        projectMainState = state;
    if (file != juce::File())
        settings->setValue ("recentProjectFile", file.getFullPathName());
    settings->setValue (keyAudioDeviceStateXml, primary);
    setAuxiliaryDevices (*settings, auxiliary);
    settings->setValue (keyProcessorPhysicalCaptureDeviceId, state.processorPhysicalCaptureDeviceId);
    settings->setValue (keyProcessorInputSourceModeIndex, state.processorInputSourceModeIndex);
    settings->setValue (keyProcessorLoopbackDeviceId, state.processorLoopbackDeviceId);
    settings->setValue (keyProcessorLoopbackTargetLatencyMs, state.processorLoopbackTargetLatencyMs);
    settings->setValue (keyAuxOutputEnabled, state.auxOutputEnabled);
    settings->setValue (keyAuxOutputDeviceCount, state.auxOutputDeviceCount);
    return settings->saveIfNeeded();
}

void AppStateStore::saveAuxOutputDeviceStateXmls (const std::vector<juce::String>& states) const
{
    if (auto* settings = getSettingsFile())
    {
        setAuxiliaryDevices (*settings, states);
        settings->saveIfNeeded();
    }
}

juce::String AppStateStore::loadWindowState() const
{
    if (auto* settings = getSettingsFile())
        return settings->getValue (keyWindowState);

    return {};
}

void AppStateStore::saveWindowState (const juce::String& state) const
{
    if (auto* settings = getSettingsFile())
    {
        settings->setValue (keyWindowState, state);
        settings->saveIfNeeded();
    }
}

juce::File AppStateStore::getBrirCacheFile() const
{
    const auto target = getSharedBrirDirectory().getChildFile ("last-brir.wav");
    // Never migrate a baseline BRIR into an independent lab profile.
    return target;
}

juce::File AppStateStore::getHeadTrackedBrirCacheFile() const
{
    return getSharedBrirDirectory().getChildFile ("last-head-tracked-brir.sparcbrir");
}

juce::File AppStateStore::getSharedDataDirectory() const
{
    return sharedDataRoot != juce::File() ? sharedDataRoot : app_paths::getSharedDataDirectory();
}

juce::File AppStateStore::getSharedBrirDirectory() const
{
    auto directory = getSharedDataDirectory().getChildFile ("BRIR");
    directory.createDirectory();
    return directory;
}

juce::File AppStateStore::getSharedOrirDirectory() const
{
    auto directory = getSharedDataDirectory().getChildFile ("ORIR");
    directory.createDirectory();
    return directory;
}

juce::File AppStateStore::getSharedMicCalibrationDirectory() const
{
    auto directory = getSharedDataDirectory().getChildFile ("Mic Calibration");
    directory.createDirectory();
    return directory;
}

juce::File AppStateStore::getSharedFilterDirectory() const
{
    auto directory = getSharedDataDirectory().getChildFile ("XTC Filters");
    directory.createDirectory();
    return directory;
}

juce::File AppStateStore::getSharedPredictedBrirDirectory() const
{
    auto directory = getSharedDataDirectory().getChildFile ("Predicted BRIR");
    directory.createDirectory();
    return directory;
}

juce::File AppStateStore::getSharedSettingsDirectory() const
{
    auto directory = getSharedDataDirectory().getChildFile ("Settings");
    directory.createDirectory();
    return directory;
}

juce::File AppStateStore::getSharedDiagnosticsDirectory() const
{
    auto directory = getSharedDataDirectory().getChildFile ("Diagnostics");
    directory.createDirectory();
    return directory;
}

juce::PropertiesFile* AppStateStore::getSettingsFile() const noexcept
{
    return applicationProperties.getUserSettings();
}

juce::String AppStateStore::serialiseDoubleVector (const std::vector<double>& offsets)
{
    juce::Array<juce::var> bandArray;

    for (const auto offset : offsets)
        bandArray.add (offset);

    return juce::JSON::toString (juce::var (bandArray));
}

std::vector<double> AppStateStore::deserialiseDoubleVector (const juce::String& json)
{
    std::vector<double> offsets;

    if (json.isEmpty())
        return offsets;

    const auto parsed = juce::JSON::parse (json);

    if (const auto* array = parsed.getArray())
    {
        offsets.reserve ((size_t) array->size());

        for (const auto& value : *array)
            offsets.push_back ((double) value);
    }

    return offsets;
}
} // namespace xtc
