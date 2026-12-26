#include "SceneEndpointEditor.h"
#include "RoutingComponent.h"
#include "PlaybackOutputController.h"
#include "Audio/Routing/RoutingDsp.h"

#include "ChannelPanelComponent.h"
#include "PeqEditorComponent.h"
#include "Routing/CorrectionEq.h"
#include "RoutingInteractionController.h"
#include "RoutingLayout.h"
#include "ResponsiveCardLayout.h"
#include "RoutingToolbarComponents.h"
#include "PlaybackInputMonitor.h"
#include "UiTheme.h"

#include "Routing/InputConvolutionOperations.h"
#include "Persistence/RoutingStateSerializer.h"
#include "Measurements/RoomCorrectionApplyRequest.h"
#include "Measurements/OmnidirectionalMeasurementPolicy.h"
#include "Routing/LinkGroupOperations.h"
#include "Routing/RoutingPresetOperations.h"

#include <algorithm>
#include <cmath>
#include <set>
#include <utility>

namespace xtc
{
namespace
{
class InputToneEditor final : public juce::Component, public ui::InlineFeatureEditor, private juce::Timer
{
public:
    InputToneEditor (const InputToneConfig& initial, AppStateStore& store,
                     std::function<bool(const InputToneConfig&, juce::String&)> install,
                     bool live, std::function<void()> dismiss)
        : draft (initial), applyConfig (std::move (install)), liveMode (live), dismissEditor (std::move (dismiss))
    {
        setComponentID ("playback.inputTone.editor");
        enabled.setButtonText (juce::String::fromUTF8("콘텐츠 EQ 사용"));
        enabled.setComponentID ("playback.inputTone.enabled");
        enabled.setToggleState (draft.enabled, juce::dontSendNotification);
        enabled.onClick = [this] { draft.enabled = enabled.getToggleState(); queueEdit(); };
        addAndMakeVisible (enabled);
        const auto guidance=fullDescription+" "+(liveMode
            ?juce::String::fromUTF8("변경은 잠시 후 재생에 반영됩니다. 닫기는 마지막 변경도 반영하며 이미 반영된 값은 유지됩니다.")
            :juce::String::fromUTF8("편집 중인 음원 EQ는 적용하면 들을 수 있습니다."));
        enabled.setTooltip(guidance);enabled.setDescription(guidance);
        setDescription(guidance);
        ChannelDspConfig editable;
        editable.gainDb = initial.gainDb;
        editable.peqBands = initial.peqBands;
        editor = std::make_unique<PeqEditorComponent> (editable, false, store,
            [this] (const ChannelDspConfig& value)
            { draft.gainDb = value.gainDb; draft.peqBands = value.peqBands; queueEdit(); });
        editor->setPreviewNotice (liveMode?juce::String::fromUTF8("음원 EQ · 변경은 잠시 후 재생에 반영됩니다. 닫아도 이미 반영된 값은 유지됩니다."):juce::String::fromUTF8("편집 중인 음원 EQ · 적용하면 들을 수 있습니다"),false);
        viewport.setViewedComponent (editor.get(), false);
        viewport.setScrollBarsShown (true, false);
        addAndMakeVisible (viewport);
        status.setColour (juce::Label::textColourId, ui::textColour());
        status.setComponentID ("playback.inputTone.result");
        status.setMinimumHorizontalScale(1.f);status.setJustificationType(juce::Justification::topLeft);status.setFont(juce::FontOptions(15.f));
        addAndMakeVisible (status);
        apply.setButtonText (juce::String::fromUTF8("적용"));
        apply.setComponentID ("playback.inputTone.apply");
        cancel.setButtonText (liveMode?juce::String::fromUTF8("닫기"):juce::String::fromUTF8("취소"));
        cancel.setComponentID ("playback.inputTone.close");
        cancel.setTooltip(guidance);cancel.setDescription(guidance);
        ui::stylePrimaryButton (apply);
        ui::styleSecondaryButton (cancel);
        addAndMakeVisible (apply);
        addAndMakeVisible (cancel);
        discard.setButtonText(juce::String::fromUTF8("대기 변경을 버리고 닫기"));
        discard.setComponentID("playback.inputTone.discardPending");
        ui::styleSecondaryButton(discard);addAndMakeVisible(discard);discard.setVisible(false);
        discard.onClick=[this]{dirty=false;close();};
        apply.setVisible (!liveMode);
        apply.onClick = [this]
        {
            if (liveMode) { flushPending(); return; }
            dirty = true;
            if (flushPending()) close();
        };
        cancel.onClick = [this] { requestClose(); };
        setSize (1040, 760);
    }

