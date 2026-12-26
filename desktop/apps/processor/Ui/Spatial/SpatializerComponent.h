#pragma once
#include "../StudioModal.h"
#include "JuceIncludes.h"
#include "Spatialization/SpatialConfiguration.h"
#include "Spatialization/SpatialImpulseImport.h"
#include "Spatialization/FilterLatency.h"
#include "Spatialization/SpatialPreparationAnalysis.h"
#include "Audio/Engine/RuntimePeakMonitor.h"
#include <functional>
#include <array>
#include <atomic>
#include <memory>
#include <vector>

namespace xtc
{
namespace ui {class InlineFeaturePresenter;}
// Message-thread editor only. The owner snapshots configuration and generates /
// installs the graph on its worker; this component never opens audio devices.
class SpatializerComponent final : public juce::Component
{
public:
    explicit SpatializerComponent (spatial::SpatialConfiguration&);
    ~SpatializerComponent() override;
    void showMimoDesigner();
    // Opens the real source-domain designer independently of BRIR preparation.
    void openSourceMimoDesigner() { showMimoDesigner(); }
    void closeMimoDesigner();
    // The shell supplies the selected listening bank, independently of the
    // renderer draft, which may still be waiting for output configuration.
    std::function<bool()> readSourceMimoEnvironment;
    bool sourceMimoEnvironmentAvailable() const;
    std::function<void()> onMimoAuthoringEdited;
    std::function<void()> onEdited, onApply, onLegacyRequested, onResetPeak, onExportInstalledHeadphone;
    // Source preparation is independent of headphone EQ and final XTC design.
    // Hosts without source callbacks retain their existing general callbacks.
    std::function<void()> onBrirSourceEdited, onBrirSourceApply;
    std::function<void(const spatial::FilterLatencySettings&, const spatial::HeadphoneRoomSettings&)> onAnalyseLatency;
    std::function<void(spatial::RenderDestination)> onModeChanged;
    // The main window owns this page. Mounting never transfers ownership.
    void setSpeakerContent (juce::Component*);
    void setSpeakerLayout (std::function<int(int)> preferredHeight,
                           std::function<juce::Rectangle<int>(int)> headerBounds);
    std::function<void()> onContentHeightChanged, onBypassGainEdited;
    std::function<void(bool)> onSpeakerSourceChanged;
    void setSpeakerSourceShared(bool);
    bool setBypassGain(double);
    void refreshFromConfiguration();
    bool acceptBrirPreparationDraft();
    void refreshPreparationPanel();
    void setStatus (juce::String, bool sessionReport = false);
    void setPreparationAnalysis(std::shared_ptr<const spatial::SpatialPreparationAnalysis>);
    // Installed playback is supplied by the owner; changing this readout never edits the draft.
    void setPlaybackSummary (const juce::String& title, const juce::String& detail);
    int getPreferredContentHeight (int availableHeight) const noexcept;
    int getPreferredContentHeight (int availableHeight, int width) const;
    void setRuntimeState (bool active, int fault = 0);
    void setGainRuntimeState (bool hasEstimate, double suggestedDb, double appliedDb);
    void setRuntimePeak (RuntimePeakSnapshot, std::uint32_t nowMs, bool monitoring);
    bool setSpatialGain (bool automatic, double trimDb);
    std::unique_ptr<juce::Component> createPostEqEditor(const juce::File& headphoneMeasurement = {});
    void paint (juce::Graphics&) override;
    void resized() override;

