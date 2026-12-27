#pragma once

#include "JuceIncludes.h"

#include "BusMatrixComponent.h"
#include "InlineFeatureHost.h"
#include "RoutingLayout.h"

#include "Persistence/AppStateStore.h"
#include "Routing/RoutingModel.h"
#include "Audio/Engine/AudioEngine.h"
#include "Measurements/RoomCorrectionApplyRequest.h"
#include "Ui/Spatial/ListeningControls.h"
#include "Ui/Spatial/PlaybackPresentation.h"
#include "Ui/Spatial/PlaybackReadiness.h"

#include <memory>
#include <functional>
#include <optional>
#include <vector>

namespace xtc
{
std::unique_ptr<juce::Component> createInputToneEditor(const InputToneConfig&,AppStateStore&,
    std::function<bool(const InputToneConfig&,juce::String&)>,bool live,std::function<void()> dismiss);
class PeqEditorComponent;
class ChannelPanelComponent;
class RoutingPresetCardComponent;
class InputSourceVolumeComponent;
class PlaybackSettingsComponent;
class PlaybackStatusComponent;
class LiveInputMonitorComponent;
class RoutingInteractionController;
class PlaybackOutputController;

class RoutingComponent : public juce::Component,
                         public juce::ChangeBroadcaster,
                         private juce::ChangeListener,
                         private juce::Timer,
                         private juce::AsyncUpdater
{
public:
    struct OutputProcessingStatus
    {
        juce::String text, tooltip;
    };
    OutputProcessingStatus getHardwareOutputProcessingStatus (int outputIndex) const;
    struct OutputIdentity { juce::String target, hardware, role; };
    // Presentation only: labels never select, copy, or rebind stored DSP.
    static OutputIdentity describeOutputIdentity(const RoutingState&,int,const RoutingState* layout=nullptr);
    OutputIdentity getHardwareOutputIdentity(int outputIndex) const;
    bool isHardwareOutputMatrixOwned(int outputIndex) const;


    struct HardwareOutputFirStatus
    {
        juce::String sourceText;
        juce::String stateText;
        measurements::RoomCorrectionApplyPhase phase =
            measurements::RoomCorrectionApplyPhase::none;
    };

    RoutingComponent (AppStateStore&, AudioEngine&);
    ~RoutingComponent() override;

    int getPreferredContentHeight (int width) const;
    void setPreferredContentSizeChangedCallback (std::function<void()> callback);
    void setBusMatrixStages (std::array<BusMatrixStageSnapshot, 3>);
    std::function<void(const BusMatrixEdit&)> onBusMatrixEdit;
    std::function<void(int,bool)> onBusStageBypassChanged;
    enum class PlaybackSetting { renderer, sourceTone, headphone, roomTone, filterTiming, deviceBuffer, hardwareInputMapping,
                                 outputAssignments, audioStatus, project, headphoneConnections, roomMeasurement, headphoneWornMeasurement };
    std::function<void(PlaybackSetting)> onPlaybackSettingRequested;
    std::function<ListeningSelection()> readListening;
    std::function<PlaybackPresentation()> readPlayback;
    std::function<PlaybackMeasurementOwner()> readMeasurementOwner;
    std::function<void(bool,bool)> editListening;
    std::function<void(bool)> editSpatialBypass,editStereoXtc,editDownmix;
    std::function<void()> editConventionalPlayback;
    std::function<void(bool)> editStereoTracking;
    std::function<void(double)> editTrackingDistance;
    std::function<void(avr::WindowsInputFormat)> editWindowsInput;
    std::function<void()> refreshWindowsInput;
    bool setAtmosGainDb(double,juce::String&);
    void showOutputReview();
    void setWorkbenchInputMode(bool);
    void setCanonicalNavigation(bool);
    void setInputMappingExpanded (bool);
    bool isInputMappingExpanded() const noexcept { return inputMappingExpanded; }
    void paint (juce::Graphics&) override;
    void resized() override;
    void visibilityChanged() override;

    std::vector<juce::String> getSpeakerLayout() const;
    bool setSpeakerLayout (const std::vector<juce::String>&, juce::String& error,bool usePlaybackLayout=true,
                           const RoutingState* assignmentBaseline=nullptr);
    PlaybackOutputController* playbackOutputs=nullptr;
    void attachPlaybackOutputs(PlaybackOutputController&);
    void detachPlaybackOutputs();
    bool setRoomCorrectionDelays (const std::vector<std::pair<int, double>>&, juce::String& error);
    int getHardwareOutputCount() const noexcept;
    juce::String activeSpeakerPosition(int index) const
    {
        return juce::isPositiveAndBelow(index,int(routingState.outputChannels.size()))
            ? routingState.outputChannels[size_t(index)].speakerPosition : juce::String{};
    }
    OutputRole getHardwareOutputRole (int outputIndex) const noexcept;
    OutputRole getLayoutOutputRole(int index) const noexcept;
    bool isHardwareOutputTr (int outputIndex) const noexcept;
    std::optional<measurements::RoomCorrectionTargetSnapshot>
        getCurrentRoomCorrectionTargetSnapshot() const;
    juce::String getHardwareOutputConvolutionStatus (int outputIndex) const;
    HardwareOutputFirStatus getHardwareOutputFirStatus (int outputIndex) const;
    void noteRoomCorrectionApplyPending (
        const measurements::RoomCorrectionApplyRequest&);
    std::function<void(const juce::String&)> onRoomCorrectionApplied;
    void adoptSystemPresetRouting();
    void openHardwareOutputEq (int outputIndex);
    void openInputToneEditor();
    std::function<ui::InlineFeatureHost*()> resolveInlineFeatureHost;
    void invalidateFeatureEditors();
    bool hasPendingLiveEdits() const noexcept;
    bool flushPendingLiveEdits(juce::String& error);
    void enablementChanged() override;
    bool setInputTone (const InputToneConfig&, juce::String& error);
    bool setDeviceResponse (int output, bool tactile, const OutputResponseCalibration& calibration,
                            std::uint64_t revision, std::uint64_t restore, int bank, juce::String& error);
    void showSceneEndpoint(int outputIndex,juce::Component& anchor);
    void chooseHardwareOutputConvolution (int outputIndex);
    void chooseHardwareOutputMultichannelConvolution (std::vector<int> outputIndices, std::function<bool()> current = {}, std::function<void()> installed = {});
    void clearHardwareOutputConvolution (int outputIndex);

private:
    friend struct RoutingRestoreTestAccess;
    friend struct RoutingInlineTestAccess;
    friend struct RcStartupRoleTestAccess;
    friend struct StagedRoomCorrectionTestAccess;
    friend struct ToneControlTestAccess;
    friend class ChannelPanelComponent;
    friend class RoutingPresetCardComponent;
    friend class InputSourceVolumeComponent;
    friend class PlaybackSettingsComponent;
    friend class RoutingInteractionController;

    ui::InlineFeatureHost& featureHost();
    bool presentFeature(std::unique_ptr<juce::Component>,const juce::String&);
    bool featureEditingAllowed() const;
    bool featureContextCurrent(std::uint64_t token,std::uint64_t revision,std::uint64_t restore,
                               int bank,const juce::String& topology) const;
    void checkFeatureContext();
    std::unique_ptr<ui::InlineFeatureHost> inlineEditors;
    juce::Component::SafePointer<ui::InlineFeatureHost> activeFeatureHost;
    juce::Component::SafePointer<juce::Component> activeFeatureEditor;
    std::uint64_t featureGeneration=0,featureRoutingRevision=0,featureRestoreGeneration=0;
    int featureBank=-1;juce::String featureTopology;
    void changeListenerCallback (juce::ChangeBroadcaster* source) override;
    void timerCallback() override;
    void handleAsyncUpdate() override;
    void refreshRoutingSnapshot();
    std::uint64_t observedRoutingRevision = 0;
    std::unique_ptr<LiveInputMonitorComponent> liveInputMonitor;
    void consumePendingRoomCorrectionRequest();
    void publishRoomCorrectionTargets();
    void loadRoomCorrectionApplyState();
    void saveRoomCorrectionApplyState();
    measurements::RoomCorrectionApplyOutputState&
        getOrCreateRoomCorrectionOutputState (int outputIndex);
    const measurements::RoomCorrectionApplyOutputState*
        findRoomCorrectionOutputState (int outputIndex) const;
    void markRoomCorrectionApplyRejected (
        const measurements::RoomCorrectionApplyRequest&,
        const juce::String& reason);
    void markRoomCorrectionApplyInstalled (
        const measurements::RoomCorrectionApplyRequest&);
    void clearRoomCorrectionProvenanceForManualChanges (
        const RoutingState& previous,
        const RoutingState& next);
    void restoreState();
    void tryRestoreSavedRouting();
    RoutingState desiredRoutingState() const;
    void saveState() const;
    bool syncEngineToState (juce::String* failureReason = nullptr);
    void rebuildChannelPanels();
    void refreshChannelPanelsAfterStateChange();
    RoutingLayoutInput makeLayoutInput (int width) const;
    void refreshLinkState();
    void applyLinkedChannelCopies (ChannelLayer layer, int hostChannel);
    int findLinkGroupIndex (ChannelLayer layer, int channelIndex) const;
    bool isLinkGroupHost (int groupIndex, int channelIndex) const;
    bool isLinkGroupSlave (int groupIndex, int channelIndex) const;
    void handleLinkButtonPressed (ChannelLayer layer, int channelIndex, juce::Component& targetComponent);
    void createLinkGroup (ChannelLayer layer, int hostChannel);
    void removeLinkGroup (int groupIndex);
    void addChannelToLinkGroup (int groupIndex, int channelIndex);
    void removeChannelFromLinkGroup (int groupIndex, int channelIndex);
    void chooseConvolutionFile (ChannelLayer layer, int channelIndex);
    juce::String buildConvolutionStatusText (ChannelLayer layer, int channelIndex) const;
    juce::String buildConvolutionStatusTooltip (ChannelLayer layer, int channelIndex) const;
    bool hasPendingConvolutionRestore (ChannelLayer layer, int channelIndex) const;
    void setInputPreampDb (double inputPreampDb);
    void openPeqEditor (ChannelLayer layer, int channelIndex);
    ChannelDspConfig& getMutableChannelConfig (ChannelLayer layer, int channelIndex);
    const ChannelDspConfig& getChannelConfig (ChannelLayer layer, int channelIndex) const;
    void savePresetAsNew();
    void savePresetOverwrite();
    void renameSelectedPreset();
    void deleteSelectedPreset();
    void loadSelectedPreset();
    void refreshRoutingValidationConsole();
    juce::String buildRoutingValidationLog() const;

    bool workbenchInputMode=false,canonicalNavigation=false;
    AppStateStore& appStateStore;
    AudioEngine& audioEngine;
    RoutingState routingState;
    // A failed/deferred restore is user intent, not the engine's fallback state.
    std::optional<RoutingState> pendingSavedRouting;
    std::optional<std::uint64_t> lastRestoreAttemptGeneration;
    juce::String savedRoutingRestoreStatus;
    bool savedRoutingRestoreFailed = false;
    std::vector<RoutingPreset> presets;
    std::unique_ptr<RoutingPresetCardComponent> presetCardComponent;
    std::unique_ptr<BusMatrixComponent> busMatrixEditor;
    std::unique_ptr<InputSourceVolumeComponent> inputSourceVolume;
    std::unique_ptr<PlaybackSettingsComponent> playbackSettings;
    std::unique_ptr<PlaybackStatusComponent> playbackStatus;
    juce::TextButton inputMappingToggle { "Hardware input mapping" };
    bool inputMappingExpanded = false;
    std::unique_ptr<RoutingInteractionController> interactionController;


    juce::Rectangle<int> presetCard;
    juce::String selectedRoutingPresetName;
    juce::String lastMeasurementApplyStatus;
    measurements::RoomCorrectionApplyState roomCorrectionApplyState;
    std::function<void()> preferredContentSizeChangedCallback;
    bool channelPanelRefreshPending = false;
    bool installingRoomCorrectionRequest = false;
    bool inputVolumeSavePending = false;
};
}
