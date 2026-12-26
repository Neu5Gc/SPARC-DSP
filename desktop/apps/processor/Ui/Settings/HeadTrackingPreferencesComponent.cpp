#include "Persistence/UxLabProfile.h"
#include "HeadTrackingPreferencesComponent.h"
#include "HeadTracking/PackagedTrackingRuntime.h"

#include "HeadTracking/HeadTrackingService.h"
#include "Persistence/AppStateStore.h"
#include "UiTheme.h"

#include <cmath>

namespace xtc
{
namespace
{
constexpr int webcamSourceId = 2;
constexpr int performanceQualityId = 1;
constexpr int balancedQualityId = 2;
constexpr int accuracyQualityId = 3;
constexpr int cameraEnumerationTimeoutMs = 3500;
constexpr int compactCardWidth = 420;
constexpr int compactStatusHeight = 72;
constexpr int wideStatusHeight = 54;

juce::String deviceFacingError (const juce::String& message, bool legacyExternalTracker)
{
    if(message.startsWith("Built-in camera tracking files"))return message;
    if (message.containsIgnoreCase ("facetracker.exe")
        || message.containsIgnoreCase ("OpenSeeFace executable"))
    {
        return legacyExternalTracker
            ? juce::String::fromUTF8("저장된 외부 추적기를 사용할 수 없습니다. 기존 설정은 유지했습니다.")
            : juce::String::fromUTF8("내장 카메라 추적을 사용할 수 없습니다. 설정에서 트래커를 다시 설치하세요.");
    }
    if (message.containsIgnoreCase ("OpenSeeFace model directory")
        || message.containsIgnoreCase ("OpenSeeFace model file"))
    {
        return legacyExternalTracker
            ? juce::String::fromUTF8("저장된 외부 추적기의 모델이 없습니다. 기존 설정은 유지했습니다.")
            : juce::String::fromUTF8("카메라 추적 모델이 없습니다. 설정에서 트래커를 다시 설치하세요.");
    }
    return message;
}

bool isDecimalNumber (const juce::String& text)
{
    const auto trimmed = text.trim();
    if (trimmed.isEmpty() || ! trimmed.containsOnly ("0123456789."))
        return false;

    const auto firstDecimalPoint = trimmed.indexOfChar ('.');
    return firstDecimalPoint < 0 || firstDecimalPoint == trimmed.lastIndexOfChar ('.');
}

head_tracking::WebcamTrackingQuality qualityFromCombo (int selectedId) noexcept
{
    switch (selectedId)
    {
        case performanceQualityId: return head_tracking::WebcamTrackingQuality::performance;
        case accuracyQualityId:    return head_tracking::WebcamTrackingQuality::accuracy;
        case balancedQualityId:
        default:                   return head_tracking::WebcamTrackingQuality::balanced;
    }
}

int comboFromQuality (head_tracking::WebcamTrackingQuality quality) noexcept
{
    switch (quality)
    {
        case head_tracking::WebcamTrackingQuality::performance: return performanceQualityId;
        case head_tracking::WebcamTrackingQuality::balanced:    return balancedQualityId;
        case head_tracking::WebcamTrackingQuality::accuracy:    return accuracyQualityId;
    }

    return balancedQualityId;
}
}

class HeadTrackingPreferencesComponent::CameraEnumerationJob final
    : public juce::ThreadPoolJob
{
public:
    CameraEnumerationJob (
                          juce::Component::SafePointer<HeadTrackingPreferencesComponent> ownerToUse,
                          int generationToUse,
                          juce::String helperOverrideToUse, std::shared_ptr<std::atomic<bool>> cancellation)
        : juce::ThreadPoolJob ("head-tracking-camera-enumeration"),
          owner (std::move (ownerToUse)),
          generation (generationToUse),
          helperOverride (std::move (helperOverrideToUse)), cancel (std::move (cancellation))
    {
    }

    JobStatus runJob() override
    {
        if (shouldExit())
            return jobHasFinished;

        if (cancel)
        {
            const auto stopped = [this] { return shouldExit() || cancel->load(); };
            int last = -1;
            const auto progress = [this, &last] (int percent)
            {
                if (last == percent) return;
                last = percent;
                juce::MessageManager::callAsync ([safe = owner, id = generation, percent]
                {
                    if (safe == nullptr || id != safe->cameraEnumerationGeneration || !safe->installing) return;
                    safe->setStatus (percent >= 100 ? juce::String::fromUTF8 ("설치 완료 · 카메라 검색 중")
                        : juce::String::fromUTF8 (percent < 85 ? "트래커 다운로드 " : "압축 해제 및 검증 ")
                            + juce::String (percent) + "%", false);
                });
            };
            const auto installed = head_tracking::installer::install (
                head_tracking::trackingRuntimeRoot(), stopped, progress);
            if (installed.failed())
            {
                juce::MessageManager::callAsync ([safe = owner, id = generation, message = installed.getErrorMessage()]
                {
                    if (safe != nullptr) safe->finishCameraEnumerationFromWorker (id, {}, "install:" + message);
                });
                return jobHasFinished;
            }
        }
        if (shouldExit()) return jobHasFinished;
        auto result = head_tracking::HeadTrackingService::listManagedWebcamCameras (
            helperOverride, cameraEnumerationTimeoutMs);
        if (shouldExit())
            return jobHasFinished;

        std::vector<CameraChoice> choices;
        choices.reserve (result.devices.size());
        for (const auto& device : result.devices)
            choices.push_back ({ device.index, device.name });

        auto error = result.error;
        if (result.timedOut && error.isEmpty())
            error = juce::String::fromUTF8("카메라 검색 시간 초과. 카메라를 새로 고침하여 다시 시도하세요.");

        juce::MessageManager::callAsync (
            [safeOwner = owner, generation = generation,
             choices = std::move (choices), error = std::move (error)] () mutable
            {
                if (safeOwner != nullptr)
                    safeOwner->finishCameraEnumerationFromWorker (
                        generation, std::move (choices), std::move (error));
            });
        return jobHasFinished;
    }

private:
    juce::Component::SafePointer<HeadTrackingPreferencesComponent> owner;
    int generation = 0;
    juce::String helperOverride;
    std::shared_ptr<std::atomic<bool>> cancel;
};

class HeadTrackingPreferencesComponent::ConfigApplyJob final
    : public juce::ThreadPoolJob
{
public:
    ConfigApplyJob (juce::Component::SafePointer<HeadTrackingPreferencesComponent> ownerToUse,
                     head_tracking::HeadTrackingService& serviceToUse,
                     int generationToUse,
                     head_tracking::HeadTrackingConfigRequestToken requestToUse,
                     head_tracking::HeadTrackingConfig configToUse,
                     head_tracking::ManagedWebcamSelectionPolicy selectionPolicyToUse)
        : juce::ThreadPoolJob ("head-tracking-config-apply"),
          owner (std::move (ownerToUse)),
          service (serviceToUse),
          generation (generationToUse),
          request (requestToUse),
          desiredConfig (std::move (configToUse)),
          selectionPolicy (selectionPolicyToUse)
    {
    }

    JobStatus runJob() override
    {
        if (shouldExit())
            return jobHasFinished;

        auto applied = service.applyConfigRequest (request, desiredConfig, selectionPolicy);
        if (shouldExit())
            return jobHasFinished;

        PendingApplyResult result;
        result.generation = generation;
        result.succeeded = applied.succeeded();
        result.resolvedConfig = std::move (applied.resolvedConfig);
        result.error = std::move (applied.error);
        juce::MessageManager::callAsync (
            [safeOwner = owner, result = std::move (result)] () mutable
            {
                if (safeOwner != nullptr)
                    safeOwner->finishConfigApplyFromWorker (std::move (result));
            });
        return jobHasFinished;
    }

private:
    juce::Component::SafePointer<HeadTrackingPreferencesComponent> owner;
    head_tracking::HeadTrackingService& service;
    int generation = 0;
    head_tracking::HeadTrackingConfigRequestToken request = 0;
    head_tracking::HeadTrackingConfig desiredConfig;
    head_tracking::ManagedWebcamSelectionPolicy selectionPolicy;
};

HeadTrackingPreferencesComponent::HeadTrackingPreferencesComponent (
    AppStateStore& stateStore,
    head_tracking::HeadTrackingService& service)
    : appStateStore (stateStore), headTrackingService (service)
{
    for (auto* component : { static_cast<juce::Component*> (&title),
                             static_cast<juce::Component*> (&description),
                             static_cast<juce::Component*> (&enabledToggle),
                             static_cast<juce::Component*> (&sourceLabel),
                             static_cast<juce::Component*> (&sourceBox),
                             static_cast<juce::Component*> (&portLabel),
                             static_cast<juce::Component*> (&portEditor),
                             static_cast<juce::Component*> (&cameraLabel),
                             static_cast<juce::Component*> (&cameraBox),
                             static_cast<juce::Component*> (&refreshCamerasButton),
                             static_cast<juce::Component*> (&qualityLabel),
                             static_cast<juce::Component*> (&qualityBox),
                             static_cast<juce::Component*> (&targetFpsLabel),
                             static_cast<juce::Component*> (&targetFpsEditor),
                             static_cast<juce::Component*> (&helperStatus),
                             static_cast<juce::Component*> (&staleTimeoutLabel),
                             static_cast<juce::Component*> (&staleTimeoutEditor),
                             static_cast<juce::Component*> (&applyButton),
                             static_cast<juce::Component*> (&status) })
    {
        addAndMakeVisible (*component);
    }

    title.setFont (juce::FontOptions (22.0f, juce::Font::bold));
    description.setText (
        juce::String::fromUTF8("내장 웹캠 입력을 설정합니다. 적용하면 선택한 카메라·품질·목표 FPS를 사용합니다. 실시간 자세 확인, 중앙 맞추기와 기준 복원: 좌측 머리 추적."),
        juce::dontSendNotification);
    title.setComponentID("head-tracking-preferences-title");
    title.setTooltip(description.getText());
    title.setDescription(description.getText());
    setDescription(description.getText());
    description.setVisible(false);

    sourceBox.addItem ("OpenTrack", 1);
    sourceBox.addItem (juce::String::fromUTF8("웹캠"), webcamSourceId);
    qualityBox.addItem (juce::String::fromUTF8("성능 우선"), performanceQualityId);
    qualityBox.addItem (juce::String::fromUTF8("균형"), balancedQualityId);
    qualityBox.addItem (juce::String::fromUTF8("정확도 우선"), accuracyQualityId);
    cameraBox.setTextWhenNothingSelected (juce::String::fromUTF8("카메라 선택"));

    enabledToggle.setComponentID ("head-tracking-enabled");
    setComponentID ("preferences-head-tracking-card");
    sourceBox.setComponentID ("head-tracking-source");
    portEditor.setComponentID ("head-tracking-port");
    cameraBox.setComponentID ("head-tracking-webcam-camera");
    refreshCamerasButton.setComponentID ("head-tracking-webcam-refresh");
    qualityBox.setComponentID ("head-tracking-webcam-quality");
    targetFpsEditor.setComponentID ("head-tracking-webcam-fps");
    helperStatus.setComponentID ("head-tracking-webcam-helper-status");
    staleTimeoutEditor.setComponentID ("head-tracking-stale-timeout");
    applyButton.setComponentID ("head-tracking-apply");
    status.setComponentID ("head-tracking-preferences-status");

    for (auto* label : { &sourceLabel, &portLabel, &cameraLabel, &qualityLabel,
                         &targetFpsLabel, &staleTimeoutLabel })
        label->setFont (juce::FontOptions (16.0f));

    for (auto* label : { &description, &helperStatus, &status })
    {
        label->setJustificationType (juce::Justification::topLeft);
        label->setMinimumHorizontalScale (0.75f);
    }
    helperStatus.setFont (juce::FontOptions (16.0f));
    status.setFont (juce::FontOptions (16.0f));

    portEditor.setInputRestrictions (5, "0123456789");
    staleTimeoutEditor.setInputRestrictions (7, "0123456789.");
    targetFpsEditor.setInputRestrictions (3, "0123456789");
    for (auto* editor : { &portEditor, &staleTimeoutEditor, &targetFpsEditor })
        editor->setJustification (juce::Justification::centredLeft);

    const auto persisted = appStateStore.loadMainViewState();
    enabledToggle.setToggleState (persisted.headTrackingEnabled,
                                  juce::dontSendNotification);
    sourceBox.setSelectedId (head_tracking::headTrackingInputSourceFromStableId(persisted.headTrackingInputSourceId)
        ==head_tracking::HeadTrackingInputSource::openTrackUdp?1:webcamSourceId,juce::dontSendNotification);
    portEditor.setText (juce::String (persisted.headTrackingOpenTrackPort), false);
    staleTimeoutEditor.setText (ui::formatNumericEditorValue (
                                    persisted.headTrackingStaleTimeoutMs, 1),
                                false);
    targetFpsEditor.setText (juce::String (persisted.headTrackingWebcamRequestedFps), false);
    const auto quality = head_tracking::webcamTrackingQualityFromStableId (
                             persisted.headTrackingWebcamQualityId)
                             .value_or (head_tracking::WebcamTrackingQuality::balanced);
    qualityBox.setSelectedId (comboFromQuality (quality), juce::dontSendNotification);
    persistedCameraName = persisted.headTrackingWebcamCameraName;
    persistedCameraIndex = persisted.headTrackingWebcamCameraIndex;
    // Resolve the verified per-user runtime for this release.
    // A saved absolute path into an older release must not redirect the new build.
    helperExecutableOverride.clear();

    sourceBox.onChange = [this]
    {
        cameraExplicitlySelected = false;
        rebuildCameraChoices();
        updateSourceControls (true);
    };
    enabledToggle.onClick = [this] { updateSourceControls (false); };
    cameraBox.onChange = [this]
    {
        const auto choiceIndex = cameraBox.getSelectedId() - 1;
        if (choiceIndex >= 0 && choiceIndex < static_cast<int> (cameraChoices.size()))
        {
            const auto& choice = cameraChoices[static_cast<size_t> (choiceIndex)];
            persistedCameraIndex = choice.index;
            persistedCameraName = choice.name;
            cameraExplicitlySelected = true;
        }
    };
    qualityBox.onChange = [this] { updateHelperStatus(); };
    refreshCamerasButton.onClick = [this]
    {
        if (installing && cancelInstall)
        {
            cancelInstall->store (true);
            refreshCamerasButton.setEnabled (false);
            setStatus (juce::String::fromUTF8 ("설치를 취소하고 있습니다."), false);
            return;
        }
        beginCameraEnumeration (trackerMissing);
    };
    applyButton.onClick = [this] { applySettings(); };

    for (auto* combo : { &sourceBox, &cameraBox, &qualityBox })
        ui::styleComboBox (*combo);
    for (auto* button : { &refreshCamerasButton, &applyButton })
        ui::styleSecondaryButton (*button);
    ui::stylePrimaryButton (applyButton);
    ui::applyThemeRecursively (*this);
    for (auto* editor : { &portEditor, &staleTimeoutEditor, &targetFpsEditor })
        ui::styleSingleLineNumericEditor (*editor);
    description.setColour (juce::Label::textColourId, ui::mutedTextColour());
    helperStatus.setColour (juce::Label::textColourId,
                            ui::mutedTextColour());

    trackerMissing = !head_tracking::ManagedOpenSeeFaceSource::resolveInstallation().executable.existsAsFile();
    updateHelperStatus();
    updateSourceControls (false);
    setStatus (juce::String::fromUTF8("웹캠 설정"), false);
}

HeadTrackingPreferencesComponent::~HeadTrackingPreferencesComponent()
{
    cancelPendingUpdate();
    ++cameraEnumerationGeneration;
    ++configApplyGeneration;
    controlPool.removeAllJobs (true, -1);
}

int HeadTrackingPreferencesComponent::getPreferredHeight (int width) const noexcept
{
    const auto compact = width < compactCardWidth;
    const auto controlRowHeight = compact ? 22 + 4 + 34 : 34;
    const auto headerHeight = 36 + 26 + 12 + 28 + 10;
    const auto footerHeight = controlRowHeight + 14 + 36 + 10
                            + (compact ? compactStatusHeight : wideStatusHeight);
    if (! isWebcamSourceSelected())
        return headerHeight + controlRowHeight + 14 + footerHeight;

    const auto cameraHeight = compact ? 22 + 4 + 34 + 8 + 34 + 10 : 22 + 4 + 34 + 10;
    const auto qualityHeight = compact ? 22 + 4 + 34 + 8 + 22 + 4 + 34 + 10 : 34 + 10;
    const auto runtimeHeight = (compact ? 54 : 38) + 14;
    return headerHeight + cameraHeight + qualityHeight + runtimeHeight + footerHeight;
}

void HeadTrackingPreferencesComponent::setPreferredHeightChangedCallback (
    std::function<void()> callback)
{
    preferredHeightChangedCallback = std::move (callback);
}

void HeadTrackingPreferencesComponent::paint (juce::Graphics& graphics)
{
    ui::paintCard (graphics, getLocalBounds());
}

void HeadTrackingPreferencesComponent::resized()
{
    const auto compact = getWidth() < compactCardWidth;
    auto area = getLocalBounds().reduced (18);
    title.setBounds (area.removeFromTop (26));
    area.removeFromTop (12);
    auto sourceRow=area.removeFromTop(32);
    enabledToggle.setBounds(sourceRow.removeFromLeft(92));
    sourceLabel.setBounds(sourceRow.removeFromLeft(52));
    sourceBox.setBounds(sourceRow);
    area.removeFromTop(6);
    if (isWebcamSourceSelected())
    {
        cameraLabel.setBounds (area.removeFromTop (22));
        area.removeFromTop (4);
        if (compact)
        {
            cameraBox.setBounds (area.removeFromTop (34));
            area.removeFromTop (8);
            refreshCamerasButton.setBounds (area.removeFromTop (34));
        }
        else
        {
            auto cameraRow = area.removeFromTop (34);
            const auto refreshWidth = juce::jlimit (118, 170, cameraRow.getWidth() / 3);
            refreshCamerasButton.setBounds (cameraRow.removeFromRight (refreshWidth));
            cameraRow.removeFromRight (16);
            cameraBox.setBounds (cameraRow);
        }
        area.removeFromTop (10);

        if (compact)
        {
            qualityLabel.setBounds (area.removeFromTop (22));
            area.removeFromTop (4);
            qualityBox.setBounds (area.removeFromTop (34));
            area.removeFromTop (8);
            targetFpsLabel.setBounds (area.removeFromTop (22));
            area.removeFromTop (4);
            targetFpsEditor.setBounds (area.removeFromTop (34));
        }
        else
        {
            auto qualityRow = area.removeFromTop (34);
            const auto labelWidth = juce::jlimit (94, 130, qualityRow.getWidth() / 5);
            const auto fpsLabelWidth = juce::jlimit (68, 90, qualityRow.getWidth() / 7);
            qualityLabel.setBounds (qualityRow.removeFromLeft (labelWidth));
            const auto qualityWidth = juce::jmax (
                100, (qualityRow.getWidth() - fpsLabelWidth - 16) / 2);
            qualityBox.setBounds (qualityRow.removeFromLeft (qualityWidth));
            qualityRow.removeFromLeft (16);
            targetFpsLabel.setBounds (qualityRow.removeFromLeft (fpsLabelWidth));
            targetFpsEditor.setBounds (qualityRow);
        }
        area.removeFromTop (10);

        helperStatus.setBounds (area.removeFromTop (compact ? 54 : 38));
        area.removeFromTop (14);
    }
    else
    {
        if (compact)
        {
            portLabel.setBounds (area.removeFromTop (22));
            area.removeFromTop (4);
            portEditor.setBounds (area.removeFromTop (34));
        }
        else
        {
            auto portRow = area.removeFromTop (34);
            portLabel.setBounds (portRow.removeFromLeft (180));
            portEditor.setBounds (portRow);
        }
        area.removeFromTop (14);
    }

    if (compact)
    {
        staleTimeoutLabel.setBounds (area.removeFromTop (22));
        area.removeFromTop (4);
        staleTimeoutEditor.setBounds (area.removeFromTop (34));
    }
    else
    {
        auto timeoutRow = area.removeFromTop (34);
        staleTimeoutLabel.setBounds (timeoutRow.removeFromLeft (180));
        staleTimeoutEditor.setBounds (timeoutRow);
    }
    area.removeFromTop (14);

    applyButton.setBounds (area.removeFromTop (36).removeFromLeft (
        juce::jmin (220, area.getWidth())));
    area.removeFromTop (10);
    status.setBounds (area);
}

void HeadTrackingPreferencesComponent::visibilityChanged()
{
    activatePage();
}

void HeadTrackingPreferencesComponent::activatePage()
{
    if (! isShowing())
        return;

    if (deferredApplyStatus.isNotEmpty())
    {
        setStatus (deferredApplyStatus, deferredApplyStatusIsError);
        deferredApplyStatus.clear();
        updateSourceControls (false);
    }
    if (cameraResultPending)
        consumePendingCameraEnumeration();
    else if (isWebcamSourceSelected() && ! cameraEnumerationAttempted)
        beginCameraEnumeration();
}

void HeadTrackingPreferencesComponent::updateSourceControls (bool notifyHeightChange)
{
    const auto webcam = isWebcamSourceSelected();
    const auto controlBusy = cameraEnumerationBusy || configApplyBusy;
    sourceLabel.setVisible(true);sourceBox.setVisible(true);
    portLabel.setVisible(!webcam);portEditor.setVisible(!webcam);
    for (auto* component : { static_cast<juce::Component*> (&cameraLabel),
                             static_cast<juce::Component*> (&cameraBox),
                             static_cast<juce::Component*> (&refreshCamerasButton),
                             static_cast<juce::Component*> (&qualityLabel),
                             static_cast<juce::Component*> (&qualityBox),
                             static_cast<juce::Component*> (&targetFpsLabel),
                             static_cast<juce::Component*> (&targetFpsEditor),
                             static_cast<juce::Component*> (&helperStatus) })
        component->setVisible (webcam);

    enabledToggle.setEnabled (! configApplyBusy);
    sourceBox.setEnabled (! configApplyBusy);
    portEditor.setEnabled (! configApplyBusy);
    cameraBox.setEnabled (! controlBusy && ! cameraChoices.empty());
    refreshCamerasButton.setButtonText (juce::String::fromUTF8 (installing ? "설치 취소"
        : trackerMissing ? "트래커 설치" : "새로 고침"));
    refreshCamerasButton.setEnabled ((! controlBusy || installing) && !ux_lab::isReviewMode());
    cameraBox.setTextWhenNothingSelected (juce::String::fromUTF8 (trackerMissing ? "설치 후 자동 검색"
        : cameraChoices.empty() ? "발견된 카메라 없음" : "카메라 선택"));
    qualityBox.setEnabled (! configApplyBusy);
    targetFpsEditor.setEnabled (! configApplyBusy);
    staleTimeoutEditor.setEnabled (! configApplyBusy);
    applyButton.setEnabled (!controlBusy&&(!webcam||!trackerMissing||!enabledToggle.getToggleState()));

    if (webcam && isShowing() && ! controlBusy && ! cameraEnumerationAttempted)
        beginCameraEnumeration();

    resized();
    if (notifyHeightChange && preferredHeightChangedCallback)
        preferredHeightChangedCallback();
}

void HeadTrackingPreferencesComponent::beginCameraEnumeration (bool installRequested)
{
    if (ux_lab::isReviewMode()) {setStatus(ux_lab::disconnectedReason(),false);return;}
    if (! isWebcamSourceSelected() || ! isShowing()
        || cameraEnumerationBusy || configApplyBusy)
        return;

    if (trackerMissing && !installRequested)
    {
        cameraEnumerationAttempted = true;
        setStatus (juce::String::fromUTF8 ("먼저 트래커를 설치하세요. 설치 후 카메라 목록이 열립니다."), false);
        return;
    }
    installing = installRequested;
    cancelInstall = installing ? std::make_shared<std::atomic<bool>> (false) : nullptr;
    cameraEnumerationBusy = true;
    cameraExplicitlySelected = false;
    cameraEnumerationAttempted = true;
    const auto generation = ++cameraEnumerationGeneration;
    setStatus (juce::String::fromUTF8(installing ? "OpenSeeFace 다운로드 준비 중" : "카메라 검색 중"), false);
    updateSourceControls (false);
    controlPool.addJob (
        new CameraEnumerationJob (
            juce::Component::SafePointer<HeadTrackingPreferencesComponent> (this),
            generation, helperExecutableOverride, cancelInstall),
        true);
}

void HeadTrackingPreferencesComponent::finishCameraEnumerationFromWorker (
    int generation, std::vector<CameraChoice> choices, juce::String error)
{
    {
        const juce::ScopedLock lock (resultLock);
        pendingCameraGeneration = generation;
        pendingCameraChoices = std::move (choices);
        pendingCameraError = std::move (error);
        cameraResultPending = true;
    }
    triggerAsyncUpdate();
}

void HeadTrackingPreferencesComponent::handleAsyncUpdate()
{
    if (configApplyResultPending)
        consumePendingConfigApply();
    if (isShowing())
        consumePendingCameraEnumeration();
}

void HeadTrackingPreferencesComponent::consumePendingCameraEnumeration()
{
    int generation = 0;
    std::vector<CameraChoice> choices;
    juce::String error;
    {
        const juce::ScopedLock lock (resultLock);
        if (! cameraResultPending)
            return;
        generation = pendingCameraGeneration;
        choices = std::move (pendingCameraChoices);
        error = std::move (pendingCameraError);
        cameraResultPending = false;
    }

    if (generation != cameraEnumerationGeneration)
        return;

    cameraEnumerationBusy = false;
    installing = false;
    cancelInstall.reset();
    trackerMissing = error.startsWith ("install:") || error.startsWith ("Built-in camera tracking files");
    updateHelperStatus();
    cameraChoices = std::move (choices);
    rebuildCameraChoices();
    updateSourceControls (false);

    if (error.startsWith ("install:"))
        setStatus (error.fromFirstOccurrenceOf ("install:", false, false), true);
    else if (trackerMissing)
        setStatus (juce::String::fromUTF8 ("트래커 파일이 없거나 변경됐습니다. 다시 설치하세요."), true);
    else if (error.isNotEmpty())
        setStatus (juce::String::fromUTF8("카메라 확인 실패 · ") + error, true);
    else if (cameraChoices.empty())
        setStatus (juce::String::fromUTF8("카메라를 찾지 못했습니다. 카메라 접근을 확인하고 새로 고침하세요."), true);
    else
        setStatus (juce::String (cameraChoices.size())
                       + (cameraChoices.size() == 1 ? juce::String::fromUTF8("개 카메라를 찾았습니다.") : juce::String::fromUTF8("개 카메라를 찾았습니다.")),
                   false);
}

void HeadTrackingPreferencesComponent::rebuildCameraChoices()
{
    cameraExplicitlySelected = false;
    const auto previousName = persistedCameraName;
    const auto previousIndex = persistedCameraIndex;

    cameraBox.clear (juce::dontSendNotification);
    auto selectedId = 0;
    auto matchingNameCount = 0;
    if (previousName.isNotEmpty())
        for (const auto& choice : cameraChoices)
            if (choice.name.equalsIgnoreCase (previousName))
                ++matchingNameCount;

    for (size_t choiceIndex = 0; choiceIndex < cameraChoices.size(); ++choiceIndex)
    {
        const auto& choice = cameraChoices[choiceIndex];
        const auto itemId = static_cast<int> (choiceIndex) + 1;
        auto displayName = choice.name.isNotEmpty()
            ? choice.name : juce::String (juce::String::fromUTF8("카메라 ")) + juce::String (choice.index);
        auto duplicateNameCount = 0;
        if (choice.name.isNotEmpty())
            for (const auto& candidate : cameraChoices)
                if (candidate.name.equalsIgnoreCase (choice.name))
                    ++duplicateNameCount;
        if (duplicateNameCount > 1)
            displayName << juce::String::fromUTF8(" (카메라 번호 ") << choice.index << ")";
        cameraBox.addItem (displayName, itemId);
        if (selectedId == 0 && matchingNameCount == 1
            && choice.name.equalsIgnoreCase (previousName))
            selectedId = itemId;
    }

    if (selectedId == 0 && previousName.isEmpty() && cameraChoices.size() == 1) selectedId = 1;
    if (selectedId == 0 && previousName.isEmpty() && previousIndex >= 0)
    {
        for (size_t choiceIndex = 0; choiceIndex < cameraChoices.size(); ++choiceIndex)
            if (cameraChoices[choiceIndex].index == previousIndex)
                selectedId = static_cast<int> (choiceIndex) + 1;
    }

    cameraBox.setSelectedId (selectedId, juce::dontSendNotification);
    cameraBox.setTextWhenNothingSelected (cameraChoices.empty()
        ? juce::String::fromUTF8("발견된 카메라 없음") : juce::String::fromUTF8("카메라 선택"));
}

void HeadTrackingPreferencesComponent::updateHelperStatus()
{
    helperStatus.setText (juce::String::fromUTF8 (trackerMissing
        ? "OpenSeeFace · GitHub에서 약 121 MB 다운로드. 영상은 이 PC에서 처리합니다."
        : "카메라와 품질을 선택하고 사용을 켠 뒤 적용하세요."), juce::dontSendNotification);
}

void HeadTrackingPreferencesComponent::applySettings()
{
    if (configApplyBusy || cameraEnumerationBusy)
        return;

    const auto portText = portEditor.getText().trim();
    const auto timeoutText = staleTimeoutEditor.getText().trim();
    const auto fpsText = targetFpsEditor.getText().trim();
    const auto port = portText.getIntValue();
    const auto timeoutMs = timeoutText.getDoubleValue();
    const auto fps = fpsText.getIntValue();
    const auto webcam = isWebcamSourceSelected();

    if (! webcam && (! portText.containsOnly ("0123456789") || portText.isEmpty()
                     || port < 1 || port > 65535))
    {
        setStatus (juce::String::fromUTF8("UDP 포트는 1~65535 범위의 정수여야 합니다."), true);
        return;
    }
    if (! isDecimalNumber (timeoutText) || ! std::isfinite (timeoutMs)
        || timeoutMs < 50.0 || timeoutMs > 5000.0)
    {
        setStatus (juce::String::fromUTF8("데이터 만료 시간은 50~5000 ms 범위여야 합니다."), true);
        return;
    }
    if (webcam && (! fpsText.containsOnly ("0123456789") || fpsText.isEmpty()
                   || fps < 1 || fps > 240))
    {
        setStatus (juce::String::fromUTF8("목표 FPS는 1~240 범위의 정수여야 합니다."), true);
        return;
    }
    if (webcam && enabledToggle.getToggleState() && helperExecutableOverride.isNotEmpty()
        && ! juce::File (helperExecutableOverride).existsAsFile())
    {
        setStatus (juce::String::fromUTF8("저장된 외부 추적기를 사용할 수 없습니다. 기존 설정은 유지했습니다."),
                   true);
        return;
    }

    const auto cameraIndex = selectedCameraIndex();
    if (webcam && enabledToggle.getToggleState()
        && (cameraIndex < 0 || (cameraEnumerationAttempted && cameraBox.getSelectedId() == 0)))
    {
        setStatus (juce::String::fromUTF8("웹캠 머리 추적을 켜기 전에 카메라를 선택하세요."), true);
        return;
    }

    auto desired = headTrackingService.config();
    desired.enabled = enabledToggle.getToggleState();
    if(!webcam)desired.openTrackPort=port;
    desired.staleTimeoutSeconds = timeoutMs * 0.001;
    desired.inputSource = webcam?head_tracking::HeadTrackingInputSource::managedWebcam:head_tracking::HeadTrackingInputSource::openTrackUdp;
    if(webcam)
    {
        desired.managedWebcam.cameraIndex = cameraIndex;
        desired.managedWebcam.cameraName = selectedCameraName();
        desired.managedWebcam.helperExecutableOverride.clear();
        desired.managedWebcam.requestedFramesPerSecond = fps;
        desired.managedWebcam.quality = qualityFromCombo (qualityBox.getSelectedId());
    }
    beginConfigApply (std::move (desired));
}

bool HeadTrackingPreferencesComponent::requestTracker(bool webcam,bool enable,std::function<void(juce::String,bool)> completion)
{
    if(configApplyBusy||ux_lab::isReviewMode())return false;
    auto desired=headTrackingService.config();
    if(enable&&webcam&&(desired.managedWebcam.cameraIndex<0||trackerMissing))
    {
        sourceBox.setSelectedId(webcamSourceId,juce::sendNotificationSync);
        return false;
    }
    desired.enabled=enable;
    desired.inputSource=webcam?head_tracking::HeadTrackingInputSource::managedWebcam:head_tracking::HeadTrackingInputSource::openTrackUdp;
    trackerCompletion=std::move(completion);
    beginConfigApply(std::move(desired));
    return true;
}

void HeadTrackingPreferencesComponent::beginConfigApply (
    head_tracking::HeadTrackingConfig desired)
{
    configApplyBusy = true;
    const auto generation = ++configApplyGeneration;
    const auto request = headTrackingService.reserveConfigRequest();
    const auto webcam = desired.inputSource
                     == head_tracking::HeadTrackingInputSource::managedWebcam;
    setStatus (desired.enabled
                   ? (webcam ? juce::String::fromUTF8("웹캠 추적 시작 중...")
                             : juce::String::fromUTF8("OpenTrack UDP 수신 시작 중..."))
                   : (webcam ? juce::String::fromUTF8("웹캠 설정 적용 중...")
                             : juce::String::fromUTF8("OpenTrack 설정 적용 중...")),
               false);
    updateSourceControls (false);
    const auto selectionPolicy = selectedCameraPolicy();
    controlPool.addJob (
        new ConfigApplyJob (
            juce::Component::SafePointer<HeadTrackingPreferencesComponent> (this),
            headTrackingService, generation, request, std::move (desired), selectionPolicy),
        true);
}

void HeadTrackingPreferencesComponent::finishConfigApplyFromWorker (
    PendingApplyResult result)
{
    {
        const juce::ScopedLock lock (resultLock);
        pendingApplyResult = std::move (result);
        configApplyResultPending = true;
    }
    triggerAsyncUpdate();
}

void HeadTrackingPreferencesComponent::consumePendingConfigApply()
{
    PendingApplyResult result;
    {
        const juce::ScopedLock lock (resultLock);
        if (! configApplyResultPending)
            return;
        result = std::move (pendingApplyResult);
        configApplyResultPending = false;
    }

    if (result.generation != configApplyGeneration)
        return;

    configApplyBusy = false;
    updateSourceControls (false);
    juce::String message;
    bool isError = ! result.succeeded;
    if (result.succeeded)
    {
        persistAppliedConfig (result.resolvedConfig);
        const auto webcam = result.resolvedConfig.inputSource
                         == head_tracking::HeadTrackingInputSource::managedWebcam;
        if (! result.resolvedConfig.enabled)
            message = webcam ? juce::String::fromUTF8("웹캠 설정을 저장했습니다. 머리 추적은 꺼진 상태입니다.")
                             : juce::String::fromUTF8("OpenTrack 설정을 저장했습니다. 머리 추적은 꺼진 상태입니다.");
        else
            message = webcam ? juce::String::fromUTF8("웹캠 추적을 시작했습니다. 자세 정보를 수신합니다.")
                             : juce::String::fromUTF8("OpenTrack UDP 적용됨. 로컬 자세 데이터 대기 중.");
    }
    else
    {
        message = juce::String::fromUTF8("머리 추적 입력을 적용하지 못했습니다: ")
                + (result.error.isNotEmpty() ? result.error
                                             : juce::String (juce::String::fromUTF8("알 수 없는 입력 오류")));
    }

    if(auto complete=std::exchange(trackerCompletion,{}))
    {
        const auto current=headTrackingService.config();
        sourceBox.setSelectedId(current.inputSource==head_tracking::HeadTrackingInputSource::managedWebcam?webcamSourceId:1,juce::dontSendNotification);
        enabledToggle.setToggleState(current.enabled,juce::dontSendNotification);
        updateSourceControls(true);
        complete(message,isError);
    }
    if (isShowing())
    {
        setStatus (message, isError);
    }
    else
    {
        deferredApplyStatus = message;
        deferredApplyStatusIsError = isError;
    }
}

void HeadTrackingPreferencesComponent::persistAppliedConfig (
    const head_tracking::HeadTrackingConfig& config)
{
    auto persisted = appStateStore.loadMainViewState();
    persisted.headTrackingEnabled = config.enabled;
    persisted.headTrackingOpenTrackPort = config.openTrackPort;
    persisted.headTrackingStaleTimeoutMs = config.staleTimeoutSeconds * 1000.0;
    persisted.headTrackingInputSourceId =
        head_tracking::headTrackingInputSourceToStableId (config.inputSource);
    persisted.headTrackingWebcamCameraIndex = config.managedWebcam.cameraIndex;
    persisted.headTrackingWebcamCameraName = config.managedWebcam.cameraName;
    persisted.headTrackingWebcamHelperExecutableOverride =
        config.managedWebcam.helperExecutableOverride;
    persisted.headTrackingWebcamRequestedFps =
        config.managedWebcam.requestedFramesPerSecond;
    persisted.headTrackingWebcamQualityId =
        head_tracking::webcamTrackingQualityToStableId (config.managedWebcam.quality);
    appStateStore.saveMainViewState (persisted);

    persistedCameraIndex = config.managedWebcam.cameraIndex;
    persistedCameraName = config.managedWebcam.cameraName;
}

void HeadTrackingPreferencesComponent::setStatus (const juce::String& message,
                                                   bool isError)
{
    status.setColour (juce::Label::textColourId,
                      isError ? ui::dangerColour() : ui::mutedTextColour());
    status.setText (isError ? deviceFacingError (message, helperExecutableOverride.isNotEmpty()) : message,
                    juce::dontSendNotification);
    status.setTooltip(status.getText());
    status.setDescription(status.getText());
}

bool HeadTrackingPreferencesComponent::isWebcamSourceSelected() const noexcept
{
    return sourceBox.getSelectedId()==webcamSourceId;
}

int HeadTrackingPreferencesComponent::selectedCameraIndex() const noexcept
{
    const auto choiceIndex = cameraBox.getSelectedId() - 1;
    if (choiceIndex >= 0 && choiceIndex < static_cast<int> (cameraChoices.size()))
        return cameraChoices[static_cast<size_t> (choiceIndex)].index;
    return persistedCameraIndex;
}

juce::String HeadTrackingPreferencesComponent::selectedCameraName() const
{
    const auto choiceIndex = cameraBox.getSelectedId() - 1;
    if (choiceIndex >= 0 && choiceIndex < static_cast<int> (cameraChoices.size()))
        return cameraChoices[static_cast<size_t> (choiceIndex)].name;
    return persistedCameraName;
}

head_tracking::ManagedWebcamSelectionPolicy HeadTrackingPreferencesComponent::selectedCameraPolicy() const noexcept
{
    return isWebcamSourceSelected() && cameraExplicitlySelected
        ? head_tracking::ManagedWebcamSelectionPolicy::explicitIndexAndName
        : head_tracking::ManagedWebcamSelectionPolicy::savedName;
}
} // namespace xtc
