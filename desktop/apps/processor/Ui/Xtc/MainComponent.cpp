#include "MainComponent.h"
#include "Xtc/Processing/FdrpCentreDesign.h"
#include "Xtc/Unavailable.h"
#include "HeadTracking/SceneListenerAdapter.h"
#include "Xtc/Design/XtcFilterWavExport.h"
#include "Xtc/Generation/GeneratorRenderer.h"

#include "SharedHrirSettingsComponent.h"
#include "HeadModelItdSettingsComponent.h"
#include "SharedTrackingSettingsComponent.h"
#include "SharedTrackingPosePolicy.h"
#include "Brir/BrirInterpolation.h"
#include "Brir/BrirSanityCheck.h"
#include "Capture/BrirMeasurementProcessor.h"
#include "UiTheme.h"
#include "InlineFeatureHost.h"
#include "ResponsiveCardLayout.h"
#include "Persistence/XtcPresetSerializer.h"
#include "Xtc/SharedDummyHead/SharedDummyHeadBrirBuilder.h"
#include "Xtc/SharedDummyHead/SharedDummyHeadSofaSource.h"
#include "Xtc/XtcModeIds.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace xtc
{
namespace
{
const auto bodyColour = ui::bodyColour();
const auto textColour = ui::textColour();

juce::String readableStatusFromDesign (const adaptive::Design& design)
{
    return design.summary
        + (generation::isFdrp(design.settings.generator.kind) ? "\nGamma is selected automatically over 20 Hz-20 kHz; the rendered-filter report below gives the actual value." : "\nGenerator: " + juce::String(generation::name(design.settings.generator.kind)) + "; no speaker-envelope flattening target.")
        + (generation::isResearchXtc(design.settings.generator.kind)
            ? juce::String::fromUTF8("\n전체 BRIR에서 연구 필터를 계산합니다. 설계 지연은 1920샘플로 고정됩니다.")
            : juce::String("\nTime Window conditions the design copy. FIR delay is reduced automatically within the quality limits."));
}

BrirSanityReport analyseLoadedMeasurementSanity (const BrirData& measurement)
{
    BrirSanityOptions options;
    options.expectedSamples = measurement.getNumSamples();
    options.expectedSampleRate = measurement.getSampleRate();
    return analyseBrirSanity (measurement, options);
}

juce::String appendSanityToStatus (juce::String status, const BrirSanityReport& report)
{
    if (report.severity != BrirSanitySeverity::ok)
        status << "\n" << report.oneLineSummary();

    return status;
}

constexpr int staticModeId = xtc_mode::personalizedStatic;
constexpr int sharedDummyStaticModeId = xtc_mode::sharedDummyStatic;
constexpr int headTrackedModeId = xtc_mode::measuredHeadTracking;
constexpr int sharedTrackedModeId = xtc_mode::sharedHeadTracking;
constexpr int headTrackedSubdivisionsPerMeasuredSpan = 2;
constexpr int headTrackedExpectedBankSize =
    2 * headTrackedSubdivisionsPerMeasuredSpan + 1;
constexpr double headTrackedCanonicalStep =
    1.0 / (double) headTrackedSubdivisionsPerMeasuredSpan;
constexpr int headTrackedLeftCell = 0;
constexpr int headTrackedLeftCentreCell = 1;
constexpr int headTrackedCentreCell = headTrackedSubdivisionsPerMeasuredSpan;
constexpr int headTrackedCentreRightCell = headTrackedCentreCell + 1;
constexpr int headTrackedRightCell = headTrackedExpectedBankSize - 1;
constexpr std::array<double, headTrackedExpectedBankSize>
    headTrackedProductionPositions { -1.0, -0.5, 0.0, 0.5, 1.0 };

const HeadTrackedBrirAnchor* findHeadTrackedAnchor (
    const HeadTrackedBrirBundle& bundle,
    double canonicalPosition,
    bool requireProduction = false)
{
    constexpr double tolerance = 1.0e-9;
    for (const auto& anchor : bundle.anchors)
    {
        if (std::abs (anchor.canonicalLateralPosition - canonicalPosition)
                <= tolerance
            && (! requireProduction
                || anchor.role == HeadTrackedBrirAnchorRole::production))
            return &anchor;
    }
    return nullptr;
}

int countHeadTrackedAnchors (
    const HeadTrackedBrirBundle& bundle,
    HeadTrackedBrirAnchorRole role)
{
    return (int) std::count_if (
        bundle.anchors.begin(), bundle.anchors.end(),
        [role] (const auto& anchor) { return anchor.role == role; });
}

juce::String headTrackedCellName (int cellIndex)
{
    switch (cellIndex)
    {
        case headTrackedLeftCell:        return "L";
        case headTrackedLeftCentreCell:  return "L-C";
        case headTrackedCentreCell:      return "C";
        case headTrackedCentreRightCell: return "C-R";
        case headTrackedRightCell:       return "R";
        default:                         return "?";
    }
}

juce::File normaliseWavExportTarget (const juce::File& chosenFile)
{
    if (chosenFile == juce::File())
        return {};

    auto target = chosenFile;
    if (! target.hasFileExtension (".wav"))
        target = target.getSiblingFile (target.getFileNameWithoutExtension() + ".wav");

    return target;
}

juce::File buildTimestampedSharedHrirFile (const juce::File& directory)
{
    const auto stamp = juce::Time::getCurrentTime().formatted ("%Y%m%d-%H%M%S");
    return directory.getChildFile ("shared-hrir-" + stamp + ".wav");
}

BrirConditioningOptions makeConditioningOptions (BrirConditioningMode mode,
                                                 double fdwCycles,
                                                 double timeWindowMs)
{
    BrirConditioningOptions options;
    options.mode = mode;
    options.fdwCycles = fdwCycles;
    options.timeWindowMs = timeWindowMs;
    return options;
}
} // namespace

class MainComponent::DesignJob final : public juce::ThreadPoolJob
{
public:
    DesignJob (juce::Component::SafePointer<MainComponent> ownerToNotify,
               xtc_mode::DesignRequestToken requestToUse,
               AudioEngine& audioEngineToUse,
               std::shared_ptr<BrirData> measurementToDesign,
               shared_dummy_head::Settings sharedDummyHeadSettingsToUse,
               shared_dummy_head::TrackingSettings geometryToUse,
               adaptive::Settings settingsToUse,
               std::shared_ptr<std::atomic<bool>> cancellationToUse)
        : juce::ThreadPoolJob ("static-xtc-design"),
          owner (std::move (ownerToNotify)),
          cancellation (std::move(cancellationToUse)),
          request (requestToUse),
          audioEngine (&audioEngineToUse),
          measurement (std::move (measurementToDesign)),
          sharedDummyHeadSettings (sharedDummyHeadSettingsToUse),
          geometry (std::move (geometryToUse)),
          settings (std::move (settingsToUse))
    {
    }

    JobStatus runJob() override
    {
        std::shared_ptr<BrirData> effectiveMeasurement = measurement;
        juce::String inputSummary;
        juce::String error;

        if (request.inputKind == DesignInputKind::sharedDummy)
        {
            auto buildResult = shared_dummy_head::buildSharedStaticBrir (sharedDummyHeadSettings, geometry);
            if (! buildResult)
            {
                error = buildResult.error;
            }
            else
            {
                effectiveMeasurement = std::move (buildResult.measurement);
                inputSummary = std::move (buildResult.summary);
            }
        }

        if (error.isEmpty() && effectiveMeasurement == nullptr)
            error = "Load a 4-channel BRIR before generating XTC.";

        if (request.inputKind == DesignInputKind::personalized && settings.headModelItdCorrection && error.isEmpty())
        {
            auto modelGeometry = geometry;
            modelGeometry.acousticModel = 2;
            modelGeometry.motionAxis = 0;
            auto reference = shared_dummy_head::buildSharedStaticBrir (sharedDummyHeadSettings, modelGeometry);
            settings.headModelItdReference = std::move (reference.measurement);
            settings.headModelItdUnavailableReason = std::move (reference.error);
        }

        std::shared_ptr<adaptive::Design> design;
        std::shared_ptr<DesignedFilterSet> renderedFilters;
        std::shared_ptr<AudioEngine::PreparedStaticFilterInstall>
            preparedStaticInstall;

        if (error.isEmpty())
        {
            const auto staticDesignSource = request.inputKind == DesignInputKind::sharedDummy
                ? (geometry.acousticModel == 0 ? adaptive::StaticDesignSource::sharedDummySymmetric
                   : geometry.acousticModel == 2 ? adaptive::StaticDesignSource::sharedGeometryBandLimited
                                                 : adaptive::StaticDesignSource::sharedGeometryAsymmetric)
                : adaptive::StaticDesignSource::personalizedMeasuredBrir;
            design = adaptive::createDesign (*effectiveMeasurement,
                                             settings,
                                             staticDesignSource);
        }

        if (error.isEmpty() && design != nullptr && design->isValid())
        {
            auto group=generation::singlePosition(design);
            if (!generation::publicStereoSupported (settings.generator)) error = xtcUnavailable;
            if(error.isEmpty())
            {
                auto generated=generation::renderBank({group},[this]{return isCancelled();});
                if(generated){renderedFilters=std::make_shared<DesignedFilterSet>(std::move(generated.filters.front()));design=group.centre; if(!group.unconditionedPositions.empty())effectiveMeasurement=group.unconditionedPositions[2];}
                else error=generated.error;
            }
            if(renderedFilters==nullptr) renderedFilters=std::make_shared<DesignedFilterSet>();
            if (renderedFilters->isValid() && error.isEmpty())
                preparedStaticInstall =
                    audioEngine->prepareStaticFilterInstall (*renderedFilters);
            else if (! renderedFilters->isValid() && error.isEmpty())
                error = renderedFilters->summary.isNotEmpty() ? renderedFilters->summary : "Static XTC FIR rendering failed.";
            if (error.isEmpty() && preparedStaticInstall == nullptr)
                error = "Static XTC convolution staging failed.";
        }

        juce::MessageManager::callAsync ([owner = owner,
                                          request = request,
                                          effectiveMeasurement = std::move (effectiveMeasurement),
                                          design = std::move (design),
                                          renderedFilters = std::move (renderedFilters),
                                          preparedStaticInstall = std::move (preparedStaticInstall),
                                          inputSummary = std::move (inputSummary),
                                          error = std::move (error)]() mutable
        {
            if (owner != nullptr)
                owner->handleDesignResult (request,
                                           std::move (effectiveMeasurement),
                                           std::move (design),
                                           std::move (renderedFilters),
                                           std::move (preparedStaticInstall),
                                           inputSummary,
                                           error);
        });
        return jobHasFinished;
    }

private:
    bool isCancelled() const { return shouldExit() || cancellation->load(std::memory_order_relaxed); }
    juce::Component::SafePointer<MainComponent> owner;
    std::shared_ptr<std::atomic<bool>> cancellation;
    xtc_mode::DesignRequestToken request;
    AudioEngine* audioEngine = nullptr;
    std::shared_ptr<BrirData> measurement;
    shared_dummy_head::Settings sharedDummyHeadSettings;
    shared_dummy_head::TrackingSettings geometry;
    adaptive::Settings settings;
};

class MainComponent::HeadTrackedDesignJob final : public juce::ThreadPoolJob
{
public:
    HeadTrackedDesignJob (
        juce::Component::SafePointer<MainComponent> ownerToNotify,
        xtc_mode::DesignRequestToken requestToUse,
        AudioEngine& audioEngineToUse,
        std::shared_ptr<HeadTrackedBrirBundle> bundleToDesign,
        adaptive::Settings settingsToUse,
        shared_dummy_head::Settings hrirToUse,
        shared_dummy_head::TrackingSettings geometryToUse,
        std::shared_ptr<std::atomic<bool>> cancellationToUse)
        : juce::ThreadPoolJob ("head-tracked-xtc-bank-design"),
          owner (std::move (ownerToNotify)),
          cancellation (std::move(cancellationToUse)),
          request (requestToUse),
          audioEngine (&audioEngineToUse),
          bundle (std::move (bundleToDesign)),
          settings (std::move (settingsToUse)),
          hrir (hrirToUse), geometry (std::move (geometryToUse))
    {
    }

    JobStatus runJob() override
    {
        static_assert (headTrackedBankSize
                       == (size_t) headTrackedExpectedBankSize);
        std::array<std::shared_ptr<BrirData>, headTrackedBankSize> measurements;
        std::array<std::shared_ptr<adaptive::Design>, headTrackedBankSize> designs;
        std::array<std::shared_ptr<DesignedFilterSet>, headTrackedBankSize> renderedFilters;
        std::array<std::shared_ptr<AudioEngine::PreparedStaticFilterInstall>,
                   headTrackedBankSize>
            preparedInstalls;
        juce::String interpolationSummary;
        juce::String error;

        const auto synthetic = request.inputKind == DesignInputKind::sharedTracking;
        if (synthetic && ! isCancelled())
        {
            auto bank = shared_dummy_head::buildSharedTrackingBank (hrir, geometry);
            measurements = std::move (bank.measurements);
            error = std::move (bank.error);
            interpolationSummary = std::move (bank.summary);
        }
        else if (bundle == nullptr)
            error = "Load a measured lateral BRIR bundle before generating Head Tracking XTC.";

        InterpolatedBrirBankResult interpolationBank;
        if (! synthetic && error.isEmpty() && ! isCancelled())
        {
            auto hasFiveMeasuredProductionAnchors = true;
            for (int cell = 0; cell < (int) headTrackedBankSize; ++cell)
            {
                const auto* anchor = findHeadTrackedAnchor (
                    *bundle, headTrackedProductionPositions[(size_t) cell],
                    true);
                if (anchor == nullptr || anchor->brir == nullptr)
                {
                    hasFiveMeasuredProductionAnchors = false;
                    break;
                }
                measurements[(size_t) cell] = anchor->brir;
            }

            if (hasFiveMeasuredProductionAnchors)
            {
                interpolationSummary =
                    "Five measured production positions are used directly.";
                const auto validationCount = countHeadTrackedAnchors (
                    *bundle, HeadTrackedBrirAnchorRole::validation);
                if (validationCount > 0)
                    interpolationSummary
                        << " " << juce::String (validationCount)
                        << " interleaved quality-check positions are retained "
                           "for offline corridor validation.";
            }
            else
            {
                const auto* left = findHeadTrackedAnchor (*bundle, -1.0, true);
                const auto* centre = findHeadTrackedAnchor (*bundle, 0.0, true);
                const auto* right = findHeadTrackedAnchor (*bundle, 1.0, true);
                if (countHeadTrackedAnchors (
                        *bundle, HeadTrackedBrirAnchorRole::production) != 3
                    || left == nullptr || centre == nullptr || right == nullptr)
                {
                    error =
                        "The lateral BRIR bundle needs production anchors at "
                        "-1, -0.5, 0, +0.5, and +1, or a legacy -1/0/+1 set.";
                }
                else
                {
                    BrirInterpolationOptions interpolationOptions;
                    interpolationOptions.expectedDirectSample =
                        BrirMeasurementProcessor::ProcessingOptions {}.preRollSamples;
                    interpolationBank = buildInterpolatedLateralBrirBank (
                        left->brir, centre->brir, right->brir,
                        headTrackedSubdivisionsPerMeasuredSpan,
                        interpolationOptions);
                    if (! interpolationBank)
                        error = interpolationBank.error;
                    else if (interpolationBank.nodes.size()
                             != headTrackedBankSize)
                        error =
                            "BRIR interpolation returned an unexpected Head "
                            "Tracking bank size.";
                    else
                    {
                        for (int cell = 0;
                             cell < (int) headTrackedBankSize; ++cell)
                            measurements[(size_t) cell] =
                                interpolationBank.nodes[(size_t) cell].brir;
                        interpolationSummary =
                            "Legacy three-position bundle: "
                            + interpolationBank.diagnosticsSummary;
                    }
                }
            }
        }
        else if (error.isEmpty() && isCancelled())
        {
            error = "Head Tracking XTC bank generation was superseded.";
        }

        shared_dummy_head::TrackingBankBuildResult itdReferences;
        if (! synthetic && settings.headModelItdCorrection && error.isEmpty() && ! isCancelled())
        {
            if (bundle->lateralCoordinateSpace != head_tracking::LateralCoordinateSpace::openTrackXCentimetres)
                settings.headModelItdUnavailableReason = "Recorded tracking positions have no centimetre scale. Raw bundle is retained; live camera scale is not a measurement calibration.";
            else
            {
                auto modelGeometry = geometry;
                modelGeometry.acousticModel = 2;
                modelGeometry.motionAxis = 0;
                modelGeometry.lateralRangeCm = bundle->rawLateralSpan;
                itdReferences = shared_dummy_head::buildSharedTrackingBank (hrir, modelGeometry);
                settings.headModelItdUnavailableReason = itdReferences.error;
                if (itdReferences)
                    for (size_t cell = 0; cell < measurements.size(); ++cell)
                    {
                        if (measurements[cell] == nullptr) break; // Existing missing-anchor failure owns this case.
                        const auto check = correctBrirItdToHeadModel (*measurements[cell], *itdReferences.measurements[cell]);
                        if (! check.report.applied)
                        {
                            settings.headModelItdUnavailableReason = "Entire bank correction skipped at "
                                + headTrackedCellName ((int) cell) + ": " + check.report.reason;
                            itdReferences.measurements = {};
                            break; // Never mix corrected and uncorrected plants in one tracking bank.
                        }
                    }
            }
        }

        for (int cell = 0; cell < (int) headTrackedBankSize && error.isEmpty(); ++cell)
        {
            if (isCancelled())
            {
                error = "Head Tracking XTC bank generation was superseded.";
                break;
            }

            if (measurements[(size_t) cell] == nullptr)
            {
                error = "The " + headTrackedCellName (cell)
                      + " BRIR is missing from the Head Tracking bundle.";
                break;
            }

            auto cellSettings = settings;
            if (! synthetic && cellSettings.headModelItdCorrection)
                cellSettings.headModelItdReference = itdReferences.measurements[(size_t) cell];
            designs[(size_t) cell] = adaptive::createDesign (
                *measurements[(size_t) cell], cellSettings,
                synthetic ? (geometry.acousticModel == 2 ? adaptive::StaticDesignSource::sharedGeometryBandLimited
                                                       : adaptive::StaticDesignSource::sharedGeometryAsymmetric)
                          : adaptive::StaticDesignSource::personalizedMeasuredBrir);
            if (designs[(size_t) cell] == nullptr
                || ! designs[(size_t) cell]->isValid())
            {
                error = "Head Tracking XTC design failed for the "
                      + headTrackedCellName (cell) + " anchor.";
                break;
            }

        }

        std::vector<generation::DesignGroup> groups;
        if(error.isEmpty())
        {
            for(int cell=0;cell<(int)headTrackedBankSize && error.isEmpty();++cell)
            {
                auto g=generation::singlePosition(designs[(size_t)cell]);
                g.coordinates[0] = headTrackedProductionPositions[(size_t)cell];
                designs[(size_t)cell]=g.centre;groups.push_back(std::move(g));
            }
        }
        if(error.isEmpty()) generation::alignSharedNeighbourhoodOrigins(groups,error);
        if(error.isEmpty())
        {
            for(size_t i=0;i<groups.size();++i){designs[i]=groups[i].centre;if(!groups[i].unconditionedPositions.empty())measurements[i]=groups[i].unconditionedPositions[2];}
            auto generated=generation::renderBank(groups,[this]{return isCancelled();});
            if(!generated)error=generated.error;
            else for(size_t cell=0;cell<generated.filters.size();++cell)
                renderedFilters[cell]=std::make_shared<DesignedFilterSet>(std::move(generated.filters[cell]));
        }
        for (int cell = 0; cell < (int) headTrackedBankSize && error.isEmpty(); ++cell)
        {
            preparedInstalls[(size_t) cell] = audioEngine->prepareStaticFilterInstall (
                *renderedFilters[(size_t) cell]);
            if (preparedInstalls[(size_t) cell] == nullptr
                || ! preparedInstalls[(size_t) cell]->isValid())
            {
                error = "Head Tracking convolution staging failed for the "
                      + headTrackedCellName (cell) + " anchor.";
            }
        }

        AudioEngine::shareTrackingRmsReference(preparedInstalls);
        juce::MessageManager::callAsync (
            [owner = owner,
             request = request,
             measurements = std::move (measurements),
             designs = std::move (designs),
             renderedFilters = std::move (renderedFilters),
             preparedInstalls = std::move (preparedInstalls),
             interpolationSummary = std::move (interpolationSummary),
             error = std::move (error)]() mutable
            {
                if (owner != nullptr)
                    owner->handleHeadTrackedDesignResult (
                        request, std::move (measurements), std::move (designs),
                        std::move (renderedFilters), std::move (preparedInstalls),
                        std::move (interpolationSummary),
                        std::move (error));
            });
        return jobHasFinished;
    }

private:
    bool isCancelled() const { return shouldExit() || cancellation->load(std::memory_order_relaxed); }
    juce::Component::SafePointer<MainComponent> owner;
    std::shared_ptr<std::atomic<bool>> cancellation;
    xtc_mode::DesignRequestToken request;
    AudioEngine* audioEngine = nullptr;
    std::shared_ptr<HeadTrackedBrirBundle> bundle;
    adaptive::Settings settings;
    shared_dummy_head::Settings hrir;
    shared_dummy_head::TrackingSettings geometry;
};

class MainComponent::HeadTrackedPrepareJob final : public juce::ThreadPoolJob
{
public:
    HeadTrackedPrepareJob (
        juce::Component::SafePointer<MainComponent> ownerToNotify,
        HeadTrackedPrepareToken tokenToUse,
        AudioEngine& audioEngineToUse,
        std::shared_ptr<DesignedFilterSet> filtersToPrepare,
        std::shared_ptr<const spatial::RmsFirBank> referenceToUse)
        : juce::ThreadPoolJob ("head-tracked-xtc-anchor-prepare"),
          owner (std::move (ownerToNotify)),
          token (tokenToUse),
          audioEngine (&audioEngineToUse),
          filters (std::move (filtersToPrepare)), reference(std::move(referenceToUse))
    {
    }

    JobStatus runJob() override
    {
        std::shared_ptr<AudioEngine::PreparedStaticFilterInstall> prepared;
        if (filters != nullptr && filters->isValid() && ! shouldExit())
            prepared = audioEngine->prepareStaticFilterInstall (*filters);
        if(prepared)prepared->useRmsReference(reference);

        juce::MessageManager::callAsync (
            [owner = owner, token = token, prepared = std::move (prepared)]() mutable
            {
                if (owner != nullptr)
                    owner->handleHeadTrackedPrepareResult (token, std::move (prepared));
            });
        return jobHasFinished;
    }

private:
    juce::Component::SafePointer<MainComponent> owner;
    HeadTrackedPrepareToken token;
    AudioEngine* audioEngine = nullptr;
    std::shared_ptr<DesignedFilterSet> filters;
    std::shared_ptr<const spatial::RmsFirBank> reference;
};

class MainComponent::RetiredCacheLoadResultJob final : public juce::ThreadPoolJob
{
public:
    explicit RetiredCacheLoadResultJob (std::shared_ptr<void> resultToRelease)
        : juce::ThreadPoolJob ("retire-measurement-cache-result"),
          result (std::move (resultToRelease))
    {
    }

    JobStatus runJob() override
    {
        result.reset();
        return jobHasFinished;
    }

private:
    std::shared_ptr<void> result;
};

struct CachedMeasurementLoadResult
{
    std::shared_ptr<BrirData> measurement;
    juce::String sanitySummary;
    juce::String error;
};

struct CachedHeadTrackedBundleLoadResult
{
    std::shared_ptr<HeadTrackedBrirBundle> bundle;
    juce::String error;
};
MainComponent::MainComponent (AppStateStore& stateStore, AudioEngine& engineToUse,
                              head_tracking::HeadTrackingService& headTrackingService, bool restoreCachedInputs)
    : appStateStore (stateStore),
      audioEngine (engineToUse),
      headTrackingService (headTrackingService)
{
    addAndMakeVisible (headTrackingMonitorButton);
    ui::styleSecondaryButton (headTrackingMonitorButton);
    headTrackingMonitorButton.setComponentID ("open-head-tracking-monitor");
    headTrackingMonitorButton.onClick = [this]
    {
        if (headTrackingPageRequested) headTrackingPageRequested();
    };

    for (auto* button : { &loadMeasurementButton, &exportSharedHrirButton, &exportFiltersButton, &sharedTrackingHrirButton, &clearFiltersButton, &bypassXtcFilterButton,
                          &newPresetButton, &savePresetButton, &deletePresetButton })
    {
        addAndMakeVisible (*button);
        ui::styleSecondaryButton (*button);
    }

    ui::stylePrimaryButton (savePresetButton);
    ui::styleDangerButton (deletePresetButton);
    ui::styleDangerButton (clearFiltersButton);
    addAndMakeVisible (presetBox);
    if(appStateStore.isProjectSession())
        for(juce::Component* c:std::initializer_list<juce::Component*>{&presetBox,&newPresetButton,&savePresetButton,&deletePresetButton})c->setVisible(false);
    loadMeasurementButton.setComponentID("xtc.importBrir");
    sourceSummaryLabel.setComponentID("xtc.sourceSummary");
    ui::stylePrimaryButton (loadMeasurementButton);
    exportFiltersButton.setComponentID("xtc.exportFourChannelFir");
    exportFiltersButton.setTooltip("Exact installed float32 FIR. WAV channels: Input L -> Speaker L, Input L -> Speaker R, Input R -> Speaker L, Input R -> Speaker R (FLL, FLR, FRL, FRR). No gain or normalization.");
    exportFiltersButton.onClick=[this]{exportInstalledFilters();};
    addChildComponent (measurementSummaryEditor);
    addChildComponent (statusEditor);
    for (auto* label : { &sourceSummaryLabel, &generationSummaryLabel, &itdSummaryLabel })
    {
        addAndMakeVisible (*label);
        label->setFont (juce::FontOptions (18.0f));
        label->setColour (juce::Label::textColourId, ui::textColour());
        label->setJustificationType (juce::Justification::topLeft);
    }
    for (auto* button : { &sourceDetailsButton, &generationDetailsButton, &itdDetailsButton })
    { addAndMakeVisible (*button); ui::styleSecondaryButton (*button); }
    sourceDetailsButton.setComponentID ("xtc.sourceDetails");
    generationDetailsButton.setComponentID ("xtc.generationDetails");
    itdDetailsButton.setComponentID ("xtc.itdDetails");
    sourceDetailsButton.onClick = [this] { showDiagnosticReport (juce::String::fromUTF8("BRIR 소스 상세"), measurementSummaryEditor); };
    generationDetailsButton.onClick = [this] { showDiagnosticReport (juce::String::fromUTF8("XTC 생성 결과"), statusEditor); };
    itdDetailsButton.onClick = [this] { showDiagnosticReport (juce::String::fromUTF8("머리 모델 ITD 결과"), headModelItdReportEditor); };

    auto configureReadOnlyPanel = [] (juce::TextEditor& editor)
    {
        editor.setMultiLine (true, true);
        editor.setReadOnly (true);
        editor.setCaretVisible (false);
        editor.setScrollbarsShown (true);
        editor.setPopupMenuEnabled (true);
        ui::styleTextEditor (editor);
        ui::restyleEditorContent (editor, juce::FontOptions (16.0f));
    };

    configureReadOnlyPanel (measurementSummaryEditor);
    configureReadOnlyPanel (statusEditor);
    addChildComponent (headModelItdReportEditor);
    configureReadOnlyPanel (headModelItdReportEditor);
    headModelItdReportEditor.setScrollbarsShown (true);
    addAndMakeVisible (headModelItdSetupButton);
    headModelItdSetupButton.onClick = [this] { openHeadModelItdSettingsDialog(); };
    headModelItdToggle.setTooltip ("Correct a design copy to Geometry + 5128 direct-arrival ITD before windowing. Original BRIR is preserved. Check model geometry first; uncertain responses are skipped.");

    for (auto* toggle : { &muteLeftToggle, &muteRightToggle, &headModelItdToggle })
    {
        addAndMakeVisible (*toggle);
        toggle->setColour (juce::ToggleButton::textColourId, textColour);
        toggle->setColour (juce::ToggleButton::tickColourId, ui::darkTickColour());
    }

    for (auto* label : { &preampLabel, &trGainLabel, &bypassGainLabel, &filterLengthLabel, &designDelayLabel,
                         &designFdwCyclesLabel, &publicStaticMaximumColorationLabel,
                         &publicStaticMinimumRegularizationLabel,
                         &designConditioningModeLabel, &designTimeWindowLabel, &modeLabel, &sourceFamilyLabel })
    {
        addAndMakeVisible (*label);
        label->setColour (juce::Label::textColourId, textColour);
        label->setFont (juce::FontOptions (18.0f));
    }

    preampSlider.setComponentID ("xtc.preamp");
    bypassGainSlider.setComponentID ("xtc.bypassGain");
    muteLeftToggle.setComponentID ("xtc.muteLeft");
    muteRightToggle.setComponentID ("xtc.muteRight");
    preampLabel.setText (juce::String::fromUTF8("XTC 입력 게인"), juce::dontSendNotification);
    preampSlider.setTooltip ("Gain applied before XTC. Check Runtime Peak for actual output overload. "
                            "Worst-case FIR estimates are informational and never force XTC bypass.");
    trGainLabel.setText (juce::String::fromUTF8("TR 게인 차이"), juce::dontSendNotification);
    trGainSlider.setComponentID ("trGainOffset");
    trGainSlider.setTooltip ("Extra gain for TR outputs only, after TR processing and before output protection. Excluded from measurement. Default 0 dB.");
    bypassGainLabel.setText (juce::String::fromUTF8("우회 게인 차이"), juce::dontSendNotification);
    filterLengthLabel.setText (juce::String::fromUTF8("필터 길이"), juce::dontSendNotification);
    designDelayLabel.setText (juce::String::fromUTF8("필터 지연"), juce::dontSendNotification);
    addAndMakeVisible (automaticDelayValue);
    automaticDelayValue.setColour (juce::Label::textColourId, textColour);
    automaticDelayValue.setFont (juce::FontOptions (16.0f));
    automaticDelayValue.setText (juce::String::fromUTF8("자동 · 생성 후 표시"), juce::dontSendNotification);
    automaticDelayValue.setTooltip ("Installed filter design delay, not the impulse peak or total device latency. "
                                   "New generators search shorter delays within quality limits; Original trims negligible leading content. "
                                   "Tracking filters share one delay. Settled XTC bypass removes XTC latency; output DSP/delay and device buffers remain.");
    designConditioningModeLabel.setText (juce::String::fromUTF8("설계용 응답 전처리"), juce::dontSendNotification);
    designFdwCyclesLabel.setText (juce::String::fromUTF8("FDW 주기 수"), juce::dontSendNotification);
    designTimeWindowLabel.setText (juce::String::fromUTF8("시간 창"), juce::dontSendNotification);
    publicStaticMaximumColorationLabel.setText (juce::String::fromUTF8("최대 음색 변화 (Gamma)"), juce::dontSendNotification);
    const auto maximumColorationTooltip = juce::String (
        "Frequency-domain matrix gain ceiling, not an instantaneous sample-peak limit. "
        "Lower values apply stronger regularization. Watch Runtime Peak for actual output overload.");
    publicStaticMaximumColorationLabel.setTooltip (maximumColorationTooltip);
    publicStaticMaximumColorationSlider.setTooltip (maximumColorationTooltip);
    publicStaticMinimumRegularizationLabel.setText (juce::String::fromUTF8("최소 정규화 (Beta)"), juce::dontSendNotification);
    const auto minimumRegularizationTooltip = juce::String (
        "All-frequency Tikhonov beta floor, displayed as 10*log10(beta). "
        "Off preserves the paper's exact beta=0 P bands. -50 dB applies beta=1e-5 "
        "for practical measured-BRIR stability; it does not raise S_hat to Gamma.");
    publicStaticMinimumRegularizationLabel.setTooltip (minimumRegularizationTooltip);
    publicStaticMinimumRegularizationSlider.setTooltip (minimumRegularizationTooltip);
    modeLabel.setText (juce::String::fromUTF8("방식"), juce::dontSendNotification);
    sourceFamilyLabel.setText (juce::String::fromUTF8("소스"), juce::dontSendNotification);

    auto setupSlider = [] (juce::Slider& slider, double min, double max, double step, const juce::String& suffix, double reset)
    {
        slider.setRange (min, max, step);
        slider.setTextValueSuffix (suffix);
        slider.setDoubleClickReturnValue (true, reset);
    };

    for (auto* slider : { &preampSlider, &trGainSlider, &bypassGainSlider, &designDelaySlider,
                          &designFdwCyclesSlider, &designTimeWindowSlider,
                          &publicStaticMaximumColorationSlider,
                          &publicStaticMinimumRegularizationSlider })
    {
        addAndMakeVisible (*slider);
        ui::styleSliderTextBox (*slider);
    }

    setupSlider (preampSlider,
                 AudioEngine::minimumXtcInputGainDb,
                 AudioEngine::maximumXtcInputGainDb,
                 0.1,
                 " dB",
                 -6.0);
    setupSlider (trGainSlider, -24.0, 12.0, 0.1, " dB", 0.0);
    setupSlider (bypassGainSlider, -24.0, 12.0, 0.1, " dB", 0.0);
    for (auto* slider : { &preampSlider, &bypassGainSlider })
    {
        slider->setSliderStyle (juce::Slider::IncDecButtons);
        slider->setTextBoxStyle (juce::Slider::TextBoxLeft, false, 104, 32);
        slider->setIncDecButtonsMode (juce::Slider::incDecButtonsDraggable_AutoDirection);
    }
    trGainSlider.setVisible (false);
    trGainLabel.setVisible (false);
    bypassGainSlider.setTooltip ("Level offset when Speaker XTC is bypassed. The active XTC signal keeps its Preamp setting.");
    setupSlider (designDelaySlider, 0.0, 4095.0, 1.0, " samples", 2048.0);
    setupSlider (designFdwCyclesSlider, 1.0, 12.0, 0.1, " cycles", 6.0);
    setupSlider (designTimeWindowSlider, 1.0, 250.0, 0.5, " ms", 10.0);
    setupSlider (publicStaticMaximumColorationSlider, 0.0, 12.0, 0.1, " dB", 5.0);
    setupSlider (publicStaticMinimumRegularizationSlider,
                 adaptive::publicStaticMinimumRegularizationOffDb,
                 adaptive::publicStaticMaximumMinimumRegularizationDb,
                 1.0,
                 "",
                 adaptive::publicStaticDefaultMinimumRegularizationDb);
    publicStaticMinimumRegularizationSlider.textFromValueFunction = [] (double value)
    {
        return value <= adaptive::publicStaticMinimumRegularizationOffDb + 0.5
            ? juce::String ("Off")
            : juce::String (value, 0) + " dB";
    };
    publicStaticMinimumRegularizationSlider.valueFromTextFunction = [] (const juce::String& text)
    {
        return text.trim().equalsIgnoreCase ("Off")
            ? adaptive::publicStaticMinimumRegularizationOffDb
            : text.getDoubleValue();
    };

    for (const int length : { 1024, 2048, 4096, 8192, 16384 })
        filterLengthBox.addItem (juce::String (length), length);
    designConditioningModeBox.addItem (juce::String::fromUTF8("원본"), conditioningModeComboId (BrirConditioningMode::original));
    designConditioningModeBox.addItem ("FDW", conditioningModeComboId (BrirConditioningMode::fdw));
    designConditioningModeBox.addItem (juce::String::fromUTF8("시간 창"), conditioningModeComboId (BrirConditioningMode::timeWindow));
    addAndMakeVisible (filterLengthBox);
    addAndMakeVisible (designConditioningModeBox);
    addAndMakeVisible (generatorControls);
    generatorControls.onChange=[this]
    {
        ++designInputRevision;
        refreshModeUi(); saveStateToStore(); queueAutoDesignRefresh();
    };
    generatorControls.onPreferredHeightChanged=[this]{refreshParentLayout();resized();};
    addChildComponent (modeBox);
    sourceFamilyBox.addItem (juce::String::fromUTF8("개인 측정"), 1);
    sourceFamilyBox.addItem (juce::String::fromUTF8("공유 모델"), 2);
    sourceFamilyBox.setComponentID ("xtc.sourceFamily");
    sourceLayoutBox.addItem (juce::String::fromUTF8("고정 XTC"), 1);
    sourceLayoutBox.addItem (juce::String::fromUTF8("머리 추적 XTC"), 2);
    sourceLayoutBox.setComponentID ("xtc.sourceLayout");
    sourceLayoutBox.setTooltip ("Static XTC uses one source response. Tracking XTC uses the measured BRIR bundle or the Shared tracking model.");
    addAndMakeVisible (sourceFamilyBox);
    addAndMakeVisible (sourceLayoutBox);
    sourceFamilyBox.onChange = [this] { setSharedSource (sourceFamilyBox.getSelectedId() == 2); };
    sourceLayoutBox.onChange = [this]
    {
        const bool tracking = sourceLayoutBox.getSelectedId() == 2;
        modeBox.setSelectedId (usesSharedSource()
            ? (tracking ? sharedTrackedModeId : sharedDummyStaticModeId)
            : (tracking ? headTrackedModeId : staticModeId), juce::sendNotificationSync);
    };
    rebuildModeOptions();
    modeBox.setSelectedId (staticModeId, juce::dontSendNotification);

    runtimePeakMeter = std::make_unique<RuntimePeakMeterComponent> (audioEngine);
    addAndMakeVisible (*runtimePeakMeter);

    designDelaySlider.onValueChange = [this]
    {
        saveStateToStore();
        queueAutoDesignRefresh();
    };
    designConditioningModeBox.onChange = [this]
    {
        const auto mode = conditioningModeFromComboId (designConditioningModeBox.getSelectedId());
        designFdwCyclesLabel.setVisible (mode == BrirConditioningMode::fdw);
        designFdwCyclesSlider.setVisible (mode == BrirConditioningMode::fdw);
        designTimeWindowLabel.setVisible (mode == BrirConditioningMode::timeWindow);
        designTimeWindowSlider.setVisible (mode == BrirConditioningMode::timeWindow);
        saveStateToStore();
        updateMeasurementText();
        refreshParentLayout();
        resized();
        queueAutoDesignRefresh();
    };
    designFdwCyclesSlider.onValueChange = [this]
    {
        saveStateToStore();
        queueAutoDesignRefresh();
    };
    designTimeWindowSlider.onValueChange = [this]
    {
        saveStateToStore();
        queueAutoDesignRefresh();
    };
    headModelItdToggle.onClick = [this]
    {
        saveStateToStore();
        updateMeasurementText();
        queueAutoDesignRefresh();
    };
    auto queueRuntimeSettingsRefresh = [this]
    {
        saveStateToStore();
        queueAutoDesignRefresh();
    };
    publicStaticMaximumColorationSlider.onValueChange = [queueRuntimeSettingsRefresh]
    {
        queueRuntimeSettingsRefresh();
    };
    publicStaticMinimumRegularizationSlider.onValueChange = [queueRuntimeSettingsRefresh]
    {
        queueRuntimeSettingsRefresh();
    };
    modeBox.onChange = [this]
    {
        invalidateFeatureEditors();
        delete sharedTrackingSettingsWindow.getComponent();
        delete sharedHrirSettingsWindow.getComponent();
        refreshModeUi();
        saveStateToStore();
        applySpatialProcessingModeContractChange();
    };

    filterLengthBox.onChange = [this]
    {
        refreshDelayRange();
        saveStateToStore();
        queueAutoDesignRefresh();
    };

    presetBox.setEditableText (true);
    presetBox.onChange = [this]
    {
        const auto index = presetBox.getSelectedItemIndex();
        if (juce::isPositiveAndBelow (index, (int) xtcPresets.size()))
            applyPreset (xtcPresets[(size_t) index]);
    };

    sharedTrackingHrirButton.onClick = [this] { openSharedHrirSettingsDialog(); };
    loadMeasurementButton.onClick = [this]
    {
        if (isSharedTrackingModeSelected())
        {
            if (headTrackingPageRequested) headTrackingPageRequested();
        }
        else if (isSharedDummyStaticModeSelected())
            openSharedTrackingSettingsDialog();
        else if (isHeadTrackingModeSelected())
            chooseHeadTrackedBundleFile();
        else
            chooseMeasurementFile();
    };
    exportSharedHrirButton.onClick = [this] { exportCurrentSharedHrir(); };
    clearFiltersButton.onClick = [this] { clearActiveDesign(); };
    bypassXtcFilterButton.setTriggeredOnMouseDown (true);
    bypassXtcFilterButton.onClick = [this]
    {
        const auto shouldBypass = ! audioEngine.isXtcBypassed();
        audioEngine.setXtcBypassed (shouldBypass);
        if (shouldBypass
            && juce::isPositiveAndBelow (
                pendingCleanBypassHeadTrackedCell,
                (int) headTrackedBankSize))
            updateHeadTrackedRuntimeStatus (
                "Waiting for clean bypass before installing the prepared Head Tracking FIR.");
        refreshBypassButton();
        saveStateToStore();
    };
    muteLeftToggle.onClick = [this]
    {
        audioEngine.setInputChannelMuted (0, muteLeftToggle.getToggleState());
        saveStateToStore();
    };
    muteRightToggle.onClick = [this]
    {
        audioEngine.setInputChannelMuted (1, muteRightToggle.getToggleState());
        saveStateToStore();
    };
    newPresetButton.onClick = [this] { savePresetAsNew(); };
    savePresetButton.onClick = [this] { savePresetOverwrite(); };
    deletePresetButton.onClick = [this] { deleteSelectedPreset(); };

    restoreStateFromStore();
    refreshModeUi();
    if (restoreCachedInputs)
    {
        restoreCachedMeasurementIfAvailable();
        restoreCachedHeadTrackedBundleIfAvailable();
    }
    updateMeasurementText();
    refreshDelayRange();
    refreshPresetOptions();
    if(appStateStore.isProjectSession())
        for(const auto source:{MeasurementCacheLoadCoordinator::Source::brir,MeasurementCacheLoadCoordinator::Source::headTrackedBundle})
        {
            const auto file=source==MeasurementCacheLoadCoordinator::Source::brir?appStateStore.getBrirCacheFile():appStateStore.getHeadTrackedBrirCacheFile();
            if(const auto identity=MeasurementCacheLoadCoordinator::FileIdentity::fromFile(file))cacheLoadCoordinator.markHandled(source,*identity);
        }
    refreshBypassButton();
    audioEngine.addChangeListener (this);
    // Head-pose selection is bounded message-thread control work. 30 Hz keeps
    // selection latency useful without moving tracker locks into the callback.
    startTimerHz (30);
    ui::applyThemeRecursively (*this);

    if (xtc_mode::hasUsableDesignInput (getCurrentDesignInputKind()))
    {
        startupBypassState = audioEngine.isXtcBypassed();
        startupBypassRestorePending = true;
        startupAutoGeneratePending = true;
        audioEngine.setSpeakerOutputSuppressed (true);
        auto startupStatus = isSharedDummyStaticModeSelected()
            ? juce::String ("Shared Dummy Head source selected. Auto-generating XTC. Speaker output is muted until the first design is ready.")
            : isHeadTrackingModeSelected()
                ? juce::String ("Tracking source restored. Generating the five-position XTC bank. Audio is muted until Centre is ready.")
                : juce::String ("Cached BRIR restored. Auto-generating XTC. Speaker output is muted until the first design is ready.");
        if (isPersonalizedStaticModeSelected() && measurement != nullptr)
            startupStatus = appendSanityToStatus (std::move (startupStatus), analyseLoadedMeasurementSanity (*measurement));
        updateStatus (startupStatus);
        requestDesign();
    }
}


struct MainComponent::FeatureEditorSession
{
    std::uint64_t generation=0,restoreGeneration=0,inputRevision=0,routingRevision=0;
    int mode=0;bool shared=false;
    const BrirData* measurement=nullptr;
    const HeadTrackedBrirBundle* bundle=nullptr;
    shared_dummy_head::Settings hrir;
    shared_dummy_head::TrackingSettings tracking;
    juce::Component::SafePointer<juce::Component> editor;
    juce::Component::SafePointer<ui::InlineFeatureHost> host;
};

void MainComponent::refreshFeatureEditorContext(FeatureEditorSession& context) const
{
    context.restoreGeneration=audioEngine.getRoutingRestoreGeneration();
    context.routingRevision=audioEngine.getRoutingRevision();
    context.inputRevision=designInputRevision;context.mode=modeBox.getSelectedId();
    context.shared=usesSharedSource();context.measurement=measurement.get();context.bundle=headTrackedBundle.get();
    context.hrir=sharedDummyHeadSettings;context.tracking=sharedTrackingSettings;
}
bool MainComponent::featureEditorContextCurrent(const std::shared_ptr<FeatureEditorSession>& context) const
{
    if(!context||featureEditorSession!=context||context->generation!=featureEditorGeneration
        ||!isEnabled()||audioEngine.getMeasurementSession().isMeasurementWorkflowBusy()
        ||!context->editor||!context->host||!context->host->isEnabled()
        ||context->host->currentEditor()!=context->editor.getComponent()
        ||context->restoreGeneration!=audioEngine.getRoutingRestoreGeneration()
        ||context->routingRevision!=audioEngine.getRoutingRevision()
        ||context->inputRevision!=designInputRevision||context->mode!=modeBox.getSelectedId()
        ||context->shared!=usesSharedSource()||context->measurement!=measurement.get()
        ||context->bundle!=headTrackedBundle.get()||context->tracking!=sharedTrackingSettings)return false;
    const auto& a=context->hrir;const auto& b=sharedDummyHeadSettings;
    return a.symmetrizeReference==b.symmetrizeReference&&a.ipsilateralAngleDeg==b.ipsilateralAngleDeg
        &&a.elevationAngleDeg==b.elevationAngleDeg&&a.contralateralAngleDeg==b.contralateralAngleDeg
        &&a.crossEarItdOffsetUs==b.crossEarItdOffsetUs;
}
void MainComponent::presentFeatureEditor(std::unique_ptr<juce::Component> content,const juce::String& title,
                                       const std::shared_ptr<FeatureEditorSession>& context)
{
    if(!content||!context||!isEnabled()||audioEngine.getMeasurementSession().isMeasurementWorkflowBusy())return;
    const juce::Component::SafePointer<MainComponent> safe(this);
    const auto resolve=resolveInlineFeatureHost;
    auto* host=resolve?resolve():nullptr;
    if(!safe)return;
    if(!host||!host->isEnabled()||host->active())
    {safe->updateStatus(juce::String::fromUTF8("현재 편집기를 먼저 마치거나 닫은 뒤 XTC 설정을 여세요."));return;}
    context->generation=++safe->featureEditorGeneration;
    safe->refreshFeatureEditorContext(*context);context->editor=content.get();context->host=host;
    safe->featureEditorSession=context;
    if(!host->push(std::move(content),title)&&safe&&safe->featureEditorSession==context)
        safe->featureEditorSession.reset();
}
void MainComponent::invalidateFeatureEditors()
{
    ++featureEditorGeneration;
    auto context=std::move(featureEditorSession);featureEditorSession.reset();
    if(!context)return;
    // Only this owner's still-current content may be destroyed. A replacement
    // belonging to another feature must never be dismissed by a stale owner.
    if(context->editor)context->editor->setEnabled(false);
    if(context->host&&context->editor&&context->host->currentEditor()==context->editor.getComponent())
        context->host->invalidate();
}
void MainComponent::rejectFeatureEditor(const std::shared_ptr<FeatureEditorSession>& context)
{
    if(featureEditorSession!=context)return;
    updateStatus(juce::String::fromUTF8("XTC 모드·소스 또는 출력 설정이 바뀌어 이전 편집 내용을 반영하지 않았습니다. 다시 여세요."));
    if(context&&context->editor)context->editor->setEnabled(false);
    const juce::Component::SafePointer<MainComponent> safe(this);
    // The explicit Apply component may update its own status after returning
    // from the callback. Destruction must wait until that callback unwinds.
    juce::MessageManager::callAsync([safe,context]
    {if(safe&&safe->featureEditorSession==context)safe->invalidateFeatureEditors();});
}
void MainComponent::enablementChanged()
{if(!isEnabled())invalidateFeatureEditors();}

MainComponent::~MainComponent()
{
    invalidateFeatureEditors();
    delete sharedHrirSettingsWindow.getComponent();
    delete diagnosticWindow.getComponent();
    delete sharedTrackingSettingsWindow.getComponent();
    stopTimer();
    audioEngine.removeChangeListener (this);
    flushStateToStore (true);
    appStateStore.saveXtcPresets (xtcPresets);
    cacheLoadCoordinator.supersedeAll();
    cacheLoadPool.removeAllJobs (true, 5000);
    designPool.removeAllJobs (true, 2000);
}

std::array<int, 7> MainComponent::getCardHeights (int width) const
{
    return { spatializerHeaderHeight, getMeasurementCardHeight (width), 210,
             headModelItdToggle.isVisible() ? 174 : 96, getSettingsCardHeight (width), 132,
             86 + (appStateStore.isProjectSession() ? 0 : 38)
                 + (isHeadTrackingModeSelected() ? 38 : 0) };
}

int MainComponent::getPreferredContentHeight (int width) const
{
    return ui::layoutCards (width, getCardHeights (width)).contentHeight;
}

bool MainComponent::usesSharedSource() const
{
    return isSharedDummyStaticModeSelected() || isSharedTrackingModeSelected();
}

void MainComponent::setSharedSource (bool shared)
{
    const bool tracking = isHeadTrackingModeSelected();
    modeBox.setSelectedId (shared
        ? (tracking ? sharedTrackedModeId : sharedDummyStaticModeId)
        : (tracking ? headTrackedModeId : staticModeId), juce::sendNotificationSync);
}

void MainComponent::setProjectBypassGainDisplay (double gainDb)
{
    bypassGainSlider.setValue (gainDb, juce::dontSendNotification);
    bypassGainSlider.setTooltip ("Legacy project bypass offset. Renderer Direct uses its own output trim.");
}

void MainComponent::setSpatializerHeaderHeight (int height)
{
    height = juce::jmax (0, height);
    if (spatializerHeaderHeight == height) return;
    spatializerHeaderHeight = height;
    refreshParentLayout();
    resized();
    repaint();
}

juce::Rectangle<int> MainComponent::getSpatializerHeaderBounds (int width) const
{
    return ui::layoutCards (width, getCardHeights (width)).cards[0];
}

bool MainComponent::hitTest (int x, int y)
{
    return getLocalBounds().contains (x, y)
        && (spatializerHeaderHeight == 0 || !getSpatializerHeaderBounds (getWidth()).contains (x, y));
}

void MainComponent::setHeadTrackingPageRequestedCallback (std::function<void()> callback)
{
    headTrackingPageRequested = std::move (callback);
}

void MainComponent::openTrackingAlignment()
{
    const auto graph=audioEngine.getSpatialGraph();
    if (isHeadTrackingModeSelected() || isSharedDummyStaticModeSelected() || (graph&&(graph->design().trackedStereo||(graph->design().trackedField&&graph->design().physicalXtc))))
        openSharedTrackingSettingsDialog();
}

HeadTrackingMonitorProcessingState MainComponent::getHeadTrackingMonitorState() const
{
    HeadTrackingMonitorProcessingState result;
    result.modeName = modeBox.getText();
    result.trackingMode = isHeadTrackingModeSelected();
    result.sharedTrackingMode = isSharedTrackingModeSelected();
    result.listenerSetupAvailable = result.trackingMode || isSharedDummyStaticModeSelected();
    result.listenerSettings = sharedTrackingSettings;
    result.filtersReady = activeStaticFilters != nullptr;
    result.bankStale = result.trackingMode && headTrackedBankStale;
    const auto gainGraph=audioEngine.getSpatialGraph();
    if(gainGraph&&gainGraph->design().measuredYaw)
    {
        const auto& c=gainGraph->design().configuration;
        result.modeName=spatial::isVirtualXtc(c)?juce::String::fromUTF8("실측 회전 · 가상 XTC"):juce::String::fromUTF8("실측 회전 · 가상공간");
        result.measuredYaw=result.continuousRotation=result.trackingMode=true;
        result.sharedTrackingMode=result.listenerSetupAvailable=result.bankStale=false;
        result.filtersReady=true;result.bypassed=!audioEngine.isSpatialEnabled();
        result.transitioning=audioEngine.isSpatialModeTransitionActive();
        result.audibleCell=result.pendingCell=-1;
        result.bankGeneration=gainGraph->trackingStats().applied;
        const auto tracker=headTrackingService.snapshot();
        result.detail=audioEngine.getSceneTrackingStatus()+"\n"+juce::String::fromUTF8(
            !tracker.config.enabled?"추적 꺼짐 · 정면 측정 사용":!tracker.referenceSample?"정면을 보고 중앙 맞추기를 누르세요.":
            !tracker.freshness.isUsable()?"추적 신호 대기 · 마지막 각도 유지":"현재 머리 방향을 추적합니다.");
        result.alignmentDetail=juce::String::fromUTF8("측정한 자리에서 좌우 회전만 반영합니다. 좌우 이동과 상하 회전은 적용하지 않습니다.");
        result.headroomDetail=audioEngine.getFixedRmsStatus();return result;
    }
    if(gainGraph&&gainGraph->design().trackedStereo)
    {
        result.modeName="Stereo XTC / current-pose BRIR + XTC";result.continuousRotation=true;result.poseAdaptiveXtc=true;result.trackingMode=true;
        result.sharedTrackingMode=false;result.listenerSetupAvailable=true;result.filtersReady=true;result.bankStale=false;
        result.bypassed=!audioEngine.isSpatialEnabled();result.transitioning=audioEngine.isSpatialModeTransitionActive();
        result.audibleCell=result.pendingCell=-1;result.bankGeneration=gainGraph->trackingStats().applied;
        result.detail=audioEngine.getSceneTrackingStatus()+"\n"+headTrackedRuntimeStatus;
        result.alignmentDetail="Face forward at the reference seat, Recenter, then move gently within +/-15 cm. Camera head-centre scale is estimated from the BRIR donor/manual prior, not measured ear anatomy. Virtual speaker range is assumed.";
        result.headroomDetail=audioEngine.getFixedRmsStatus();return result;
    }
    if(gainGraph&&gainGraph->design().trackedField)
    {
        const bool physical=bool(gainGraph->design().physicalXtc);
        result.modeName=physical?"World-locked field / physical speaker XTC bank":"Modelled BRIR / head rotation";
        result.continuousRotation=true;result.trackingMode=true;
        result.sharedTrackingMode=physical&&isSharedTrackingModeSelected();result.listenerSetupAvailable=physical;
        result.filtersReady=true;result.bankStale=physical&&headTrackedBankStale;
        result.bypassed=!audioEngine.isSpatialEnabled();result.transitioning=audioEngine.isSpatialModeTransitionActive();
        // Enqueue acceptance is a target, not proof of an audible C cell.
        result.audibleCell=result.pendingCell=-1;result.listenerSettings.earSpacingCm=gainGraph->design().configuration.earSpacingCm;
        result.bankGeneration=gainGraph->trackingStats().applied;
        const auto tracker=headTrackingService.snapshot();
        result.detail=!tracker.config.enabled?"Head tracking is off; the model stays facing forward.":!tracker.referenceSample?"Face forward and press Recenter to start aligned head tracking.":!tracker.freshness.isUsable()?"Tracking input is missing or stale; the last head direction is held.":"Sound sources and the virtual room stay in place while your head turns.";
        if(physical)result.detail+="\n"+headTrackedRuntimeStatus+"\n"+audioEngine.getSceneTrackingStatus();
        result.alignmentDetail=physical?"Field rotation keeps its listening centre. Physical C follows only the measured lateral axis or the selected Shared axis; unsupported translation is not synthesized.":"Fixed listening centre. Recenter defines forward; moving your head sideways is not modelled.";
        if(physical&&isHeadTrackingModeSelected()&&tracker.freshness.isUsable()&&tracker.hasReferencePose)
            result.normalizedCoordinate=currentTrackingCoordinate(tracker,result.alignmentDetail);
        result.headroomDetail=audioEngine.getFixedRmsStatus();return result;
    }
    if(gainGraph&&gainGraph->design().configuration.fixedRmsGain)
        result.headroomDetail=audioEngine.getFixedRmsStatus()+"\nInput gain recommendation: Playback > Input source volume.";
    else if (const auto ceiling = audioEngine.getActiveRecommendedXtcInputGainDb())
        result.headroomDetail = "Preamp " + juce::String (preampSlider.getValue(), 1)
            + " dB | Worst-case estimate " + juce::String ((double) *ceiling, 2)
            + " dB\nInformational only. Check Runtime Peak on the Process tab.";

    const auto spatialGraph = audioEngine.getSpatialGraph();
    const bool legacySpatial = audioEngine.isSpatialEnabled() && spatialGraph && !spatialGraph->design().configuration.rawBrirPlayback;
    result.bypassed = legacySpatial || audioEngine.isXtcBypassed();
    result.transitioning = result.trackingMode && (pendingHeadTrackedTransitionId != 0
                       || pendingCleanBypassHeadTrackedCell >= 0
                       || audibleHeadTrackedBankGeneration != activeHeadTrackedBankGeneration);
    result.audibleCell = audibleHeadTrackedCell;
    result.pendingCell = pendingHeadTrackedCell >= 0 ? pendingHeadTrackedCell : pendingCleanBypassHeadTrackedCell;
    result.bankGeneration = (std::uint64_t) juce::jmax (0, audibleHeadTrackedBankGeneration);
    result.detail = result.trackingMode ? headTrackedRuntimeStatus
                                       : "This processing mode does not follow head movement.";
    if (result.trackingMode)
    {
        const auto tracker = headTrackingService.snapshot();
        if (tracker.freshness.isUsable() && tracker.hasReferencePose)
            result.normalizedCoordinate = currentTrackingCoordinate (tracker, result.alignmentDetail);
        else
            result.alignmentDetail = tracker.hasReferencePose ? "Waiting for fresh tracking input."
                                                              : "Sit at the listening center and press Recenter.";
        if (result.normalizedCoordinate && ! std::isfinite (*result.normalizedCoordinate))
            result.normalizedCoordinate.reset();
        if (result.normalizedCoordinate && std::abs (*result.normalizedCoordinate) > 1.0)
            result.alignmentDetail = "Outside the calibrated range; the current filter is held.";
        else if (result.normalizedCoordinate && result.alignmentDetail.isEmpty())
            result.alignmentDetail = result.sharedTrackingMode
                ? (sharedTrackingSettings.motionAxis != 0 ? "Referenced yaw motion."
                    : tracker.config.inputSource == head_tracking::HeadTrackingInputSource::managedWebcam
                        && sharedTrackingSettings.webcamScaleMethod == 1
                        ? "Estimated head-centre lateral motion; ears are not measured."
                        : "Calibrated lateral motion.")
                : "Pose matches the measured lateral bundle.";
    }
    if(legacySpatial)
    {
        result.audibleCell=-1;result.pendingCell=-1;result.transitioning=false;
        result.detail="Renderer is selected. This Stereo XTC bank is retained but does not process playback; pose monitoring remains available.";
    }
    return result;
}

XtcSessionStatus MainComponent::getSessionStatus() const
{
    jassert (juce::MessageManager::getInstance()->isThisTheMessageThread());
    XtcSessionStatus result;
    const auto sourceName = [] (DesignInputKind kind) -> juce::String
    {
        switch (kind)
        {
            case DesignInputKind::personalized: return "Measured 4-channel BRIR";
            case DesignInputKind::sharedDummy: return "Shared dummy head";
            case DesignInputKind::headTrackedBundle: return "Measured lateral BRIR bank";
            case DesignInputKind::sharedTracking: return "Shared tracking model";
            case DesignInputKind::none: return "No source";
        }
        return {};
    };
    const auto modeName = [] (DesignInputKind kind) -> juce::String
    {
        switch (kind)
        {
            case DesignInputKind::personalized: return "Personal-Static";
            case DesignInputKind::sharedDummy: return "Shared-Static";
            case DesignInputKind::headTrackedBundle: return "Personal-Tracking";
            case DesignInputKind::sharedTracking: return "Shared-Tracking";
            case DesignInputKind::none: return {};
        }
        return {};
    };
    result.modeName = modeBox.getText();
    result.sourceName = sourceName (getCurrentDesignInputKind());
    result.hasDesignInput = getCurrentDesignInputKind() != DesignInputKind::none;
    result.trackingMode = isHeadTrackingModeSelected();
    result.restoredArtifacts = restoredSystemPresetArtifacts;
    result.draftGeneration = (std::uint64_t) juce::jmax (0, latestDesignGeneration.load());
    result.inputRevision = designInputRevision;
    result.bypassed = audioEngine.isXtcBypassed();
    // These pointers are committed only by the existing installation/restore
    // paths. Do not scan every tap with isValid(), query device managers, or copy
    // coefficient buffers just to refresh a status label.
    result.hasInstalledFilters = activeStaticFilters != nullptr;
    if (result.hasInstalledFilters)
    {
        result.installedModeName = modeName (activeDesignInputKind);
        result.installedSourceName = sourceName (activeDesignInputKind);
        result.installedFilterLength = activeStaticFilters->filterLength;
        result.installedSampleRate = activeStaticFilters->sampleRate;
        result.installedDesignDelaySamples = activeStaticFilters->designDelaySamples;
        const bool installedTracking = activeDesignInputKind == DesignInputKind::headTrackedBundle
                                    || activeDesignInputKind == DesignInputKind::sharedTracking;
        if (installedTracking && audibleHeadTrackedBankGeneration > 0
            && juce::isPositiveAndBelow (audibleHeadTrackedCell, (int) headTrackedBankSize))
        {
            result.installedGeneration = (std::uint64_t) audibleHeadTrackedBankGeneration;
            result.installedTrackingCell = audibleHeadTrackedCell;
            if (!result.bypassed)
                result.audibleTrackingCell = audibleHeadTrackedCell;
        }
    }
    for (const auto& filters : headTrackedFilters)
        result.generatedTrackingCells += filters != nullptr ? 1 : 0;
    if (result.generatedTrackingCells > 0 && activeHeadTrackedBankGeneration > 0)
        result.generatedBankGeneration = (std::uint64_t) activeHeadTrackedBankGeneration;
    const auto pendingCell = pendingHeadTrackedCell >= 0
        ? pendingHeadTrackedCell : pendingCleanBypassHeadTrackedCell;
    if (juce::isPositiveAndBelow (pendingCell, (int) headTrackedBankSize))
        result.pendingTrackingCell = pendingCell;
    result.preparing = designJobInFlight;
    for (const auto generation : headTrackedPrepareGenerationInFlight)
        result.preparing = result.preparing || generation != 0;
    result.transitioning = pendingHeadTrackedTransitionId != 0
        || (pendingStaticDesignInstall != nullptr
            && pendingStaticDesignInstall->phase == PendingStaticInstallPhase::transitioning);
    result.waitingForBypass = pendingCleanBypassHeadTrackedCell >= 0
        || (pendingStaticDesignInstall != nullptr
            && pendingStaticDesignInstall->phase == PendingStaticInstallPhase::waitingForCleanBypass);
    result.queued = autoDesignRefreshPending || result.waitingForBypass
        || (pendingStaticDesignInstall != nullptr
            && pendingStaticDesignInstall->phase == PendingStaticInstallPhase::waitingForTransitionSlot);
    const bool newTrackingBank = result.generatedBankGeneration.has_value()
        && result.generatedBankGeneration != result.installedGeneration;
    result.queued = result.queued || (newTrackingBank && !headTrackedBankStale && !result.transitioning);
    result.hasGeneratedProposal = (pendingStaticDesignInstall != nullptr
                                   && pendingStaticDesignInstall->renderedFilters != nullptr)
                                || newTrackingBank || result.pendingTrackingCell.has_value();
    result.needsUpdate = roomCorrectionPlantNeedsXtcUpdate
        || (result.trackingMode && headTrackedBankStale
            && (result.hasInstalledFilters || result.generatedTrackingCells > 0))
        || autoDesignRefreshPending;
    result.stateText = result.waitingForBypass ? "Waiting for bypass"
        : result.transitioning ? "Transitioning"
        : result.preparing ? "Preparing"
        : result.queued ? "Queued"
        : result.needsUpdate ? "Update needed"
        : result.hasInstalledFilters ? (result.bypassed ? "Bypassed" : "Installed")
        : "No installed filters";
    if (result.waitingForBypass)
        result.detail = "Prepared XTC is waiting for clean bypass; the committed filter is retained.";
    else if (result.transitioning)
        result.detail = "The new XTC filter is transitioning; the installed summary retains the last committed filter.";
    else if (result.preparing || result.queued)
        result.detail = result.hasInstalledFilters
            ? "XTC work is pending; the installed filter is retained until a replacement is accepted."
            : "XTC work is pending; no filter has been committed yet.";
    else if (roomCorrectionPlantNeedsXtcUpdate)
        result.detail = "The speaker response changed. Update the measured BRIR and XTC when ready.";
    else if (result.needsUpdate)
        result.detail = "The tracking bank needs updating; its last committed filter is retained.";
    else
        result.detail = baseStatusText.upToFirstOccurrenceOf ("\n", false, false).substring (0, 220);
    return result;
}

void MainComponent::setPreferredContentSizeChangedCallback (std::function<void()> callback)
{
    preferredContentSizeChangedCallback = std::move (callback);
}

void MainComponent::paint (juce::Graphics& g)
{
    if (spatializerHeaderHeight == 0) g.fillAll (bodyColour);
    const auto heading = [&] (juce::Rectangle<int> card, const juce::String& title)
    {
        ui::paintCard (g, card);
        g.setFont (juce::FontOptions (22.0f, juce::Font::bold));
        ui::drawText (g, title, card.reduced (14, 10).removeFromTop (28), juce::Justification::centredLeft);
    };
    heading (levelsCard, juce::String::fromUTF8("음량·실시간 피크"));
    heading (measurementCard, juce::String::fromUTF8("BRIR 소스"));
    heading (correctionCard, juce::String::fromUTF8("소스 보정"));
    heading (settingsCard, juce::String::fromUTF8("XTC 생성"));
    heading (latencyCard, juce::String::fromUTF8("필터 지연"));
    heading (actionsCard, juce::String::fromUTF8("재생·필터 파일"));
}

void MainComponent::resized()
{
    const auto cards = ui::layoutCards (getWidth(), getCardHeights (getWidth()));
    measurementCard = cards.cards[1]; levelsCard = cards.cards[2]; correctionCard = cards.cards[3];
    settingsCard = cards.cards[4]; latencyCard = cards.cards[5]; actionsCard = cards.cards[6];
    const auto body = [] (juce::Rectangle<int> card)
    {
        auto result = card.reduced (14, 10);
        result.removeFromTop (28);
        return result;
    };
    const auto row = [] (juce::Rectangle<int>& area, juce::Label& label, juce::Component& control)
    {
        auto bounds = area.removeFromTop (36);
        label.setBounds (bounds.removeFromLeft (190));
        bounds.removeFromLeft (8); control.setBounds (bounds);
    };
    auto levels = body (levelsCard);
    const auto gainRow = [&] (juce::Label& label, juce::Slider& slider)
    {
        auto bounds = levels.removeFromTop (36);
        label.setBounds (bounds.removeFromLeft (190));
        bounds.removeFromLeft (8); slider.setBounds (bounds.removeFromLeft (210));
    };
    preampLabel.setVisible(false);preampSlider.setVisible(false);
    bypassGainLabel.setVisible(false);bypassGainSlider.setVisible(false);
    trGainLabel.setBounds ({}); trGainSlider.setBounds ({});
    auto muteRow = levels.removeFromTop (36);
    muteLeftToggle.setBounds (muteRow.removeFromLeft (114));
    muteRightToggle.setBounds (muteRow.removeFromLeft (114));
    runtimePeakMeter->setBounds (levels.removeFromTop (50));

    auto source = body (measurementCard);
    const bool standalone = spatializerHeaderHeight == 0;
    sourceFamilyLabel.setVisible (standalone); sourceFamilyBox.setVisible (standalone);
    sourceFamilyLabel.setBounds ({}); sourceFamilyBox.setBounds ({});
    const auto sourceRow = [&] (juce::Label& label, juce::ComboBox& selection)
    {
        auto bounds = source.removeFromTop (36); source.removeFromTop (6);
        label.setBounds (bounds.removeFromLeft (66));
        selection.setBounds (bounds.reduced (0, 1));
    };
    const auto sourceActions = [&]
    {
        auto bounds=source.removeFromTop(getSourceActionsHeight(source.getWidth()));
        int x=bounds.getX(),y=bounds.getY();
        const auto place=[&](juce::Component& button,int desiredWidth)
        {
            if (!button.isVisible())
            {
                button.setBounds({});
                return;
            }
            const int width=std::min(desiredWidth,bounds.getWidth());
            if(x>bounds.getX()&&x+width>bounds.getRight()){x=bounds.getX();y+=40;}
            button.setBounds(x,y,width,34);x+=width+8;
        };
        place(loadMeasurementButton,210);place(sharedTrackingHrirButton,180);place(exportSharedHrirButton,230);
    };
    // On the actual 860px window, source import must precede secondary selectors.
    const bool compactSource=source.getWidth()<660;
    if(compactSource)sourceActions();
    if (standalone) sourceRow (sourceFamilyLabel, sourceFamilyBox);
    sourceRow (modeLabel, sourceLayoutBox);
    if(!compactSource)sourceActions();
    auto sourceResult = source.removeFromTop (66);
    sourceDetailsButton.setBounds (sourceResult.removeFromRight (112).withHeight (34));
    sourceResult.removeFromRight (10); sourceSummaryLabel.setBounds (sourceResult);
    measurementSummaryEditor.setBounds ({});

    auto correction = body (correctionCard);
    row (correction, designTimeWindowLabel, designTimeWindowSlider);
    headModelItdToggle.setBounds ({}); headModelItdSetupButton.setBounds ({});
    headModelItdReportEditor.setBounds ({}); itdDetailsButton.setBounds ({}); itdSummaryLabel.setBounds ({});
    if (headModelItdToggle.isVisible())
    {
        auto itd = correction.removeFromTop (36);
        headModelItdSetupButton.setBounds (itd.removeFromRight (170)); itd.removeFromRight (8);
        headModelItdToggle.setBounds (itd);
        auto result = correction.removeFromTop (42);
        itdDetailsButton.setBounds (result.removeFromRight (136).withHeight (34));
        result.removeFromRight (10); itdSummaryLabel.setBounds (result);
    }

    auto design = body (settingsCard);
    generatorControls.setBounds (design.removeFromTop (generatorControls.getPreferredHeight (design.getWidth())));
    design.removeFromTop (8);
    generationDetailsButton.setBounds (design.removeFromRight (154).withHeight (34));
    design.removeFromRight (10); generationSummaryLabel.setBounds (design);
    statusEditor.setBounds ({});

    auto latency = body (latencyCard);
    row (latency, filterLengthLabel, filterLengthBox);
    row (latency, designDelayLabel, automaticDelayValue);

    auto actions = body (actionsCard);
    auto files = actions.removeFromTop (32); actions.removeFromTop (6);
    clearFiltersButton.setBounds (files.removeFromLeft (120)); files.removeFromLeft (8);
    bypassXtcFilterButton.setBounds ({});
    if (bypassXtcFilterButton.isVisible())
    { bypassXtcFilterButton.setBounds (files.removeFromLeft (150)); files.removeFromLeft (8); }
    exportFiltersButton.setBounds (files.removeFromLeft (230));
    presetBox.setBounds ({}); newPresetButton.setBounds ({}); savePresetButton.setBounds ({}); deletePresetButton.setBounds ({});
    if (!appStateStore.isProjectSession())
    {
        auto presets = actions.removeFromTop (32); actions.removeFromTop (6);
        deletePresetButton.setBounds (presets.removeFromRight (90)); presets.removeFromRight (6);
        savePresetButton.setBounds (presets.removeFromRight (80)); presets.removeFromRight (6);
        newPresetButton.setBounds (presets.removeFromRight (80)); presets.removeFromRight (8);
        presetBox.setBounds (presets);
    }
    headTrackingMonitorButton.setBounds (headTrackingMonitorButton.isVisible() ? actions.removeFromTop (32) : juce::Rectangle<int>());
}

std::unique_ptr<juce::TextEditor> MainComponent::makeDiagnosticReport (const juce::String& report)
{
    auto editor = std::make_unique<juce::TextEditor>();
    editor->setMultiLine (true, true);
    editor->setReadOnly (true);
    editor->setCaretVisible (false);
    editor->setScrollbarsShown (true);
    editor->setPopupMenuEnabled (true);
    ui::styleTextEditor (*editor);
    ui::setStyledEditorText (*editor, report, juce::FontOptions (18.0f));
    editor->setSize (760, 440);
    return editor;
}

void MainComponent::showDiagnosticReport (const juce::String& title, const juce::TextEditor& source)
{
    if(ui::usesCanonicalNavigation(*this))
    {
        presentFeatureEditor(makeDiagnosticReport(source.getText()),title,std::make_shared<FeatureEditorSession>());
        return;
    }
    delete diagnosticWindow.getComponent();
    juce::DialogWindow::LaunchOptions options;
    options.content.setOwned (makeDiagnosticReport (source.getText()).release());
    options.dialogTitle = title;
    options.componentToCentreAround = this;
    options.escapeKeyTriggersCloseButton = true;
    options.useNativeTitleBar = true;
    options.resizable = true;
    options.dialogBackgroundColour = bodyColour;
    auto* window = options.create();
    window->centreAroundComponent (this, window->getWidth(), window->getHeight());
    window->setVisible (true);
    diagnosticWindow = window;
}

void MainComponent::setAnalysisStateChangedCallback (AnalysisStateChangedCallback callback)
{
    analysisStateChangedCallback = std::move (callback);
}

void MainComponent::setDeveloperModeEnabled (bool shouldEnable)
{
    if (developerModeEnabled == shouldEnable)
        return;

    developerModeEnabled = shouldEnable;

    refreshModeUi();
    saveStateToStore();
}

juce::String MainComponent::handleTerminalCommand (const juce::String& rawCommand)
{
    juce::ignoreUnused (rawCommand);
    return {};
}

std::shared_ptr<BrirData> MainComponent::getMeasurement() const noexcept
{
    return measurement;
}

std::shared_ptr<BrirData> MainComponent::getEffectiveMeasurementForAnalysis() const noexcept
{
    if (activeDesignInputKind == DesignInputKind::personalized)
        return activePersonalizedMeasurement;
    if (activeDesignInputKind == DesignInputKind::sharedDummy)
        return sharedDummyMeasurement;
    if (activeDesignInputKind == DesignInputKind::headTrackedBundle
        || activeDesignInputKind == DesignInputKind::sharedTracking)
        return activeHeadTrackedMeasurement;
    return {};
}

std::shared_ptr<adaptive::Design> MainComponent::getActiveDesign() const noexcept
{
    return activeDesign;
}

std::shared_ptr<DesignedFilterSet> MainComponent::getActiveStaticFilters() const noexcept
{
    return activeStaticFilters;
}

namespace
{
juce::String systemPresetModeName (int mode)
{
    switch (mode)
    {
        case xtc_mode::personalizedStatic: return "personal-static";
        case xtc_mode::sharedDummyStatic: return "shared-static";
        case xtc_mode::measuredHeadTracking: return "personal-tracking";
        case xtc_mode::sharedHeadTracking: return "shared-tracking";
        default: return {};
    }
}
bool readSystemPresetXtcSettings (const persistence::SystemPresetXtcState& state,
                                XtcPreset& preset, int& activeCell, juce::String& error)
{
    auto reject = [&] (const char* message) { error = message; return false; };
    // Normalise a deep copy: older archives wrote a retired, inaudible gamma
    // field. Dropping it must not mutate the immutable supplied snapshot.
    auto entries = juce::JSON::parse (juce::JSON::toString (state.settings.getProperty ("presets", {})));
    if (!entries.isArray() || entries.getArray()->size() != 1 || !state.provenance.isObject())
        return reject ("System preset is missing exact XTC settings.");
    if (auto* object = entries.getArray()->getReference (0).getDynamicObject())
        object->removeProperty ("privateV2GammaDb");
    auto presets = persistence::deserialiseXtcPresets (juce::JSON::toString (entries));
    if (presets.size() != 1) return reject ("System preset XTC settings could not be decoded.");
    auto canonical = juce::JSON::parse(persistence::serialiseXtcPresets(presets));
    // Compare an old document in its original schema. Only the newly introduced
    // generator field may be absent; all its original values remain checked.
    const auto* original = entries.getArray()->getReference(0).getDynamicObject();
    if (original != nullptr && !original->hasProperty("generator"))
        canonical.getArray()->getReference(0).getDynamicObject()->removeProperty("generator");
    if (juce::JSON::toString(canonical) != juce::JSON::toString(entries))
        return reject ("System preset XTC settings are not canonical.");
    if (!state.settings.getProperty ("muteLeft", {}).isBool() || !state.settings.getProperty ("muteRight", {}).isBool())
        return reject ("System preset is missing input mute settings.");
    preset = presets.front();
    if (systemPresetModeName (preset.xtcModeIndex).isEmpty() || systemPresetModeName (preset.xtcModeIndex) != state.mode
        || !std::isfinite (state.runtimeGainDb) || state.runtimeGainDb < AudioEngine::minimumXtcInputGainDb
        || state.runtimeGainDb > AudioEngine::maximumXtcInputGainDb
        || !std::isfinite (preset.bypassGainOffsetDb) || preset.bypassGainOffsetDb < -24.0 || preset.bypassGainOffsetDb > 12.0
        || !std::isfinite (preset.trGainOffsetDb) || preset.trGainOffsetDb < -24.0 || preset.trGainOffsetDb > 12.0)
        return reject ("Unsupported XTC mode or gain in system preset.");
    const bool tracking = preset.xtcModeIndex == xtc_mode::measuredHeadTracking || preset.xtcModeIndex == xtc_mode::sharedHeadTracking;
    const auto cell = state.provenance.getProperty ("activeCell", {});
    if (!cell.isInt()) return reject ("System preset is missing the installed XTC cell.");
    activeCell = (int) cell;
    if (state.artifacts.empty())
    {
        if (state.enabled || activeCell != -1) return reject ("Enabled XTC has no installed FIR.");
        return true;
    }
    if (state.artifacts.size() != (tracking ? 5u : 1u) || activeCell < 0 || activeCell >= (int) state.artifacts.size())
        return reject ("System preset XTC bank is incomplete.");
    for (size_t i = 0; i < state.artifacts.size(); ++i)
    {
        auto& artifact = state.artifacts[i];
        if (!generation::publicStereoSupported (preset.generator) || !isFdrpCentrePlaybackSupported (artifact.filters)
            || !artifact.filters.isValid() || artifact.filters.sampleRate != 48000.0
            || !std::isfinite (artifact.coordinate) || artifact.coordinate != (tracking ? -1.0 + (double) i * 0.5 : 0.0)
            || artifact.id != (tracking ? "cell-" + juce::String ((int) i) : juce::String ("static")))
            return reject ("Invalid installed XTC FIR or bank order.");
        if (tracking && (artifact.filters.designDelaySamples != state.artifacts.front().filters.designDelaySamples
            || artifact.filters.matrixLatencySamples != state.artifacts.front().filters.matrixLatencySamples))
            return reject ("Tracking FIR cells have inconsistent latency.");
    }
    if (preset.xtcModeIndex == xtc_mode::measuredHeadTracking)
    {
        const auto metadata = state.provenance.getProperty ("measuredTracking", {});
        const auto space = metadata.getProperty ("coordinateSpace", {});
        const auto sign = metadata.getProperty ("leftDirectionSign", {});
        const auto span = metadata.getProperty ("rawLateralSpan", {});
        if (!metadata.isObject() || !space.isInt() || (int) space < 0 || (int) space > 1
            || !sign.isInt() || ((int) sign != -1 && (int) sign != 1)
            || (!span.isDouble() && !span.isInt() && !span.isInt64())
            || !std::isfinite ((double) span) || (double) span <= 0.0
            || !metadata.getProperty ("trackingSource", {}).isString()
            || metadata.getProperty ("trackingSource", {}).toString().isEmpty()
            || !metadata.getProperty ("fingerprint", {}).isString())
            return reject ("Measured tracking FIRs are missing tracker calibration metadata.");
    }
    return true;
}
}

bool MainComponent::captureSystemPresetXtc (persistence::SystemPresetXtcState& destination, juce::String& error) const
{
    error.clear();
    if (designJobInFlight || autoDesignRefreshPending || startupAutoGeneratePending || startupBypassRestorePending
        || pendingStaticDesignInstall || pendingHeadTrackedTransitionId != 0 || pendingCleanBypassHeadTrackedCell >= 0
        || (isHeadTrackingModeSelected() && audioEngine.hasActiveFilters()
            && (headTrackedBankStale || activeHeadTrackedBankGeneration != audibleHeadTrackedBankGeneration)))
    {
        error = "Wait for the current XTC design and filter transition before saving the system preset.";
        return false;
    }
    persistence::SystemPresetXtcState candidate;
    candidate.mode = systemPresetModeName (modeBox.getSelectedId());
    candidate.enabled = audioEngine.hasActiveFilters() && !audioEngine.isXtcBypassed();
    candidate.runtimeGainDb = 0;
    candidate.settings.getDynamicObject()->setProperty ("presets", juce::JSON::parse (
        persistence::serialiseXtcPresets ({ buildCurrentPreset ("System preset XTC") })));
    candidate.settings.getDynamicObject()->setProperty ("muteLeft", muteLeftToggle.getToggleState());
    candidate.settings.getDynamicObject()->setProperty ("muteRight", muteRightToggle.getToggleState());
    auto& provenance = *candidate.provenance.getDynamicObject();
    provenance.setProperty ("activeCell", activeStaticFilters ? (isHeadTrackingModeSelected() ? audibleHeadTrackedCell : 0) : -1);
    provenance.setProperty ("sourceSummary", activeDesignInputSummary);
    provenance.setProperty ("bankGeneration", juce::String (audibleHeadTrackedBankGeneration));
    provenance.setProperty ("designInputRevision", juce::String (designInputRevision));
    provenance.setProperty ("roomCorrectionNeedsUpdate", roomCorrectionPlantNeedsXtcUpdate);
    if (audioEngine.hasActiveFilters() != (activeStaticFilters != nullptr))
    {
        error = "The installed XTC FIR is not available as a stable preset snapshot.";
        return false;
    }
    if (activeStaticFilters)
    {
        if (isHeadTrackingModeSelected())
        {
            if (!juce::isPositiveAndBelow (audibleHeadTrackedCell, (int) headTrackedBankSize)
                || headTrackedFilters[(size_t) audibleHeadTrackedCell] != activeStaticFilters)
            {
                error = "The audible XTC cell does not match the saved bank.";
                return false;
            }
            for (size_t i = 0; i < headTrackedBankSize; ++i)
            {
                if (!headTrackedFilters[i]) { error = "The XTC tracking bank is incomplete."; return false; }
                candidate.artifacts.push_back ({ "cell-" + juce::String ((int) i), -1.0 + (double) i * 0.5, *headTrackedFilters[i] });
            }
        }
        else candidate.artifacts.push_back ({ "static", 0.0, *activeStaticFilters });
    }
    if (isHeadTrackingModeSelected() && !isSharedTrackingModeSelected() && activeStaticFilters)
    {
        auto metadata = savedTrackingMetadata;
        if (headTrackedBundle && !headTrackedBundle->anchors.empty())
            metadata = SavedTrackingMetadata { headTrackedBundle->lateralCoordinateSpace, headTrackedBundle->rawLateralSpan,
                headTrackedBundle->leftDirectionSign, headTrackedBundle->anchors.front().trackingSource, headTrackedBundle->fingerprint };
        if (!metadata) { error = "The measured XTC bank has no tracker calibration metadata."; return false; }
        juce::var value (new juce::DynamicObject());
        auto& object = *value.getDynamicObject();
        object.setProperty ("coordinateSpace", (int) metadata->coordinateSpace);
        object.setProperty ("rawLateralSpan", metadata->rawLateralSpan);
        object.setProperty ("leftDirectionSign", metadata->leftDirectionSign);
        object.setProperty ("trackingSource", metadata->trackingSource);
        object.setProperty ("fingerprint", metadata->fingerprint);
        provenance.setProperty ("measuredTracking", value);
    }
    if (!validateSystemPresetXtc (candidate, error)) return false;
    destination = std::move (candidate);
    return true;
}

bool MainComponent::validateSystemPresetXtc (const persistence::SystemPresetXtcState& state, juce::String& error) const
{
    error.clear();
    XtcPreset preset;
    int activeCell = -1;
    return readSystemPresetXtcSettings (state, preset, activeCell, error);
}

bool MainComponent::restoreSystemPresetXtc (const persistence::SystemPresetXtcState& state,
    const std::vector<std::shared_ptr<AudioEngine::PreparedStaticFilterInstall>>& prepared,
    juce::String& error, bool runtimeAlreadyInstalled)
{
    error.clear();
    XtcPreset preset;
    int activeCell = -1;
    if (!readSystemPresetXtcSettings (state, preset, activeCell, error)) return false;
    if (!audioEngine.isSystemPresetMuteSettled())
    {
        error = "System preset XTC restore requires the completed system mute.";
        return false;
    }
    if (prepared.size() != state.artifacts.size()) { error = "XTC prepared bank count does not match the preset."; return false; }
    for (size_t i = 0; i < prepared.size(); ++i)
        if ((!runtimeAlreadyInstalled || (int) i != activeCell) && (!prepared[i] || !prepared[i]->isValid()))
        { error = "A saved XTC FIR has not been prepared."; return false; }
    invalidateFeatureEditors();
    // Prepare UI ownership before publishing; no solver is involved.
    if(!runtimeAlreadyInstalled)AudioEngine::shareTrackingRmsReference(prepared);
    std::array<std::shared_ptr<const spatial::RmsFirBank>,headTrackedBankSize> restoredSceneCoefficients;
    if(prepared.size()==headTrackedBankSize)
        for(size_t i=0;i<prepared.size();++i)
            if(prepared[i]&&prepared[i]->processor)restoredSceneCoefficients[i]=prepared[i]->processor->rmsCoefficients();
    if(runtimeAlreadyInstalled&&juce::isPositiveAndBelow(activeCell,(int)headTrackedBankSize))
        restoredSceneCoefficients[(size_t)activeCell]=audioEngine.getRendererXtcCoefficients();
    std::vector<std::shared_ptr<DesignedFilterSet>> filters;
    for (const auto& artifact : state.artifacts) filters.push_back (std::make_shared<DesignedFilterSet> (artifact.filters));
    if (!runtimeAlreadyInstalled && activeCell >= 0
        && !audioEngine.installPreparedStaticFilters (prepared[(size_t) activeCell], !state.enabled))
    {
        error = "The audio device changed while the system XTC filters were prepared.";
        return false;
    }
    cacheLoadCoordinator.supersedeAll();
    ++designInputRevision;
    designCancellation->store(true, std::memory_order_relaxed);
    latestDesignGeneration.fetch_add (1);
    pendingStaticDesignInstall.reset();
    clearHeadTrackedDesignBank();
    autoDesignRefreshPending = false;
    startupAutoGeneratePending = false;
    startupBypassRestorePending = false;
    restoredSystemPresetArtifacts = true;
    savedTrackingMetadata.reset();
    measurement.reset(); headTrackedBundle.reset(); sharedDummyMeasurement.reset();
    activePersonalizedMeasurement.reset(); activeHeadTrackedMeasurement.reset(); activeDesign.reset();
    activeStaticFilters.reset();
    activeDesignInputKind = DesignInputKind::none;
    activeDesignInputSummary = state.provenance.getProperty ("sourceSummary", {}).toString();
    roomCorrectionPlantNeedsXtcUpdate = (bool) state.provenance.getProperty ("roomCorrectionNeedsUpdate", false);
    roomCorrectionSourceUpdatedSinceChange = false;
    if (preset.xtcModeIndex == xtc_mode::measuredHeadTracking && activeCell >= 0)
    {
        const auto metadata = state.provenance.getProperty ("measuredTracking", {});
        savedTrackingMetadata = SavedTrackingMetadata {
            (head_tracking::LateralCoordinateSpace) (int) metadata.getProperty ("coordinateSpace", {}),
            (double) metadata.getProperty ("rawLateralSpan", {}), (int) metadata.getProperty ("leftDirectionSign", {}),
            metadata.getProperty ("trackingSource", {}).toString(), metadata.getProperty ("fingerprint", {}).toString() };
    }
    applyPreset (preset, false);
    muteLeftToggle.setToggleState ((bool) state.settings.getProperty ("muteLeft", false), juce::dontSendNotification);
    muteRightToggle.setToggleState ((bool) state.settings.getProperty ("muteRight", false), juce::dontSendNotification);
    audioEngine.setInputChannelMuted (0, muteLeftToggle.getToggleState());
    audioEngine.setInputChannelMuted (1, muteRightToggle.getToggleState());
    preampSlider.setValue (0, juce::dontSendNotification);
    audioEngine.setXtcInputGainDb (0);
    if (activeCell >= 0)
    {
        activeStaticFilters = filters[(size_t) activeCell];
        const bool tracking = isHeadTrackingModeSelected();
        activeDesignInputKind = tracking ? (isSharedTrackingModeSelected() ? DesignInputKind::sharedTracking : DesignInputKind::headTrackedBundle)
            : (isSharedDummyStaticModeSelected() ? DesignInputKind::sharedDummy : DesignInputKind::personalized);
        if (tracking)
        {
            headTrackedRmsReference=prepared[headTrackedCentreCell]->rmsReference;
            headTrackedSceneCoefficients=std::move(restoredSceneCoefficients);
            for (size_t i = 0; i < headTrackedBankSize; ++i)
            {
                headTrackedFilters[i] = filters[i];
                if ((int) i != activeCell) headTrackedPreparedInstalls[i] = prepared[i];
            }
            activeHeadTrackedBankGeneration = latestDesignGeneration.load();
            audibleHeadTrackedBankGeneration = activeHeadTrackedBankGeneration;
            audibleHeadTrackedCell = activeCell;
            headTrackedBankStale = false;
            configureHeadTrackedSelector();
            desiredHeadTrackedCell = activeCell;
            updateHeadTrackedRuntimeStatus ("Saved five-position FIR bank restored; active " + headTrackedCellName (activeCell) + ".");
        }
    }
    else audioEngine.clearFilters();
    audioEngine.setXtcBypassed (!state.enabled);
    audioEngine.setSpeakerOutputSuppressed (false);
    refreshBypassButton();
    updateMeasurementText();
    updateStatus ("System preset XTC filters restored exactly. No filter regeneration was performed.");
    notifyAnalysisStateChanged();
    saveStateToStore();
    return true;
}

juce::String MainComponent::systemPresetStateStamp() const
{
    // Compare configuration/source changes while a preset is loading. Normal
    // pose-driven cell changes within the same bank are deliberately excluded.
    return persistence::serialiseXtcPresets ({ buildCurrentPreset ("System preset XTC") })
        + ":" + juce::String (modeBox.getSelectedId())
        + ":" + juce::String ((int) audioEngine.isXtcBypassed())
        + ":" + juce::String ((int) muteLeftToggle.getToggleState())
        + ":" + juce::String ((int) muteRightToggle.getToggleState())
        + ":" + juce::String (latestDesignGeneration.load())
        + ":" + juce::String (designInputRevision)
        + ":" + juce::String (activeHeadTrackedBankGeneration)
        // Restoring exact artifacts supersedes the old worker. Its completion
        // is not a newer user edit and must not interrupt muted FIR warmup.
        + ":" + juce::String ((int) (designJobInFlight && !restoredSystemPresetArtifacts))
        + ":" + juce::String ((int) autoDesignRefreshPending)
        + ":" + juce::String ((int) startupAutoGeneratePending)
        + ":" + juce::String ((int) startupBypassRestorePending)
        + ":" + juce::String ((int) (pendingStaticDesignInstall != nullptr));
}

juce::String MainComponent::projectDocumentStateStamp() const
{
    // Match captureSystemPresetXtc's persisted enabled flag. Spatial startup
    // may set the dormant XTC runtime to bypass without changing the Project.
    // Keep the stronger systemPresetStateStamp for asynchronous load guards;
    // worker generations, pending installs and pose selection are not content.
    return persistence::serialiseXtcPresets ({ buildCurrentPreset ("System preset XTC") })
        + ":" + juce::String ((int) (audioEngine.hasActiveFilters() && !audioEngine.isXtcBypassed()))
        + ":" + juce::String ((int) muteLeftToggle.getToggleState())
        + ":" + juce::String ((int) muteRightToggle.getToggleState())
        + ":" + juce::String (designInputRevision)
        + ":" + juce::String ((int) (activeStaticFilters != nullptr));
}

void MainComponent::notifyRoomCorrectionPlantChanged()
{
    if (!isPersonalizedStaticModeSelected() && (!isHeadTrackingModeSelected() || isSharedTrackingModeSelected())) return;
    if (!activeStaticFilters) return;
    roomCorrectionPlantNeedsXtcUpdate = true;
    roomCorrectionSourceUpdatedSinceChange = false;
    refreshDisplayedStatusText();
}

void MainComponent::chooseMeasurementFile()
{
    measurementChooser = std::make_unique<juce::FileChooser> ("Load 4-channel BRIR",
                                                              appStateStore.getSharedBrirDirectory(),
                                                              "*.wav");
    const auto chooserFlags = juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles;
    measurementChooser->launchAsync (chooserFlags, [this] (const juce::FileChooser& chooser)
    {
        const auto file = chooser.getResult();
        if (! file.existsAsFile())
            return;

        cacheLoadCoordinator.supersede (MeasurementCacheLoadCoordinator::Source::brir);
        auto result = BrirData::loadFromFile (file, audioEngine.getFormatManager());
        if (! result)
        {
            updateStatus ("Failed to load BRIR: " + result.error);
            return;
        }

        const auto sanity = analyseLoadedMeasurementSanity (*result.data);
        setMeasurement (std::move (result.data),
                        appendSanityToStatus ("BRIR loaded. Regenerating XTC automatically. Audio is muted until the updated design is ready.",
                                              sanity));
    });
}

void MainComponent::chooseHeadTrackedBundleFile()
{
    measurementChooser = std::make_unique<juce::FileChooser> (
        "Load measured lateral Head Tracking BRIR bundle",
        appStateStore.getSharedBrirDirectory(),
        "*.sparcbrir");
    const auto chooserFlags = juce::FileBrowserComponent::openMode
                            | juce::FileBrowserComponent::canSelectFiles;
    measurementChooser->launchAsync (chooserFlags, [this] (const juce::FileChooser& chooser)
    {
        const auto file = chooser.getResult();
        if (! file.existsAsFile())
            return;

        cacheLoadCoordinator.supersede (MeasurementCacheLoadCoordinator::Source::headTrackedBundle);
        auto result = HeadTrackedBrirBundleSerializer::load (file);
        if (! result)
        {
            updateStatus ("Failed to load Head Tracking BRIR bundle: " + result.error);
            return;
        }

        auto status = juce::String (
            "Measured lateral BRIR bundle loaded. Generating a five-position Head Tracking XTC bank. "
            "Keep your head centred and use Recenter before auditioning tracking.");
        const auto cacheFile = appStateStore.getHeadTrackedBrirCacheFile();
        if (file != cacheFile)
        {
            juce::String cacheError;
            if (! HeadTrackedBrirBundleSerializer::save (
                    cacheFile, *result.bundle, cacheError))
                status << "\nAutomatic bundle cache update failed: " << cacheError;
        }
        if (const auto cacheIdentity =
                MeasurementCacheLoadCoordinator::FileIdentity::fromFile (cacheFile))
            cacheLoadCoordinator.markHandled (
                MeasurementCacheLoadCoordinator::Source::headTrackedBundle, *cacheIdentity);
        setHeadTrackedBundle (std::move (result.bundle), std::move (status), true);
    });
}

void MainComponent::exportCurrentSharedHrir()
{
    if (! isSharedDummyStaticModeSelected())
        return;

    std::shared_ptr<BrirData> measurementToExport = sharedDummyMeasurement;
    if (measurementToExport == nullptr)
    {
        if (sharedTrackingSettings.acousticModel != 0)
        {
            updateStatus ("Generate XTC first, then export its installed shared HRIR.");
            return;
        }
        auto buildResult = shared_dummy_head::buildSharedDummyHeadBrir (sharedDummyHeadSettings);
        if (! buildResult)
        {
            updateStatus ("Shared HRIR export failed: " + buildResult.error);
            return;
        }

        measurementToExport = std::move (buildResult.measurement);
    }

    const auto initialFile = buildTimestampedSharedHrirFile (appStateStore.getSharedBrirDirectory());
    exportChooser = std::make_unique<juce::FileChooser> ("Export Current Shared HRIR", initialFile, "*.wav");
    exportChooser->launchAsync (juce::FileBrowserComponent::saveMode
                                | juce::FileBrowserComponent::canSelectFiles
                                | juce::FileBrowserComponent::warnAboutOverwriting,
                                [this, measurementToExport] (const juce::FileChooser& chooser)
                                {
                                    auto file = normaliseWavExportTarget (chooser.getResult());
                                    if (file == juce::File())
                                        return;

                                    juce::String error;
                                    if (measurementToExport->saveToWavFile (file, audioEngine.getFormatManager(), error))
                                        updateStatus ("Shared HRIR export complete.");
                                    else
                                        updateStatus ("Shared HRIR export failed: " + error);
                                });
}

void MainComponent::exportInstalledFilters()
{
    if(exportChooser)return;
    persistence::SystemPresetXtcState snapshot;juce::String error;
    if(!captureSystemPresetXtc(snapshot,error)||snapshot.artifacts.empty())
    {updateStatus(error.isEmpty()?"Generate XTC before exporting its installed FIR.":error);return;}
    const int cell=snapshot.artifacts.size()==5?(int)snapshot.provenance.getProperty("activeCell",2):0;
    if(!juce::isPositiveAndBelow(cell,(int)snapshot.artifacts.size()))return;
    auto exact=std::make_shared<const DesignedFilterSet>(std::move(snapshot.artifacts[(size_t)cell].filters));
    exportChooser=std::make_unique<juce::FileChooser>("Export installed 4-channel XTC FIR",
        appStateStore.getSharedFilterDirectory().getChildFile("XTC-FLL-FLR-FRL-FRR.wav"),"*.wav");
    const juce::Component::SafePointer<MainComponent> safe(this);
    exportChooser->launchAsync(juce::FileBrowserComponent::saveMode|juce::FileBrowserComponent::canSelectFiles|juce::FileBrowserComponent::warnAboutOverwriting,
        [safe,exact](const juce::FileChooser& chooser)
        {
            if(!safe)return;
            const auto selected=chooser.getResult();
            juce::MessageManager::callAsync([safe]{if(safe)safe->exportChooser.reset();});
            if(selected==juce::File())return;
            const auto file=selected.withFileExtension("wav");
            safe->updateStatus("Exporting and verifying the installed XTC FIR...");
            safe->cacheLoadPool.addJob([safe,exact,file]
            {
                juce::String why;const bool ok=exportXtcFilterWav(file,*exact,why);
                juce::MessageManager::callAsync([safe,ok,why,file]
                {if(safe)safe->updateStatus(ok?"XTC FIR exported: "+file.getFullPathName():"XTC export failed: "+why);});
            });
        });
}

void MainComponent::restoreProjectMeasurement(std::shared_ptr<BrirData> source,std::shared_ptr<HeadTrackedBrirBundle> bundle)
{
    invalidateFeatureEditors();
    measurement=std::move(source);activePersonalizedMeasurement=measurement;
    headTrackedBundle=std::move(bundle);
    if(headTrackedBundle&&!headTrackedBundle->anchors.empty())
    {
        const double position=-1.0+.5*juce::jlimit(0,4,audibleHeadTrackedCell);
        const auto anchor=std::min_element(headTrackedBundle->anchors.begin(),headTrackedBundle->anchors.end(),
            [position](const auto& a,const auto& b){return std::abs(a.canonicalLateralPosition-position)<std::abs(b.canonicalLateralPosition-position);});
        activeHeadTrackedMeasurement=anchor->brir;
    }
    for(const auto kind:{MeasurementCacheLoadCoordinator::Source::brir,MeasurementCacheLoadCoordinator::Source::headTrackedBundle})
    {
        const auto file=kind==MeasurementCacheLoadCoordinator::Source::brir?appStateStore.getBrirCacheFile():appStateStore.getHeadTrackedBrirCacheFile();
        if(const auto identity=MeasurementCacheLoadCoordinator::FileIdentity::fromFile(file))cacheLoadCoordinator.markHandled(kind,*identity);
    }
    restoredSystemPresetArtifacts=true;updateMeasurementText();notifyAnalysisStateChanged();
}

void MainComponent::openSharedHrirSettingsDialog()
{
    if ((isSharedTrackingModeSelected() || isSharedDummyStaticModeSelected()) && sharedTrackingSettings.acousticModel != 0)
        return;
    constexpr int dialogWidth = 560;
    constexpr int dialogHeight = 400;
    if(ui::usesCanonicalNavigation(*this))
    {
        const auto context=std::make_shared<FeatureEditorSession>();
        const juce::Component::SafePointer<MainComponent> owner(this);
        auto editor=std::make_unique<SharedHrirSettingsComponent>(sharedDummyHeadSettings,
            [owner,context](shared_dummy_head::Settings settings)
            {
                if(!owner)return;
                if(!owner->featureEditorContextCurrent(context)){owner->rejectFeatureEditor(context);return;}
                owner->applySharedDummyHeadSettings(std::move(settings));
                if(owner&&owner->featureEditorSession==context)owner->refreshFeatureEditorContext(*context);
            });
        // Retain enough content height for every fixed HRIR control; the host
        // scrolls this complete form instead of clipping its last timing labels.
        editor->setSize(640,500);
        presentFeatureEditor(std::move(editor),juce::String::fromUTF8("공통 HRIR 설정"),context);
        return;
    }

    if (sharedHrirSettingsWindow != nullptr)
    {
        if (! sharedHrirSettingsWindow->isVisible())
        {
            sharedHrirSettingsWindow->centreAroundComponent (this, dialogWidth, dialogHeight);
            sharedHrirSettingsWindow->setVisible (true);
        }

        sharedHrirSettingsWindow->toFront (true);
        return;
    }

    auto* content = new SharedHrirSettingsComponent (sharedDummyHeadSettings,
                                                     [safeOwner = juce::Component::SafePointer<MainComponent> (this)] (shared_dummy_head::Settings nextSettings)
                                                     {
                                                         if (safeOwner != nullptr)
                                                             safeOwner->applySharedDummyHeadSettings (nextSettings);
                                                     });

    juce::DialogWindow::LaunchOptions options;
    options.content.setOwned (content);
    options.dialogTitle = "Shared HRIR Settings";
    options.componentToCentreAround = this;
    options.escapeKeyTriggersCloseButton = true;
    options.useNativeTitleBar = true;
    options.resizable = false;
    options.dialogBackgroundColour = bodyColour;
    auto* window = options.create();
    content->setSize (dialogWidth - 32, dialogHeight - 48);
    window->centreAroundComponent (this, dialogWidth, dialogHeight);
    window->setVisible (true);
    sharedHrirSettingsWindow = window;
}

void MainComponent::openHeadModelItdSettingsDialog()
{
    if(ui::usesCanonicalNavigation(*this))
    {
        const auto context=std::make_shared<FeatureEditorSession>();
        const juce::Component::SafePointer<MainComponent> owner(this);
        auto editor=std::make_unique<HeadModelItdSettingsComponent>(sharedTrackingSettings,
            [owner,context](shared_dummy_head::TrackingSettings settings)
            {
                if(!owner)return;
                if(!owner->featureEditorContextCurrent(context)){owner->rejectFeatureEditor(context);return;}
                owner->applySharedTrackingSettings(std::move(settings));
                if(owner&&owner->featureEditorSession==context)owner->refreshFeatureEditorContext(*context);
            });
        presentFeatureEditor(std::move(editor),juce::String::fromUTF8("머리 모델 · ITD 설정"),context);
        return;
    }
    delete sharedTrackingSettingsWindow.getComponent();
    auto* content = new HeadModelItdSettingsComponent (sharedTrackingSettings,
        [owner = juce::Component::SafePointer<MainComponent> (this)] (auto settings)
        { if (owner != nullptr) owner->applySharedTrackingSettings (std::move (settings)); });
    juce::DialogWindow::LaunchOptions options;
    options.content.setOwned (content);
    options.dialogTitle = "Measured BRIR / Head-model ITD setup";
    options.componentToCentreAround = this;
    options.escapeKeyTriggersCloseButton = true;
    options.useNativeTitleBar = true;
    options.resizable = false;
    options.dialogBackgroundColour = bodyColour;
    auto* window = options.create();
    window->centreAroundComponent (this, window->getWidth(), window->getHeight());
    window->setVisible (true);
    sharedTrackingSettingsWindow = window;
}

void MainComponent::openSharedTrackingSettingsDialog()
{
    if(ui::usesCanonicalNavigation(*this))
    {
        const auto graph=audioEngine.getSpatialGraph();
        const bool poseAdaptive=graph&&bool(graph->design().trackedStereo);
        const auto context=std::make_shared<FeatureEditorSession>();
        const juce::Component::SafePointer<MainComponent> owner(this);
        auto editor=std::make_unique<SharedTrackingSettingsComponent>(sharedTrackingSettings,headTrackingService,
            [owner,context](shared_dummy_head::TrackingSettings settings)
            {
                if(!owner)return;
                if(!owner->featureEditorContextCurrent(context)){owner->rejectFeatureEditor(context);return;}
                owner->applySharedTrackingSettings(std::move(settings));
                if(owner&&owner->featureEditorSession==context)owner->refreshFeatureEditorContext(*context);
            },isHeadTrackingModeSelected()||poseAdaptive,
            poseAdaptive||(isHeadTrackingModeSelected()&&!isSharedTrackingModeSelected()),poseAdaptive);
        editor->setSize(680,editor->getPreferredHeight(680));
        const auto title=poseAdaptive||isHeadTrackingModeSelected()?juce::String::fromUTF8("청취자 · 머리 추적 설정")
            :juce::String::fromUTF8("공통 HRTF 설정");
        presentFeatureEditor(std::move(editor),title,context);
        return;
    }
    if (sharedTrackingSettingsWindow != nullptr)
    {
        sharedTrackingSettingsWindow->setVisible (true);
        sharedTrackingSettingsWindow->toFront (true);
        return;
    }
    const auto graph=audioEngine.getSpatialGraph();
    const bool poseAdaptive=graph&&bool(graph->design().trackedStereo);
    auto* content = new SharedTrackingSettingsComponent (
        sharedTrackingSettings, headTrackingService,
        [owner = juce::Component::SafePointer<MainComponent> (this)] (auto settings)
        {
            if (owner != nullptr) owner->applySharedTrackingSettings (std::move (settings));
        }, isHeadTrackingModeSelected()||poseAdaptive, poseAdaptive||(isHeadTrackingModeSelected() && ! isSharedTrackingModeSelected()),poseAdaptive);
    auto* viewport = new juce::Viewport();
    viewport->setViewedComponent (content, true);
    viewport->setScrollBarsShown (true, false);
    content->setSize (680, content->getPreferredHeight (680));
    const auto* display = juce::Desktop::getInstance().getDisplays().getDisplayForRect (getScreenBounds());
    const auto availableHeight = display != nullptr ? display->userArea.getHeight() - 100 : 760;
    viewport->setSize (700, juce::jmin (content->getHeight(), juce::jmax (320, availableHeight)));
    juce::DialogWindow::LaunchOptions options;
    options.content.setOwned (viewport);
    options.dialogTitle = poseAdaptive ? "Listener / Tracking setup" : isSharedTrackingModeSelected() ? "Shared HRTF / Tracking setup"
        : isHeadTrackingModeSelected() ? "Listener / Tracking setup" : "Shared HRTF setup";
    options.componentToCentreAround = this;
    options.escapeKeyTriggersCloseButton = true;
    options.useNativeTitleBar = true;
    options.resizable = false;
    options.dialogBackgroundColour = bodyColour;
    auto* window = options.create();
    window->centreAroundComponent (this, window->getWidth(), window->getHeight());
    window->setVisible (true);
    sharedTrackingSettingsWindow = window;
}

void MainComponent::applySharedTrackingSettings (shared_dummy_head::TrackingSettings settings)
{
    settings.sanitise();
    if (settings == sharedTrackingSettings) return;
    const auto acousticOnly = [] (auto value)
    {
        value.lateralUnitsToCm = 1.0;
        value.lateralCalibrationValid = false;
        value.lateralCalibrationSourceId = {};
        value.yawDirectionSign = 1;
        value.webcamScaleMethod = 1;
        value.faceWidthOffsetCm = 0.0;
        value.noseToHeadCentreCm = 9.0;
        value.mirrorTrackingView = true;
        return value;
    };
    const auto acousticChanged = acousticOnly (settings) != acousticOnly (sharedTrackingSettings);
    auto priorMapping = sharedTrackingSettings;
    priorMapping.mirrorTrackingView = settings.mirrorTrackingView;
    const auto mappingChanged = priorMapping != settings;
    if(mappingChanged)scenePhysicalTracking.needsPrime=true;
    sharedTrackingSettings = std::move (settings);
    if (sharedTrackingSettings.acousticModel != 0)
        delete sharedHrirSettingsWindow.getComponent();
    saveStateToStore();
    if (! isSharedTrackingModeSelected() && ! isSharedDummyStaticModeSelected() && ! headModelItdToggle.getToggleState()) return;
    if (! acousticChanged)
    {
        if (isSharedTrackingModeSelected() && mappingChanged) headTrackedSelectorNeedsPrime = true;
        return; // Tracker/view calibration cannot force an identical audible FIR rebuild.
    }
    ++designInputRevision;
    headTrackedSelectorNeedsPrime = true;
    refreshModeUi();
    queueAutoDesignRefresh();
}

std::optional<double> MainComponent::currentTrackingCoordinate (
    const head_tracking::HeadTrackingRuntimeSnapshot& tracker, juce::String& error) const
{
    if (isSharedTrackingModeSelected())
        return shared_tracking_ui::normalizedCoordinate (tracker, sharedTrackingSettings, error);
    if (savedTrackingMetadata && headTrackedBundle == nullptr)
    {
        const auto& metadata = *savedTrackingMetadata;
        if (!tracker.relativeLateralCoordinate || tracker.relativeLateralCoordinate->space != metadata.coordinateSpace
            || head_tracking::headTrackingSourceIdentity (tracker) != metadata.trackingSource)
        {
            error = "the tracker does not match the saved measured filter bank.";
            return {};
        }
        return tracker.relativeLateralCoordinate->value * (double) -metadata.leftDirectionSign / metadata.rawLateralSpan;
    }
    if (headTrackedBundle == nullptr || headTrackedBundle->anchors.empty() || ! tracker.relativeLateralCoordinate
        || tracker.relativeLateralCoordinate->space != headTrackedBundle->lateralCoordinateSpace
        || head_tracking::headTrackingSourceIdentity (tracker) != headTrackedBundle->anchors[0].trackingSource)
    {
        error = "the tracker does not match this measured lateral bundle.";
        return {};
    }
    return tracker.relativeLateralCoordinate->value * (double) -headTrackedBundle->leftDirectionSign
        / headTrackedBundle->rawLateralSpan;
}

void MainComponent::applySharedDummyHeadSettings (shared_dummy_head::Settings nextSettings)
{
    nextSettings.sanitise();

    if (nextSettings.symmetrizeReference == sharedDummyHeadSettings.symmetrizeReference
        && nextSettings.ipsilateralAngleDeg == sharedDummyHeadSettings.ipsilateralAngleDeg
        && nextSettings.elevationAngleDeg == sharedDummyHeadSettings.elevationAngleDeg
        && nextSettings.contralateralAngleDeg == sharedDummyHeadSettings.contralateralAngleDeg
        && nextSettings.crossEarItdOffsetUs == sharedDummyHeadSettings.crossEarItdOffsetUs)
    {
        return;
    }

    sharedDummyHeadSettings = nextSettings;
    if ((isSharedTrackingModeSelected() || isSharedDummyStaticModeSelected()) && sharedTrackingSettings.acousticModel != 0)
    {
        saveStateToStore();
        return; // Preserve legacy settings without changing the analytic plant.
    }
    ++designInputRevision;
    saveStateToStore();
    updateMeasurementText();
    queueAutoDesignRefresh();
}

void MainComponent::requestDesign()
{
    const auto inputKind = getCurrentDesignInputKind();
    if (restoredSystemPresetArtifacts && inputKind == DesignInputKind::none)
    {
        updateStatus ("The system preset contains installed XTC filters. Load their measured BRIR source before redesigning; the saved filters remain active.");
        return;
    }

    if (designJobInFlight)
    {
        // Coalesce repeated UI changes without blocking the message thread on
        // a potentially expensive solver/render job. The stale result handler
        // starts this request as soon as the worker becomes available.
        invalidateInFlightDesignJob();
        autoDesignRefreshPending = true;
        lastDesignSettingsChangeMs = 0;
        updateStatus ("Generating XTC... latest request queued.");
        return;
    }

    if (! supersedePendingStaticDesignInstall())
    {
        autoDesignRefreshPending = true;
        lastDesignSettingsChangeMs = 0;
        updateStatus (
            "The current FIR transition has already become audible. It will finish before the latest design starts.");
        return;
    }

    // A direct Generate action supersedes any debounced refresh for the same
    // current UI state, so it must not leave a redundant timer request behind.
    autoDesignRefreshPending = false;
    if (! generation::publicStereoSupported (generatorControls.getSettings()))
    {
        startupAutoGeneratePending = false;
        startupBypassRestorePending = false;
        audioEngine.setSpeakerOutputSuppressed (false);
        updateStatus (xtcUnavailable);
        return;
    }
    designCancellation->store(true, std::memory_order_relaxed);
    designCancellation = std::make_shared<std::atomic<bool>>(false);
    const auto generation = latestDesignGeneration.fetch_add (1) + 1;
    const xtc_mode::DesignRequestToken request {
        generation,
        modeBox.getSelectedId(),
        inputKind,
        designInputRevision
    };
    designJobInFlight = true;
    updateStatus (isHeadTrackingModeSelected()
                      ? "Generating the five-position Head Tracking XTC bank..."
                      : "Generating XTC...");

    if (inputKind == DesignInputKind::none)
    {
        designJobInFlight = false;
        audioEngine.setSpeakerOutputSuppressed (false);
        startupAutoGeneratePending = false;
        startupBypassRestorePending = false;
        updateStatus (isHeadTrackingModeSelected()
                          ? "Load a measured lateral BRIR bundle before generating Head Tracking XTC."
                          : "Load a 4-channel BRIR before generating XTC.");
        return;
    }

    if (inputKind == DesignInputKind::headTrackedBundle
        || inputKind == DesignInputKind::sharedTracking)
    {
        headTrackedBankStale = true;
        designPool.addJob (
            new HeadTrackedDesignJob (
                juce::Component::SafePointer<MainComponent> (this),
                request,
                audioEngine,
                headTrackedBundle,
                buildCurrentSettings(), sharedDummyHeadSettings, sharedTrackingSettings, designCancellation),
            true);
        return;
    }

    designPool.addJob (new DesignJob (juce::Component::SafePointer<MainComponent> (this),
                                      request,
                                      audioEngine,
                                      inputKind == DesignInputKind::personalized ? measurement : nullptr,
                                      sharedDummyHeadSettings,
                                      sharedTrackingSettings,
                                      buildCurrentSettings(), designCancellation),
                       true);
}

void MainComponent::handleDesignResult (xtc_mode::DesignRequestToken request,
                                        std::shared_ptr<BrirData> effectiveMeasurement,
                                        std::shared_ptr<adaptive::Design> design,
                                        std::shared_ptr<DesignedFilterSet> renderedFilters,
                                        std::shared_ptr<AudioEngine::PreparedStaticFilterInstall> preparedStaticInstall,
                                        juce::String inputSummary,
                                        juce::String error)
{
    if (! xtc_mode::acceptsDesignResult (
            request, getCurrentDesignRequestToken()))
    {
        designJobInFlight = false;
        if (autoDesignRefreshPending && getCurrentDesignInputKind() != DesignInputKind::none)
        {
            autoDesignRefreshPending = false;
            requestDesign();
        }
        return;
    }

    designJobInFlight = false;
    if (design != nullptr && design->settings.headModelItdCorrection)
    {
        lastHeadModelItdAttempt = design->headModelItdReport.describe();
        updateHeadModelItdReport();
    }
    const auto inputKind = request.inputKind;

    if (error.isNotEmpty() || design == nullptr || ! design->isValid()
        || renderedFilters == nullptr || ! renderedFilters->isValid()
        || preparedStaticInstall == nullptr
        || ! preparedStaticInstall->isValid())
    {
        const auto protectedContractTransition = startupAutoGeneratePending
                                              || startupBypassRestorePending;
        if (protectedContractTransition && inputKind == DesignInputKind::sharedDummy)
            sharedDummyMeasurement.reset();
        if (protectedContractTransition)
        {
            audioEngine.clearFilters();
            audioEngine.setXtcBypassed (true);
            activePersonalizedMeasurement.reset();
            activeHeadTrackedMeasurement.reset();
            activeDesign.reset();
            activeStaticFilters.reset();
            activeDesignInputKind = DesignInputKind::none;
            activeDesignInputSummary.clear();
        }
        audioEngine.setSpeakerOutputSuppressed (false);
        startupAutoGeneratePending = false;
        startupBypassRestorePending = false;
        updateStatus (error.isNotEmpty() ? error : "XTC generation failed.");
        if (protectedContractTransition)
            notifyAnalysisStateChanged();
        return;
    }

    const auto hadActiveFilters = audioEngine.hasActiveFilters();
    const auto preserveAuditionState = ! startupAutoGeneratePending && hadActiveFilters;
    const auto bypassRequested = startupBypassRestorePending
        ? startupBypassState
        : (preserveAuditionState ? audioEngine.isXtcBypassed() : true);
    const auto startBypassed =
        bypassRequested || ! hadActiveFilters;

    pendingStaticDesignInstall = std::make_unique<PendingStaticDesignInstall>();
    pendingStaticDesignInstall->request = request;
    pendingStaticDesignInstall->inputKind = inputKind;
    pendingStaticDesignInstall->effectiveMeasurement =
        std::move (effectiveMeasurement);
    pendingStaticDesignInstall->design = std::move (design);
    pendingStaticDesignInstall->renderedFilters =
        std::move (renderedFilters);
    pendingStaticDesignInstall->prepared =
        std::move (preparedStaticInstall);
    pendingStaticDesignInstall->inputSummary = std::move (inputSummary);
    pendingStaticDesignInstall->startBypassed = startBypassed;

    if (! preserveAuditionState)
    {
        // Startup and mode-contract changes are protected by output
        // suppression and deliberately use the normal staged install. Same-mode
        // regeneration below must keep the old FIR audible instead.
        if (! audioEngine.installPreparedStaticFilters (
                pendingStaticDesignInstall->prepared, startBypassed))
        {
            pendingStaticDesignInstall.reset();
            updateStatus (
                "The audio device changed while static XTC was being prepared. Regenerating for the current device...");
            requestDesign();
            return;
        }

        pendingStaticDesignInstall->prepared.reset();
        commitPendingStaticDesignInstall (false);
        return;
    }

    attemptPendingStaticDesignInstall();
}

void MainComponent::attemptPendingStaticDesignInstall()
{
    if (pendingStaticDesignInstall == nullptr
        || pendingStaticDesignInstall->phase
               == PendingStaticInstallPhase::transitioning)
        return;

    auto& pending = *pendingStaticDesignInstall;
    const auto updatePendingStatus = [this] (const juce::String& message)
    {
        if (baseStatusText != message)
            updateStatus (message);
    };
    if (! xtc_mode::acceptsDesignResult (
            pending.request, getCurrentDesignRequestToken()))
    {
        pendingStaticDesignInstall.reset();
        return;
    }

    if (pending.renderedFilters == nullptr || pending.prepared == nullptr)
    {
        pendingStaticDesignInstall.reset();
        updateStatus ("Prepared XTC filters are unavailable; keeping the current filter.");
        return;
    }

    if (pending.phase == PendingStaticInstallPhase::waitingForCleanBypass
        && pending.cleanBypassReason != PendingStaticCleanBypassReason::none
        && (! audioEngine.isXtcBypassed()
            || ! audioEngine.isStaticXtcBypassSettled()))
    {
        const auto waitMessage = pending.cleanBypassReason
                       == PendingStaticCleanBypassReason::latencyChange
                   ? juce::String (
                         "The regenerated FIR has a different latency. The previous FIR remains active. Enable XTC bypass; the new FIR will install automatically after clean bypass is reached.")
                   : juce::String (
                         "Holding the current FIR while it reaches clean bypass; the prepared replacement will install afterwards.");
        updatePendingStatus (waitMessage);
        return;
    }

    const auto startBypassed = audioEngine.isXtcBypassed();
    auto transitionId = std::uint64_t {};
    const auto installResult =
        audioEngine.installPreparedStaticFiltersWithActiveCrossfade (
            pending.prepared, startBypassed, transitionId);
    if (installResult
        == AudioEngine::ActiveStaticFilterInstallResult::transitionBusy)
    {
        pending.phase = PendingStaticInstallPhase::waitingForTransitionSlot;
        updatePendingStatus (
            "Holding the current FIR while its active transition or clean-bypass fade finishes; the latest regenerated FIR remains prepared.");
        return;
    }
    if (installResult
        == AudioEngine::ActiveStaticFilterInstallResult::cleanBypassRequired)
    {
        pending.phase = PendingStaticInstallPhase::waitingForCleanBypass;
        pending.cleanBypassReason =
            PendingStaticCleanBypassReason::engineRequested;
        if (! audioEngine.isXtcBypassed())
            audioEngine.setXtcBypassed (true);
        updatePendingStatus (
            "Holding the current FIR while it fades into clean bypass; the prepared replacement will install afterwards.");
        return;
    }
    if (installResult
        == AudioEngine::ActiveStaticFilterInstallResult::latencyMismatch)
    {
        pending.phase = PendingStaticInstallPhase::waitingForCleanBypass;
        pending.cleanBypassReason =
            PendingStaticCleanBypassReason::latencyChange;
        updatePendingStatus (
            "The regenerated FIR has a different latency. The previous FIR remains active. Enable XTC bypass; the new FIR will install automatically after clean bypass is reached.");
        return;
    }
    if (installResult != AudioEngine::ActiveStaticFilterInstallResult::installed)
    {
        pendingStaticDesignInstall.reset();
        updateStatus (
            "The audio device changed while static XTC was being prepared. Regenerating for the current device...");
        requestDesign();
        return;
    }

    pending.startBypassed = startBypassed;
    pending.prepared.reset();
    if (transitionId != 0)
    {
        pending.phase = PendingStaticInstallPhase::transitioning;
        pending.transitionId = transitionId;
        updateStatus (
            "The regenerated FIR is ready. The current FIR remains audible while the new FIR warms and completes its old-to-new transition.");
        return;
    }

    commitPendingStaticDesignInstall (false);
}

void MainComponent::updatePendingStaticDesignInstall()
{
    if (pendingStaticDesignInstall == nullptr)
        return;

    if (pendingStaticDesignInstall->phase
        != PendingStaticInstallPhase::transitioning)
    {
        attemptPendingStaticDesignInstall();
        return;
    }

    const auto transitionState =
        audioEngine.getStaticFilterTransitionState (
            pendingStaticDesignInstall->transitionId);
    if (transitionState == AudioEngine::StaticFilterTransitionState::pending)
        return;

    if (transitionState == AudioEngine::StaticFilterTransitionState::cancelled)
    {
        const auto requestWasCurrent = xtc_mode::acceptsDesignResult (
            pendingStaticDesignInstall->request,
            getCurrentDesignRequestToken());
        pendingStaticDesignInstall.reset();
        if (requestWasCurrent)
        {
            autoDesignRefreshPending = true;
            lastDesignSettingsChangeMs = 0;
            updateStatus (
                "The regenerated FIR transition was cancelled. Regenerating the latest settings...");
        }
        return;
    }

    const auto completedRequestWasCurrent = xtc_mode::acceptsDesignResult (
        pendingStaticDesignInstall->request,
        getCurrentDesignRequestToken());
    commitPendingStaticDesignInstall (true);
    if (! completedRequestWasCurrent)
    {
        autoDesignRefreshPending = true;
        lastDesignSettingsChangeMs = 0;
        updateStatus (
            "An in-progress FIR transition completed safely. Regenerating the newer settings now...");
    }
}

bool MainComponent::supersedePendingStaticDesignInstall()
{
    if (pendingStaticDesignInstall == nullptr)
        return true;

    if (pendingStaticDesignInstall->phase
        != PendingStaticInstallPhase::transitioning)
    {
        pendingStaticDesignInstall.reset();
        return true;
    }

    const auto transitionState =
        audioEngine.getStaticFilterTransitionState (
            pendingStaticDesignInstall->transitionId);
    if (transitionState != AudioEngine::StaticFilterTransitionState::pending)
    {
        updatePendingStaticDesignInstall();
        return true;
    }

    if (audioEngine.tryCancelPendingStaticFilterTransition (
            pendingStaticDesignInstall->transitionId))
    {
        pendingStaticDesignInstall.reset();
        return true;
    }

    if (xtc_mode::acceptsDesignResult (
            pendingStaticDesignInstall->request,
            getCurrentDesignRequestToken()))
        latestDesignGeneration.fetch_add (1);
    return false;
}

void MainComponent::discardPendingStaticDesignInstallForProtectedReplacement()
{
    if (pendingStaticDesignInstall == nullptr)
        return;

    if (pendingStaticDesignInstall->phase
            == PendingStaticInstallPhase::transitioning)
    {
        // A warming transition can be restored immediately. Once its fade is
        // audible it cannot be cancelled continuously, but protected output is
        // about to be muted and the latest generic install will replace it
        // under the callback lock without exposing either intermediate FIR.
        juce::ignoreUnused (
            audioEngine.tryCancelPendingStaticFilterTransition (
                pendingStaticDesignInstall->transitionId));
    }
    pendingStaticDesignInstall.reset();
}

void MainComponent::commitPendingStaticDesignInstall (
    bool completedActiveCrossfade)
{
    if (pendingStaticDesignInstall == nullptr)
        return;

    const auto completedRequestIsCurrent = xtc_mode::acceptsDesignResult (
        pendingStaticDesignInstall->request, getCurrentDesignRequestToken());
    auto completed = std::move (pendingStaticDesignInstall);
    activeDesignInputKind = completed->inputKind;
    activeDesignInputSummary = std::move (completed->inputSummary);
    if (completed->inputKind == DesignInputKind::personalized)
        activePersonalizedMeasurement =
            std::move (completed->effectiveMeasurement);
    else
        activePersonalizedMeasurement.reset();
    if (completed->inputKind == DesignInputKind::sharedDummy)
        sharedDummyMeasurement = std::move (completed->effectiveMeasurement);

    activeDesign = std::move (completed->design);
    activeStaticFilters = std::move (completed->renderedFilters);
    if (roomCorrectionSourceUpdatedSinceChange) roomCorrectionPlantNeedsXtcUpdate = false;
    if (completedRequestIsCurrent)
    {
        audioEngine.setSpeakerOutputSuppressed (false);
        startupAutoGeneratePending = false;
        startupBypassRestorePending = false;
    }
    refreshBypassButton();

    auto statusText = readableStatusFromDesign (*activeDesign)
                    + "\nMode: " + modeBox.getText();
    if (completedActiveCrossfade)
        statusText << "\nXTC was regenerated through a warmed old-to-new FIR crossfade.";
    else if (completed->startBypassed)
        statusText << "\nXTC was generated safely and left bypassed. Disable bypass when ready to audition.";
    else
        statusText << "\nXTC was installed through the protected staged path.";
    if (activeDesignInputSummary.isNotEmpty())
        statusText << "\n" << activeDesignInputSummary;
    if (activeStaticFilters != nullptr && activeStaticFilters->generatorDiagnosticsJson.isEmpty()
        && activeStaticFilters->summary.isNotEmpty())
        statusText << "\n" << activeStaticFilters->summary;
    updateStatus (statusText);
    notifyAnalysisStateChanged();
}

void MainComponent::handleHeadTrackedDesignResult (
    xtc_mode::DesignRequestToken request,
    std::array<std::shared_ptr<BrirData>, headTrackedBankSize> measurements,
    std::array<std::shared_ptr<adaptive::Design>, headTrackedBankSize> designs,
    std::array<std::shared_ptr<DesignedFilterSet>, headTrackedBankSize> renderedFilters,
    std::array<std::shared_ptr<AudioEngine::PreparedStaticFilterInstall>,
               headTrackedBankSize>
        preparedInstalls,
    juce::String interpolationSummary,
    juce::String error)
{
    if (! xtc_mode::acceptsDesignResult (
            request, getCurrentDesignRequestToken()))
    {
        designJobInFlight = false;
        if (autoDesignRefreshPending
            && getCurrentDesignInputKind() != DesignInputKind::none)
        {
            autoDesignRefreshPending = false;
            requestDesign();
        }
        return;
    }

    if (pendingHeadTrackedTransitionId != 0)
    {
        juce::ignoreUnused (
            audioEngine.tryCancelPendingStaticFilterTransition (
                pendingHeadTrackedTransitionId));
        updatePendingHeadTrackedTransition();
        if (pendingHeadTrackedTransitionId != 0)
        {
            // Do not replace the bank arrays while their old-to-new transition
            // still owns metadata from the current generation. The fade is only
            // 50 ms; discard this result and coalesce one fresh design after it
            // completes instead of blocking the message thread or mislabelling
            // the audible filter.
            designJobInFlight = false;
            autoDesignRefreshPending = true;
            lastDesignSettingsChangeMs =
                juce::Time::getMillisecondCounter();
            updateStatus (
                "The current Head Tracking FIR transition is finishing. "
                "The latest bank will regenerate immediately afterwards.");
            return;
        }
    }

    designJobInFlight = false;
    if (request.inputKind == DesignInputKind::headTrackedBundle && headModelItdToggle.getToggleState())
    {
        lastHeadModelItdAttempt.clear();
        for (size_t cell = 0; cell < designs.size(); ++cell)
            if (designs[cell] != nullptr && designs[cell]->settings.headModelItdCorrection)
                lastHeadModelItdAttempt << headTrackedCellName ((int) cell) << ": "
                    << designs[cell]->headModelItdReport.describe() << "\n";
        updateHeadModelItdReport();
    }
    for (int cell = 0; cell < (int) headTrackedBankSize && error.isEmpty(); ++cell)
    {
        if (measurements[(size_t) cell] == nullptr
            || designs[(size_t) cell] == nullptr
            || ! designs[(size_t) cell]->isValid()
            || renderedFilters[(size_t) cell] == nullptr
            || ! renderedFilters[(size_t) cell]->isValid()
            || preparedInstalls[(size_t) cell] == nullptr
            || ! preparedInstalls[(size_t) cell]->isValid())
            error = "The five-position Head Tracking filter bank is incomplete.";
    }

    if (error.isNotEmpty())
    {
        const auto protectedContractTransition = startupAutoGeneratePending
                                              || startupBypassRestorePending;
        headTrackedBankStale = true;
        if (protectedContractTransition)
        {
            audioEngine.clearFilters();
            audioEngine.setXtcBypassed (true);
            activeDesign.reset();
            activeStaticFilters.reset();
            activeDesignInputKind = DesignInputKind::none;
            activeDesignInputSummary.clear();
        }
        audioEngine.setSpeakerOutputSuppressed (false);
        startupAutoGeneratePending = false;
        startupBypassRestorePending = false;
        updateStatus (error);
        updateHeadTrackedRuntimeStatus (
            protectedContractTransition
                ? juce::String ("Filter bank generation failed; XTC filters were cleared and output remains safely bypassed.")
                : juce::String ("Filter bank generation failed; the last audible filter is held."));
        if (protectedContractTransition)
            notifyAnalysisStateChanged();
        return;
    }

    const auto hadActiveFilters = audioEngine.hasActiveFilters();
    const auto protectedContractTransition = startupAutoGeneratePending
                                          || startupBypassRestorePending;
    const auto preserveAuditionState =
        ! protectedContractTransition && hadActiveFilters;
    if (! preserveAuditionState
        || activeDesignInputKind != request.inputKind)
    {
        activeHeadTrackedMeasurement.reset();
        audibleHeadTrackedBankGeneration = 0;
        audibleHeadTrackedCell = -1;
    }

    headTrackedMeasurements = std::move (measurements);
    headTrackedDesigns = std::move (designs);
    headTrackedFilters = std::move (renderedFilters);
    headTrackedPreparedInstalls = std::move (preparedInstalls);
    headTrackedRmsReference=headTrackedPreparedInstalls[headTrackedCentreCell]->rmsReference;
    for(size_t cell=0;cell<headTrackedBankSize;++cell)
        headTrackedSceneCoefficients[cell]=headTrackedPreparedInstalls[cell]->processor->rmsCoefficients();
    headTrackedPrepareGenerationInFlight = {};
    activeHeadTrackedBankGeneration = request.generation;
    desiredHeadTrackedCell = headTrackedCentreCell;
    pendingHeadTrackedCell = -1;
    pendingHeadTrackedOriginCell = -1;
    pendingHeadTrackedBankGeneration = 0;
    pendingHeadTrackedInputRevision = 0;
    pendingHeadTrackedTransitionId = 0;
    pendingCleanBypassHeadTrackedCell = -1;
    pendingHeadTrackedCleanBypassReason =
        HeadTrackedCleanBypassReason::none;
    headTrackedBankStale = false;
    configureHeadTrackedSelector();

    const auto bypassRequested = startupBypassRestorePending
        ? startupBypassState
        : (preserveAuditionState ? audioEngine.isXtcBypassed() : true);
    const auto startBypassed = bypassRequested || ! hadActiveFilters;

    auto centrePrepared = std::move (
        headTrackedPreparedInstalls[(size_t) headTrackedCentreCell]);
    auto transitionId = std::uint64_t {};
    const auto installResult = preserveAuditionState
        ? audioEngine.installPreparedStaticFiltersWithActiveCrossfade (
              centrePrepared, startBypassed, transitionId)
        : (audioEngine.installPreparedStaticFilters (
               centrePrepared, startBypassed)
               ? AudioEngine::ActiveStaticFilterInstallResult::installed
               : AudioEngine::ActiveStaticFilterInstallResult::geometryChanged);
    if (installResult != AudioEngine::ActiveStaticFilterInstallResult::installed)
    {
        if (installResult
            == AudioEngine::ActiveStaticFilterInstallResult::transitionBusy)
        {
            headTrackedPreparedInstalls[(size_t) headTrackedCentreCell] =
                std::move (centrePrepared);
            updateStatus (
                "Holding the current Head Tracking FIR until its transition "
                "finishes; the new centre filter remains prepared.");
            updateHeadTrackedRuntimeStatus (
                "Holding the current filter until the pending FIR transition finishes.");
            return;
        }

        if (installResult
            == AudioEngine::ActiveStaticFilterInstallResult::cleanBypassRequired)
        {
            headTrackedPreparedInstalls[(size_t) headTrackedCentreCell] =
                std::move (centrePrepared);
            deferHeadTrackedInstallUntilCleanBypass (
                headTrackedCentreCell,
                HeadTrackedCleanBypassReason::engineRequested);
            return;
        }

        if (installResult
            == AudioEngine::ActiveStaticFilterInstallResult::latencyMismatch)
        {
            headTrackedPreparedInstalls[(size_t) headTrackedCentreCell] =
                std::move (centrePrepared);
            deferHeadTrackedInstallUntilCleanBypass (
                headTrackedCentreCell,
                HeadTrackedCleanBypassReason::latencyChange);
            return;
        }

        // The expensive FIR design remains valid across a device-geometry
        // change. Rebuild only the prepared convolution instance.
        headTrackedPreparedInstalls[(size_t) headTrackedCentreCell].reset();
        queueHeadTrackedAnchorPreparation (headTrackedCentreCell);
        updateStatus (
            "The audio device changed while the five-position Head Tracking filter bank was staged. "
            "Re-preparing the centre filter for the current device...");
        return;
    }

    centrePrepared.reset();
    if (transitionId != 0)
    {
        pendingHeadTrackedCell = headTrackedCentreCell;
        pendingHeadTrackedOriginCell = audibleHeadTrackedCell;
        pendingHeadTrackedBankGeneration = activeHeadTrackedBankGeneration;
        pendingHeadTrackedInputRevision = designInputRevision;
        pendingHeadTrackedTransitionId = transitionId;
        updateStatus (
            "The regenerated five-position Head Tracking bank is ready. "
            "The current FIR remains audible while the new centre FIR warms "
            "and completes its old-to-new transition."
            + (interpolationSummary.isNotEmpty()
                   ? "\n" + interpolationSummary
                   : juce::String()));
        updateHeadTrackedRuntimeStatus (
            "Holding the current filter; warmed transition to the regenerated C filter is in progress.");
        return;
    }

    audibleHeadTrackedCell = headTrackedCentreCell;
    audibleHeadTrackedBankGeneration = activeHeadTrackedBankGeneration;
    activeHeadTrackedMeasurement =
        headTrackedMeasurements[(size_t) headTrackedCentreCell];
    activeDesignInputKind = isSharedTrackingModeSelected()
        ? DesignInputKind::sharedTracking : DesignInputKind::headTrackedBundle;
    activeDesignInputSummary =
        isSharedTrackingModeSelected()
            ? "Synthetic shared HRTF geometry; five position-dependent transfer functions."
            : "Measured lateral bundle; five-position plant bank.";
    activeDesign = headTrackedDesigns[(size_t) headTrackedCentreCell];
    activeStaticFilters = headTrackedFilters[(size_t) headTrackedCentreCell];
    if (roomCorrectionSourceUpdatedSinceChange) roomCorrectionPlantNeedsXtcUpdate = false;
    audioEngine.setSpeakerOutputSuppressed (false);
    startupAutoGeneratePending = false;
    startupBypassRestorePending = false;
    refreshBypassButton();
    queueHeadTrackedAnchorPreparation (headTrackedCentreCell);

    auto statusText = juce::String (
        "Five-position Head Tracking XTC bank ready. Centre is installed.")
        + (isSharedTrackingModeSelected()
               ? "\n" + shared_dummy_head::describeSharedTrackingSettings (sharedTrackingSettings)
               : "\nMeasured lateral span from C to each edge: "
                    + juce::String (headTrackedBundle->rawLateralSpan, 3))
        + "\nRecenter at C while facing forward. Fresh lateral poses select L, L-C, C, C-R, or R; "
          "stale/out-of-range poses hold the last filter."
        + (interpolationSummary.isNotEmpty()
               ? "\n" + interpolationSummary
               : juce::String())
        + juce::String (startBypassed
                           ? "\nThe bank was left bypassed for safe audition."
                           : "\nThe centre filter is active; lateral position changes use a warmed old-to-new FIR transition.");
    updateStatus (statusText);
    updateHeadTrackedRuntimeStatus ("C filter ready; sit at centre, face forward, and press Recenter.");
    notifyAnalysisStateChanged();
}

void MainComponent::handleHeadTrackedPrepareResult (
    HeadTrackedPrepareToken token,
    std::shared_ptr<AudioEngine::PreparedStaticFilterInstall> prepared)
{
    if (! juce::isPositiveAndBelow (token.cellIndex, (int) headTrackedBankSize))
        return;

    auto& inFlight = headTrackedPrepareGenerationInFlight[(size_t) token.cellIndex];
    if (inFlight == token.bankGeneration)
        inFlight = 0;

    if (token.bankGeneration != activeHeadTrackedBankGeneration
        || token.inputRevision != designInputRevision
        || headTrackedBankStale
        || prepared == nullptr || ! prepared->isValid())
        return;

    headTrackedSceneCoefficients[(size_t)token.cellIndex]=prepared->processor->rmsCoefficients();
    headTrackedPreparedInstalls[(size_t) token.cellIndex] = std::move (prepared);

    // A device-geometry change can invalidate the centre instance between
    // design completion and its first installation. There is no audible cell
    // for the runtime selector to hold in that state, so retry the safe centre
    // install immediately after its replacement instance is ready.
    if (audibleHeadTrackedBankGeneration
            != activeHeadTrackedBankGeneration
        && token.cellIndex == headTrackedCentreCell)
    {
        requestHeadTrackedAnchor (headTrackedCentreCell, true);
        return;
    }

    // Other preparation results only populate the cache. Installation is
    // decided by the next runtime tick after it revalidates the latest pose
    // and coverage.
}

void MainComponent::queueHeadTrackedAnchorPreparation (int cellIndex)
{
    if (! juce::isPositiveAndBelow (cellIndex, (int) headTrackedBankSize)
        || activeHeadTrackedBankGeneration <= 0
        || headTrackedBankStale
        || headTrackedFilters[(size_t) cellIndex] == nullptr
        || headTrackedPreparedInstalls[(size_t) cellIndex] != nullptr
        || headTrackedPrepareGenerationInFlight[(size_t) cellIndex]
               == activeHeadTrackedBankGeneration)
        return;

    const HeadTrackedPrepareToken token {
        activeHeadTrackedBankGeneration,
        designInputRevision,
        cellIndex
    };
    headTrackedPrepareGenerationInFlight[(size_t) cellIndex] =
        activeHeadTrackedBankGeneration;
    designPool.addJob (
        new HeadTrackedPrepareJob (
            juce::Component::SafePointer<MainComponent> (this),
            token,
            audioEngine,
            headTrackedFilters[(size_t) cellIndex], headTrackedRmsReference),
        true);
}

void MainComponent::deferHeadTrackedInstallUntilCleanBypass (
    int cellIndex,
    HeadTrackedCleanBypassReason reason)
{
    if (! juce::isPositiveAndBelow (cellIndex, (int) headTrackedBankSize)
        || reason == HeadTrackedCleanBypassReason::none)
        return;

    headTrackedBankStale = true;
    pendingCleanBypassHeadTrackedCell = cellIndex;
    pendingHeadTrackedCleanBypassReason = reason;
    if (reason == HeadTrackedCleanBypassReason::engineRequested)
    {
        updateStatus ("The prepared Head Tracking FIR is waiting for the requested clean bypass.");
        updateHeadTrackedRuntimeStatus ("Holding the current FIR until clean bypass is reached.");
        return;
    }

    updateStatus (
        "The requested Head Tracking FIR has a different latency. "
        "The previous FIR remains active. Enable XTC bypass; the new FIR will "
        "install automatically after clean bypass is reached.");
    updateHeadTrackedRuntimeStatus (
        "Holding " + headTrackedCellName (audibleHeadTrackedCell)
        + "; enable XTC bypass for the latency-changing "
        + headTrackedCellName (cellIndex) + " FIR.");
}

void MainComponent::requestHeadTrackedAnchor (
    int cellIndex,
    bool allowUnavailableTrackerForSafeRestore)
{
    const auto targetAlreadyAudible =
        cellIndex == audibleHeadTrackedCell
        && audibleHeadTrackedBankGeneration
               == activeHeadTrackedBankGeneration;
    if (! isHeadTrackingModeSelected()
        || ! juce::isPositiveAndBelow (cellIndex, (int) headTrackedBankSize)
        || targetAlreadyAudible
        || cellIndex == pendingHeadTrackedCell
        || (headTrackedBankStale
            && ! allowUnavailableTrackerForSafeRestore))
        return;

    const auto protectedContractTransition = startupAutoGeneratePending
                                          || startupBypassRestorePending;
    const auto initialCentreInstall =
        cellIndex == headTrackedCentreCell
        && (protectedContractTransition
            || ! audioEngine.hasActiveFilters());
    const auto tracker = headTrackingService.snapshot();
    if (! initialCentreInstall && ! allowUnavailableTrackerForSafeRestore)
    {
        if (tracker.state != head_tracking::HeadTrackingRuntimeState::tracking
            || ! tracker.freshness.isUsable()
            || ! tracker.hasReferencePose
            || ! tracker.source.latestPose.has_value()
            || tracker.source.latestPose->sequence != lastHeadTrackedPoseSequence)
            return;
        juce::String poseError;
        const auto coordinate = currentTrackingCoordinate (tracker, poseError);
        if (! coordinate.has_value())
            return;
        const auto canonicalLateral = *coordinate;
        if (! std::isfinite (canonicalLateral)
            || canonicalLateral < -1.0 || canonicalLateral > 1.0)
            return;
    }

    auto& prepared = headTrackedPreparedInstalls[(size_t) cellIndex];
    if (prepared == nullptr || ! prepared->isValid())
    {
        queueHeadTrackedAnchorPreparation (cellIndex);
        updateHeadTrackedRuntimeStatus (
            "Holding " + headTrackedCellName (audibleHeadTrackedCell)
            + "; preparing " + headTrackedCellName (cellIndex) + " filter.");
        return;
    }

    const auto& filters = headTrackedFilters[(size_t) cellIndex];
    if (filters == nullptr)
    {
        updateHeadTrackedRuntimeStatus ("Prepared filter unavailable; holding the current FIR.");
        return;
    }
    const auto startBypassed = audioEngine.isXtcBypassed();

    auto transitionId = std::uint64_t {};
    const auto installResult = initialCentreInstall
        ? (audioEngine.installPreparedStaticFilters (prepared, startBypassed)
               ? AudioEngine::ActiveStaticFilterInstallResult::installed
               : AudioEngine::ActiveStaticFilterInstallResult::geometryChanged)
        : audioEngine.installPreparedStaticFiltersWithActiveCrossfade (
              prepared, startBypassed, transitionId);
    if (installResult != AudioEngine::ActiveStaticFilterInstallResult::installed)
    {
        if (installResult == AudioEngine::ActiveStaticFilterInstallResult::transitionBusy)
        {
            updateHeadTrackedRuntimeStatus (
                "Holding " + headTrackedCellName (audibleHeadTrackedCell)
                + "; finishing the current FIR transition before "
                + headTrackedCellName (cellIndex) + ".");
            return;
        }

        if (installResult
            == AudioEngine::ActiveStaticFilterInstallResult::cleanBypassRequired)
        {
            deferHeadTrackedInstallUntilCleanBypass (
                cellIndex, HeadTrackedCleanBypassReason::engineRequested);
            return;
        }

        if (installResult == AudioEngine::ActiveStaticFilterInstallResult::latencyMismatch)
        {
            deferHeadTrackedInstallUntilCleanBypass (
                cellIndex, HeadTrackedCleanBypassReason::latencyChange);
            return;
        }

        prepared.reset();
        queueHeadTrackedAnchorPreparation (cellIndex);
        updateHeadTrackedRuntimeStatus (
            "Holding " + headTrackedCellName (audibleHeadTrackedCell)
            + "; audio geometry changed, re-preparing "
            + headTrackedCellName (cellIndex) + ".");
        return;
    }

    prepared.reset();
    const auto completedCleanBypassInstall =
        cellIndex == pendingCleanBypassHeadTrackedCell;
    if (completedCleanBypassInstall)
    {
        pendingCleanBypassHeadTrackedCell = -1;
        pendingHeadTrackedCleanBypassReason =
            HeadTrackedCleanBypassReason::none;
        headTrackedBankStale = false;
    }

    if (transitionId != 0)
    {
        pendingHeadTrackedCell = cellIndex;
        pendingHeadTrackedOriginCell = audibleHeadTrackedCell;
        pendingHeadTrackedBankGeneration = activeHeadTrackedBankGeneration;
        pendingHeadTrackedInputRevision = designInputRevision;
        pendingHeadTrackedTransitionId = transitionId;
        updateHeadTrackedRuntimeStatus (
            "Holding " + headTrackedCellName (audibleHeadTrackedCell)
            + "; warmed old-to-new transition to "
            + headTrackedCellName (cellIndex) + " is in progress.");
        return;
    }

    audibleHeadTrackedCell = cellIndex;
    audibleHeadTrackedBankGeneration = activeHeadTrackedBankGeneration;
    activeHeadTrackedMeasurement =
        headTrackedMeasurements[(size_t) cellIndex];
    activeDesignInputKind = isSharedTrackingModeSelected()
        ? DesignInputKind::sharedTracking : DesignInputKind::headTrackedBundle;
    activeDesignInputSummary =
        isSharedTrackingModeSelected()
            ? "Synthetic shared HRTF geometry; five position-dependent transfer functions."
            : "Measured lateral bundle; five-position plant bank.";
    activeDesign = headTrackedDesigns[(size_t) cellIndex];
    activeStaticFilters = filters;
    if (roomCorrectionSourceUpdatedSinceChange) roomCorrectionPlantNeedsXtcUpdate = false;
    audioEngine.setSpeakerOutputSuppressed (false);
    startupAutoGeneratePending = false;
    startupBypassRestorePending = false;
    refreshBypassButton();
    queueHeadTrackedAnchorPreparation (cellIndex);
    updateHeadTrackedRuntimeStatus (
        "Active filter " + headTrackedCellName (cellIndex)
        + (startBypassed ? " (XTC bypassed)." : "; warmed old-to-new FIR transition requested."));
    if (completedCleanBypassInstall)
        updateStatus ("The prepared Head Tracking FIR was installed after clean bypass. Disable XTC bypass when ready to audition it.");
    notifyAnalysisStateChanged();
}

void MainComponent::updatePendingHeadTrackedTransition()
{
    if (! juce::isPositiveAndBelow (pendingHeadTrackedCell,
                                    (int) headTrackedBankSize)
        || pendingHeadTrackedTransitionId == 0)
        return;

    const auto transitionState = audioEngine.getStaticFilterTransitionState (
        pendingHeadTrackedTransitionId);
    if (transitionState == AudioEngine::StaticFilterTransitionState::pending)
        return;

    const auto completedCell = pendingHeadTrackedCell;
    const auto completedBankGeneration =
        pendingHeadTrackedBankGeneration;
    pendingHeadTrackedCell = -1;
    pendingHeadTrackedOriginCell = -1;
    pendingHeadTrackedBankGeneration = 0;
    pendingHeadTrackedInputRevision = 0;
    pendingHeadTrackedTransitionId = 0;
    if (transitionState == AudioEngine::StaticFilterTransitionState::cancelled)
    {
        queueHeadTrackedAnchorPreparation (completedCell);
        updateHeadTrackedRuntimeStatus (
            "Holding " + headTrackedCellName (audibleHeadTrackedCell)
            + "; the requested FIR transition was cancelled.");
        return;
    }

    audibleHeadTrackedCell = completedCell;
    audibleHeadTrackedBankGeneration = completedBankGeneration;
    activeHeadTrackedMeasurement =
        headTrackedMeasurements[(size_t) completedCell];
    activeDesignInputKind = isSharedTrackingModeSelected()
        ? DesignInputKind::sharedTracking : DesignInputKind::headTrackedBundle;
    activeDesignInputSummary =
        isSharedTrackingModeSelected()
            ? "Synthetic shared HRTF geometry; five position-dependent transfer functions."
            : "Measured lateral bundle; five-position plant bank.";
    activeDesign = headTrackedDesigns[(size_t) completedCell];
    activeStaticFilters = headTrackedFilters[(size_t) completedCell];
    if (roomCorrectionSourceUpdatedSinceChange) roomCorrectionPlantNeedsXtcUpdate = false;
    audioEngine.setSpeakerOutputSuppressed (false);
    startupAutoGeneratePending = false;
    startupBypassRestorePending = false;
    refreshBypassButton();
    queueHeadTrackedAnchorPreparation (completedCell);
    updateHeadTrackedRuntimeStatus (
        "Active filter " + headTrackedCellName (completedCell)
        + "; old-to-new FIR transition complete.");
    notifyAnalysisStateChanged();
}

void MainComponent::reconcilePendingHeadTrackedTransition (
    int requiredCell,
    bool allowUnavailableTrackerForSafeRestore)
{
    if (! juce::isPositiveAndBelow (requiredCell,
                                    (int) headTrackedBankSize))
        return;

    desiredHeadTrackedCell = requiredCell;
    const auto originCell = pendingHeadTrackedOriginCell;
    const auto pendingContractIsCurrent =
        pendingHeadTrackedBankGeneration == activeHeadTrackedBankGeneration
        && pendingHeadTrackedInputRevision == designInputRevision
        && ! headTrackedBankStale;
    if (pendingHeadTrackedTransitionId != 0
        && (pendingHeadTrackedCell != requiredCell
            || ! pendingContractIsCurrent)
        && audioEngine.tryCancelPendingStaticFilterTransition (
            pendingHeadTrackedTransitionId))
    {
        const auto cancelledCell = pendingHeadTrackedCell;
        pendingHeadTrackedCell = -1;
        pendingHeadTrackedOriginCell = -1;
        pendingHeadTrackedBankGeneration = 0;
        pendingHeadTrackedInputRevision = 0;
        pendingHeadTrackedTransitionId = 0;
        queueHeadTrackedAnchorPreparation (cancelledCell);
    }

    updatePendingHeadTrackedTransition();
    if (pendingHeadTrackedTransitionId == 0
        && requiredCell != audibleHeadTrackedCell)
    {
        const auto restoringKnownOrigin = originCell >= 0
                                       && requiredCell == originCell;
        requestHeadTrackedAnchor (
            requiredCell,
            allowUnavailableTrackerForSafeRestore
                || restoringKnownOrigin);
    }
}

void MainComponent::configureHeadTrackedSelector()
{
    if (! isSharedTrackingModeSelected() && headTrackedBundle == nullptr && !savedTrackingMetadata.has_value())
    {
        headTrackedSelector.reset();
        return;
    }

    head_tracking::YawCellSelectorConfig config;
    config.minimumCentreDegrees = -1.0;
    config.maximumCentreDegrees = 1.0;
    config.stepDegrees = headTrackedCanonicalStep;
    config.hysteresisDegrees = 0.06;
    // A changed cell must still be observed twice: the first fresh sample
    // starts the selector''s pending state and the next distinct pose confirms
    // it. Avoid adding a fixed 100 ms latency on top of tracker and FIR warmup.
    config.dwellSeconds = 0.0;
    config.minimumSwitchIntervalSeconds = 0.0;
    config.wrapInput = false;
    headTrackedSelector.setConfig (config);
    desiredHeadTrackedCell = headTrackedCentreCell;
    lastHeadTrackingReferenceGeneration = 0;
    lastHeadTrackedPoseSequence = 0;
    headTrackedSelectorNeedsPrime = true;
}

void MainComponent::updateHeadTrackedRuntimeStatus (juce::String status)
{
    if (status == headTrackedRuntimeStatus)
        return;
    headTrackedRuntimeStatus = std::move (status);

}

bool MainComponent::bindScenePhysicalTracking(const std::shared_ptr<spatial::SpatialGraph>& graph)
{
    auto& state=scenePhysicalTracking;
    if(state.graph.lock()==graph&&state.bankGeneration==activeHeadTrackedBankGeneration&&state.inputRevision==designInputRevision)
        return state.seedCell>=0;
    const bool sameGraph=state.graph.lock()==graph;const auto heldRotation=state.rotation;
    state={};state.graph=graph;state.bankGeneration=activeHeadTrackedBankGeneration;state.inputRevision=designInputRevision;
    if(sameGraph)state.rotation=heldRotation;
    state.selector.setConfig(headTrackedSelector.getConfig());
    state.seedCell=findScenePhysicalSeed(graph->design());state.requestedCell=state.seedCell;
    return state.seedCell>=0;
}
int MainComponent::findScenePhysicalSeed(const spatial::SpatialGraphDesign& design) const
{
    const auto& seed=design.physicalXtc;
    if(!seed||seed->monoProfile||activeHeadTrackedBankGeneration<=0)return -1;
    // Pointer identity is usual for a freshly compiled graph. Exact archives
    // require a one-time trimmed coefficient hash, never a hash on every tick.
    for(size_t cell=0;cell<headTrackedBankSize;++cell)
        if(!headTrackedSceneCoefficients[cell]||headTrackedSceneCoefficients[cell]->monoProfile
            ||!headTrackedFilters[cell]||headTrackedFilters[cell]->sampleRate!=48000)
            return -1;
    for(size_t cell=0;cell<headTrackedBankSize;++cell)
        if(headTrackedSceneCoefficients[cell]==seed)return (int)cell;
    if(design.physicalXtcHash.isNotEmpty())
        for(size_t cell=0;cell<headTrackedBankSize;++cell)
        {
            const auto& bank=*headTrackedSceneCoefficients[cell];juce::MemoryOutputStream hash;
            for(const auto& path:bank.taps)for(float value:path)hash.writeFloat(value*bank.trim);
            if(juce::SHA256(hash.getData(),hash.getDataSize()).toHexString()==design.physicalXtcHash)return (int)cell;
        }
    return -1;
}
int MainComponent::selectScenePhysicalCell(const head_tracking::HeadTrackingRuntimeSnapshot& tracker,juce::String& detail)
{
    auto& state=scenePhysicalTracking;
    const auto hold=[&](const juce::String& why){state.needsPrime=true;detail=why;return state.requestedCell;};
    if(tracker.state==head_tracking::HeadTrackingRuntimeState::disabled||!tracker.config.enabled)
    {
        state.selector.reset();state.referenceGeneration=tracker.referenceGeneration;state.needsPrime=true;
        detail="Tracking off; returning the Scene C bank to centre.";return headTrackedCentreCell;
    }
    if(!tracker.hasReferencePose)return hold("C held; face forward and Recenter.");
    if(state.referenceGeneration!=tracker.referenceGeneration)
    {state.referenceGeneration=tracker.referenceGeneration;state.needsPrime=true;}
    if(tracker.state!=head_tracking::HeadTrackingRuntimeState::tracking||!tracker.freshness.isUsable()
        ||!tracker.source.latestPose||tracker.source.latestPose->sequence==0)
        return hold("C held; tracking pose is missing, stale or unsequenced.");
    juce::String error;const auto coordinate=currentTrackingCoordinate(tracker,error);
    if(!coordinate||!std::isfinite(*coordinate))return hold("C held; "+error);
    const auto now=juce::Time::getMillisecondCounterHiRes()*.001;
    if(state.needsPrime)
    {
        state.selector.reset();
        juce::ignoreUnused(state.selector.update(-1.+state.requestedCell*headTrackedCanonicalStep,now));
        state.needsPrime=false;
    }
    const auto selection=state.selector.update(*coordinate,now,tracker.source.latestPose->sequence);
    if(selection.status==head_tracking::YawCellStatus::outOfCoverage
        ||selection.status==head_tracking::YawCellStatus::invalidInput
        ||selection.status==head_tracking::YawCellStatus::invalidConfiguration)
        return hold("C held; pose is outside the calibrated bank coverage or selector rejected it.");
    detail="Scene C target "+headTrackedCellName(selection.hasCell?(int)selection.cellIndex:state.requestedCell)
        +(isSharedTrackingModeSelected()&&sharedTrackingSettings.motionAxis==1?" | normalized yaw ":" | normalized lateral ")+juce::String(*coordinate,2);
    return selection.hasCell?(int)selection.cellIndex:state.requestedCell;
}
void MainComponent::updateScenePhysicalTracking(const std::shared_ptr<spatial::SpatialGraph>& graph,
    const head_tracking::HeadTrackingRuntimeSnapshot& tracker)
{
    const bool bound=bindScenePhysicalTracking(graph);
    auto& state=scenePhysicalTracking;
    const auto rotation=head_tracking::sceneListenerRotation(tracker,sharedTrackingSettings.yawDirectionSign);
    if(rotation)state.rotation=*rotation;
    std::shared_ptr<const spatial::RmsFirBank> coefficients;int target=state.requestedCell;juce::String detail;
    const bool bankUsable=bound&&isHeadTrackingModeSelected()&&!headTrackedBankStale
        &&!startupAutoGeneratePending&&!startupBypassRestorePending&&!audioEngine.isXtcBypassed();
    if(bankUsable)
    {
        target=selectScenePhysicalCell(tracker,detail);
        if(juce::isPositiveAndBelow(target,(int)headTrackedBankSize))coefficients=headTrackedSceneCoefficients[(size_t)target];
    }
    else
    {state.needsPrime=true;detail=bound?"Physical C is held; bank tracking is off, stale, bypassed or preparing.":"Physical C is held; this Scene seed does not match the current five-cell bank.";}
    // null C holds the last physical filter, while valid rotations continue.
    // The engine admits this pair only while the same graph remains installed.
    if(audioEngine.enqueueScenePhysicalListener(graph,state.rotation,coefficients)&&coefficients)state.requestedCell=target;
    updateHeadTrackedRuntimeStatus(detail+" World-locked field rotation is independent of C availability.");
}

void MainComponent::updateHeadTrackedRuntime()
{
    if (audioEngine.isSystemPresetTransactionActive()) return;
    // The old graph may still be audible while the candidate fills its
    // convolution history. Advance both from the same tracker snapshot.
    const auto graph=audioEngine.getSpatialGraph();
    const auto audible=audioEngine.getAcceptedSpatialState().graph;
    const bool currentMeasured=graph&&graph->design().measuredYaw;
    const bool previousMeasured=audible&&audible!=graph&&audible->design().measuredYaw;
    if(currentMeasured||previousMeasured)
    {
        const auto tracker=headTrackingService.snapshot();
        const auto send=[&](double degrees)
        {
            if(currentMeasured)graph->enqueueMeasuredYaw(degrees,tracker.config.enabled);
            if(previousMeasured)audible->enqueueMeasuredYaw(degrees,tracker.config.enabled);
        };
        if(!tracker.config.enabled)send(0.);
        else if(const auto rotation=head_tracking::sceneListenerRotation(tracker,sharedTrackingSettings.yawDirectionSign))
        {
            const auto front=rotation->apply({1,0,0});
            if(std::hypot(front[0],front[1])>1.e-6)
                send(juce::radiansToDegrees(std::atan2(front[1],front[0])));
        }
        if(currentMeasured)return; // Hold the last valid cell when tracking is stale.
    }
    if(graph&&graph->design().sceneGraph)
    {
        if(graph->design().trackedStereo)
        {
            const auto tracker=headTrackingService.snapshot();
            auto geometry=sharedTrackingSettings;
            // Camera scale uses the listener's explicit width/offset controls.
            // A BRIR donor's acoustic size must not overwrite those settings.
            if(const auto pose=head_tracking::sceneListenerPose(tracker,geometry))
            {audioEngine.enqueueSceneListenerPose(*pose);updateHeadTrackedRuntimeStatus("Pose-adaptive Stereo XTC: rotation + estimated head-centre translation; current H and current C are published together.");}
            else updateHeadTrackedRuntimeStatus("Pose-adaptive Stereo XTC holds the last valid filters: fresh pose, Recenter, webcam estimated-width scale and stable negative-depth PnP are required; range +/-15 cm.");
            return;
        }
        if(graph->design().trackedField)
        {
            const auto tracker=headTrackingService.snapshot();
            if(graph->design().physicalXtc)updateScenePhysicalTracking(graph,tracker);
            else if(const auto rotation=head_tracking::sceneListenerRotation(tracker,sharedTrackingSettings.yawDirectionSign))audioEngine.enqueueSceneListener(*rotation);
            return;
        }
        if(isHeadTrackingModeSelected())updateHeadTrackedRuntimeStatus("Unified Renderer holds its compiled XTC position. Live XTC bank switching is not connected to the compiled Scene plan; use static XTC for this renderer.");
        return;
    }
    if (! isHeadTrackingModeSelected())
    {

        return;
    }

    if (! isSharedTrackingModeSelected() && headTrackedBundle == nullptr && !savedTrackingMetadata.has_value())
    {
        updateHeadTrackedRuntimeStatus ("Load a measured lateral BRIR bundle to enable audible tracking.");
        return;
    }

    if (activeHeadTrackedBankGeneration <= 0)
    {
        updateHeadTrackedRuntimeStatus (
            "The five-position lateral bank is not ready; the current audio state is held.");
        return;
    }

    if (startupAutoGeneratePending || startupBypassRestorePending)
    {
        // A mode/source contract replacement owns output suppression until its
        // freshly generated centre filter is installed. Never let an older
        // bank's deferred retry clear that suppression in the meantime.
        updateHeadTrackedRuntimeStatus (
            "Generating the replacement Head Tracking bank; audio remains protected until Centre is ready.");
        return;
    }

    if (juce::isPositiveAndBelow (
            pendingCleanBypassHeadTrackedCell,
            (int) headTrackedBankSize))
    {
        if (! audioEngine.isXtcBypassed())
        {
            updateHeadTrackedRuntimeStatus ("Holding the previous FIR; enable XTC bypass to install the prepared Head Tracking FIR.");
            return;
        }
        if (! audioEngine.isStaticXtcBypassSettled())
        {
            updateHeadTrackedRuntimeStatus (
                "Waiting for the active FIR to finish fading into clean bypass.");
            return;
        }

        // Once direct bypass is actually audible, changing convolution latency
        // cannot create a delayed-path
        // discontinuity. The active-crossfade API intentionally falls back to
        // its staged bypassed install in this state.
        headTrackedBankStale = false;
        requestHeadTrackedAnchor (
            pendingCleanBypassHeadTrackedCell, true);
        return;
    }

    if (headTrackedBankStale)
    {
        if (juce::isPositiveAndBelow (
                audibleHeadTrackedCell, (int) headTrackedBankSize))
            reconcilePendingHeadTrackedTransition (
                audibleHeadTrackedCell, true);
        updateHeadTrackedRuntimeStatus (
            "The five-position lateral bank is not ready; the current audio state is held.");
        return;
    }

    if (audibleHeadTrackedBankGeneration
            != activeHeadTrackedBankGeneration)
    {
        // Cross-bank completion must be observed before the generation gate.
        // Same-bank pose transitions are deliberately reconciled only after
        // the latest tracker state below has selected a truthful hold/target.
        updatePendingHeadTrackedTransition();
        if (pendingHeadTrackedTransitionId == 0)
            requestHeadTrackedAnchor (headTrackedCentreCell, true);
        updateHeadTrackedRuntimeStatus (
            "Holding the previous bank while the regenerated centre filter is prepared or transitioned.");
        return;
    }

    const auto tracker = headTrackingService.snapshot();
    if (tracker.state == head_tracking::HeadTrackingRuntimeState::disabled)
    {
        headTrackedSelector.reset();
        lastHeadTrackingReferenceGeneration = tracker.referenceGeneration;
        lastHeadTrackedPoseSequence = 0;
        desiredHeadTrackedCell = headTrackedCentreCell;
        headTrackedSelectorNeedsPrime = true;
        reconcilePendingHeadTrackedTransition (
            headTrackedCentreCell, true);
        updateHeadTrackedRuntimeStatus (
            audibleHeadTrackedCell == headTrackedCentreCell
                ? juce::String ("Head tracking is disabled; centre (C) filter is active.")
                : juce::String ("Head tracking is disabled; returning to centre (C) through the normal FIR transition."));
        return;
    }
    if (! tracker.hasReferencePose)
    {
        if (lastHeadTrackingReferenceGeneration != tracker.referenceGeneration)
            headTrackedSelector.reset();
        lastHeadTrackingReferenceGeneration = tracker.referenceGeneration;
        lastHeadTrackedPoseSequence = 0;
        desiredHeadTrackedCell = audibleHeadTrackedCell;
        headTrackedSelectorNeedsPrime = true;
        reconcilePendingHeadTrackedTransition (
            desiredHeadTrackedCell, true);
        updateHeadTrackedRuntimeStatus (
            "Holding " + headTrackedCellName (desiredHeadTrackedCell)
            + "; sit at centre, face forward, and press Recenter.");
        return;
    }
    if (lastHeadTrackingReferenceGeneration != tracker.referenceGeneration)
    {
        headTrackedSelector.reset();
        lastHeadTrackingReferenceGeneration = tracker.referenceGeneration;
        lastHeadTrackedPoseSequence = 0;
        desiredHeadTrackedCell = audibleHeadTrackedCell;
        headTrackedSelectorNeedsPrime = true;
    }
    if (tracker.state != head_tracking::HeadTrackingRuntimeState::tracking
        || ! tracker.freshness.isUsable())
    {
        // A pending confirmation must never survive a missing/stale interval.
        desiredHeadTrackedCell = audibleHeadTrackedCell;
        headTrackedSelectorNeedsPrime = true;
        reconcilePendingHeadTrackedTransition (
            desiredHeadTrackedCell, true);
        updateHeadTrackedRuntimeStatus (
            "Holding " + headTrackedCellName (desiredHeadTrackedCell)
            + "; pose is missing or stale.");
        return;
    }

    juce::String poseError;
    const auto coordinate = currentTrackingCoordinate (tracker, poseError);
    if (! coordinate.has_value())
    {
        desiredHeadTrackedCell = audibleHeadTrackedCell;
        headTrackedSelectorNeedsPrime = true;
        reconcilePendingHeadTrackedTransition (desiredHeadTrackedCell, true);
        updateHeadTrackedRuntimeStatus ("Holding " + headTrackedCellName (desiredHeadTrackedCell)
                                        + "; " + poseError);
        return;
    }
    const auto canonicalLateral = *coordinate;
    const auto nowSeconds = juce::Time::getMillisecondCounterHiRes() * 0.001;
    if (headTrackedSelectorNeedsPrime)
    {
        headTrackedSelector.reset();
        const auto audibleCell = juce::jlimit (
            headTrackedLeftCell, headTrackedRightCell, audibleHeadTrackedCell);
        const auto audibleLateral = -1.0
                                   + (double) audibleCell * headTrackedCanonicalStep;
        juce::ignoreUnused (headTrackedSelector.update (audibleLateral, nowSeconds));
        headTrackedSelectorNeedsPrime = false;
    }

    const auto currentPoseSequence = tracker.source.latestPose.has_value()
        ? tracker.source.latestPose->sequence : 0;
    if (currentPoseSequence == 0)
    {
        reconcilePendingHeadTrackedTransition (
            audibleHeadTrackedCell, true);
        return;
    }
    const auto selection = headTrackedSelector.update (
        canonicalLateral, nowSeconds, currentPoseSequence);
    if (selection.status == head_tracking::YawCellStatus::invalidInput
        || selection.status == head_tracking::YawCellStatus::invalidConfiguration)
    {
        desiredHeadTrackedCell = audibleHeadTrackedCell;
        headTrackedSelectorNeedsPrime = true;
        reconcilePendingHeadTrackedTransition (
            desiredHeadTrackedCell, true);
        updateHeadTrackedRuntimeStatus (
            "Holding " + headTrackedCellName (desiredHeadTrackedCell)
            + "; lateral selector rejected the pose sequence or configuration.");
        return;
    }
    lastHeadTrackedPoseSequence = currentPoseSequence;
    if (selection.status == head_tracking::YawCellStatus::outOfCoverage)
    {
        desiredHeadTrackedCell = audibleHeadTrackedCell;
        // A confirmed selector target may still be warming and then cancelled
        // below. Resume from the genuinely audible cell, not that stale target.
        headTrackedSelectorNeedsPrime = true;
        reconcilePendingHeadTrackedTransition (
            desiredHeadTrackedCell, true);
        updateHeadTrackedRuntimeStatus (
            "Holding " + headTrackedCellName (desiredHeadTrackedCell)
            + "; lateral position " + juce::String (canonicalLateral, 2)
            + " is outside the configured tracking range.");
        return;
    }
    if (! selection.hasCell
        || ! juce::isPositiveAndBelow ((int) selection.cellIndex,
                                       (int) headTrackedBankSize))
    {
        desiredHeadTrackedCell = audibleHeadTrackedCell;
        reconcilePendingHeadTrackedTransition (
            desiredHeadTrackedCell, true);
        updateHeadTrackedRuntimeStatus (
            "Holding " + headTrackedCellName (desiredHeadTrackedCell)
            + "; waiting for a confirmed lateral anchor.");
        return;
    }

    desiredHeadTrackedCell = (int) selection.cellIndex;
    reconcilePendingHeadTrackedTransition (
        desiredHeadTrackedCell, false);

    const auto pending =
        desiredHeadTrackedCell != audibleHeadTrackedCell
        || audibleHeadTrackedBankGeneration
               != activeHeadTrackedBankGeneration;
    updateHeadTrackedRuntimeStatus (
        juce::String (pending ? "Target " : "Active ")
        + headTrackedCellName (pending ? desiredHeadTrackedCell
                                       : audibleHeadTrackedCell)
        + (isSharedTrackingModeSelected() && sharedTrackingSettings.motionAxis == 1
              ? " | normalized yaw " : " | normalized lateral ") + juce::String (canonicalLateral, 2)
        + (pending ? " | holding current filter until preparation/transition." : ""));
}

void MainComponent::clearActiveDesign()
{
    cacheLoadCoordinator.supersedeAll();
    // A completed worker may still have a message-thread result pending.
    // Invalidating it keeps Clear XTC authoritative without blocking here.
    invalidateInFlightDesignJob();
    autoDesignRefreshPending = false;
    pendingStaticDesignInstall.reset();
    activePersonalizedMeasurement.reset();
    activeDesign.reset();
    activeStaticFilters.reset();
    activeHeadTrackedMeasurement.reset();
    activeDesignInputKind = DesignInputKind::none;
    activeDesignInputSummary.clear();
    clearHeadTrackedDesignBank();
    audioEngine.clearFilters();
    audioEngine.setSpeakerOutputSuppressed (false);
    startupAutoGeneratePending = false;
    startupBypassRestorePending = false;
    updateStatus ("Speaker XTC cleared. Speaker playback uses the bypass path; output routing and correction remain active.");
    notifyAnalysisStateChanged();
}

void MainComponent::clearHeadTrackedDesignBank()
{
    activeHeadTrackedBankGeneration = 0;
    audibleHeadTrackedBankGeneration = 0;
    audibleHeadTrackedCell = -1;
    desiredHeadTrackedCell = headTrackedCentreCell;
    pendingHeadTrackedCell = -1;
    pendingHeadTrackedOriginCell = -1;
    pendingHeadTrackedBankGeneration = 0;
    pendingHeadTrackedInputRevision = 0;
    pendingHeadTrackedTransitionId = 0;
    pendingCleanBypassHeadTrackedCell = -1;
    pendingHeadTrackedCleanBypassReason =
        HeadTrackedCleanBypassReason::none;
    headTrackedMeasurements = {};
    headTrackedDesigns = {};
    headTrackedFilters = {};
    headTrackedPreparedInstalls = {};
    headTrackedRmsReference.reset();
    headTrackedSceneCoefficients={};scenePhysicalTracking={};
    headTrackedPrepareGenerationInFlight = {};
    headTrackedSelector.reset();
    headTrackedBankStale = true;
    lastHeadTrackingReferenceGeneration = 0;
    lastHeadTrackedPoseSequence = 0;
    headTrackedSelectorNeedsPrime = true;
    headTrackedRuntimeStatus.clear();
    headTrackedRuntimeStatus = "The five-position tracking filter bank is not generated.";
}

void MainComponent::setMeasurement (std::shared_ptr<BrirData> nextMeasurement,
                                    juce::String statusMessage,
                                    bool cacheMeasurement,
                                    bool autoGenerateDesign)
{
    const auto previousInputKind = getCurrentDesignInputKind();
    measurement = std::move (nextMeasurement);
    restoredSystemPresetArtifacts = false;
    lastHeadModelItdAttempt.clear();
    const auto affectsCurrentDesign = xtc_mode::sourceUpdateAffectsCurrentDesign (
                                          previousInputKind,
                                          DesignInputKind::personalized)
        || xtc_mode::sourceUpdateAffectsCurrentDesign (
               getCurrentDesignInputKind(), DesignInputKind::personalized);
    if (affectsCurrentDesign)
    {
        roomCorrectionSourceUpdatedSinceChange = true;
        ++designInputRevision;
        invalidateInFlightDesignJob();
    }
    updateMeasurementText();
    if (cacheMeasurement)
        cacheCurrentMeasurementIfAvailable();
    if (statusMessage.isNotEmpty())
        updateStatus (statusMessage);
    if (affectsCurrentDesign)
        notifyAnalysisStateChanged();

    if (measurement != nullptr && autoGenerateDesign && affectsCurrentDesign)
    {
        // Replacing the measured plant is a protected contract change, not a
        // same-input parameter tweak. Discard UI ownership of any old FIR
        // transition so requestDesign cannot wait on a callback transition
        // that output suppression deliberately pauses.
        discardPendingStaticDesignInstallForProtectedReplacement();
        autoDesignRefreshPending = false;
        startupAutoGeneratePending = true;
        audioEngine.setSpeakerOutputSuppressed (true);
        requestDesign();
    }
    else if (! autoGenerateDesign && affectsCurrentDesign)
    {
        autoDesignRefreshPending = false;
    }
}

void MainComponent::setHeadTrackedBundle (
    std::shared_ptr<HeadTrackedBrirBundle> nextBundle,
    juce::String statusMessage,
    bool autoGenerateDesign)
{
    const auto previousInputKind = getCurrentDesignInputKind();
    headTrackedBundle = std::move (nextBundle);
    restoredSystemPresetArtifacts = false;
    savedTrackingMetadata.reset();
    lastHeadModelItdAttempt.clear();
    const auto affectsCurrentDesign = xtc_mode::sourceUpdateAffectsCurrentDesign (
                                          previousInputKind,
                                          DesignInputKind::headTrackedBundle)
        || xtc_mode::sourceUpdateAffectsCurrentDesign (
               getCurrentDesignInputKind(), DesignInputKind::headTrackedBundle);
    if (affectsCurrentDesign)
    {
        roomCorrectionSourceUpdatedSinceChange = true;
        ++designInputRevision;
        invalidateInFlightDesignJob();
    }
    if (affectsCurrentDesign)
        clearHeadTrackedDesignBank();
    updateMeasurementText();
    if (! isSharedTrackingModeSelected() && isHeadTrackingModeSelected() && statusMessage.isNotEmpty())
        updateStatus (statusMessage);
    if (affectsCurrentDesign)
        notifyAnalysisStateChanged();

    if (headTrackedBundle != nullptr && autoGenerateDesign
        && affectsCurrentDesign)
    {
        discardPendingStaticDesignInstallForProtectedReplacement();
        autoDesignRefreshPending = false;
        startupAutoGeneratePending = true;
        audioEngine.setSpeakerOutputSuppressed (true);
        requestDesign();
    }
    else if (! autoGenerateDesign && affectsCurrentDesign)
    {
        autoDesignRefreshPending = false;
    }
}

void MainComponent::updateHeadModelItdReport()
{
    juce::String itdText = "Head-model ITD correction is off. The original measurement is preserved.";
    if (headModelItdToggle.getToggleState())
    {
        itdText = "Geometry + 5128 timing reference. Confirm ear spacing and speaker geometry in ITD model setup. Results appear after Generate XTC.";
        if (lastHeadModelItdAttempt.isNotEmpty())
            itdText = "Last ITD calculation: " + lastHeadModelItdAttempt;
    }
    if (headModelItdReportEditor.getText() != itdText)
        ui::setStyledEditorText (headModelItdReportEditor, itdText, juce::FontOptions (16.0f));
    itdSummaryLabel.setText (!headModelItdToggle.getToggleState() ? juce::String::fromUTF8("끔") : lastHeadModelItdAttempt.isEmpty()
        ? juce::String::fromUTF8("생성 대기") : juce::StringArray::fromLines (lastHeadModelItdAttempt).joinIntoString ("\n", 0, 2), juce::dontSendNotification);
    itdSummaryLabel.setTooltip (itdText);
}

void MainComponent::updateMeasurementText()
{
    updateMeasurementReport();
    const auto report = measurementSummaryEditor.getText();
    auto lines = juce::StringArray::fromLines (report);
    // Keep source identity immediately visible; the complete unchanged report is
    // available from Details, including warnings and measured-channel metadata.
    const bool sourceMissing = !usesSharedSource() && (isHeadTrackingModeSelected()
        ? headTrackedBundle == nullptr && !savedTrackingMetadata : measurement == nullptr);
    sourceSummaryLabel.setText (sourceMissing
        ? (isHeadTrackingModeSelected() ? juce::String::fromUTF8("측면 BRIR 묶음이 없습니다. 측정 자료를 가져오세요.")
                                       : juce::String::fromUTF8("불러온 BRIR이 없습니다. BRIR WAV를 가져오세요."))
        : lines.joinIntoString ("\n", 0, 2), juce::dontSendNotification);
    sourceSummaryLabel.setTooltip (report);
}

void MainComponent::updateMeasurementReport()
{
    updateHeadModelItdReport();

    if (isSharedTrackingModeSelected())
    {
        auto summary = shared_dummy_head::describeSharedTrackingSettings (sharedTrackingSettings);
        summary << "\nShared tracking: five precomputed positions on the selected axis."
                << "\nSet geometry, then enable a tracker in Preferences > Head Tracking Input and Recenter."
                << "\nLateral motion requires physical distance calibration; stale/out-of-range poses hold the current filter."
                << "\nWith tracking disabled, Centre uses the selected acoustic model at the reference position.";
        ui::setStyledEditorText (measurementSummaryEditor, summary, juce::FontOptions (16.0f));
        return;
    }

    if (isSharedDummyStaticModeSelected() && sharedTrackingSettings.acousticModel != 0)
    {
        auto summary = shared_dummy_head::describeSharedTrackingSettings (sharedTrackingSettings);
        summary << "\nShared-Static uses the same centre response and solver as Shared-Tracking."
                << "\nThe static filter stays at the listening centre and does not follow pose.";
        if (activeDesignInputSummary.isNotEmpty())
            summary << "\n\nLast generated source summary:\n" << activeDesignInputSummary;
        ui::setStyledEditorText (measurementSummaryEditor, summary, juce::FontOptions (16.0f));
        return;
    }
    if (isSharedDummyStaticModeSelected())
    {
        auto summary = juce::String ("Shared HRIR source: built-in dummy-head SOFA");
        summary << "\nBuilt-in SOFA content is validated when Shared Dummy Head XTC is generated.";
        summary << "\nSupported elevations: exact -30, 0, +30 deg";
        summary << "\nFrontal angles available: exact +/-5 .. +/-90 deg in 5 deg steps";
        summary << "\nDesign copy conditioning: "
                << describeConditioningMode (makeConditioningOptions (BrirConditioningMode::timeWindow,
                                                                      designFdwCyclesSlider.getValue(),
                                                                      designTimeWindowSlider.getValue()));
        summary << "\n" << shared_dummy_head::describeSharedDummyHeadSettings (sharedDummyHeadSettings);
        summary << "\nTransfer mapping: FLL/FRR use the chosen symmetrized direct HRTF, FLR/FRL use the chosen symmetrized cross HRTF.";
        summary << "\nThis is an intentional synthetic 4-channel transfer assembly, not a measured speaker BRIR reconstruction.";
        summary << "\nChanges auto-apply through Generate XTC like other settings.";
        if (activeDesignInputSummary.isNotEmpty())
            summary << "\n\nLast generated source summary:\n" << activeDesignInputSummary;
        if (measurement != nullptr)
            summary << "\nLoaded personalized BRIR remains preserved separately.";
        ui::setStyledEditorText (measurementSummaryEditor, summary, juce::FontOptions (16.0f));
        return;
    }

    if (isHeadTrackingModeSelected())
    {
        if (headTrackedBundle == nullptr && savedTrackingMetadata)
        {
            const auto text = juce::String ("Saved measured tracking filter bank\nFive exact FIR cells restored. Raw BRIR source is not loaded.\nTracker: ")
                 + savedTrackingMetadata->trackingSource + "\nLoad the measured BRIR bundle to redesign.";
            ui::setStyledEditorText (measurementSummaryEditor, text, juce::FontOptions (16.0f));
            return;
        }
        if (headTrackedBundle == nullptr)
        {
            ui::setStyledEditorText (
                measurementSummaryEditor,
                "No lateral BRIR bundle loaded.\nUse Spatial Processing > Measurements to capture 9 positions / 18 sweeps, or load a .sparcbrir file.\nPersonal-Tracking uses a measured bundle. Choose Personal-Static for a single BRIR or Shared-Static for the built-in dummy head.",
                juce::FontOptions (16.0f));
            return;
        }

        const auto spanDigits = headTrackedBundle->lateralCoordinateSpace
                                  == head_tracking::LateralCoordinateSpace::openTrackXCentimetres
                              ? 1 : 3;
        const auto spanUnit = headTrackedBundle->lateralCoordinateSpace
                                == head_tracking::LateralCoordinateSpace::openTrackXCentimetres
                            ? juce::String (" cm")
                            : juce::String (" normalized image widths");
        const auto productionCount = countHeadTrackedAnchors (
            *headTrackedBundle, HeadTrackedBrirAnchorRole::production);
        const auto validationCount = countHeadTrackedAnchors (
            *headTrackedBundle, HeadTrackedBrirAnchorRole::validation);
        auto summary = juce::String ("Measured Head Tracking BRIR bundle")
                     + "\nPositions: "
                     + juce::String ((int) headTrackedBundle->anchors.size())
                     + " total, " + juce::String (productionCount)
                     + " playback"
                     + (validationCount > 0
                            ? ", " + juce::String (validationCount)
                                  + " quality-check"
                            : juce::String())
                     + "\nC-to-edge source span: "
                     + juce::String (headTrackedBundle->rawLateralSpan, spanDigits)
                     + spanUnit
                     + "\nAudio: " + juce::String (headTrackedBundle->sampleRate, 0)
                     + " Hz, " + juce::String (headTrackedBundle->numSamples)
                     + " samples per FLL/FLR/FRL/FRR path"
                     + "\nMeasured R symmetry residual: "
                     + juce::String (headTrackedBundle->observedRightResidualNormalized * 100.0, 1)
                     + "% of the C-to-edge span"
                     + "\nRuntime: five measured playback positions when available; "
                       "legacy three-position bundles use aligned intermediate plants. "
                       "Nearest stable selection is retained; no acoustic mirroring or final-FIR interpolation."
                     + "\nDesign copy: Original stereo at every anchor";
        ui::setStyledEditorText (measurementSummaryEditor, summary,
                                 juce::FontOptions (16.0f));
        return;
    }

    if (measurement == nullptr)
    {
        ui::setStyledEditorText (measurementSummaryEditor,
                                 "No BRIR loaded.\nUse Spatial Processing > Measurements, or Load 4ch BRIR to import a saved file.\nExpected channel order: L->L ear, L->R ear, R->L ear, R->R ear.",
                                 juce::FontOptions (16.0f));
        return;
    }

    auto summary = measurement->describe();
    const auto sanity = analyseLoadedMeasurementSanity (*measurement);
    summary << "\n" << sanity.oneLineSummary();
    summary << "\nDesign copy: Original stereo";
    const auto research = generation::isResearchXtc(generatorControls.getSettings().kind);
    summary << "\nHead-model ITD correction: " << (research ? "Off (research XTC)" : headModelItdToggle.getToggleState() ? "On" : "Off");
    summary << "\nDesign copy conditioning: "
            << describeConditioningMode (makeConditioningOptions (research ? BrirConditioningMode::original : BrirConditioningMode::timeWindow,
                                                                  designFdwCyclesSlider.getValue(),
                                                                  designTimeWindowSlider.getValue()));
    ui::setStyledEditorText (measurementSummaryEditor, summary, juce::FontOptions (16.0f));
}

void MainComponent::updateStatus (const juce::String& status)
{
    baseStatusText = status;
    refreshDisplayedStatusText();
    refreshParentLayout();
}

void MainComponent::refreshDisplayedStatusText()
{
    juce::String statusText;
    if (activeStaticFilters != nullptr && activeStaticFilters->isValid())
    {
        const auto& filter = *activeStaticFilters;
        statusText << "Installed: " << generation::name(filter.effectiveGenerator)
                   << " | " << filter.filterLength << " taps | Delay "
                   << juce::String(1000.0 * filter.designDelaySamples / filter.sampleRate, 2) << " ms.";
        if (filter.generatorSettings.kind != filter.effectiveGenerator)
            statusText << "\nFDRP Improved did not meet convergence or quality limits; Original is retained.";
        if (generation::isFdrp(filter.effectiveGenerator) && filter.publicStaticSpeakerEnvelopeCeilingLinear > 0.0)
            statusText << " Gamma: " << juce::String(20.0 * std::log10(filter.publicStaticSpeakerEnvelopeCeilingLinear), 2) << " dB.";
        statusText << "\n";
    }
    statusText << baseStatusText;
    if (roomCorrectionPlantNeedsXtcUpdate && (isPersonalizedStaticModeSelected() || (isHeadTrackingModeSelected() && !isSharedTrackingModeSelected())))
        statusText << "\nRoom Correction changed the measured speaker response. Update the measured BRIR and XTC when ready; the saved filters remain active.";


    if (statusEditor.getText() != statusText)
        ui::setStyledEditorText (statusEditor, statusText, juce::FontOptions (16.0f));
    const auto concise = baseStatusText.isNotEmpty() ? baseStatusText : statusText;
    generationSummaryLabel.setText (concise.isEmpty() ? juce::String::fromUTF8("소스와 생성 설정을 확인하면 XTC 준비 상태를 표시합니다.")
        : juce::StringArray::fromLines (concise).joinIntoString ("\n", 0, 2), juce::dontSendNotification);
    generationSummaryLabel.setTooltip (statusText);
}

void MainComponent::notifyAnalysisStateChanged()
{
    automaticDelayValue.setText (activeStaticFilters != nullptr
        ? juce::String::fromUTF8("설계 지연: ") + juce::String (activeStaticFilters->designDelaySamples) + " samples ("
            + juce::String (1000.0 * activeStaticFilters->designDelaySamples / activeStaticFilters->sampleRate, 2) + " ms)"
        : juce::String::fromUTF8("자동 · 생성 후 표시"), juce::dontSendNotification);
    updateHeadModelItdReport();
    if (analysisStateChangedCallback != nullptr)
        analysisStateChangedCallback();
}

void MainComponent::refreshBypassButton()
{
    const auto graph=audioEngine.getSpatialGraph();
    bypassXtcFilterButton.setVisible(!(graph&&graph->design().sceneGraph));
    const auto bypassed = audioEngine.isXtcBypassed();
    bypassXtcFilterButton.setButtonText (bypassed ? juce::String::fromUTF8("XTC 우회 중") : juce::String::fromUTF8("XTC 우회"));
    bypassXtcFilterButton.setToggleState (bypassed, juce::dontSendNotification);
    bypassXtcFilterButton.setEnabled (true);
    refreshDisplayedStatusText();
}

void MainComponent::refreshDelayRange()
{
    const auto filterLength = filterLengthBox.getSelectedId() > 0 ? filterLengthBox.getSelectedId() : 4096;
    const auto maximumDelaySamples = juce::jmax (0, filterLength / 2);
    designDelaySlider.setRange (0.0, (double) maximumDelaySamples, 1.0);
    if (designDelaySlider.getValue() > (double) maximumDelaySamples)
        designDelaySlider.setValue ((double) maximumDelaySamples, juce::dontSendNotification);
}

void MainComponent::rebuildModeOptions()
{
    const auto selectedModeId = modeBox.getSelectedId();
    modeBox.clear (juce::dontSendNotification);
    modeBox.addItem ("Personal-Static", staticModeId);
    modeBox.addItem ("Shared-Static", sharedDummyStaticModeId);
    modeBox.addItem ("Shared-Tracking", sharedTrackedModeId);
    modeBox.addItem ("Personal-Tracking",
                     headTrackedModeId);
    if (modeBox.indexOfItemId (selectedModeId) >= 0)
        modeBox.setSelectedId (selectedModeId, juce::dontSendNotification);
}

void MainComponent::refreshPresetOptions()
{
    presetBox.clear (juce::dontSendNotification);
    for (const auto& preset : xtcPresets)
        presetBox.addItem (preset.name, presetBox.getNumItems() + 1);

    const auto selectedIndex = std::find_if (xtcPresets.begin(), xtcPresets.end(),
                                             [this] (const XtcPreset& preset) { return preset.name == selectedPresetName; });
    presetBox.setSelectedItemIndex (selectedIndex != xtcPresets.end() ? (int) std::distance (xtcPresets.begin(), selectedIndex) : -1,
                                    juce::dontSendNotification);
}

void MainComponent::invalidateInFlightDesignJob()
{
    designCancellation->store(true, std::memory_order_relaxed);
    if (designJobInFlight)
        latestDesignGeneration.fetch_add (1);
}

void MainComponent::queueAutoDesignRefresh()
{
    if (suppressAutoDesignRefresh)
        return;
    if (restoredSystemPresetArtifacts && getCurrentDesignInputKind() == DesignInputKind::none)
    {
        autoDesignRefreshPending = false;
        updateStatus ("Design settings changed. Load the measured BRIR source before redesigning; the saved XTC filters and tracking bank remain active.");
        return;
    }

    if (isHeadTrackingModeSelected())
    {
        headTrackedBankStale = true;
        pendingCleanBypassHeadTrackedCell = -1;
        pendingHeadTrackedCleanBypassReason =
            HeadTrackedCleanBypassReason::none;
    }

    const auto pendingStaticTransitionMustFinish =
        ! supersedePendingStaticDesignInstall();

    // Once the first changed control has queued a refresh, the running job
    // must not install filters built from the earlier settings. Further drag
    // updates are naturally coalesced into the same pending request.
    if (! autoDesignRefreshPending)
        invalidateInFlightDesignJob();

    if (getCurrentDesignInputKind() == DesignInputKind::none)
    {
        autoDesignRefreshPending = false;
        return;
    }

    autoDesignRefreshPending = true;
    lastDesignSettingsChangeMs = juce::Time::getMillisecondCounter();
    if (pendingStaticTransitionMustFinish)
        lastDesignSettingsChangeMs = 0;
}

void MainComponent::applySpatialProcessingModeContractChange()
{
    restoredSystemPresetArtifacts = false;
    savedTrackingMetadata.reset();
    roomCorrectionPlantNeedsXtcUpdate = false;
    // Mode changes alter the source and filter-construction contract. Never
    // leave a filter from the previous contract audible while the replacement
    // is being prepared.
    headTrackedBankStale = true;
    headTrackedSelector.reset();
    headTrackedSelectorNeedsPrime = true;
    pendingHeadTrackedCell = -1;
    pendingHeadTrackedOriginCell = -1;
    pendingHeadTrackedBankGeneration = 0;
    pendingHeadTrackedInputRevision = 0;
    pendingHeadTrackedTransitionId = 0;
    pendingCleanBypassHeadTrackedCell = -1;
    pendingHeadTrackedCleanBypassReason =
        HeadTrackedCleanBypassReason::none;
    if (pendingStaticDesignInstall != nullptr
        && pendingStaticDesignInstall->phase
               == PendingStaticInstallPhase::transitioning)
        juce::ignoreUnused (
            audioEngine.tryCancelPendingStaticFilterTransition (
                pendingStaticDesignInstall->transitionId));
    pendingStaticDesignInstall.reset();
    invalidateInFlightDesignJob();
    autoDesignRefreshPending = false;

    activeDesign.reset();
    activeStaticFilters.reset();
    activePersonalizedMeasurement.reset();
    activeHeadTrackedMeasurement.reset();
    activeDesignInputKind = DesignInputKind::none;
    activeDesignInputSummary.clear();
    notifyAnalysisStateChanged();

    if (getCurrentDesignInputKind() == DesignInputKind::none)
    {
        clearHeadTrackedDesignBank();
        audioEngine.clearFilters();
        audioEngine.setXtcBypassed (true);
        audioEngine.setSpeakerOutputSuppressed (false);
        startupAutoGeneratePending = false;
        startupBypassRestorePending = false;
        refreshBypassButton();
        updateStatus (isHeadTrackingModeSelected()
            ? juce::String (
                  "Personal-Tracking requires a measured lateral BRIR bundle. "
                  "No previous-mode filter remains installed.")
            : juce::String (
                  "Load a 4-channel BRIR before using Personal-Static. "
                  "No previous-mode filter remains installed."));
        return;
    }

    startupBypassState = audioEngine.isXtcBypassed();
    startupBypassRestorePending = true;
    startupAutoGeneratePending = true;
    audioEngine.setSpeakerOutputSuppressed (true);
    updateStatus (isHeadTrackingModeSelected()
        ? juce::String (
              "Tracking mode selected. Generating its five-position filter bank; Speaker output is muted until Centre is ready.")
        : juce::String (
              "Spatial Processing mode changed. Generating the matching static filter; audio is muted until it is ready."));
    requestDesign();
}

bool MainComponent::isPersonalizedStaticModeSelected() const noexcept
{
    return modeBox.getSelectedId() == staticModeId;
}

bool MainComponent::isSharedDummyStaticModeSelected() const noexcept
{
    return modeBox.getSelectedId() == sharedDummyStaticModeId;
}

bool MainComponent::isHeadTrackingModeSelected() const noexcept
{
    return modeBox.getSelectedId() == headTrackedModeId || isSharedTrackingModeSelected();
}

bool MainComponent::isSharedTrackingModeSelected() const noexcept
{
    return modeBox.getSelectedId() == sharedTrackedModeId;
}

bool MainComponent::isPublicStaticModeSelected() const noexcept
{
    return isPersonalizedStaticModeSelected() || isSharedDummyStaticModeSelected();
}

MainComponent::DesignInputKind MainComponent::getCurrentDesignInputKind() const noexcept
{
    if (isSharedTrackingModeSelected())
        return DesignInputKind::sharedTracking;
    if (isSharedDummyStaticModeSelected())
        return DesignInputKind::sharedDummy;

    if (isHeadTrackingModeSelected())
        return headTrackedBundle != nullptr
            ? DesignInputKind::headTrackedBundle : DesignInputKind::none;

    return measurement != nullptr ? DesignInputKind::personalized : DesignInputKind::none;
}

xtc_mode::DesignRequestToken MainComponent::getCurrentDesignRequestToken() const noexcept
{
    return {
        latestDesignGeneration.load(),
        modeBox.getSelectedId(),
        getCurrentDesignInputKind(),
        designInputRevision
    };
}

void MainComponent::restoreStateFromStore()
{
    const juce::ScopedValueSetter<bool> suppressRefresh (suppressAutoDesignRefresh, true);
    const auto state = appStateStore.loadMainViewState();

    generatorControls.setSettings(state.generator);
    if(state.generatorLoadError.isNotEmpty()) updateStatus(state.generatorLoadError);
    preampSlider.setValue (0, juce::dontSendNotification);
    legacyBypassGainOffsetDb = 0;
    if (!onProjectBypassGainChanged) bypassGainSlider.setValue (legacyBypassGainOffsetDb, juce::dontSendNotification);
    trGainSlider.setValue (0, juce::dontSendNotification);
    audioEngine.setTrGainOffsetDb ((float) trGainSlider.getValue());
    audioEngine.setXtcInputGainDb (0);
    audioEngine.setBypassGainDb (0);
    audioEngine.setXtcBypassed (state.xtcBypassed);

    filterLengthBox.setSelectedId (state.filterLength, juce::dontSendNotification);
    designDelaySlider.setValue (state.designDelaySamples, juce::dontSendNotification);
    designConditioningModeBox.setSelectedId (state.designMeasurementConditioningModeIndex, juce::dontSendNotification);
    designFdwCyclesSlider.setValue (state.designFdwCycles, juce::dontSendNotification);
    designTimeWindowSlider.setValue (state.designTimeWindowMs, juce::dontSendNotification);
    headModelItdToggle.setToggleState (state.headModelItdCorrection, juce::dontSendNotification);
    persistedSpeakerResponseCeilingDb = state.speakerResponseCeilingDb;
    publicStaticMaximumColorationSlider.setValue (state.publicStaticMaximumColorationDb, juce::dontSendNotification);
    publicStaticMinimumRegularizationSlider.setValue (
        state.publicStaticMinimumRegularizationDb,
        juce::dontSendNotification);
    sharedDummyHeadSettings.symmetrizeReference = state.sharedDummySymmetrizeReferenceIndex == 2
        ? shared_dummy_head::SymmetrizeReference::right
        : shared_dummy_head::SymmetrizeReference::left;
    sharedDummyHeadSettings.elevationAngleDeg = state.sharedDummyElevationAngleDeg;
    sharedDummyHeadSettings.ipsilateralAngleDeg = state.sharedDummyIpsilateralAngleDeg;
    sharedDummyHeadSettings.contralateralAngleDeg = state.sharedDummyContralateralAngleDeg;
    sharedDummyHeadSettings.crossEarItdOffsetUs = state.sharedDummyCrossEarItdOffsetUs;
    sharedTrackingSettings = state.sharedTrackingSettings;
    sharedTrackingSettings.sanitise();
    sharedDummyHeadSettings.sanitise();
    persistedAdaptiveWindowMs = state.adaptiveWindowMs;
    persistedAdaptiveHopMs = state.adaptiveHopMs;
    const auto restoredModeId = modeBox.indexOfItemId (state.xtcModeIndex) >= 0 ? state.xtcModeIndex : staticModeId;
    modeBox.setSelectedId (restoredModeId, juce::dontSendNotification);
    if (restoredModeId != state.xtcModeIndex)
        saveStateToStore();
    muteLeftToggle.setToggleState (state.muteLeft, juce::dontSendNotification);
    muteRightToggle.setToggleState (state.muteRight, juce::dontSendNotification);
    audioEngine.setInputChannelMuted (0, state.muteLeft);
    audioEngine.setInputChannelMuted (1, state.muteRight);
    selectedPresetName = state.selectedPresetName;

    persistedResidualCrossTargetBandsDb = state.residualCrossTargetBandsDb;

    xtcPresets = appStateStore.loadXtcPresets();
    refreshPresetOptions();
}

// Startup restoration remains synchronous to preserve the existing initial audition ordering.
// Timer-driven cache handoff below is asynchronous.
void MainComponent::restoreCachedMeasurementIfAvailable()
{
    const auto cacheFile = appStateStore.getBrirCacheFile();
    const auto identity = MeasurementCacheLoadCoordinator::FileIdentity::fromFile (cacheFile);
    if (! identity)
        return;

    auto result = BrirData::loadFromFile (cacheFile, audioEngine.getFormatManager());
    if (result)
        measurement = std::move (result.data);
    cacheLoadCoordinator.markHandled (MeasurementCacheLoadCoordinator::Source::brir, *identity);
}

void MainComponent::restoreCachedHeadTrackedBundleIfAvailable()
{
    const auto cacheFile = appStateStore.getHeadTrackedBrirCacheFile();
    const auto identity = MeasurementCacheLoadCoordinator::FileIdentity::fromFile (cacheFile);
    if (! identity)
        return;

    auto result = HeadTrackedBrirBundleSerializer::load (cacheFile);
    if (result)
        headTrackedBundle = std::move (result.bundle);
    cacheLoadCoordinator.markHandled (
        MeasurementCacheLoadCoordinator::Source::headTrackedBundle, *identity);
}

void MainComponent::cacheCurrentMeasurementIfAvailable()
{
    if (measurement == nullptr)
        return;

    juce::String error;
    const auto cacheFile = appStateStore.getBrirCacheFile();
    measurement->saveToWavFile (cacheFile, audioEngine.getFormatManager(), error);
    if (const auto identity = MeasurementCacheLoadCoordinator::FileIdentity::fromFile (cacheFile))
        cacheLoadCoordinator.markHandled (MeasurementCacheLoadCoordinator::Source::brir, *identity);
}

void MainComponent::importUpdatedCachedMeasurementIfAvailable()
{
    if (restoredSystemPresetArtifacts&&!appStateStore.isProjectSession()) return;
    const auto cacheFile = appStateStore.getBrirCacheFile();
    const auto identity = MeasurementCacheLoadCoordinator::FileIdentity::fromFile (cacheFile);
    if (! identity)
        return;

    const auto token = cacheLoadCoordinator.requestIfChanged (
        MeasurementCacheLoadCoordinator::Source::brir, *identity);
    if (! token)
        return;

    cacheLoadPool.addJob (new MeasurementCacheLoadJob (
                              "measurement-cache-brir-load", *token,
                              [cacheFile] (const MeasurementCacheLoadJob::Cancelled& cancelled)
                              {
                                  MeasurementCacheLoadJob::Result result;
                                  if (cancelled())
                                      return result;

                                  auto loaded = std::make_shared<CachedMeasurementLoadResult>();
                                  juce::AudioFormatManager formatManager;
                                  formatManager.registerBasicFormats();
                                  auto fileResult = BrirData::loadFromFile (cacheFile, formatManager);
                                  loaded->measurement = std::move (fileResult.data);
                                  loaded->error = std::move (fileResult.error);
                                  if (! cancelled() && loaded->measurement != nullptr)
                                  {
                                      const auto sanity = analyseLoadedMeasurementSanity (*loaded->measurement);
                                      if (sanity.severity != BrirSanitySeverity::ok)
                                          loaded->sanitySummary = sanity.oneLineSummary();
                                  }
                                  result.payload = std::move (loaded);
                                  return result;
                              },
                              [owner = juce::Component::SafePointer<MainComponent> (this)]
                                  (MeasurementCacheLoadCoordinator::Token resultToken,
                                   MeasurementCacheLoadJob::Result result) mutable
                              {
                                  if (owner == nullptr)
                                      return;

                                  const auto loaded = std::static_pointer_cast<CachedMeasurementLoadResult> (
                                      std::move (result.payload));
                                  owner->handleCachedMeasurementLoad (
                                      std::move (resultToken),
                                      loaded != nullptr ? std::move (loaded->measurement) : nullptr,
                                      loaded != nullptr ? std::move (loaded->sanitySummary) : juce::String(),
                                      loaded != nullptr ? std::move (loaded->error) : juce::String());
                              }),
                          true);
}

void MainComponent::handleCachedMeasurementLoad (
    MeasurementCacheLoadCoordinator::Token token,
    std::shared_ptr<BrirData> nextMeasurement,
    juce::String sanitySummary,
    juce::String error)
{
    const auto currentIdentity = MeasurementCacheLoadCoordinator::FileIdentity::fromFile (
        juce::File (token.identity.path));
    if (restoredSystemPresetArtifacts || ! cacheLoadCoordinator.isCurrent (token)
        || ! currentIdentity || ! (*currentIdentity == token.identity))
    {
        if (nextMeasurement != nullptr)
        {
            std::shared_ptr<void> retired = nextMeasurement;
            nextMeasurement.reset();
            cacheLoadPool.addJob (new RetiredCacheLoadResultJob (std::move (retired)), true);
        }
        return;
    }

    if (nextMeasurement == nullptr)
    {
        updateStatus (
            "Integrated measurement handoff found a new BRIR cache file, but loading it failed: "
            + error);
        return;
    }

    const auto personalizedMode = isPersonalizedStaticModeSelected();
    auto status = ! personalizedMode
        ? juce::String ("Measured BRIR loaded for Personal-Static. Review measurement quality before using this source for XTC.")
        : juce::String ("Measured BRIR loaded. Automatic XTC regeneration is starting. Audio stays muted until ready; check the installed design before playback.");
    if (sanitySummary.isNotEmpty())
        status << "\n" << sanitySummary;
    setMeasurement (std::move (nextMeasurement), std::move (status), false, personalizedMode);
}

void MainComponent::importUpdatedCachedHeadTrackedBundleIfAvailable()
{
    if (restoredSystemPresetArtifacts&&!appStateStore.isProjectSession()) return;
    const auto cacheFile = appStateStore.getHeadTrackedBrirCacheFile();
    const auto identity = MeasurementCacheLoadCoordinator::FileIdentity::fromFile (cacheFile);
    if (! identity)
        return;

    const auto token = cacheLoadCoordinator.requestIfChanged (
        MeasurementCacheLoadCoordinator::Source::headTrackedBundle, *identity);
    if (! token)
        return;

    cacheLoadPool.addJob (new MeasurementCacheLoadJob (
                              "measurement-cache-head-tracked-load", *token,
                              [cacheFile] (const MeasurementCacheLoadJob::Cancelled& cancelled)
                              {
                                  MeasurementCacheLoadJob::Result result;
                                  if (cancelled())
                                      return result;

                                  auto loaded = std::make_shared<CachedHeadTrackedBundleLoadResult>();
                                  auto fileResult = HeadTrackedBrirBundleSerializer::load (cacheFile);
                                  loaded->bundle = std::move (fileResult.bundle);
                                  loaded->error = std::move (fileResult.error);
                                  result.payload = std::move (loaded);
                                  return result;
                              },
                              [owner = juce::Component::SafePointer<MainComponent> (this)]
                                  (MeasurementCacheLoadCoordinator::Token resultToken,
                                   MeasurementCacheLoadJob::Result result) mutable
                              {
                                  if (owner == nullptr)
                                      return;

                                  const auto loaded = std::static_pointer_cast<CachedHeadTrackedBundleLoadResult> (
                                      std::move (result.payload));
                                  owner->handleCachedHeadTrackedBundleLoad (
                                      std::move (resultToken),
                                      loaded != nullptr ? std::move (loaded->bundle) : nullptr,
                                      loaded != nullptr ? std::move (loaded->error) : juce::String());
                              }),
                          true);
}

void MainComponent::handleCachedHeadTrackedBundleLoad (
    MeasurementCacheLoadCoordinator::Token token,
    std::shared_ptr<HeadTrackedBrirBundle> nextBundle,
    juce::String error)
{
    const auto currentIdentity = MeasurementCacheLoadCoordinator::FileIdentity::fromFile (
        juce::File (token.identity.path));
    if (restoredSystemPresetArtifacts || ! cacheLoadCoordinator.isCurrent (token)
        || ! currentIdentity || ! (*currentIdentity == token.identity))
    {
        if (nextBundle != nullptr)
        {
            std::shared_ptr<void> retired = nextBundle;
            nextBundle.reset();
            cacheLoadPool.addJob (new RetiredCacheLoadResultJob (std::move (retired)), true);
        }
        return;
    }

    if (nextBundle == nullptr)
    {
        if ((isHeadTrackingModeSelected() && ! isSharedTrackingModeSelected()))
            updateStatus (
                "Integrated measurement handoff found a new Personal-Tracking BRIR bundle, "
                "but loading it failed: " + error);
        return;
    }

    const auto activeMode = (isHeadTrackingModeSelected() && ! isSharedTrackingModeSelected());
    setHeadTrackedBundle (
        std::move (nextBundle),
        activeMode
            ? juce::String (
                  "Measured lateral BRIR bundle loaded. Automatic tracking-bank generation is starting. "
                  "Audio stays muted until the updated bank is ready; check installed status before playback.")
            : juce::String (
                  "Measured lateral BRIR bundle loaded for Personal-Tracking. Review measurement quality before using this source for XTC."),
        activeMode);
}
void MainComponent::saveStateToStore()
{
    stateSavePending = true;
    lastStateSettingsChangeMs = juce::Time::getMillisecondCounter();
}

void MainComponent::flushStateToStore (bool forceSave)
{
    auto state = appStateStore.loadMainViewState();
    state.generator = generatorControls.getSettings();
    state.xtcModeIndex = modeBox.getSelectedId() > 0 ? modeBox.getSelectedId() : staticModeId;
    state.outputGainDb = 0;
    state.bypassGainOffsetDb = 0;
    state.trGainOffsetDb = 0;
    state.xtcBypassed = audioEngine.isXtcBypassed();
    state.filterLength = filterLengthBox.getSelectedId() > 0 ? filterLengthBox.getSelectedId() : 4096;
    state.designDelaySamples = (int) std::round (designDelaySlider.getValue());
    state.designMeasurementConditioningModeIndex = designConditioningModeBox.getSelectedId() > 0
        ? designConditioningModeBox.getSelectedId()
        : conditioningModeComboId (BrirConditioningMode::original);
    state.designFdwEnabled = conditioningModeFromComboId (state.designMeasurementConditioningModeIndex) == BrirConditioningMode::fdw;
    state.designFdwCycles = designFdwCyclesSlider.getValue();
    state.designTimeWindowMs = designTimeWindowSlider.getValue();
    state.averageLeftRightItdForDesign = false;
    state.headModelItdCorrection = headModelItdToggle.getToggleState();
    state.speakerResponseCeilingDb = persistedSpeakerResponseCeilingDb;
    state.publicStaticMaximumColorationDb = publicStaticMaximumColorationSlider.getValue();
    state.publicStaticMinimumRegularizationDb =
        publicStaticMinimumRegularizationSlider.getValue();
    state.sharedDummySymmetrizeReferenceIndex = sharedDummyHeadSettings.symmetrizeReference == shared_dummy_head::SymmetrizeReference::right ? 2 : 1;
    state.sharedDummyElevationAngleDeg = sharedDummyHeadSettings.elevationAngleDeg;
    state.sharedDummyIpsilateralAngleDeg = sharedDummyHeadSettings.ipsilateralAngleDeg;
    state.sharedDummyContralateralAngleDeg = sharedDummyHeadSettings.contralateralAngleDeg;
    state.sharedDummyCrossEarItdOffsetUs = sharedDummyHeadSettings.crossEarItdOffsetUs;
    state.sharedTrackingSettings = sharedTrackingSettings;
    state.adaptiveWindowMs = persistedAdaptiveWindowMs;
    state.adaptiveHopMs = persistedAdaptiveHopMs;
    state.muteLeft = muteLeftToggle.getToggleState();
    state.muteRight = muteRightToggle.getToggleState();
    state.selectedPresetName = selectedPresetName;
    state.residualCrossTargetBandsDb = persistedResidualCrossTargetBandsDb;
    if (forceSave)
        appStateStore.saveMainViewState (state);
    else
        appStateStore.deferMainViewState (state);
    stateSavePending = false;
}

adaptive::Settings MainComponent::buildCurrentSettings() const
{
    adaptive::Settings settings;
    settings.generator=generatorControls.getSettings();
    settings.outputGainDb = 0;
    settings.bypassGainOffsetDb = 0;
    settings.filterLength = filterLengthBox.getSelectedId() > 0 ? filterLengthBox.getSelectedId() : 4096;
    if(settings.generator.kind!=generation::GeneratorKind::fdrpLegacy) settings.filterLength=4096;
    settings.designDelaySamples = generation::isResearchXtc(settings.generator.kind) ? 1920 : settings.filterLength / 2;
    settings.designConditioningMode = BrirConditioningMode::timeWindow;
    settings.designFdwEnabled = settings.designConditioningMode == BrirConditioningMode::fdw;
    settings.designFdwCycles = designFdwCyclesSlider.getValue();
    settings.designTimeWindowMs = designTimeWindowSlider.getValue();
    settings.headModelItdCorrection = headModelItdToggle.getToggleState();
    if (generation::isResearchXtc(settings.generator.kind))
    {
        settings.designConditioningMode = BrirConditioningMode::original;
        settings.designFdwEnabled = false;
        settings.headModelItdCorrection = false;
        settings.averageLeftRightItdForDesign = false;
    }
    settings.publicStaticMaximumColorationDb = 5.0; // Legacy manual controls no longer alter public generation.
    settings.publicStaticMinimumRegularizationDb = adaptive::publicStaticDefaultMinimumRegularizationDb;

    if (isSharedTrackingModeSelected() || isSharedDummyStaticModeSelected())
    {
        settings.averageLeftRightItdForDesign = false;
        settings.headModelItdCorrection = false;
    }
    return settings;
}

XtcPreset MainComponent::buildCurrentPreset (juce::String name) const
{
    XtcPreset preset;
    const auto settings = buildCurrentSettings();
    preset.name = std::move (name);
    preset.xtcModeIndex = modeBox.getSelectedId() > 0 ? modeBox.getSelectedId() : staticModeId;
    preset.outputGainDb = settings.outputGainDb;
    preset.bypassGainOffsetDb = settings.bypassGainOffsetDb;
    preset.trGainOffsetDb = 0;
    preset.filterLength = settings.filterLength;
    preset.designMeasurementConditioningModeIndex = conditioningModeComboId (settings.designConditioningMode);
    preset.designFdwEnabled = settings.designFdwEnabled;
    preset.designFdwCycles = settings.designFdwCycles;
    preset.designTimeWindowMs = settings.designTimeWindowMs;
    preset.averageLeftRightItdForDesign = false;
    preset.headModelItdCorrection = settings.headModelItdCorrection;
    preset.speakerResponseCeilingDb = persistedSpeakerResponseCeilingDb;
    preset.publicStaticMaximumColorationDb = settings.publicStaticMaximumColorationDb;
    preset.publicStaticMinimumRegularizationDb =
        settings.publicStaticMinimumRegularizationDb;
    preset.sharedDummySymmetrizeReferenceIndex = sharedDummyHeadSettings.symmetrizeReference == shared_dummy_head::SymmetrizeReference::right ? 2 : 1;
    preset.sharedDummyElevationAngleDeg = sharedDummyHeadSettings.elevationAngleDeg;
    preset.sharedDummyIpsilateralAngleDeg = sharedDummyHeadSettings.ipsilateralAngleDeg;
    preset.sharedDummyContralateralAngleDeg = sharedDummyHeadSettings.contralateralAngleDeg;
    preset.sharedDummyCrossEarItdOffsetUs = sharedDummyHeadSettings.crossEarItdOffsetUs;
    preset.sharedTrackingSettings = sharedTrackingSettings;
    preset.adaptiveWindowMs = persistedAdaptiveWindowMs;
    preset.adaptiveHopMs = persistedAdaptiveHopMs;
    preset.generator = settings.generator;
    preset.designDelaySamples = settings.designDelaySamples;
    preset.residualCrossTargetBandsDb = persistedResidualCrossTargetBandsDb;
    return preset;
}

void MainComponent::applyPreset (const XtcPreset& preset, bool regenerate)
{
    invalidateFeatureEditors();
    delete sharedTrackingSettingsWindow.getComponent();
    delete sharedHrirSettingsWindow.getComponent();
    const auto previousModeId = modeBox.getSelectedId();
    {
        const juce::ScopedValueSetter<bool> suppressRefresh (suppressAutoDesignRefresh, true);
        selectedPresetName = preset.name;
        preampSlider.setValue (0, juce::dontSendNotification);
        legacyBypassGainOffsetDb = 0;
        if (!onProjectBypassGainChanged) bypassGainSlider.setValue (legacyBypassGainOffsetDb, juce::dontSendNotification);
        trGainSlider.setValue (0, juce::dontSendNotification);
        audioEngine.setTrGainOffsetDb ((float) trGainSlider.getValue());
        audioEngine.setXtcInputGainDb (0);
        audioEngine.setBypassGainDb (0);
        generatorControls.setSettings(preset.generator);
        filterLengthBox.setSelectedId (preset.filterLength, juce::dontSendNotification);
        designConditioningModeBox.setSelectedId (preset.designMeasurementConditioningModeIndex, juce::dontSendNotification);
        designFdwCyclesSlider.setValue (preset.designFdwCycles, juce::dontSendNotification);
        designTimeWindowSlider.setValue (preset.designTimeWindowMs, juce::dontSendNotification);
        headModelItdToggle.setToggleState (preset.headModelItdCorrection, juce::dontSendNotification);
        persistedSpeakerResponseCeilingDb = preset.speakerResponseCeilingDb;
        publicStaticMaximumColorationSlider.setValue (preset.publicStaticMaximumColorationDb, juce::dontSendNotification);
        publicStaticMinimumRegularizationSlider.setValue (
            preset.publicStaticMinimumRegularizationDb,
            juce::dontSendNotification);
        sharedDummyHeadSettings.symmetrizeReference = preset.sharedDummySymmetrizeReferenceIndex == 2
            ? shared_dummy_head::SymmetrizeReference::right
            : shared_dummy_head::SymmetrizeReference::left;
        sharedDummyHeadSettings.elevationAngleDeg = preset.sharedDummyElevationAngleDeg;
        sharedDummyHeadSettings.ipsilateralAngleDeg = preset.sharedDummyIpsilateralAngleDeg;
        sharedDummyHeadSettings.contralateralAngleDeg = preset.sharedDummyContralateralAngleDeg;
        sharedDummyHeadSettings.crossEarItdOffsetUs = preset.sharedDummyCrossEarItdOffsetUs;
        sharedTrackingSettings = preset.sharedTrackingSettings;
        sharedTrackingSettings.sanitise();
        sharedDummyHeadSettings.sanitise();
        persistedAdaptiveWindowMs = preset.adaptiveWindowMs;
        persistedAdaptiveHopMs = preset.adaptiveHopMs;
        designDelaySlider.setValue (preset.designDelaySamples, juce::dontSendNotification);
        modeBox.setSelectedId (modeBox.indexOfItemId (preset.xtcModeIndex) >= 0
                                   ? preset.xtcModeIndex
                                   : staticModeId,
                               juce::dontSendNotification);
        persistedResidualCrossTargetBandsDb = preset.residualCrossTargetBandsDb;
        refreshModeUi();
        refreshDelayRange();
        refreshPresetOptions();
        saveStateToStore();
    }

    refreshBypassButton();
    if (!regenerate) return;
    if (modeBox.getSelectedId() != previousModeId
        || getCurrentDesignInputKind() == DesignInputKind::none)
        applySpatialProcessingModeContractChange();
    else
        queueAutoDesignRefresh();
}

void MainComponent::savePresetAsNew()
{
    auto name = presetBox.getText().trim();
    if (name.isEmpty())
        name = "XTC Preset " + juce::String ((int) xtcPresets.size() + 1);

    xtcPresets.push_back (buildCurrentPreset (name));
    selectedPresetName = name;
    refreshPresetOptions();
    appStateStore.saveXtcPresets (xtcPresets);
    saveStateToStore();
}

void MainComponent::savePresetOverwrite()
{
    const auto name = presetBox.getText().trim();
    if (name.isEmpty())
        return;

    const auto index = std::find_if (xtcPresets.begin(), xtcPresets.end(),
                                     [&name] (const XtcPreset& preset) { return preset.name == name; });

    if (index == xtcPresets.end())
        xtcPresets.push_back (buildCurrentPreset (name));
    else
        *index = buildCurrentPreset (name);

    selectedPresetName = name;
    refreshPresetOptions();
    appStateStore.saveXtcPresets (xtcPresets);
    saveStateToStore();
}

void MainComponent::deleteSelectedPreset()
{
    const auto name = presetBox.getText().trim();
    if (name.isEmpty())
        return;

    xtcPresets.erase (std::remove_if (xtcPresets.begin(), xtcPresets.end(),
                                      [&name] (const XtcPreset& preset) { return preset.name == name; }),
                      xtcPresets.end());
    if (selectedPresetName == name)
        selectedPresetName.clear();
    refreshPresetOptions();
    appStateStore.saveXtcPresets (xtcPresets);
    saveStateToStore();
}

void MainComponent::changeListenerCallback (juce::ChangeBroadcaster* source)
{
    if (source == &audioEngine && isShowing())
    {
        refreshBypassButton();
    }
}

void MainComponent::activatePage()
{
    runtimePeakMeter->activatePage();
}

void MainComponent::timerCallback()
{
    if(featureEditorSession)
    {
        if(!featureEditorSession->editor)featureEditorSession.reset();
        else if(!featureEditorContextCurrent(featureEditorSession))invalidateFeatureEditors();
    }
    // Existing control timer also repairs a missed native visibility notification.
    // The meter does no polling/repaint here while this page is hidden.
    if (isShowing()) runtimePeakMeter->activatePage();
    updatePendingStaticDesignInstall();

    updateHeadTrackedRuntime();

    const auto nowMs = juce::Time::getMillisecondCounter();
    if (nowMs - lastSlowTimerRefreshMs >= 250)
    {
        lastSlowTimerRefreshMs = nowMs;
        audioEngine.reclaimCompletedStaticFilterTransition();
        if (isShowing())
        {
            refreshBypassButton();

        }
        importUpdatedCachedMeasurementIfAvailable();
        importUpdatedCachedHeadTrackedBundleIfAvailable();
    }

    if (stateSavePending
        && (nowMs - lastStateSettingsChangeMs) >= 500)
    {
        flushStateToStore (false);
    }

    if (autoDesignRefreshPending
        && ! designJobInFlight
        && pendingStaticDesignInstall == nullptr
        && getCurrentDesignInputKind() != DesignInputKind::none
        && (nowMs - lastDesignSettingsChangeMs) >= 350)
    {
        autoDesignRefreshPending = false;
        requestDesign();
    }
}

int MainComponent::getSourceActionsHeight (int availableWidth) const
{
    availableWidth=std::max(1,availableWidth);int rows=1,used=0;
    const auto add=[&](const juce::Component& button,int desiredWidth)
    {
        if(!button.isVisible())return;const int width=std::min(desiredWidth,availableWidth);
        if(used>0&&used+8+width>availableWidth){++rows;used=0;}
        if(used>0)used+=8;used+=width;
    };
    add(loadMeasurementButton,210);add(sharedTrackingHrirButton,180);add(exportSharedHrirButton,230);
    return rows*40;
}

int MainComponent::getMeasurementCardHeight (int width) const
{
    std::array<int,7> widthProbe; widthProbe.fill(1);
    const int sourceWidth=std::max(1,ui::layoutCards(width,widthProbe).cards[1].getWidth()-28);
    return 206 + (spatializerHeaderHeight == 0 ? 42 : 0) + getSourceActionsHeight(sourceWidth)-40;
}

int MainComponent::getSettingsCardHeight (int width) const
{
    // Card widths do not depend on their heights. Query the requested future
    // width rather than the child's bounds from the preceding layout.
    std::array<int,7> widthProbe; widthProbe.fill(1);
    const int generatorWidth=std::max(1,ui::layoutCards(width,widthProbe).cards[4].getWidth()-28);
    return 20 + 28 + generatorControls.getPreferredHeight(generatorWidth) + 8 + 66;
}

void MainComponent::refreshParentLayout()
{
    if (preferredContentSizeChangedCallback)
        preferredContentSizeChangedCallback();
}

void MainComponent::refreshModeUi()
{
    const auto sharedDummyMode = isSharedDummyStaticModeSelected() || isSharedTrackingModeSelected();
    const auto headTrackingMode = isHeadTrackingModeSelected();
    sourceFamilyBox.setSelectedId (sharedDummyMode ? 2 : 1, juce::dontSendNotification);
    sourceLayoutBox.setSelectedId (headTrackingMode ? 2 : 1, juce::dontSendNotification);
    generatorControls.setInputContext(sharedDummyMode,headTrackingMode && !sharedDummyMode && headTrackedBundle!=nullptr,
        sharedTrackingSettings.motionAxis==1?sharedTrackingSettings.yawRangeDegrees:sharedTrackingSettings.lateralRangeCm,sharedTrackingSettings.motionAxis==1);
    const auto legacyGenerator=generatorControls.getSettings().kind==generation::GeneratorKind::fdrpLegacy;
    const auto researchGenerator=generation::isResearchXtc(generatorControls.getSettings().kind);
    filterLengthBox.setEnabled(legacyGenerator);
    if(!legacyGenerator) filterLengthBox.setSelectedId(4096,juce::dontSendNotification);
    filterLengthBox.setTooltip(researchGenerator
        ? juce::String::fromUTF8("연구 XTC는 현재 BRIR에서 48 kHz · 4096탭, 설계 지연 1920샘플로 계산합니다.")
        : legacyGenerator ? juce::String("Original generator supports saved filter lengths.")
                          : juce::String("New generators use 4096 taps including the common low-pass."));
    const bool sidebarNavigation = ui::usesCanonicalNavigation(*this);
    headTrackingMonitorButton.setVisible (headTrackingMode && !sidebarNavigation);
    // Retain legacy controls as persistence backing only; generation uses the public automatic policy.
    designDelaySlider.setVisible (false);
    designConditioningModeLabel.setVisible (false);
    designConditioningModeBox.setVisible (false);
    designFdwCyclesLabel.setVisible (false);
    designFdwCyclesSlider.setVisible (false);
    designTimeWindowLabel.setVisible (true);
    designTimeWindowSlider.setVisible (true);
    designTimeWindowSlider.setEnabled(!researchGenerator);
    designTimeWindowSlider.setTooltip(researchGenerator
        ? juce::String::fromUTF8("연구 XTC는 전체 BRIR에서 자체 시간 창을 계산합니다. 이 시간 창 값은 다른 생성기를 위해 유지됩니다.") : juce::String());
    publicStaticMaximumColorationLabel.setVisible (false);
    publicStaticMaximumColorationSlider.setVisible (false);
    publicStaticMinimumRegularizationLabel.setVisible (false);
    publicStaticMinimumRegularizationSlider.setVisible (false);
    headModelItdToggle.setVisible (! sharedDummyMode);
    headModelItdSetupButton.setVisible (! sharedDummyMode);
    headModelItdToggle.setEnabled(!researchGenerator);
    headModelItdSetupButton.setEnabled(!researchGenerator);
    headModelItdToggle.setTooltip(researchGenerator
        ? juce::String::fromUTF8("연구 XTC는 원 BRIR를 사용하므로 ITD 수정을 적용하지 않습니다. 저장된 선택은 다른 생성기를 위해 유지됩니다.")
        : juce::String("Correct a design copy to Geometry + 5128 direct-arrival ITD before windowing. Original BRIR is preserved. Check model geometry first; uncertain responses are skipped."));
    headModelItdReportEditor.setVisible (false);
    itdSummaryLabel.setVisible (! sharedDummyMode);
    itdDetailsButton.setVisible (! sharedDummyMode);
    loadMeasurementButton.setVisible (!isSharedTrackingModeSelected() || !sidebarNavigation);
    loadMeasurementButton.setButtonText (
        isSharedTrackingModeSelected() ? juce::String::fromUTF8("머리 추적 설정")
                        : sharedDummyMode ? juce::String::fromUTF8("공유 HRTF 설정")
                        : headTrackingMode ? juce::String::fromUTF8("BRIR 묶음 가져오기…")
                                           : juce::String::fromUTF8("BRIR WAV 가져오기…"));
    exportSharedHrirButton.setVisible (shouldShowSharedHrirExportButton());
    sharedTrackingHrirButton.setVisible ((isSharedTrackingModeSelected() || isSharedDummyStaticModeSelected()) && sharedTrackingSettings.acousticModel == 0);
    updateMeasurementText();

    refreshParentLayout();
    resized();
    if (onSourceFamilyChanged) onSourceFamilyChanged();
}

bool MainComponent::shouldShowSharedHrirExportButton() const noexcept
{
    return developerModeEnabled && isSharedDummyStaticModeSelected();
}

} // namespace xtc
