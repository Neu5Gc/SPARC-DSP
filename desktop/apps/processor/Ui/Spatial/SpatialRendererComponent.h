#pragma once
#include "../StudioModal.h"
#include "../../../measurement/Ui/Common/StudioCards.h"
#include "Ui/Spatial/SpatialPreparationAnalysisComponent.h"
#include "Audio/Spatial/RendererPreset.h"
#include "Spatialization/SpatialImpulseImport.h"
#include "SpatialImpulseImportComponent.h"
#include "HeadphonePresetControls.h"
#include "ListeningControls.h"
#include "InlineFeatureHost.h"
#include "SpatialImpulsePreviewComponent.h"

#include <atomic>


namespace xtc::ui {class InlineFeatureHost;}

namespace xtc::spatial
{
class SceneInputEditor;
class LiveSourcePort;
// One native Scene/field/output workspace. All filter preparation remains on
// SpatialSession's worker; this editor owns neither audio devices nor DSP state.
class SpatialRendererComponent final : public juce::Component, public ui::InlineFeaturePresenter, private juce::Timer
{
public:
    void openProcessingReport(){if(reportButton.onClick)reportButton.onClick();}
    void setupStudioControls();
    void attachLiveSources(LiveSourcePort&);
    bool reviewRoomAngle(int view);
    // The offscreen route tests exercise the selection without installing a graph.
    void keepReviewSelectionAsDraft() noexcept { applyDue=0; }
    explicit SpatialRendererComponent(SpatialConfiguration&);
    ~SpatialRendererComponent() override;
    std::function<void(const SpatialConfiguration&)> onApplyPreset;
    std::function<bool(const SpatialConfiguration&,juce::String&)> validatePlaybackConfiguration;
    std::function<void()> onBypass, onDraftEdited, onRoomCorrectionRequested, onOutputToolsActivated;
    std::function<void()> onHeadTrackingRequested, onExportInstalledHeadphone;
    std::function<std::unique_ptr<juce::Component>(const juce::File&)> createHeadphoneEditor;
    std::function<std::unique_ptr<juce::Component>()> createSourceEditor, createTimingEditor;
    std::function<bool()> usesHardwareInput;
    std::function<juce::String()> readPlaybackSummary;
    std::function<juce::String()> readPreparationStatus;
    std::function<bool()> readPreparationRetryAvailable;
    std::function<void(bool endpoint)> requestFieldImpulsePreview;
    std::function<std::shared_ptr<const SpatialImpulsePreview>(bool endpoint)> readFieldImpulsePreview;
    std::function<juce::String(bool endpoint)> readFieldImpulsePreviewStatus;
    std::function<bool(const SpatialConfiguration&,juce::String&)> validateBrirPreparation;
    std::function<void(const SpatialConfiguration&)> onBrirPreparationDraft;
    std::function<juce::String()> readBrirSourcePreparationStatus;
    std::function<bool()> readBrirSourcePreparing;
    std::function<bool()> readBrirSourceArmed;
    std::function<void(bool useUnchangedOriginal)> onPrepareBrirSource;
    std::function<double()> readAtmosGain;
    std::function<bool(double,juce::String&)> editAtmosGain;
    std::function<void(ListeningSelection&)> readWindowsInput;
    std::function<void(avr::WindowsInputFormat)> editWindowsInput;
    std::function<void()> refreshWindowsInput;
    ListeningSelection listeningSelection() const;
    void editListeningSelection(bool stereo,bool xtc);
    void editSpatialBypass(bool);
    void editConventionalPlayback();
    void editDownmix(bool enabled);
    void editStereoXtc(bool);
    void editStereoTracking(bool);
    void editTrackingDistance(double);
    // Selected-output control path: stages an editor/session draft only.
    // Repeating the same target preserves all pending control values.
    bool stagePlaybackDestination(bool headphones,bool speakerXtcChoice=false);
    // True means synchronously accepted or a package validation was queued;
    // asynchronous completion/actual installation remain separate status.
    bool selectPlaybackDestination(bool headphones,juce::String& error,bool speakerXtcChoice=false);
    void setPlaybackManaged(bool value){playbackManaged=value;updateEnabled();resized();}
    std::function<bool()> showXtcExpert;
    void setOutputTools(juce::Component*, std::function<int(int)> preferredHeight);
    std::function<void()> requestResponseComparison;
    void setResponseComparison(std::shared_ptr<const SpatialPreparationAnalysis>,const juce::String&);
    void setPreparationEditor(std::unique_ptr<juce::Component>,std::function<int(int)> preferredHeight, std::function<void(bool)> selectSection = {});
    std::function<void()> onPreparationEditorRequested;
    void setInputMonitor(std::unique_ptr<juce::Component>);
    void setWorkbenchMode(bool);
    enum class WorkspaceSurface { speakerVirtualization, headphoneVirtualXtc, speakerPhysicalXtc, headphoneBrirPreparation };
    void setWorkspaceSurface(WorkspaceSurface);
    void revealResponseImporter();
    WorkspaceSurface getWorkspaceSurface() const noexcept { return workspaceSurface; }
    // Same-pane feature ownership. Completion is matched to the current editor
    // and deferred; Project/context invalidation never commits pending edits.
    bool showFeatureEditor(std::unique_ptr<juce::Component>,const juce::String&) override;
    bool dismissFeatureEditor(juce::Component&) override;
    void invalidateFeatureEditors() override;
    bool hasFeatureEditor() const;
    bool isWorkbenchMode() const noexcept { return workbenchMode; }
    bool isInlineFeatureMode() const noexcept override { return workbenchMode; }
    void loadPackage(const juce::File&);
    void removeHrtfModel(); // unassigns the asset, never deletes the source file
    void refreshFromConfiguration(bool replacingProject=false);
    void setStatus(const juce::String&, bool retryAvailable = false);
    void selectCandidate(int index);
    bool openHeadphoneCorrection(const juce::File& measurement = {}); // Draft window opened, not applied.
    void openSourceTone();
    void openFilterTiming();
    void openHardwareInputMapping();
    void requestApply();
    bool hasPendingControlEdits() const noexcept;
    bool flushPendingControlEdits(juce::String& error);
    void requestBypass();
    bool attachResponses(const ImpulseBatchResult&,juce::String& error,bool draftOnly=false);
    bool isLoading() const { return pending != nullptr; }
    const RendererPackage& loadedPackage() const { return package; }
    juce::String getStatusText() const { return status.getText(); }
    void resized() override;
    void paint(juce::Graphics&) override;
    void enablementChanged() override;
    void visibilityChanged() override;
    void mouseWheelMove(const juce::MouseEvent&,const juce::MouseWheelDetails&) override;
private:
    friend struct RendererFieldTestAccess;
    friend struct UnifiedSceneTestAccess;
    void refreshSceneEditor();
    struct Load;
    std::unique_ptr<ui::InlineFeatureHost> inlineEditors;
    juce::String inlineEditorContext;
    juce::String featureEditorContext() const;
    class SceneView;
    class ResponseListModel;
    void refreshResponseList();
    void refreshSelectedResponse();
    juce::String brirResponseStateText() const;
    void timerCallback() override;
    void beginLoad(const juce::File&, bool apply);
    void updatePreview();
    void updateEnabled();
    void updateProcessingChoices();
    void layoutWorkspaceSurface();
    int layoutFieldImpulsePreview(int y,int width);
    std::unique_ptr<juce::Component> createVirtualXtcEditor();
    void browse();
    void importResponses();
    void importHrtfModel();
    void showEditor(std::unique_ptr<juce::Component>,const juce::String&);
    void showPreparationSection(bool prefix);
    void syncFieldControls(bool force=false);
    void updateStatusDisplay();
    bool requestApply(juce::String& error,bool regenerateVirtualReference=false);
    bool submitPlaybackConfiguration(const SpatialConfiguration&,juce::String* error=nullptr);
    PerceptualFieldSettings readFieldControls() const;
    SpatialConfiguration decoderReferenceDraft() const;
    SpatialConfiguration& configuration;
    ListeningPlan listeningPlan;
    juce::String lastPreparationReport;
    juce::ThreadPool pool{1};
    std::shared_ptr<Load> pending;
    RendererPackage package;
    std::unique_ptr<juce::FileChooser> chooser;
    juce::Component::SafePointer<ui::StudioModal> editorWindow;
    struct ContentPanel : juce::Component
    {
        std::array<juce::Rectangle<int>,2> cards;
        void paint(juce::Graphics&) override;
    } panel;
    juce::Viewport viewport;
    juce::Component::SafePointer<juce::Component> outputTools;
    std::function<int(int)> outputHeight;
    std::unique_ptr<juce::Component> preparationEditor;
    std::function<int(int)> preparationHeight;
    std::function<void(bool)> selectPreparationSection;
    juce::TextButton prepareBrirButton{juce::String::fromUTF8("현재 설정으로 BRIR 준비")};
    juce::ToggleButton originalBrirButton{juce::String::fromUTF8("처리 없이 원본 준비")};
    juce::Label brirPreparationSummary;
    juce::Label responseListHeading, responseResultHeading;
    std::unique_ptr<ResponseListModel> responseListModel;
    juce::ListBox responseList;
    juce::TextEditor responseInformation;
    bool comparisonOpen=false, playbackManaged=false;
    bool fieldImpulseOpen=false;
    bool fieldImpulseEndpoint=false;
    juce::TextButton fieldImpulseButton{juce::String::fromUTF8("FL 임펄스 보기")};
    std::unique_ptr<xtc::SpatialImpulsePreviewComponent> fieldImpulsePlot;
    juce::String selectedResponseId;
    juce::TextButton closeComparison{juce::String::fromUTF8("그래프 닫기")};
    juce::TextButton compareResponses{juce::String::fromUTF8("응답·지연 비교")};
    std::unique_ptr<xtc::SpatialPreparationAnalysisComponent> comparison;
    std::unique_ptr<juce::Component> inputMonitor;
    std::unique_ptr<xtc::SpatialImpulseImportComponent> responseImporter;
    std::unique_ptr<xtc::HeadphonePresetControls> headphonePresets;
    juce::Label assetsTitle, brirAssetLabel{{},"BRIR"}, orirAssetLabel{{},"ORIR"};
    juce::TextEditor brirAssets, orirAssets;
    std::unique_ptr<juce::Component> studioPlayback;