    // Validated editor operations also used by the UI regression checks.
    bool setHeadphoneVoicingOptions (const acoustic::BrirVoicingSettings&, const juce::String& donorFile);
    std::unique_ptr<juce::Component> createHeadphoneVoicingEditor();
    bool setHeadphoneEtcOptions (const acoustic::EtcSettings&, const juce::String& targetCsv);
    bool setHeadphoneRoomOptions (const spatial::HeadphoneRoomSettings&);
    bool setHeadphoneRoomOptions (const spatial::HeadphoneRoomSettings&, const acoustic::EtcSettings&, const juce::String& targetCsv);
    std::unique_ptr<juce::Component> createHeadphoneRoomEditor();
    bool setBrirPreparationOptions (const spatial::BrirSourcePreparationSettings&);
    std::unique_ptr<juce::Component> createBrirPreparationEditor();
    std::unique_ptr<juce::Component> createBrirPreparationPanel();
    // Existing independent drafts share one responsive processing surface.
    void selectBrirPreparationSection(bool prefix);
    static int brirPreparationPanelHeight(int width) noexcept {return width>=1536?700:1216;}
    int currentBrirPreparationPanelHeight(int width) const;
    std::function<void()> onBrirPreparationLayoutChanged;
    bool setFilterLatencyOptions (const spatial::FilterLatencySettings&, const spatial::HeadphoneRoomSettings&);
    std::unique_ptr<juce::Component> createFilterLatencyEditor();
    bool setHeadphoneCleanupOptions (bool removePreOnset, bool noiseTail);
    bool setHeadphoneItdPolicy (spatial::HeadphoneItdPolicy);
    bool setDestination (spatial::RenderDestination);
    bool setSharedModel (bool);
    bool setListeningLayout (spatial::LayoutKind);
    bool setSecondaryListeningLayout (std::optional<spatial::LayoutKind>);
    bool importBrirFile (const juce::File&, juce::String& error);
    bool importOrirFile (const juce::File&, juce::String& error);
    bool setBrirPlaybackTaps (int);
    bool setSpeakerLayout (spatial::LayoutKind);
    bool attachImpulseBatch (const spatial::ImpulseBatchResult&, juce::String& error);
    bool setBrirAssignment (bool physical, const spatial::BrirAssignment&);
    bool setCorrectionOptions (int mode, double upperHz, double cycles, int bassMode, double bassHz);

private:
    class AssignmentRow;
    class CorrectionPopup;
    class EtcPopup;
    class VoicingPopup;
    class SourcePreparationPopup;
    class LatencyPopup;
    class PreparationPanel;
    class SourceMimoPanel;
    ui::InlineFeaturePresenter* inlineEditorHost() const;
    bool showInlineEditor(std::unique_ptr<juce::Component>&,const juce::String&);
    void showVoicingPopup();
    void showEtcPopup();
    void showBrirPreparationPopup();
    void showLatencyPopup();
    void showImpulseBatchImport();
    void showOrirImport();
    void edited (bool rebuildRows = false, bool brirSource = false);
    void prepareBrirSource();
    void updateControls();
    void rebuildAssignments();
    void chooseImpulse (bool physical, std::string channelId, bool omni);
    void showCorrectionPopup();
    void showResultDetails();
    void showPostEq();
    void showSweepImport();
    void showImpulseImport();
    void estimateHeadSize();
    spatial::BrirAssignment assignmentFor (bool physical, const std::string&) const;
    spatial::SpatialConfiguration& configuration;
    std::shared_ptr<std::atomic<unsigned>> headEstimateGeneration = std::make_shared<std::atomic<unsigned>>(0);
    juce::Component::SafePointer<juce::Component> speakerContent;
    std::function<int(int)> speakerPreferredHeight;
    std::function<juce::Rectangle<int>(int)> speakerHeaderBounds;
    std::array<int, 7> headphoneCardHeights() const;
    bool updating = false;
    bool runtimeActive = false;
    int runtimeFault = 0;
    juce::Rectangle<int> peakBarBounds;
    juce::Rectangle<int> playbackCard, sourceCard, levelCard, assignmentsCard;
    bool hasPlaybackSummary = false;
    float currentPeakDb = -90.0f, maximumPeakDb = -90.0f;
    bool peakClipped = false;
    juce::String appliedStatus;
    std::unique_ptr<SourcePreparationPopup> inlinePreparation;
    std::unique_ptr<EtcPopup> inlineDecay;
    std::unique_ptr<LatencyPopup> inlineLatency;
    juce::Component::SafePointer<PreparationPanel> rendererPreparation;
    std::vector<std::unique_ptr<AssignmentRow>> rows;
    juce::Viewport viewport;
    juce::Component content;
    std::unique_ptr<juce::FileChooser> chooser;
    juce::Component::SafePointer<ui::StudioModal> mimoWindow;
    juce::Component::SafePointer<juce::Component> inlineMimoEditor, inlineImpulseEditor, inlineSweepEditor;
    juce::Component::SafePointer<ui::StudioModal> correctionWindow, resultWindow, postEqWindow, importWindow, impulseImportWindow, etcWindow, voicingWindow, preparationWindow, latencyWindow;
    juce::Label title { {}, "A. Output & playback" }, description;
    juce::Label destinationLabel { {}, "Output" }, modelLabel { {}, "Response source" };
    juce::Label playbackDetail, processingLabel { {}, "Renderer" };
    juce::Label sourceHeading { {}, "C. BRIR / ORIR sources" }, sourceFeedback;
    juce::Label levelHeading { {}, "B. Level & headphone correction" };
    juce::TextButton exportInstalled { "Export installed BRIR + EQ..." };
    juce::Label assignmentsHeading { {}, "G. BRIR channel assignments" };
    juce::ToggleButton stageBypass { "Bypass BUS1 -> BUS2" };
    juce::Label speakerPlaceholder { {}, "Stereo XTC controls" };
    juce::Label listeningLabel { {}, "Listening / downmix layout" }, speakerLabel { {}, "Actual ground speakers" };
    juce::Label secondLayoutLabel { {}, "Layout 2 (optional)" }, runtimeStatus;
    juce::Label lengthLabel { {}, "Import length" };
    juce::ToggleButton autoGain { "Auto Gain" };
    juce::Label trimLabel { {}, "Manual trim" }, gainRuntimeStatus, peakStatus, headphoneEqStatus;
    juce::Slider gainTrim, bypassGain;
    juce::Label bypassGainLabel { {}, "Bypass gain offset" };
    juce::ComboBox speakerSource;
    juce::TextButton resetPeak { "Reset" };
    juce::ComboBox playbackLength;
    juce::Label headphoneRendering { {}, "Speaker Virtualization" };
    juce::Label directionHeader { {}, "Direction" }, brirHeader { {}, "BRIR file" }, leftHeader { {}, "L channel" }, rightHeader { {}, "R channel" }, clearHeader;
    juce::Label earLabel { {}, "Ear spacing" }, distanceLabel { {}, "Speaker distance" }, regularizationLabel { {}, "Inverse strength" };
    juce::Label itdPolicyLabel { {}, "Headphone ITD" };
    juce::ComboBox itdPolicy;
    juce::ComboBox destination, model, listening, speakers, secondListening;
    juce::Slider earSpacing, distance, regularization;
    juce::TextButton correctionButton { "System correction..." }, applyButton { "Apply both stages" }, legacyButton { "Activate stereo XTC" };
    juce::TextButton resultButton { "Result details..." }, postEqButton { "Post EQ..." }, importButton { "Import sweeps..." }, estimateButton { "Estimate head size" };
    juce::TextButton voicingButton { "BRIR sound: off..." };
    juce::TextButton etcButton { "ETC envelope..." };
    juce::TextButton latencyButton { "Latency..." };
    juce::TextButton omniImportButton { "Import ORIR WAV (optional)..." };
    juce::TextButton impulseImportButton { "Import BRIR / ORIR..." };
    juce::ToggleButton speakerXtc { "Speaker XTC" };
    juce::Label responseHeading, columnHeading, correctionSummary, status;
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (SpatializerComponent)
};
} // namespace xtc
