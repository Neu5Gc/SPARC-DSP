#pragma once

#include "JuceIncludes.h"
#include "Brir/BrirConditioning.h"
#include "Xtc/Adaptive/AdaptiveXtcTypes.h"
#include "Xtc/Evaluation/FractionalOctaveSmoothing.h"
#include "Xtc/XtcModeIds.h"
#include "Xtc/SharedDummyHead/SharedTrackingModel.h"
#include "Routing/RoutingModel.h"

#include <map>
#include <optional>
#include <vector>

namespace xtc
{
struct FormulaPreset
{
    juce::String name;
    juce::String expression;
    double baseBetaDb = -40.0;
    double amplitudeFreedom = 1.0;
    std::vector<double> bandOffsetsDb;
    bool designFdwEnabled = false;
    double designFdwCycles = 6.0;
    double xtcLowCutoffHz = 20.0;
    int xtcLowSlopeDbPerOct = 24;
    double xtcHighCutoffHz = 20000.0;
    int xtcHighSlopeDbPerOct = 24;
    bool relativePeakCeilingEnabled = true;
    double relativePeakCeilingDb = 30.0;
};

struct XtcPreset
{
    generation::Settings generator;
    int version = 7;
    int xtcModeIndex = xtc_mode::personalizedStatic;
    juce::String name;
    double outputGainDb = -6.0;
    double bypassGainOffsetDb = 0.0;
    double trGainOffsetDb = 0.0;
    int filterLength = 4096;
    int designMeasurementConditioningModeIndex = conditioningModeComboId (BrirConditioningMode::original);
    bool designFdwEnabled = false;
    double designFdwCycles = 6.0;
    double designTimeWindowMs = 10.0;
    bool averageLeftRightItdForDesign = false;
    bool headModelItdCorrection = false;
    double speakerResponseCeilingDb = -6.0;
    double publicStaticMaximumColorationDb = 5.0;
    double publicStaticMinimumRegularizationDb =
        adaptive::publicStaticDefaultMinimumRegularizationDb;
    int sharedDummySymmetrizeReferenceIndex = 1;
    int sharedDummyElevationAngleDeg = 0;
    int sharedDummyIpsilateralAngleDeg = 30;
    int sharedDummyContralateralAngleDeg = 30;
    int sharedDummyCrossEarItdOffsetUs = 0;
    shared_dummy_head::TrackingSettings sharedTrackingSettings;
    int publicStaticSolverRegularizationIndex = 3;
    int publicStaticResidualSolveModeIndex = 4;
    double publicStaticZeroTargetTransitionHz = 700.0;
    double publicStaticZeroTargetHighCutoffHz = 7000.0;
    double publicStaticConditionLimitTopPercent = 10.0;
    bool staticPhaseFreedomEnabled = true;
    double staticPhaseFreedomLowCutoffHz = 150.0;
    double staticPhaseFreedomHighCutoffHz = 10000.0;
    double staticDirectPhaseFreedomDegrees = 20.0;
    double staticCrossPhaseFreedomDegrees = 60.0;
    double adaptiveWindowMs = 20.0;
    double adaptiveHopMs = 10.0;
    int designDelaySamples = 2048;
    std::vector<double> residualCrossTargetBandsDb;
    double searchAWeight = 1.0;
    double searchCWeight = 1.0;
    double searchDWeight = 1.0;
    double searchContinuityWeight = 1.0;
    double searchRGridFloorDb = -30.0;
    double searchRGridStepDb = 5.0;
    double searchBetaGridFloorDb = -60.0;
    double searchBetaGridCeilingDb = 0.0;
    double searchBetaGridStepDb = 10.0;
    int searchRCouplingModeIndex = 1;
    int searchBetaCandidateModeIndex = 1;
    double searchMaxColorationDb = 6.0;
    double searchMaxDirectDeviationDb = 6.0;
    int searchBeamWidth = 15;
    int searchTopK = 5;
    int searchPreferredPathIndex = 1;
    double searchCoarseMagnitudeJumpDb = 3.0;
    double searchCoarsePhaseJumpDegrees = 45.0;
    double searchFineMagnitudeJumpDb = 1.0;
    double searchFinePhaseJumpDegrees = 15.0;
    double searchRiskSegmentFractionPercent = 25.0;
    double searchBaseCorridorRDb = 7.5;
    double searchBaseCorridorBetaDb = 15.0;
    double searchRiskCorridorRDb = 10.0;
    double searchRiskCorridorBetaDb = 20.0;
};

struct MainViewState
{
    generation::Settings generator;
    juce::String generatorLoadError; // Read-only load diagnostic; never persisted.
    int xtcModeSchemaVersion = xtc_mode::currentSchemaVersion;
    int xtcModeIndex = xtc_mode::personalizedStatic;
    double baseBetaDb = -40.0;
    double amplitudeFreedom = 1.0;
    double outputGainDb = -6.0;
    double bypassGainOffsetDb = 0.0;
    double trGainOffsetDb = 0.0;
    bool xtcBypassed = true;
    juce::String betaExpression = "base";
    int filterLength = 4096;
    bool normaliseFirs = false;
    bool muteLeft = false;
    bool muteRight = false;
    int designMeasurementConditioningModeIndex = conditioningModeComboId (BrirConditioningMode::original);
    bool designFdwEnabled = false;
    double designFdwCycles = 6.0;
    double designTimeWindowMs = 10.0;
    bool averageLeftRightItdForDesign = false;
    bool headModelItdCorrection = false;
    double speakerResponseCeilingDb = -6.0;
    double publicStaticMaximumColorationDb = 5.0;
    double publicStaticMinimumRegularizationDb =
        adaptive::publicStaticDefaultMinimumRegularizationDb;
    int sharedDummySymmetrizeReferenceIndex = 1;
    int sharedDummyElevationAngleDeg = 0;
    int sharedDummyIpsilateralAngleDeg = 30;
    int sharedDummyContralateralAngleDeg = 30;
    int sharedDummyCrossEarItdOffsetUs = 0;
    shared_dummy_head::TrackingSettings sharedTrackingSettings;
    int publicStaticSolverRegularizationIndex = 3;
    bool staticPhaseFreedomEnabled = true;
    double staticPhaseFreedomLowCutoffHz = 150.0;
    double staticPhaseFreedomHighCutoffHz = 10000.0;
    double staticDirectPhaseFreedomDegrees = 20.0;
    double staticCrossPhaseFreedomDegrees = 60.0;
    double adaptiveWindowMs = 20.0;
    double adaptiveHopMs = 10.0;
    int designDelaySamples = 2048;
    int topLevelTabLayoutVersion = 1;
    int selectedTopLevelTabIndex = 0;
    int selectedXtcSubTabIndex = 0;
    int processorInputSourceModeIndex = 2; // New installations use SPARC Virtual AVR; saved choices remain.
    juce::String processorLoopbackDeviceId;
    juce::String processorPhysicalCaptureDeviceId;
    double processorLoopbackTargetLatencyMs = 20.0;
    bool headTrackingEnabled = false;
    int headTrackingOpenTrackPort = 4242;
    double headTrackingStaleTimeoutMs = 250.0;
    juce::String headTrackingInputSourceId = "managed-webcam";
    int headTrackingWebcamCameraIndex = -1;
    juce::String headTrackingWebcamCameraName;
    juce::String headTrackingWebcamHelperExecutableOverride;
    int headTrackingWebcamRequestedFps = 30;
    juce::String headTrackingWebcamQualityId = "balanced";
    bool auxOutputEnabled = false;
    int auxOutputDeviceCount = 0;
    int analysisSideIndex = 0;
    int analysisSmoothingModeIndex = smoothingComboId (FractionalOctaveSmoothingMode::octave12);
    int analysisSpeakerColorizationModeIndex = 1;
    bool analysisCompareOverlayEnabled = true;
    int analysisMeasurementGatingModeIndex = 0;
    double analysisMeasurementFdwCycles = 6.0;
    double analysisMeasurementTimeWindowMs = 10.0;
    int analysisFilterGatingModeIndex = 0;
    double analysisFilterFdwCycles = 6.0;
    double searchAWeight = 1.0;
    double searchCWeight = 1.0;
    double searchDWeight = 1.0;
    double searchContinuityWeight = 1.0;
    double searchRGridFloorDb = -30.0;
    double searchRGridStepDb = 5.0;
    double searchBetaGridFloorDb = -60.0;
    double searchBetaGridCeilingDb = 0.0;
    double searchBetaGridStepDb = 10.0;
    int searchRCouplingModeIndex = 1;
    int searchBetaCandidateModeIndex = 1;
    double searchMaxColorationDb = 6.0;
    double searchMaxDirectDeviationDb = 6.0;
    int searchBeamWidth = 15;
    int searchTopK = 5;
    int searchPreferredPathIndex = 1;
    double searchCoarseMagnitudeJumpDb = 3.0;
    double searchCoarsePhaseJumpDegrees = 45.0;
    double searchFineMagnitudeJumpDb = 1.0;
    double searchFinePhaseJumpDegrees = 15.0;
    double searchRiskSegmentFractionPercent = 25.0;
    double searchBaseCorridorRDb = 7.5;
    double searchBaseCorridorBetaDb = 15.0;
    double searchRiskCorridorRDb = 10.0;
    double searchRiskCorridorBetaDb = 20.0;
    juce::String selectedPresetName;
    juce::String selectedRoutingPresetName;
    std::vector<double> bandOffsetsDb;
    std::vector<double> residualCrossTargetBandsDb;
};

struct MeasurementPreferences
{
    // Local microphone endpoint preference; independent of Project/primary I/O.
    juce::String microphoneEndpointId;
    juce::String microphoneEndpointName;
    double binauralSweepStartHz = 10.0;
    double binauralSweepEndHz = 20000.0;
    double omnidirectionalSweepStartHz = 10.0;
    double omnidirectionalSweepEndHz = 20000.0;
    std::map<int, double> timingReferenceDistancesMetres;
};

struct AnalysisViewState
{
    int sideIndex = 0;
    int smoothingModeIndex = smoothingComboId (
        FractionalOctaveSmoothingMode::octave12);
    int measurementGatingModeIndex = 0;
    double measurementFdwCycles = 6.0;
    double measurementTimeWindowMs = 10.0;
};

class AppStateStore
{
public:
    explicit AppStateStore (juce::ApplicationProperties&, juce::File sharedDataRoot = {});
    void beginProjectSession() noexcept { projectSession = true; projectMainState.reset(); }
    bool isProjectSession() const noexcept { return projectSession; }
    juce::File recentProjectFile() const;
    void rememberProjectFile(const juce::File&) const;

