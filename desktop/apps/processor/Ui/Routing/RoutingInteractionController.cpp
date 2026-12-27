#include "../StudioModal.h"
#include "RoutingInteractionController.h"

#include "PeqEditorComponent.h"
#include "RoutingComponent.h"
#include "PlaybackOutputController.h"
#include "Routing/InputConvolutionOperations.h"
#include "UiTheme.h"

namespace xtc
{
namespace
{


void showFirLoadFailure (juce::Component& owner,const juce::String& reason)
{
    ui::StudioModal::showMessage(owner,
        juce::String::fromUTF8("FIR 적용 실패"),
        "The selected FIR could not be applied. The previous routing and filters are retained.\n\n"
            + (reason.isNotEmpty() ? reason : juce::String ("Check the FIR file and audio-device settings.")));
}
}

RoutingInteractionController::RoutingInteractionController (RoutingComponent& ownerToUse)
    : owner (ownerToUse)
{
}

void RoutingInteractionController::chooseConvolutionFile (ChannelLayer layer, int channelIndex)
{
    if (layer == ChannelLayer::inputSource && ! juce::isPositiveAndBelow (channelIndex, (int) owner.routingState.inputChannels.size()))
        return;
    if (layer == ChannelLayer::hardwareOutput && ! juce::isPositiveAndBelow (channelIndex, (int) owner.routingState.outputChannels.size()))
        return;

    const auto dialogTitle = layer == ChannelLayer::inputSource
        ? "Load mono or stereo FIR"
        : "Load mono FIR";

    pendingFileChooser = std::make_unique<juce::FileChooser> (dialogTitle,
                                                               owner.appStateStore.getSharedFilterDirectory(),
                                                               "*.wav;*.aiff;*.aif");

    const auto chooserFlags = juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles;
    pendingFileChooser->launchAsync (chooserFlags,
                                     [this, safe=juce::Component::SafePointer<RoutingComponent>(&owner), layer, channelIndex] (const juce::FileChooser& chooser)
                                     {
                                         if(!safe||pendingFileChooser.get()!=&chooser)return;
                                         const auto selectedFile = chooser.getResult();
                                         pendingFileChooser.reset();

                                         if (! selectedFile.existsAsFile())
                                             return;

                                         assignCustomConvolutionFile (owner.routingState, layer, channelIndex, selectedFile.getFullPathName());
                                         owner.applyLinkedChannelCopies (layer, channelIndex);
                                         juce::String error;
                                         if (! owner.syncEngineToState (&error))
                                             showFirLoadFailure(owner,error);
                                         owner.refreshLinkState();
                                     });
}

void RoutingInteractionController::chooseHardwareOutputMultichannelConvolution (std::vector<int> outputIndices, std::function<bool()> current, std::function<void()> installed)
{
    if (outputIndices.empty())
    {
        ui::StudioModal::showMessage(owner,
                                                juce::String::fromUTF8("다채널 FIR 불러오기"),
                                                "Select at least one Hardware Output first.");
        return;
    }

    for (const auto output : outputIndices)
    {
        const auto groupIndex = owner.findLinkGroupIndex (ChannelLayer::hardwareOutput, output);
        if (juce::isPositiveAndBelow (groupIndex, (int) owner.routingState.linkGroups.size())
            && owner.routingState.linkGroups[(size_t) groupIndex].memberChannels.size() > 1)
        {
            ui::StudioModal::showMessage(owner,
                juce::String::fromUTF8("다채널 FIR 불러오기"),
                "Hardware Output " + juce::String (output + 1)
                    + " belongs to a link group. Unlink mapped outputs before assigning different FIR channels.");
            return;
        }
    }

    pendingFileChooser = std::make_unique<juce::FileChooser> (
        "Load N-channel FIR for selected Hardware Outputs",
        owner.appStateStore.getSharedFilterDirectory(),
        "*.wav;*.aiff;*.aif");
    const auto chooserFlags = juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles;
    pendingFileChooser->launchAsync (
        chooserFlags,
        [this, safe=juce::Component::SafePointer<RoutingComponent>(&owner), current, installed, outputIndices = std::move (outputIndices)] (const juce::FileChooser& chooser)
        {
            if(!safe||pendingFileChooser.get()!=&chooser)return;
            const auto selectedFile = chooser.getResult();
            pendingFileChooser.reset();
            if (! selectedFile.existsAsFile())
                return;

            if(current && !current())return;
            auto candidate = owner.routingState;
            juce::String error;
            if (! assignMultichannelConvolutionFileToOutputs (candidate,
                                                               outputIndices,
                                                               selectedFile,
                                                               owner.audioEngine.getFormatManager(),
                                                               owner.audioEngine.getCurrentOutputSampleRate(),
                                                               error))
            {
                ui::StudioModal::showMessage(owner,
                                                        juce::String::fromUTF8("다채널 FIR 불러오기"),
                                                        error);
                return;
            }

            auto previous = owner.routingState;
            owner.routingState = std::move (candidate);
            if (! owner.syncEngineToState (&error))
            {
                owner.routingState=std::move(previous);
                showFirLoadFailure(owner,error);
            }
            else if(installed)installed();
            owner.refreshLinkState();
        });
}

void RoutingInteractionController::openPeqEditor (ChannelLayer layer,int channelIndex)
{
    const int count=layer==ChannelLayer::inputSource?(int)owner.routingState.inputChannels.size():(int)owner.routingState.outputChannels.size();
    if(!owner.featureEditingAllowed()||!juce::isPositiveAndBelow(channelIndex,count))return;
    const bool output=layer==ChannelLayer::hardwareOutput;
    const auto binding=output?owner.routingState.outputChannels[(size_t)channelIndex]:OutputChannelConfig{};
    const auto showTrControls=output&&isTrOutput(binding.role);
    const auto token=owner.featureGeneration+1,restore=owner.audioEngine.getRoutingRestoreGeneration();
    const int bank=owner.playbackOutputs?(int)owner.playbackOutputs->state().selected:-1;const auto topology=owner.audioEngine.getOutputTopologyIdentifier();
    auto editorIdentity=std::make_shared<juce::Component::SafePointer<PeqEditorComponent>>();
    auto editor=std::make_unique<PeqEditorComponent>(owner.getChannelConfig(layer,channelIndex),showTrControls,owner.appStateStore,
        [safe=juce::Component::SafePointer<RoutingComponent>(&owner),editorIdentity,layer,channelIndex,output,binding,token,restore,bank,topology,
         expected=owner.getChannelConfig(layer,channelIndex),revision=owner.audioEngine.getRoutingRevision()](const ChannelDspConfig& updated) mutable
        {
            if(!safe)return;
            const int currentCount=output?(int)safe->routingState.outputChannels.size():(int)safe->routingState.inputChannels.size();
            bool valid=safe->featureContextCurrent(token,revision,restore,bank,topology)&&juce::isPositiveAndBelow(channelIndex,currentCount);
            if(valid&&output){const auto& current=safe->routingState.outputChannels[(size_t)channelIndex];valid=current.role==binding.role&&current.source==binding.source&&current.speakerPosition==binding.speakerPosition&&current.endpoint==binding.endpoint;}
            if(valid)valid=safe->getChannelConfig(layer,channelIndex)==expected;
            if(!valid)
            {
                if(*editorIdentity){(*editorIdentity)->setPreviewNotice(juce::String::fromUTF8("출력·프로젝트·연결이 변경되었습니다. 이 편집기를 다시 여세요. 현재 소리는 유지됩니다."));(*editorIdentity)->setEnabled(false);}return;
            }
            safe->getMutableChannelConfig(layer,channelIndex)=updated;safe->applyLinkedChannelCopies(layer,channelIndex);
            juce::String error;
            if(!safe->syncEngineToState(&error))
            {if(*editorIdentity){(*editorIdentity)->setConfig(safe->getChannelConfig(layer,channelIndex));(*editorIdentity)->setPreviewNotice(error);}return;}
            expected=safe->getChannelConfig(layer,channelIndex);revision=safe->audioEngine.getRoutingRevision();safe->featureRoutingRevision=revision;
            safe->refreshLinkState();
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
    editor->setSize(1040,showTrControls?920:760);
    ui::StudioModal::show(owner,title,std::move(editor));
}
} // namespace xtc