    ~InputToneEditor() override { stopTimer(); }
    void requestInlineClose() override {requestClose();}
    void setInlineDismissCallback(std::function<void()> callback) override {dismissEditor=std::move(callback);}
    int inlineViewportMinimumHeight() const noexcept override {return 220;}
    bool hasPendingLiveEdits() const noexcept override {return liveMode&&dirty;}
    bool flushPendingLiveEdits(juce::String& error) override {return !hasPendingLiveEdits()||flushPending(&error);}
    bool keyPressed (const juce::KeyPress& key) override
    {
        if (key == juce::KeyPress::escapeKey) { requestClose(); return true; }
        return false;
    }
    void paint (juce::Graphics& g) override { g.fillAll (ui::bodyColour()); }
    void parentHierarchyChanged() override {if(editor)resized();}
    void resized() override
    {
        // Only a mounted inline host supplies Back. Standalone live editors
        // retain Close, including its guarded flush and retry behavior.
        const bool hosted=liveMode&&findParentComponentOfClass<ui::InlineFeatureHost>()!=nullptr;
        cancel.setVisible(!hosted);
        const bool compact=getHeight()<360;
        auto area=getLocalBounds().reduced(compact?10:16);
        enabled.setBounds(area.removeFromTop(compact?28:30));
        const auto heightFor=[&](const juce::Label& label)
        {const auto border=label.getBorderSize();return std::max(24,(int)std::ceil(ui::calculateTextHeight(label.getText(),(float)std::max(1,area.getWidth()-border.getLeftAndRight()),label.getFont(),ui::textColour()))+border.getTopAndBottom()+6);};
        const bool hasActions=cancel.isVisible()||apply.isVisible()||discard.isVisible();
        auto actions=area.removeFromBottom(hasActions?34:0);
        cancel.setBounds(juce::Rectangle<int>{});apply.setBounds(juce::Rectangle<int>{});discard.setBounds(juce::Rectangle<int>{});
        if(cancel.isVisible()){cancel.setBounds(actions.removeFromRight(110));actions.removeFromRight(10);}
        if(apply.isVisible()){apply.setBounds(actions.removeFromRight(110));actions.removeFromRight(10);}
        if(discard.isVisible())discard.setBounds(actions.removeFromRight(230));
        const bool hasStatus=status.getText().isNotEmpty();status.setVisible(hasStatus);
        status.setBounds(hasStatus?area.removeFromBottom(heightFor(status)):juce::Rectangle<int>{});
        if(hasStatus)area.removeFromBottom(4);
        viewport.setBounds (area);
        const auto width = juce::jmax (1, area.getWidth() - viewport.getScrollBarThickness());
        editor->setCompactPresentation(getHeight()<680);
        editor->setSize (width, editor->getPreferredContentHeight (width));
    }
private:
    void queueEdit()
    {
        dirty = true;
        if (! liveMode) return;
        // Keep the first pending edit's monotonic deadline. A shared JUCE
        // timer wake-up may arrive early; later edits must not move this time.
        if (! isTimerRunning())
        {
            pendingInstallDeadlineMs = juce::Time::getMillisecondCounterHiRes() + 160.0;
            startTimer (160);
        }
        const auto pending=juce::String::fromUTF8("변경 반영 대기 중 · 닫기는 마지막 변경도 반영합니다. 이미 반영된 값은 되돌리지 않습니다.");
        status.setTooltip(pending);status.setDescription(pending);
        status.setText (juce::String::fromUTF8("변경 반영 대기 중"), juce::dontSendNotification);
        resized();
    }
    void timerCallback() override
    {
        const auto remainingMs = pendingInstallDeadlineMs - juce::Time::getMillisecondCounterHiRes();
        if (remainingMs > 0.0)
        {
            startTimer (juce::jmax (1, (int) std::ceil (remainingMs)));
            return;
        }
        stopTimer();
        flushPending();
    }
    bool flushPending(juce::String* failure=nullptr)
    {
        stopTimer();
        if (! dirty) return true;
        juce::String error;
        if (! validInputToneConfig (draft)) error = juce::String::fromUTF8("음원 EQ 값이 잘못되었습니다. 현재 소리를 유지합니다.");
        const juce::Component::SafePointer<InputToneEditor> safe(this);
        const bool installed = error.isEmpty() && applyConfig && applyConfig (draft, error);
        if (!safe) {if(failure)*failure=juce::String::fromUTF8("변경을 저장하는 동안 음원 EQ 편집기가 닫혔습니다.");return false;}
        if (! installed && liveMode && failure == nullptr && isTransientRoutingError (error))
        {
            // An earlier change is still fading in. Keep this one and try again.
            pendingInstallDeadlineMs = juce::Time::getMillisecondCounterHiRes();
            startTimer (30);
            return false;
        }
        if (! installed)
        {
            closeWhenInstalled = false;
            if(error.isEmpty())error=juce::String::fromUTF8("음원 EQ를 설치하지 못했습니다.");
            if(failure)*failure=error;
            status.setText(juce::String::fromUTF8("마지막 변경을 반영하지 못했습니다. 재시도하거나 대기 변경을 버리고 다시 여세요."),juce::dontSendNotification);
            status.setTooltip(juce::String::fromUTF8("상세 원인: ")+error);
            status.setDescription(status.getText()+" "+status.getTooltip());
            if(liveMode){apply.setButtonText(juce::String::fromUTF8("재시도"));apply.setVisible(true);discard.setVisible(true);discard.setTooltip(juce::String::fromUTF8("아직 반영하지 못한 변경만 버립니다. 이미 반영된 EQ는 유지됩니다."));cancel.setButtonText(juce::String::fromUTF8("반영 후 닫기"));}
            resized();
            return false;
        }
        dirty = false;
        const auto installedNotice=juce::String::fromUTF8("음원 EQ 변경을 반영했습니다. 닫아도 이 값이 유지됩니다.");
        status.setTooltip(installedNotice);status.setDescription(installedNotice);
        status.setText (juce::String::fromUTF8("음원 EQ 변경을 반영했습니다."), juce::dontSendNotification);
        if(liveMode){apply.setVisible(false);discard.setVisible(false);cancel.setButtonText(juce::String::fromUTF8("닫기"));}
        resized();
        if (std::exchange (closeWhenInstalled, false)) close();
        return true;
    }
    void requestClose()
    {
        const juce::Component::SafePointer<InputToneEditor> safe (this);
        closeWhenInstalled = liveMode && dirty;
        const bool closing = closeWhenInstalled;
        if ((liveMode && !flushPending()) || closing || !safe) return;
        close();
    }
    void close()
    {
        stopTimer();
        if(dismissEditor){dismissEditor();return;}
        if (auto* window = findParentComponentOfClass<juce::DialogWindow>()) window->exitModalState (0);
    }
    const juce::String fullDescription=juce::String::fromUTF8("공간·장치 보정 전 모든 음원과 SUB/TR에 공통 적용됩니다. 측정 신호는 제외하며 출력 전환에도 유지됩니다. 증폭해도 음량이 자동으로 낮아지지 않으니 출력 피크를 확인하세요.");
    InputToneConfig draft;
    std::function<bool(const InputToneConfig&, juce::String&)> applyConfig;
    bool liveMode=false, dirty=false, closeWhenInstalled=false;
    double pendingInstallDeadlineMs=0.0;
    std::function<void()> dismissEditor;
    juce::ToggleButton enabled;
    juce::Label status;
    juce::TextButton apply, cancel, discard;
    std::unique_ptr<PeqEditorComponent> editor;
    juce::Viewport viewport;
};

} // namespace

std::unique_ptr<juce::Component> createInputToneEditor (
    const InputToneConfig& initial, AppStateStore& store,
    std::function<bool(const InputToneConfig&, juce::String&)> install,
    bool live, std::function<void()> dismiss)
{
    return std::make_unique<InputToneEditor>(initial,store,std::move(install),live,std::move(dismiss));
}

namespace
{
constexpr int cardCorner = 18;

const auto bodyColour = ui::bodyColour();
const auto cardColour = ui::cardColour();
const auto panelBaseColour = juce::Colour (0xffd9d9d9);
const auto accentColour = ui::accentColour();
const auto textColour = ui::textColour();
const auto controlBackgroundColour = ui::controlBackgroundColour();

const std::array<juce::Colour, 6> linkPalette {
    juce::Colour (0xffe69f00),
    juce::Colour (0xff56b4e9),
    juce::Colour (0xff009e73),
    juce::Colour (0xfff0e442),
    juce::Colour (0xff0072b2),
    juce::Colour (0xffd55e00)
};

juce::Colour colourForGroup (int colourId)
{
    if (colourId < 0)
        return panelBaseColour;

    return panelBaseColour.interpolatedWith (linkPalette[(size_t) (colourId % (int) linkPalette.size())], 0.20f);
}

bool convolutionAssignmentsMatch (const InputConvolutionConfig& left,
                                  const InputConvolutionConfig& right) noexcept
{
    return left.mode == right.mode
        && left.filePath == right.filePath
        && left.sourceChannelIndex == right.sourceChannelIndex;
}

const InputConvolutionConfig* convolutionAssignment (
    const RoutingState& state, ChannelLayer layer, int channelIndex)
{
    switch (layer)
    {
        case ChannelLayer::inputSource:
            return juce::isPositiveAndBelow (channelIndex, (int) state.inputChannels.size())
                ? &state.inputChannels[(size_t) channelIndex].convolution : nullptr;
        case ChannelLayer::hardwareOutput:
            return juce::isPositiveAndBelow (channelIndex, (int) state.outputChannels.size())
                ? &state.outputChannels[(size_t) channelIndex].convolution : nullptr;
    }
    return nullptr;
}

bool hasAssignedConvolution (const InputConvolutionConfig* config)
{
    return config != nullptr && (config->mode == InputConvolutionMode::customFile
                                || config->mode == InputConvolutionMode::matrixFile);
}

juce::String effectiveRequestId (
    const measurements::RoomCorrectionApplyRequest& request)
{
    return request.requestId.isNotEmpty()
        ? request.requestId
        : "legacy-" + request.createdUtc;
}

// Read only the envelope. A failed validation must not supply channel numbers.
juce::String applyRequestFileId (const juce::File& file)
{
    const auto envelope = juce::JSON::parse (file);
    const auto id = envelope["requestId"].isString() ? envelope["requestId"].toString() : juce::String();
    if (id.isEmpty() && envelope["schema"].toString() == "sparc-room-correction-apply-v2"
        && envelope["createdUtc"].isString() && envelope["createdUtc"].toString().isNotEmpty())
        return "legacy-" + envelope["createdUtc"].toString();
    return id;
}

juce::String effectiveMeasurementStableId (
    const measurements::RoomCorrectionChannelRequest& channel)
{
    return channel.measurementStableId.isNotEmpty()
        ? channel.measurementStableId
        : "legacy-output-" + juce::String (channel.outputChannel + 1);
}

juce::String effectiveMeasurementDisplayName (
    const measurements::RoomCorrectionChannelRequest& channel)
{
    return channel.measurementDisplayName.isNotEmpty()
        ? channel.measurementDisplayName
        : "Output " + juce::String (channel.outputChannel + 1) + " measurement";
}

bool archiveClaimedRequest (const juce::File& claimed,
                            const juce::File& archive,
                            juce::String& error)
{
    const auto temporary = archive
        .getSiblingFile (archive.getFileName() + ".tmp")
        .getNonexistentSibling (false);
    if (! claimed.copyFileTo (temporary))
    {
        error = "Could not copy the claimed Apply request into its archive.";
        return false;
    }

    const auto published = archive.existsAsFile()
        ? temporary.replaceFileIn (archive)
        : temporary.moveFileTo (archive);
    if (! published)
    {
        temporary.deleteFile();
        error = "Could not publish the claimed Apply request archive atomically.";
        return false;
    }

    if (! claimed.deleteFile())
    {
        const auto duplicate = claimed.getParentDirectory()
            .getNonexistentChildFile (
                "archived-copy-measurement-room-correction", ".json", false);
        if (! claimed.moveFileTo (duplicate))
        {
            error = "The Apply request was archived, but its in-flight copy could not be retired.";
            return false;
        }
    }

    error.clear();
    return true;
}

void preserveUnarchivedClaim (const juce::File& claimed,
                              const juce::String& disposition)
{
    if (! claimed.existsAsFile())
        return;

    const auto preserved = claimed.getParentDirectory()
        .getNonexistentChildFile (
            "archive-failed-" + disposition
                + "-measurement-room-correction",
            ".json", false);
    if (! claimed.moveFileTo (preserved))
        juce::Logger::writeToLog (
            "Could not quarantine an unarchived Measurements correction request; "
            "its in-flight file remains available for retry.");
}

}

RoutingComponent::RoutingComponent (AppStateStore& stateStore, AudioEngine& engineToUse)
    : appStateStore (stateStore),
      audioEngine (engineToUse)
{
    presetCardComponent = std::make_unique<RoutingPresetCardComponent> (*this);
    busMatrixEditor = std::make_unique<BusMatrixComponent>();
    busMatrixEditor->readInputMeters = [this]
    {
        BusMatrixComponent::InputPeaks peaks;
        for (int channel = 0; channel < maximumProcessorInputChannels; ++channel)
            peaks[(size_t) channel] = audioEngine.getRuntimeInputPeak (channel);
        return peaks;
    };
    busMatrixEditor->onEdit = [this] (const BusMatrixEdit& edit)
    {
        if (audioEngine.isUsingPhysicalInput()&&onBusMatrixEdit) onBusMatrixEdit (edit);
    };
    busMatrixEditor->onBypassChanged = [this](int stage,bool bypassed)
    { if(audioEngine.isUsingPhysicalInput()&&onBusStageBypassChanged)onBusStageBypassChanged(stage,bypassed); };
    busMatrixEditor->onPreferredHeightChanged = [this]
    {
        resized();
        if (preferredContentSizeChangedCallback)
            preferredContentSizeChangedCallback();
    };
    inputSourceVolume = std::make_unique<InputSourceVolumeComponent> (*this);
    inputSourceVolume->onPreferredHeightChanged = [this]
    {
        resized();
        if(preferredContentSizeChangedCallback)preferredContentSizeChangedCallback();
    };
    liveInputMonitor=std::make_unique<LiveInputMonitorComponent>(audioEngine);
    // The output history meter stops while Details is folded. Input levels
    // follow the visible input panel instead, including in compact mode.
    liveInputMonitor->onInputPeak = [volume = juce::Component::SafePointer<InputSourceVolumeComponent> (inputSourceVolume.get())] (const auto& text)
    {
        if (volume != nullptr) volume->setInputPeakText (text);
    };
    addAndMakeVisible(*liveInputMonitor);
    playbackStatus=std::make_unique<PlaybackStatusComponent>(audioEngine);
    playbackStatus->readMeasurementOwner=[this]{return readMeasurementOwner?readMeasurementOwner():PlaybackMeasurementOwner::none;};
    playbackStatus->readOutputRecovery=[this](PlaybackRecoveryAction current)
    {return playbackOutputs?playbackOutputRecoveryAction(current,playbackOutputs->state(),(int)playbackOutputs->outputLabels().size(),playbackOutputs->rendererRetryAvailable(),audioEngine.getOutputTopologyIdentifier()):current;};
    playbackStatus->onPreferredHeightChanged=[this]
    {resized();if(preferredContentSizeChangedCallback)preferredContentSizeChangedCallback();};
    playbackStatus->onRecovery=[this](PlaybackRecoveryAction action)
    {
        if(action==PlaybackRecoveryAction::outputReview){showOutputReview();return;}
        if(!onPlaybackSettingRequested)return;
        switch(action)
        {
            case PlaybackRecoveryAction::audioDevices:onPlaybackSettingRequested(PlaybackSetting::deviceBuffer);break;
            case PlaybackRecoveryAction::renderer:onPlaybackSettingRequested(PlaybackSetting::renderer);break;
            case PlaybackRecoveryAction::outputAssignments:onPlaybackSettingRequested(PlaybackSetting::outputAssignments);break;
            case PlaybackRecoveryAction::audioStatus:onPlaybackSettingRequested(PlaybackSetting::audioStatus);break;
            case PlaybackRecoveryAction::project:onPlaybackSettingRequested(PlaybackSetting::project);break;
            case PlaybackRecoveryAction::headphoneConnections:onPlaybackSettingRequested(PlaybackSetting::headphoneConnections);break;
            case PlaybackRecoveryAction::roomMeasurement:onPlaybackSettingRequested(PlaybackSetting::roomMeasurement);break;
            case PlaybackRecoveryAction::headphoneWornMeasurement:onPlaybackSettingRequested(PlaybackSetting::headphoneWornMeasurement);break;
            case PlaybackRecoveryAction::outputReview:break;
            case PlaybackRecoveryAction::none:break;
        }
    };
    playbackStatus->read=[this]{
        if(readPlayback)return readPlayback();
        const auto accepted=audioEngine.getAcceptedSpatialState();
        const auto* installed=accepted.graph?&accepted.graph->design().configuration:nullptr;
        return makePlaybackPresentation(installed?*installed:spatial::SpatialConfiguration{},installed,
            accepted.spatialEnabled,audioEngine.getSpatialFault(),false,false,{},{});
    };
    addAndMakeVisible(*playbackStatus);
    addAndMakeVisible (*inputSourceVolume);
    interactionController = std::make_unique<RoutingInteractionController> (*this);
    addAndMakeVisible (*presetCardComponent);
    if(appStateStore.isProjectSession())presetCardComponent->setVisible(false);
    addChildComponent (*busMatrixEditor);
    playbackSettings = std::make_unique<PlaybackSettingsComponent> (*this);
    playbackSettings->onPreferredHeightChanged=[this]
    {resized();if(preferredContentSizeChangedCallback)preferredContentSizeChangedCallback();};
    addAndMakeVisible (*playbackSettings);
    inputMappingToggle.setComponentID ("playback.inputMapping");
    ui::styleSecondaryButton (inputMappingToggle);
    inputMappingToggle.onClick = [this]
    {
        if(canonicalNavigation||!audioEngine.isUsingPhysicalInput())return;
        if(appStateStore.isProjectSession()&&onPlaybackSettingRequested)
            onPlaybackSettingRequested(PlaybackSetting::hardwareInputMapping);
        else setInputMappingExpanded(!inputMappingExpanded);
    };
    addAndMakeVisible (inputMappingToggle);

    // Playback never exposes output stages, including before the main window
    // supplies the first graph snapshot during startup/restoration.
    std::array<BusMatrixStageSnapshot, 3> initialStages;
    initialStages[0].title = juce::String::fromUTF8("입력 -> 장면");
    initialStages[0].status = juce::String::fromUTF8("공간 처리 입력 설정 대기 중입니다.");
    setBusMatrixStages (std::move (initialStages));

    audioEngine.getDeviceManager().addChangeListener (this);
    audioEngine.addChangeListener (this);
    restoreState();
    loadRoomCorrectionApplyState();
    ui::applyThemeRecursively (*this);
    refreshRoutingValidationConsole();
    publishRoomCorrectionTargets();
    startTimer (500);
}

RoutingComponent::~RoutingComponent()
{
    invalidateFeatureEditors();
    inlineEditors.reset();
    cancelPendingUpdate();
    stopTimer();
    measurements::roomCorrectionTargetSnapshotFile (appStateStore.getSharedFilterDirectory()).deleteFile();
    saveState();
    audioEngine.getDeviceManager().removeChangeListener (this);
    audioEngine.removeChangeListener (this);
}

int RoutingComponent::getPreferredContentHeight (int width) const
{
    if(inlineEditors&&inlineEditors->active())
    {
        if(auto* viewport=findParentComponentOfClass<juce::Viewport>())return std::max(240,viewport->getHeight());
        return std::max(240,getHeight());
    }
    if(canonicalNavigation&&!workbenchInputMode)return 120+playbackSettings->getPreferredHeight();
    if(workbenchInputMode)
    {
        const auto input=makeLayoutInput(width);
        return (canonicalNavigation?28:100)+input.inputSourceVolumeHeight+input.liveInputHeight+input.busMatrixEditorHeight+(input.showInputMapping?46:0);
    }
    return RoutingLayoutCalculator::calculate (makeLayoutInput (width)).contentHeight;
}

void RoutingComponent::setPreferredContentSizeChangedCallback (std::function<void()> callback)
{
    preferredContentSizeChangedCallback = std::move (callback);
}

void RoutingComponent::setBusMatrixStages (std::array<BusMatrixStageSnapshot, 3> stages)
{
    std::vector<juce::String> names;
    if(auto* device=audioEngine.getDeviceManager().getCurrentAudioDevice())
    {
        const auto active=device->getActiveInputChannels();const auto channels=device->getInputChannelNames();
        for(int physical=active.findNextSetBit(0);physical>=0&&names.size()<maximumProcessorInputChannels;physical=active.findNextSetBit(physical+1))
            names.push_back(juce::String(physical+1)+": "+channels[physical]);
    }
    if(liveInputMonitor)liveInputMonitor->setHardwareNames(std::move(names));
    stages[1].visible = stages[2].visible = false;
    if (busMatrixEditor != nullptr)
        busMatrixEditor->setStages (std::move (stages));
}

void RoutingComponent::setInputMappingExpanded (bool expanded)
{
    if(canonicalNavigation)return; // Scene owns source mapping in the unified editor.
    expanded=expanded&&audioEngine.isUsingPhysicalInput();
    if (inputMappingExpanded == expanded) return;
    inputMappingExpanded = expanded;
    inputMappingToggle.setButtonText (expanded ? juce::String::fromUTF8("물리 입력 매핑 접기") : juce::String::fromUTF8("물리 입력 매핑"));
    busMatrixEditor->setVisible (expanded);
    resized();
    if (preferredContentSizeChangedCallback) preferredContentSizeChangedCallback();
}

RoutingLayoutInput RoutingComponent::makeLayoutInput (int width) const
{
    RoutingLayoutInput input;
    input.width = width;
    input.showPresetSection = !appStateStore.isProjectSession();
    if (auto* viewport = findParentComponentOfClass<juce::Viewport>())
        input.availableHeight = viewport->getHeight();
    const auto frame = canonicalNavigation && workbenchInputMode
        ? ui::cardFrame (juce::jmax (1, width)) : RoutingLayoutCalculator::contentFrame (width);
    const auto contentWidth = frame.getWidth() - 36;
    input.presetContentHeight = presetCardComponent->getPreferredHeight (contentWidth);
    input.inputSourceVolumeHeight = inputSourceVolume->getPreferredHeight(width);
    input.liveInputHeight=LiveInputMonitorComponent::preferredHeight;
    const int statusWidth=juce::jmin(width>=1400?1500:RoutingLayoutCalculator::maximumHardwareCardWidth,frame.getWidth());
    input.playbackStatusHeight=playbackStatus->getPreferredHeight(statusWidth);
    input.showInputMapping=!canonicalNavigation&&audioEngine.isUsingPhysicalInput();
    input.playbackSettingsHeight = playbackSettings->getPreferredHeight();
    input.busMatrixEditorHeight = input.showInputMapping&&inputMappingExpanded && busMatrixEditor != nullptr
        ? busMatrixEditor->getPreferredHeight (frame.getWidth()) : 0;

    return input;
}

void RoutingComponent::paint (juce::Graphics& g)
{
    g.fillAll (bodyColour);
    if(inlineEditors&&inlineEditors->active())return;

    // The workbench already supplies the page heading.
    if (canonicalNavigation && workbenchInputMode) return;
    for (const auto& card : { presetCard })
        ui::paintCard (g, card, (float) cardCorner);

    g.setColour (textColour);
    g.setFont (juce::FontOptions (30.0f, juce::Font::bold));
    const auto frame = canonicalNavigation && workbenchInputMode
        ? ui::cardFrame (juce::jmax (1, getWidth())) : RoutingLayoutCalculator::contentFrame (getWidth());
    xtc::ui::drawText (g, workbenchInputMode ? juce::String::fromUTF8("입력 모니터") : juce::String::fromUTF8("재생"), frame.getX() + 4, frame.getY(),
                       frame.getWidth() - 8, 32, juce::Justification::left, false);
    g.setColour (textColour);
    g.setFont (juce::FontOptions (22.0f));
    xtc::ui::drawText (g, juce::String::fromUTF8("적용된 처리·실제 수신 입력·출력 전달"),
                frame.getX() + 4, frame.getY() + 32, frame.getWidth() - 8, 22,
                juce::Justification::left, false);

    auto drawCardTitle = [&g] (juce::Rectangle<int> area, const juce::String& title)
    {
        g.setColour (textColour);
        g.setFont (juce::FontOptions (22.0f, juce::Font::bold));
        xtc::ui::drawText (g, title, area.getX() + 16, area.getY() + 12, area.getWidth() - 32, 24, juce::Justification::left, false);
    };

    if (! presetCard.isEmpty())
        drawCardTitle (presetCard, juce::String::fromUTF8("채널 배분 프리셋"));

}

void RoutingComponent::setCanonicalNavigation(bool enabled)
{
    if(canonicalNavigation==enabled)return;
    canonicalNavigation=enabled;playbackSettings->setCanonicalNavigation(enabled);
    inputSourceVolume->setCanonicalNavigation(enabled);resized();
    if(preferredContentSizeChangedCallback)preferredContentSizeChangedCallback();
}
void RoutingComponent::setWorkbenchInputMode(bool enabled)
{
    if(workbenchInputMode==enabled)return;
    workbenchInputMode=enabled;resized();repaint();
    if(preferredContentSizeChangedCallback)preferredContentSizeChangedCallback();
}
void RoutingComponent::resized()
{
    if(inlineEditors&&inlineEditors->active())
    {
        for(auto* child:getChildren())if(child!=inlineEditors.get())child->setVisible(false);
        inlineEditors->setBounds(getLocalBounds());return;
    }
    if(canonicalNavigation&&!workbenchInputMode)
    {
        auto area=getLocalBounds().reduced(16);area.removeFromTop(52);
        presetCardComponent->setVisible(false);playbackStatus->setVisible(false);inputSourceVolume->setVisible(false);
        if(liveInputMonitor)liveInputMonitor->setVisible(false);
        inputMappingToggle.setVisible(false);busMatrixEditor->setVisible(false);playbackSettings->setVisible(true);
        playbackSettings->setBounds(area.withHeight(playbackSettings->getPreferredHeight()));return;
    }
    inputSourceVolume->setVisible(true);if(liveInputMonitor)liveInputMonitor->setVisible(true);
    if(workbenchInputMode)
    {
        const auto input=makeLayoutInput(getWidth());
        const auto frame=canonicalNavigation?ui::cardFrame(juce::jmax(1,getWidth())):RoutingLayoutCalculator::contentFrame(getWidth());
        auto area=frame.withHeight(getPreferredContentHeight(getWidth())).withTrimmedTop(canonicalNavigation?0:72);presetCard={};presetCardComponent->setVisible(false);
        playbackStatus->setVisible(false);playbackSettings->setVisible(false);
        inputSourceVolume->setCompact(true);inputSourceVolume->setBounds(area.removeFromTop(input.inputSourceVolumeHeight));area.removeFromTop(12);
        if(liveInputMonitor)liveInputMonitor->setBounds(area.removeFromTop(input.liveInputHeight));area.removeFromTop(12);
        inputMappingToggle.setVisible(input.showInputMapping);inputMappingToggle.setBounds(area.removeFromTop(input.showInputMapping?34:0));area.removeFromTop(12);
        busMatrixEditor->setVisible(input.showInputMapping&&inputMappingExpanded);busMatrixEditor->setBounds(area.withHeight(input.busMatrixEditorHeight));return;
    }
    presetCardComponent->setVisible(!appStateStore.isProjectSession());playbackStatus->setVisible(true);playbackSettings->setVisible(true);
    const auto layout = RoutingLayoutCalculator::calculate (makeLayoutInput (getWidth()));
    presetCard = layout.presetCardBounds;

    presetCardComponent->setBounds (layout.presetContentBounds);
    busMatrixEditor->setBounds (layout.busMatrixBounds);
    inputSourceVolume->setCompact(true);
    inputSourceVolume->setBounds (layout.inputSourceVolumeBounds);
    if(liveInputMonitor)liveInputMonitor->setBounds(layout.liveInputBounds);
    if(playbackStatus)playbackStatus->setBounds(layout.playbackStatusBounds);
    if (playbackSettings) playbackSettings->setBounds (layout.playbackSettingsBounds);
    inputMappingToggle.setBounds (layout.inputMappingToggleBounds);
    const bool hardware=audioEngine.isUsingPhysicalInput();
    inputMappingToggle.setVisible(hardware);busMatrixEditor->setVisible(hardware&&inputMappingExpanded);


}

bool RoutingComponent::featureEditingAllowed() const
{return isEnabled()&&!pendingSavedRouting&&!audioEngine.getMeasurementSession().isMeasurementWorkflowBusy()
    &&(!playbackOutputs||!playbackOutputs->editsLocked());}
ui::InlineFeatureHost& RoutingComponent::featureHost()
{
    if(resolveInlineFeatureHost)if(auto* external=resolveInlineFeatureHost())return *external;
    if(!inlineEditors)
    {
        const juce::Component::SafePointer<RoutingComponent> safe(this);
        inlineEditors=std::make_unique<ui::InlineFeatureHost>(*this,[safe](juce::Component& content)
        {
            if(!safe||!safe->inlineEditors)return;
            if(content.getComponentID()=="playback.inputTone.editor")content.keyPressed(juce::KeyPress(juce::KeyPress::escapeKey));
            else safe->inlineEditors->dismiss(content);
        });
        addChildComponent(*inlineEditors);
        inlineEditors->onStackChanged=[safe]
        {
            if(!safe)return;safe->resized();
            if(safe->preferredContentSizeChangedCallback)safe->preferredContentSizeChangedCallback();
        };
    }
    return *inlineEditors;
}
bool RoutingComponent::presentFeature(std::unique_ptr<juce::Component> editor,const juce::String& title)
{
    if(!featureEditingAllowed()||!editor)return false;
    auto& host=featureHost();++featureGeneration;
    activeFeatureHost=&host;activeFeatureEditor=editor.get();
    featureRoutingRevision=audioEngine.getRoutingRevision();featureRestoreGeneration=audioEngine.getRoutingRestoreGeneration();
    featureBank=playbackOutputs?(int)playbackOutputs->state().selected:-1;featureTopology=audioEngine.getOutputTopologyIdentifier();
    return host.push(std::move(editor),title);
}
bool RoutingComponent::featureContextCurrent(std::uint64_t token,std::uint64_t revision,std::uint64_t restore,int bank,const juce::String& topology) const
{
    return featureEditingAllowed()&&(!canonicalNavigation||(featureGeneration==token&&activeFeatureHost&&activeFeatureHost->isEnabled()
        &&activeFeatureEditor&&activeFeatureEditor->isEnabled()&&activeFeatureHost->currentEditor()==activeFeatureEditor.getComponent()))
        &&audioEngine.getRoutingRevision()==revision&&audioEngine.getRoutingRestoreGeneration()==restore
        &&(playbackOutputs?(int)playbackOutputs->state().selected:-1)==bank&&audioEngine.getOutputTopologyIdentifier()==topology;
}
bool RoutingComponent::hasPendingLiveEdits() const noexcept
{
    if(interactionController&&interactionController->hasPendingEdits())return true;
    if(auto* editor=dynamic_cast<ui::InlineFeatureEditor*>(activeFeatureEditor.getComponent()))return editor->hasPendingLiveEdits();
    return false;
}
bool RoutingComponent::flushPendingLiveEdits(juce::String& error)
{
    if(interactionController&&!interactionController->flushPendingEdits(error))return false;
    if(auto* editor=dynamic_cast<ui::InlineFeatureEditor*>(activeFeatureEditor.getComponent()))return editor->flushPendingLiveEdits(error);
    return true;
}
void RoutingComponent::settlePendingLiveEdits(){if(interactionController)interactionController->settlePendingEdits();}
void RoutingComponent::invalidateFeatureEditors()
{
    ++featureGeneration;
    if(activeFeatureHost&&activeFeatureEditor&&activeFeatureHost->currentEditor()==activeFeatureEditor.getComponent())activeFeatureHost->invalidateSoon();
    activeFeatureEditor=nullptr;activeFeatureHost=nullptr;
}
void RoutingComponent::checkFeatureContext()
{
    if(activeFeatureEditor&&!featureContextCurrent(featureGeneration,featureRoutingRevision,featureRestoreGeneration,featureBank,featureTopology))invalidateFeatureEditors();
}
void RoutingComponent::enablementChanged(){if(!isEnabled())invalidateFeatureEditors();}

void RoutingComponent::visibilityChanged()
{
    if (isShowing())
        triggerAsyncUpdate();
}

std::vector<juce::String> RoutingComponent::getSpeakerLayout() const
{
    if(playbackOutputs)return playbackOutputs->layoutPositions();
    std::vector<juce::String> result;
    for (const auto& output : routingState.outputChannels) result.push_back (output.speakerPosition);
    return result;
}
void RoutingComponent::attachPlaybackOutputs(PlaybackOutputController& controller)
{playbackOutputs=&controller;playbackSettings->attachOutputs(controller);resized();}
void RoutingComponent::detachPlaybackOutputs(){playbackOutputs=nullptr;playbackSettings->detachOutputs();}
OutputRole RoutingComponent::getLayoutOutputRole(int index) const noexcept
{
    if(playbackOutputs)if(const auto roles=playbackOutputs->layoutRoles();juce::isPositiveAndBelow(index,(int)roles.size()))return roles[(size_t)index];
    return getHardwareOutputRole(index);
}
bool RoutingComponent::setSpeakerLayout (const std::vector<juce::String>& positions, juce::String& error,bool usePlaybackLayout,
                                         const RoutingState* assignmentBaseline)
{
    if(usePlaybackLayout&&playbackOutputs)return playbackOutputs->setLayout(positions,error);
    if (positions.size() != routingState.outputChannels.size())
    { error = juce::String::fromUTF8 ("출력 수가 바뀌었습니다. 스피커 배치를 다시 불러오세요."); return false; }
    if(assignmentBaseline&&assignmentBaseline->outputChannels.size()!=positions.size())
    {error=juce::String::fromUTF8 ("출력 수가 바뀌었습니다. 스피커 배치를 다시 불러오세요.");return false;}
    juce::StringArray used;
    auto candidate = routingState;
    // Managed playback may currently have the other environment's physical
    // paths disabled. Author shared assignments from the physical document,
    // never from that generated, disabled role/source/geometry projection.
    if(assignmentBaseline)
        for(size_t i=0;i<candidate.outputChannels.size();++i)
        {
            const auto& physical=assignmentBaseline->outputChannels[i];auto& output=candidate.outputChannels[i];
            output.role=physical.role;output.speakerPosition=physical.speakerPosition;
            output.source=physical.source;output.endpoint=physical.endpoint;
        }
    for (size_t i = 0; i < positions.size(); ++i)
    {
        const auto name = positions[i];
        const bool freePosition=name.startsWith("SPK")&&name.substring(3).getIntValue()>0;
        const bool speaker = (spatial::findChannel(spatial::channelCatalogue(),name.toStdString())>=0&&name!="LFE")||freePosition;
        const bool headphone=name=="HPL"||name=="HPR";
        const bool sub = name.startsWith ("SUB") && name.substring (3).getIntValue() > 0
            && name == "SUB" + juce::String (name.substring (3).getIntValue());
        if ((! speaker && ! sub && !headphone && name != "None" && name != "Custom" && name != "TR")
            || ((speaker || sub || headphone) && used.contains (name)))
        { error = juce::String::fromUTF8 ("스피커·SUB 식별자는 유효하고 중복되지 않아야 합니다."); return false; }
        if (speaker || sub || headphone) used.add (name);
        candidate.outputChannels[i].speakerPosition = name;
        auto& output=candidate.outputChannels[i];
        const auto previousRole=output.role;
        if(freePosition&&!output.endpoint.positioned){output.endpoint.positioned=true;output.endpoint.id=name;}
        output.role=speaker?OutputRole::speaker:sub?OutputRole::lfe:headphone?OutputRole::headphone:name=="TR"?OutputRole::tr:name=="Custom"?OutputRole::custom:OutputRole::none;
        if(output.role==OutputRole::none||output.role!=previousRole)
        {
            output.dsp={};output.convolution={};
            output.source=sub?outputSourceForInputChannel(3):name=="TR"?OutputSourceSelect::both:OutputSourceSelect::off;
        }
        if(headphone)output.source=name=="HPL"?OutputSourceSelect::programBusLeft:OutputSourceSelect::programBusRight;
    }
    if(used.contains("HPL")!=used.contains("HPR"))
    {error=juce::String::fromUTF8 ("헤드폰 왼쪽과 오른쪽을 모두 지정하세요.");return false;}
    const auto previous = routingState;
    routingState = std::move (candidate);
    if (! syncEngineToState (&error)) { routingState = previous; return false; }
    pendingSavedRouting.reset();
    saveState(); refreshChannelPanelsAfterStateChange(); publishRoomCorrectionTargets(); sendChangeMessage();
    error.clear(); return true;
}
void RoutingComponent::showSceneEndpoint(int outputIndex,juce::Component& anchor)
{
    if(!featureEditingAllowed())return;
    auto initial=playbackOutputs?playbackOutputs->capture().layout.outputChannels:routingState.outputChannels;
    if(playbackOutputs)
    {
        // Geometry is a shared physical document, even while headphone playback
        // projects those lanes to ears/None. The inspector edits speaker-bank
        // contributions rather than copying the temporary runtime projection.
        const auto& speakers=playbackOutputs->state().banks[0].routing.outputChannels;
        for(size_t i=0;i<initial.size()&&i<speakers.size();++i)
        {
            auto e=speakers[i].endpoint;const auto& physical=initial[i].endpoint;
            e.id=physical.id;e.positioned=physical.positioned;e.azimuth=physical.azimuth;e.elevation=physical.elevation;e.distance=physical.distance;
            initial[i].endpoint=e;
        }
    }
    if(std::none_of(initial.begin(),initial.end(),SceneEndpointEditor::isSpatial))return;
    const auto binding=initial;
    const auto generation=featureGeneration+1,restore=audioEngine.getRoutingRestoreGeneration();
    const int bank=playbackOutputs?(int)playbackOutputs->state().selected:-1;const auto topology=audioEngine.getOutputTopologyIdentifier();
    juce::WeakReference<PlaybackOutputController> owner(playbackOutputs);
    auto editor=std::make_unique<SceneEndpointEditor>(std::move(initial),outputIndex,
        [safe=juce::Component::SafePointer<RoutingComponent>(this),binding,generation,restore,bank,topology,owner,
         documentRevision=playbackOutputs?playbackOutputs->revision():0,
         revision=audioEngine.getRoutingRevision()](const auto& outputs,juce::String& error) mutable
        {
            if(!safe||!safe->featureContextCurrent(generation,revision,restore,bank,topology)
                ||safe->playbackOutputs!=owner.get())
            {error=juce::String::fromUTF8("출력 설정이 바뀌었거나 편집이 잠겼습니다. 배치를 다시 여세요.");return false;}
            if(owner)
            {
                if(!owner->setSceneEndpoints(outputs,documentRevision,error))return false;
                documentRevision=owner->revision();return true;
            }
            if(outputs.size()!=binding.size()||outputs.size()!=safe->routingState.outputChannels.size())
            {error=juce::String::fromUTF8("출력 수가 바뀌었습니다. 배치를 다시 여세요.");return false;}
            auto candidate=safe->routingState;
            for(size_t i=0;i<outputs.size();++i)
            {
                const auto& current=candidate.outputChannels[i];const auto& original=binding[i];
                if(current.role!=original.role||current.speakerPosition!=original.speakerPosition||current.source!=original.source||current.endpoint.id!=original.endpoint.id
                    ||!validSceneEndpoint(outputs[i].endpoint))
                {error=juce::String::fromUTF8("출력 배정 또는 수치를 확인하고 배치를 다시 여세요.");return false;}
                if(SceneEndpointEditor::isSpatial(current))candidate.outputChannels[i].endpoint=outputs[i].endpoint;
            }
            const auto previous=safe->routingState;safe->routingState=std::move(candidate);
            if(!safe->syncEngineToState(&error)){safe->routingState=previous;return false;}
            revision=safe->audioEngine.getRoutingRevision();safe->featureRoutingRevision=revision;
            safe->saveState();safe->sendChangeMessage();return true;
        });
    const auto title=juce::String::fromUTF8("전체 스피커 3D 배치 · 위치와 공간 성분");
    if(canonicalNavigation){presentFeature(std::move(editor),title);return;}
    juce::DialogWindow::LaunchOptions options;options.content.setOwned(editor.release());options.dialogTitle=title;
    options.dialogBackgroundColour=ui::bodyColour();options.componentToCentreAround=&anchor;options.useNativeTitleBar=true;options.escapeKeyTriggersCloseButton=true;options.resizable=false;options.launchAsync();
}
bool RoutingComponent::setRoomCorrectionDelays (const std::vector<std::pair<int, double>>& delays, juce::String& error)
{
    auto candidate = routingState;
    for (const auto& [index, delay] : delays)
    {
        if (! juce::isPositiveAndBelow (index, (int) candidate.outputChannels.size())
            || ! std::isfinite (delay) || delay < 0.0 || delay > 999.0)
        { error = juce::String::fromUTF8 ("계산한 출력 지연이 0~999 ms 범위를 벗어났습니다. 측정과 거리를 확인하세요."); return false; }
        candidate.outputChannels[(size_t) index].dsp.delayMs = delay;
    }
    const auto previous = routingState; routingState = std::move (candidate);
    if (! syncEngineToState (&error)) { routingState = previous; return false; }
    saveState(); refreshChannelPanelsAfterStateChange(); sendChangeMessage(); error.clear(); return true;
}

int RoutingComponent::getHardwareOutputCount() const noexcept
{
    return (int) routingState.outputChannels.size();
}

bool RoutingComponent::isHardwareOutputTr (int outputIndex) const noexcept
{
    return isTrOutput (getHardwareOutputRole (outputIndex));
}

OutputRole RoutingComponent::getHardwareOutputRole (int outputIndex) const noexcept
{
    return juce::isPositiveAndBelow (outputIndex, (int) routingState.outputChannels.size())
        ? routingState.outputChannels[(size_t) outputIndex].role
        : OutputRole::speaker;
}

juce::String RoutingComponent::getHardwareOutputConvolutionStatus (int outputIndex) const
{
    if (! juce::isPositiveAndBelow (outputIndex, (int) routingState.outputChannels.size()))
        return juce::String::fromUTF8 ("사용할 수 없음");

    return buildConvolutionStatusText (ChannelLayer::hardwareOutput, outputIndex);
}

RoutingComponent::HardwareOutputFirStatus
RoutingComponent::getHardwareOutputFirStatus (int outputIndex) const
{
    HardwareOutputFirStatus presentation;
    if (! juce::isPositiveAndBelow (
            outputIndex, (int) routingState.outputChannels.size()))
    {
        presentation.sourceText = juce::String::fromUTF8 ("사용할 수 없음");
        presentation.stateText = juce::String::fromUTF8 ("이 출력이 켜져 있지 않습니다.");
        presentation.phase = measurements::RoomCorrectionApplyPhase::rejected;
        return presentation;
    }

    const auto& convolution =
        routingState.outputChannels[(size_t) outputIndex].convolution;
    const auto* correction = findRoomCorrectionOutputState (outputIndex);
    juce::String runtimeError;
    const auto configured = convolution.mode == InputConvolutionMode::customFile
                         || convolution.mode == InputConvolutionMode::matrixFile;
    const auto loaded = audioEngine.getActiveHardwareOutputConvolution (outputIndex);
    const auto runtimeInstalled = loaded.has_value();
    if (configured && !runtimeInstalled)
        audioEngine.isHardwareOutputConvolutionInstalled (outputIndex, convolution, runtimeError);
    const auto correctionInstalled =
        runtimeInstalled && correction != nullptr
        && correction->installedFilterFilePath == loaded->filePath
        && correction->installedMeasurementDisplayName.isNotEmpty();

    presentation.hasFilter = configured || runtimeInstalled;
    if (correctionInstalled)
        presentation.sourceText =
            juce::String::fromUTF8 ("실내 보정: ") + correction->installedMeasurementDisplayName;
    else
        presentation.sourceText = presentation.hasFilter ? juce::String::fromUTF8 ("직접 지정한 FIR") : juce::String::fromUTF8 ("개별 FIR 없음");

    if (hasPendingConvolutionRestore (ChannelLayer::hardwareOutput, outputIndex))
    {
        presentation.phase = savedRoutingRestoreFailed
            ? measurements::RoomCorrectionApplyPhase::rejected
            : measurements::RoomCorrectionApplyPhase::pending;
        presentation.stateText = savedRoutingRestoreStatus;
    }
    else if (correction != nullptr
        && correction->latestPhase
               == measurements::RoomCorrectionApplyPhase::pending)
    {
        presentation.phase = measurements::RoomCorrectionApplyPhase::pending;
        presentation.stateText =
            juce::String::fromUTF8 ("적용 대기 중: ") + correction->latestMeasurementDisplayName;
    }
    else if (correction != nullptr
             && correction->latestPhase
                    == measurements::RoomCorrectionApplyPhase::rejected)
    {
        presentation.phase = measurements::RoomCorrectionApplyPhase::rejected;
        presentation.stateText = juce::String::fromUTF8 ("적용하지 못함: ") + correction->latestReason;
    }
    else if (runtimeInstalled)
    {
        presentation.phase = measurements::RoomCorrectionApplyPhase::applied;
        presentation.stateText = juce::String::fromUTF8 ("적용됨");
    }
    else if (configured)
    {
        presentation.phase = measurements::RoomCorrectionApplyPhase::rejected;
        presentation.stateText =
            juce::String::fromUTF8 ("적용하지 못함: ") + (runtimeError.isNotEmpty()
                ? runtimeError : juce::String::fromUTF8 ("FIR가 재생 처리에 설치되지 않았습니다."));
    }
    else
    {
        presentation.phase = measurements::RoomCorrectionApplyPhase::none;
        presentation.stateText = juce::String::fromUTF8 ("적용 안 됨");
    }
    return presentation;
}

void RoutingComponent::noteRoomCorrectionApplyPending (
    const measurements::RoomCorrectionApplyRequest& request)
{
    const auto requestId = effectiveRequestId (request);
    auto changed = false;
    for (const auto& channel : request.channels)
    {
        auto& state = getOrCreateRoomCorrectionOutputState (
            channel.outputChannel);

        // A leftover request file must not demote a terminal result for the
        // same request back to Pending. New request IDs still replace the
        // latest presentation state as intended.
        if (state.latestRequestId == requestId
            && (state.latestPhase
                    == measurements::RoomCorrectionApplyPhase::applied
                || state.latestPhase
                    == measurements::RoomCorrectionApplyPhase::rejected))
            continue;

        state.latestRequestId = requestId;
        state.latestMeasurementStableId =
            effectiveMeasurementStableId (channel);
        state.latestMeasurementDisplayName =
            effectiveMeasurementDisplayName (channel);
        state.latestPhase =
            measurements::RoomCorrectionApplyPhase::pending;
        state.latestReason.clear();
        changed = true;
    }
    if (changed)
        saveRoomCorrectionApplyState();
}

void RoutingComponent::expireRoomCorrectionApply (const juce::String& requestId)
{
    if (requestId.isEmpty()) return;
    bool changed = false;
    for (auto& state : roomCorrectionApplyState.outputs)
    {
        if (state.latestRequestId != requestId
            || state.latestPhase != measurements::RoomCorrectionApplyPhase::pending) continue;
        state.latestPhase = measurements::RoomCorrectionApplyPhase::rejected;
        state.latestReason = juce::String::fromUTF8 ("보정 적용 요청을 읽을 수 없거나 대기 시간이 지났습니다. 다시 생성하세요.");
        changed = true;
    }
    if (changed) saveRoomCorrectionApplyState();
}

void RoutingComponent::openHardwareOutputEq (int outputIndex)
{
    if (juce::isPositiveAndBelow (outputIndex, (int) routingState.outputChannels.size()))
        openPeqEditor (ChannelLayer::hardwareOutput, outputIndex);
}

bool RoutingComponent::setInputTone (const InputToneConfig& config, juce::String& error)
{
    if (! validInputToneConfig (config))
    { error = juce::String::fromUTF8 ("음원 EQ 값이 잘못되었습니다. 현재 소리를 유지합니다."); return false; }
    if (routingState.inputTone == config) { error.clear(); return true; }
    routingState.inputTone = config;
    if (! syncEngineToState (&error)) return false;
    if (inputSourceVolume) inputSourceVolume->refreshFromState();
    sendChangeMessage();
    return true;
}

void RoutingComponent::openInputToneEditor()
{
    if(!featureEditingAllowed())return;
    if(activeFeatureHost&&activeFeatureHost->currentEditor()&&activeFeatureHost->currentEditor()->getComponentID()=="playback.inputTone.editor")return;
    const auto original=routingState.inputTone;const auto originalGeneration=audioEngine.getRoutingRestoreGeneration(),token=featureGeneration+1;
    const int bank=playbackOutputs?(int)playbackOutputs->state().selected:-1;const auto topology=audioEngine.getOutputTopologyIdentifier();
    auto install=[safe=juce::Component::SafePointer<RoutingComponent>(this),expected=original,
        expectedRevision=audioEngine.getRoutingRevision(),originalGeneration,token,bank,topology]
        (const InputToneConfig& config,juce::String& error) mutable
    {
        if(!safe){error=juce::String::fromUTF8("재생 화면이 닫혔습니다.");return false;}
        if(safe->canonicalNavigation)expectedRevision=safe->featureRoutingRevision;
        if(!safe->featureContextCurrent(token,expectedRevision,originalGeneration,bank,topology)||!(safe->routingState.inputTone==expected))
        {error=juce::String::fromUTF8("재생 설정이 바뀌었거나 편집이 잠겼습니다. 음원 EQ를 다시 여세요.");return false;}
        if(!safe->setInputTone(config,error))return false;
        expected=safe->routingState.inputTone;expectedRevision=safe->audioEngine.getRoutingRevision();safe->featureRoutingRevision=expectedRevision;return true;
    };
    if(canonicalNavigation)
    {
        auto& host=featureHost();const juce::Component::SafePointer<ui::InlineFeatureHost> safeHost(&host);
        auto identity=std::make_shared<juce::Component::SafePointer<juce::Component>>();
        auto content=createInputToneEditor(original,appStateStore,std::move(install),true,[safeHost,identity]
        {if(safeHost&&*identity)safeHost->dismiss(**identity);});
        // The inline host treats the initial width as a minimum. The EQ
        // editor already stacks its controls when the available width shrinks.
        *identity=content.get();content->setSize(440,540);
        presentFeature(std::move(content),juce::String::fromUTF8("콘텐츠 EQ"));return;
    }
    class ToneWindow final : public juce::DialogWindow
    {
    public:
        ToneWindow():juce::DialogWindow(juce::String::fromUTF8("입력 · 음원 EQ"),ui::bodyColour(),true){}
        void closeButtonPressed() override{if(auto* content=getContentComponent())content->keyPressed(juce::KeyPress(juce::KeyPress::escapeKey));}
    };
    auto* window=new ToneWindow;const juce::Component::SafePointer<ToneWindow> safeWindow(window);
    auto content=createInputToneEditor(original,appStateStore,std::move(install),false,[safeWindow]{if(safeWindow)safeWindow->exitModalState(0);});
    window->setUsingNativeTitleBar(true);window->setResizable(true,true);window->setContentOwned(content.release(),true);
    window->setResizeLimits(680,540,1920,1400);window->centreAroundComponent(this,1040,760);window->enterModalState(true,nullptr,true);
}

bool RoutingComponent::setDeviceResponse (int index, bool tactile, const OutputResponseCalibration& calibration,
                                          std::uint64_t revision, std::uint64_t restore, int bank, juce::String& error)
{
    if (!featureEditingAllowed() || audioEngine.getMeasurementSession().isMeasurementWorkflowBusy()
        || observedRoutingRevision != revision || audioEngine.getRoutingRevision() != revision
        || audioEngine.getRoutingRestoreGeneration() != restore
        || (playbackOutputs ? (int) playbackOutputs->state().selected : -1) != bank
        || !juce::isPositiveAndBelow (index, (int) routingState.outputChannels.size()))
    {
        error = juce::String::fromUTF8 ("측정·출력 상태가 바뀌었습니다. 현재 배정을 다시 확인하세요.");
        return false;
    }
    const auto edited = editedRoutingState();
    if (!juce::isPositiveAndBelow (index, (int) edited.outputChannels.size())
        || !physicalResponseCalibration (edited.outputChannels[(size_t) index])
        || tactile != (edited.outputChannels[(size_t) index].role == OutputRole::tr)
        || !validOutputResponseCalibration (calibration))
    {
        error = juce::String::fromUTF8 ("이 출력에 적용할 수 없는 보정입니다.");
        return false;
    }
    // Stored and bypassed responses skip runtime preparation. Use the same
    // mono loader here, including the channel, length and finite-sample checks.
    if (calibration.convolution.mode == InputConvolutionMode::customFile
        && (!calibration.enabled || (playbackOutputs && playbackOutputs->showsStoredRouting())))
    {
        MonoConvolutionBlock probe (audioEngine.getFormatManager(), 1, 0);
        probe.setConfig (calibration.convolution);
        probe.prepare (audioEngine.getCurrentOutputSampleRate(), audioEngine.maximumCallbackBlockSize());
        if (!probe.matchesLoadedConfig (calibration.convolution))
        {
            error = juce::String::fromUTF8 ("보정 FIR을 읽을 수 없습니다. 모노 파일을 확인하세요.");
            return false;
        }
    }
    interactionController->submitEdit (RoutingInteractionController::EditKind::calibration, ChannelLayer::hardwareOutput, index,
        [index, tactile, calibration] (RoutingState& state)
        {
            auto& output = state.outputChannels[(size_t) index];
            (tactile ? output.trCalibration : output.speakerCalibration) = calibration;
        });
    if (interactionController->flushPendingEdits (error)) return true;
    interactionController->cancelEdit (RoutingInteractionController::EditKind::calibration, ChannelLayer::hardwareOutput, index);
    return false;
}

void RoutingComponent::chooseHardwareOutputConvolution (int outputIndex)
{
    if (juce::isPositiveAndBelow (outputIndex, (int) routingState.outputChannels.size()))
        chooseConvolutionFile (ChannelLayer::hardwareOutput, outputIndex);
}

void RoutingComponent::chooseHardwareOutputMultichannelConvolution (std::vector<int> outputIndices)
{
    if (interactionController != nullptr)
        interactionController->chooseHardwareOutputMultichannelConvolution (std::move (outputIndices));
}

void RoutingComponent::clearHardwareOutputConvolution (int outputIndex)
{
    if (! juce::isPositiveAndBelow (outputIndex, (int) routingState.outputChannels.size()))
        return;

    interactionController->submitEdit (RoutingInteractionController::EditKind::filter, ChannelLayer::hardwareOutput, outputIndex,
        [outputIndex] (RoutingState& state)
        {
            clearConvolutionAssignment (state, ChannelLayer::hardwareOutput, outputIndex);
            copyLinkedChannelSettings (state, ChannelLayer::hardwareOutput, outputIndex);
        });
}

void RoutingComponent::changeListenerCallback (juce::ChangeBroadcaster* source)
{
    if (source == &audioEngine.getDeviceManager())
    {
        appStateStore.saveAudioDeviceStateXml (audioEngine.serialiseDeviceState());
        audioEngine.ensureRoutingStateMatchesCurrentDevice();
        routingState = audioEngine.getRoutingState();
        observedRoutingRevision = audioEngine.getRoutingRevision();
        presets = appStateStore.loadRoutingPresets();
        saveState();
        refreshChannelPanelsAfterStateChange();
    }
    else if (source == &audioEngine)
    {
        refreshRoutingSnapshot();
        if (isShowing()) triggerAsyncUpdate();
    }
    publishRoomCorrectionTargets();
}

void RoutingComponent::refreshRoutingSnapshot()
{
    checkFeatureContext();
    if (observedRoutingRevision == audioEngine.getRoutingRevision()) return;
    // Route assignments and speaker identities can change without a topology
    // size change. Keep the shared model current even when Mix is hidden.
    routingState = audioEngine.getRoutingState();
    observedRoutingRevision = audioEngine.getRoutingRevision();
    refreshChannelPanelsAfterStateChange();
    sendChangeMessage();
}

void RoutingComponent::refreshRoutingValidationConsole()
{
    if (presetCardComponent == nullptr)
        return;

    const auto& validation = audioEngine.getRoutingValidationResult();
    presetCardComponent->refreshValidationLog (buildRoutingValidationLog(), validation.hasWarnings() || pendingSavedRouting.has_value());
}

juce::String RoutingComponent::buildRoutingValidationLog() const
{
    const auto& validation = audioEngine.getRoutingValidationResult();

    juce::String text;
    if (! validation.hasWarnings())
        text = "[ok] No routing validation warnings.";
    else
    {
        text = "[warn] Routing validation warnings:";
        for (const auto& warning : validation.warnings)
            text << "\n- " << warning;
    }
    if (savedRoutingRestoreStatus.isNotEmpty())
        text << "\n[restore] " << savedRoutingRestoreStatus;
    if (lastMeasurementApplyStatus.isNotEmpty())
        text << "\n" << lastMeasurementApplyStatus;

    text << "\n[migration] Saved per-input gain, delay, EQ and FIR settings remain in older presets, "
            "but the retired Input Source channel processors are no longer in the playback path.";

    return text;
}

RoutingComponent::OutputIdentity RoutingComponent::describeOutputIdentity(const RoutingState& state,int index,const RoutingState* layout)
{
    if(!juce::isPositiveAndBelow(index,(int)state.outputChannels.size()))return {};
    const auto& output=state.outputChannels[(size_t)index];
    OutputIdentity result;result.hardware=juce::String::fromUTF8("장치 ")+juce::String(index+1);
    const auto assigned=output.speakerPosition.trim();
    switch(output.role)
    {
        case OutputRole::tr:
        {
            // Count the shared physical layout, including a disabled TR lane in
            // the other bank, so bank changes do not renumber tactile devices.
            int ordinal=1;
            const auto& reference=layout?*layout:state;
            for(int i=0;i<index&&i<(int)reference.outputChannels.size();++i)
                if(reference.outputChannels[(size_t)i].role==OutputRole::tr)++ordinal;
            result.target=assigned.isNotEmpty()&&assigned!="TR"?assigned:"TR"+juce::String(ordinal);
            result.role="TR";break;
        }
        case OutputRole::speaker:result.target=assigned.isNotEmpty()?assigned:juce::String::fromUTF8("미배정 스피커");result.role=juce::String::fromUTF8("스피커");break;
        case OutputRole::lfe:result.target=assigned.isNotEmpty()?assigned:"SUB";result.role="SUB";break;
        case OutputRole::headphone:result.target=assigned=="HPL"||assigned=="HPR"?assigned:juce::String::fromUTF8("헤드폰")+(assigned.isNotEmpty()?juce::String::fromUTF8 (" · ")+assigned:juce::String());result.role=juce::String::fromUTF8("헤드폰");break;
        case OutputRole::custom:result.target=assigned.isNotEmpty()&&assigned!="Custom"?assigned:juce::String::fromUTF8("사용자 출력");result.role=juce::String::fromUTF8("사용자");break;
        case OutputRole::none:result.target=juce::String::fromUTF8("미사용");result.role=juce::String::fromUTF8("미사용");break;
    }
    return result;
}
RoutingComponent::OutputIdentity RoutingComponent::getHardwareOutputIdentity(int index)const
{return describeOutputIdentity(editedRoutingState(),index,playbackOutputs?&playbackOutputs->state().layout:nullptr);}
bool RoutingComponent::isHardwareOutputMatrixOwned(int index)const
{return playbackOutputs&&playbackOutputs->matrixOwnsOutput(index);}

RoutingComponent::OutputProcessingStatus RoutingComponent::getHardwareOutputProcessingStatus (int index) const
{
    if (index < 0 || index >= (int) routingState.outputChannels.size()) return {};
    const auto& output = routingState.outputChannels[(size_t) index];
    if(isHardwareOutputMatrixOwned(index))
    {
        const auto runtime=audioEngine.matrixCorrectionStatus();
        const bool installed=runtime.active&&!runtime.fault&&runtime.hash==playbackOutputs->state().active().mimoSha256;
        return {installed?juce::String::fromUTF8("개별 EQ/FIR 우회"):juce::String::fromUTF8("MIMO 대상 · 대기"),
            installed?juce::String::fromUTF8("물리 출력 MIMO가 이 채널을 처리합니다. 저장된 개별 게인·지연·EQ·FIR는 보관되며 현재 행렬 경로에서 사용하지 않습니다. 가상 소스 MIMO와는 별개입니다.")
                     :juce::String::fromUTF8("이 채널은 선택한 물리 출력 MIMO의 대상입니다. 설치·고장 상태는 재생 상태에서 확인하세요. 저장된 개별 필터는 유지되며 MIMO를 끈 뒤 편집할 수 있습니다.")};
    }
    if(output.role==OutputRole::tr)return {juce::String::fromUTF8("개별 TR 처리"),juce::String::fromUTF8("현재 TR 출력에 개별 EQ·지연·FIR를 사용합니다. EQ 편집기에서 TR 기울기·컴프레서·장치 게인도 조절합니다. TR 그룹 음량은 재생 화면에 유지됩니다.")};
    if (audioEngine.isSpatialEnabled())
    {
        const auto graph = audioEngine.getSpatialGraph();
        if (!graph || audioEngine.getSpatialFault() != 0)
            return { juce::String::fromUTF8 ("공간 처리 오류"), juce::String::fromUTF8 ("공간 처리가 켜져 있지만 렌더러가 없거나 오류 상태입니다. 재생 상태에서 원인을 확인하세요.") };
        if (!graph->matchesOutputs (routingState.outputChannels))
            return { juce::String::fromUTF8 ("공간 처리 배치 다름"), juce::String::fromUTF8 ("설치된 렌더러가 현재 출력 배치와 다릅니다. 현재 배치로 다시 준비되면 바뀝니다.") };
        if (output.role == OutputRole::lfe || output.role == OutputRole::tr)
            return { juce::String::fromUTF8 ("SUB·TR 신호"), juce::String::fromUTF8 ("이 SUB·TR 출력은 별도 신호와 자체 EQ·FIR를 씁니다. BRIR·XTC는 거치지 않습니다.") };
        const auto& design = graph->design();
        const auto mapped = std::any_of (design.outputs.begin(), design.outputs.end(),
            [index] (const auto& path) { return path.output == index; });
        if (!mapped)
            return { juce::String::fromUTF8 ("공간 신호 없음"), juce::String::fromUTF8 ("설치된 렌더러가 이 출력으로 보내는 신호가 없습니다.") };
        if(design.configuration.field.enabled)
            return {juce::String::fromUTF8 ("공통 음장"),design.configuration.destination==spatial::RenderDestination::headphones
                ? juce::String::fromUTF8 ("공통 음장과 헤드폰 보정을 거친 신호에 이 출력의 개별 처리를 더합니다.")
                : juce::String::fromUTF8 ("공통 음장과 스피커 XTC를 거친 신호에 이 출력의 개별 처리를 더합니다. XTC 사용 여부는 재생 화면에서 확인하세요.")};
        const auto xtc = installedSceneUsesXtc (design);
        const auto label = xtc ? juce::String::fromUTF8 ("공간 FIR + XTC") : juce::String::fromUTF8 ("공간 FIR");
        if (design.configuration.rawBrirPlayback)
            return { label, juce::String::fromUTF8 (xtc ? "측정한 BRIR 원본이 XTC를 거쳐 이 출력의 개별 처리로 들어갑니다. "
                                                       : "측정한 BRIR 원본이 이 출력의 개별 처리로 들어갑니다. ")
                         + juce::String::fromUTF8 ("렌더러는 BRIR를 보정하거나 시간차를 맞추지 않습니다.") };
        if (design.configuration.destination == spatial::RenderDestination::speakers
            && !design.configuration.speakerXtcEnabled)
            return { juce::String::fromUTF8 ("공간 다운믹스"), juce::String::fromUTF8 ("렌더러가 XTC 없이 스피커용으로 다운믹스합니다. 아래 개별 FIR는 별도입니다.") };
        return { label, juce::String::fromUTF8 ("렌더러의 공간 FIR가 이 출력에 적용됩니다. 아래 개별 FIR는 별도이며, 비어 있어도 공간 FIR는 꺼지지 않습니다.") };
    }
    const auto usesXtc = outputSourceIncludesProgramBus (output.source, 0)
                     || outputSourceIncludesProgramBus (output.source, 1);
    if (usesXtc && audioEngine.hasActiveFilters() && !audioEngine.isXtcBypassed())
        return { "XTC FIR", juce::String::fromUTF8 ("스테레오 XTC FIR가 이 출력에 적용됩니다. 아래 개별 FIR는 별도입니다.") };
    return { juce::String::fromUTF8 ("직접 출력"), juce::String::fromUTF8 ("공간 처리 없이 이 출력으로 보냅니다. 개별 게인·지연·EQ·FIR는 적용됩니다.") };
}

void RoutingComponent::timerCallback()
{
    checkFeatureContext();
    if (inputVolumeSavePending) { inputVolumeSavePending = false; saveState(); }
    audioEngine.reclaimCompletedRoutingTransitions();
    tryRestoreSavedRouting();
    refreshRoutingSnapshot();
    if (! isShowing())
    {
        // Applying a request produced by the independent Measurements window
        // is required even while Mix is hidden. Defer all presentation and
        // topology work until the page becomes visible again.
        consumePendingRoomCorrectionRequest();
        return;
    }

    if(playbackStatus)playbackStatus->refresh();
    if(playbackSettings)playbackSettings->listening.refresh();
    const bool hardware=!canonicalNavigation&&audioEngine.isUsingPhysicalInput();
    if(inputMappingToggle.isVisible()!=hardware){resized();if(preferredContentSizeChangedCallback)preferredContentSizeChangedCallback();}
    const auto activeInputCount = audioEngine.getActiveInputChannelCount();
    const auto activeOutputCount = audioEngine.getActiveOutputChannelCount();
    if ((int) routingState.inputChannels.size() != activeInputCount
        || (int) routingState.outputChannels.size() != activeOutputCount)
    {
        audioEngine.ensureRoutingStateMatchesCurrentDevice();
        routingState = audioEngine.getRoutingState();
        observedRoutingRevision = audioEngine.getRoutingRevision();
        saveState();
        refreshChannelPanelsAfterStateChange();
        publishRoomCorrectionTargets();
    }

    if (channelPanelRefreshPending) triggerAsyncUpdate();

    consumePendingRoomCorrectionRequest();
}

void RoutingComponent::publishRoomCorrectionTargets()
{
    const auto currentSnapshot = getCurrentRoomCorrectionTargetSnapshot();
    if (! currentSnapshot)
        return;
    const auto& snapshot = *currentSnapshot;
    const auto targetFile = measurements::roomCorrectionTargetSnapshotFile (appStateStore.getSharedFilterDirectory());
    measurements::RoomCorrectionTargetSnapshot existing;
    juce::String error;
    if (measurements::readRoomCorrectionTargetSnapshot (targetFile, existing, error)
        && existing.outputChannelCount == snapshot.outputChannelCount
        && existing.outputRoles == snapshot.outputRoles
        && existing.responseCalibrationIdentity == snapshot.responseCalibrationIdentity
        && existing.topologyIdentifier == snapshot.topologyIdentifier
        && std::abs (existing.sampleRate - snapshot.sampleRate) <= 0.5)
        return;
    if (! measurements::writeRoomCorrectionTargetSnapshot (
            targetFile, snapshot, error))
        juce::Logger::writeToLog ("Could not publish Measurements output targets: " + error);
}

std::optional<measurements::RoomCorrectionTargetSnapshot>
RoutingComponent::getCurrentRoomCorrectionTargetSnapshot() const
{
    auto* device = const_cast<juce::AudioIODevice*> (
        audioEngine.getDeviceManager().getCurrentAudioDevice());
    const auto activeOutputCount = audioEngine.getActiveOutputChannelCount();
    if (device == nullptr || routingState.outputChannels.empty()
        || activeOutputCount <= 0
        || activeOutputCount != (int) routingState.outputChannels.size())
        return std::nullopt;

    measurements::RoomCorrectionTargetSnapshot snapshot;
    snapshot.sampleRate = device->getCurrentSampleRate();
    snapshot.outputChannelCount = (int) routingState.outputChannels.size();
    snapshot.topologyIdentifier = audioEngine.getOutputTopologyIdentifier();
    snapshot.responseCalibrationIdentity = audioEngine.getPhysicalResponseCalibrationIdentity();
    snapshot.outputRoles.reserve (routingState.outputChannels.size());
    for (const auto& output : routingState.outputChannels)
        snapshot.outputRoles.push_back (output.role);
    for (int output = 0; output < snapshot.outputChannelCount; ++output)
        if (isTrOutput (snapshot.outputRoles[(size_t) output]))
            snapshot.trOutputChannels.push_back (output);
    snapshot.createdUtc = juce::Time::getCurrentTime().toISO8601 (true);
    return snapshot;
}

void RoutingComponent::consumePendingRoomCorrectionRequest()
{
    juce::File requestFile;
    juce::String claimError;
    if (! measurements::claimPendingRoomCorrectionApplyRequest (
            appStateStore.getSharedFilterDirectory(), requestFile, claimError))
    {
        if (claimError.isNotEmpty())
            juce::Logger::writeToLog (
                "Could not claim Measurements correction request: "
                + claimError);
        return;
    }

    measurements::RoomCorrectionApplyRequest request;
    bool requestParsed = false;
    const auto rejectRequest = [&] (const juce::String& reason)
    {
        const auto rejected = requestFile.getParentDirectory()
                                  .getNonexistentChildFile (
                                      "rejected-measurement-room-correction-"
                                          + juce::Time::getCurrentTime().formatted (
                                              "%Y%m%d-%H%M%S"),
                                      ".json", false);
        juce::String archiveError;
        if (! archiveClaimedRequest (requestFile, rejected, archiveError))
        {
            juce::Logger::writeToLog (
                "Could not archive rejected Measurements correction request: "
                + archiveError);
            preserveUnarchivedClaim (requestFile, "rejected");
        }
        if (requestParsed)
            markRoomCorrectionApplyRejected (request, reason);
        lastMeasurementApplyStatus = "[warn] Measurements correction rejected: " + reason;
        juce::Logger::writeToLog (lastMeasurementApplyStatus);
        if (isShowing())
            refreshRoutingValidationConsole();
    };

    juce::String error;
    if (! measurements::readRoomCorrectionApplyRequest (requestFile, request, error))
    {
        const auto id = applyRequestFileId (requestFile);
        rejectRequest (error);
        if (id.isNotEmpty())
            expireRoomCorrectionApply (id);
        else
        {
            // A truncated claim has no identity. Only expire outputs that
            // cannot be answered by another pending or in-flight request.
            const auto folder = requestFile.getParentDirectory();
            std::set<juce::String> unanswered;
            for (const auto& state : roomCorrectionApplyState.outputs)
                if (state.latestPhase == measurements::RoomCorrectionApplyPhase::pending)
                    unanswered.insert (state.latestRequestId);
            const auto pending = measurements::pendingRoomCorrectionRequestFile (folder);
            if (pending.existsAsFile()) unanswered.erase (applyRequestFileId (pending));
            for (const auto& file : folder.findChildFiles (juce::File::findFiles, false, "inflight-measurement-room-correction-*.json"))
                unanswered.erase (applyRequestFileId (file));
            for (const auto& orphan : unanswered)
                expireRoomCorrectionApply (orphan);
        }
        return;
    }
    requestParsed = true;

    const auto requestId = effectiveRequestId (request);
    auto allApplied = ! request.channels.empty();
    auto allRejected = ! request.channels.empty();
    for (const auto& channel : request.channels)
    {
        const auto* state = findRoomCorrectionOutputState (
            channel.outputChannel);
        const auto matchesRequest = state != nullptr
            && state->latestRequestId == requestId;
        allApplied = allApplied && matchesRequest
            && state->latestPhase
                   == measurements::RoomCorrectionApplyPhase::applied;
        allRejected = allRejected && matchesRequest
            && state->latestPhase
                   == measurements::RoomCorrectionApplyPhase::rejected;
    }

    // A crash or an archive failure may leave a claimed request after its
    // terminal state was persisted. Retire that audit file without installing
    // the same audible filter a second time.
    if (allApplied || allRejected)
    {
        const auto archive = allApplied
            ? requestFile.getSiblingFile (
                  "last-applied-measurement-room-correction.json")
            : requestFile.getParentDirectory().getNonexistentChildFile (
                  "rejected-measurement-room-correction-recovered",
                  ".json", false);
        juce::String archiveError;
        if (! archiveClaimedRequest (requestFile, archive, archiveError))
        {
            juce::Logger::writeToLog (
                "Could not retire a completed Measurements correction request: "
                + archiveError);
            preserveUnarchivedClaim (
                requestFile, allApplied ? "applied" : "rejected");
        }
        return;
    }

    noteRoomCorrectionApplyPending (request);
    const auto currentTopology = getCurrentRoomCorrectionTargetSnapshot();
    if (! currentTopology)
    {
        rejectRequest (juce::String::fromUTF8 ("지금 출력 장치를 쓸 수 없습니다. 장치 설정에서 출력 장치를 확인하세요."));
        return;
    }
    if (! measurements::roomCorrectionApplyRequestMatchesTopology (
            request, *currentTopology, error))
    {
        rejectRequest (error);
        return;
    }

    if(request.expectedOutputPlantIdentifier.isNotEmpty() && request.expectedOutputPlantIdentifier != roomCorrectionPlantSignature(routingState))
    { rejectRequest(juce::String::fromUTF8("적용하는 사이에 출력 보정 설정이 바뀌었습니다. 보정을 다시 생성하세요.")); return; }
    auto candidate = routingState;
    std::set<int> assignedChannels;
    for (const auto& channel : request.channels)
    {
        if (! juce::isPositiveAndBelow (channel.outputChannel, (int) candidate.outputChannels.size()))
        {
            rejectRequest (juce::String::fromUTF8 ("출력 ") + juce::String (channel.outputChannel + 1)
                           + juce::String::fromUTF8 ("이 켜져 있지 않습니다. 장치 설정에서 출력 채널을 확인하세요."));
            return;
        }
        if (! assignedChannels.insert (channel.outputChannel).second)
        {
            rejectRequest (juce::String::fromUTF8 ("같은 출력에 보정이 두 번 지정되었습니다. 보정을 다시 생성하세요."));
            return;
        }
        const auto activeRole = candidate.outputChannels[(size_t) channel.outputChannel].role;
        if (activeRole != channel.expectedOutputRole)
        {
            rejectRequest (juce::String::fromUTF8 ("출력 ") + juce::String (channel.outputChannel + 1)
                           + juce::String::fromUTF8 ("의 역할이 바뀌었습니다. 보정을 다시 생성하세요."));
            return;
        }
        if (measurements::isRestrictedRoomCorrectionRole (activeRole)
            && ! channel.restrictedRoleExplicitlyAuthorised)
        {
            rejectRequest (juce::String::fromUTF8 ("출력 ") + juce::String (channel.outputChannel + 1)
                           + juce::String::fromUTF8 ("은 SUB·TR 출력입니다. 이 출력의 보정을 허용한 뒤 다시 적용하세요."));
            return;
        }
        const juce::File filterFile (channel.filterFilePath);
        std::unique_ptr<juce::AudioFormatReader> reader (audioEngine.getFormatManager().createReaderFor (filterFile));
        if (reader == nullptr || reader->numChannels != 1 || reader->lengthInSamples <= 0
            || std::abs (reader->sampleRate - request.sampleRate) > 0.5)
        {
            rejectRequest (juce::String::fromUTF8 ("출력 ") + juce::String (channel.outputChannel + 1)
                           + juce::String::fromUTF8 ("의 보정 파일을 쓸 수 없습니다. 보정을 다시 생성하세요."));
            return;
        }
        assignCustomConvolutionFile (candidate,
                                     ChannelLayer::hardwareOutput,
                                     channel.outputChannel,
                                     filterFile.getFullPathName());
        candidate.outputChannels[(size_t) channel.outputChannel].dsp.gainDb = channel.gainDb;
        candidate.outputChannels[(size_t) channel.outputChannel].dsp.delayMs =
            channel.delayMs;
    }

    const auto previousRoutingState = routingState;
    {
        const juce::ScopedValueSetter<bool> applyingRequest (
            installingRoomCorrectionRequest, true);
        routingState = std::move (candidate);
        juce::String installError;
        if (! syncEngineToState (&installError))
        {
            refreshChannelPanelsAfterStateChange();
            if (isTransientRoutingError (installError))
            {
                // Keep the claimed request and its Pending state intact. The
                // next timer pass recovers the same in-flight file and retries
                // after the short output transition/lifecycle change settles.
                lastMeasurementApplyStatus =
                    "[info] Measurements correction is waiting for the audio "
                    "runtime to settle; it will retry automatically.";
                juce::Logger::writeToLog (
                    lastMeasurementApplyStatus + " " + installError);
                if (isShowing())
                    refreshRoutingValidationConsole();
                return;
            }
            rejectRequest (
                juce::String::fromUTF8 ("보정 FIR를 준비하지 못했습니다. ") + installError);
            return;
        }

        for (const auto& channel : request.channels)
        {
            installError.clear();
            const auto& convolution =
                routingState.outputChannels[(size_t) channel.outputChannel]
                    .convolution;
            if (! audioEngine.isHardwareOutputConvolutionInstalled (
                    channel.outputChannel, convolution, installError))
            {
                routingState = previousRoutingState;
                juce::String rollbackError;
                const auto rollbackSucceeded =
                    syncEngineToState (&rollbackError);
                refreshChannelPanelsAfterStateChange();
                rejectRequest (
                    juce::String::fromUTF8 ("출력 ") + juce::String (channel.outputChannel + 1)
                    + juce::String::fromUTF8 ("에 보정 FIR를 설치하지 못했습니다. ") + installError
                    + (rollbackSucceeded
                           ? juce::String()
                           : juce::String::fromUTF8 (" 이전 설정으로 되돌리지도 못했습니다. ") + rollbackError));
                return;
            }
        }
    }
    refreshChannelPanelsAfterStateChange();
    markRoomCorrectionApplyInstalled (request);
    const auto applied = requestFile.getSiblingFile ("last-applied-measurement-room-correction.json");
    juce::String archiveError;
    if (! archiveClaimedRequest (requestFile, applied, archiveError))
    {
        juce::Logger::writeToLog (
            "Could not archive the applied Measurements correction request: "
            + archiveError);
        preserveUnarchivedClaim (requestFile, "applied");
    }
    lastMeasurementApplyStatus = "[ok] Applied Measurements correction to "
                               + juce::String ((int) request.channels.size()) + " output(s).";
    juce::Logger::writeToLog (lastMeasurementApplyStatus);
    if (isShowing())
        refreshRoutingValidationConsole();
}

void RoutingComponent::loadRoomCorrectionApplyState()
{
    if(appStateStore.isProjectSession()){roomCorrectionApplyState={};return;}
    measurements::RoomCorrectionApplyState loaded;
    juce::String error;
    const auto stateFile = measurements::roomCorrectionApplyStateFile (
        appStateStore.getSharedFilterDirectory());
    if (! measurements::readRoomCorrectionApplyState (
            stateFile, loaded, error))
    {
        roomCorrectionApplyState = {};
        return;
    }

    roomCorrectionApplyState = std::move (loaded);
    // Device startup may still expose an empty fallback. Preserve provenance
    // for the saved assignment until restoration succeeds or the user edits it.
    const auto desired = desiredRoutingState();
    auto changed = false;
    for (auto& output : roomCorrectionApplyState.outputs)
    {
        const auto validOutput = juce::isPositiveAndBelow (
            output.outputChannel, (int) desired.outputChannels.size());
        const auto& currentPath = validOutput
            ? desired.outputChannels[(size_t) output.outputChannel]
                  .convolution.filePath
            : juce::String();
        if (output.installedFilterFilePath.isNotEmpty()
            && (! validOutput
                || currentPath != output.installedFilterFilePath))
        {
            output.installedFilterFilePath.clear();
            output.installedMeasurementStableId.clear();
            output.installedMeasurementDisplayName.clear();
            output.installedRequestId.clear();
            if (output.latestPhase
                == measurements::RoomCorrectionApplyPhase::applied)
            {
                output.latestRequestId.clear();
                output.latestMeasurementStableId.clear();
                output.latestMeasurementDisplayName.clear();
                output.latestPhase =
                    measurements::RoomCorrectionApplyPhase::none;
                output.latestReason.clear();
            }
            changed = true;
        }
    }
    if (changed)
        saveRoomCorrectionApplyState();
    else
        sendChangeMessage();
}

void RoutingComponent::saveRoomCorrectionApplyState()
{
    if(appStateStore.isProjectSession()){sendChangeMessage();return;}
    roomCorrectionApplyState.updatedUtc =
        juce::Time::getCurrentTime().toISO8601 (true);
    juce::String error;
    if (! measurements::writeRoomCorrectionApplyState (
            measurements::roomCorrectionApplyStateFile (
                appStateStore.getSharedFilterDirectory()),
            roomCorrectionApplyState,
            error))
        juce::Logger::writeToLog (
            "Could not save room-correction apply state: " + error);
    sendChangeMessage();
}

measurements::RoomCorrectionApplyOutputState&
RoutingComponent::getOrCreateRoomCorrectionOutputState (int outputIndex)
{
    const auto found = std::find_if (
        roomCorrectionApplyState.outputs.begin(),
        roomCorrectionApplyState.outputs.end(),
        [outputIndex] (const auto& output)
        {
            return output.outputChannel == outputIndex;
        });
    if (found != roomCorrectionApplyState.outputs.end())
        return *found;

    roomCorrectionApplyState.outputs.push_back ({});
    roomCorrectionApplyState.outputs.back().outputChannel = outputIndex;
    return roomCorrectionApplyState.outputs.back();
}

const measurements::RoomCorrectionApplyOutputState*
RoutingComponent::findRoomCorrectionOutputState (int outputIndex) const
{
    const auto found = std::find_if (
        roomCorrectionApplyState.outputs.begin(),
        roomCorrectionApplyState.outputs.end(),
        [outputIndex] (const auto& output)
        {
            return output.outputChannel == outputIndex;
        });
    return found != roomCorrectionApplyState.outputs.end() ? &*found
                                                            : nullptr;
}

void RoutingComponent::markRoomCorrectionApplyRejected (
    const measurements::RoomCorrectionApplyRequest& request,
    const juce::String& reason)
{
    const auto requestId = effectiveRequestId (request);
    for (const auto& channel : request.channels)
    {
        auto& state = getOrCreateRoomCorrectionOutputState (
            channel.outputChannel);

        // Results are latest-only per output. A completed older request may
        // not overwrite a newer request that is already pending.
        if (state.latestRequestId != requestId)
            continue;

        state.latestRequestId = requestId;
        state.latestMeasurementStableId =
            effectiveMeasurementStableId (channel);
        state.latestMeasurementDisplayName =
            effectiveMeasurementDisplayName (channel);
        state.latestPhase =
            measurements::RoomCorrectionApplyPhase::rejected;
        state.latestReason = reason.isNotEmpty()
            ? reason
            : juce::String ("Unknown rejection reason");
    }
    saveRoomCorrectionApplyState();
}

void RoutingComponent::markRoomCorrectionApplyInstalled (
    const measurements::RoomCorrectionApplyRequest& request)
{
    const auto requestId = effectiveRequestId (request);
    for (const auto& channel : request.channels)
    {
        auto& state = getOrCreateRoomCorrectionOutputState (
            channel.outputChannel);
        state.installedFilterFilePath = channel.filterFilePath;
        state.installedMeasurementStableId =
            effectiveMeasurementStableId (channel);
        state.installedMeasurementDisplayName =
            effectiveMeasurementDisplayName (channel);
        state.installedRequestId = requestId;

        // The installed provenance describes the runtime truth even when a
        // newer request is waiting. Only the latest request owns its phase.
        if (state.latestRequestId != requestId)
            continue;

        state.latestRequestId = requestId;
        state.latestMeasurementStableId =
            state.installedMeasurementStableId;
        state.latestMeasurementDisplayName =
            state.installedMeasurementDisplayName;
        state.latestPhase =
            measurements::RoomCorrectionApplyPhase::applied;
        state.latestReason.clear();
    }
    saveRoomCorrectionApplyState();
    if (onRoomCorrectionApplied) onRoomCorrectionApplied(requestId);
}

void RoutingComponent::adoptSystemPresetRouting()
{
    invalidateFeatureEditors();
    pendingSavedRouting.reset();
    lastRestoreAttemptGeneration.reset();
    savedRoutingRestoreStatus.clear();
    savedRoutingRestoreFailed = false;
    routingState = audioEngine.getRoutingState();
    observedRoutingRevision = audioEngine.getRoutingRevision();
    roomCorrectionApplyState = {};
    refreshChannelPanelsAfterStateChange();
    saveState();
    sendChangeMessage();
}

void RoutingComponent::clearRoomCorrectionProvenanceForManualChanges (
    const RoutingState& previous,
    const RoutingState& next)
{
    auto changed = false;
    const auto outputCount = juce::jmin ((int) previous.outputChannels.size(),
                                        (int) next.outputChannels.size());
    for (auto outputIndex = 0; outputIndex < outputCount; ++outputIndex)
    {
        if (convolutionAssignmentsMatch (
                previous.outputChannels[(size_t) outputIndex].convolution,
                next.outputChannels[(size_t) outputIndex].convolution))
            continue;

        auto& state = getOrCreateRoomCorrectionOutputState (outputIndex);
        state.installedFilterFilePath.clear();
        state.installedMeasurementStableId.clear();
        state.installedMeasurementDisplayName.clear();
        state.installedRequestId.clear();
        state.latestRequestId.clear();
        state.latestMeasurementStableId.clear();
        state.latestMeasurementDisplayName.clear();
        state.latestPhase = measurements::RoomCorrectionApplyPhase::none;
        state.latestReason.clear();
        changed = true;
    }
    if (changed)
        saveRoomCorrectionApplyState();
}

void RoutingComponent::restoreState()
{
    audioEngine.ensureRoutingStateMatchesCurrentDevice();
    routingState = audioEngine.getRoutingState();
    observedRoutingRevision = audioEngine.getRoutingRevision();

    const auto savedRouting = appStateStore.loadRoutingState();
    if (persistence::serialiseRoutingState (savedRouting) != persistence::serialiseRoutingState (RoutingState {}))
        pendingSavedRouting = savedRouting;
    presets = appStateStore.loadRoutingPresets();

    const auto state = appStateStore.loadMainViewState();
    selectedRoutingPresetName = state.selectedRoutingPresetName;
    if (presetCardComponent != nullptr)
        presetCardComponent->refreshFromState();
    if (presetCardComponent != nullptr && selectedRoutingPresetName.isNotEmpty())
        presetCardComponent->setSelectedPresetName (selectedRoutingPresetName);

    if (pendingSavedRouting)
        tryRestoreSavedRouting();
    else
        syncEngineToState();
    rebuildChannelPanels();
    refreshRoutingValidationConsole();
}

int RoutingComponent::liveRestoreInputCount() const
{
    const auto mode = audioEngine.getInputSourceMode();
    if (mode != ProcessorInputSourceMode::wasapiSystemLoopback && mode != ProcessorInputSourceMode::wasapiPhysicalInput)
        return audioEngine.getActiveInputChannelCount();
    const auto capture = audioEngine.getLoopbackCaptureDiagnostics();
    return capture.running && capture.sourceChannels > 0 ? capture.sourceChannels : -1;
}

void RoutingComponent::tryRestoreSavedRouting()
{
    if (! pendingSavedRouting)
        return;
    const auto generation = audioEngine.getRoutingRestoreGeneration();
    const int inputCount = liveRestoreInputCount();
    if (inputCount < 0 || ! audioEngine.isRoutingRestoreReady()
        || audioEngine.getMeasurementSession().isMeasurementWorkflowBusy())
    {
        const juce::String waiting = juce::String::fromUTF8 ("저장된 출력 설정이 장치 준비를 기다리는 중입니다. 저장된 설정은 그대로 있습니다.");
        if (! savedRoutingRestoreFailed && savedRoutingRestoreStatus != waiting)
        {
            savedRoutingRestoreStatus = waiting;
            savedRoutingRestoreFailed = false;
            refreshChannelPanelsAfterStateChange();
            refreshRoutingValidationConsole();
        }
        return;
    }

    audioEngine.ensureRoutingStateMatchesCurrentDevice();
    if (! audioEngine.isRoutingRestoreReady() || generation != audioEngine.getRoutingRestoreGeneration()
        || inputCount != liveRestoreInputCount())
        return;
    // A failed FIR must not be reloaded on every meter/visibility tick. Retry
    // once after a new device lifecycle, or let a successful explicit edit win.
    if (lastRestoreAttemptGeneration == generation)
        return;
    applySavedRouting (generation, inputCount);
}

void RoutingComponent::applySavedRouting (std::uint64_t generation, int inputCount)
{
    lastRestoreAttemptGeneration = generation;
    juce::String error;
    const bool installed = audioEngine.setRoutingState (*pendingSavedRouting, error);
    auto actual = audioEngine.getRoutingState();
    // The producer may stop while FIRs are being prepared. Neither a cached
    // width nor the stereo fallback confirms a successful restore. A tap can
    // also recover without changing the output device generation.
    if (generation != audioEngine.getRoutingRestoreGeneration() || inputCount != liveRestoreInputCount()
        || (installed && (int) actual.inputChannels.size() != inputCount))
    {
        lastRestoreAttemptGeneration.reset();
        return;
    }
    if (! installed)
    {
        savedRoutingRestoreStatus = juce::String::fromUTF8 ("저장된 출력 설정을 적용하지 못했습니다. 저장된 설정은 그대로 있습니다. ") + error;
        savedRoutingRestoreFailed = true;
        refreshChannelPanelsAfterStateChange();
        refreshRoutingValidationConsole();
        return;
    }
    pendingSavedRouting.reset();
    lastRestoreAttemptGeneration.reset();
    savedRoutingRestoreStatus.clear();
    savedRoutingRestoreFailed = false;
    routingState = std::move (actual);
    observedRoutingRevision = audioEngine.getRoutingRevision();
    saveState();
    refreshChannelPanelsAfterStateChange();
    refreshRoutingValidationConsole();
    publishRoomCorrectionTargets();
    // Observers must see the installed snapshot, not a fallback they read from
    // an earlier engine notification while restoration was still pending.
    sendChangeMessage();
}

RoutingState RoutingComponent::desiredRoutingState() const
{
    auto desired = pendingSavedRouting ? *pendingSavedRouting : routingState;
    return desired;
}

void RoutingComponent::saveState() const
{
    appStateStore.saveRoutingState (desiredRoutingState());
    appStateStore.saveRoutingPresets (presets);
    auto state = appStateStore.loadMainViewState();
    state.selectedRoutingPresetName = selectedRoutingPresetName;
    appStateStore.saveMainViewState (state);
}

bool RoutingComponent::syncEngineToState (juce::String* failureReason)
{
    const auto previous = audioEngine.getRoutingState();
    juce::String error;
    bool matrixEdit=false;
    if(playbackOutputs)
        for(size_t i=0;i<routingState.outputChannels.size()&&i<previous.outputChannels.size();++i)
            if(playbackOutputs->matrixOwnsOutput((int)i))
            {
                const auto& a=routingState.outputChannels[i];const auto& b=previous.outputChannels[i];
                matrixEdit=matrixEdit||!(a.dsp==b.dsp)||!(a.convolution==b.convolution);
            }
    if(matrixEdit)error=juce::String::fromUTF8 ("물리 출력 MIMO가 이 출력을 제어합니다. 개별 게인·지연·EQ·FIR를 편집하려면 먼저 MIMO 룸 보정에서 '물리 출력 MIMO 사용'을 끄세요.");
    const auto waitingForSavedDevices = pendingSavedRouting && ! audioEngine.isRoutingRestoreReady();
    if (waitingForSavedDevices)
        error = juce::String::fromUTF8 ("저장된 출력 설정이 선택한 장치를 기다리는 중입니다. 장치가 준비되면 다시 편집하세요.");
    if (matrixEdit || waitingForSavedDevices || ! audioEngine.setRoutingState (routingState, error))
    {
        routingState = previous;
        if (failureReason != nullptr)
            *failureReason = error;
        juce::Logger::writeToLog (
            "Could not install routing state: "
            + (error.isNotEmpty() ? error
                                  : juce::String ("unknown runtime error")));
        refreshLinkState();
        refreshRoutingValidationConsole();
        return false;
    }

    pendingSavedRouting.reset();
    lastRestoreAttemptGeneration.reset();
    savedRoutingRestoreStatus.clear();
    savedRoutingRestoreFailed = false;
    routingState = audioEngine.getRoutingState();
    observedRoutingRevision = audioEngine.getRoutingRevision();
    if (! installingRoomCorrectionRequest)
        clearRoomCorrectionProvenanceForManualChanges (
            previous, routingState);
    saveState();
    refreshLinkState();
    refreshRoutingValidationConsole();
    if (failureReason != nullptr)
        failureReason->clear();
    return true;
}

void RoutingComponent::rebuildChannelPanels()
{

    // Output controls are hosted exclusively by Room Correction. State lives
    // in routingState and survives visibility/topology changes without widgets.

    refreshLinkState();
    resized();
    if (preferredContentSizeChangedCallback)
        preferredContentSizeChangedCallback();
}

void RoutingComponent::refreshChannelPanelsAfterStateChange()
{
    channelPanelRefreshPending = true;
    if (! isShowing())
        return;

    triggerAsyncUpdate();
}

void RoutingComponent::handleAsyncUpdate()
{
    if (! isShowing())
        return;

    if (channelPanelRefreshPending)
    {
        channelPanelRefreshPending = false;
        rebuildChannelPanels();
        if (presetCardComponent != nullptr)
        {
            presetCardComponent->refreshFromState();
            if (selectedRoutingPresetName.isNotEmpty())
                presetCardComponent->setSelectedPresetName (selectedRoutingPresetName);
        }
        resized();
    }
    else
        refreshLinkState();

    refreshRoutingValidationConsole();
    repaint();
}

void RoutingComponent::refreshLinkState()
{
    if (playbackStatus != nullptr) playbackStatus->refresh();
    if (inputSourceVolume != nullptr) inputSourceVolume->refreshFromState();
    if (playbackSettings != nullptr) playbackSettings->refreshFromState();
    // Saved input/bus settings belong to routingState, not to hidden controls.
    // Visible output editors consume the current state on activation.



}

RoutingState RoutingComponent::editedRoutingState() const
{
    if (playbackOutputs != nullptr && playbackOutputs->showsStoredRouting())
    {
        const auto& bank = playbackOutputs->state();
        auto state = playbackOutputRouting (bank, routingState);
        if (state.outputChannels.size() > bank.active().routing.outputChannels.size())
            state.outputChannels.resize (bank.active().routing.outputChannels.size());
        return state;
    }
    auto state = routingState;
    applyPendingEditsTo (state);
    return state;
}

void RoutingComponent::applyPendingEditsTo (RoutingState& state) const
{
    if (interactionController != nullptr)
        interactionController->applyPendingEdits (state);
}

void RoutingComponent::editOutputLive (int outputIndex, bool delay, double value)
{
    if (interactionController == nullptr || ! juce::isPositiveAndBelow (outputIndex, (int) routingState.outputChannels.size()))
        return;
    using Kind = RoutingInteractionController::EditKind;
    interactionController->submitEdit (delay ? Kind::delay : Kind::gain, ChannelLayer::hardwareOutput, outputIndex,
        [outputIndex, delay, value] (RoutingState& state)
        {
            auto& dsp = state.outputChannels[(size_t) outputIndex].dsp;
            (delay ? dsp.delayMs : dsp.gainDb) = value;
            copyLinkedChannelSettings (state, ChannelLayer::hardwareOutput, outputIndex);
        });
}

void RoutingComponent::handleLinkButtonPressed (ChannelLayer layer, int channelIndex, juce::Component& targetComponent)
{
    // The strip shows the stored output while playback is held, so the button edits that one.
    const auto links = editedRoutingState().linkGroups;
    const auto groupIndex = xtc::findLinkGroupIndex (links, layer, channelIndex);
    const auto submit = [layer, channelIndex] (RoutingComponent& target, RoutingInteractionController::Edit edit)
    {
        if (target.interactionController != nullptr)
            target.interactionController->submitEdit (RoutingInteractionController::EditKind::links, layer, channelIndex, std::move (edit));
    };

    if (xtc::isLinkGroupHost (links, groupIndex, channelIndex))
    {
        submit (*this, [layer, channelIndex] (RoutingState& state)
        {
            const auto group = xtc::findLinkGroupIndex (state.linkGroups, layer, channelIndex);
            if (xtc::isLinkGroupHost (state.linkGroups, group, channelIndex)) xtc::removeLinkGroup (state.linkGroups, group);
        });
        return;
    }

    juce::PopupMenu menu;
    if (groupIndex < 0)
        menu.addItem (1, juce::String::fromUTF8 ("새 연결 그룹 만들기"));
    if (xtc::isLinkGroupSlave (links, groupIndex, channelIndex))
        menu.addItem (2, juce::String::fromUTF8 ("연결 그룹에서 나가기"));

    std::vector<int> hosts;
    for (const auto& group : links)
    {
        if (group.layer != layer || group.hostChannel == channelIndex)
            continue;
        hosts.push_back (group.hostChannel);
        auto name = juce::String::fromUTF8 ("출력 ") + juce::String (group.hostChannel + 1);
        if (layer == ChannelLayer::hardwareOutput)
            name = getHardwareOutputIdentity (group.hostChannel).target + " (" + name + ")";
        menu.addItem (9 + (int) hosts.size(), name + juce::String::fromUTF8 (" 그룹에 연결"));
    }

    menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&targetComponent),
        [safe = juce::Component::SafePointer<RoutingComponent> (this), layer, channelIndex, hosts, submit] (int result)
        {
            if (! safe || result == 0)
                return;
            const int host = result >= 10 ? hosts[(size_t) (result - 10)] : -1;
            submit (*safe, [layer, channelIndex, result, host] (RoutingState& state)
            {
                const auto own = xtc::findLinkGroupIndex (state.linkGroups, layer, channelIndex);
                if (result == 1 && own < 0) xtc::createLinkGroup (state.linkGroups, layer, channelIndex);
                else if (result == 2) xtc::removeChannelFromLinkGroup (state.linkGroups, own, channelIndex);
                else if (const auto target = xtc::findLinkGroupIndex (state.linkGroups, layer, host);
                         xtc::isLinkGroupHost (state.linkGroups, target, host))
                {
                    xtc::addChannelToLinkGroup (state.linkGroups, target, channelIndex);
                    copyLinkedChannelSettings (state, layer, host);
                }
            });
        });
}

