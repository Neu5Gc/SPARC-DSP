#pragma once

#include "HeadTracking/HeadTrackingService.h"
#include "JuceIncludes.h"

#include <atomic>
#include <functional>
#include <memory>
#include <vector>

namespace xtc
{
class AppStateStore;

/** Preferences card for device-neutral, local head-tracking inputs. */
class HeadTrackingPreferencesComponent final : public juce::Component,
                                               private juce::AsyncUpdater
{
public:
    HeadTrackingPreferencesComponent (AppStateStore&,
                                      head_tracking::HeadTrackingService&);
    ~HeadTrackingPreferencesComponent() override;

    int getPreferredHeight (int width) const noexcept;
    void setPreferredHeightChangedCallback (std::function<void()> callback);
    void paint (juce::Graphics&) override;
    void resized() override;
    void visibilityChanged() override;
    void activatePage();
    bool requestTracker(bool webcam,bool enable,std::function<void(juce::String,bool)> completion);
    std::function<void(juce::String,bool)> trackerCompletion;

private:
    friend struct HeadTrackingPreferencesTestAccess;
    struct CameraChoice
    {
        int index = -1;
        juce::String name;
    };

    class CameraEnumerationJob;
    class ConfigApplyJob;

    struct PendingApplyResult
    {
        int generation = 0;
        bool succeeded = false;
        head_tracking::HeadTrackingConfig resolvedConfig;
        juce::String error;
    };

    void applySettings();
    void beginConfigApply (head_tracking::HeadTrackingConfig);
    void finishConfigApplyFromWorker (PendingApplyResult);
    void consumePendingConfigApply();
    void persistAppliedConfig (const head_tracking::HeadTrackingConfig&);
    void updateSourceControls (bool notifyHeightChange);
    void beginCameraEnumeration (bool installRequested = false);
    bool trackerMissing = true, installing = false;
    std::shared_ptr<std::atomic<bool>> cancelInstall;
    void finishCameraEnumerationFromWorker (int generation,
                                            std::vector<CameraChoice>,
                                            juce::String error);
    void handleAsyncUpdate() override;
    void consumePendingCameraEnumeration();
    void rebuildCameraChoices();
    void updateHelperStatus();
    void setStatus (const juce::String&, bool isError);
    [[nodiscard]] bool isWebcamSourceSelected() const noexcept;
    [[nodiscard]] int selectedCameraIndex() const noexcept;
    [[nodiscard]] juce::String selectedCameraName() const;
    [[nodiscard]] head_tracking::ManagedWebcamSelectionPolicy selectedCameraPolicy() const noexcept;

    AppStateStore& appStateStore;
    head_tracking::HeadTrackingService& headTrackingService;
    juce::ThreadPool controlPool { 1 };
    juce::CriticalSection resultLock;
    std::function<void()> preferredHeightChangedCallback;

    int cameraEnumerationGeneration = 0;
    int configApplyGeneration = 0;
    int pendingCameraGeneration = 0;
    bool cameraEnumerationBusy = false;
    bool configApplyBusy = false;
    bool cameraEnumerationAttempted = false;
    bool cameraExplicitlySelected = false;
    std::atomic<bool> cameraResultPending { false };
    std::atomic<bool> configApplyResultPending { false };
    std::vector<CameraChoice> cameraChoices;
    std::vector<CameraChoice> pendingCameraChoices;
    juce::String pendingCameraError;
    PendingApplyResult pendingApplyResult;
    juce::String deferredApplyStatus;
    bool deferredApplyStatusIsError = false;
    juce::String persistedCameraName;
    int persistedCameraIndex = -1;
    // Product UI leaves this empty: runtime paths resolve relative to this app.
    juce::String helperExecutableOverride;

    juce::Label title { {}, juce::String::fromUTF8("헤드 트래킹 입력") };
    juce::Label description;
    juce::ToggleButton enabledToggle { juce::String::fromUTF8("사용") };
    juce::Label sourceLabel { {}, juce::String::fromUTF8("소스") };
    juce::ComboBox sourceBox;
    juce::Label portLabel { {}, "OpenTrack UDP port" };
    juce::TextEditor portEditor;
    juce::Label cameraLabel { {}, juce::String::fromUTF8("카메라") };
    juce::ComboBox cameraBox;
    juce::TextButton refreshCamerasButton { juce::String::fromUTF8("카메라 새로 고침") };
    juce::Label qualityLabel { {}, juce::String::fromUTF8("추적 품질") };
    juce::ComboBox qualityBox;
    juce::Label targetFpsLabel { {}, juce::String::fromUTF8("목표 FPS") };
    juce::TextEditor targetFpsEditor;
    juce::Label helperStatus;
    juce::Label staleTimeoutLabel { {}, juce::String::fromUTF8("데이터 만료 시간 (ms)") };
    juce::TextEditor staleTimeoutEditor;
    juce::TextButton applyButton { juce::String::fromUTF8("적용") };
    juce::Label status;
};
} // namespace xtc
