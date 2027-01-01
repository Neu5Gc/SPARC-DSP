#include "../StudioModal.h"
#include "SpatialSession.h"
#include "ListeningDesignCache.h"
#include "Audio/Spatial/InstalledHeadphoneExport.h"
#include "SpatialBrirReviewComponent.h"
#include "Spatialization/SpatialPreparationAnalysis.h"
#include "Audio/Engine/AudioEngine.h"
#include "Audio/Spatial/SpatialGraph.h"
#include "Audio/Spatial/PreparedBrirSourceCache.h"
#include "Audio/Spatial/SpatialGraphArchive.h"
#include "Spatialization/SpatialOutputRouting.h"
#include "Xtc/Design/FilterDesignTypes.h"
#include <juce_cryptography/juce_cryptography.h>
#include "Persistence/AppStateStore.h"
#include "Persistence/UxLabProfile.h"
#include "UiTheme.h"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <exception>
#include <optional>
#include <mutex>
#include <vector>

namespace xtc
{
namespace
{
constexpr int preparationBlockSize = 8192;
constexpr size_t maximumPluginStateBytes = 16u*1024u*1024u;
double monoBudgetJsonProjection(double exact)
{
    juce::Array<juce::var> values;values.add(exact);
    const auto projected=juce::JSON::parse(juce::JSON::toString(juce::var(values),true));
    return (double)projected[0];
}
bool monoBudgetMatchesProjection(double exact,double supplied)
{
    return exact==supplied||supplied==monoBudgetJsonProjection(exact);
}
spatial::SpatialConfiguration archiveRestoreRecipe(const spatial::SpatialGraphDesign& graph,spatial::SpatialConfiguration recipe)
{
    const int version=graph.archiveVersion;
    if((version==7||version==8||version==10||version==12)&&graph.configuration.stereoXtc&&!graph.configuration.spatialBypassed
        &&graph.configuration.scene.sources==spatial::pcmScene(2,false)
        &&graph.sceneSources==spatial::stereoFrontSources(spatial::pcmScene(2,false)))
        recipe.scene.sources=graph.configuration.scene.sources;
    return recipe;
}
bool bindArchivedPhysicalXtc(spatial::SpatialGraphDesign& graph,
    const std::shared_ptr<const spatial::RmsFirBank>& active,juce::String& error)
{
    if(graph.physicalXtcHash.isEmpty())
    {
        if(graph.physicalXtc||(graph.trackedField&&graph.trackedField->physicalXtc))
        {error="Saved physical XTC has no coefficient identity.";return false;}
        return true;
    }
    if(!active||active->monoProfile||!std::isfinite(active->trim)||active->trim<=0)
    {error="Saved Renderer requires its matching physical XTC filters. Restore or prepare that XTC bank first.";return false;}
    juce::MemoryOutputStream hash;
    for(const auto path:{FilterPath::speakerLeftFromLeft,FilterPath::speakerLeftFromRight,FilterPath::speakerRightFromLeft,FilterPath::speakerRightFromRight})
    {
        const auto& taps=active->taps[(size_t)path];
        if(taps.empty()||taps.size()>(size_t)spatial::MimoConvolver::maxTapsPerPath)
        {error="The prepared physical XTC bank is incomplete.";return false;}
        for(float value:taps)
        {if(!std::isfinite(value)||!std::isfinite(value*active->trim)){error="The prepared physical XTC bank contains invalid coefficients.";return false;}hash.writeFloat(value*active->trim);}
    }
    if(juce::SHA256(hash.getData(),hash.getDataSize()).toHexString()!=graph.physicalXtcHash
        ||(graph.physicalXtc&&(graph.physicalXtc->taps!=active->taps||graph.physicalXtc->trim!=active->trim)))
    {error="Saved Renderer and prepared physical XTC coefficients differ. The current Renderer remains active.";return false;}
    // Only unpublished worker state is rebound. The installed graph and its
    // worker-owned decoder remain immutable until the Project transaction.
    if(graph.trackedField)
    {
        auto field=std::make_shared<spatial::TrackedBrirFieldDesign>(*graph.trackedField);
        field->physicalXtc=active;graph.trackedField=std::move(field);
    }
    graph.physicalXtc=active;return true;
}
class SessionJob final : public juce::ThreadPoolJob
{
public:
    explicit SessionJob (std::function<void()> work) : ThreadPoolJob ("spatial-session"), function (std::move (work)) {}
    JobStatus runJob() override { function(); return jobHasFinished; }
private:
    std::function<void()> function;
};
class SpatialPluginPanel final : public juce::Component, private juce::AudioProcessorListener
{
public:
    SpatialPluginPanel (std::shared_ptr<spatial::SpatialGraph> value, juce::AudioProcessorEditor* editor)
        : graph(std::move(value)), view(editor)
    {
        setName(juce::String::fromUTF8("업믹스 플러그인"));
        addAndMakeVisible(*view);
        setSize(view->getWidth(),view->getHeight());
        if (graph && graph->pluginHost()) observe (graph->pluginHost()->instance());
    }
    ~SpatialPluginPanel() override
    {
        if (observed != nullptr) observed->removeListener (this);
        delete modal.getComponent();
        view.reset(); // The processor/graph must outlive its editor.
    }
    void childBoundsChanged(juce::Component* c) override
    {
        if(c==view.get())setSize(c->getWidth(),c->getHeight());
    }
    void present(juce::Component& owner)
    {
        closeRequested=false;
        if(modal&&modal->isVisible()){modal->toFront(true);return;}
        const juce::Component::SafePointer<SpatialPluginPanel> safe(this);
        auto* shown=ui::StudioModal::showBorrowed(owner,getName(),*this,[safe]
        {
            if(safe){safe->closeRequested=true;safe->modal=nullptr;}
        });
        if(safe)safe->modal=shown;
        else delete shown;
    }
    void setDraftPlugin (std::shared_ptr<juce::AudioPluginInstance> value)
    {
        draftPlugin = std::move (value);
        observe (draftPlugin.get());
    }
    bool takeParameterChange() noexcept { return parameterChanged.exchange (false); }
    bool hasPendingParameterChange() const noexcept { return parameterChanged.load (std::memory_order_acquire); }
    std::shared_ptr<spatial::SpatialGraph> graph;
    std::shared_ptr<juce::AudioPluginInstance> draftPlugin;
    spatial::SpatialConfiguration draftConfiguration;
    bool closeRequested = false;
private:
    std::unique_ptr<juce::AudioProcessorEditor> view;
    juce::Component::SafePointer<ui::StudioModal> modal;
    void observe (juce::AudioProcessor* processor)
    {
        if (observed != nullptr) observed->removeListener (this);
        observed = processor;
        if (observed != nullptr) observed->addListener (this);
    }
    void audioProcessorParameterChanged (juce::AudioProcessor*, int, float) override
    { parameterChanged.store (true, std::memory_order_release); }
    void audioProcessorChanged (juce::AudioProcessor*, const ChangeDetails& details) override
    {
        if (details.nonParameterStateChanged || details.programChanged)
            parameterChanged.store (true, std::memory_order_release);
    }
    juce::AudioProcessor* observed = nullptr;
    std::atomic<bool> parameterChanged { false };
};
}

struct SpatialSession::Impl
{
    enum class Phase { designed, previewScanned, prepared, outputPrepared, saved, analysed, failed };
    struct Result
    {
        Phase phase = Phase::failed;
        std::uint64_t generation = 0, routingRevision = 0;
        // Project file readers outlive cancellation notifications, including
        // plugin creation and the second graph-preparation worker.
        std::shared_ptr<void> sourceAssets;
        spatial::SpatialGraphDesign design;
        std::shared_ptr<spatial::SpatialGraph> graph;
        std::shared_ptr<spatial::SpatialGraph> eqSourceGraph;
        std::shared_ptr<AudioEngine::SpatialGraphCalibration> eqCalibration;
        std::shared_ptr<spatial::PreparedOutputMatrices> outputMatrices;
        spatial::SpatialConfiguration outputConfiguration;
        bool outputNotify = false;
        juce::PluginDescription pluginDescription;
        juce::String error, message;
        double designTimeMs = 0.0, graphPrepareTimeMs = 0.0, pluginPrepareTimeMs = 0.0;
        bool fromArchive = false;
        bool enableSpatializer = true;
        bool sourceValidationFailed = false, reusedListeningDesign = false;
        bool observePlaybackOnly = false;
    };
    std::shared_ptr<Result> pendingInstallation;
    struct WorkState
    {
        std::atomic<std::uint64_t> generation { 1 };
        std::atomic<bool> stopping { false };
        std::atomic<int> preparationPhase{0};
        std::atomic<std::uint64_t> analysisGeneration {1};
        std::atomic<std::uint64_t> sourceGeneration {1};
        struct SourceCompletion
        {
            std::uint64_t generation=0;
            juce::String recipe,receipt,error;
            std::shared_ptr<const spatial::PreparedBrirSourceCache> source;
        };
        std::vector<SourceCompletion> sourceReady;
        struct AnalysisCompletion {std::uint64_t generation=0;std::shared_ptr<const spatial::SpatialPreparationAnalysis> data;};
        std::vector<AnalysisCompletion> analysisReady;
        std::atomic<std::uint64_t> impulseGeneration{0};
        struct ImpulseCompletion
        {std::uint64_t generation=0;std::shared_ptr<spatial::SpatialGraph> graph;std::shared_ptr<const spatial::SpatialImpulsePreview> data;};
        std::vector<ImpulseCompletion> impulseReady;
        bool ticking = false, openingEditor = false; // message-thread reentrancy guards
        std::mutex mutex;
        std::vector<std::shared_ptr<Result>> ready;
        // Only the single-threaded design pool may access this state.
        spatial::ListeningDesignCache listeningCache;
        void post (std::shared_ptr<Result> result)
        { const std::lock_guard<std::mutex> lock (mutex); ready.push_back (std::move (result)); }
    };
    SpatialSession& owner;
    AppStateStore& store;
    AudioEngine& engine;
    spatial::SpatialConfiguration state;
    double preparationStartedMs=0;
    std::uint64_t projectEditRevision=0,appliedDraftRevision=0;
    std::optional<std::uint64_t> manualDraftGeneration;
    juce::String projectEditOrigin;
    std::function<void(bool,juce::String)> projectPreparation;
    std::shared_ptr<spatial::SpatialGraph> preparedProjectGraph;
    std::shared_ptr<WorkState> work = std::make_shared<WorkState>();
    std::uint64_t listeningEpoch=0, measuredGraphGeneration=0;
    juce::ThreadPool pool { 1 }, analysisPool {1}, exportPool {1};
    std::shared_ptr<spatial::SpatialGraph> exportingGraph;
    std::optional<spatial::SpatialConfiguration> pendingAnalysis;
    std::shared_ptr<const spatial::SpatialPreparationAnalysis> analysisCache;
    juce::String analysisStatus{"Import BRIR responses to view preparation analysis."}, analysisRequestKey;
    bool analysisInFlight=false;
    std::shared_ptr<const spatial::SpatialImpulsePreview> fieldImpulseCache;
    std::weak_ptr<spatial::SpatialGraph> fieldImpulseGraph,fieldImpulseRequestedGraph;
    juce::String fieldImpulseStatus;
    std::shared_ptr<const spatial::PreparedBrirSourceCache> preparedBrirSource;
    juce::String preparedBrirRecipe,preparedBrirReceipt,brirSourceDetail;
    // FL/FR-only and full-field preparation have distinct source recipes.
    // The session keeps only a previous receipt. Cache entries account
    // for any immutable source retained to support exact IR export.
    juce::String previousRecipe,previousReceipt;
    void forgetListeningSources()
    {
        previousRecipe.clear();previousReceipt.clear();
        ++listeningEpoch;
    }
    void retainCurrentReceipt()
    {
        if(preparedBrirReceipt.isNotEmpty()&&!brirSourceFailed&&!brirSourcePreparing)
        {previousRecipe=preparedBrirRecipe;previousReceipt=preparedBrirReceipt;}
    }
    bool brirSourcePreparing=false,brirSourceFailed=false;
    std::uint64_t preparedBrirRevision=0;
    bool unpreparedSourceDraft=false;
    std::unique_ptr<juce::FileChooser> chooser;
    std::unique_ptr<SpatialPluginPanel> editor;
    juce::Component::SafePointer<ui::StudioModal> reviewWindow;
    juce::TextButton save { "Save installed..." }, open { "Open spatial preset..." }, legacy { "Bypass Renderer" }, review { "BRIR QA / export..." };
    juce::Label status;
    bool startupPending = false, busy = false, persistPending = false;
    bool acceptedStartupSource=false;
    bool autoApplyPending = false, autoRoutingApplyPending = false;
    bool projectLoading = false;
    bool preparationRetryAvailable = false;
    bool rendererDraftUnapplied = false;
    bool resumeSavedPreparation = false;
    double autoApplyAfterMs = 0.0;
    double pluginCaptureAfterMs = 0.0;
    double persistAfterMs = 0.0;
    int lastFault = 0;
    std::shared_ptr<const spatial::RmsFirBank> observedRendererXtc;
    std::uint64_t observedSceneRouting=0;
    bool observedSceneInputs=false;
    int lastOutputMatrixFault = 0;
    bool previewStateUnapplied = false;
    bool outputRoutingRestored = false;
    bool outputRoutingPreparing = false;
    bool startupRoutingAttempted = false;
    std::optional<spatial::SpatialConfiguration> appliedOutputRouting;
    std::weak_ptr<spatial::PreparedOutputMatrices> acceptedOutputMatrices;
    std::optional<spatial::SpatialConfiguration> rollbackOutputRouting;
    std::weak_ptr<spatial::SpatialGraph> routingPublicationGraph;
    bool graphOwnsRoutingPublication=false;
    spatial::SpatialConfiguration startupOutputRouting;
    bool outputRoutingDraftChanged=false;
    // Native playback uses a routing-only snapshot. Never feed that projection
    // back into the editor when a mode switch finishes.
    static void retainInputSettings(const spatial::SpatialConfiguration& draft, spatial::SpatialConfiguration& next)
    {
        if(next.rendererMode==spatial::RendererMode::legacy)return;
        next.upmixMode=draft.upmixMode;
        next.upmixBypassed=draft.upmixBypassed;
        next.pluginPath=draft.pluginPath;
        next.pluginIdentifier=draft.pluginIdentifier;
        next.pluginStateBase64=draft.pluginStateBase64;
        next.pluginInputRoutingExplicit=draft.pluginInputRoutingExplicit;
        next.pluginInputRoutes=draft.pluginInputRoutes;
        next.pluginInputChannels=draft.pluginInputChannels;
        next.pluginOutputChannels=draft.pluginOutputChannels;
        next.matrix=draft.matrix;
    }
    static void copyOutputRouting(const spatial::SpatialConfiguration& source,spatial::SpatialConfiguration& destination)
    {
        destination.explicitOutputRouting=source.explicitOutputRouting;
        destination.roleManagedOutputs=source.roleManagedOutputs;
        destination.customRoutesInitialised=source.customRoutesInitialised;destination.customOutputRoutes=source.customOutputRoutes;
        destination.spatialBypassGainDb=source.spatialBypassGainDb;
        destination.spatialToVirtual=source.spatialToVirtual;
        destination.virtualToHardware=source.virtualToHardware;
    }
    bool applyOutputMatrices(bool notify)
    {
        if(!notify && (outputRoutingPreparing || startupRoutingAttempted))return false;
        RoutingState routing;std::uint64_t revision=0;
        if(!routingSnapshot(routing,revision))return false;
        auto snapshot=notify?state:startupOutputRouting;
        spatial::initialiseOutputRouting(snapshot,routing);
        spatial::updateRoleManagedOutputs(snapshot,routing);
        const auto token=notify?work->generation.fetch_add(1)+1:work->generation.load();
        const auto shared=work;
        const int outputs=(int)routing.outputChannels.size();
        outputRoutingPreparing=true;
        if(!notify)startupRoutingAttempted=true;
        pool.addJob(new SessionJob([shared,token,revision,outputs,notify,snapshot=std::move(snapshot)]
        {
            if(stale(shared,token))return;
            auto result=std::make_shared<Result>();result->generation=token;
            result->routingRevision=revision;result->outputNotify=notify;
            result->outputConfiguration=snapshot;
            result->outputMatrices=std::make_shared<spatial::PreparedOutputMatrices>();
            try
            {
                if(result->outputMatrices->prepare(snapshot,outputs,preparationBlockSize,result->error,
                    [shared,token]{return stale(shared,token);}))
                    result->phase=Phase::outputPrepared;
            }
            catch(...){result->error="Output matrix preparation failed; previous routing remains active.";}
            shared->post(result);
        }),true);
        report(juce::String::fromUTF8("BUS1/BUS2 출력 행렬 준비 중 · ")+preparationPlaybackDetail());
        return true;
    }
    void installOutputMatrices(const std::shared_ptr<Result>& result)
    {
        const SafeOwner safe(&owner);
        outputRoutingPreparing=false;
        juce::String error;
        if(!engine.installPreparedOutputRouting(result->outputMatrices,result->routingRevision,error))
        {
            if(error.containsIgnoreCase("transition is still completing"))
            {autoRoutingApplyPending=true;autoApplyAfterMs=juce::Time::getMillisecondCounterHiRes()+150.0;}
            reportPreparationFailure("Output matrix installation failed; prior routing retained: "+error);
            return;
        }
        if(result->outputNotify)
        {busy=false;startupPending=false;graphOwnsRoutingPublication=false;rollbackOutputRouting.reset();}
        if(result->outputNotify||!outputRoutingDraftChanged)
            copyOutputRouting(result->outputConfiguration,state);
        outputRoutingRestored=true;defer();
        report(juce::String::fromUTF8("BUS1 → BUS2 → 하드웨어 행렬 전환 시작 · ")+preparationPlaybackDetail());
        if(!live(safe,this))return;
        const auto callback=owner.onConfigurationChanged;if(callback)callback();
    }