void RoutingComponent::chooseConvolutionFile (ChannelLayer layer, int channelIndex)
{
    if (interactionController != nullptr)
        interactionController->chooseConvolutionFile (layer, channelIndex);
}

juce::String RoutingComponent::buildConvolutionStatusText (ChannelLayer layer, int channelIndex) const
{
    // A stored output is not installed yet. What the engine still plays belongs to the previous one.
    if (layer == ChannelLayer::hardwareOutput && playbackOutputs != nullptr && playbackOutputs->showsStoredRouting())
    {
        const auto stored = editedRoutingState();
        const auto* assigned = convolutionAssignment (stored, layer, channelIndex);
        if (! hasAssignedConvolution (assigned))
            return xtc::buildConvolutionStatusText (stored, layer, channelIndex);
        return juce::File (assigned->filePath).existsAsFile() ? juce::String::fromUTF8 ("FIR 적용 대기") : juce::String::fromUTF8 ("FIR 파일 없음");
    }
    if (layer == ChannelLayer::hardwareOutput)
    {
        if (const auto loaded = audioEngine.getActiveHardwareOutputConvolution (channelIndex))
        {
            const auto* rc = findRoomCorrectionOutputState (channelIndex);
            if (rc != nullptr && rc->installedFilterFilePath == loaded->filePath
                && rc->installedMeasurementDisplayName.isNotEmpty())
                return juce::String::fromUTF8 ("실내 보정 FIR");
            return loaded->sourceChannelIndex >= 0
                ? juce::String::fromUTF8 ("다채널 FIR의 ") + juce::String (loaded->sourceChannelIndex + 1) + juce::String::fromUTF8 ("번") : juce::String::fromUTF8 ("직접 지정한 FIR");
        }
    }
    // The engine snapshot describes what is installed. A saved assignment that
    // has not restored yet must not look absent, nor claim to be audible.
    if (hasPendingConvolutionRestore (layer, channelIndex)
        && ! hasAssignedConvolution (convolutionAssignment (routingState, layer, channelIndex)))
        return savedRoutingRestoreFailed ? juce::String::fromUTF8 ("FIR 복원 실패") : juce::String::fromUTF8 ("FIR 복원 대기");
    const auto shown = editedRoutingState();
    if (layer == ChannelLayer::hardwareOutput
        && hasAssignedConvolution (convolutionAssignment (shown, layer, channelIndex)))
        return juce::String::fromUTF8 ("FIR 불러오지 못함");
    return xtc::buildConvolutionStatusText (routingState, layer, channelIndex);
}