    MainViewState loadMainViewState() const;
    void saveMainViewState (const MainViewState&) const;
    void deferMainViewState (const MainViewState&) const;
    void deferSelectedTopLevelTabState (int layoutVersion, int selectedIndex) const;
    void deferSelectedSpatialTabState (int selectedIndex) const;
    juce::var loadSpatialConfiguration() const;
    void deferSpatialConfiguration(const juce::var&) const;
    FractionalOctaveSmoothingMode loadRoomCorrectionDisplaySmoothing() const;
    void deferRoomCorrectionDisplaySmoothing(FractionalOctaveSmoothingMode) const;
    AnalysisViewState loadAnalysisViewState() const;
    void deferAnalysisViewState (const AnalysisViewState&) const;

    std::vector<FormulaPreset> loadFormulaPresets() const;
    void saveFormulaPresets (const std::vector<FormulaPreset>&) const;
    std::vector<XtcPreset> loadXtcPresets() const;
    void saveXtcPresets (const std::vector<XtcPreset>&) const;
    RoutingState loadRoutingState() const;
    void saveRoutingState (const RoutingState&) const;
    MeasurementPreferences loadMeasurementPreferences() const;
    void saveMeasurementPreferences (const MeasurementPreferences&) const;
    std::vector<RoutingPreset> loadRoutingPresets() const;
    void saveRoutingPresets (const std::vector<RoutingPreset>&) const;