    Impl (SpatialSession& parent, AppStateStore& persistence, AudioEngine& audio)
        : owner (parent), store (persistence), engine (audio)
    {
        juce::String error;
        const auto saved = store.loadSpatialConfiguration();
        if (saved.isVoid() || saved.isUndefined()) state.upmixMode = spatial::UpmixMode::bypass;
        if (! saved.isVoid() && ! saved.isUndefined() && ! spatial::deserialise (saved, state, error))
            status.setText ("Saved spatial settings could not be restored: " + error, juce::dontSendNotification);
        acceptedStartupSource=!saved.isVoid()&&!saved.isUndefined()&&error.isEmpty()&&state.enabled;
        if(state.rendererMode==spatial::RendererMode::legacy)
        {
            state=spatial::SpatialConfiguration{};
            state.rendererMode=spatial::RendererMode::direct;
            state.field.enabled=false;
            state.rawBrirPlayback=state.projectWorkflow=state.enabled=state.roleManagedOutputs=state.fixedRmsGain=state.stereoListening=true;
            state.upmixMode=spatial::UpmixMode::routingOnly;state.upmixBypassed=false;
            if(state.matrix.empty())state.matrix={{0,"FL",1},{1,"FR",1}};
            for(auto& cell:state.matrix){cell.impulseFile.clear();cell.impulseChannel=0;}
        }
        startupPending = state.enabled || state.upmixInstalled;
        startupOutputRouting=state;
        state.rawBrirPlayback = true;
        if(store.isProjectSession())
        {
            state.projectWorkflow=true;if(state.rendererMode==spatial::RendererMode::legacy)state.destination=spatial::RenderDestination::headphones;
            state.upmixInstalled=true;startupPending=true;startupOutputRouting=state;
        }
        if (state.listeningLayout == spatial::LayoutKind::combined && !state.secondaryListeningLayout)
        {
            state.listeningLayout = spatial::LayoutKind::atmos916;
            state.secondaryListeningLayout = spatial::LayoutKind::auro131;
        }
        for (auto* button : { &save, &open, &legacy, &review }) { owner.addAndMakeVisible (*button); ui::styleSecondaryButton (*button); }
        ui::stylePrimaryButton (save);
        review.setVisible(false);
        if(store.isProjectSession()){save.setVisible(false);open.setVisible(false);legacy.setVisible(false);}
        legacy.setVisible(false); // Playback choice belongs exclusively to Renderer.
        owner.addAndMakeVisible (status); status.setColour (juce::Label::textColourId, ui::textColour());
        status.setFont (juce::FontOptions (16.0f));
        status.setTooltip ("Presets store installed FIR coefficients and plugin state. Source measurement paths are references for future regeneration.");
        save.setTooltip ("Save the installed filters and current plugin state. Unapplied draft changes are not included.");
        const juce::Component::SafePointer<SpatialSession> safe (&owner);
        save.onClick = [safe] { if (auto* self = live (safe)) self->chooseFile (true); };
        open.onClick = [safe] { if (auto* self = live (safe)) self->chooseFile (false); };
        review.setComponentID("spatial.brirReview");
        review.onClick = [safe] { if(live(safe))safe->showBrirReview(); };
        legacy.onClick = [safe] { if (live (safe)) safe->useLegacy(); };
        if (status.getText().isEmpty()) status.setText (startupPending ? "Waiting for output restoration before Renderer startup." : "Renderer is inactive. Choose and apply a listening mode.", juce::dontSendNotification);
    }
    ~Impl()
    {
        work->stopping.store (true); work->generation.fetch_add (1);
        chooser.reset();
        if(editor && editor->draftPlugin)
        {
            juce::String ignored;if(captureEditorDraft(state,ignored))persistPending=true;
        }
        editor.reset();
        if(reviewWindow!=nullptr)delete reviewWindow.getComponent();
        const auto installed = engine.getSpatialGraph();
        const bool captureLiveState = installed && installed->pluginHost();
        // Shutdown only. Tab switching never enters this path. Jobs own only
        // immutable snapshots and WorkState; cancellation bounds DSP stages.
        pool.removeAllJobs (true, -1);
        analysisPool.removeAllJobs(true,-1);
        exportPool.removeAllJobs(true,-1);
        exportingGraph.reset();
        if (persistPending || captureLiveState) persistStartup (true);
        std::vector<std::shared_ptr<Result>> retired;
        { const std::lock_guard<std::mutex> lock (work->mutex); retired.swap (work->ready); }
        // Plugin destruction may dispatch messages; never do it with the queue locked.
    }
    using SafeOwner = juce::Component::SafePointer<SpatialSession>;
    static Impl* live (const SafeOwner& safe, const Impl* expected = nullptr) noexcept
    {
        // Component weak references survive until its base destructor, whereas
        // SpatialSession explicitly destroys Impl first. Both checks are needed.
        auto* self = safe != nullptr ? safe->impl.get() : nullptr;
        return self != nullptr && (expected == nullptr || self == expected) ? self : nullptr;
    }
    bool current (std::uint64_t token) const noexcept
    { return ! work->stopping.load() && work->generation.load() == token; }
    static bool stale (const std::shared_ptr<WorkState>& state, std::uint64_t token)
    { return state->stopping.load() || state->generation.load() != token; }
    juce::String preparationPlaybackDetail() const
    {
        if(ux_lab::isReviewMode())return juce::String::fromUTF8("장치를 연결하면 재생 상태를 확인할 수 있습니다.");
        return engine.getSpatialGraph()?juce::String::fromUTF8("기존 Renderer 필터가 설치되어 있습니다. 실제 장치 재생은 별도로 확인하세요.")
            :juce::String::fromUTF8("설치된 Renderer 필터가 없습니다. 첫 Renderer 준비가 필요하며 장치 재생은 확인하지 않았습니다.");
    }
    void report (juce::String text, bool preparationFailure = true, bool retryAvailable = false)
    {
        const SafeOwner safe(&owner);
        preparationRetryAvailable = retryAvailable;
        status.setText (text, juce::dontSendNotification); status.setTooltip (text);
        const auto callback = owner.onStatus;
        if (callback) callback (text);
        if(preparationFailure&&live(safe,this)&&projectPreparation&&!busy)
        {auto completed=std::move(projectPreparation);completed(false,std::move(text));}
    }
    void reportPreparationFailure (juce::String text)
    {
        report (std::move (text), true, true);
    }
    struct SourceSelection
    {
        juce::String receipt;
        std::shared_ptr<const spatial::PreparedBrirSourceCache> cache;
    };
    SourceSelection sourceFor(const spatial::SpatialConfiguration& c) const
    {
        if(brirSourcePreparing||brirSourceFailed)return {};
        const auto recipe=spatial::brirSourceRecipe(c);
        if(preparedBrirReceipt.isNotEmpty()&&preparedBrirRecipe==recipe)
            return {preparedBrirReceipt,preparedBrirSource};
        if(previousReceipt.isNotEmpty()&&previousRecipe==recipe)return {previousReceipt,{}};
        return {};
    }
    bool sourceCurrent(const spatial::SpatialConfiguration& c) const
    {return sourceFor(c).receipt.isNotEmpty();}
    void supersedeMeasuredGraph()
    {
        // Invalidate the same token checked by the worker, plugin callbacks,
        // completed queue and AudioEngine's deferred shouldInstall predicate.
        if(!measuredGraphGeneration)return;
        // Even if another edit already invalidated the generation, follow
        // a published graph until acceptance. Do not interrupt audible fades.
        if(pendingInstallation&&pendingInstallation->generation==measuredGraphGeneration)
            pendingInstallation->observePlaybackOnly=true;
        if(!busy||work->generation.load()!=measuredGraphGeneration)return;
        ++work->generation;
        busy=false;rendererDraftUnapplied=true;
    }
    std::shared_ptr<spatial::SpatialGraph> sourceIndependentRoom(const spatial::SpatialConfiguration& c,const RoutingState& routing,juce::String* detail=nullptr) const
    {
        const auto reject=[detail](const juce::String& why)->std::shared_ptr<spatial::SpatialGraph>{if(detail)*detail=why;return {};};
        if(unpreparedSourceDraft||brirSourcePreparing||brirSourceFailed)return reject("An explicit source draft, preparation or failure is pending.");
        const auto accepted=engine.getAcceptedSpatialState();
        if(!accepted.graph||engine.getSpatialFault()!=0||accepted.graph->hasFault()
            ||accepted.graph->design().physicalXtc!=engine.getRendererXtcCoefficients())return reject("No healthy matching accepted room / physical XTC identity.");
        auto requested=c;requested.upmixInstalled=accepted.graph->design().configuration.upmixInstalled;
        // This flag records completion of control-side Custom-route migration;
        // start() sets it even for an archive with no Custom paths. Actual
        // routes, bindings and all audible settings still undergo full admission.
        requested.customRoutesInitialised=accepted.graph->design().configuration.customRoutesInitialised;
        if(!spatial::canReuseSpatialRoom(accepted.graph->design(),requested,routing))
        {
            auto prior=accepted.graph->design().configuration,next=requested;
            prior.postEq={};next.postEq={};prior.rawHeadphoneEqEnabled=next.rawHeadphoneEqEnabled=false;
            prior.enabled=next.enabled=false;prior.explicitOutputRouting=next.explicitOutputRouting=true;
            prior.roleManagedOutputs=next.roleManagedOutputs=true;
            prior.spatialToVirtual.clear();next.spatialToVirtual.clear();prior.virtualToHardware.clear();next.virtualToHardware.clear();
            const auto before=spatial::serialise(prior),after=spatial::serialise(next);
            juce::StringArray names,differences;
            for(const auto& item:before.getDynamicObject()->getProperties())names.addIfNotAlreadyThere(item.name.toString());
            for(const auto& item:after.getDynamicObject()->getProperties())names.addIfNotAlreadyThere(item.name.toString());
            for(const auto& name:names)
            {
                const juce::Identifier key(name);
                if(juce::JSON::toString(before[key])!=juce::JSON::toString(after[key]))differences.add(name);
            }
            return reject(differences.isEmpty()?"Accepted endpoint, reference or EQ admission differs."
                :"Accepted room configuration differs: "+differences.joinIntoString(", "));
        }
        return accepted.graph;
    }
    void prepareSource()
    {
        if(projectLoading)return;
        unpreparedSourceDraft=true;
        supersedeMeasuredGraph();
        ++work->analysisGeneration;pendingAnalysis.reset();analysisRequestKey.clear();analysisCache.reset();
        const auto token=work->sourceGeneration.fetch_add(1)+1;
        if(preparedBrirRecipe!=spatial::brirSourceRecipe(state))retainCurrentReceipt();
        brirSourcePreparing=true;brirSourceFailed=false;
        preparedBrirSource.reset();preparedBrirReceipt.clear();
        const auto snapshot=spatial::brirSourcePreparationRequest(state);
        const auto recipe=spatial::brirSourceRecipe(snapshot);
        preparedBrirRecipe=recipe;
        brirSourceDetail=juce::String::fromUTF8("BRIR 원본과 선택한 준비 설정을 확인 중입니다. 재생 필터는 유지됩니다.");
        const auto shared=work;
        pool.addJob(new SessionJob([shared,token,snapshot,recipe]
        {
            WorkState::SourceCompletion result;result.generation=token;result.recipe=recipe;
            const auto cancelled=[shared,token]{return shared->stopping.load()||shared->sourceGeneration.load()!=token;};
            try
            {
                if(snapshot.virtualBrirs.empty())result.error=juce::String::fromUTF8("먼저 BRIR 응답 파일을 가져오세요.");
                else
                {
                    const auto before=spatial::brirSourceReceiptKey(snapshot,cancelled,result.error);
                    if(result.error.isEmpty()&&before.isNotEmpty())
                    {
                        RoutingState offline;offline.outputChannels.resize(2);
                        const auto design=spatial::designSpatialBasis(snapshot,offline,cancelled,false,false,{},true);
                        if(!design)result.error=design.error;
                        else
                        {
                            const auto after=spatial::brirSourceReceiptKey(snapshot,cancelled,result.error);
                            if(result.error.isEmpty()&&after==before)
                            {result.source=design.preparedSource;result.receipt=after;}
                            else if(result.error.isEmpty())result.error="Source responses changed during preparation; prepare again.";
                        }
                    }
                }
            }
            catch(const std::exception& e){result.error=e.what();}
            catch(...){result.error="BRIR source preparation failed.";}
            const std::lock_guard<std::mutex> lock(shared->mutex);shared->sourceReady.push_back(std::move(result));
        }),true);
        if(owner.onConfigurationChanged)owner.onConfigurationChanged();
    }
    void tickSource()
    {
        const SafeOwner safe(&owner);
        std::vector<WorkState::SourceCompletion> ready;
        {const std::lock_guard<std::mutex> lock(work->mutex);ready.swap(work->sourceReady);}
        for(auto& result:ready)
        {
            if(result.generation!=work->sourceGeneration.load())continue;
            brirSourcePreparing=false;
            if(result.recipe!=spatial::brirSourceRecipe(state))
            {
                preparedBrirRecipe.clear();
                if(owner.onConfigurationChanged)owner.onConfigurationChanged();
                if(!live(safe,this))return;
                continue;
            }
            preparedBrirSource=std::move(result.source);preparedBrirRecipe=result.recipe;
            preparedBrirReceipt=result.receipt;brirSourceFailed=preparedBrirReceipt.isEmpty();
            if(!brirSourceFailed)
            {
                if(previousRecipe==preparedBrirRecipe){previousRecipe.clear();previousReceipt.clear();}
                ++preparedBrirRevision;
            }
            else forgetListeningSources();
            brirSourceDetail=brirSourceFailed?juce::String::fromUTF8("BRIR 준비 실패 · ")+result.error
                :juce::String::fromUTF8("BRIR 준비 완료 · ")+(state.brirPreparation.binauralMimo
                    ?juce::String::fromUTF8("양귀 저역 MIMO 보정 완료 · 공간 구성에서 적용하세요.")
                    :state.correctionMode==0
                    ?juce::String::fromUTF8("선택한 원본 준비 결과를 사용합니다. 소스 MIMO는 사용하지 않습니다.")
                    :juce::String::fromUTF8("원본 준비 → 소스 MIMO 결과를 공간 재구성에 한 번 사용합니다."));
            if(owner.onConfigurationChanged)owner.onConfigurationChanged();
            if(!live(safe,this))return;
        }
    }
    static juce::String analysisKey(const spatial::SpatialConfiguration& c)
    {
        const auto& b=c.brirPreparation;const auto& t=c.filterLatency;const auto& h=c.headphoneRoom;const auto& e=c.headphoneEtc;
        juce::String key=juce::String((int)c.destination)+"|"+juce::String((int)c.listeningLayout)+"|"+juce::String(c.secondaryListeningLayout?(int)*c.secondaryListeningLayout:-1)+"|"+juce::String(c.brirPlaybackTaps);
        for(const auto v:{(double)t.mode,(double)t.targetPrefixPolicy,t.brirPrePeakMs,t.targetPrePeakMs,t.manualBrirTrimMs,t.manualTargetTrimMs,(double)h.mode,(double)h.designPreparation,h.designWindowMs,(double)h.decayEnabled,h.relativeRegularization,h.designDelayMs,(double)h.automaticDelay,(double)h.matchReferenceLevel,(double)h.physicalReferencePlayback,(double)b.bassEnabled,(double)b.alignDirectSound,(double)b.binauralMimo,b.crossoverLowHz,b.crossoverHighHz,(double)b.bassTargetChannel,e.strength,e.protectMs,e.transitionMs,e.maximumCutDb,(double)e.limitAttenuation})key+="|"+juce::String(v,17);
        key+="|"+juce::String(c.correctionMode)+"|"+juce::String(c.correctionUpperHz,17)+"|"+juce::String(c.fdwCycles,17)+"|"+juce::String((int)c.sourceMimoSharedReference)+"|"+c.sourceMimoFile+"|"+c.sourceMimoSha256+"|"+juce::String((int)c.learnedHrtfEnabled);
        key+="|"+b.bassTargetFile+"|"+c.headphoneEtcTargetCsv+"|"+juce::String((int)h.useSpeakerGenerator)+"|"+juce::JSON::toString(persistence::serialiseGeneratorSettings(h.generator));
        for(const auto& a:c.virtualBrirs)key+="|"+juce::String(a.channelId)+"|"+a.stereoFile+"|"+a.stereoSha256+"|"+juce::String(a.leftChannel)+"|"+juce::String(a.rightChannel)+"|"+a.omniFile+"|"+juce::String(a.omniChannel);
        return key;
    }
    void requestAnalysis(spatial::SpatialConfiguration snapshot,bool force=false)
    {
        if(spatial::requiresMeasuredBrirPreparation(snapshot)&&!sourceCurrent(snapshot))
        {analysisStatus=juce::String::fromUTF8("비교 분석 전에 현재 원본·설정으로 BRIR을 준비하세요.");if(owner.onAnalysisChanged)owner.onAnalysisChanged();return;}
        if(snapshot.rendererMode==spatial::RendererMode::direct||snapshot.rendererMode==spatial::RendererMode::xtcOnly||!snapshot.rawBrirPlayback||(!snapshot.field.enabled&&snapshot.destination!=spatial::RenderDestination::headphones))
        {++work->analysisGeneration;pendingAnalysis.reset();analysisRequestKey.clear();return;}
        const auto key=analysisKey(snapshot)+juce::JSON::toString(spatial::serialisePerceptualField(snapshot.field));
        if(!force&&key==analysisRequestKey)return;
        analysisRequestKey=key;++work->analysisGeneration;pendingAnalysis=std::move(snapshot);
        analysisStatus=analysisCache?"Refreshing preparation analysis; previous snapshot remains visible. Playback is unchanged.":"Preparing response and delay analysis. Playback is unchanged.";
        if(owner.onAnalysisChanged)owner.onAnalysisChanged();
    }
    void requestFieldImpulsePreview(bool endpoint)
    {
        if(!endpoint)return; // Room-only data is already a prepared immutable cache.
        const auto graph=engine.getAcceptedSpatialState().graph;
        if(projectLoading||state.destination!=spatial::RenderDestination::headphones||!graph
            ||graph->design().configuration.destination!=spatial::RenderDestination::headphones)
        {
            ++work->impulseGeneration;fieldImpulseRequestedGraph.reset();fieldImpulseGraph.reset();fieldImpulseCache.reset();
            fieldImpulseStatus=juce::String::fromUTF8("헤드폰 공간을 적용한 뒤 FL 응답을 확인하세요.");return;
        }
        if(fieldImpulseRequestedGraph.lock()==graph)return;
        fieldImpulseRequestedGraph=graph;fieldImpulseCache.reset();
        fieldImpulseStatus=juce::String::fromUTF8("적용된 FL → 양 귀 응답을 준비하고 있습니다.");
        const auto shared=work;const auto token=++shared->impulseGeneration;const auto ears=graph->earOutputIndices();
        analysisPool.addJob([shared,token,graph,ears]
        {
            auto result=std::make_shared<spatial::SpatialImpulsePreview>();
            const auto cancel=[shared,token]{return shared->stopping.load()||shared->impulseGeneration.load()!=token;};
            try
            {
                const auto& design=graph->design();
                const auto layout=design.sceneGraph?design.sceneBasis:spatial::makeLayout(design.configuration.virtualLayout);
                const int fl=spatial::findChannel(layout,"FL");
                if(fl<0)result->error=juce::String::fromUTF8("적용된 공간에 FL 방향이 없습니다. 다른 방향으로 대체하지 않습니다.");
                else
                {
                    const auto impulse=spatial::renderInstalledHeadphoneImpulse(design,ears,fl,cancel,true,true);
                    if(!impulse)result->error=impulse.error.contains("Mono correction")
                        ?juce::String::fromUTF8("공통 성분 보정은 신호에 따라 달라져 단일 임펄스로 표시할 수 없습니다. 보정을 끄고 적용한 뒤 다시 확인하세요."):impulse.error;
                    else
                    {
                const bool tracked=design.trackedField!=nullptr||design.trackedStereo!=nullptr||design.measuredYaw!=nullptr;
                        const bool eqActive=std::any_of(design.postEqFilters.begin(),design.postEqFilters.end(),[](const auto& filters){return !filters.empty();});
                        const auto scope=(tracked?juce::String::fromUTF8("추적 공간의 정면 기준 · 회전 0° / 이동 0 m (현재 머리 자세 제외). ")
                            :juce::String::fromUTF8("적용된 정적 필터. "))
                            +(design.sceneGraph?juce::String::fromUTF8("FL 방향 → 소스 처리·가상 공간·출력 경로")
                                :juce::String::fromUTF8("BUS1 FL → BRIR·다운믹스·설치 게인"))
                            +(design.configuration.headphoneRoom.mode!=0?juce::String::fromUTF8("·가상 XTC"):juce::String())
                            +(eqActive?juce::String::fromUTF8("·헤드폰 EQ"):juce::String())
                            +juce::String::fromUTF8(" → 양 귀. 입력 배치·볼륨·공통 엔진 게인·장치/하드웨어 보정 제외. 녹음·설계 지연 유지, 처리 블록 지연 제외.")
                            +(design.sceneGraph?juce::String():juce::String::fromUTF8(" Upmix/VST3·C/D 라우팅 제외."));
                        *result=spatial::makeSpatialImpulsePreview(impulse.ears,scope,cancel);
                    }
                }
            }
            catch(const std::exception& e){result->error=juce::String::fromUTF8(e.what());}
            catch(...){result->error="FL impulse preview failed.";}
            const std::lock_guard<std::mutex> lock(shared->mutex);shared->impulseReady.push_back({token,graph,std::move(result)});
        });
    }
    void tickAnalysis()
    {
        const SafeOwner safe(&owner);
        std::vector<WorkState::ImpulseCompletion> impulses;
        {const std::lock_guard<std::mutex> lock(work->mutex);impulses.swap(work->impulseReady);}
        for(auto& result:impulses)
        {
            if(work->stopping.load()||result.generation!=work->impulseGeneration.load()
                ||result.graph!=engine.getAcceptedSpatialState().graph)continue;
            fieldImpulseGraph=result.graph;fieldImpulseCache=std::move(result.data);
            fieldImpulseStatus=fieldImpulseCache&&*fieldImpulseCache
                ?juce::String::fromUTF8("임펄스는 공통 절대 레벨 · ETC는 피크 기준")
                :juce::String::fromUTF8("FL 응답을 표시할 수 없습니다: ")+(fieldImpulseCache?fieldImpulseCache->error:juce::String());
        }
        std::vector<WorkState::AnalysisCompletion> ready;
        {const std::lock_guard<std::mutex> lock(work->mutex);ready.swap(work->analysisReady);}
        for(auto& result:ready)
        {
            analysisInFlight=false; // Every job posts completion, including cancelled generations.
            if(work->stopping.load()||result.generation!=work->analysisGeneration.load())continue;
            if(result.data&&*result.data)
            {
                analysisCache=std::move(result.data);
                analysisStatus=analysisCache->hasField?"Common field analysed before output adapters: dotted curves show Direct / Early / Late. Recording-prefix suggestions are available; physical XTC is separate.":analysisCache->hasLatencyComparison
                    ?"Modelling delay: recommended "+juce::String(analysisCache->recommendedModellingMs,2)+" ms | selected "+juce::String(analysisCache->selectedModellingMs,2)+" ms.\nTotal filter reference: "+juce::String(analysisCache->recommendedTotalReferenceMs,2)+" / "+juce::String(analysisCache->selectedTotalReferenceMs,2)+" ms (recommended / selected)."
                    :(analysisCache->report.contains("Latency/XTC comparison unavailable")?"Source responses analysed; XTC delay comparison failed. See the report below.":"Source responses analysed. Select an XTC simulation mode for a delay comparison.");
            }
            else analysisStatus=result.data?"Analysis failed; playback unchanged. "+result.data->error:"Analysis failed; playback unchanged.";
            const auto callback=owner.onAnalysisChanged;if(callback)callback();
            if(!live(safe,this))return;
        }
        if(analysisInFlight||!pendingAnalysis||busy||autoApplyPending||autoRoutingApplyPending||startupPending||projectLoading||projectPreparation)return;
        auto snapshot=std::move(*pendingAnalysis);pendingAnalysis.reset();analysisInFlight=true;
        const auto shared=work;const auto token=shared->analysisGeneration.load();
        const bool measured=spatial::requiresMeasuredBrirPreparation(snapshot);
        const auto receipt=measured?sourceFor(snapshot).receipt:juce::String{};
        if(measured&&receipt.isEmpty())
        {
            analysisInFlight=false;analysisRequestKey.clear();
            analysisStatus=juce::String::fromUTF8("비교 분석 전에 현재 원본·설정으로 BRIR을 준비하세요.");
            if(owner.onAnalysisChanged)owner.onAnalysisChanged();
            return;
        }
        analysisPool.addJob([shared,token,receipt,snapshot=std::move(snapshot)]
        {
            auto result=std::make_shared<spatial::SpatialPreparationAnalysis>();
            const auto cancelled=[shared,token]{return shared->stopping.load()||shared->analysisGeneration.load()!=token;};
            try
            {
                juce::String error;
                if(receipt.isNotEmpty()&&spatial::brirSourceReceiptKey(spatial::brirSourcePreparationRequest(snapshot),cancelled,error)!=receipt)
                    result->error=juce::String::fromUTF8("준비 후 원본이 바뀌었습니다. BRIR 준비를 다시 실행하세요. ")+error;
                else if(!cancelled())*result=spatial::analyseSpatialPreparation(snapshot,cancelled);
                else result->error="Superseded analysis.";
                if(*result&&receipt.isNotEmpty()&&spatial::brirSourceReceiptKey(spatial::brirSourcePreparationRequest(snapshot),cancelled,error)!=receipt)
                {result->channels.clear();result->error=juce::String::fromUTF8("분석 중 BRIR 원본이 바뀌었습니다. BRIR 준비 후 다시 분석하세요. ")+error;}
            }
            catch(const std::exception& e){result->error=e.what();}catch(...){result->error="Preparation analysis failed.";}
            const std::lock_guard<std::mutex> lock(shared->mutex);shared->analysisReady.push_back({token,std::move(result)});
        });
    }
    void defer()
    { persistPending = true; persistAfterMs = juce::Time::getMillisecondCounterHiRes()+350.0; }
    void changed(bool routingOnly=false,const char* origin="Renderer runtime",bool listeningChange=false)
    {
        ++work->analysisGeneration;pendingAnalysis.reset();analysisCache.reset();analysisRequestKey.clear();
        if(state.rendererMode!=spatial::RendererMode::legacy)routingOnly=false;
        resumeSavedPreparation=false;
        if(!routingOnly)rendererDraftUnapplied=true;
        auto interruptedProject=std::move(projectPreparation);preparedProjectGraph.reset();
        ++projectEditRevision;projectEditOrigin=origin;
        const auto same=[](const auto& a,const auto& b)
        {return a.size()==b.size()&&std::equal(a.begin(),a.end(),b.begin(),[](const auto& x,const auto& y)
            {return x.input==y.input&&x.output==y.output&&x.gain==y.gain
                &&x.impulseFile==y.impulseFile&&x.impulseChannel==y.impulseChannel;});};
        outputRoutingDraftChanged=state.spatialBypassGainDb!=startupOutputRouting.spatialBypassGainDb
            ||state.explicitOutputRouting!=startupOutputRouting.explicitOutputRouting
            ||!same(state.spatialToVirtual,startupOutputRouting.spatialToVirtual)||!same(state.virtualToHardware,startupOutputRouting.virtualToHardware);
        const SafeOwner safe (&owner);
        const bool preparingFullGraph = busy;
        startupPending = false; const auto token = work->generation.fetch_add (1)+1; busy = false;
        // A cheap output-route edit must not supersede a BRIR/VST rebuild that
        // is already waiting for the debounce window. The full graph wins.
        if (! routingOnly || preparingFullGraph)
        {
            autoApplyPending = true;
            autoRoutingApplyPending = false;
        }
        else if (! autoApplyPending)
            autoRoutingApplyPending = true;
        autoApplyAfterMs = juce::Time::getMillisecondCounterHiRes() + (listeningChange?0.0:150.0);
        defer(); report (juce::String::fromUTF8("최근 변경 사항 준비 중 · ")+preparationPlaybackDetail());
        if (auto* self = live (safe, this); self && self->current (token))
        {
            const auto callback = safe->onConfigurationChanged;
            if (callback) callback();
        }
        if(interruptedProject)interruptedProject(false,"Project opening cancelled because spatial settings changed.");
    }
    bool captureEditorDraft(spatial::SpatialConfiguration& destination,juce::String& error)
    {
        if(!editor || !editor->draftPlugin || editor->draftConfiguration.pluginPath!=destination.pluginPath
            || editor->draftConfiguration.pluginIdentifier!=destination.pluginIdentifier)return true;
        const auto retained=editor->draftPlugin;
        try
        {
            juce::MemoryBlock bytes;retained->getStateInformation(bytes);
            if(bytes.getSize()>maximumPluginStateBytes){error="Plugin state exceeds 16 MiB.";return false;}
            destination.pluginStateBase64=bytes.toBase64Encoding();return true;
        }
        catch(...){error="The draft plugin failed while saving its state.";return false;}
    }
    static bool capturePluginState (const std::shared_ptr<spatial::SpatialGraph>& graph,
                             spatial::SpatialConfiguration& destination, juce::String& error)
    {
        auto* host = graph ? graph->pluginHost() : nullptr;
        if (! host || ! host->instance()) return true;
        try
        {
            juce::MemoryBlock bytes;
            // The standard plugin control API is used on the message thread;
            // never hold the device callback lock while asking a plugin for state.
            host->instance()->getStateInformation (bytes);
            if (bytes.getSize() > maximumPluginStateBytes) { error = "Plugin state exceeds 16 MiB."; return false; }
            destination.pluginStateBase64 = bytes.toBase64Encoding(); return true;
        }
        catch (...) { error = "The plugin failed while saving its state."; return false; }
    }
    void persistStartup (bool captureLiveState)
    {
        const auto accepted = engine.getAcceptedSpatialState();
        const auto installed = accepted.graph;
        const auto playback=installed?installed->playbackConfiguration():spatial::SpatialConfiguration{};
        auto snapshot = SpatialSession::configurationForStartup (state,
            installed ? &playback : nullptr, accepted.spatialEnabled, previewStateUnapplied,
            accepted.matrices ? &accepted.matrices->configuration() : &startupOutputRouting);
        // Closing with an open editor must also preserve its current controls,
        // even when the draft already points to a different next plugin.
        if (captureLiveState && (!previewStateUnapplied || engine.isSpatialEnabled()) && installed && installed->pluginHost()
            && installed->design().configuration.pluginPath == snapshot.pluginPath
            && installed->design().configuration.pluginIdentifier == snapshot.pluginIdentifier)
        {
            juce::String error;
            capturePluginState (installed, snapshot, error);
        }
        store.deferSpatialConfiguration (spatial::serialise (snapshot));
        persistPending = false;
    }
    bool routingSnapshot (RoutingState& routing, std::uint64_t& revision)
    {
        if (! engine.isRoutingRestoreReady()) { reportPreparationFailure ("Wait for routing and output restoration before applying spatial filters."); return false; }
        if (std::abs (engine.getCurrentOutputSampleRate()-48000.0) > .01)
        { reportPreparationFailure (juce::String::fromUTF8("공간 렌더링에 필요한 48 kHz 출력 장치가 실행 중이지 않습니다.")); return false; }
        revision = engine.getRoutingRevision(); routing = engine.getRoutingState();
        if (revision != engine.getRoutingRevision()) { reportPreparationFailure ("Routing changed while preparing the request. Apply again."); return false; }
        return true;
    }
    static bool scanPlugin (Result& result, bool preview = false)
    {
        auto& config = result.design.configuration;
        if (! preview && ! spatial::usesUpmixPlugin(config)) return true;
       #if JUCE_PLUGINHOST_VST3
        auto path=juce::File(config.pluginPath);auto candidate=path;
        while(candidate.getParentDirectory()!=candidate)
        {
            if(candidate.hasFileExtension("vst3"))path=candidate;
            candidate=candidate.getParentDirectory();
        }
        config.pluginPath=path.getFullPathName();
        juce::VST3PluginFormat format;
        juce::OwnedArray<juce::PluginDescription> types;
        format.findAllTypesForFile (types, config.pluginPath);
        if (types.isEmpty()) { result.error = "No usable VST3 plugin was found at the selected path."; return false; }
        const juce::PluginDescription* selected = nullptr;
        for (const auto* type : types)
            if (type->createIdentifierString() == config.pluginIdentifier) selected = type;
        if (! selected && config.pluginIdentifier.isEmpty() && types.size() == 1) selected = types[0];
        if (! selected)
        { result.error = "VST3 contains multiple types or the saved type is unavailable; choose a single-type plugin or restore its saved identifier."; return false; }
        result.pluginDescription = *selected;
        config.pluginIdentifier = selected->createIdentifierString(); return true;
       #else
        result.error = "This build does not include VST3 hosting."; return false;
       #endif
    }
    enum class Request { automatic, apply, enable };
    void recordAppliedDraft()
    {
        ++appliedDraftRevision;
        ++projectEditRevision;
        projectEditOrigin="Apply Renderer draft";
    }
    void start (std::optional<juce::File> archive, Request request=Request::automatic,
                std::optional<spatial::SpatialConfiguration> projectOverride={},std::shared_ptr<void> sourceAssets={},
                std::shared_ptr<const spatial::RmsFirBank> projectPhysicalXtc={})
    {
        if(engine.getMeasurementSession().isMeasurementWorkflowBusy()){reportPreparationFailure("Finish measurement before changing spatial processing.");return;}
        RoutingState routing; std::uint64_t revision = 0;
        if (! routingSnapshot (routing, revision)) return;
        const auto originalGeneration = work->generation.load();
        const juce::Component::SafePointer<SpatialSession> lifetime (&owner);
        auto snapshot = state;
        spatial::clearRetiredNativeInputProcessing(snapshot);
        // Track explicit Apply until installation or capture of its resume intent.
        // Startup and automatic resumption already belong to the document.
        const bool manualDraft=!projectOverride && (request!=Request::automatic
            ? (rendererDraftUnapplied || archive || (request==Request::enable && !state.enabled))
            : manualDraftGeneration==originalGeneration);
        if(request==Request::enable || (archive&&!projectOverride))snapshot.enabled=true;
        if(!snapshot.enabled)snapshot.upmixInstalled=true;
        snapshot.rawBrirPlayback = true;
        if(!archive){spatial::initialiseOutputRouting(snapshot,routing);spatial::updateRoleManagedOutputs(snapshot,routing);}
        // An exact healthy accepted room already owns its source transfer. An
        // EQ-only update can reuse it even when a restored archive omits the
        // offline source cache or the original files are unavailable.
        juce::String roomReuseDetail;
        const auto independentRoom=!archive&&!projectOverride&&!previewStateUnapplied&&!editor
            ?sourceIndependentRoom(snapshot,routing,&roomReuseDetail):std::shared_ptr<spatial::SpatialGraph>{};
        if(independentRoom)
        {
            snapshot.upmixInstalled=independentRoom->design().configuration.upmixInstalled;
            snapshot.customRoutesInitialised=independentRoom->design().configuration.customRoutesInitialised;
        }
        const bool needsPreparedSource=!archive&&spatial::requiresMeasuredBrirPreparation(snapshot)&&!independentRoom;
        const auto sourceToken=work->sourceGeneration.load();
        const auto selectedSource=needsPreparedSource?sourceFor(snapshot):SourceSelection{};
        if(needsPreparedSource&&selectedSource.receipt.isEmpty())
        {
            if(startupPending&&acceptedStartupSource&&!brirSourceFailed)
            {if(!brirSourcePreparing)prepareSource();return;}
            startupPending=autoApplyPending=autoRoutingApplyPending=false;
            reportPreparationFailure(juce::String::fromUTF8("현재 원본·설정의 BRIR 준비가 필요합니다. BRIR 준비에서 원본 사용 또는 처리 설정을 확인하고 준비하세요.")
                +(roomReuseDetail.isNotEmpty()?"\nAccepted room reuse: "+roomReuseDetail:juce::String{}));
            return;
        }
        if (! archive)
        {
            const auto installed = engine.getSpatialGraph();
            if(editor && editor->draftPlugin && editor->draftConfiguration.pluginPath==snapshot.pluginPath
                && editor->draftConfiguration.pluginIdentifier==snapshot.pluginIdentifier)
            {
                juce::String error;const auto captured=captureEditorDraft(snapshot,error);
                if(!live(lifetime,this)||!current(originalGeneration))return;
                if(!captured){reportPreparationFailure(error);return;}
                state.pluginStateBase64=snapshot.pluginStateBase64;defer();
                // Keep the editor on its independent draft instance while a
                // prepared replacement is built. Later parameter edits create
                // a newer generation without interrupting installed audio.
            }
            else if (!previewStateUnapplied && installed && installed->design().configuration.pluginPath == snapshot.pluginPath
                && installed->design().configuration.pluginIdentifier == snapshot.pluginIdentifier)
            {
                juce::String error;
                const auto captured = capturePluginState (installed, snapshot, error);
                if (! live (lifetime, this) || ! current (originalGeneration)) return;
                if (! captured) { reportPreparationFailure (error); return; }
            }
            if (! live (lifetime, this) || ! current (originalGeneration)) return;
            spatial::SpatialConfiguration validated; juce::String error;
            if (! spatial::deserialise (spatial::serialise (snapshot), validated, error)) { reportPreparationFailure (error); return; }
        }
        if(!archive && !projectOverride && !previewStateUnapplied && !editor)
        {
            const auto installed=engine.getSpatialGraph();
            if(installed)
            {
                auto prior=installed->playbackConfiguration(), requested=snapshot;
                const bool bypassChanged=engine.isSpatialEnabled()!=snapshot.enabled
                    || prior.upmixBypassed!=snapshot.upmixBypassed;
                const auto accepted=engine.getAcceptedSpatialState();
                if(accepted.matrices)copyOutputRouting(accepted.matrices->configuration(),prior);
                prior.sourceMimoRecipe=requested.sourceMimoRecipe; // authoring metadata is not audible
                prior.enabled=requested.enabled=false;
                prior.upmixInstalled=requested.upmixInstalled=true;
                prior.upmixBypassed=requested.upmixBypassed=false;
                if(bypassChanged && juce::JSON::toString(spatial::serialise(prior))==juce::JSON::toString(spatial::serialise(requested)))
                {
                    juce::String reuseError;
                    if(engine.reuseSpatialGraph(installed,revision,snapshot.enabled,snapshot.upmixBypassed,reuseError))
                    {
                        const auto token=work->generation.fetch_add(1)+1;
                        retainInputSettings(state,snapshot);
                        snapshot.sourceMimoRecipe=state.sourceMimoRecipe;
                        state=std::move(snapshot);
                        state.upmixInstalled=true;
                        if(manualDraft)recordAppliedDraft();
                        rendererDraftUnapplied=false;
                        startupPending=false;busy=false;autoApplyPending=false;autoRoutingApplyPending=false;
                        outputRoutingPreparing=false;
                        defer();report("Reused installed filters and running history; bypass transition starts immediately (50 ms fade). Upmix bypass retains input-stage latency.");
                        if(live(lifetime,this)&&current(token)){const auto callback=owner.onConfigurationChanged;if(callback)callback();}
                        return;
                    }
                }
            }
        }
        // Without a reusable healthy wet stage, bypass must still work with an
        // empty matrix or missing VST. Keep its settings, but prepare direct input.
        if(!archive && snapshot.upmixBypassed)
        {
            snapshot.upmixMode=spatial::UpmixMode::bypass;
            snapshot.upmixBypassed=false;
        }
        // Plugin capture can pump messages before a graph generation exists.
        // A Post EQ rebuild can reuse the accepted measured room without
        // reading the source. It still must not commit over a newer draft.
        const bool measuredPlayback=needsPreparedSource
            ||(independentRoom&&spatial::requiresMeasuredBrirPreparation(snapshot));
        if(measuredPlayback&&sourceToken!=work->sourceGeneration.load())return;
        startupPending = false; busy = true;
        preparationStartedMs=juce::Time::getMillisecondCounterHiRes();work->preparationPhase=1;
        const auto token = work->generation.fetch_add (1)+1;
        manualDraftGeneration=manualDraft?std::optional{token}:std::nullopt;
        measuredGraphGeneration=measuredPlayback?token:0;
        outputRoutingPreparing=false; // A newer complete graph supersedes a route-only candidate.
        report (archive ? "Loading exact spatial filters..." : "Generating spatial filters; existing playback remains active...");
        if (! live (lifetime, this) || ! current (token)) return;
        const auto shared = work;
        const auto cachedRoom = archive ? std::shared_ptr<spatial::SpatialGraph>{} : engine.getSpatialGraph();
        const auto cachedPlayback=engine.getAcceptedSpatialState();
        const bool continuousEqActive=cachedRoom&&cachedPlayback.graph==cachedRoom&&cachedPlayback.spatialEnabled;
        // A Project owns its future C. A missing saved bank must not borrow
        // the unrelated C that happens to be active before its transaction.
        const auto physicalXtc=projectOverride?std::move(projectPhysicalXtc):engine.getRendererXtcCoefficients();
        const auto& sourceCache=selectedSource.cache;
        const auto& sourceReceipt=selectedSource.receipt;
        const bool allowCache=!archive&&!projectOverride&&!independentRoom&&!editor&&!previewStateUnapplied
            &&!projectLoading&&!projectPreparation&&engine.getSpatialFault()==0&&(!cachedRoom||!cachedRoom->hasFault());
        const auto epoch=listeningEpoch;
        pool.addJob (new SessionJob ([shared, cachedRoom, independentRoom, sourceCache, sourceReceipt, allowCache, epoch, continuousEqActive, physicalXtc, snapshot = std::move (snapshot), routing = std::move (routing), revision, token, archive,projectOverride,sourceAssets=std::move(sourceAssets)]
        {
            if (stale (shared, token)) return;
            auto result = std::make_shared<Result>(); result->generation = token; result->routingRevision = revision; result->fromArchive = archive.has_value();
            result->sourceAssets=sourceAssets;
            result->enableSpatializer=snapshot.enabled;
            const auto designStartMs = juce::Time::getMillisecondCounterHiRes();
            try
            {
                if(independentRoom&&(cachedRoom!=independentRoom||cachedRoom->hasFault()
                    ||cachedRoom->design().physicalXtc!=physicalXtc||!spatial::canReuseSpatialRoom(cachedRoom->design(),snapshot,routing)))
                {result->error="Accepted room changed before the EQ update. Prepare the current BRIR source before rebuilding.";shared->post(result);return;}
                if(sourceReceipt.isNotEmpty())
                {
                    juce::String error;
                    const auto key=spatial::brirSourceReceiptKey(spatial::brirSourcePreparationRequest(snapshot),[shared,token]{return stale(shared,token);},error);
                    if(error.isNotEmpty()||key.isEmpty()||key!=sourceReceipt)
                    {result->sourceValidationFailed=true;result->error=juce::String::fromUTF8("BRIR 원본이 준비 후 바뀌었거나 확인에 실패했습니다. BRIR 준비를 다시 실행하세요. ")+error;shared->post(result);return;}
                }
                spatial::ListeningDesignCache::Key key;
                bool freshDesign=false;
                if (archive)
                {
                    if (! spatial::loadSpatialGraph (*archive, result->design, result->error)) { shared->post (result); return; }
                    const auto& archived=result->design.configuration;
                    if(!result->design.sceneGraph||archived.rendererMode==spatial::RendererMode::legacy||!archived.roleManagedOutputs||!archived.fixedRmsGain)
                    {result->error="This Project uses a retired processing policy. Create a current Renderer project and import its measurement files.";shared->post(result);return;}
                    if(archived.headphoneRoom.mode==2)
                    { result->error="Obsolete multichannel room simulation. Rebuild using the current Renderer."; shared->post(result); return; }
                    if(projectOverride)
                    {
                        auto restored=archiveRestoreRecipe(result->design,*projectOverride);
                        if(!spatial::compatibleFieldArchiveConfiguration(archived,restored)
                           ||(result->design.monoProfile&&!monoBudgetMatchesProjection(
                               archived.headphoneRoom.generator.monoLatencyBudgetMs,
                               restored.headphoneRoom.generator.monoLatencyBudgetMs)))
                        {result->error="Exact field archive and Project recipe differ. Regenerate the field before saving.";shared->post(result);return;}
                        // V11 has already validated the exact primitive against its
                        // prepared identity. Project JSON retains its portable
                        // projection, which may cross an integer-sample boundary.
                        if(result->design.decoderReferenceFingerprint.isNotEmpty())
                            restored.field.directWindowMs=archived.field.directWindowMs;
                        if(result->design.monoProfile)
                            restored.headphoneRoom.generator.monoLatencyBudgetMs=archived.headphoneRoom.generator.monoLatencyBudgetMs;
                        result->design.configuration=std::move(restored);
                    }
                    if(!bindArchivedPhysicalXtc(result->design,physicalXtc,result->error))
                    {shared->post(result);return;}
                    if (result->design.archiveVersion >= 3)
                        result->enableSpatializer = result->design.configuration.enabled;
                    if (! result->design.configuration.rawBrirPlayback)
                    {
                        auto raw = result->design.configuration;
                        raw.rawBrirPlayback = true;
                        if (raw.listeningLayout == spatial::LayoutKind::combined && !raw.secondaryListeningLayout)
                        {
                            raw.listeningLayout = spatial::LayoutKind::atmos916;
                            raw.secondaryListeningLayout = spatial::LayoutKind::auro131;
                        }
                        result->design = spatial::designSpatialGraph(raw, routing, [shared, token] { return stale(shared, token); });
                        result->fromArchive = false;
                        if (! result->design) result->design.error = "Legacy preset requires its original BRIR files for raw playback: " + result->design.error;
                    }
                    // Old raw archives store two hardware-bound ear paths.
                    // Preserve their exact FIR/gain/EQ and move only the binding
                    // into the explicit final matrix; original WAVs are not read.
                    auto& d=result->design;
                    if(d&&!d.configuration.explicitOutputRouting&&!spatial::migrateRawOutputRouting(d))
                    {result->error="This legacy preset has a non-stereo output graph. Apply its BRIR settings to use explicit output routing.";shared->post(result);return;}
                }
                else if (cachedRoom && (sourceReceipt.isEmpty()||(sourceCache&&cachedRoom->design().preparedSource==sourceCache))
                    &&cachedRoom->design().physicalXtc==physicalXtc && spatial::canReuseSpatialRoom (cachedRoom->design(), snapshot, routing))
                {
                    result->design = spatial::redesignSpatialPostEq (cachedRoom->design(), snapshot, routing, [shared, token] { return stale (shared, token); });
                    if(continuousEqActive&&result->design.sceneGraph&&snapshot.enabled&&snapshot.fixedRmsGain&&!snapshot.spatialBypassed
                        &&snapshot.destination==spatial::RenderDestination::headphones)
                        result->eqSourceGraph=cachedRoom;
                }
                else
                {
                    if(allowCache)
                    {
                        key=spatial::ListeningDesignCache::keyFor(snapshot,sourceReceipt,revision,physicalXtc);
                        key.epoch=epoch;
                        result->reusedListeningDesign=shared->listeningCache.restore(key,sourceCache,result->design);
                        if(result->reusedListeningDesign)result->design.configuration.upmixInstalled=snapshot.upmixInstalled;
                    }
                    if(!result->reusedListeningDesign)
                    {
                        result->design=spatial::designSpatialGraph(snapshot,routing,[shared,token]{return stale(shared,token);},false,physicalXtc,
                            sourceCache?sourceCache:cachedRoom?cachedRoom->design().preparedSource:nullptr);
                        freshDesign=true;
                    }
                }
                if (stale (shared, token)) return;
                if(sourceCache&&result->design&&result->design.preparedSource!=sourceCache)
                {result->sourceValidationFailed=true;result->error=juce::String::fromUTF8("공간 구성과 BRIR 준비의 원본 선택이 다릅니다. BRIR 준비를 다시 확인하세요.");shared->post(result);return;}
                if(sourceReceipt.isNotEmpty()&&result->design)
                {
                    juce::String error;
                    const auto after=spatial::brirSourceReceiptKey(spatial::brirSourcePreparationRequest(snapshot),[shared,token]{return stale(shared,token);},error);
                    if(error.isNotEmpty()||after!=sourceReceipt)
                    {result->sourceValidationFailed=true;result->error=juce::String::fromUTF8("공간 구성 중 BRIR 원본이 바뀌었습니다. BRIR 준비를 다시 실행하세요. ")+error;shared->post(result);return;}
                }
                if (! result->design) { result->error = result->design.error; shared->post (result); return; }
                shared->preparationPhase=2;
                // Archive revisions are not portable across processes. Exact
                // output bindings are checked against the current engine later.
                result->design.routingRevision = revision;
                if (! scanPlugin (*result)) { shared->post (result); return; }
                if (stale (shared, token)) return;
                if(freshDesign&&allowCache)
                {
                    try{shared->listeningCache.remember(key,result->design);}
                    catch(const std::bad_alloc&){} // Retention is optional.
                }
                result->phase = Phase::designed;
                result->designTimeMs = juce::Time::getMillisecondCounterHiRes() - designStartMs;
                // Native listening modes need neither plugin creation nor the
                // live EQ calibration snapshot. Avoid a 10 Hz round trip.
                if(!key.settings.isEmpty()&&!result->eqSourceGraph&&!spatial::usesUpmixPlugin(result->design.configuration))
                    prepareRuntime(shared,result,{});
            }
            catch (const std::exception& e) { result->error = "Spatial generation failed: " + juce::String (e.what()); }
            catch (...) { result->error = "Spatial generation or plugin scanning failed."; }
            shared->post (result);
        }), true);
    }
    static void prepareRuntime(const std::shared_ptr<WorkState>& shared,const std::shared_ptr<Result>& result,
                               std::unique_ptr<spatial::MimoPluginHost> plugin)
    {
        result->phase=Phase::failed;
        if(stale(shared,result->generation))return;
        const auto prepareStartMs=juce::Time::getMillisecondCounterHiRes();
        shared->preparationPhase=3;
        try
        {
            // The completion object owns the new runtime. Retire it off audio
            // even when a newer generation wins while preparing this graph.
            result->graph=std::make_shared<spatial::SpatialGraph>();
            if(result->graph->prepare(std::move(result->design),preparationBlockSize,std::move(plugin),result->error))
            {
                result->phase=Phase::prepared;
                if(result->eqCalibration&&!AudioEngine::prepareSpatialGraphCalibration(result->eqCalibration,result->graph,
                    result->error,[shared,token=result->generation]{return !stale(shared,token);}))
                    result->phase=Phase::failed;
            }
            result->graphPrepareTimeMs=juce::Time::getMillisecondCounterHiRes()-prepareStartMs;
        }
        catch (...) { result->phase=Phase::failed;result->error="Preparing spatial playback failed."; }
    }
    void prepareGraph (std::shared_ptr<Result> result, std::unique_ptr<spatial::MimoPluginHost> plugin)
    {
        if(result->eqSourceGraph)
        {
            result->eqCalibration=engine.captureSpatialGraphCalibration(result->eqSourceGraph,result->routingRevision,result->error);
            if(!result->eqCalibration){result->phase=Phase::failed;work->post(result);return;}
        }
        auto holder = std::make_shared<std::unique_ptr<spatial::MimoPluginHost>> (std::move (plugin));
        const auto shared = work;
        pool.addJob (new SessionJob ([shared, result = std::move (result), holder]
        {
            prepareRuntime(shared,result,std::move(*holder));
            shared->post (result);
        }), true);
    }
    void scanPreview()
    {
        if(state.pluginPath.isEmpty()){report("Choose a VST3 plugin first.");return;}
        const SafeOwner safe(&owner);const auto originalGeneration=work->generation.load();auto snapshot=state;
        const auto installed=engine.getSpatialGraph();
        if(!previewStateUnapplied && installed && installed->design().configuration.pluginPath==snapshot.pluginPath
            && installed->design().configuration.pluginIdentifier==snapshot.pluginIdentifier)
        {
            juce::String error;const auto captured=capturePluginState(installed,snapshot,error);
            if(!live(safe,this)||!current(originalGeneration))return;
            if(!captured){report(error);return;}
        }
        startupPending=false;busy=false;
        const auto token=work->generation.fetch_add(1)+1;
        const auto shared=work;
        report(juce::String::fromUTF8("초안 VST3 편집기 로딩 중 · ")+preparationPlaybackDetail());
        if(!live(safe,this)||!current(token))return;
        pool.addJob(new SessionJob([shared,snapshot,token]
        {
            if(stale(shared,token))return;
            auto result=std::make_shared<Result>();result->generation=token;result->design.configuration=snapshot;
            try{if(scanPlugin(*result,true))result->phase=Phase::previewScanned;}
            catch(...){result->error="VST3 editor scan failed.";}
            shared->post(result);
        }),true);
    }
    void instantiatePreview(std::shared_ptr<Result> result)
    {
       #if JUCE_PLUGINHOST_VST3
        auto formats=std::make_shared<juce::AudioPluginFormatManager>();formats->addFormat(std::make_unique<juce::VST3PluginFormat>());
        const SafeOwner safe(&owner);
        formats->createPluginInstanceAsync(result->pluginDescription,48000.0,preparationBlockSize,
            [safe,formats,result](std::unique_ptr<juce::AudioPluginInstance> instance,const juce::String& loadError)
        {
            auto* self=live(safe);if(!self||!self->current(result->generation))return;
            if(!instance){self->report("VST3 editor load failed: "+loadError);return;}
            auto config=result->design.configuration;
            juce::MemoryBlock bytes;
            if(config.pluginStateBase64.length()>(int)(maximumPluginStateBytes*2)
                ||(config.pluginStateBase64.isNotEmpty()&&!bytes.fromBase64Encoding(config.pluginStateBase64))||bytes.getSize()>maximumPluginStateBytes)
            {self->report("Invalid saved VST3 editor state.");return;}
            const int nativeInputs=instance->getTotalNumInputChannels(),nativeOutputs=instance->getTotalNumOutputChannels();
            auto host=std::make_shared<spatial::MimoPluginHost>();
            std::shared_ptr<juce::AudioPluginInstance> retained;
            std::unique_ptr<juce::AudioProcessorEditor> view;
            try
            {
                juce::String error;
                const bool prepared=host->prepare(std::move(instance),config.pluginInputChannels,config.pluginOutputChannels,preparationBlockSize,bytes,error);
                if(!live(safe,self)||!self->current(result->generation))return;
                if(!prepared)
                {
                    self->report("VST3 editor bus setup failed: "+error+" Native counts are "+juce::String(nativeInputs)+" in / "+juce::String(nativeOutputs)+" out. Adjust Requested buses and reopen.");return;
                }
                // Aliasing ownership keeps prepared host storage alive until after the editor is destroyed.
                retained=std::shared_ptr<juce::AudioPluginInstance>(host,host->instance());
                view.reset(retained->createEditorIfNeeded());
                if(!view)view=std::make_unique<juce::GenericAudioProcessorEditor>(*retained);
            }
            catch(...){if(live(safe,self))self->report("The VST3 editor failed to open.");return;}
            if(!live(safe,self)||!self->current(result->generation))return;
            self->editor.reset();
            if(!live(safe,self)||!self->current(result->generation))return;
            auto window=std::make_unique<SpatialPluginPanel>(nullptr,view.release());
            window->setDraftPlugin (retained);window->draftConfiguration=config;
            window->setName(juce::String::fromUTF8("업믹스 플러그인 설정 · 닫으면 변경 사항 반영"));
            if(!live(safe,self)||!self->current(result->generation))return;
            self->state.pluginPath=config.pluginPath;self->state.pluginIdentifier=config.pluginIdentifier;
            self->editor=std::move(window);self->previewStateUnapplied=true;self->defer();
            self->editor->setEnabled(!self->projectLoading);
            const auto changed=safe->onConfigurationChanged;if(changed)changed();
            if(!live(safe,self)||!self->current(result->generation))return;
            const juce::Component::SafePointer<SpatialPluginPanel> shown(self->editor.get());
            if(shown&&safe)shown->present(*safe);
            if(!live(safe,self))return;
            self->report("VST3 draft editor open (prepared "+juce::String(retained->getTotalNumInputChannels())+" inputs / "
                +juce::String(retained->getTotalNumOutputChannels())+" outputs). Closing captures its settings and prepares the routed graph automatically.");
        });
       #else
        report("This build does not include VST3 hosting.");
       #endif
    }
    void instantiate (std::shared_ptr<Result> result)
    {
        if (! current (result->generation)) return;
        if (! spatial::usesUpmixPlugin(result->design.configuration)) { prepareGraph (std::move (result), {}); return; }
       #if JUCE_PLUGINHOST_VST3
        auto formats = std::make_shared<juce::AudioPluginFormatManager>();
        formats->addFormat (std::make_unique<juce::VST3PluginFormat>());
        const SafeOwner safe (&owner);
        report (juce::String::fromUTF8("새 VST3 인스턴스 준비 중 · ")+preparationPlaybackDetail());
        if (! live (safe, this) || ! current (result->generation)) return;
        formats->createPluginInstanceAsync (result->pluginDescription, 48000.0, preparationBlockSize,
            [safe, formats, result] (std::unique_ptr<juce::AudioPluginInstance> instance, const juce::String& creationError)
            {
                if (! live (safe) || ! safe->impl->current (result->generation)) return;
                if (! instance) { safe->impl->busy = false; safe->impl->reportPreparationFailure ("VST3 load failed: " + creationError); return; }
                const auto& config = result->design.configuration;
                juce::MemoryBlock bytes;
                if (config.pluginStateBase64.length() > (int) (maximumPluginStateBytes*2)
                    || (config.pluginStateBase64.isNotEmpty() && ! bytes.fromBase64Encoding (config.pluginStateBase64))
                    || bytes.getSize() > maximumPluginStateBytes)
                { safe->impl->busy = false; safe->impl->reportPreparationFailure ("Saved VST3 state is invalid or exceeds 16 MiB."); return; }
                auto host = std::make_unique<spatial::MimoPluginHost>();
                juce::String error;
                bool prepared = false;
                const auto pluginStartMs = juce::Time::getMillisecondCounterHiRes();
                try
                {
                    prepared = host->prepare (std::move (instance), config.pluginInputChannels, config.pluginOutputChannels,
                                               preparationBlockSize, bytes, error);
                }
                catch (...) { error = "VST3 failed while restoring state or configuring its buses."; }
                result->pluginPrepareTimeMs = juce::Time::getMillisecondCounterHiRes() - pluginStartMs;
                // A plugin may run a nested message loop during its own setup.
                if (! live (safe) || ! safe->impl->current (result->generation)) return;
                if (! prepared) { safe->impl->busy = false; safe->impl->reportPreparationFailure ("VST3 preparation failed: " + error); return; }
                safe->impl->prepareGraph (result, std::move (host));
            });
       #else
        busy = false; reportPreparationFailure ("This build does not include VST3 hosting.");
       #endif
    }
    void install (const std::shared_ptr<Result>& result)
    {
        if (! current (result->generation)) return;
        if(result->graph->design().physicalXtc&&result->graph->design().physicalXtc!=engine.getRendererXtcCoefficients())
        {busy=false;changed();return;}
        const SafeOwner safe (&owner);
        const auto& next = result->graph->design().configuration;
        const bool keepDraftEditor = editor && editor->draftPlugin
            && editor->draftConfiguration.pluginPath == next.pluginPath
            && editor->draftConfiguration.pluginIdentifier == next.pluginIdentifier
            && editor->draftConfiguration.pluginInputChannels == next.pluginInputChannels
            && editor->draftConfiguration.pluginOutputChannels == next.pluginOutputChannels;
        if (! keepDraftEditor) editor.reset();
        // An editor destructor may run a nested loop, including Apply, Legacy,
        // or window close. Revalidate only after all external teardown returns.
        if (! live (safe, this) || ! current (result->generation)) return;
        if (std::abs (engine.getCurrentOutputSampleRate()-48000.0) > .01
            || engine.getRoutingRevision() != result->routingRevision
            || ! result->graph->matchesOutputs (engine.getRoutingState().outputChannels))
        { busy = false; reportPreparationFailure ("Hardware outputs differ from this spatial result. The previous graph is retained; regenerate for the current outputs."); return; }
        juce::String error;
        const auto shared = work;
        const auto token = result->generation;
        const bool installed = engine.installSpatialGraph (result->graph, result->routingRevision, error,
            [shared, token] { return ! stale (shared, token); },result->eqCalibration);
        if (! live (safe, this) || ! current (result->generation)) return;
        if (! installed)
        {
            busy = false;
            if (error.containsIgnoreCase ("transition is still completing"))
            {
                autoApplyPending = true;
                autoApplyAfterMs = juce::Time::getMillisecondCounterHiRes() + 150.0;
            }
            reportPreparationFailure ("Spatial installation failed; prior filters retained: " + error);
            return;
        }
        // Accepted submission can queue a mode publication. Do not commit the
        // draft or claim success until the audio lifecycle accepts this graph.
        if(engine.getAcceptedSpatialState().graph!=result->graph)
        {
            pendingInstallation=result;work->preparationPhase=4;
            report("Filters prepared; waiting for playback installation and warmup...");
            return;
        }
        finishInstallation(result);
    }
    void recordAcceptedRouting(const std::shared_ptr<Result>& result)
    {
        rollbackOutputRouting=appliedOutputRouting?appliedOutputRouting:std::optional<spatial::SpatialConfiguration>{startupOutputRouting};
        routingPublicationGraph=result->graph;graphOwnsRoutingPublication=true;
        outputRoutingRestored=true;
    }
    void finishInstallation(const std::shared_ptr<Result>& result)
    {
        if(!current(result->generation))return;
        if(manualDraftGeneration==result->generation)recordAppliedDraft();
        manualDraftGeneration.reset();
        if(resumeSavedPreparation){++projectEditRevision;resumeSavedPreparation=false;}
        const SafeOwner safe(&owner);
        recordAcceptedRouting(result);
        auto next=result->graph->design().configuration;
        if(!result->fromArchive)retainInputSettings(state,next);
        next.sourceMimoRecipe=state.sourceMimoRecipe;
        state=std::move(next);
        state.upmixInstalled=true;
        state.enabled=result->enableSpatializer;
        if(!state.enabled)engine.disableSpatialGraph();
        previewStateUnapplied=false;
        rendererDraftUnapplied=false;
        unpreparedSourceDraft=false;
        outputRoutingPreparing=false;
        busy = false; lastFault = 0; defer();
        const auto callback = owner.onConfigurationChanged;
        if (callback) callback();
        if (! live (safe, this) || ! current (result->generation)) return;
        report ("Installed: Upmix " + juce::String(spatial::isUpmixBypassed(result->graph->design().configuration) ? "BYPASSED" : spatial::usesUpmixPlugin(state) ? "VST3 + two matrices" : "routing matrix")
                + " | Renderer " + (state.enabled ? "ACTIVE" : "BYPASSED")
                + " | latency " + juce::String (1000.0*result->graph->latencySamples()/48000.0, 2) + " ms\n"
                + (result->reusedListeningDesign?juce::String::fromUTF8("청취 필터 설계 재사용 · "):juce::String())
                + "Preparation: design " + juce::String (result->designTimeMs, 1)
                + " ms, VST3 " + juce::String (result->pluginPrepareTimeMs, 1)
                + " ms, graph " + juce::String (result->graphPrepareTimeMs, 1) + " ms\n"
                + (result->fromArchive ? "Exact FIR restored. Measurement paths are needed only for future regeneration.\n" : juce::String())
                + result->graph->design().report);
    }
    void tick()
    {
        const SafeOwner safe (&owner);
        const auto retainedWork = work;
        if (retainedWork->ticking) return;
        // The guard's storage outlives Impl even if a plugin closes this window.
        const juce::ScopedValueSetter<bool> tickingGuard (retainedWork->ticking, true);
        const auto currentXtc=engine.getRendererXtcCoefficients();
        const auto currentRouting=engine.getRoutingRevision();
        const auto installedScene=engine.getSpatialGraph();
        if(pendingInstallation)
        {
            auto candidate=pendingInstallation;
            if(candidate->observePlaybackOnly)
            {
                // A newer source draft owns state and busy. Only synchronize
                // playback and routing if the engine really accepted this graph.
                const auto accepted=engine.getAcceptedSpatialState();
                if(accepted.graph==candidate->graph)
                {
                    pendingInstallation.reset();
                    recordAcceptedRouting(candidate);
                    if(accepted.matrices)
                    {
                        acceptedOutputMatrices=accepted.matrices;
                        appliedOutputRouting=accepted.matrices->configuration();
                    }
                    defer();
                    const auto callback=owner.onConfigurationChanged;
                    if(callback)callback();
                    if(!live(safe,this))return;
                }
                else if(!engine.isSpatialModeTransitionActive()&&(installedScene!=candidate->graph
                    ||candidate->graph->hasFault()||engine.getSpatialFault()!=0))
                    pendingInstallation.reset();
            }
            else if(!current(candidate->generation))pendingInstallation.reset();
            else if(engine.getAcceptedSpatialState().graph==candidate->graph)
            {
                pendingInstallation.reset();finishInstallation(candidate);
                if(!live(safe,this))return;
            }
            else if(!engine.isSpatialModeTransitionActive()&&(installedScene!=candidate->graph
                ||candidate->graph->hasFault()||engine.getSpatialFault()!=0))
            {
                pendingInstallation.reset();busy=false;
                reportPreparationFailure("Spatial installation failed: prepared filters were not accepted by playback. Prior filters retained; retry preparation for the current outputs.");
                if(!live(safe,this))return;
            }
        }
        const bool changedXtc=currentXtc!=observedRendererXtc;
        const bool changedRouting=observedSceneInputs&&currentRouting!=observedSceneRouting;
        observedRendererXtc=currentXtc;observedSceneRouting=currentRouting;observedSceneInputs=true;
        const bool sceneInstalled = installedScene && installedScene->design().sceneGraph;
        const bool needsPhysicalBank = changedXtc && spatial::rendererUsesXtc(state)
            && (sceneInstalled ? installedScene->design().physicalXtc != currentXtc
                               : state.enabled && state.rendererMode != spatial::RendererMode::legacy && currentXtc);
        if(!projectLoading&&!projectPreparation
            &&(needsPhysicalBank || (sceneInstalled && changedRouting
                && !installedScene->matchesOutputs(engine.getRoutingState().outputChannels))))
        {changed();if(!live(safe,this))return;}
        std::vector<std::shared_ptr<Result>> results;
        { const std::lock_guard<std::mutex> lock (work->mutex); results.swap (work->ready); }
        for (const auto& result : results)
        {
            if (! current (result->generation)) continue;
            if (result->phase == Phase::designed) instantiate (result);
            else if (result->phase == Phase::previewScanned) instantiatePreview (result);
            else if (result->phase == Phase::prepared)
            {
                if(projectPreparation)
                {
                    busy=false;preparedProjectGraph=result->graph;
                    auto completed=std::move(projectPreparation);completed(true,{});
                }
                else install (result);
            }
            else if (result->phase == Phase::outputPrepared) installOutputMatrices (result);
            else if (result->phase == Phase::saved) report (result->message);
            else if (result->phase == Phase::analysed){busy=false;report(result->design.report);}
            else { busy = false; outputRoutingPreparing=false;
                if(result->sourceValidationFailed){forgetListeningSources();preparedBrirSource.reset();preparedBrirReceipt.clear();brirSourceFailed=true;brirSourceDetail=result->error;}
                const auto error=result->error.isNotEmpty()?result->error:"Spatial generation cancelled; prior filters retained.";
                if(!projectPreparation&&error.containsIgnoreCase("transition is still completing"))
                {autoApplyPending=true;autoApplyAfterMs=juce::Time::getMillisecondCounterHiRes()+150.0;}
                reportPreparationFailure(error);if(projectPreparation){auto completed=std::move(projectPreparation);completed(false,error);}
            }
            if (! live (safe, this)) return;
        }
        results.clear(); // May finally destroy a discarded plugin candidate.
        tickSource();
        if(!live(safe,this))return;
        tickAnalysis();
        if(!live(safe,this))return;
        if (! live (safe, this)) return;
        if (editor && editor->graph && editor->graph != engine.getSpatialGraph())
        {
            editor.reset();
            pluginCaptureAfterMs = 0.0;
            if (! live (safe, this)) return;
        }
        if (editor && editor->takeParameterChange())
            pluginCaptureAfterMs = juce::Time::getMillisecondCounterHiRes() + 150.0;
        if (editor && ! editor->closeRequested && pluginCaptureAfterMs > 0.0
            && juce::Time::getMillisecondCounterHiRes() >= pluginCaptureAfterMs)
        {
            pluginCaptureAfterMs = 0.0;
            const auto token = work->generation.load();
            const juce::Component::SafePointer<SpatialPluginPanel> activeEditor (editor.get());
            const bool draft = editor->draftPlugin != nullptr;
            auto snapshot = state;
            juce::String error;
            const bool captured = draft ? captureEditorDraft (snapshot, error)
                                        : capturePluginState (editor->graph, snapshot, error);
            if (! live (safe, this) || ! current (token)
                || editor.get() != activeEditor.getComponent()) return;
            if (! captured) report (error);
            else if (snapshot.pluginStateBase64 != state.pluginStateBase64)
            {
                state.pluginStateBase64 = snapshot.pluginStateBase64;
                if (draft) changed();
                else {++projectEditRevision;defer();} // This instance is already the audible VST3.
                if (! live (safe, this)) return;
            }
        }
        if (editor && editor->closeRequested)
        {
            juce::String error;
            bool applyCapturedDraft = false;
            bool closedDraft = false;
            const juce::Component::SafePointer<SpatialPluginPanel> closing (editor.get());
            const auto retained = editor->graph;
            auto snapshot = state;
            const auto token = work->generation.load();
            if ((retained && retained->design().configuration.pluginPath == snapshot.pluginPath
                && retained->design().configuration.pluginIdentifier == snapshot.pluginIdentifier)
                || (editor->draftPlugin && editor->draftConfiguration.pluginPath==snapshot.pluginPath
                    && editor->draftConfiguration.pluginIdentifier==snapshot.pluginIdentifier))
            {
                const auto captured = retained ? capturePluginState (retained, snapshot, error) : captureEditorDraft(snapshot,error);
                if (! live (safe, this)) return;
                if (current (token) && editor.get() == closing.getComponent())
                {
                    if (captured)
                    {
                        applyCapturedDraft = editor->draftPlugin != nullptr
                            && (previewStateUnapplied
                                || state.pluginStateBase64 != snapshot.pluginStateBase64);
                        if(state.pluginStateBase64!=snapshot.pluginStateBase64&&!applyCapturedDraft)++projectEditRevision;
                        state.pluginStateBase64 = snapshot.pluginStateBase64;
                        defer();
                    }
                    else report (error);
                    if (! live (safe, this)) return;
                }
            }
            // Reopening the same editor clears closeRequested. A nested Apply
            // can also replace the editor; neither newer action may be undone.
            if (current (token) && closing != nullptr && editor.get() == closing.getComponent()
                && editor->closeRequested) { editor.reset(); pluginCaptureAfterMs=0.0; closedDraft = true; }
            if (! live (safe, this)) return;
            if (applyCapturedDraft && closedDraft && current (token))
            {
                changed();
                if (! live (safe, this)) return;
            }
        }
        if (! live (safe, this)) return; // retained graph scope may have destroyed a plugin
        engine.reclaimSpatialTransition();
        if (! live (safe, this)) return;
        const int matrixFault=engine.getOutputMatrixFault();
        if(matrixFault==2 && matrixFault!=lastOutputMatrixFault)
        {
            const auto accepted=engine.getAcceptedSpatialState();
            if(accepted.matrices)appliedOutputRouting=accepted.matrices->configuration();
            else appliedOutputRouting=startupOutputRouting;
            defer();
            reportPreparationFailure("The new output matrix failed during playback; the previous route was restored.");
            if(!live(safe,this))return;
        }
        lastOutputMatrixFault=matrixFault;
        if(graphOwnsRoutingPublication&&(routingPublicationGraph.expired()||routingPublicationGraph.lock()!=engine.getSpatialGraph()))
        {
            if(rollbackOutputRouting)appliedOutputRouting=rollbackOutputRouting;
            graphOwnsRoutingPublication=false;rollbackOutputRouting.reset();defer();
        }
        const auto accepted=engine.getAcceptedSpatialState();
        if(accepted.matrices && acceptedOutputMatrices.lock()!=accepted.matrices)
        {
            acceptedOutputMatrices=accepted.matrices;
            appliedOutputRouting=accepted.matrices->configuration();
            defer();
        }
        const int fault = engine.getSpatialFault();
        const int previousFault = lastFault;
        lastFault = fault;
        if (engine.isSpatialEnabled() && fault != 0 && fault != previousFault)
            reportPreparationFailure (fault == 2 ? juce::String::fromUTF8("장치의 출력 배정이 변경되었습니다. 현재 배정으로 공간 필터를 다시 적용하세요.")
                              : juce::String::fromUTF8("공간 처리 단계가 오디오 블록을 처리하지 못해 출력을 보류했습니다."));
        if (! live (safe, this)) return;
        // A file Project owns startup once its rollback snapshot is captured.
        // Do not publish the empty/default startup route or launch a competing
        // Renderer while the archive worker is reading its exact saved graph.
        if(!projectLoading&&!outputRoutingRestored&&engine.isRoutingRestoreReady()
            &&std::abs(engine.getCurrentOutputSampleRate()-48000.0)<=.01
            &&!engine.getMeasurementSession().isMeasurementWorkflowBusy())
        {
            applyOutputMatrices(false);
        }
        if (!projectLoading && startupPending && (outputRoutingRestored || (startupRoutingAttempted && !outputRoutingPreparing))
            && ! busy && engine.isRoutingRestoreReady()
            && std::abs (engine.getCurrentOutputSampleRate()-48000.0) <= .01) start ({});
        if (! live (safe, this)) return;
        if ((autoApplyPending || autoRoutingApplyPending)
            && juce::Time::getMillisecondCounterHiRes() >= autoApplyAfterMs
            && engine.isRoutingRestoreReady()
            && ! engine.getMeasurementSession().isMeasurementWorkflowBusy())
        {
            const bool routingOnly = autoRoutingApplyPending && ! autoApplyPending;
            autoApplyPending = autoRoutingApplyPending = false;
            if (routingOnly)
                applyOutputMatrices (true);
            else start ({});
            if (! live (safe, this)) return;
        }
        if (persistPending && juce::Time::getMillisecondCounterHiRes() >= persistAfterMs)
        { persistStartup (false); }
    }
    void chooseBrirExport(std::shared_ptr<const spatial::SpatialBrirExportData> snapshot)
    {
        if(!snapshot){report("Generate measured headphone BRIRs before export.");return;}
        chooser=std::make_unique<juce::FileChooser>("Choose parent folder for a NEW processed BRIR set",juce::File());
        const SafeOwner safe(&owner);
        chooser->launchAsync(juce::FileBrowserComponent::openMode|juce::FileBrowserComponent::canSelectDirectories,
            [safe,snapshot](const juce::FileChooser& selection)
            {
                if(!live(safe))return;
                const auto parent=selection.getResult();
                juce::MessageManager::callAsync([safe]{if(auto* self=live(safe))self->chooser.reset();});
                if(parent==juce::File())return;
                const auto directory=parent.getChildFile("SPARC-BRIR-"+juce::Time::getCurrentTime().formatted("%Y%m%d-%H%M%S")+"-"+juce::Uuid().toString().substring(0,8));
                auto* self=live(safe);if(!self)return;
                const auto shared=self->work;const auto token=shared->generation.load();
                self->report("Exporting the BRIR QA snapshot; headphone EQ stays in a separate filter...");
                if(!live(safe,self))return;
                self->pool.addJob(new SessionJob([shared,token,snapshot,directory]
                {
                    auto result=std::make_shared<Result>();result->generation=token;
                    try
                    {
                        if(spatial::exportSpatialBrirSet(*snapshot,directory,result->error,[shared,token]{return stale(shared,token);}))
                        {result->phase=Phase::saved;result->message="Exported processed BRIR snapshot: "+directory.getFullPathName();}
                    }
                    catch(...){result->error="BRIR export failed; incomplete output must not be used.";}
                    shared->post(result);
                }),true);
            });
    }
    void chooseFile (bool saving)
    {
        if (chooser) return;
        chooser = std::make_unique<juce::FileChooser> (saving ? "Save installed spatial filters" : "Open spatial filters", juce::File(), "*.sgraph", true);
        const juce::Component::SafePointer<SpatialSession> safe (&owner);
        chooser->launchAsync ((saving ? juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::warnAboutOverwriting
                                     : juce::FileBrowserComponent::openMode) | juce::FileBrowserComponent::canSelectFiles,
            [safe, saving] (const juce::FileChooser& value)
            {
                if (! live (safe)) return;
                auto file = value.getResult();
                juce::MessageManager::callAsync ([safe] { if (auto* self = live (safe)) self->chooser.reset(); });
                if (file == juce::File()) return;
                if (saving) safe->savePreset (file.withFileExtension ("sgraph")); else safe->openPreset (file);
            });
    }
};

SpatialSession::SpatialSession (AppStateStore& store, AudioEngine& engine) : impl (std::make_unique<Impl> (*this, store, engine)) { startTimerHz (10); }
SpatialSession::~SpatialSession() { stopTimer(); impl.reset(); }
spatial::SpatialConfiguration& SpatialSession::configuration() noexcept { return impl->state; }
bool SpatialSession::requiresPreparedBrirSource(const spatial::SpatialConfiguration& c)
{return spatial::requiresMeasuredBrirPreparation(c);}
bool SpatialSession::validatePreparedBrirSource(const spatial::SpatialConfiguration& c,juce::String& error) const
{
    if(!requiresPreparedBrirSource(c)||impl->sourceCurrent(c))return true;
    if(impl->sourceIndependentRoom(c,impl->engine.getRoutingState()))return true;
    error=juce::String::fromUTF8("현재 원본·설정의 BRIR 준비가 필요합니다. BRIR 준비에서 원본 사용 또는 처리 설정을 확인하고 준비하세요.");
    if(impl->brirSourcePreparing)error=juce::String::fromUTF8("BRIR 준비 중입니다. 완료 후 공간 구성을 적용하세요.");
    else if(impl->brirSourceFailed)error=impl->brirSourceDetail+juce::String::fromUTF8(" BRIR 준비에서 다시 확인하세요.");
    return false;
}
SpatialSession::BrirSourcePreparationStatus SpatialSession::getBrirSourcePreparationStatus() const
{
    BrirSourcePreparationStatus result;result.required=requiresPreparedBrirSource(impl->state);
    result.ready=impl->sourceCurrent(impl->state);result.preparing=impl->brirSourcePreparing;result.failed=impl->brirSourceFailed;
    result.detail=result.preparing||result.ready||result.failed?impl->brirSourceDetail
        :juce::String::fromUTF8("현재 원본·설정의 BRIR 준비가 필요합니다. 처리 없이 원본을 사용할 때도 준비를 확인하세요.");
    return result;
}
void SpatialSession::prepareBrirSource(bool useUnchangedOriginal)
{
    if(!impl||!isEnabled()||impl->projectLoading)return;
    const Impl::SafeOwner safe(this);
    if(useUnchangedOriginal)
    {
        auto& c=impl->state;
        const auto prior=spatial::brirSourceRecipe(c);
        c.brirPreparation.binauralMimo=false;c.brirPreparation.alignDirectSound=false;c.brirPreparation.bassEnabled=false;
        c.filterLatency.mode=0;c.headphoneRoom.decayEnabled=false;c.correctionMode=0;
        // Confirming already unprocessed originals for a second listening
        // mode must not discard verification of the first. Re-read either way.
        if(prior==spatial::brirSourceRecipe(c))editedDraft();
        else editedBrirSource();
    }
    if(!Impl::live(safe)||!isEnabled()||impl->projectLoading)return;
    impl->prepareSource();
}
void SpatialSession::editedBrirSource()
{
    if(!impl||!isEnabled()||impl->projectLoading)return;
    const Impl::SafeOwner safe(this);
    impl->unpreparedSourceDraft=true;
    impl->forgetListeningSources();
    ++impl->work->sourceGeneration;impl->brirSourcePreparing=false;impl->brirSourceFailed=false;
    impl->preparedBrirSource.reset();impl->preparedBrirRecipe.clear();impl->preparedBrirReceipt.clear();
    impl->analysisCache.reset();impl->analysisRequestKey.clear();++impl->work->analysisGeneration;impl->pendingAnalysis.reset();
    editedDraft();
    if(!Impl::live(safe))return;
    if(onConfigurationChanged)onConfigurationChanged();
}
void SpatialSession::stageRendererDraft(const spatial::SpatialConfiguration& draft)
{
    if(!impl||!isEnabled()||impl->projectLoading)return;
    const bool sameRecipe=impl->preparedBrirRecipe==spatial::brirSourceRecipe(draft);
    if((!impl->rendererDraftUnapplied||sameRecipe)
        &&juce::JSON::toString(spatial::serialise(draft))==juce::JSON::toString(spatial::serialise(impl->state)))
        return;
    const Impl::SafeOwner safe(this);
    impl->state=draft;
    if(!sameRecipe)
    {
        impl->retainCurrentReceipt();
        ++impl->work->sourceGeneration;impl->brirSourcePreparing=impl->brirSourceFailed=false;
        impl->preparedBrirSource.reset();impl->preparedBrirRecipe.clear();impl->preparedBrirReceipt.clear();
    }
    editedDraft();
    if(!Impl::live(safe))return;
    if(onConfigurationChanged)onConfigurationChanged();
}
SpatialSession::PreparationStatus SpatialSession::getPreparationStatus() const
{
    jassert (juce::MessageManager::getInstance()->isThisTheMessageThread());
    auto detail=impl->status.getText().upToFirstOccurrenceOf("\n",false,false).substring(0,220);
    if(impl->busy&&impl->preparationStartedMs>0)
    {
        const int phase=impl->work->preparationPhase.load();
        detail=juce::String::fromUTF8(phase==1?"BRIR·방향 음장 준비 중":phase==2?"플러그인·출력 계획 준비 중":phase==4?"준비된 Renderer 설치 중":"재생 필터 준비 중")
            +" | "+juce::String((juce::Time::getMillisecondCounterHiRes()-impl->preparationStartedMs)/1000.,1)+juce::String::fromUTF8("초 경과 · ")+impl->preparationPlaybackDetail();
    }
    const bool settling=impl->pendingInstallation&&impl->pendingInstallation->observePlaybackOnly;
    if(settling&&!impl->busy)
        detail=juce::String::fromUTF8("재생 전환 확인 중 · 새 BRIR 설정은 적용 대기 중입니다.");
    return {impl->busy || settling || impl->outputRoutingPreparing || impl->autoApplyPending
            || impl->autoRoutingApplyPending || impl->startupPending,
            impl->projectLoading, impl->previewStateUnapplied,
            detail,impl->rendererDraftUnapplied || impl->previewStateUnapplied
                || (hasPendingEditorChanges && hasPendingEditorChanges()),
            impl->preparationRetryAvailable && !impl->busy && !settling && !impl->outputRoutingPreparing
                && !impl->autoApplyPending && !impl->autoRoutingApplyPending
                && !impl->projectLoading};
}
spatial::SpatialConfiguration SpatialSession::configurationForStartup (
    const spatial::SpatialConfiguration& draft, const spatial::SpatialConfiguration* installed, bool active, bool unappliedPluginState,
    const spatial::SpatialConfiguration* outputRouting)
{
    const bool graphInstalled=installed!=nullptr && (active || draft.upmixInstalled);
    auto result = graphInstalled ? *installed : draft;
    result.enabled=active&&installed!=nullptr;
    result.upmixInstalled=graphInstalled;
    if (graphInstalled)
    {
        Impl::retainInputSettings(draft,result);
        if (!unappliedPluginState && draft.pluginPath == result.pluginPath && draft.pluginIdentifier == result.pluginIdentifier)
            result.pluginStateBase64 = draft.pluginStateBase64;
    }
    if(outputRouting)Impl::copyOutputRouting(*outputRouting,result);
    return result;
}
void SpatialSession::edited(const char* origin) { if (impl) impl->changed(false,origin); }
void SpatialSession::editRendererControls(const spatial::SpatialConfiguration& next)
{
    if(!impl||impl->projectLoading)return;
    const auto accepted=impl->engine.getAcceptedSpatialState();
    // Quiet widget restoration may deliver a deferred control notification.
    // It is not a new edit when these exact settings are already installed.
    // Explicit response drafts/reimports and pending work must still prepare,
    // even when the file path or the requested control values are unchanged.
    if(accepted.graph&&accepted.spatialEnabled==next.enabled
        &&impl->engine.getSpatialFault()==0&&!accepted.graph->hasFault()
        &&!impl->rendererDraftUnapplied&&!impl->previewStateUnapplied
        &&!impl->busy&&!impl->startupPending&&!impl->autoApplyPending&&!impl->autoRoutingApplyPending
        &&juce::JSON::toString(spatial::serialise(next))==juce::JSON::toString(spatial::serialise(impl->state)))return;
    const auto& old=impl->state;
    const bool modeChanged=old.listening.output!=next.listening.output||old.listening.room!=next.listening.room
        ||old.rendererMode!=next.rendererMode||old.stereoListening!=next.stereoListening
        ||old.headphoneRoom.mode!=next.headphoneRoom.mode||old.speakerXtcEnabled!=next.speakerXtcEnabled;
    impl->state=next;impl->changed(false,"Renderer controls",modeChanged);
}
void SpatialSession::editedMimoAuthoring()
{if(impl&&!impl->projectLoading){++impl->projectEditRevision;impl->defer();}}
void SpatialSession::editedDraft()
{
    if(!impl||!isEnabled()||impl->projectLoading)return;
    impl->unpreparedSourceDraft=true;
    ++impl->work->analysisGeneration;impl->pendingAnalysis.reset();impl->analysisCache.reset();impl->analysisRequestKey.clear();
    impl->supersedeMeasuredGraph();
    ++impl->projectEditRevision;++impl->work->generation;
    impl->rendererDraftUnapplied=true;
    impl->busy=false;impl->startupPending=false;impl->autoApplyPending=false;impl->autoRoutingApplyPending=false;
    impl->defer();impl->report("Response draft changed. Generate & apply before saving exact playback.");
}
void SpatialSession::editedOutputRouting() { if (impl) impl->changed (true); }
void SpatialSession::apply() { if (impl) impl->start ({},Impl::Request::apply); }
void SpatialSession::analyseFilterLatency(const spatial::FilterLatencySettings& timing,const spatial::HeadphoneRoomSettings& room)
{
    if(!impl)return;
    auto snapshot=impl->state;snapshot.filterLatency=timing;snapshot.headphoneRoom=room;
    impl->requestAnalysis(std::move(snapshot),true);
}
void SpatialSession::requestPreparationAnalysis(){if(impl)impl->requestAnalysis(impl->state);}
std::shared_ptr<const spatial::SpatialPreparationAnalysis> SpatialSession::getPreparationAnalysis() const{return impl?impl->analysisCache:nullptr;}
juce::String SpatialSession::getPreparationAnalysisStatus() const{return impl?impl->analysisStatus:juce::String();}
void SpatialSession::requestFieldImpulsePreview(bool endpoint){if(impl)impl->requestFieldImpulsePreview(endpoint);}
std::shared_ptr<const spatial::SpatialImpulsePreview> SpatialSession::getFieldImpulsePreview(bool endpoint) const
{
    if(!impl||impl->projectLoading||(endpoint&&impl->state.destination!=spatial::RenderDestination::headphones))return {};
    const auto graph=impl->engine.getAcceptedSpatialState().graph;
    if(!endpoint)return graph?graph->design().roomImpulsePreview:nullptr;
    if(impl->fieldImpulseGraph.lock()!=graph)return {};
    return impl->fieldImpulseCache;
}
juce::String SpatialSession::getFieldImpulsePreviewStatus(bool endpoint) const
{
    if(!impl)return {};
    if(impl->projectLoading)return juce::String::fromUTF8("프로젝트를 불러오는 중입니다. 이전 응답은 표시하지 않습니다.");
    if(endpoint&&impl->state.destination!=spatial::RenderDestination::headphones)return juce::String::fromUTF8("헤드폰 출력에서 사용할 수 있습니다.");
    const auto accepted=impl->engine.getAcceptedSpatialState();
    if(!endpoint)
    {
        if(!accepted.graph)return juce::String::fromUTF8("가상 공간을 적용한 뒤 FL 응답을 확인하세요.");
        const auto room=accepted.graph->design().roomImpulsePreview;
        if(!room)return accepted.graph->design().configuration.spatialBypassed
            ?juce::String::fromUTF8("공간 우회에는 분리된 가상 방 응답이 없습니다.")
            :(accepted.graph->design().archiveVersion>0?juce::String::fromUTF8("이전 저장본에는 "):juce::String::fromUTF8("현재 적용 필터에는 "))
                +juce::String::fromUTF8("XTC·출력 처리 전 공간 응답이 분리되어 있지 않습니다. 공간을 다시 준비하면 표시합니다. 헤드폰 출력 예측은 별도로 선택하세요.");
        if(!*room)return room->error;
        const bool draft=impl->busy||impl->rendererDraftUnapplied||impl->unpreparedSourceDraft||impl->previewStateUnapplied;
        return (!accepted.spatialEnabled?juce::String::fromUTF8("현재 우회 중 · 저장 공간의 예측. "):juce::String())
            +(draft?juce::String::fromUTF8("이전 적용 공간 · 아직 적용하지 않은 편집 제외. "):juce::String())
            +(accepted.graph->design().archiveVersion>0?juce::String::fromUTF8("프로젝트에서 복원한 공간 미리보기 · "):juce::String::fromUTF8("현재 소스로 준비한 공간 미리보기 · "))
            +juce::String::fromUTF8("XTC·출력 처리 전 · 임펄스는 절대 레벨, ETC는 피크 기준");
    }
    if(impl->fieldImpulseGraph.lock()!=accepted.graph)
        return impl->fieldImpulseRequestedGraph.lock()==accepted.graph?impl->fieldImpulseStatus
            :juce::String::fromUTF8("현재 적용 공간의 응답을 준비하거나 다시 열어 주세요.");
    const bool draft=impl->busy||impl->rendererDraftUnapplied||impl->unpreparedSourceDraft||impl->previewStateUnapplied;
    return (!accepted.spatialEnabled?juce::String::fromUTF8("현재 우회 중 · 저장 필터의 예측. "):juce::String())
        +(draft?juce::String::fromUTF8("이전 적용 필터 · 아직 적용하지 않은 편집은 제외. "):juce::String())+impl->fieldImpulseStatus;
}
void SpatialSession::applySpatializer()
{
    if(!impl)return;
    impl->start({},Impl::Request::enable);
}
void SpatialSession::applyOutputRouting()
{
    if(!impl)return;
    impl->applyOutputMatrices(true);
}
void SpatialSession::useLegacy()
{
    if (! impl) return;
    const Impl::SafeOwner safe (this);
    auto* self = impl.get();
    const auto originalGeneration = self->work->generation.load();
    const bool disabled = self->engine.disableSpatialGraph();
    if (! Impl::live (safe, self) || ! self->current (originalGeneration)) return;
    if (! disabled) { self->report ("Finish measurement before changing spatial processing."); return; }
    self->startupPending = false;
    const auto token = self->work->generation.fetch_add (1)+1;
    self->busy = false; self->state.enabled = false;
    self->state.upmixInstalled=self->engine.getSpatialGraph()!=nullptr;
    self->defer();
    self->editor.reset();
    if (! Impl::live (safe, self) || ! self->current (token)) return;
    const auto changed = safe->onConfigurationChanged;
    if (changed) changed();
    if (! Impl::live (safe, self) || ! self->current (token)) return;
    self->report ("Renderer BYPASSED. Installed input mapping remains active; the project output path bypasses physical XTC. Response assignments are retained.");
    if (! Impl::live (safe, self) || ! self->current (token)) return;
    const auto legacyRequested = safe->onLegacyRequested;
    if (legacyRequested) legacyRequested();
}
void SpatialSession::openPluginEditor()
{
    if (! impl || impl->projectLoading) return;
    const Impl::SafeOwner safe (this);
    auto* self = impl.get();
    const auto retainedWork = self->work;
    if (retainedWork->openingEditor) return;
    const juce::ScopedValueSetter<bool> openingGuard (retainedWork->openingEditor, true);
    const auto token = retainedWork->generation.load();
    const auto graph = self->engine.getSpatialGraph();
    auto* host = graph ? graph->pluginHost() : nullptr;
    if(self->editor && self->editor->draftPlugin && self->editor->draftConfiguration.pluginPath==self->state.pluginPath
        && self->editor->draftConfiguration.pluginIdentifier==self->state.pluginIdentifier)
    {
        if(self->editor->draftConfiguration.pluginInputChannels!=self->state.pluginInputChannels
            || self->editor->draftConfiguration.pluginOutputChannels!=self->state.pluginOutputChannels)
        {
            auto snapshot=self->state;juce::String error;const auto captured=self->captureEditorDraft(snapshot,error);
            if(!Impl::live(safe,self)||!self->current(token))return;
            if(!captured){self->report(error);return;}
            self->state.pluginStateBase64=snapshot.pluginStateBase64;self->defer();self->editor.reset();
            if(Impl::live(safe,self)&&self->current(token))self->scanPreview();return;
        }
        const juce::Component::SafePointer<SpatialPluginPanel> window(self->editor.get());
        window->present(*this);return;
    }
    if (self->previewStateUnapplied || ! host || ! host->instance() || graph->design().configuration.pluginPath!=self->state.pluginPath
        || graph->design().configuration.pluginIdentifier!=self->state.pluginIdentifier
        || graph->design().configuration.pluginInputChannels!=self->state.pluginInputChannels
        || graph->design().configuration.pluginOutputChannels!=self->state.pluginOutputChannels)
    { self->scanPreview(); return; }
    if (self->editor && self->editor->graph == graph)
    {
        const juce::Component::SafePointer<SpatialPluginPanel> window (self->editor.get());
        window->present(*this);
        return;
    }
    self->editor.reset();
    if (! Impl::live (safe, self) || ! self->current (token) || self->engine.getSpatialGraph() != graph) return;
    std::unique_ptr<juce::AudioProcessorEditor> editor;
    try
    {
        editor.reset (host->instance()->createEditorIfNeeded());
        if (! editor) editor = std::make_unique<juce::GenericAudioProcessorEditor> (*host->instance());
    }
    catch (...) { if (Impl::live (safe, self)) self->report ("The VST3 editor failed to open."); return; }
    if (! Impl::live (safe, self) || ! self->current (token) || self->engine.getSpatialGraph() != graph) return;
    auto candidate = std::make_unique<SpatialPluginPanel> (graph, editor.release());
    if (! Impl::live (safe, self) || ! self->current (token) || self->engine.getSpatialGraph() != graph) return;
    self->editor = std::move (candidate);
    self->editor->setEnabled(!self->projectLoading);
    const juce::Component::SafePointer<SpatialPluginPanel> window (self->editor.get());
    window->present(*this);
}
juce::StringArray SpatialSession::pluginChannelNames(bool inputs) const
{
    if(!impl)return {};
    const auto& state=impl->state;
    if(impl->editor && impl->editor->draftPlugin && impl->editor->draftConfiguration.pluginPath==state.pluginPath
        && impl->editor->draftConfiguration.pluginIdentifier==state.pluginIdentifier)
    {
        juce::StringArray result;const auto instance=impl->editor->draftPlugin;
        for(int b=0;b<instance->getBusCount(inputs);++b)
        {
            const auto* bus=instance->getBus(inputs,b);const auto layout=bus->getCurrentLayout();
            for(int c=0;c<layout.size();++c)result.add(bus->getName()+" / "+juce::AudioChannelSet::getChannelTypeName(layout.getTypeOfChannel(c)));
        }
        return result;
    }
    const auto graph=impl->engine.getSpatialGraph();
    if(graph && graph->pluginHost() && graph->design().configuration.pluginPath==state.pluginPath
        && graph->design().configuration.pluginIdentifier==state.pluginIdentifier)
        return inputs?graph->pluginHost()->inputNames():graph->pluginHost()->outputNames();
    return {};
}
void SpatialSession::showBrirReview()
{
    if(!impl)return;
    if(impl->reviewWindow!=nullptr){impl->reviewWindow->toFront(true);return;}
    const auto graph=impl->engine.getSpatialGraph();
    const auto snapshot=graph?graph->design().brirReview:std::shared_ptr<const spatial::SpatialBrirExportData>{};
    auto* panel=new SpatialBrirReviewComponent(snapshot);
    const Impl::SafeOwner safe(this);
    panel->onExport=[safe,snapshot]{if(auto* self=Impl::live(safe))self->chooseBrirExport(snapshot);};
    impl->reviewWindow=ui::StudioModal::show(*this,juce::String::fromUTF8("BRIR 검토 및 내보내기"),
        std::unique_ptr<juce::Component>(panel));
}
void SpatialSession::exportInstalledHeadphone()
{
    if(!impl || impl->chooser || impl->exportingGraph)return;
    const auto accepted=impl->engine.getAcceptedSpatialState();
    const auto graph=accepted.graph;
    if(!graph || !graph->design().configuration.rawBrirPlayback
        || graph->design().configuration.destination!=spatial::RenderDestination::headphones
        || (graph->design().sceneGraph?graph->design().outputs:graph->design().binaural).empty())
    {impl->report("No installed Headphone BRIR filters. Enable and apply the Headphone Renderer before export.",false);return;}
    // Retain the immutable installed generation at invocation, even if playback
    // changes while the chooser is open. No draft rebuilding or live reset.
    if(graph->design().measuredYaw)
    {impl->report(juce::String::fromUTF8("각도별 실측 추적 중에는 고정 필터를 내보낼 수 없습니다. 한 자세의 WAV를 연결하고 적용하세요."),false);return;}
    if(graph->design().trackedField||graph->design().trackedStereo)
    {impl->report("Export needs a static installed Renderer. Disable head tracking and apply first; neutral filters cannot stand in for the live pose.",false);return;}
    const bool bypassed=!accepted.spatialEnabled;
    const Impl::SafeOwner safe(this);
    impl->chooser=std::make_unique<juce::FileChooser>("Choose parent folder for installed BRIR + Headphone EQ",juce::File());
    impl->chooser->launchAsync(juce::FileBrowserComponent::openMode|juce::FileBrowserComponent::canSelectDirectories,
        [safe,graph,bypassed](const juce::FileChooser& selection)
        {
            auto* self=Impl::live(safe);if(!self)return;
            const auto parent=selection.getResult();
            juce::MessageManager::callAsync([safe]{if(auto* active=Impl::live(safe))active->chooser.reset();});
            if(parent==juce::File())return;
            const auto directory=parent.getChildFile("SPARC-installed-headphone-"+juce::Time::getCurrentTime().formatted("%Y%m%d-%H%M%S")+"-"+juce::Uuid().toString().substring(0,8));
            self->exportingGraph=graph;
            const auto shared=self->work;
            self->exportPool.addJob(new SessionJob([safe,shared,graph,bypassed,directory]
            {
                juce::String error;
                const bool ok=spatial::exportInstalledHeadphoneFilters(graph->design(),graph->earOutputIndices(),bypassed,directory,error,
                    [shared]{return shared->stopping.load();});
                juce::MessageManager::callAsync([safe,shared,graph,directory,ok,error]
                {
                    if(shared->stopping.load())return;
                    if(auto* active=Impl::live(safe))
                    {
                        active->exportingGraph.reset();
                        // Completion is independent of design generations and never installs audio.
                        active->report(ok?"Exported installed BRIR + Headphone EQ: "+directory.getFullPathName():"Installed headphone export failed: "+error,false);
                    }
                });
            }),true);
            self->report("Exporting installed BRIR + Headphone EQ snapshot; playback continues unchanged...",false);
        });
}

void SpatialSession::savePreset (const juce::File& file)
{
    if (! impl) return;
    const auto accepted = impl->engine.getAcceptedSpatialState();
    const auto graph = accepted.graph;
    if (! graph) { impl->report ("Generate and apply spatial filters before saving an exact preset."); return; }
    auto config = graph->playbackConfiguration(); juce::String error;
    if(accepted.matrices)Impl::copyOutputRouting(accepted.matrices->configuration(),config);
    config.enabled=accepted.spatialEnabled;
    config.upmixInstalled=true;
    const auto outputFilters=accepted.matrices?accepted.matrices->filters():graph->design().outputFilters;
    const Impl::SafeOwner safe (this);
    auto* self = impl.get();
    const auto shared = self->work; const auto token = shared->generation.load();
    const auto captured = Impl::capturePluginState (graph, config, error);
    if (! Impl::live (safe, self) || ! self->current (token)) return;
    if (! captured) { impl->report (error); return; }
    impl->report ("Saving installed spatial filters and plugin state...");
    if (! Impl::live (safe, self) || ! self->current (token)) return;
    impl->pool.addJob (new SessionJob ([shared, token, graph, outputFilters, config = std::move (config), file]
    {
        auto result = std::make_shared<Impl::Result>(); result->generation = token;
        try
        {
            auto exact = graph->design();
            if(config.explicitOutputRouting&&!exact.configuration.explicitOutputRouting&&!spatial::migrateRawOutputRouting(exact))
            {result->error="Apply the legacy Renderer before saving it with explicit output routing.";shared->post(result);return;}
            exact.configuration = config;
            exact.outputFilters = outputFilters;
            if (spatial::saveSpatialGraph (file, exact, result->error))
            { result->phase = Impl::Phase::saved; result->message = "Saved installed spatial filters: " + file.getFullPathName(); }
        }
        catch (...) { result->error = "Saving the spatial preset failed."; }
        shared->post (result);
    }), true);
}
void SpatialSession::openPreset (const juce::File& file) { if (impl) impl->start (file,Impl::Request::apply); }
void SpatialSession::includePendingApplyInSave()
{
    if(!impl||impl->manualDraftGeneration!=impl->work->generation.load())return;
    // The archive now explicitly requests resuming this exact installation.
    // Count its intent before captureSave so a failed write retains the edit.
    // Completion, like automatic resume on reopen, is no longer a second edit.
    impl->manualDraftGeneration.reset();
    impl->recordAppliedDraft();
}
std::uint64_t SpatialSession::appliedDraftRevision() const noexcept{return impl?impl->appliedDraftRevision:0;}
std::uint64_t SpatialSession::editRevision() const noexcept{return impl?impl->projectEditRevision:0;}
std::uint64_t SpatialSession::preparedBrirRevision() const noexcept{return impl?impl->preparedBrirRevision:0;}
juce::String SpatialSession::editOrigin() const{return impl?impl->projectEditOrigin:juce::String{};}
void SpatialSession::setProjectLoading(bool loading)
{
    if(!impl)return;
    impl->projectLoading=loading;
    if(loading)
    {
        impl->supersedeMeasuredGraph();
        if(impl->pendingInstallation&&impl->pendingInstallation->observePlaybackOnly)impl->pendingInstallation.reset();
        impl->forgetListeningSources();
        ++impl->work->sourceGeneration;impl->brirSourcePreparing=false;
        impl->preparedBrirSource.reset();impl->preparedBrirRecipe.clear();impl->preparedBrirReceipt.clear();impl->brirSourceFailed=false;
        ++impl->work->analysisGeneration;impl->pendingAnalysis.reset();impl->analysisCache.reset();impl->analysisRequestKey.clear();
    }
    // Plugin editors are independent windows, outside the locked page tree.
    if(impl->editor)impl->editor->setEnabled(!loading);
}
bool SpatialSession::isPluginStateCapturePending() const noexcept
{
    return impl&&impl->editor&&(impl->editor->hasPendingParameterChange()
        ||impl->pluginCaptureAfterMs>0.0||impl->editor->closeRequested);
}
bool SpatialSession::captureProject(spatial::SpatialConfiguration& config,
                                    std::shared_ptr<spatial::SpatialGraphDesign>& exact,juce::String& error,bool forRollback)
{
    if(!impl)return false;
    if(!forRollback&&flushPendingEditorChanges&&!flushPendingEditorChanges(error))return false;
    if(isPluginStateCapturePending()||impl->work->openingEditor)
    {error="Wait for the latest VST3 editor change to be captured before saving.";return false;}
    if(impl->busy||impl->autoApplyPending||impl->autoRoutingApplyPending||impl->outputRoutingPreparing)
    {error="Wait for the latest spatial change to finish before saving.";return false;}
    const auto accepted=impl->engine.getAcceptedSpatialState();
    if(!forRollback&&!accepted.graph&&impl->state.projectWorkflow&&impl->state.enabled)
    {
        // Only a live job can justify queuing Project capture. A failed initial
        // layout used to leave Open/New retrying forever with every page locked.
        if(impl->startupPending)
            error="Wait for the initial project routing to finish preparing.";
        else
            error="Renderer preparation failed: "+impl->status.getText()
                +" Set up the output layout and apply a valid Renderer before saving, or open a saved Project.";
        return false;
    }
    if(impl->engine.isSpatialModeTransitionActive() || accepted.graph!=impl->engine.getSpatialGraph())
    {error="Wait for the spatial filter transition to finish before saving.";return false;}
    config=impl->state;
    // Open/New may discard an unapplied draft, including an empty startup.
    // Keep that draft for rollback independently of the accepted audio graph.
    if(forRollback)return true;
    if(accepted.graph)
    {
        config=accepted.graph->playbackConfiguration();config.enabled=impl->state.enabled;config.sourceMimoRecipe=impl->state.sourceMimoRecipe;
        if(accepted.matrices)Impl::copyOutputRouting(accepted.matrices->configuration(),config);
        auto requested=config;requested.pluginStateBase64=impl->state.pluginStateBase64;
        Impl::retainInputSettings(impl->state,requested);
        if(juce::JSON::toString(spatial::serialise(requested))!=juce::JSON::toString(spatial::serialise(impl->state))
           ||(accepted.graph->design().monoProfile&&requested.headphoneRoom.generator.monoLatencyBudgetMs
                !=impl->state.headphoneRoom.generator.monoLatencyBudgetMs))
        {error="Renderer settings differ from the installed filters. Finish the pending change or resolve the preparation/installation error in Spatial Renderer, then save the Project.";return false;}
        if(!Impl::capturePluginState(accepted.graph,config,error))return false;
        exact=std::make_shared<spatial::SpatialGraphDesign>(accepted.graph->design());
        exact->configuration=config;
        if(accepted.matrices)exact->outputFilters=accepted.matrices->filters();
    }
    return true;
}
bool SpatialSession::captureProjectDocument(spatial::SpatialConfiguration& playback,
    std::optional<spatial::SpatialConfiguration>& draft,std::shared_ptr<spatial::SpatialGraphDesign>& exact,
    bool& resumePreparation,juce::String& error)
{
    if(!impl)return false;
    if(flushPendingEditorChanges&&!flushPendingEditorChanges(error))return false;
    if(isPluginStateCapturePending()||impl->work->openingEditor)
    {error="Wait for the latest VST3 editor change to be captured before saving.";return false;}
    const auto accepted=impl->engine.getAcceptedSpatialState();
    auto authoring=impl->state;
    playback=accepted.graph?accepted.graph->playbackConfiguration():authoring;
    playback.enabled=accepted.graph&&accepted.spatialEnabled;
    if(accepted.matrices)Impl::copyOutputRouting(accepted.matrices->configuration(),playback);
    if(accepted.graph)
    {
        if(!Impl::capturePluginState(accepted.graph,playback,error))return false;
        if(!impl->previewStateUnapplied&&authoring.pluginPath==playback.pluginPath
            &&authoring.pluginIdentifier==playback.pluginIdentifier)
            authoring.pluginStateBase64=playback.pluginStateBase64;
        exact=std::make_shared<spatial::SpatialGraphDesign>(accepted.graph->design());
        exact->configuration=playback;
        if(accepted.matrices)exact->outputFilters=accepted.matrices->filters();
    }
    else exact.reset();
    resumePreparation=impl->busy||impl->startupPending||impl->autoApplyPending
        ||impl->autoRoutingApplyPending||impl->outputRoutingPreparing;
    draft.reset();
    const bool rawMonoBudgetDiff=accepted.graph&&accepted.graph->design().monoProfile
        &&authoring.headphoneRoom.generator.monoLatencyBudgetMs!=playback.headphoneRoom.generator.monoLatencyBudgetMs;
    const bool needsDraft=resumePreparation||rawMonoBudgetDiff||juce::JSON::toString(spatial::serialise(authoring))
        !=juce::JSON::toString(spatial::serialise(playback));
    if(needsDraft&&!authoring.spatialBypassed&&authoring.headphoneRoom.mode!=0
        &&authoring.headphoneRoom.generator.monoCorrection!=generation::MonoCorrectionMode::off
        &&authoring.headphoneRoom.generator.monoLatencyBudgetMs
            !=monoBudgetJsonProjection(authoring.headphoneRoom.generator.monoLatencyBudgetMs))
    {
        error="The pending Mono latency value cannot be saved exactly. Apply the Renderer or choose a latency preset before saving the Project.";
        return false;
    }
    if(needsDraft)draft=std::move(authoring);
    return true;
}
void SpatialSession::restoreProjectDraft(const spatial::SpatialConfiguration& draft,bool resumePreparation)
{
    if(!impl)return;
    ++impl->work->generation;impl->state=draft;
    impl->startupPending=impl->busy=impl->autoRoutingApplyPending=false;
    impl->rendererDraftUnapplied=true;
    impl->resumeSavedPreparation=resumePreparation;
    impl->autoApplyPending=resumePreparation;
    impl->autoApplyAfterMs=juce::Time::getMillisecondCounterHiRes()+150.;
    const Impl::SafeOwner safe(this);
    if(onConfigurationChanged)onConfigurationChanged();
    if(!Impl::live(safe))return;
    impl->report(resumePreparation
        ?"Saved unfinished Renderer preparation is resuming; last saved filters remain active until replacement."
        :"Saved Renderer draft restored; last saved filters remain active. Apply the draft when ready.");
}
void SpatialSession::prepareProjectGraph(const juce::File& file,const spatial::SpatialConfiguration& config,
                                         std::function<void(bool,juce::String)> completed,std::shared_ptr<void> sourceAssets,
                                         std::shared_ptr<const spatial::RmsFirBank> projectPhysicalXtc)
{
    if(!impl)return;
    impl->autoApplyPending=false;impl->autoRoutingApplyPending=false;impl->startupPending=false;
    impl->preparedProjectGraph.reset();impl->projectPreparation=std::move(completed);
    if(file==juce::File())
    {
        // Fresh projects have no exact graph; prepare their bypassed routing
        // using the same worker without publishing a draft to the running UI.
        const auto prior=impl->state;impl->state=config;impl->start({},Impl::Request::automatic,config,std::move(sourceAssets),std::move(projectPhysicalXtc));impl->state=prior;
    }
    else impl->start(file,Impl::Request::automatic,config,std::move(sourceAssets),std::move(projectPhysicalXtc));
    if(!impl->busy&&impl->projectPreparation)
    {auto callback=std::move(impl->projectPreparation);callback(false,"Spatial graph preparation could not start.");}
}
std::shared_ptr<spatial::SpatialGraph> SpatialSession::takePreparedProjectGraph()
{return impl?std::exchange(impl->preparedProjectGraph,{}):nullptr;}
void SpatialSession::cancelProjectPreparation()
{
    // Cancelling a queued save/open must not cancel an unrelated live edit
    // which that operation was waiting to capture.
    if(!impl||(!impl->projectPreparation&&!impl->preparedProjectGraph))return;
    ++impl->work->generation;impl->busy=false;impl->preparedProjectGraph.reset();
    auto completed=std::move(impl->projectPreparation);if(completed)completed(false,"Project opening cancelled.");
}
bool SpatialSession::installProjectGraph(std::shared_ptr<spatial::SpatialGraph> graph,
                                         const spatial::SpatialConfiguration& config,juce::String& error,
                                         const spatial::SpatialConfiguration* rollbackRouting)
{
    if(!impl||(!graph&&impl->engine.getSpatialGraph())){error="Project has no prepared spatial graph.";return false;}
    if(graph&&graph->design().physicalXtc&&graph->design().physicalXtc!=impl->engine.getRendererXtcCoefficients())
    {error="Project physical XTC changed before Renderer installation.";return false;}
    const auto revision=impl->engine.getRoutingRevision();
    if(impl->engine.getSpatialGraph()!=graph&&!impl->engine.installSpatialGraph(graph,revision,error))return false;
    // A Project owns its plugin state. An editor attached to the previous
    // runtime/draft must not survive and send old parameter state into it.
    const Impl::SafeOwner safe(this);auto* self=impl.get();const auto token=self->work->generation.load();
    if(self->editor&&(self->editor->graph!=graph||self->editor->draftPlugin))self->editor.reset();
    if(!Impl::live(safe,self)||!self->current(token))
    {error="Project changed while closing the previous plugin editor.";return false;}
    impl->previewStateUnapplied=false;impl->pluginCaptureAfterMs=0;
    impl->resumeSavedPreparation=false;
    auto restored=graph?archiveRestoreRecipe(graph->design(),config):config;
    if(graph&&graph->design().decoderReferenceFingerprint.isNotEmpty()
        &&spatial::compatibleFieldArchiveConfiguration(graph->playbackConfiguration(),config))
        restored.field.directWindowMs=graph->playbackConfiguration().field.directWindowMs;
    if(graph&&graph->design().monoProfile
        &&spatial::compatibleFieldArchiveConfiguration(graph->playbackConfiguration(),restored)
        &&monoBudgetMatchesProjection(graph->playbackConfiguration().headphoneRoom.generator.monoLatencyBudgetMs,
                                      config.headphoneRoom.generator.monoLatencyBudgetMs))
        restored.headphoneRoom.generator.monoLatencyBudgetMs=graph->playbackConfiguration().headphoneRoom.generator.monoLatencyBudgetMs;
    impl->state=restored;impl->startupOutputRouting=restored;impl->appliedOutputRouting=restored;
    // Ordinary restore is exact. A failed Project load may instead restore a
    // previous unapplied draft alongside its different accepted audio graph.
    auto installed=graph?graph->playbackConfiguration():config;
    installed.enabled=config.enabled;installed.sourceMimoRecipe=config.sourceMimoRecipe;
    // While fading, even a newly published graph may still be paired with
    // the outgoing accepted matrices. Only rollback carries a separately
    // captured routing override. An exact load uses the graph's own routes.
    if(rollbackRouting)Impl::copyOutputRouting(*rollbackRouting,installed);
    impl->rendererDraftUnapplied=juce::JSON::toString(spatial::serialise(installed))
        !=juce::JSON::toString(spatial::serialise(graph?archiveRestoreRecipe(graph->design(),config):config));
    impl->unpreparedSourceDraft=impl->rendererDraftUnapplied;
    if(graph&&graph->design().monoProfile
        &&installed.headphoneRoom.generator.monoLatencyBudgetMs!=restored.headphoneRoom.generator.monoLatencyBudgetMs)
        impl->rendererDraftUnapplied=true;
    impl->outputRoutingRestored=true;impl->startupPending=false;
    if(!config.enabled)impl->engine.disableSpatialGraph();
    // Loading the archive finished before installation. Do not keep that old
    // worker message on Playback after the exact graph has been restored.
    impl->report(config.enabled?"Saved Renderer installed.":"Saved Renderer is off.",false);
    if(!Impl::live(safe,self)||!self->current(token))
    {error="Project changed while updating Renderer status.";return false;}
    if(onConfigurationChanged)onConfigurationChanged();return true;
}
void SpatialSession::timerCallback() { if (impl) impl->tick(); }
void SpatialSession::paint (juce::Graphics& g) { g.fillAll (ui::bodyColour()); }
void SpatialSession::resized()
{
    if (! impl) return;
    auto area = getLocalBounds().reduced (8, 4); auto actions = area.removeFromTop (28);
    if(!impl->store.isProjectSession())
    {
        impl->save.setBounds (actions.removeFromLeft (150).reduced (2, 0)); impl->open.setBounds (actions.removeFromLeft (180).reduced (2, 0));
        if(impl->legacy.isVisible())impl->legacy.setBounds (actions.removeFromRight (180).reduced (2, 0));
    }
    else area=getLocalBounds().reduced(10,4);
    impl->status.setBounds (area.reduced (2, 1));
}
} // namespace xtc
