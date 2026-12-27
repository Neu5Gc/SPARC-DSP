#pragma once
#include "../StudioModal.h"
#include "JuceIncludes.h"
#include "Routing/PlaybackOutputState.h"
#include "InlineFeatureHost.h"
#include <memory>

namespace xtc
{
class AppStateStore;class AudioEngine;class RoutingComponent;class SpatialSession;
namespace ui {class InlineFeatureHost;}
namespace persistence {struct SystemPresetSnapshot;}
class PlaybackOutputController final : public juce::ChangeBroadcaster,private juce::Timer
{
public:
    PlaybackOutputController(AppStateStore&,AudioEngine&,RoutingComponent&,SpatialSession&,std::shared_ptr<measurements::RoomCorrectionWorkspace>);
    ~PlaybackOutputController() override;
    const PlaybackOutputState& state() const noexcept{return data;}
    juce::String status() const{return message;}
    std::uint64_t revision() const noexcept{return editRevision;}
    bool busy() const noexcept{return locked||pending||waiting;}
    bool selectedRoutingInstalled() const noexcept{return bankInstalled&&!locked;}
    bool editsLocked() const;
    bool rendererRetryAvailable() const;
    bool retryOutputPreparation();
    // Authoring destination is independent of whether audible output is ready.
    // Call once after wiring; select/restore also deliver it synchronously.
    void syncEditDestination();
    enum class CorrectionTransferBlocker { none, project, measurement, outputRouting, preparation };
    CorrectionTransferBlocker correctionTransferBlocker() const noexcept;
    static juce::String correctionTransferReason(CorrectionTransferBlocker);
    bool matrixOwnsOutput(int output) const noexcept;
    void setLocked(bool value);
    std::function<ui::InlineFeatureHost*()> resolveInlineFeatureHost;
    void select(PlaybackOutputType);
    void holdForIncompatibleRenderer(const juce::String& reason);
    void include(bool subs,bool tr);
    void setLevel(int kind,double value,int output=-1);
    void review(PlaybackOutputType,int left,int right);
    bool configureHeadphoneChannels(int left,int right);
    void exportCorrection(const juce::File&);
    void importCorrection(const juce::File&);
    void chooseCorrectionFile(bool importing);
    void chooseMatrixFile();
    void importMatrixFile(const juce::File&,bool reviewed=false,std::function<void(bool,juce::String)> completion={},juce::String expectedHash={},std::function<bool()> stillCurrent={});
    void showMimoDesigner();
    void saveSupportDraft(const juce::var&);
    void chooseExternalConvolution();
    void enableMatrixCorrection(bool);
    void removeMatrixCorrection(); // unassigns only; source file remains on disk
    PlaybackOutputState capture();
    bool captureProject(persistence::SystemPresetSnapshot&,juce::String&);
    void restore(const persistence::SystemPresetSnapshot&);
    std::vector<juce::String> layoutPositions() const;
    bool setLayout(const std::vector<juce::String>&,juce::String&,int subs=-1,int tr=-1);
    // One guarded physical-layout draft; contributions belong to the speaker bank.
    bool setSceneEndpoints(const std::vector<OutputChannelConfig>&,std::uint64_t expectedRevision,juce::String&);
    void importSpeakerGeometry(const juce::File&,std::function<void(bool,juce::String)> completion={},std::function<bool()> stillCurrent={});
    std::vector<juce::String> outputLabels() const;
    std::function<bool(PlaybackOutputType,juce::String&)> requestDestination;
    std::function<void(PlaybackOutputType)> onEditDestination;
    std::function<bool()> readSpeakerXtc;
    std::function<void()> onPreferences,onCorrection,onHeadphone;
    std::function<void()> beforeOutputChange;
    std::function<void()> onRuntimeRoutingInstalled;
private:
    friend struct PlaybackOutputControllerTestAccess;
    void invalidateMimoEditor();
    void timerCallback() override;
    void captureActive();
    void migrate();
    void changed(bool route);
    void install();
    void refreshOutputLabels();
    void setMessage(juce::String);
    bool allowCorrectionTransfer(bool importing);
    bool prepareSelectedMatrix();
    void cancelMatrixPreparation();
    struct MatrixPreparation;
    std::shared_ptr<MatrixPreparation> matrixPending;
    std::uint64_t matrixGeneration=0;
    std::uint64_t matrixImportGeneration=0;
    std::uint64_t geometryImportGeneration=0;
    AppStateStore& store;AudioEngine& engine;RoutingComponent& routing;SpatialSession& session;
    std::shared_ptr<measurements::RoomCorrectionWorkspace> workspace;
    PlaybackOutputState data;
    RoutingState retainedRouting;
    PlaybackOutputType retainedType=PlaybackOutputType::speakers;
    juce::String message;
    juce::String labelTopology;
    std::vector<juce::String> cachedOutputLabels;
    bool locked=false,pending=false,waiting=false,installing=false,bankInstalled=true;
    bool destinationRequestFailed=false,destinationRequestWasBusy=false;
    std::uint64_t failedDestinationEditRevision=0;
    std::uint64_t failedDestinationBrirRevision=0;
    bool observedMeasurementBusy=false;
    std::uint64_t editRevision=0,observedRoute=0,observedRoom=0;
    juce::ThreadPool files{1};
    std::unique_ptr<juce::FileChooser> chooser;
    juce::Component::SafePointer<ui::StudioModal> mimoWindow;
    juce::Component::SafePointer<ui::InlineFeatureHost> mimoHost;
    juce::Component::SafePointer<juce::Component> mimoEditor;
    std::uint64_t mimoEditorGeneration=0;
    JUCE_DECLARE_WEAK_REFERENCEABLE(PlaybackOutputController)
};
}