    juce::TextButton viewSwitch;
    std::unique_ptr<SceneView> scene;
    std::unique_ptr<SceneInputEditor> sceneEditor;
    bool workbenchMode=false;
    WorkspaceSurface workspaceSurface=WorkspaceSurface::speakerVirtualization;
    bool invalidHeadphoneBed=false;
    juce::Label workspaceHeading,workspaceContext;
    std::unique_ptr<juce::Component> virtualXtcEditor;
    std::uint64_t virtualXtcContextGeneration=0,virtualXtcEditorGeneration=0;
    bool responseEditorOpen=false;
    juce::String sceneEditorIdentity;
    juce::Label title, subtitle, playback, sourceLabel, inputLabel, directionLabel, outputLabel, fieldLabel, eventLabel, status, outputToolsTitle;
    juce::ComboBox authoringSection;
    juce::ComboBox processing, candidates, inputs, directions, destination, mode, length, timing, pcmOrder, directPolicy, decoderReference;
    juce::Label decoderReferenceStatus;
    ListeningControls listeningControls;

    bool listeningStereo=false;
    bool listeningBypass=false,listeningStereoXtc=false,listeningTracking=false;
    double listeningDistance=2;
    juce::TextEditor details;
    juce::TextButton loadButton, importButton, applyButton, bypassButton, eqButton, sourceButton, timingButton, reportButton, virtualXtcSettings;
    juce::TextButton exportInstalledButton{juce::String::fromUTF8("적용된 BRIR 내보내기...")};
    juce::TextButton sceneButton{juce::String::fromUTF8("장면·저역...")};
    juce::ToggleButton keepEq, autoGain, speakerXtc, modelledField;
    juce::ToggleButton learnedHrtf;
    juce::TextButton learnedHrtfImport{juce::String::fromUTF8("HRTF 모델 가져오기...")};
    juce::TextButton learnedHrtfClear{juce::String::fromUTF8("모델 연결 해제")};
    juce::Label learnedHrtfStatus;
    std::uint64_t modelImportGeneration=0;
    juce::Label modelledHint;
    juce::TextButton trackingButton{juce::String::fromUTF8("머리 추적...")};
    double applyDue=0;
    bool controlEditsPending=false;
    bool localRetryAvailable=false, displayedRetryAvailable=false;
    void scheduleApply();
    bool fieldParameterVisible(size_t) const;
    bool roomParameterVisible(size_t) const;
    void openVirtualXtc();
    juce::Slider outputTrim;
    std::array<juce::Label,12> parameterLabels;
    std::array<juce::Slider,12> parameters;
    juce::ComboBox roomProfile;
    juce::ComboBox lateModel,lateDirection;
    juce::ToggleButton lateScattering,lateMeanCompensation;
    std::array<juce::Label,3> directionalRtLabels;
    std::array<juce::Slider,24> directionalRt;
    bool directionalRecipeAuthored=false;
    std::array<juce::Label,17> roomLabels;
    std::array<juce::Slider,17> roomParameters;
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(SpatialRendererComponent)
};
}
