#pragma once
#include "JuceIncludes.h"
#include "Spatialization/SpatialConfiguration.h"
#include <functional>
#include <memory>
#include <optional>

namespace xtc
{
class AppStateStore;
class AudioEngine;
namespace spatial { class SpatialGraph; struct SpatialGraphDesign; struct SpatialPreparationAnalysis; struct SpatialImpulsePreview; struct RmsFirBank; }
// Owns draft state and background generation. Tab activation only reads cached
// state; creating/importing/installing graphs is explicitly scheduled here.
class SpatialSession final : public juce::Component, private juce::Timer
{
public:
    SpatialSession (AppStateStore&, AudioEngine&);
    ~SpatialSession() override;
    spatial::SpatialConfiguration& configuration() noexcept;
    // Pure selection policy: unapplied drafts must never become active on
    // restart. Exposed for regression checks without devices/plugin loading.
    static spatial::SpatialConfiguration configurationForStartup (
        const spatial::SpatialConfiguration& draft,
        const spatial::SpatialConfiguration* installed, bool active, bool unappliedPluginState = false,
        const spatial::SpatialConfiguration* outputRouting = nullptr);
    std::function<void()> onConfigurationChanged, onLegacyRequested;
    // Message-thread Project bridge for coalesced edits still held by the UI.
    std::function<bool()> hasPendingEditorChanges;
    std::function<bool(juce::String&)> flushPendingEditorChanges;
    std::function<void(juce::String)> onStatus;
    void edited(const char* origin="Renderer controls");
    void editRendererControls(const spatial::SpatialConfiguration&);
    void editedDraft();
    void editedMimoAuthoring(); // Imported metadata: mark dirty/cancel older work, without installing audio.
    void editedOutputRouting();
    void apply();
    void applySpatializer();
    // Explicit source preparation never installs audio or computes optional plots.
    void editedBrirSource();
    void stageRendererDraft(const spatial::SpatialConfiguration&);
    void prepareBrirSource(bool useUnchangedOriginal=false);
    struct BrirSourcePreparationStatus
    {
        bool required=false,ready=false,preparing=false,failed=false;
        juce::String detail;
    };
    BrirSourcePreparationStatus getBrirSourcePreparationStatus() const;
    bool validatePreparedBrirSource(const spatial::SpatialConfiguration&,juce::String& error) const;
    static bool requiresPreparedBrirSource(const spatial::SpatialConfiguration&);
    void analyseFilterLatency(const spatial::FilterLatencySettings&,const spatial::HeadphoneRoomSettings&);
    void requestPreparationAnalysis();
    std::shared_ptr<const spatial::SpatialPreparationAnalysis> getPreparationAnalysis() const;
    juce::String getPreparationAnalysisStatus() const;
    // Explicit cached installed FL -> ears preview; never redesigns the room.
    void requestFieldImpulsePreview(bool endpoint=false);
    std::shared_ptr<const spatial::SpatialImpulsePreview> getFieldImpulsePreview(bool endpoint=false) const;
    juce::String getFieldImpulsePreviewStatus(bool endpoint=false) const;
    std::function<void()> onAnalysisChanged;
    void applyOutputRouting();
    void useLegacy();
    void openPluginEditor();
    juce::StringArray pluginChannelNames(bool inputs) const;
    void showBrirReview();
    void exportInstalledHeadphone();
    void savePreset (const juce::File&);
    void openPreset (const juce::File&);
    std::uint64_t editRevision() const noexcept;
    // Applying a saved draft can change playback without changing its fields.
    std::uint64_t appliedDraftRevision() const noexcept;
    void includePendingApplyInSave();
    std::uint64_t preparedBrirRevision() const noexcept;
    juce::String editOrigin() const;
    struct PreparationStatus
    {
        bool preparing = false, loading = false, unappliedPluginState = false;
        juce::String detail;
        bool unappliedSettings = false;
        bool retryAvailable = false; // Explicit preparation outcome; independent of translated status text.
    };
    PreparationStatus getPreparationStatus() const; // Message-thread, read-only; no DSP work.
    void setProjectLoading(bool);
    bool isPluginStateCapturePending() const noexcept;
    bool captureProject(spatial::SpatialConfiguration&,std::shared_ptr<spatial::SpatialGraphDesign>&,juce::String&,bool forRollback=false);
    bool captureProjectDocument(spatial::SpatialConfiguration& playback,
        std::optional<spatial::SpatialConfiguration>& draft,std::shared_ptr<spatial::SpatialGraphDesign>&,
        bool& resumePreparation,juce::String& error);
    void restoreProjectDraft(const spatial::SpatialConfiguration&,bool resumePreparation);
    void prepareProjectGraph(const juce::File&,const spatial::SpatialConfiguration&,
                             std::function<void(bool,juce::String)>,std::shared_ptr<void> sourceAssets={},
                             std::shared_ptr<const spatial::RmsFirBank> projectPhysicalXtc={});
    std::shared_ptr<spatial::SpatialGraph> takePreparedProjectGraph();
    void cancelProjectPreparation();
    bool installProjectGraph(std::shared_ptr<spatial::SpatialGraph>,const spatial::SpatialConfiguration&,juce::String&,
                             const spatial::SpatialConfiguration* rollbackRouting=nullptr);
    void resized() override;
    void paint (juce::Graphics&) override;
private:
    struct Impl;
    std::unique_ptr<Impl> impl;
    void timerCallback() override;
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (SpatialSession)
};
} // namespace xtc