bool RoutingComponent::hasPendingConvolutionRestore (ChannelLayer layer, int channelIndex) const
{
    if (! pendingSavedRouting) return false;
    const auto* saved = convolutionAssignment (*pendingSavedRouting, layer, channelIndex);
    const auto* installed = convolutionAssignment (routingState, layer, channelIndex);
    return hasAssignedConvolution (saved)
        && (installed == nullptr || ! convolutionAssignmentsMatch (*saved, *installed));
}

juce::String RoutingComponent::buildConvolutionStatusTooltip (ChannelLayer layer, int channelIndex) const
{
    juce::String text =
        juce::String::fromUTF8 ("이 채널에만 지정한 FIR입니다. XTC와 공간 처리의 FIR는 별도 단계이므로, 개별 FIR가 없어도 그 처리는 적용됩니다.");
    if (layer == ChannelLayer::hardwareOutput)
    {
        text = juce::String::fromUTF8 ("이 출력의 개별 FIR입니다. 실내 보정이 적용한 필터도 여기에 표시됩니다.");
        if (playbackOutputs != nullptr && playbackOutputs->showsStoredRouting())
        {
            const auto stored = editedRoutingState();
            if (const auto* assigned = convolutionAssignment (stored, layer, channelIndex); hasAssignedConvolution (assigned))
                text << juce::String::fromUTF8 ("\n지정한 FIR: ") << assigned->filePath
                     << (juce::File (assigned->filePath).existsAsFile() ? juce::String::fromUTF8 ("\n선택한 출력의 준비가 끝나면 적용합니다.")
                                                                        : juce::String::fromUTF8 ("\n파일을 찾을 수 없습니다. 원래 폴더에 되돌리거나 지우고 다시 불러오세요."));
            return text;
        }
        if (const auto loaded = audioEngine.getActiveHardwareOutputConvolution (channelIndex))
        {
            text << "\n" << getHardwareOutputFirStatus (channelIndex).sourceText
                 << juce::String::fromUTF8 ("\n재생 중인 FIR: ") << loaded->filePath;
        }
        else
        {
            text << juce::String::fromUTF8 ("\n지금 재생에 쓰는 개별 FIR가 없습니다.");
            if (const auto* configured = convolutionAssignment (routingState, layer, channelIndex);
                hasAssignedConvolution (configured))
            {
                juce::String reason;
                audioEngine.isHardwareOutputConvolutionInstalled (channelIndex, *configured, reason);
                text << juce::String::fromUTF8 ("\n지정한 FIR: ") << configured->filePath << "\n" << reason;
            }
        }
    }
    if (hasPendingConvolutionRestore (layer, channelIndex))
    {
        text << "\n" << savedRoutingRestoreStatus
             << juce::String::fromUTF8 ("\n저장된 FIR: ") << convolutionAssignment (*pendingSavedRouting, layer, channelIndex)->filePath
             << juce::String::fromUTF8 ("\n현재 채널: ") << xtc::buildConvolutionStatusText (routingState, layer, channelIndex);
    }
    return text;
}

