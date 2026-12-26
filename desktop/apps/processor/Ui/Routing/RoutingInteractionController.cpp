#include "RoutingInteractionController.h"

#include "PeqEditorComponent.h"
#include "RoutingComponent.h"
#include "PlaybackOutputController.h"
#include "Audio/Spatial/SpatialGraph.h"
#include "Routing/InputConvolutionOperations.h"
#include "Routing/LinkGroupOperations.h"
#include "UiTheme.h"

#include <algorithm>
#include <utility>

namespace xtc
{
namespace
{
const auto bodyColour = ui::bodyColour();

juce::String ko (const char* text) { return juce::String::fromUTF8 (text); }

void showFirNotice (const juce::String& text)
{
    juce::AlertWindow::showMessageBoxAsync (juce::MessageBoxIconType::WarningIcon, ko ("FIR를 적용하지 않았습니다"), text);
}

void showFirLoadFailure (const juce::String& reason)
{
    showFirNotice (ko ("이전 연결과 필터를 유지합니다.\n\n")
                   + (reason.isNotEmpty() ? reason : ko ("FIR 파일과 출력 장치 설정을 확인하세요.")));
}
}

bool isTransientRoutingError (const juce::String& error)
{
    return error.contains ("transition is") || error.contains ("transitions could not be reclaimed")
        || error.contains ("audio device changed") || error.contains ("routing state changed");
}

bool installedSceneUsesXtc (const spatial::SpatialGraphDesign& design) noexcept
{
    return spatial::rendererUsesXtc (design.configuration)
        && (design.physicalXtc != nullptr || design.trackedStereo != nullptr || design.physicalXtcHash.isNotEmpty());
}

RoutingInteractionController::RoutingInteractionController (RoutingComponent& ownerToUse)
    : owner (ownerToUse)
{
}

RoutingInteractionController::~RoutingInteractionController() { stopTimer(); }

RoutingInteractionController::Context RoutingInteractionController::currentContext() const
{
    return { owner.audioEngine.getRoutingRestoreGeneration(),
             owner.playbackOutputs ? (int) owner.playbackOutputs->state().selected : -1,
             owner.audioEngine.getOutputTopologyIdentifier() };
}

void RoutingInteractionController::submitEdit (EditKind kind, ChannelLayer layer, int channel, Edit apply, EditResult finished,
                                                std::vector<int> batchOutputs)
{
    // A new submission after an empty queue starts a separate operation. Old
    // failures still notify their controls, but must not reject this operation.
    if (pendingEdits.empty())
        failureAwaitingFlush = false;
    if (owner.playbackOutputs != nullptr && owner.playbackOutputs->showsStoredRouting())
    {
        const auto& stored = owner.playbackOutputs->state().active().routing;
        const int count = (int) (layer == ChannelLayer::hardwareOutput ? stored.outputChannels.size() : stored.inputChannels.size());
        const auto valid = [count] (int row) { return juce::isPositiveAndBelow (row, count); };
        if (((channel >= 0 || batchOutputs.empty()) && !valid (channel))
            || !std::all_of (batchOutputs.begin(), batchOutputs.end(), valid)
            || !owner.playbackOutputs->editStoredRouting (apply))
        {
            failure = ko ("저장된 출력 배정에 편집을 반영할 수 없습니다. 채널을 다시 확인하세요.");
            failureAwaitingFlush = true;
            if (finished) finished (false, failure);
            return;
        }
        if (finished)
            finished (true, {});
        owner.sendChangeMessage();
        return;
    }
    if (pendingEdits.empty())
        context = currentContext();
    if (! batchOutputs.empty())
    {
        // Only the key is sorted. The WAV channel order in apply stays intact.
        std::sort (batchOutputs.begin(), batchOutputs.end());
        std::erase_if (pendingEdits, [&] (const Pending& e)
        { return e.kind == kind && e.layer == layer && e.batchOutputs == batchOutputs; });
    }
    else if (kind != EditKind::links && channel >= 0)
        cancelEdit (kind, layer, channel);
    pendingEdits.push_back ({ kind, layer, channel, std::move (apply), std::move (finished), std::move (batchOutputs) });
    juce::String error;
    if (! installPendingEdits (error))
        startTimer (15);
}

void RoutingInteractionController::cancelEdit (EditKind kind, ChannelLayer layer, int channel)
{
    std::erase_if (pendingEdits, [&] (const auto& e)
    { return e.kind == kind && e.layer == layer && e.channel == channel && e.batchOutputs.empty(); });
}

void RoutingInteractionController::applyPendingEdits (RoutingState& state) const
{
    if (pendingEdits.empty() || ! (context == currentContext()))
        return;
    for (const auto& edit : pendingEdits)
        if (edit.channel < (int) (edit.layer == ChannelLayer::hardwareOutput ? state.outputChannels.size() : state.inputChannels.size()))
            edit.apply (state);
}

void RoutingInteractionController::settlePendingEdits()
{
    for (const auto& edit : std::exchange (pendingEdits, {}))
        if (edit.finished)
            edit.finished (true, {});
}

// Leaves the edits pending after a transient refusal. A final refusal is reported
// from the timer, because the caller may be the control that has to be reset.
bool RoutingInteractionController::installPendingEdits (juce::String& error)
{
    if (pendingEdits.empty())
        return true;
    if (installing)
        return false;
    if (! (context == currentContext()))
    {
        failPendingEdits (error = ko ("출력·프로젝트·연결이 변경되어 편집을 반영하지 않았습니다."));
        return false;
    }
    owner.audioEngine.reclaimCompletedRoutingTransitions();
    // Do not prepare filters while the previous crossfade still runs. Other causes,
    // such as a disconnected extra output, must not block an edit for long.
    if (! owner.audioEngine.isRoutingRestoreReady() && waitedTicks < 8)
    {
        ++waitedTicks;
        error = ko ("이전 변경을 반영하는 중입니다. 잠시 뒤 다시 시도하세요.");
        return false;
    }
    waitedTicks = 0;

    owner.refreshRoutingSnapshot();
    applyPendingEdits (owner.routingState);
    const auto revision = owner.audioEngine.getRoutingRevision();
    auto submitted = std::move (pendingEdits);
    pendingEdits.clear();
    bool installed;
    {
        const juce::ScopedValueSetter<bool> guard (installing, true);
        installed = owner.syncEngineToState (&error);
    }
    if (! installed)
    {
        const bool retry = isTransientRoutingError (error);
        pendingEdits.insert (pendingEdits.begin(), std::make_move_iterator (submitted.begin()), std::make_move_iterator (submitted.end()));
        if (! retry)
            failPendingEdits (error);
        return false;
    }
    // An open feature editor stays valid when only this queue changed the routing.
    if (owner.featureRoutingRevision == revision)
        owner.featureRoutingRevision = owner.audioEngine.getRoutingRevision();
    for (const auto& edit : submitted)
        if (edit.finished)
            edit.finished (true, {});
    return true;
}

void RoutingInteractionController::failPendingEdits (const juce::String& error)
{
    failure = error.isNotEmpty() ? error : ko ("편집을 반영하지 못했습니다.");
    failureAwaitingFlush = true;
    failedEdits.insert (failedEdits.end(), std::make_move_iterator (pendingEdits.begin()), std::make_move_iterator (pendingEdits.end()));
    pendingEdits.clear();
    startTimer (15);
}

void RoutingInteractionController::timerCallback()
{
    juce::String error;
    const bool waiting = ! pendingEdits.empty() && ! installPendingEdits (error);
    const auto failed = std::exchange (failedEdits, {});
    if (! waiting || pendingEdits.empty())
        stopTimer();
    if (failed.empty())
        return;
    const auto reason = failure;
    failureAwaitingFlush = false;
    for (const auto& edit : failed)
        if (edit.finished)
            edit.finished (false, reason);
    owner.refreshLinkState();
    owner.sendChangeMessage();
}

bool RoutingInteractionController::flushPendingEdits (juce::String& error)
{
    // A crossfade ends within a few audio blocks. The limit covers a stopped callback.
    for (int attempt = 0; ! pendingEdits.empty() && ! failureAwaitingFlush; ++attempt)
    {
        if (installPendingEdits (error) || failureAwaitingFlush)
            break;
        if (attempt == 40)
            return false;
        juce::Thread::sleep (5);
    }
    // submitEdit can fail synchronously and move the whole queue to the timer.
    // Report that refusal once without consuming the deferred control callbacks.
    if (std::exchange (failureAwaitingFlush, false))
    {
        error = failure;
        return false;
    }
    error.clear();
    return true;
}

void RoutingInteractionController::chooseConvolutionFile (ChannelLayer layer, int channelIndex)
{
    const bool output = layer == ChannelLayer::hardwareOutput;
    const auto count = output ? owner.routingState.outputChannels.size() : owner.routingState.inputChannels.size();
    if (! juce::isPositiveAndBelow (channelIndex, (int) count))
        return;

    pendingFileChooser = std::make_unique<juce::FileChooser> (output ? ko ("모노 FIR 불러오기") : ko ("모노 또는 스테레오 FIR 불러오기"),
                                                               owner.appStateStore.getSharedFilterDirectory(),
                                                               "*.wav;*.aiff;*.aif");
    const auto binding = output ? owner.routingState.outputChannels[(size_t) channelIndex] : OutputChannelConfig {};
    const auto chooserFlags = juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles;
    pendingFileChooser->launchAsync (chooserFlags,
        [this, layer, channelIndex, output, binding, opened = currentContext()] (const juce::FileChooser& chooser)
        {
            const auto selectedFile = chooser.getResult();
            pendingFileChooser.reset();

            if (! selectedFile.existsAsFile())
                return;
            const auto& outputs = owner.routingState.outputChannels;
            if (! (opened == currentContext())
                || (output && (! juce::isPositiveAndBelow (channelIndex, (int) outputs.size())
                               || outputs[(size_t) channelIndex].role != binding.role
                               || outputs[(size_t) channelIndex].speakerPosition != binding.speakerPosition)))
            {
                showFirLoadFailure (ko ("파일을 고르는 동안 출력 설정이 바뀌었습니다. 현재 채널을 확인하고 다시 불러오세요."));
                return;
            }
            submitEdit (EditKind::filter, layer, channelIndex,
                [layer, channelIndex, path = selectedFile.getFullPathName()] (RoutingState& state)
                {
                    assignCustomConvolutionFile (state, layer, channelIndex, path);
                    copyLinkedChannelSettings (state, layer, channelIndex);
                },
                [] (bool installed, const juce::String& error) { if (! installed) showFirLoadFailure (error); });
        });
}

void RoutingInteractionController::chooseHardwareOutputMultichannelConvolution (std::vector<int> outputIndices)
{
    if (outputIndices.empty())
    {
        showFirNotice (ko ("먼저 물리 출력을 하나 이상 선택하세요."));
        return;
    }

    const auto links = owner.editedRoutingState().linkGroups;
    for (const auto output : outputIndices)
    {
        const auto groupIndex = xtc::findLinkGroupIndex (links, ChannelLayer::hardwareOutput, output);
        if (groupIndex >= 0 && links[(size_t) groupIndex].memberChannels.size() > 1)
        {
            showFirNotice (ko ("장치 출력 ") + juce::String (output + 1)
                           + ko ("이 연결 그룹에 있습니다. 채널마다 다른 FIR를 쓰려면 먼저 연결을 해제하세요."));
            return;
        }
    }

    pendingFileChooser = std::make_unique<juce::FileChooser> (
        ko ("선택한 물리 출력의 다채널 FIR 불러오기"),
        owner.appStateStore.getSharedFilterDirectory(),
        "*.wav;*.aiff;*.aif");
    const auto chooserFlags = juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles;
    pendingFileChooser->launchAsync (
        chooserFlags,
        [this, outputIndices = std::move (outputIndices), opened = currentContext()] (const juce::FileChooser& chooser)
        {
            const auto selectedFile = chooser.getResult();
            pendingFileChooser.reset();
            if (! selectedFile.existsAsFile())
                return;
            if (! (opened == currentContext()))
            {
                showFirLoadFailure (ko ("파일을 고르는 동안 출력 설정이 바뀌었습니다. 현재 채널을 확인하고 다시 불러오세요."));
                return;
            }

            auto candidate = owner.editedRoutingState();
            juce::String error;
            if (! assignMultichannelConvolutionFileToOutputs (candidate,
                                                               outputIndices,
                                                               selectedFile,
                                                               owner.audioEngine.getFormatManager(),
                                                               owner.audioEngine.getCurrentOutputSampleRate(),
                                                               error))
            {
                showFirLoadFailure (error);
                return;
            }

            std::vector<std::pair<int, InputConvolutionConfig>> assigned;
            for (const auto output : outputIndices)
                assigned.emplace_back (output, candidate.outputChannels[(size_t) output].convolution);
            submitEdit (EditKind::filter, ChannelLayer::hardwareOutput, -1,
                [assigned = std::move (assigned)] (RoutingState& state)
                {
                    for (const auto& [output, filter] : assigned)
                        if (juce::isPositiveAndBelow (output, (int) state.outputChannels.size()))
                            state.outputChannels[(size_t) output].convolution = filter;
                },
                [] (bool installed, const juce::String& reason) { if (! installed) showFirLoadFailure (reason); },
                outputIndices);
        });
}

void RoutingInteractionController::openPeqEditor (ChannelLayer layer,int channelIndex)
{
    const int count=layer==ChannelLayer::inputSource?(int)owner.routingState.inputChannels.size():(int)owner.routingState.outputChannels.size();
    if(!owner.featureEditingAllowed()||!juce::isPositiveAndBelow(channelIndex,count))return;
    const bool output=layer==ChannelLayer::hardwareOutput;
    juce::String waiting;flushPendingEdits(waiting);
    const auto binding=output?owner.routingState.outputChannels[(size_t)channelIndex]:OutputChannelConfig{};
    const auto showTrControls=output&&isTrOutput(binding.role);
    const auto token=owner.featureGeneration+1,restore=owner.audioEngine.getRoutingRestoreGeneration();
    const int bank=owner.playbackOutputs?(int)owner.playbackOutputs->state().selected:-1;const auto topology=owner.audioEngine.getOutputTopologyIdentifier();
    auto editorIdentity=std::make_shared<juce::Component::SafePointer<PeqEditorComponent>>();
    const auto shownConfig=[layer,channelIndex](const RoutingComponent& routing)
    {
        const auto state=routing.editedRoutingState();
        if(layer==ChannelLayer::hardwareOutput)return juce::isPositiveAndBelow(channelIndex,(int)state.outputChannels.size())?state.outputChannels[(size_t)channelIndex].dsp:ChannelDspConfig{};
        return juce::isPositiveAndBelow(channelIndex,(int)state.inputChannels.size())?state.inputChannels[(size_t)channelIndex].dsp:ChannelDspConfig{};
    };
    const auto initial=shownConfig(owner);
    auto editor=std::make_unique<PeqEditorComponent>(initial,showTrControls,owner.appStateStore,
        [safe=juce::Component::SafePointer<RoutingComponent>(&owner),editorIdentity,layer,channelIndex,output,binding,token,restore,bank,topology,shownConfig,
         expected=std::make_shared<ChannelDspConfig>(initial),revision=owner.audioEngine.getRoutingRevision()](const ChannelDspConfig& updated) mutable
        {
            if(!safe)return;
            const int currentCount=output?(int)safe->routingState.outputChannels.size():(int)safe->routingState.inputChannels.size();
            if(safe->canonicalNavigation)revision=safe->featureRoutingRevision;
            bool valid=safe->featureContextCurrent(token,revision,restore,bank,topology)&&juce::isPositiveAndBelow(channelIndex,currentCount);
            if(valid&&output){const auto& current=safe->routingState.outputChannels[(size_t)channelIndex];valid=current.role==binding.role&&current.source==binding.source&&current.speakerPosition==binding.speakerPosition&&current.endpoint==binding.endpoint;}
            if(valid)valid=shownConfig(*safe)==*expected;
            if(!valid)
            {
                if(*editorIdentity){(*editorIdentity)->setPreviewNotice(juce::String::fromUTF8("출력·프로젝트·연결이 변경되었습니다. 이 편집기를 다시 여세요. 현재 소리는 유지됩니다."));(*editorIdentity)->setEnabled(false);}return;
            }
            *expected=updated;
            safe->interactionController->submitEdit(EditKind::eq,layer,channelIndex,
                [layer,channelIndex,updated](RoutingState& state)
                {
                    (layer==ChannelLayer::hardwareOutput?state.outputChannels[(size_t)channelIndex].dsp:state.inputChannels[(size_t)channelIndex].dsp)=updated;
                    copyLinkedChannelSettings(state,layer,channelIndex);
                },
                [safe,editorIdentity,shownConfig,expected](bool installed,const juce::String& error)
                {
                    if(!safe)return;
                    *expected=shownConfig(*safe);
                    if(installed){safe->refreshLinkState();return;}
                    if(!*editorIdentity)return;
                    (*editorIdentity)->setConfig(*expected);
                    (*editorIdentity)->setPreviewNotice(juce::String::fromUTF8("변경을 반영하지 못했습니다. ")+error);
                });
        });
    *editorIdentity=editor.get();
    const auto identity=output?owner.getHardwareOutputIdentity(channelIndex):RoutingComponent::OutputIdentity{};
    const auto title=output?juce::String::fromUTF8("개별 출력 EQ · ")+identity.target+juce::String::fromUTF8 (" · ")+identity.hardware
        :juce::String::fromUTF8("입력 EQ · ")+juce::String(channelIndex+1);
    if(owner.canonicalNavigation)
    {
        editor->setCompactPresentation(true);editor->setSize(640,showTrControls?840:620);
        editor->setPreviewNotice(juce::String::fromUTF8("편집한 EQ는 재생에 반영됩니다."),false);
        owner.presentFeature(std::move(editor),title);return;
    }
    juce::DialogWindow::LaunchOptions options;options.content.setOwned(editor.release());options.dialogTitle=title;options.componentToCentreAround=&owner;
    options.escapeKeyTriggersCloseButton=true;options.useNativeTitleBar=true;options.resizable=true;options.dialogBackgroundColour=bodyColour;
    auto* window=options.create();window->centreWithSize(1040,showTrControls?920:760);window->setVisible(true);
}
} // namespace xtc
