#include "MainComponent.h"
#include "Xtc/Processing/FdrpCentreDesign.h"
#include "Xtc/Unavailable.h"
#include "HeadTracking/SceneListenerAdapter.h"
#include "HeadTracking/TrackingMessageText.h"
#include "Ui/Spatial/PlaybackPresentation.h"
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

juce::String designDetails (const adaptive::Design& design)
{
    const auto kind = design.settings.generator.kind;
    return juce::String::fromUTF8("계산 상세\n") + design.summary
        + (generation::isFdrp (kind) ? juce::String::fromUTF8("\nGamma는 20 Hz-20 kHz에서 자동으로 정합니다.") : juce::String())
        + (generation::isResearchXtc (kind) ? juce::String::fromUTF8("\n전체 BRIR에서 연구 필터를 계산합니다. 설계 지연은 1920샘플로 고정됩니다.") : juce::String());
}

juce::String describeItdReport (const HeadModelItdReport& report)
{
    auto text = report.applied ? juce::String::fromUTF8("ITD 보정을 적용했습니다.") : juce::String::fromUTF8("ITD 보정을 건너뛰었습니다.");
    if (report.reason.isNotEmpty()) text << " " << report.reason;
    if (report.estimatesAvailable)
        for (size_t speaker = 0; speaker < 2; ++speaker)
            text << (speaker == 0 ? juce::String::fromUTF8("\n왼쪽 스피커 ITD ") : juce::String::fromUTF8("\n오른쪽 스피커 ITD "))
                 << juce::String (report.beforeUs[speaker], 1) << " -> " << juce::String (report.afterUs[speaker], 1)
                 << juce::String::fromUTF8(" us (모델 ") << juce::String (report.targetUs[speaker], 1) << " us)";
    return text;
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
            error = juce::String::fromUTF8("BRIR을 먼저 가져오세요.");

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
                error = renderedFilters->summary.isNotEmpty() ? renderedFilters->summary : juce::String::fromUTF8("필터를 계산하지 못했습니다.");
            if (error.isEmpty() && preparedStaticInstall == nullptr)
                error = juce::String::fromUTF8("계산한 필터를 재생용으로 준비하지 못했습니다.");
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
                          &generateButton, &cancelGenerateButton,
                          &newPresetButton, &savePresetButton, &deletePresetButton })
    {
        addAndMakeVisible (*button);
        ui::styleSecondaryButton (*button);
    }

    ui::stylePrimaryButton (savePresetButton);
    ui::stylePrimaryButton (generateButton);
    generateButton.setComponentID ("xtc.generate");
    generateButton.onClick = [this] { requestDesign(); };
    cancelGenerateButton.setComponentID ("xtc.cancelGenerate");
    cancelGenerateButton.onClick = [this] { cancelDesign(); };
    ui::styleDangerButton (deletePresetButton);
    ui::styleDangerButton (clearFiltersButton);
    addAndMakeVisible (presetBox);
    if(appStateStore.isProjectSession())
        for(juce::Component* c:std::initializer_list<juce::Component*>{&presetBox,&newPresetButton,&savePresetButton,&deletePresetButton})c->setVisible(false);
    loadMeasurementButton.setComponentID("xtc.importBrir");
    sourceSummaryLabel.setComponentID("xtc.sourceSummary");
    ui::stylePrimaryButton (loadMeasurementButton);
    exportFiltersButton.setComponentID("xtc.exportFourChannelFir");
    exportFiltersButton.setTooltip(juce::String::fromUTF8("적용된 필터를 float32 WAV로 그대로 저장합니다. 채널 순서: 입력 L→스피커 L, 입력 L→스피커 R, 입력 R→스피커 L, 입력 R→스피커 R (FLL, FLR, FRL, FRR). 음량은 바꾸지 않습니다."));
    exportFiltersButton.onClick=[this]{exportInstalledFilters();};
    addChildComponent (measurementSummaryEditor);
    addChildComponent (statusEditor);
    playbackStateLabel.setComponentID ("xtc.playbackState");
    trackingHintLabel.setComponentID ("xtc.trackingHint");
    for (auto* label : { &sourceSummaryLabel, &generationSummaryLabel, &itdSummaryLabel, &playbackStateLabel, &trackingHintLabel })
    {
        addAndMakeVisible (*label);
        label->setFont (juce::FontOptions (18.0f));
        label->setColour (juce::Label::textColourId, ui::textColour());
        label->setJustificationType (juce::Justification::topLeft);
    }
    for (auto* label : { &playbackStateLabel, &trackingHintLabel })
        label->setMinimumHorizontalScale (1.0f); // Wrap instead of squeezing.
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
    automaticDelayValue.setTooltip (juce::String::fromUTF8("적용된 필터의 설계 지연입니다. 장치 버퍼와 출력 보정의 지연은 포함하지 않습니다."));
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
    sourceLayoutBox.setTooltip (juce::String::fromUTF8("고정 XTC는 응답 하나를 사용합니다. 머리 추적 XTC는 측정한 BRIR 묶음이나 공유 모델로 다섯 위치의 필터를 만듭니다."));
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
        updateMeasurementText();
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
    updateStatus(juce::String::fromUTF8("XTC 소스·출력 설정이 바뀌거나 측정이 시작되어 편집기를 닫았습니다. 반영하지 않은 값은 버렸습니다. 다시 여세요."));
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
    // Presets are saved when they are edited. Writing them here would drop entries this version cannot read.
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
        if(const auto playback=getPlayback();playback==XtcPlayback::muted)result.detail=mutedReason(playback)+"\n"+result.detail;
        if(physical)result.detail+="\n"+headTrackedRuntimeStatus+"\n"+audioEngine.getSceneTrackingStatus();
        result.alignmentDetail=physical?"Field rotation keeps its listening centre. Physical C follows only the measured lateral axis or the selected Shared axis; unsupported translation is not synthesized.":"Fixed listening centre. Recenter defines forward; moving your head sideways is not modelled.";
        if(physical&&isHeadTrackingModeSelected()&&tracker.freshness.isUsable()&&tracker.hasReferencePose)
            result.normalizedCoordinate=currentTrackingCoordinate(tracker,result.alignmentDetail);
        result.headroomDetail=audioEngine.getFixedRmsStatus();return result;
    }
    if(gainGraph&&gainGraph->design().configuration.fixedRmsGain)
        result.headroomDetail=audioEngine.getFixedRmsStatus()+juce::String::fromUTF8("\n권장 입력 음량은 입력 모니터의 입력 음량에서 조절하세요.");
    else if (const auto ceiling = audioEngine.getActiveRecommendedXtcInputGainDb())
        result.headroomDetail = "Preamp " + juce::String (preampSlider.getValue(), 1)
            + " dB | Worst-case estimate " + juce::String ((double) *ceiling, 2)
            + juce::String::fromUTF8(" dB\n참고값입니다. 실제 최대 출력은 XTC 페이지의 실시간 피크에서 확인하세요.");

    const auto playback = getPlayback();
    result.bypassed = playback == XtcPlayback::notUsed;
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
    if (playback == XtcPlayback::muted)
        result.detail = mutedReason (playback) + "\n" + result.detail;
    if (gainGraph && audioEngine.isSpatialEnabled() && result.bypassed)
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
            case DesignInputKind::personalized: return juce::String::fromUTF8("측정 BRIR");
            case DesignInputKind::sharedDummy: return juce::String::fromUTF8("공유 모델");
            case DesignInputKind::headTrackedBundle: return juce::String::fromUTF8("좌우 위치별 BRIR 묶음");
            case DesignInputKind::sharedTracking: return juce::String::fromUTF8("공유 추적 모델");
            case DesignInputKind::none: return juce::String::fromUTF8("소스 없음");
        }
        return {};
    };
    const auto modeName = [] (DesignInputKind kind) -> juce::String
    {
        switch (kind)
        {
            case DesignInputKind::personalized: return juce::String::fromUTF8("개인 측정 · 고정");
            case DesignInputKind::sharedDummy: return juce::String::fromUTF8("공유 모델 · 고정");
            case DesignInputKind::headTrackedBundle: return juce::String::fromUTF8("개인 측정 · 머리 추적");
            case DesignInputKind::sharedTracking: return juce::String::fromUTF8("공유 모델 · 머리 추적");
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
    result.playback = getPlayback();
    result.mutedReason = mutedReason (result.playback);
    result.bypassed = result.playback == XtcPlayback::notUsed;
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
            if (result.playback == XtcPlayback::playing || result.playback == XtcPlayback::retained)
                if (const auto cell = analysisInput().trackingCell; cell >= 0)
                    result.audibleTrackingCell = cell;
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
    const bool roomChanged = measuredSourceOutdated();
    result.needsUpdate = roomChanged
        || (result.trackingMode && headTrackedBankStale
            && (result.hasInstalledFilters || result.generatedTrackingCells > 0))
        || isStaticDesignOutdated() || autoDesignRefreshPending;
    result.stateText = result.waitingForBypass || result.queued ? juce::String::fromUTF8("대기 중")
        : result.transitioning ? juce::String::fromUTF8("전환 중")
        : result.preparing ? juce::String::fromUTF8("준비 중")
        : result.needsUpdate ? juce::String::fromUTF8("갱신 필요")
        : ! result.hasInstalledFilters ? juce::String::fromUTF8("적용된 필터 없음")
        : result.bypassed ? juce::String::fromUTF8("재생에 쓰지 않음") : juce::String::fromUTF8("적용됨");
    if (result.playback == XtcPlayback::muted)
        result.detail = result.mutedReason;
    else if (result.waitingForBypass || result.transitioning || result.preparing || result.queued)
        result.detail = result.hasInstalledFilters
            ? juce::String::fromUTF8("새 필터가 준비될 때까지 현재 필터를 사용합니다.")
            : juce::String::fromUTF8("새 필터를 준비하고 있습니다.");
    else if (roomChanged)
        result.detail = juce::String::fromUTF8("스피커 보정이 바뀌었습니다. BRIR을 다시 측정하고 XTC를 생성하세요.");
    else if (result.needsUpdate)
        result.detail = result.trackingMode
            ? juce::String::fromUTF8("머리 추적 필터가 현재 설정과 다릅니다. XTC 생성을 누르세요.")
            : juce::String::fromUTF8("XTC 필터가 현재 설정과 다릅니다. XTC 생성을 누르세요.");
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
    playbackStateLabel.setBounds (design.removeFromTop (48)); design.removeFromTop (6);
    trackingHintLabel.setBounds ({});
    if (trackingHintLabel.isVisible())
    { trackingHintLabel.setBounds (design.removeFromTop (48)); design.removeFromTop (6); }
    generatorControls.setBounds (design.removeFromTop (generatorControls.getPreferredHeight (design.getWidth())));
    design.removeFromTop (8);
    auto generate = design.removeFromTop (34); design.removeFromTop (8);
    generateButton.setBounds (generate.removeFromLeft (150)); generate.removeFromLeft (8);
    cancelGenerateButton.setBounds (generate.removeFromLeft (120));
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

MainComponent::AnalysisInput MainComponent::installedAnalysis() const noexcept
{
    AnalysisInput input { {}, activeDesign, activeStaticFilters };
    if (activeDesignInputKind == DesignInputKind::personalized)
        input.measurement = activePersonalizedMeasurement;
    else if (activeDesignInputKind == DesignInputKind::sharedDummy)
        input.measurement = sharedDummyMeasurement;
    else if (activeDesignInputKind == DesignInputKind::headTrackedBundle
             || activeDesignInputKind == DesignInputKind::sharedTracking)
    {
        input.measurement = activeHeadTrackedMeasurement;
        input.trackingCell = audibleHeadTrackedCell;
    }
    return input;
}

const MainComponent::SceneAnalysis* MainComponent::findSceneAnalysis (const Scene& graph) const noexcept
{
    if (graph)
        for (const auto& entry : sceneAnalysis)
            if (entry.graph.lock() == graph)
                return &entry;
    return nullptr;
}

MainComponent::SceneAnalysis& MainComponent::rememberSceneAnalysis (const Scene& graph, const Scene& other)
{
    for (auto& entry : sceneAnalysis)
        if (entry.graph.lock() == graph)
            return entry;

    // The engine holds at most the accepted and the installed (warming) graph.
    auto& entry = sceneAnalysis[other && sceneAnalysis[0].graph.lock() == other ? 1 : 0];
    entry = {};
    entry.graph = graph;
    entry.active = installedAnalysis();
    return entry;
}

MainComponent::AnalysisInput MainComponent::analysisInput() const noexcept
{
    if (notifyingAnalysis) return *notifyingAnalysis;
    const auto accepted = audioEngine.getAcceptedSpatialState();
    const auto playback = getPlayback (accepted);
    if (playback == XtcPlayback::muted) return {};
    if (playback != XtcPlayback::notUsed)
        if (const auto* entry = findSceneAnalysis (accepted.graph))
            return entry->current (accepted.graph->trackingStats().appliedGeneration);
    return installedAnalysis();
}

std::shared_ptr<BrirData> MainComponent::getEffectiveMeasurementForAnalysis() const noexcept
{
    return analysisInput().measurement;
}

std::shared_ptr<adaptive::Design> MainComponent::getActiveDesign() const noexcept
{
    return analysisInput().design;
}

std::shared_ptr<DesignedFilterSet> MainComponent::getActiveStaticFilters() const noexcept
{
    return analysisInput().filters;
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

bool MainComponent::captureSystemPresetXtc (persistence::SystemPresetXtcState& destination, juce::String& error, bool forRollback, bool* busy) const
{
    error.clear();
    if (busy != nullptr) *busy = false;
    const bool tracking = isHeadTrackingModeSelected();
    const bool trackingFilter = tracking && audioEngine.hasActiveFilters();
    // A new filter with another delay waits until the user switches XTC off.
    const bool awaitsBypass = (pendingStaticDesignInstall != nullptr
            && pendingStaticDesignInstall->phase == PendingStaticInstallPhase::waitingForCleanBypass
            && pendingStaticDesignInstall->cleanBypassReason == PendingStaticCleanBypassReason::latencyChange)
        || (pendingCleanBypassHeadTrackedCell >= 0
            && pendingHeadTrackedCleanBypassReason == HeadTrackedCleanBypassReason::latencyChange);
    const bool working = designJobInFlight || autoDesignRefreshPending || startupAutoGeneratePending || startupBypassRestorePending
        || pendingHeadTrackedTransitionId != 0
        || (! awaitsBypass && (pendingStaticDesignInstall != nullptr || pendingCleanBypassHeadTrackedCell >= 0))
        || (trackingFilter && ! headTrackedBankStale && activeHeadTrackedBankGeneration != audibleHeadTrackedBankGeneration);
    // Opening a project locks the XTC page, so its copy cannot wait for a click there.
    if (working || (awaitsBypass && ! forRollback))
    {
        if (busy != nullptr) *busy = true;
        error = working ? juce::String::fromUTF8("XTC 필터를 준비하고 있습니다.")
            : juce::String::fromUTF8("새 XTC 필터의 지연이 달라 기존 필터를 유지하고 있습니다. XTC 우회를 눌러 새 필터로 바꾸세요.");
        return false;
    }
    const bool outdated = tracking ? trackingFilter && headTrackedBankStale : isStaticDesignOutdated() || awaitsBypass;
    if (outdated && ! forRollback)
    {
        error = tracking ? juce::String::fromUTF8("머리 추적 필터가 현재 설정과 다릅니다. XTC 생성을 누르고 끝난 뒤 다시 시도하세요.")
            : juce::String::fromUTF8("XTC 필터가 현재 설정과 다릅니다. XTC 생성을 누르고 끝난 뒤 다시 시도하세요.");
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
    const bool audibleBank = juce::isPositiveAndBelow (audibleHeadTrackedCell, (int) headTrackedBankSize)
        && headTrackedFilters[(size_t) audibleHeadTrackedCell] == activeStaticFilters;
    // A newer bank that never became audible has replaced the cells of the audible one.
    // The outdated copy only has to hold the audible filter, so every cell gets it.
    const bool holdsOneFilter = tracking && outdated && ! audibleBank;
    provenance.setProperty ("activeCell", ! activeStaticFilters ? -1 : ! tracking ? 0 : holdsOneFilter ? headTrackedCentreCell : audibleHeadTrackedCell);
    provenance.setProperty ("sourceSummary", activeDesignInputSummary);
    provenance.setProperty ("bankGeneration", juce::String (audibleHeadTrackedBankGeneration));
    provenance.setProperty ("designInputRevision", juce::String (designInputRevision));
    // Older projects only have one warning. Preserve it for older readers as well.
    provenance.setProperty ("roomCorrectionNeedsUpdate", staticRoom != RoomStatus::current || trackedRoom != RoomStatus::current);
    provenance.setProperty ("staticRoomNeedsMeasurement", staticRoom == RoomStatus::needsMeasurement);
    provenance.setProperty ("trackedRoomNeedsMeasurement", trackedRoom == RoomStatus::needsMeasurement);
    if (outdated) provenance.setProperty ("designOutdated", true);
    if (audioEngine.hasActiveFilters() != (activeStaticFilters != nullptr))
    {
        error = juce::String::fromUTF8("적용된 XTC 필터를 읽지 못했습니다. XTC 생성을 누르고 끝난 뒤 다시 시도하세요.");
        return false;
    }
    if (activeStaticFilters)
    {
        if (tracking)
        {
            if (! audibleBank && ! holdsOneFilter)
            {
                error = juce::String::fromUTF8("머리 추적 필터가 맞지 않습니다. XTC 생성을 누르고 끝난 뒤 다시 시도하세요.");
                return false;
            }
            for (size_t i = 0; i < headTrackedBankSize; ++i)
            {
                const auto& filter = holdsOneFilter ? activeStaticFilters : headTrackedFilters[i];
                if (!filter) { error = juce::String::fromUTF8("머리 추적 필터가 모두 준비되지 않았습니다. XTC 생성을 누르고 끝난 뒤 다시 시도하세요."); return false; }
                candidate.artifacts.push_back ({ "cell-" + juce::String ((int) i), -1.0 + (double) i * 0.5, *filter });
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
    sceneAnalysis = {};
    savedTrackingMetadata.reset();
    measurement.reset(); headTrackedBundle.reset(); sharedDummyMeasurement.reset();
    activePersonalizedMeasurement.reset(); activeHeadTrackedMeasurement.reset(); activeDesign.reset();
    activeStaticFilters.reset();
    activeDesignInputKind = DesignInputKind::none;
    activeDesignInputSummary = state.provenance.getProperty ("sourceSummary", {}).toString();
    const auto legacyWarning = state.provenance.getProperty ("roomCorrectionNeedsUpdate", false);
    const auto restoreRoom = [&] (const char* key)
    {
        return (bool) state.provenance.getProperty (key, legacyWarning)
            ? RoomStatus::needsMeasurement : RoomStatus::current;
    };
    staticRoom = restoreRoom ("staticRoomNeedsMeasurement");
    trackedRoom = restoreRoom ("trackedRoomNeedsMeasurement");
    staticDesignStale = false;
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
        const bool outdated = state.provenance.getProperty ("designOutdated", false);
        staticDesignStale = outdated && ! tracking;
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
            headTrackedBankStale = outdated;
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
    updateStatus (juce::String::fromUTF8("저장된 XTC 필터를 그대로 불러왔습니다."));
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
    cacheLoadCoordinator.roomCorrectionChanged (appStateStore.getBrirCacheFile(),
                                                appStateStore.getHeadTrackedBrirCacheFile());
    // The shared model does not depend on the speakers, but the kept measurements do.
    if (measurement || (activeStaticFilters && activeDesignInputKind == DesignInputKind::personalized))
        staticRoom = RoomStatus::needsMeasurement;
    if (headTrackedBundle || (activeStaticFilters && activeDesignInputKind == DesignInputKind::headTrackedBundle))
        trackedRoom = RoomStatus::needsMeasurement;
    refreshDisplayedStatusText();
}

void MainComponent::chooseMeasurementFile()
{
    measurementChooser = std::make_unique<juce::FileChooser> (juce::String::fromUTF8("BRIR WAV 가져오기"),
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
            updateStatus (juce::String::fromUTF8("BRIR을 불러오지 못했습니다. ") + result.error);
            return;
        }

        const auto sanity = analyseLoadedMeasurementSanity (*result.data);
        setMeasurement (std::move (result.data),
                        appendSanityToStatus (juce::String::fromUTF8("BRIR을 불러왔습니다. XTC 필터를 계산합니다."),
                                              sanity));
    });
}

void MainComponent::chooseHeadTrackedBundleFile()
{
    measurementChooser = std::make_unique<juce::FileChooser> (
        juce::String::fromUTF8("BRIR 묶음 가져오기"),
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
            updateStatus (juce::String::fromUTF8("BRIR 묶음을 불러오지 못했습니다. ") + result.error);
            return;
        }

        auto status = juce::String::fromUTF8("BRIR 묶음을 불러왔습니다. 다섯 위치의 필터를 계산합니다.");
        const auto cacheFile = appStateStore.getHeadTrackedBrirCacheFile();
        if (file != cacheFile)
        {
            juce::String cacheError;
            if (! HeadTrackedBrirBundleSerializer::save (
                    cacheFile, *result.bundle, cacheError))
                status << juce::String::fromUTF8("\n앱에 보관하지 못했습니다. ") << cacheError;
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
            updateStatus (juce::String::fromUTF8("먼저 XTC 생성을 누른 뒤 내보내세요."));
            return;
        }
        auto buildResult = shared_dummy_head::buildSharedDummyHeadBrir (sharedDummyHeadSettings);
        if (! buildResult)
        {
            updateStatus (juce::String::fromUTF8("공유 HRIR을 내보내지 못했습니다. ") + buildResult.error);
            return;
        }

        measurementToExport = std::move (buildResult.measurement);
    }

    launchExport (juce::String::fromUTF8("현재 공유 HRIR 내보내기"),
                  buildTimestampedSharedHrirFile (appStateStore.getSharedBrirDirectory()),
                  [safe = juce::Component::SafePointer<MainComponent> (this), measurementToExport] (const juce::File& chosen)
                  {
                      if (safe == nullptr) return;
                      juce::String error;
                      if (measurementToExport->saveToWavFile (normaliseWavExportTarget (chosen), safe->audioEngine.getFormatManager(), error))
                          safe->updateStatus (juce::String::fromUTF8("공유 HRIR을 내보냈습니다."));
                      else
                          safe->updateStatus (juce::String::fromUTF8("공유 HRIR을 내보내지 못했습니다. ") + error);
                  });
}

void MainComponent::launchExport (const juce::String& title, const juce::File& initialFile, ExportAction save)
{
    if (exportChooser != nullptr)
        return;
    exportChooser = std::make_unique<juce::FileChooser> (title, initialFile, "*.wav");
    exportChooser->launchAsync (juce::FileBrowserComponent::saveMode
                                | juce::FileBrowserComponent::canSelectFiles
                                | juce::FileBrowserComponent::warnAboutOverwriting,
                                [safe = juce::Component::SafePointer<MainComponent> (this), save = std::move (save)] (const juce::FileChooser& chooser)
                                {
                                    if (safe != nullptr) safe->finishExport (chooser.getResult(), save);
                                });
}

void MainComponent::finishExport (const juce::File& chosen, const ExportAction& save)
{
    // The chooser that calls this must outlive its callback.
    juce::MessageManager::callAsync ([safe = juce::Component::SafePointer<MainComponent> (this)]
    {
        if (safe != nullptr) safe->exportChooser.reset();
    });
    if (chosen != juce::File())
        save (chosen);
}

void MainComponent::exportInstalledFilters()
{
    if(exportChooser)return;
    persistence::SystemPresetXtcState snapshot;juce::String error;bool busy=false;
    if(!captureSystemPresetXtc(snapshot,error,false,&busy)||snapshot.artifacts.empty())
    {
        if(busy)error<<juce::String::fromUTF8(" 끝난 뒤 다시 시도하세요.");
        updateStatus(error.isEmpty()?juce::String::fromUTF8("적용된 필터가 없습니다. 먼저 XTC 생성을 누르세요."):error);return;
    }
    const int cell=snapshot.artifacts.size()==5?(int)snapshot.provenance.getProperty("activeCell",2):0;
    if(!juce::isPositiveAndBelow(cell,(int)snapshot.artifacts.size()))return;
    auto exact=std::make_shared<const DesignedFilterSet>(std::move(snapshot.artifacts[(size_t)cell].filters));
    launchExport(juce::String::fromUTF8("4채널 XTC FIR 내보내기"),
        appStateStore.getSharedFilterDirectory().getChildFile("XTC-FLL-FLR-FRL-FRR.wav"),
        [safe=juce::Component::SafePointer<MainComponent>(this),exact](const juce::File& selected)
        {
            if(!safe)return;
            const auto file=selected.withFileExtension("wav");
            safe->updateStatus(juce::String::fromUTF8("XTC FIR을 저장하고 확인하는 중입니다."));
            safe->cacheLoadPool.addJob([safe,exact,file]
            {
                juce::String why;const bool ok=exportXtcFilterWav(file,*exact,why);
                juce::MessageManager::callAsync([safe,ok,why,file]
                {if(safe)safe->updateStatus(ok?juce::String::fromUTF8("XTC FIR을 저장했습니다: ")+file.getFullPathName():juce::String::fromUTF8("XTC FIR을 저장하지 못했습니다. ")+why);});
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
        updateStatus (juce::String::fromUTF8("저장된 XTC 필터를 그대로 사용합니다. 다시 계산하려면 먼저 BRIR을 가져오세요."));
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
        updateStatus (juce::String::fromUTF8("XTC 필터를 최신 설정으로 다시 계산합니다."));
        return;
    }

    if (! supersedePendingStaticDesignInstall())
    {
        autoDesignRefreshPending = true;
        lastDesignSettingsChangeMs = 0;
        updateStatus (
            juce::String::fromUTF8("필터 전환이 끝나면 최신 설정으로 계산합니다."));
        return;
    }

    // A direct Generate action supersedes any debounced refresh for the same
    // current UI state, so it must not leave a redundant timer request behind.
    autoDesignRefreshPending = false;
    if (! generation::publicStereoSupported (generatorControls.getSettings()))
    {
        // A filter of the previous source or mode must not become audible again.
        if (startupAutoGeneratePending || startupBypassRestorePending)
            discardInstalledDesign();
        updateStatus (juce::String::fromUTF8("저장된 필터 생성기를 이 버전에서 쓸 수 없습니다. 필터 생성기를 다시 고르세요."));
        notifyAnalysisStateChanged();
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
    designStartedMs = juce::Time::getMillisecondCounter();
    updateStatus (isHeadTrackingModeSelected()
                      ? juce::String::fromUTF8("다섯 위치의 XTC 필터를 계산하고 있습니다.")
                      : juce::String::fromUTF8("XTC 필터를 계산하고 있습니다."));

    if (inputKind == DesignInputKind::none)
    {
        designJobInFlight = false;
        audioEngine.setSpeakerOutputSuppressed (false);
        startupAutoGeneratePending = false;
        startupBypassRestorePending = false;
        updateStatus (isHeadTrackingModeSelected()
                          ? juce::String::fromUTF8("BRIR 묶음을 먼저 가져오세요.")
                          : juce::String::fromUTF8("BRIR WAV를 먼저 가져오세요."));
        return;
    }

    if (inputKind == DesignInputKind::headTrackedBundle
        || inputKind == DesignInputKind::sharedTracking)
    {
        headTrackedBankCurrentBeforeDesign = ! headTrackedBankStale;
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
        lastHeadModelItdAttempt = describeItdReport (design->headModelItdReport);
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
            audioEngine.setXtcBypassed (true);
            discardInstalledDesign();
        }
        updateStatus (designFailureText (error));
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
    pendingStaticDesignInstall->protectedInstall = ! preserveAuditionState;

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
        updateStatus (juce::String::fromUTF8("새 필터를 준비하지 못해 기존 필터를 유지합니다. XTC 생성을 다시 누르세요."));
        return;
    }

    if (pending.protectedInstall)
    {
        // Startup and mode-contract changes are protected by output
        // suppression and deliberately use the normal staged install. Same-mode
        // regeneration below must keep the old FIR audible instead.
        const auto result = installProtectedFilters (pending.prepared, pending.startBypassed);
        if (result == AudioEngine::ActiveStaticFilterInstallResult::transitionBusy)
        {
            updatePendingStatus (juce::String::fromUTF8("재생 전환이 끝나면 새 XTC 필터를 적용합니다."));
            return;
        }
        if (result != AudioEngine::ActiveStaticFilterInstallResult::installed)
        {
            pendingStaticDesignInstall.reset();
            requestDesign();
            return;
        }
        pending.prepared.reset();
        commitPendingStaticDesignInstall();
        return;
    }

    if (pending.phase == PendingStaticInstallPhase::waitingForCleanBypass
        && pending.cleanBypassReason != PendingStaticCleanBypassReason::none
        && (! audioEngine.isXtcBypassed()
            || ! audioEngine.isStaticXtcBypassSettled()))
    {
        const auto waitMessage = pending.cleanBypassReason
                       == PendingStaticCleanBypassReason::latencyChange
                   ? juce::String::fromUTF8("새 필터의 지연이 달라 기존 필터를 유지합니다. XTC 우회를 누르면 새 필터로 바꿉니다.")
                   : juce::String::fromUTF8("우회 전환이 끝나면 새 필터를 적용합니다.");
        updatePendingStatus (waitMessage);
        return;
    }

    const auto startBypassed = audioEngine.isXtcBypassed();
    auto transitionId = std::uint64_t {};
    const auto installResult =
        installReplacementFilters (pending.prepared, startBypassed, transitionId);
    if (installResult
        == AudioEngine::ActiveStaticFilterInstallResult::transitionBusy)
    {
        pending.phase = PendingStaticInstallPhase::waitingForTransitionSlot;
        updatePendingStatus (
            juce::String::fromUTF8("재생 전환이 끝나면 새 XTC 필터를 적용합니다."));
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
            juce::String::fromUTF8("우회 전환이 끝나면 새 필터를 적용합니다."));
        return;
    }
    if (installResult
        == AudioEngine::ActiveStaticFilterInstallResult::latencyMismatch)
    {
        pending.phase = PendingStaticInstallPhase::waitingForCleanBypass;
        pending.cleanBypassReason =
            PendingStaticCleanBypassReason::latencyChange;
        updatePendingStatus (
            juce::String::fromUTF8("새 필터의 지연이 달라 기존 필터를 유지합니다. XTC 우회를 누르면 새 필터로 바꿉니다."));
        return;
    }
    if (installResult != AudioEngine::ActiveStaticFilterInstallResult::installed)
    {
        pendingStaticDesignInstall.reset();
        requestDesign();
        return;
    }

    pending.prepared.reset();
    if (transitionId != 0)
    {
        pending.phase = PendingStaticInstallPhase::transitioning;
        pending.transitionId = transitionId;
        updateStatus (
            juce::String::fromUTF8("새 XTC 필터로 전환하고 있습니다."));
        return;
    }

    commitPendingStaticDesignInstall();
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
                juce::String::fromUTF8("필터 전환이 취소되어 최신 설정으로 다시 계산합니다."));
        }
        return;
    }

    const auto completedRequestWasCurrent = xtc_mode::acceptsDesignResult (
        pendingStaticDesignInstall->request,
        getCurrentDesignRequestToken());
    commitPendingStaticDesignInstall();
    if (! completedRequestWasCurrent)
    {
        autoDesignRefreshPending = true;
        lastDesignSettingsChangeMs = 0;
        updateStatus (
            juce::String::fromUTF8("최신 설정으로 다시 계산합니다."));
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

void MainComponent::commitPendingStaticDesignInstall()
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
    if (completedRequestIsCurrent && activeDesignInputKind == DesignInputKind::personalized
        && staticRoom == RoomStatus::needsDesign)
        staticRoom = RoomStatus::current;
    if (completedRequestIsCurrent)
    {
        audioEngine.setSpeakerOutputSuppressed (false);
        startupAutoGeneratePending = false;
        startupBypassRestorePending = false;
        staticDesignStale = false;
    }
    refreshBypassButton();

    auto statusText = juce::String::fromUTF8("XTC 필터를 적용했습니다.\n방식: ") + modeBox.getText()
                    + "\n\n" + designDetails (*activeDesign);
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
            updateStatus (juce::String::fromUTF8("필터 전환이 끝나면 최신 설정으로 다시 계산합니다."));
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
                    << describeItdReport (designs[cell]->headModelItdReport) << "\n";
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
            error = juce::String::fromUTF8("다섯 위치 중 일부를 계산하지 못했습니다.");
    }

    if (error.isNotEmpty())
    {
        const auto protectedContractTransition = startupAutoGeneratePending
                                              || startupBypassRestorePending;
        headTrackedBankStale = true;
        if (protectedContractTransition)
        {
            audioEngine.setXtcBypassed (true);
            discardInstalledDesign();
        }
        updateStatus (designFailureText (error));
        updateHeadTrackedRuntimeStatus (
            protectedContractTransition
                ? juce::String::fromUTF8("추적 필터를 만들지 못했습니다. XTC 페이지에서 원인을 확인하세요.")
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
        ? installReplacementFilters (centrePrepared, startBypassed, transitionId)
        : installProtectedFilters (centrePrepared, startBypassed);
    if (installResult != AudioEngine::ActiveStaticFilterInstallResult::installed)
    {
        if (installResult
            == AudioEngine::ActiveStaticFilterInstallResult::transitionBusy)
        {
            headTrackedPreparedInstalls[(size_t) headTrackedCentreCell] =
                std::move (centrePrepared);
            updateStatus (
                juce::String::fromUTF8("재생 전환이 끝나면 새 XTC 필터를 적용합니다."));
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
            juce::String::fromUTF8("출력 장치가 바뀌어 필터를 다시 준비합니다."));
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
            juce::String::fromUTF8("새 XTC 필터로 전환하고 있습니다.")
            + (interpolationSummary.isNotEmpty()
                   ? "\n" + interpolationSummary
                   : juce::String()));
        updateHeadTrackedRuntimeStatus (
            "Holding the current filter; warmed transition to the regenerated C filter is in progress.");
        return;
    }

    commitHeadTrackedCell (headTrackedCentreCell, activeHeadTrackedBankGeneration);
    if (interpolationSummary.isNotEmpty())
        updateStatus (baseStatusText + "\n\n" + interpolationSummary);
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
        updateStatus (juce::String::fromUTF8("우회 전환이 끝나면 새 필터를 적용합니다."));
        updateHeadTrackedRuntimeStatus ("Holding the current FIR until clean bypass is reached.");
        return;
    }

    updateStatus (
        juce::String::fromUTF8("새 필터의 지연이 달라 기존 필터를 유지합니다. XTC 우회를 누르면 새 필터로 바꿉니다."));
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

    if (headTrackedFilters[(size_t) cellIndex] == nullptr)
    {
        updateHeadTrackedRuntimeStatus ("Prepared filter unavailable; holding the current FIR.");
        return;
    }
    const auto startBypassed = audioEngine.isXtcBypassed();

    auto transitionId = std::uint64_t {};
    const auto installResult = initialCentreInstall
        ? installProtectedFilters (prepared, startBypassed)
        : installReplacementFilters (prepared, startBypassed, transitionId);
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

    commitHeadTrackedCell (cellIndex, activeHeadTrackedBankGeneration);
    updateHeadTrackedRuntimeStatus (
        "Active filter " + headTrackedCellName (cellIndex)
        + (startBypassed ? " (XTC bypassed)." : "; warmed old-to-new FIR transition requested."));
    notifyAnalysisStateChanged();
}

void MainComponent::commitHeadTrackedCell (int cellIndex, int bankGeneration)
{
    const bool newBank = audibleHeadTrackedBankGeneration != bankGeneration;
    audibleHeadTrackedCell = cellIndex;
    audibleHeadTrackedBankGeneration = bankGeneration;
    activeHeadTrackedMeasurement = headTrackedMeasurements[(size_t) cellIndex];
    activeDesignInputKind = isSharedTrackingModeSelected()
        ? DesignInputKind::sharedTracking : DesignInputKind::headTrackedBundle;
    activeDesignInputSummary = isSharedTrackingModeSelected()
        ? juce::String::fromUTF8("공유 모델에서 계산한 다섯 위치의 응답")
        : juce::String::fromUTF8("좌우 위치별로 측정한 BRIR 묶음");
    activeDesign = headTrackedDesigns[(size_t) cellIndex];
    activeStaticFilters = headTrackedFilters[(size_t) cellIndex];
    if (newBank && activeDesignInputKind == DesignInputKind::headTrackedBundle
        && trackedRoom == RoomStatus::needsDesign)
        trackedRoom = RoomStatus::current;
    audioEngine.setSpeakerOutputSuppressed (false);
    startupAutoGeneratePending = false;
    startupBypassRestorePending = false;
    refreshBypassButton();
    queueHeadTrackedAnchorPreparation (cellIndex);
    if (newBank)
        updateStatus (juce::String::fromUTF8("다섯 위치의 XTC 필터를 적용했습니다.\n청취 중앙에서 정면을 보고 중앙 맞추기를 누르세요.")
            + (activeDesign != nullptr ? "\n\n" + designDetails (*activeDesign) : juce::String()));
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

    commitHeadTrackedCell (completedCell, completedBankGeneration);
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
        &&!startupAutoGeneratePending&&!startupBypassRestorePending;
    if(bankUsable)
    {
        target=selectScenePhysicalCell(tracker,detail);
        if(juce::isPositiveAndBelow(target,(int)headTrackedBankSize))coefficients=headTrackedSceneCoefficients[(size_t)target];
    }
    else
    {state.needsPrime=true;detail=bound?"Physical C is held; bank tracking is off, stale or preparing.":"Physical C is held; this Scene seed does not match the current five-cell bank.";}
    // Get the accepted ID (including duplicate poses) and the decoder's two
    // boundaries together. Only the latest request can still commit afterwards.
    spatial::TrackedBrirField::TrackingStats stats;
    bool submitted;
    {
        const juce::ScopedLock lock (audioEngine.getDeviceManager().getAudioCallbackLock());
        submitted = audioEngine.enqueueScenePhysicalListener (graph, state.rotation, coefficients);
        if (submitted) stats = graph->trackingStats();
    }
    if (submitted)
    {
        if (coefficients) state.requestedCell = target;
        recordSceneRequest (graph, stats, coefficients ? target : -1);
    }
    updateHeadTrackedRuntimeStatus(detail+" World-locked field rotation is independent of C availability.");
}

void MainComponent::recordSceneRequest (const Scene& graph, const spatial::TrackedBrirField::TrackingStats& stats,
                                        int target)
{
    if (target < 0 && ! findSceneAnalysis (graph)) return;
    auto& entry = rememberSceneAnalysis (graph, audioEngine.getAcceptedSpatialState().graph);
    if (stats.requested == entry.queuedGeneration) return;

    entry.active = entry.current (stats.appliedGeneration);
    entry.committed = entry.current (stats.committedGeneration);
    entry.committedGeneration = stats.committedGeneration;
    // Rotation-only requests retain the last accepted physical cell.
    if (target >= 0)
    {
        const auto cell = (size_t) target;
        entry.queued = { headTrackedMeasurements[cell], headTrackedDesigns[cell], headTrackedFilters[cell], target };
    }
    entry.queuedGeneration = stats.requested;
}

void MainComponent::enqueueSceneListenerPose (const spatial::ListenerPose& pose, const Scene& audible)
{
    // During warmup the engine also forwards rotations to the previous graph.
    // Its physical cell is unchanged, but the decoder can accept a new ID.
    spatial::TrackedBrirField::TrackingStats stats;
    {
        const juce::ScopedLock lock (audioEngine.getDeviceManager().getAudioCallbackLock());
        audioEngine.enqueueSceneListenerPose (pose);
        if (! audible || ! audible->design().trackedField || ! audible->design().physicalXtc) return;
        stats = audible->trackingStats();
    }
    recordSceneRequest (audible, stats, -1);
}

void MainComponent::updateHeadTrackedRuntime()
{
    if (audioEngine.isSystemPresetTransactionActive()) return;
    // A bank that finished during a renderer transition still waits for its centre filter.
    if (isHeadTrackingModeSelected() && ! headTrackedBankStale && activeHeadTrackedBankGeneration > 0
        && audibleHeadTrackedBankGeneration != activeHeadTrackedBankGeneration && pendingHeadTrackedTransitionId == 0)
        requestHeadTrackedAnchor (headTrackedCentreCell, true);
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
            {enqueueSceneListenerPose(*pose,audible);updateHeadTrackedRuntimeStatus("Pose-adaptive Stereo XTC: rotation + estimated head-centre translation; current H and current C are published together.");}
            else updateHeadTrackedRuntimeStatus("Pose-adaptive Stereo XTC holds the last valid filters: fresh pose, Recenter, webcam estimated-width scale and stable negative-depth PnP are required; range +/-15 cm.");
            return;
        }
        if(graph->design().trackedField)
        {
            const auto tracker=headTrackingService.snapshot();
            if(graph->design().physicalXtc)updateScenePhysicalTracking(graph,tracker);
            else if(const auto rotation=head_tracking::sceneListenerRotation(tracker,sharedTrackingSettings.yawDirectionSign))enqueueSceneListenerPose({*rotation},audible);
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
    clearHeadTrackedDesignBank();
    discardInstalledDesign();
    updateStatus (juce::String::fromUTF8("XTC 필터를 지웠습니다. 다시 만들려면 XTC 생성을 누르세요."));
    notifyAnalysisStateChanged();
}

void MainComponent::discardInstalledDesign()
{
    activePersonalizedMeasurement.reset();
    activeHeadTrackedMeasurement.reset();
    activeDesign.reset();
    activeStaticFilters.reset();
    staticDesignStale = false;
    activeDesignInputKind = DesignInputKind::none;
    activeDesignInputSummary.clear();
    sceneAnalysis = {};
    audioEngine.clearFilters();
    audioEngine.setSpeakerOutputSuppressed (false);
    startupAutoGeneratePending = false;
    startupBypassRestorePending = false;
}

bool MainComponent::isDesignRunning() const
{
    return autoDesignRefreshPending || pendingStaticDesignInstall != nullptr
        || (designJobInFlight && ! designCancellation->load (std::memory_order_relaxed));
}

void MainComponent::cancelDesign()
{
    if (! supersedePendingStaticDesignInstall())
        return; // The new filter is already audible.
    invalidateInFlightDesignJob();
    autoDesignRefreshPending = false;
    // The installed filter belongs to the previous source or mode here.
    if (startupAutoGeneratePending || startupBypassRestorePending)
    {
        clearHeadTrackedDesignBank();
        discardInstalledDesign();
        updateStatus (juce::String::fromUTF8("생성을 취소했습니다. 다시 만들려면 XTC 생성을 누르세요."));
        notifyAnalysisStateChanged();
        return;
    }
    if (headTrackedBankCurrentBeforeDesign)
        headTrackedBankStale = false;
    headTrackedBankCurrentBeforeDesign = false;
    updateStatus (activeStaticFilters != nullptr
        ? juce::String::fromUTF8("생성을 취소했습니다. 적용된 필터는 그대로입니다.")
        : juce::String::fromUTF8("생성을 취소했습니다. 다시 만들려면 XTC 생성을 누르세요."));
}

juce::String MainComponent::designFailureText (const juce::String& reason) const
{
    const auto kind = getCurrentDesignInputKind();
    const auto rate = kind == DesignInputKind::personalized ? measurement->getSampleRate()
                    : kind == DesignInputKind::headTrackedBundle ? headTrackedBundle->sampleRate : 48000.0;
    auto text = juce::String::fromUTF8("XTC 필터를 생성하지 못했습니다. ");
    if (rate != 48000.0)
        text << juce::String::fromUTF8("이 BRIR은 ") << juce::String (rate, 0)
             << juce::String::fromUTF8(" Hz입니다. 48000 Hz로 측정한 BRIR을 가져오세요.");
    else if (reason.isNotEmpty())
        text << juce::String::fromUTF8("원인: ") << reason;
    else
        text << juce::String::fromUTF8("설정을 바꾸거나 BRIR을 다시 가져온 뒤 XTC 생성을 누르세요.");
    return text;
}

AudioEngine::ActiveStaticFilterInstallResult MainComponent::installProtectedFilters (
    const std::shared_ptr<AudioEngine::PreparedStaticFilterInstall>& prepared, bool startBypassed)
{
    if (audioEngine.installPreparedStaticFilters (prepared, startBypassed))
    {
        sceneAnalysis = {};
        return AudioEngine::ActiveStaticFilterInstallResult::installed;
    }
    // The engine also refuses while it exchanges the renderer. The filter stays usable then.
    return audioEngine.isSpatialModeTransitionActive()
        ? AudioEngine::ActiveStaticFilterInstallResult::transitionBusy
        : AudioEngine::ActiveStaticFilterInstallResult::geometryChanged;
}

AudioEngine::ActiveStaticFilterInstallResult MainComponent::installReplacementFilters (
    const std::shared_ptr<AudioEngine::PreparedStaticFilterInstall>& prepared, bool startBypassed, std::uint64_t& transitionId)
{
    // AudioEngine decides retention against its installed graph, which can
    // already be B while the accepted (still audible) graph is A.
    const auto graph = audioEngine.getSpatialGraph();
    const auto accepted = audioEngine.getAcceptedSpatialState().graph;
    const auto previous = audioEngine.getRendererXtcCoefficients();
    const auto* existing = findSceneAnalysis (graph);
    const bool keep = graph && graph->design().sceneGraph && graph->design().physicalXtc
        && (graph->design().physicalXtc == previous || (existing && existing->retained))
        && audioEngine.isSpeakerModeActive() && startBypassed == audioEngine.isXtcBypassed()
        && ! audioEngine.isSystemPresetTransactionActive() && ! audioEngine.isSystemPresetMuteSettled()
        && ! startupAutoGeneratePending && ! startupBypassRestorePending;
    const auto result = audioEngine.installPreparedStaticFiltersWithActiveCrossfade (prepared, startBypassed, transitionId);
    if (result == AudioEngine::ActiveStaticFilterInstallResult::installed)
    {
        if (! keep)
            sceneAnalysis = {};
        else
        {
            rememberSceneAnalysis (graph, accepted).retained = true;
            if (accepted && accepted != graph && accepted->design().physicalXtc == previous)
                rememberSceneAnalysis (accepted, graph).retained = true;
        }
    }
    return result;
}

XtcPlayback MainComponent::getPlayback() const
{
    return getPlayback (audioEngine.getAcceptedSpatialState());
}

XtcPlayback MainComponent::getPlayback (const AudioEngine::AcceptedSpatialState& accepted) const
{
    if (accepted.graph == nullptr || ! accepted.graph->design().sceneGraph)
        return audioEngine.hasActiveFilters() && ! audioEngine.isXtcBypassed()
            && (accepted.graph == nullptr || accepted.graph->design().configuration.rawBrirPlayback)
            ? XtcPlayback::playing : XtcPlayback::notUsed;
    const auto& design = accepted.graph->design();
    if (! accepted.spatialEnabled || ! spatial::rendererUsesXtc (design.configuration))
        return XtcPlayback::notUsed;
    if (startupAutoGeneratePending || startupBypassRestorePending)
        return XtcPlayback::muted;
    if (design.physicalXtc == nullptr || design.physicalXtc == audioEngine.getRendererXtcCoefficients())
        return XtcPlayback::playing;
    const auto* entry = findSceneAnalysis (accepted.graph);
    return entry && entry->retained ? XtcPlayback::retained : XtcPlayback::muted;
}

juce::String MainComponent::mutedReason (XtcPlayback playback) const
{
    if (playback != XtcPlayback::muted)
        return {};
    const auto muted = juce::String::fromUTF8("스피커 출력 음소거 중 · ");
    if (isDesignRunning() || startupAutoGeneratePending || startupBypassRestorePending)
        return muted + juce::String::fromUTF8("새 XTC 필터가 준비되면 자동으로 다시 들립니다.");
    if (audioEngine.hasActiveFilters())
        return muted + juce::String::fromUTF8("새 XTC 필터를 재생에 반영하고 있습니다. 계속 조용하면 재생 구성에서 다시 적용하세요.");
    if (getCurrentDesignInputKind() == DesignInputKind::none)
        return muted + (isHeadTrackingModeSelected()
            ? juce::String::fromUTF8("BRIR 묶음을 가져오거나, 재생 구성에서 XTC를 쓰지 않는 방식을 고르세요.")
            : juce::String::fromUTF8("BRIR WAV를 가져오거나, 재생 구성에서 XTC를 쓰지 않는 방식을 고르세요."));
    return muted + juce::String::fromUTF8("XTC 생성을 누르거나, 재생 구성에서 XTC를 쓰지 않는 방식을 고르세요.");
}

juce::String MainComponent::trackingHintText() const
{
    const auto graph = audioEngine.getAcceptedSpatialState().graph;
    if (graph == nullptr)
        return juce::String::fromUTF8("재생을 시작하면 머리 움직임을 필터에 쓰는지 여기에 표시합니다.");
    const auto& design = graph->design();
    const auto& configuration = design.configuration;
    if (design.trackedStereo || (design.trackedField && design.physicalXtc))
        return juce::String::fromUTF8("머리 움직임에 맞춰 XTC 필터를 바꿉니다. ")
            + head_tracking::trackingStatusText (headTrackedRuntimeStatus);
    if (! spatial::rendererUsesXtc (configuration))
        return juce::String::fromUTF8("현재 재생 방식은 XTC를 쓰지 않습니다. 머리 추적 필터는 소리에 반영되지 않습니다.");
    return playbackModeName (configuration)
        + juce::String::fromUTF8(" 방식은 머리를 따라가지 않고 중앙 필터를 씁니다. 따라가려면 공간 구성에서 '모델 BRIR + 회전 머리 추적'을 켜세요.");
}

bool MainComponent::usesMeasuredSource() const noexcept
{
    return ! isSharedDummyStaticModeSelected() && ! isSharedTrackingModeSelected();
}

bool MainComponent::measuredSourceOutdated() const noexcept
{
    return usesMeasuredSource() && (isHeadTrackingModeSelected() ? trackedRoom : staticRoom) != RoomStatus::current;
}

bool MainComponent::usesManualRace() const
{
    const auto settings = generatorControls.getSettings();
    return settings.kind == generation::GeneratorKind::race && settings.raceModel == generation::RaceModel::manual;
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
                                    bool autoGenerateDesign,
                                    bool measuredForCurrentRoom)
{
    const auto previousInputKind = getCurrentDesignInputKind();
    measurement = std::move (nextMeasurement);
    lastHeadModelItdAttempt.clear();
    const auto affectsCurrentDesign = xtc_mode::sourceUpdateAffectsCurrentDesign (
                                          previousInputKind,
                                          DesignInputKind::personalized)
        || xtc_mode::sourceUpdateAffectsCurrentDesign (
               getCurrentDesignInputKind(), DesignInputKind::personalized);
    if (! measuredForCurrentRoom)
        staticRoom = RoomStatus::needsMeasurement;
    else if (measurement && staticRoom == RoomStatus::needsMeasurement)
        staticRoom = RoomStatus::needsDesign;
    // A source of another mode cannot recalculate the saved filters, so they stay valid.
    if (affectsCurrentDesign)
    {
        restoredSystemPresetArtifacts = false;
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
    bool autoGenerateDesign,
    bool measuredForCurrentRoom)
{
    const auto previousInputKind = getCurrentDesignInputKind();
    headTrackedBundle = std::move (nextBundle);
    savedTrackingMetadata.reset();
    lastHeadModelItdAttempt.clear();
    const auto affectsCurrentDesign = xtc_mode::sourceUpdateAffectsCurrentDesign (
                                          previousInputKind,
                                          DesignInputKind::headTrackedBundle)
        || xtc_mode::sourceUpdateAffectsCurrentDesign (
               getCurrentDesignInputKind(), DesignInputKind::headTrackedBundle);
    if (! measuredForCurrentRoom)
        trackedRoom = RoomStatus::needsMeasurement;
    else if (headTrackedBundle && trackedRoom == RoomStatus::needsMeasurement)
        trackedRoom = RoomStatus::needsDesign;
    if (affectsCurrentDesign)
    {
        restoredSystemPresetArtifacts = false;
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
    const bool unused = usesManualRace() || generation::isResearchXtc (generatorControls.getSettings().kind);
    auto itdText = unused ? juce::String::fromUTF8("이 생성기에는 ITD 보정을 적용하지 않습니다.")
                          : juce::String::fromUTF8("ITD 보정이 꺼져 있습니다. 측정한 BRIR을 그대로 사용합니다.");
    if (! unused && headModelItdToggle.getToggleState())
        itdText = lastHeadModelItdAttempt.isNotEmpty() ? lastHeadModelItdAttempt
            : juce::String::fromUTF8("ITD 모델 설정에서 귀 간격과 스피커 배치를 확인하세요. 필터를 생성하면 결과를 표시합니다.");
    if (headModelItdReportEditor.getText() != itdText)
        ui::setStyledEditorText (headModelItdReportEditor, itdText, juce::FontOptions (16.0f));
    itdSummaryLabel.setText (unused ? itdText : !headModelItdToggle.getToggleState() ? juce::String::fromUTF8("끔") : lastHeadModelItdAttempt.isEmpty()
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

    const auto sharedModel = [this]
    {
        const auto& s = sharedTrackingSettings;
        auto text = s.acousticModel == 2 ? juce::String::fromUTF8("공유 모델: Geometry + 5128")
                  : s.acousticModel == 1 ? juce::String::fromUTF8("공유 모델: 해석적 구형 모델 (실험)")
                                         : juce::String::fromUTF8("공유 모델: 5128 + 치수 오프셋");
        return text + juce::String::fromUTF8("\n귀 간격 ") + juce::String (s.earSpacingCm, 1)
            + juce::String::fromUTF8(" cm · 스피커 간격 ") + juce::String (s.speakerSpacingCm, 1)
            + juce::String::fromUTF8(" cm · 거리 ") + juce::String (s.acousticModel == 2 ? s.speakerDistanceCm : s.listeningDistanceCm, 1) + " cm";
    };
    const auto conditioning = generation::isResearchXtc (generatorControls.getSettings().kind)
            ? juce::String::fromUTF8("\n설계: 전체 응답을 사용합니다. ITD 보정은 적용하지 않습니다.")
        : usesManualRace() ? juce::String::fromUTF8("\n설계: 수동 RACE에 입력한 값만 사용합니다. 응답, 시간 창, ITD 보정은 필터를 바꾸지 않습니다.")
        : juce::String::fromUTF8("\n설계: 시간 창 ") + juce::String (designTimeWindowSlider.getValue(), 1) + " ms"
            + (usesSharedSource() ? juce::String() : headModelItdToggle.getToggleState()
                ? juce::String::fromUTF8(" · 머리 모델 ITD 보정 켬") : juce::String::fromUTF8(" · 머리 모델 ITD 보정 끔"));

    if (isSharedTrackingModeSelected())
    {
        const auto summary = sharedModel() + conditioning
            + juce::String::fromUTF8("\n선택한 축을 따라 다섯 위치의 필터를 만듭니다."
                                     "\n장치·환경 설정 > 머리 추적 입력에서 추적을 켠 뒤 중앙 맞추기를 누르세요."
                                     "\n좌우 이동은 거리 보정이 필요합니다. 신호가 끊기거나 범위를 벗어나면 현재 필터를 유지합니다.")
            + juce::String::fromUTF8("\n\n모델 상세\n") + shared_dummy_head::describeSharedTrackingSettings (sharedTrackingSettings);
        ui::setStyledEditorText (measurementSummaryEditor, summary, juce::FontOptions (16.0f));
        return;
    }
    if (isSharedDummyStaticModeSelected())
    {
        auto summary = (sharedTrackingSettings.acousticModel == 0
                ? juce::String::fromUTF8("공유 모델: 내장 더미 헤드 응답\n스피커 방향 ") + juce::String (sharedDummyHeadSettings.ipsilateralAngleDeg)
                    + juce::String::fromUTF8("° · 고도 ") + juce::String (sharedDummyHeadSettings.elevationAngleDeg) + juce::String::fromUTF8("°")
                : sharedModel())
            + conditioning + juce::String::fromUTF8("\n청취 중앙에 고정한 필터입니다. 머리 움직임을 따라가지 않습니다.");
        if (measurement != nullptr)
            summary << juce::String::fromUTF8("\n불러온 개인 측정 BRIR은 따로 보관하고 있습니다.");
        summary << (activeDesignInputSummary.isNotEmpty()
                ? juce::String::fromUTF8("\n\n적용된 필터의 소스\n") + activeDesignInputSummary
                : juce::String::fromUTF8("\n\n모델 상세\n") + (sharedTrackingSettings.acousticModel == 0 ? shared_dummy_head::describeSharedDummyHeadSettings (sharedDummyHeadSettings)
                                                              : shared_dummy_head::describeSharedTrackingSettings (sharedTrackingSettings)));
        ui::setStyledEditorText (measurementSummaryEditor, summary, juce::FontOptions (16.0f));
        return;
    }

    if (isHeadTrackingModeSelected())
    {
        if (headTrackedBundle == nullptr && savedTrackingMetadata)
        {
            const auto text = juce::String::fromUTF8("저장된 머리 추적 필터\n다섯 위치의 필터를 불러왔습니다. 원본 BRIR은 없습니다.\n추적 입력: ")
                 + savedTrackingMetadata->trackingSource + juce::String::fromUTF8("\n다시 계산하려면 BRIR 묶음을 가져오세요.");
            ui::setStyledEditorText (measurementSummaryEditor, text, juce::FontOptions (16.0f));
            return;
        }
        if (headTrackedBundle == nullptr)
        {
            ui::setStyledEditorText (
                measurementSummaryEditor,
                juce::String::fromUTF8("좌우 위치별 BRIR 묶음이 없습니다.\n측정 > 프로세서 입력·머리 추적에서 아홉 위치를 측정하거나, BRIR 묶음 가져오기…에서 .sparcbrir 파일을 고르세요.\nBRIR 하나만 있으면 고정 XTC를, 측정이 없으면 공유 모델을 고르세요."),
                juce::FontOptions (16.0f));
            return;
        }

        const auto spanDigits = headTrackedBundle->lateralCoordinateSpace
                                  == head_tracking::LateralCoordinateSpace::openTrackXCentimetres
                              ? 1 : 3;
        const auto spanUnit = headTrackedBundle->lateralCoordinateSpace
                                == head_tracking::LateralCoordinateSpace::openTrackXCentimetres
                            ? juce::String (" cm")
                            : juce::String::fromUTF8(" (화면 너비 비율)");
        const auto productionCount = countHeadTrackedAnchors (
            *headTrackedBundle, HeadTrackedBrirAnchorRole::production);
        const auto validationCount = countHeadTrackedAnchors (
            *headTrackedBundle, HeadTrackedBrirAnchorRole::validation);
        const auto summary = juce::String::fromUTF8("측정한 BRIR 묶음 · 재생용 위치 ") + juce::String (productionCount)
                     + (validationCount > 0 ? juce::String::fromUTF8(" · 품질 확인용 ") + juce::String (validationCount) : juce::String())
                     + juce::String::fromUTF8("\n중앙에서 끝까지 ") + juce::String (headTrackedBundle->rawLateralSpan, spanDigits) + spanUnit
                     + " · " + juce::String (headTrackedBundle->sampleRate, 0) + " Hz · "
                     + juce::String (headTrackedBundle->numSamples) + juce::String::fromUTF8("샘플")
                     + conditioning
                     + juce::String::fromUTF8("\n오른쪽 끝 위치의 대칭 오차 ")
                     + juce::String (headTrackedBundle->observedRightResidualNormalized * 100.0, 1) + "%"
                     + juce::String::fromUTF8("\n세 위치만 있는 이전 묶음은 중간 위치를 보간합니다.");
        ui::setStyledEditorText (measurementSummaryEditor, summary,
                                 juce::FontOptions (16.0f));
        return;
    }

    if (measurement == nullptr)
    {
        ui::setStyledEditorText (measurementSummaryEditor,
                                 juce::String::fromUTF8("불러온 BRIR이 없습니다.\n측정 > 프로세서 입력·머리 추적에서 측정하거나, BRIR WAV 가져오기…에서 저장한 파일을 고르세요.\n파일의 채널 순서: 왼쪽 스피커→왼쪽 귀, 왼쪽 스피커→오른쪽 귀, 오른쪽 스피커→왼쪽 귀, 오른쪽 스피커→오른쪽 귀"),
                                 juce::FontOptions (16.0f));
        return;
    }

    const auto sanity = analyseLoadedMeasurementSanity (*measurement);
    const auto name = measurement->describe().fromFirstOccurrenceOf ("Loaded: ", false, false).upToFirstOccurrenceOf (" | ", false, false);
    auto summary = "BRIR: " + name + " · " + juce::String (measurement->getSampleRate(), 0) + " Hz · "
        + juce::String (measurement->getNumSamples()) + juce::String::fromUTF8("샘플") + conditioning
        + (sanity.severity == BrirSanitySeverity::ok ? juce::String::fromUTF8("\n측정 점검: 이상 없음")
                                                     : juce::String::fromUTF8("\n측정 점검: 확인 필요 · ") + sanity.oneLineSummary())
        + juce::String::fromUTF8("\n채널 순서: FLL, FLR, FRL, FRR (원본은 바꾸지 않습니다)");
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
    const auto playback = getPlayback();
    const auto muted = mutedReason (playback);
    auto statusText = muted.isNotEmpty() ? muted + "\n" : juce::String();
    if (activeStaticFilters != nullptr)
    {
        const auto& filter = *activeStaticFilters;
        statusText << juce::String::fromUTF8("적용된 필터: ") << generation::name(filter.effectiveGenerator)
                   << " | " << filter.filterLength << juce::String::fromUTF8("탭 | 지연 ")
                   << juce::String(1000.0 * filter.designDelaySamples / filter.sampleRate, 2) << " ms";
        if (filter.generatorSettings.kind != filter.effectiveGenerator)
            statusText << juce::String::fromUTF8("\nFDRP Improved가 품질 기준에 못 미쳐 Original을 사용합니다.");
        if (generation::isFdrp(filter.effectiveGenerator) && filter.publicStaticSpeakerEnvelopeCeilingLinear > 0.0)
            statusText << " | Gamma " << juce::String(20.0 * std::log10(filter.publicStaticSpeakerEnvelopeCeilingLinear), 2) << " dB";
        statusText << "\n";
    }
    statusText << baseStatusText;
    if (measuredSourceOutdated())
        statusText << juce::String::fromUTF8("\n스피커 보정이 바뀌었습니다. BRIR을 다시 측정하고 XTC를 생성하세요.");

    const bool running = isDesignRunning();
    if (isStaticDesignOutdated() && ! running)
        statusText << juce::String::fromUTF8("\nXTC 필터가 현재 설정과 다릅니다. XTC 생성을 누르세요.");
    auto line = running ? juce::String::fromUTF8("XTC 필터 계산 중 · ")
            + juce::String ((juce::Time::getMillisecondCounter() - designStartedMs) / 1000) + juce::String::fromUTF8("초. ") : juce::String();
    line << (playback == XtcPlayback::playing ? juce::String::fromUTF8("적용된 XTC 필터를 재생에 사용 중입니다.")
           : playback == XtcPlayback::retained ? juce::String::fromUTF8("새 필터를 재생에 반영하고 있습니다. 그동안 이전 XTC 필터로 들립니다.")
           : playback == XtcPlayback::muted ? muted
           : juce::String::fromUTF8("현재 재생 방식은 XTC를 쓰지 않습니다."));
    playbackStateLabel.setText (line, juce::dontSendNotification);
    playbackStateLabel.setTooltip (line);
    if (trackingHintLabel.isVisible())
    {
        trackingHintLabel.setText (trackingHintText(), juce::dontSendNotification);
        trackingHintLabel.setTooltip (trackingHintLabel.getText());
    }
    const bool hasSource = getCurrentDesignInputKind() != DesignInputKind::none;
    generateButton.setEnabled (hasSource && ! running && generation::publicStereoSupported (generatorControls.getSettings()));
    generateButton.setTooltip (! hasSource ? (isHeadTrackingModeSelected() ? juce::String::fromUTF8("BRIR 묶음을 먼저 가져오세요.") : juce::String::fromUTF8("BRIR WAV를 먼저 가져오세요."))
                              : juce::String::fromUTF8("현재 소스와 설정으로 필터를 다시 계산합니다."));
    cancelGenerateButton.setEnabled (running);
    if (statusEditor.getText() != statusText)
        ui::setStyledEditorText (statusEditor, statusText, juce::FontOptions (16.0f));
    const auto concise = baseStatusText.isNotEmpty() ? baseStatusText : statusText;
    generationSummaryLabel.setText (concise.isEmpty() ? juce::String::fromUTF8("소스와 생성 설정을 확인하면 XTC 준비 상태를 표시합니다.")
        : juce::StringArray::fromLines (concise).joinIntoString ("\n", 0, 2), juce::dontSendNotification);
    generationSummaryLabel.setTooltip (statusText);
}

void MainComponent::notifyAnalysisStateChanged()
{
    const auto input = analysisInput();
    lastAnalysisPlayback = getPlayback();
    lastAnalysisFilters = input.filters;
    automaticDelayValue.setText (activeStaticFilters != nullptr
        ? juce::String::fromUTF8("설계 지연: ") + juce::String (activeStaticFilters->designDelaySamples) + juce::String::fromUTF8("샘플 (")
            + juce::String (1000.0 * activeStaticFilters->designDelaySamples / activeStaticFilters->sampleRate, 2) + " ms)"
        : juce::String::fromUTF8("자동 · 생성 후 표시"), juce::dontSendNotification);
    updateMeasurementText();
    if (analysisStateChangedCallback != nullptr)
    {
        // The window reads three getters in one callback. A fade may finish
        // between those reads, so publish one coherent measurement/design/FIR.
        const juce::ScopedValueSetter<const AnalysisInput*> snapshot (notifyingAnalysis, &input);
        analysisStateChangedCallback();
    }
}

void MainComponent::refreshBypassButton()
{
    const auto graph=audioEngine.getSpatialGraph();
    // The switch acts on the old speaker path only. A scene contains its own XTC.
    const bool bypassAvailable=audioEngine.isSpeakerModeActive()&&!(graph&&graph->design().sceneGraph);
    if(bypassXtcFilterButton.isVisible()!=bypassAvailable){bypassXtcFilterButton.setVisible(bypassAvailable);resized();}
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
    modeBox.addItem (juce::String::fromUTF8("개인 측정 · 고정"), staticModeId);
    modeBox.addItem (juce::String::fromUTF8("공유 모델 · 고정"), sharedDummyStaticModeId);
    modeBox.addItem (juce::String::fromUTF8("공유 모델 · 머리 추적"), sharedTrackedModeId);
    modeBox.addItem (juce::String::fromUTF8("개인 측정 · 머리 추적"),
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
        updateStatus (juce::String::fromUTF8("설정이 바뀌었지만 저장된 XTC 필터를 그대로 사용합니다. 새 설정으로 계산하려면 먼저 BRIR을 가져오세요."));
        return;
    }

    if (isHeadTrackingModeSelected())
    {
        headTrackedBankStale = true;
        headTrackedBankCurrentBeforeDesign = false;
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

    if (! isDesignRunning())
        designStartedMs = juce::Time::getMillisecondCounter();
    if (! isHeadTrackingModeSelected())
        staticDesignStale = true;
    autoDesignRefreshPending = true;
    lastDesignSettingsChangeMs = juce::Time::getMillisecondCounter();
    if (pendingStaticTransitionMustFinish)
        lastDesignSettingsChangeMs = 0;
    refreshDisplayedStatusText();
}

bool MainComponent::isStaticDesignOutdated() const noexcept
{
    return staticDesignStale && activeStaticFilters != nullptr && ! isHeadTrackingModeSelected();
}

void MainComponent::applySpatialProcessingModeContractChange()
{
    restoredSystemPresetArtifacts = false;
    savedTrackingMetadata.reset();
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
    sceneAnalysis = {};
    staticDesignStale = false;
    activePersonalizedMeasurement.reset();
    activeHeadTrackedMeasurement.reset();
    activeDesignInputKind = DesignInputKind::none;
    activeDesignInputSummary.clear();
    notifyAnalysisStateChanged();

    if (getCurrentDesignInputKind() == DesignInputKind::none)
    {
        clearHeadTrackedDesignBank();
        audioEngine.setXtcBypassed (true);
        discardInstalledDesign();
        refreshBypassButton();
        updateStatus (isHeadTrackingModeSelected()
            ? juce::String::fromUTF8("머리 추적 XTC에는 좌우 위치별 BRIR 묶음이 필요합니다. BRIR 묶음 가져오기…를 누르세요.")
            : juce::String::fromUTF8("개인 측정 XTC에는 BRIR이 필요합니다. BRIR WAV 가져오기…를 누르세요."));
        return;
    }

    startupBypassState = audioEngine.isXtcBypassed();
    startupBypassRestorePending = true;
    startupAutoGeneratePending = true;
    audioEngine.setSpeakerOutputSuppressed (true);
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
    if(state.generatorLoadError.isNotEmpty()) updateStatus(juce::String::fromUTF8("저장된 필터 생성기를 읽지 못했습니다. 필터 생성기를 다시 고르세요."));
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
    if ((restoredSystemPresetArtifacts && ! appStateStore.isProjectSession()) || ! cacheLoadCoordinator.isCurrent (token)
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
            juce::String::fromUTF8("새로 측정한 BRIR을 불러오지 못했습니다. ")
            + error);
        return;
    }

    const auto personalizedMode = isPersonalizedStaticModeSelected();
    auto status = ! personalizedMode
        ? juce::String::fromUTF8("새로 측정한 BRIR을 불러왔습니다. 소스를 개인 측정으로 바꾸면 사용합니다.")
        : juce::String::fromUTF8("새로 측정한 BRIR을 불러왔습니다. XTC 필터를 계산합니다.");
    if (sanitySummary.isNotEmpty())
        status << "\n" << sanitySummary;
    setMeasurement (std::move (nextMeasurement), std::move (status), false, personalizedMode,
                    cacheLoadCoordinator.isForCurrentRoom (token));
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
    if ((restoredSystemPresetArtifacts && ! appStateStore.isProjectSession()) || ! cacheLoadCoordinator.isCurrent (token)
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
                juce::String::fromUTF8("새로 측정한 BRIR 묶음을 불러오지 못했습니다. ") + error);
        return;
    }

    const auto activeMode = (isHeadTrackingModeSelected() && ! isSharedTrackingModeSelected());
    setHeadTrackedBundle (
        std::move (nextBundle),
        activeMode
            ? juce::String::fromUTF8("새로 측정한 BRIR 묶음을 불러왔습니다. 다섯 위치의 필터를 계산합니다.")
            : juce::String::fromUTF8("새로 측정한 BRIR 묶음을 불러왔습니다. 소스를 개인 측정으로, 방식을 머리 추적 XTC로 바꾸면 사용합니다."),
        activeMode, cacheLoadCoordinator.isForCurrentRoom (token));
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
        else if(!featureEditorContextCurrent(featureEditorSession))rejectFeatureEditor(featureEditorSession);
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
        // Both a scene handover and a cell change can leave the playback
        // enum unchanged while changing all three analysis inputs.
        const auto accepted = audioEngine.getAcceptedSpatialState().graph;
        const auto installed = audioEngine.getSpatialGraph();
        for (auto& entry : sceneAnalysis)
            if (const auto graph = entry.graph.lock(); ! graph || (graph != accepted && graph != installed))
                entry = {};
        if (getPlayback() != lastAnalysisPlayback || analysisInput().filters != lastAnalysisFilters.lock())
            notifyAnalysisStateChanged();
        if (isShowing())
        {
            refreshBypassButton();

        }
        else refreshDisplayedStatusText();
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
    return 20 + 28 + 54 + (isHeadTrackingModeSelected() ? 54 : 0) + 42 + generatorControls.getPreferredHeight(generatorWidth) + 8 + 66;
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
        : legacyGenerator ? juce::String::fromUTF8("Original 생성기는 저장된 필터 길이를 사용합니다.")
                          : juce::String::fromUTF8("필터 길이는 4096탭으로 고정됩니다."));
    const auto manualRace = usesManualRace();
    const bool usesPlantControls = !researchGenerator && !manualRace;
    trackingHintLabel.setVisible (headTrackingMode);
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
    designTimeWindowSlider.setEnabled(usesPlantControls);
    designTimeWindowSlider.setTooltip(researchGenerator
        ? juce::String::fromUTF8("연구 XTC는 전체 BRIR에서 자체 시간 창을 계산합니다. 이 시간 창 값은 다른 생성기를 위해 유지됩니다.")
        : manualRace ? juce::String::fromUTF8("수동 RACE는 입력한 감쇠와 지연만 사용합니다. 시간 창은 필터를 바꾸지 않습니다.") : juce::String());
    publicStaticMaximumColorationLabel.setVisible (false);
    publicStaticMaximumColorationSlider.setVisible (false);
    publicStaticMinimumRegularizationLabel.setVisible (false);
    publicStaticMinimumRegularizationSlider.setVisible (false);
    headModelItdToggle.setVisible (! sharedDummyMode);
    headModelItdSetupButton.setVisible (! sharedDummyMode);
    headModelItdToggle.setEnabled(usesPlantControls);
    headModelItdSetupButton.setEnabled(usesPlantControls);
    headModelItdToggle.setTooltip(researchGenerator
        ? juce::String::fromUTF8("연구 XTC는 원 BRIR를 사용하므로 ITD 수정을 적용하지 않습니다. 저장된 선택은 다른 생성기를 위해 유지됩니다.")
        : manualRace ? juce::String::fromUTF8("수동 RACE는 입력한 감쇠와 지연만 사용합니다. ITD 보정은 필터를 바꾸지 않습니다.")
        : juce::String::fromUTF8("설계용 복사본의 직접음 ITD를 머리 모델에 맞춥니다. 원본 BRIR은 바꾸지 않습니다. ITD 모델 설정의 치수를 먼저 확인하세요."));
    headModelItdSetupButton.setTooltip(manualRace ? headModelItdToggle.getTooltip() : juce::String());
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