void RoutingComponent::setInputPreampDb (double inputPreampDb)
{
    juce::String error;
    if ((!pendingSavedRouting || audioEngine.isRoutingRestoreReady())
        && audioEngine.setInputSourceVolumeDb (inputPreampDb, error))
    {
        // The engine accepts this exact value (or rejects it); copying all
        // channel/FIR state on each slider event serves no purpose.
        inputVolumeSavePending |= routingState.inputPreampDb != inputPreampDb;
        routingState.inputPreampDb = audioEngine.getRoutingState().inputPreampDb;
        observedRoutingRevision = audioEngine.getRoutingRevision();
    }
    // Output cards, their FIR status and active editors did not change.
    if (inputSourceVolume != nullptr) inputSourceVolume->refreshFromState();
    if (playbackSettings != nullptr) playbackSettings->refreshFromState();
}
bool RoutingComponent::setAtmosGainDb(double db,juce::String& error)
{
    if(pendingSavedRouting&&!audioEngine.isRoutingRestoreReady())
    {error=juce::String::fromUTF8 ("저장된 출력 설정을 복원하는 중입니다. 잠시 뒤 다시 시도하세요.");return false;}
    if(!audioEngine.setAtmosProgrammeGainDb(db,error))return false;
    inputVolumeSavePending|=routingState.atmosGainDb!=db;
    routingState.atmosGainDb=db;observedRoutingRevision=audioEngine.getRoutingRevision();
    if(inputVolumeSavePending){startTimerHz(4);sendChangeMessage();}
    return true;
}

