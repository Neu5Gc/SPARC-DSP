#pragma once
#include "JuceIncludes.h"
#include "Routing/OutputPortOrder.h"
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
    // Playback is held because a filter file is gone; status() names it.
    bool waitsForFilterFile() const noexcept{return missingFile;}
    std::uint64_t revision() const noexcept{return editRevision;}
    bool busy() const noexcept{return locked||pending||waiting;}
    bool selectedRoutingInstalled() const noexcept{return bankInstalled&&!locked;}
    // The saved connection of the selected output has to be confirmed on the
    // connected device, even when no field of the draft differs from it.
    bool connectionReviewNeeded() const;
    // While the selected bank is not installed yet, the engine still holds the
    // previous output. Editors then show and change the bank itself.
    bool showsStoredRouting() const noexcept{return !bankInstalled&&!locked&&!installing;}
    bool editStoredRouting(const std::function<void(RoutingState&)>&);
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
    // Both arguments count the connected outputs, as headphoneOutput() does.
    bool configureHeadphoneChannels(int left,int right);
    void exportCorrection(const juce::File&,bool allowOverwrite=false);
    void importCorrection(const juce::File&);
    void chooseCorrectionFile(bool importing);
    void chooseMatrixFile();
    void importMatrixFile(const juce::File&,bool reviewed=false,std::function<void(bool,juce::String)> completion={},juce::String expectedHash={},std::function<bool()> stillCurrent={});
    void showMimoDesigner();
    void enableMatrixCorrection(bool);
    void removeMatrixCorrection(); // unassigns only; source file remains on disk
    PlaybackOutputState capture();
    // Sets busy if the refusal ends with the output transition.
    bool captureProject(persistence::SystemPresetSnapshot&,juce::String&,bool* busy=nullptr);
    void restore(const persistence::SystemPresetSnapshot&);
    // The stored rows in the order of the connected channels, which is the order
    // that setLayout and configureHeadphoneChannels expect. Rows whose channel is
    // gone follow at the end. Without a change this is the order of state().
    OutputPortOrder outputOrder() const;
    std::vector<juce::String> layoutPositions() const;
    std::vector<OutputRole> layoutRoles() const;
    int headphoneOutput(bool right) const;
    juce::String portName(const OutputPortOrder&,int output) const; // empty if unknown
    // Names the outputs in use whose channel the connected device does not offer.
    juce::String missingPortText(const std::vector<juce::String>& positions,int subs,int tr,int left,int right) const;
    juce::String missingHeadphonePorts(int left,int right) const;
    // What applying these two outputs does to the SUB and TR of the headphones.
    HeadphoneOptionals headphoneOptionalChange(int left,int right) const;
    juce::String outputNames(const std::vector<int>& outputs) const; // "SUB1 (Port 4), TR (Port 6)"
    // Why the selected output cannot play on the connected device. Names lost ports.
    juce::String connectionError() const;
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
    void captureRoom();
    void migrate();
    void changed(bool route);
    bool customRoutesStartAtOutput() const;
    bool adoptOutputOrder(PlaybackOutputState aligned);
    void adoptOldPorts();
    void install();
    void refreshOutputLabels();
    void setMessage(juce::String,bool fileMissing=false);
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
    bool missingFile=false;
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
    juce::ScopedMessageBox overwritePrompt;
    std::unique_ptr<juce::DocumentWindow> mimoWindow;
    juce::Component::SafePointer<ui::InlineFeatureHost> mimoHost;
    juce::Component::SafePointer<juce::Component> mimoEditor;
    std::uint64_t mimoEditorGeneration=0;
    double installRetryMs=0;
    std::uint64_t installFailedRevision=0;
    JUCE_DECLARE_WEAK_REFERENCEABLE(PlaybackOutputController)
};
}