    juce::String loadAudioDeviceStateXml() const;
    void saveAudioDeviceStateXml (const juce::String&) const;
    juce::String loadAuxOutputDeviceStateXml() const;
    void saveAuxOutputDeviceStateXml (const juce::String&) const;
    std::vector<juce::String> loadAuxOutputDeviceStateXmls() const;
    void saveAuxOutputDeviceStateXmls (const std::vector<juce::String>&) const;
    bool saveProjectDevices (const juce::File&, const juce::String& primary,
                             const std::vector<juce::String>& auxiliary, const MainViewState&) const;

    juce::String loadWindowState() const;
    void saveWindowState (const juce::String&) const;
    juce::File getBrirCacheFile() const;
    juce::File getHeadTrackedBrirCacheFile() const;
    juce::File getSharedDataDirectory() const;
    juce::File getSharedBrirDirectory() const;
    juce::File getSharedOrirDirectory() const;
    juce::File getSharedMicCalibrationDirectory() const;
    juce::File getSharedPredictedBrirDirectory() const;
    juce::File getSharedFilterDirectory() const;
    juce::File getSharedSettingsDirectory() const;
    juce::File getSharedDiagnosticsDirectory() const;

private:
    void writeMainViewState (const MainViewState&, bool forceSave) const;
    juce::PropertiesFile* getSettingsFile() const noexcept;
    static juce::String serialiseDoubleVector (const std::vector<double>&);
    static std::vector<double> deserialiseDoubleVector (const juce::String&);

    juce::ApplicationProperties& applicationProperties;
    const juce::File sharedDataRoot;
    bool projectSession = false;
    mutable std::optional<MainViewState> projectMainState;
};
} // namespace xtc