void RoutingComponent::openPeqEditor (ChannelLayer layer, int channelIndex)
{
    if (interactionController != nullptr)
        interactionController->openPeqEditor (layer, channelIndex);
}

const ChannelDspConfig& RoutingComponent::getChannelConfig (ChannelLayer layer, int channelIndex) const
{
    if (layer == ChannelLayer::inputSource)
        return routingState.inputChannels[(size_t) channelIndex].dsp;
    return routingState.outputChannels[(size_t) channelIndex].dsp;
}

void RoutingComponent::savePresetAsNew()
{
    auto uniqueName = makeDefaultRoutingPresetName (presets);
    auto suffix = 2;
    while (findRoutingPresetByName (presets, uniqueName) != nullptr)
        uniqueName = "Routing Preset " + juce::String (suffix++);

    presets.push_back (makeRoutingPreset (uniqueName, desiredRoutingState()));
    selectedRoutingPresetName = uniqueName;
    if (presetCardComponent != nullptr)
    {
        presetCardComponent->refreshFromState();
        presetCardComponent->setSelectedPresetName (selectedRoutingPresetName);
    }
    saveState();
    refreshRoutingValidationConsole();
}

void RoutingComponent::savePresetOverwrite()
{
    const auto name = presetCardComponent != nullptr ? presetCardComponent->getSelectedPresetName().trim() : selectedRoutingPresetName;
    if (name.isEmpty()) { savePresetAsNew(); return; }

    auto* preset = findRoutingPresetByName (presets, name);
    if (preset == nullptr)
    {
        presets.push_back (makeRoutingPreset (name, desiredRoutingState()));
        selectedRoutingPresetName = name;
        if (presetCardComponent != nullptr)
        {
            presetCardComponent->refreshFromState();
            presetCardComponent->setSelectedPresetName (selectedRoutingPresetName);
        }
        saveState();
        refreshRoutingValidationConsole();
        return;
    }

    *preset = makeRoutingPreset (name, desiredRoutingState());
    selectedRoutingPresetName = name;
    saveState();
    refreshRoutingValidationConsole();
}

void RoutingComponent::renameSelectedPreset()
{
    const auto currentName = selectedRoutingPresetName.trim();
    if (currentName.isEmpty())
        return;

    auto* preset = findRoutingPresetByName (presets, currentName);
    if (preset == nullptr)
        return;

    const auto requestedName = presetCardComponent != nullptr ? presetCardComponent->getSelectedPresetName().trim() : juce::String();
    if (requestedName.isEmpty())
        return;

    auto uniqueName = requestedName;
    auto suffix = 2;
    while (true)
    {
        const auto* existingPreset = findRoutingPresetByName (presets, uniqueName);
        if (existingPreset == nullptr || existingPreset == preset)
            break;
        uniqueName = requestedName + " " + juce::String (suffix++);
    }

    preset->name = uniqueName;
    selectedRoutingPresetName = uniqueName;
    if (presetCardComponent != nullptr)
    {
        presetCardComponent->refreshFromState();
        presetCardComponent->setSelectedPresetName (selectedRoutingPresetName);
    }
    saveState();
}

void RoutingComponent::deleteSelectedPreset()
{
    const auto currentName = selectedRoutingPresetName.trim();
    if (currentName.isEmpty())
        return;

    deleteRoutingPresetByName (presets, currentName);
    selectedRoutingPresetName.clear();
    if (presetCardComponent != nullptr)
        presetCardComponent->refreshFromState();
    saveState();
    refreshRoutingValidationConsole();
}

void RoutingComponent::loadSelectedPreset()
{
    const auto currentName = presetCardComponent != nullptr ? presetCardComponent->getSelectedPresetName().trim() : juce::String();
    if (currentName.isEmpty())
        return;

    const auto* preset = findRoutingPresetByName (presets, currentName);
    if (preset == nullptr)
        return;

    selectedRoutingPresetName = currentName;
    routingState.inputChannels = preset->inputChannels;
    routingState.inputPreampDb = preset->inputPreampDb;
    routingState.atmosGainDb = preset->atmosGainDb;
    routingState.inputTone = preset->inputTone;
    routingState.outputChannels = preset->outputChannels;
    routingState.linkGroups = preset->linkGroups;
    syncEngineToState();
    rebuildChannelPanels();
    resized();
    repaint();
    refreshRoutingValidationConsole();
}
} // namespace xtc

void xtc::RoutingComponent::showOutputReview()
{
    if(playbackSettings)playbackSettings->showOutputReview();
    for(auto* parent=getParentComponent();parent;parent=parent->getParentComponent())
        if(auto* viewport=dynamic_cast<juce::Viewport*>(parent)){viewport->setViewPosition(0,0);break;}
}
