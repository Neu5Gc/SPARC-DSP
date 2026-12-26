#include "Persistence/UxLabProfile.h"
#include "ProjectController.h"
#include "Audio/ProjectAudioDevices.h"
#include "ProjectComponent.h"
#include "ProjectState.h"
#include "Audio/Engine/AudioEngine.h"
#include "Audio/Spatial/SpatialGraphArchive.h"
#include "Brir/BrirProjectWav.h"
#include "Measurements/RoomCorrectionWorkspace.h"
#include "Persistence/AppStateStore.h"
#include "Persistence/RoutingStateSerializer.h"
#include "Persistence/SystemPresetSerializer.h"
#include "Persistence/XtcPresetSerializer.h"
#include "Routing/CorrectionEq.h"
#include "Spatialization/SpatialOutputRouting.h"
#include "Ui/Routing/RoutingComponent.h"
#include "Ui/Spatial/SpatialSession.h"
#include "Ui/Xtc/MainComponent.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

namespace xtc
{
void confirmChosenSaveTarget(juce::ScopedMessageBox& prompt,const juce::File& target,
                             std::function<void(SaveTargetDecision)> complete)
{
    if(!target.existsAsFile()){complete(SaveTargetDecision::create);return;}
    prompt=juce::AlertWindow::showScopedAsync(juce::MessageBoxOptions()
        .withIconType(juce::MessageBoxIconType::WarningIcon)
        .withTitle(juce::String::fromUTF8("기존 파일을 덮어쓸까요?"))
        .withMessage(target.getFullPathName())
        .withButton(juce::String::fromUTF8("덮어쓰기")).withButton(juce::String::fromUTF8("취소")),
        [target,finish=std::move(complete)](int result)
        {
            if(result!=1){finish(SaveTargetDecision::cancel);return;}
            finish(target.existsAsFile()?SaveTargetDecision::replace:SaveTargetDecision::create);
        });
}

// Project work is owned independently from the RC page and its tab lifetime.
// The engine and editors must outlive this controller, including its job pool.
struct ProjectController::Impl final : public juce::Component, private juce::Timer
{
    Impl(ProjectController& controllerToUse, AppStateStore& stateStore,
         AudioEngine& audioEngine, RoutingComponent& routing,
         MainComponent& processToUse, SpatialSession& spatialToUse,
         std::shared_ptr<measurements::RoomCorrectionWorkspace> workspaceToUse,
         ProjectComponent& projectToUse)
        : controller(controllerToUse), workspace(std::move(workspaceToUse)),
          stateStoreRef(stateStore), engine(audioEngine), routingRef(routing),
          process(processToUse), spatialSession(spatialToUse), projectUi(&projectToUse),defaultSaveDirectory(projectToUse.getProjectDirectory())
    {
        jassert(workspace != nullptr);
        projectUi->onNew=[this]{confirmContinuation([this]{newProject();});};
        projectUi->onOpen=[this]{confirmContinuation([this]{choose(false);});};
        projectUi->onSave=[this]{saveProject(false);};
        projectUi->onSaveAs=[this]{saveProject(true);};
        projectUi->onCancel=[this]{cancelOpenProject();};
        markBaseline();startTimer(500);setStatus({});

    }

    ~Impl() override
    {
        stopTimer();
        if(projectUi){projectUi->onNew={};projectUi->onOpen={};projectUi->onSave={};projectUi->onSaveAs={};projectUi->onCancel={};}
        engine.setSystemPresetMuted(false);
        spatialSession.setProjectLoading(false);
        ++*projectGeneration;
        if(!projectPool.removeAllJobs(true,controller.jobShutdown->graceMilliseconds))
        {
            if(controller.jobShutdown->checkpoint)controller.jobShutdown->checkpoint("shutdown-join-required");
            // Archive I/O and DSP preparation are indivisible. Jobs never wait
            // for the message thread, so finish joining before JUCE's pool
            // teardown can force-stop one with live files, locks or engine refs.
            projectPool.removeAllJobs(true,-1);
        }
        if(controller.jobShutdown->checkpoint)controller.jobShutdown->checkpoint("shutdown-complete");
    }

    void openRecentProject()
    {
        const auto file=stateStoreRef.recentProjectFile();
        if(file!=juce::File())startJob(false,file);
    }

    void requestClose(std::function<void()> close)
    {
        pollDirty();
        if(projectBusy&&saveOperation)
        {
            // A close request during an actual archive write used to be lost.
            // Retain one intent and re-check newer edits after the saved snapshot
            // completes. A failed save must leave the window and its edits open.
            if(!closeAfterSave)closeAfterSave=std::move(close);
            setStatus(juce::String::fromUTF8("닫기 전에 프로젝트를 저장하는 중입니다. 이후 변경 내용도 확인합니다."));
            return;
        }
        if(projectBusy||pending)
        {
            // Cancellation may need an asynchronous mute/device rollback. Keep
            // the close intent until that restoration (or an installed Open)
            // completes, then ask about the retained document's newer edits.
            if(!closeAfterOpening)closeAfterOpening=std::move(close);
            if(!pending||!pending->installed)cancelOpenProject();
            if(projectBusy||pending)setStatus(juce::String::fromUTF8("닫기 전에 프로젝트 복원을 마무리하는 중…"));
            else continueCloseAfterOpening();
            return;
        }
        confirmContinuation(std::move(close));
    }
    void continueCloseAfterOpening()
    {
        auto close=std::exchange(closeAfterOpening,{});
        if(!close)return;
        const juce::Component::SafePointer<Impl> safe(this);
        const auto generation=projectGeneration;const auto token=generation->load();
        juce::MessageManager::callAsync([safe,generation,token,close=std::move(close)]()mutable
        {
            if(!safe||generation->load()!=token||safe->projectBusy||safe->pending)return;
            safe->confirmContinuation(std::move(close));
        });
    }

    using Preset = persistence::SystemPresetSnapshot;
    using Prepared = std::vector<std::shared_ptr<AudioEngine::PreparedStaticFilterInstall>>;
    struct Rollback
    {
        Preset snapshot;Prepared prepared;std::shared_ptr<spatial::SpatialGraph> graph;
        std::shared_ptr<spatial::PreparedOutputMatrices> matrices;
        std::shared_ptr<BrirData> measurement;
        std::shared_ptr<HeadTrackedBrirBundle> trackingMeasurement;
        bool deviceChosen=true;
    };
    struct Pending { Preset snapshot; Prepared prepared; juce::File file; std::uint64_t expectedRevision=0; bool installed=false; std::uint64_t warmupStart=0, warmupSamples=0, geometry=0; bool draftOnly=false; bool awaitingDevices=false;
        double settleDeadlineMs=0; bool cancelRequested=false; };

    class ProjectJob final : public juce::ThreadPoolJob
    {
    public:
        ProjectJob(juce::Component::SafePointer<Impl> o, std::shared_ptr<std::atomic<std::uint64_t>> g,
                   std::uint64_t token, std::uint64_t revision, bool save, bool overwrite, juce::File file, juce::File assets, juce::File permitted, Preset snapshot, AudioEngine& e,
                   std::shared_ptr<spatial::SpatialGraphDesign> graph,std::shared_ptr<Rollback> rollbackToPrepare,
                   std::shared_ptr<const BrirData> source,std::shared_ptr<const HeadTrackedBrirBundle> trackingSource,
                   std::shared_ptr<JobShutdownState> shutdownToUse)
            : ThreadPoolJob("system-preset"), owner(o), generation(g), expected(token), workspaceRevision(revision), saving(save), allowOverwrite(overwrite),
              target(file), assetRoot(assets), permittedRoot(permitted), value(std::move(snapshot)), engine(e),exactGraph(std::move(graph)),rollback(std::move(rollbackToPrepare)),sourceMeasurement(std::move(source)),sourceTracking(std::move(trackingSource)),shutdown(std::move(shutdownToUse)) {}
        JobStatus runJob() override
        {
            juce::String error; Prepared prepared;std::shared_ptr<BrirData> measurement;std::shared_ptr<HeadTrackedBrirBundle> trackingMeasurement;
            bool ok=true;
            if(saving&&exactGraph)
            {
                const auto temporary=assetRoot.getChildFile("graph-"+juce::Uuid().toString()+".tmp");
                if(temporary.getParentDirectory().createDirectory().failed())ok=false;
                if(ok)ok=spatial::saveSpatialGraph(temporary,*exactGraph,error)&&temporary.loadFileAsData(value.spatialGraphArchive);
                temporary.deleteFile();
                if(!ok&&error.isEmpty())error="Could not stage installed spatial filters.";
            }
            juce::File stagedMeasurement;
            if(ok&&saving&&sourceMeasurement)
            {
                stagedMeasurement=assetRoot.getChildFile("measurement-"+juce::Uuid().toString()+".wav");
                if(stagedMeasurement.getParentDirectory().createDirectory().failed())
                {ok=false;error="Could not create the Project measurement staging directory.";}
                else ok=saveBrirProjectWav(stagedMeasurement,*sourceMeasurement,error);
                if(ok)value.xtcMeasurementFile=stagedMeasurement;
            }
            juce::File stagedTracking;
            if(ok&&saving&&sourceTracking)
            {
                stagedTracking=assetRoot.getChildFile("tracking-"+juce::Uuid().toString()+".sparcbrir");
                if(stagedTracking.getParentDirectory().createDirectory().failed())
                {ok=false;error="Could not create the Project tracking staging directory.";}
                else ok=HeadTrackedBrirBundleSerializer::save(stagedTracking,*sourceTracking,error);
                if(ok)value.xtcTrackingMeasurementFile=stagedTracking;
            }
            if(ok&&saving&&!ux_lab::projectWriteAllowed(target,permittedRoot))
            {ok=false;error="Choose a project location inside the data folder without linked paths.";}
            if(ok&&(saving||target!=juce::File()))ok=saving?persistence::SystemPresetSerializer::save(target,value,error,allowOverwrite)
                             :persistence::SystemPresetSerializer::load(target,assetRoot,value,error,
                                 persistence::SystemPresetSerializer::AssetLifetime::staged);
            if(stagedMeasurement!=juce::File())stagedMeasurement.deleteFile();
            if(stagedTracking!=juce::File())stagedTracking.deleteFile();
            if(ok && !saving) {
                if(rollback)
                    for(const auto& artifact:rollback->snapshot.xtc.artifacts)
                    {
                        auto retained=engine.prepareStaticFilterInstall(artifact.filters);
                        if(!retained||!retained->isValid()){ok=false;error="Could not preserve current XTC for Project rollback.";break;}
                        rollback->prepared.push_back(std::move(retained));
                    }
                if(value.xtcMeasurementFile!=juce::File())
                {
                    juce::AudioFormatManager formats;formats.registerBasicFormats();
                    auto source=BrirData::loadFromFile(value.xtcMeasurementFile,formats);
                    if(!source){ok=false;error="Project XTC measurement is invalid: "+source.error;}
                    else measurement=std::move(source.data);
                }
                if(ok&&value.xtcTrackingMeasurementFile!=juce::File())
                {
                    auto source=HeadTrackedBrirBundleSerializer::load(value.xtcTrackingMeasurementFile);
                    if(!source){ok=false;error="Project tracking measurement is invalid: "+source.error;}
                    else trackingMeasurement=std::move(source.bundle);
                }
                for(const auto& artifact:value.xtc.artifacts) {
                    if(generation->load()!=expected) return jobHasFinished;
                    auto runtime=engine.prepareStaticFilterInstall(artifact.filters);
                    if(!runtime || !runtime->isValid()) { ok=false; error="Could not prepare the saved XTC filter for this device."; break; }
                    prepared.push_back(std::move(runtime));
                }
                AudioEngine::shareTrackingRmsReference(prepared);
                if(rollback)AudioEngine::shareTrackingRmsReference(rollback->prepared);
                // Rebuild plots from the saved physical plant, without changing any saved FIR.
                for(auto& entry:value.roomCorrection.designs) if(entry.preview && entry.preview->design.valid) {
                    const auto* path=value.roomCorrection.measurements.findPath(entry.key);
                    if(!path || !juce::isPositiveAndBelow(path->routingOutputIndex,(int)value.routing.outputChannels.size())) continue;
                    std::vector<float> impulse; juce::String why;
                    if(!measurements::prepareCorrectionInput(*path,impulse,why)) continue;
                    impulse=applyCorrectionEq(impulse,value.routing.outputChannels[(size_t)path->routingOutputIndex].dsp,path->sampleRate);
                    auto rebuilt=measurements::rebuildCorrectionDiagnosticsFromStoredFilter(impulse,path->sampleRate,entry.settings,value.roomCorrection.targetCurve,
                        path->validatedDirectPeakSample,entry.preview->appliedDelayMs,entry.preview->design.impulseResponse,&value.roomCorrection.microphoneCalibration);
                    if(rebuilt.valid) {
                        const double gain=juce::Decibels::decibelsToGain(entry.preview->appliedGainDb);
                        for(auto& v:rebuilt.predictedComplex) v*=gain;
                        for(auto& v:rebuilt.predictedDb) v+=entry.preview->appliedGainDb;
                        entry.preview->design=std::move(rebuilt);
                    }
                }
            }
            if(shutdown->checkpoint)shutdown->checkpoint("project-before-post");
            juce::MessageManager::callAsync([owner=owner,generation=generation,expected=expected,revision=workspaceRevision,
                saving=saving,target=target,ok,error=std::move(error),value=std::move(value),prepared=std::move(prepared),measurement=std::move(measurement),tracking=std::move(trackingMeasurement)]() mutable {
                if(owner && generation->load()==expected) owner->finishJob(saving,target,ok,std::move(error),std::move(value),std::move(prepared),revision,std::move(measurement),std::move(tracking));
            });
            if(shutdown->checkpoint)shutdown->checkpoint("project-after-post");
            return jobHasFinished;
        }
    private:
        juce::Component::SafePointer<Impl> owner;
        std::shared_ptr<std::atomic<std::uint64_t>> generation;
        std::uint64_t expected,workspaceRevision; bool saving,allowOverwrite; juce::File target,assetRoot,permittedRoot; Preset value; AudioEngine& engine;
        std::shared_ptr<spatial::SpatialGraphDesign> exactGraph;
        std::shared_ptr<Rollback> rollback;
        std::shared_ptr<const BrirData> sourceMeasurement;
        std::shared_ptr<const HeadTrackedBrirBundle> sourceTracking;
        std::shared_ptr<JobShutdownState> shutdown;
    };

    void setStatus(juce::String text)
    {
        projectStatus=std::move(text);
        const bool loading=projectBusy&&!saveOperation&&!preparingSaveDialog;
        if(loading!=documentEditingLocked)
        {
            documentEditingLocked=loading;
            spatialSession.setProjectLoading(loading);
            if(controller.onProjectLoadingChanged)controller.onProjectLoadingChanged(loading);
        }
        if(projectUi)projectUi->setPresentation(projectState.untitled()?juce::File():juce::File(juce::String(projectState.path())),projectState.dirty(),projectBusy||pending.has_value(),projectStatus);
        if(projectUi)projectUi->setCancellationAvailable(projectBusy&&(!saveOperation||queuedSave!=juce::File())&&(!pending||!pending->installed||(!pending->cancelRequested&&pendingRollbackStatus.isEmpty())),queuedSave!=juce::File());
    }
    void cancelOpenProject()
    {
        if(pending&&pending->installed)
        {
            // The next tick first checks for edits made since installation.
            pending->cancelRequested=true;
            return;
        }
        deviceWaitDeadlineMs=captureWaitDeadlineMs=0;
        if((projectDevicesChanged||pendingRollbackStatus.isNotEmpty())&&rollbackState){++*projectGeneration;spatialSession.cancelProjectPreparation();restorePreviousProject(juce::String::fromUTF8("프로젝트 작업이 취소되어 이전 프로젝트와 장치를 복원했습니다."));return;}
        ++*projectGeneration;spatialSession.cancelProjectPreparation();
        pending.reset();projectGraph.reset();projectMeasurement.reset();projectTracking.reset();projectBusy=false;afterSuccessfulSave={};closeAfterSave={};
        rollbackState.reset();queuedOpen=juce::File{};queuedSave=juce::File{};queuedFresh.reset();saveOperation.reset();preparingSaveDialog=false;
        engine.setSystemPresetMuted(false);startTimer(500);setStatus(juce::String::fromUTF8("프로젝트 작업이 취소되었습니다. 현재 설정을 유지합니다."));
    }
    void endOpening(juce::String status)
    {
        deviceWaitDeadlineMs=rollbackDeadlineMs=0;
        if(projectDevicesChanged&&rollbackState){restorePreviousProject(std::move(status));return;}
        pending.reset();projectGraph.reset();projectMeasurement.reset();projectTracking.reset();rollbackState.reset();projectBusy=false;
        engine.setSystemPresetMuted(false);startTimer(500);setStatus(std::move(status));
        continueCloseAfterOpening();
    }
    void rollbackFailed(juce::String status)
    {
        // Routing and devices can already have changed before installed is
        // set. A failed rollback leaves no safe target for ordinary Save.
        projectState.newUntitled();
        projectDevicesChanged=false;
        projectState.markEdited();
        endOpening(std::move(status));
    }
    void restorePreviousProject(juce::String status)
    {
        pendingRollbackStatus={};
        const auto now=juce::Time::getMillisecondCounterHiRes();
        if(rollbackDeadlineMs==0)rollbackDeadlineMs=now+15000.0;
        if(now>=rollbackDeadlineMs)
        {
            rollbackFailed(juce::String::fromUTF8("오디오 응답이 없어 이전 프로젝트 복원을 완료하지 못했습니다. 장치와 프로젝트 설정을 확인하세요."));
            return;
        }
        if(!rollbackState){rollbackFailed(juce::String::fromUTF8("프로젝트 복원 실패: 보관된 이전 상태가 없습니다."));return;}
        engine.setSystemPresetMuted(true);
        if(!engine.isSystemPresetMuteSettled())
        {
            pendingRollbackStatus=std::move(status);startTimer(10);
            setStatus(juce::String::fromUTF8("이전 프로젝트와 오디오 장치를 복원하는 중…"));return;
        }
        auto prior=rollbackState;juce::String error;
        if(projectDevicesChanged)
        {
            projectDevicesChanged=false;
            // Its device may be gone or busy by now. The project then waits for it, as after any loss.
            if(!engine.restoreAudioDeviceConfiguration(prior->snapshot.metadata["audioDevices"],error,prior->deviceChosen,true))
            {rollbackFailed(juce::String::fromUTF8("이전 프로젝트의 장치를 복원하지 못했습니다. 장치를 다시 연결하세요: ")+error);return;}
            prior->prepared.clear();
            for(const auto& artifact:prior->snapshot.xtc.artifacts)prior->prepared.push_back(engine.prepareStaticFilterInstall(artifact.filters));
            // A stopped device counts as muted. The restored one still has to fade.
            if(!engine.isSystemPresetMuteSettled())
            {
                pendingRollbackStatus=std::move(status);startTimer(10);
                setStatus(juce::String::fromUTF8("이전 프로젝트와 오디오 장치를 복원하는 중…"));return;
            }
        }
        const int cell=prior->snapshot.xtc.artifacts.size()==5?(int)prior->snapshot.xtc.provenance.getProperty("activeCell",2):0;
        auto prepared=juce::isPositiveAndBelow(cell,(int)prior->prepared.size())?prior->prepared[(size_t)cell]:std::shared_ptr<AudioEngine::PreparedStaticFilterInstall>{};
        if(prior->graph&&prior->graph->design().physicalXtc
            &&(!prepared||!prepared->processor||!prepared->processor->shareUnpublishedLinearCoefficientIdentity(prior->graph->design().physicalXtc)))
        {
            rollbackFailed(juce::String::fromUTF8("프로젝트 복원 실패: 이전 렌더러의 실제 XTC 계수와 복원용 필터가 다릅니다."));return;
        }
        if(!engine.setRoutingState(prior->snapshot.routing,error,prepared,!prior->snapshot.xtc.enabled,prior->graph,true,prior->matrices)
            ||!spatialSession.installProjectGraph(prior->graph,*prior->snapshot.spatial,error,
                prior->matrices?&prior->matrices->configuration():nullptr)
            ||!process.restoreSystemPresetXtc(prior->snapshot.xtc,prior->prepared,error,true)
            ||!workspace->replaceSnapshot(prior->snapshot.roomCorrection,error))
        {
            rollbackFailed(juce::String::fromUTF8("프로젝트 적용 실패: 이전 설정을 완전히 복원하지 못했습니다: ")+error);return;
        }
        process.restoreProjectMeasurement(prior->measurement,prior->trackingMeasurement);
        workspace->restoreRuntimeSnapshots(prior->snapshot.appliedRoomCorrection,prior->snapshot.verificationRoomCorrection,
            prior->snapshot.metadata.getProperty("appliedRevision",{}).toString());
        if(controller.restorePlaybackOutputs)controller.restorePlaybackOutputs(prior->snapshot);
        routingRef.adoptSystemPresetRouting();
        // Rollback installs an exact routing snapshot too. Its deferred UI
        // notification must adopt that baseline, just like a successful open.
        if(controller.onRoutingInstalled)controller.onRoutingInstalled();
        markBaseline();endOpening(std::move(status));
    }
    void persistCurrentDevices()
    {
        const auto devices=engine.captureAudioDeviceConfiguration();
        // Unlike the project, the settings keep a system default as no choice.
        stateStoreRef.saveAudioDeviceStateXml(engine.serialiseDeviceState());
        stateStoreRef.saveAuxOutputDeviceStateXmls(engine.serialiseAuxOutputDeviceStates());
        auto state=stateStoreRef.loadMainViewState();
        state.processorInputSourceModeIndex=(int)devices["inputMode"];
        state.processorLoopbackDeviceId=devices["loopback"].toString();state.processorPhysicalCaptureDeviceId=devices["capture"].toString();
        state.processorLoopbackTargetLatencyMs=(int)(double)devices["latencyMs"];
        state.auxOutputDeviceCount=engine.getAuxOutputDeviceCount();state.auxOutputEnabled=state.auxOutputDeviceCount>0;
        stateStoreRef.saveMainViewState(state);
    }
    void markBaseline()
    {
        observedPlayback=controller.readPlaybackOutputRevision?controller.readPlaybackOutputRevision():0;
        observedRouting=engine.getRoutingRevision();observedWorkspace=workspace->changeRevision();
        observedRoutingContent=persistence::serialiseRoutingState(engine.getRoutingState());
        observedInputVolumeDb=engine.getRoutingState().inputPreampDb;
        observedSpatial=spatialSession.editRevision();observedXtc=process.projectDocumentStateStamp();
        observedSpatialContent=spatial::serialise(spatialSession.configuration());
        observedDevices=project_audio_devices::fingerprint(engine.captureAudioDeviceConfiguration());
    }
    void adoptPlaybackRuntimeRouting()
    {observedRouting=engine.getRoutingRevision();observedRoutingContent=persistence::serialiseRoutingState(engine.getRoutingState());observedInputVolumeDb=engine.getRoutingState().inputPreampDb;}
    void pollDirty()
    {
        // Keep the pre-open baseline intact until installation succeeds or is
        // cancelled. A close/cancel while loading must still see newer edits.
        if(pending)return;
        const auto routing=engine.getRoutingRevision(),room=workspace->changeRevision(),spatial=spatialSession.editRevision();
        const auto xtc=process.projectDocumentStateStamp();
        // Device restart and identical routing installation both advance the
        // engine's lifecycle revision. Only changed saved values dirty a file.
        bool routingEdited=false;
        if(routing!=observedRouting)
        {
            auto current=engine.getRoutingState();
            auto content=persistence::serialiseRoutingState(current);
            // Identical routing reinstallations may follow a clamp before this
            // timer runs. Compare all authored values, exempting only the exact
            // recorded before/after input reduction, not an entire revision.
            if(engine.matchesAutomaticInputClampSince(observedRouting,observedInputVolumeDb,current.inputPreampDb))
                current.inputPreampDb=observedInputVolumeDb;
            routingEdited=persistence::serialiseRoutingState(current)!=observedRoutingContent;
            observedInputVolumeDb=engine.getRoutingState().inputPreampDb;
            observedRouting=routing;observedRoutingContent=std::move(content);
        }
        const bool devicesEdited=project_audio_devices::fingerprint(engine.captureAudioDeviceConfiguration())!=observedDevices;
        if(devicesEdited||routingEdited||room!=observedWorkspace||spatial!=observedSpatial||xtc!=observedXtc
            ||(controller.readPlaybackOutputRevision&&controller.readPlaybackOutputRevision()!=observedPlayback)
            ||spatialSession.isPluginStateCapturePending()
            ||(spatialSession.hasPendingEditorChanges&&spatialSession.hasPendingEditorChanges()))
        {
            juce::StringArray changes;
            if(devicesEdited)changes.add(juce::String::fromUTF8("오디오 장치"));
            if(routingEdited)changes.add(juce::String::fromUTF8("라우팅"));
            if(room!=observedWorkspace)changes.add(juce::String::fromUTF8("실내 보정"));
            if(spatial!=observedSpatial)
            {
                juce::StringArray fields;
                const auto current=spatial::serialise(spatialSession.configuration());
                if(auto* object=current.getDynamicObject())for(const auto& property:object->getProperties())
                    if(juce::JSON::toString(property.value)!=juce::JSON::toString(observedSpatialContent[property.name]))fields.add(property.name.toString());
                changes.add(juce::String::fromUTF8("공간 처리 설정: ")+(fields.isEmpty()?juce::String(juce::String::fromUTF8("알림만")):fields.joinIntoString(", "))+" / "+spatialSession.editOrigin());
            }
            if(xtc!=observedXtc)changes.add(juce::String::fromUTF8("XTC 설정"));
            if(controller.readPlaybackOutputRevision&&controller.readPlaybackOutputRevision()!=observedPlayback)changes.add(juce::String::fromUTF8("출력 설정"));
            if(spatialSession.isPluginStateCapturePending())changes.add(juce::String::fromUTF8("플러그인 상태"));
            if(spatialSession.hasPendingEditorChanges&&spatialSession.hasPendingEditorChanges())changes.add(juce::String::fromUTF8("편집기 컨트롤"));
            const bool wasClean=!projectState.dirty();
            projectState.markEdited();markBaseline();
            setStatus(projectStatus+(wasClean?juce::String::fromUTF8(" (수정됨: ")+changes.joinIntoString(", ")+")":juce::String{}));
        }
    }
    void confirmContinuation(std::function<void()> continuation)
    {
        pollDirty();
        if(!projectState.dirty()){continuation();return;}
        if(!projectUi)return;
        const juce::Component::SafePointer<Impl> safe(this);
        projectUi->confirmUnsaved([safe,continuation=std::move(continuation)](int choice)mutable
        {
            if(!safe)return;
            if(choice==2)continuation();
            else if(choice==1){safe->afterSuccessfulSave=std::move(continuation);safe->saveProject(false);}
        });
    }
    bool projectWriteAllowed(const juce::File& file) const
    {
        return defaultSaveDirectory==ux_lab::projectDirectory()
            ? ux_lab::projectWriteAllowed(file)
            : ux_lab::projectWriteAllowed(file,defaultSaveDirectory);
    }
    void saveProject(bool saveAs)
    {
        const auto file=projectState.untitled()?juce::File{}:juce::File(juce::String(projectState.path()));
        if(!saveAs&&!projectState.untitled()&&projectWriteAllowed(file))startJob(true,file,{},file.existsAsFile());
        else choose(true);
    }
    void newProject()
    {
        Preset value;value.routing=engine.getRoutingState();
        value.routing.inputPreampDb=0.0;value.routing.linkGroups.clear();
        value.routing.inputTone={};
        for(auto& input:value.routing.inputChannels)input={};
        for(auto& output:value.routing.outputChannels){output.dsp={};output.convolution={};output.speakerCalibration={};output.trCalibration={};}
        value.expectedOutputTopologyIdentifier=engine.getOutputTopologyIdentifier();
        value.metadata.getDynamicObject()->setProperty("inputSourceMode",(int)engine.getInputSourceMode());
        value.metadata.getDynamicObject()->setProperty("loopbackDeviceId",engine.getLoopbackDeviceId());
        value.metadata.getDynamicObject()->setProperty("physicalCaptureDeviceId",engine.getPhysicalCaptureDeviceId());
        XtcPreset defaults;defaults.name="Project XTC";
        value.xtc.mode="personal-static";value.xtc.runtimeGainDb=defaults.outputGainDb;
        value.xtc.settings.getDynamicObject()->setProperty("presets",juce::JSON::parse(persistence::serialiseXtcPresets({defaults})));
        value.xtc.settings.getDynamicObject()->setProperty("muteLeft",false);
        value.xtc.settings.getDynamicObject()->setProperty("muteRight",false);
        value.xtc.provenance.getDynamicObject()->setProperty("activeCell",-1);
        value.spatial.emplace();value.spatial->projectWorkflow=true;value.spatial->rawBrirPlayback=true;
        value.spatial->upmixInstalled=true;value.spatial->upmixMode=spatial::UpmixMode::routingOnly;
        value.spatial->rendererMode=spatial::RendererMode::direct;value.spatial->enabled=value.spatial->stereoListening=value.spatial->roleManagedOutputs=value.spatial->fixedRmsGain=true;
        // The values the spatial page applies to this mode. Others would mark the new project as edited at once.
        value.spatial->sharedModel=value.spatial->speakerXtcEnabled=value.spatial->field.enabled=false;
        value.spatial->matrix={{0,"FL",1},{1,"FR",1}};
        value.spatial->destination=spatial::RenderDestination::headphones;
        value.spatial->inputCount=std::clamp(engine.getActiveInputChannelCount(),1,16);
        spatial::updateRoleManagedOutputs(*value.spatial,value.routing);
        // A first project can be authored and saved before output roles exist.
        // It has no accepted Renderer yet; do not invent headphone assignments.
        if(!engine.getAcceptedSpatialState().graph)value.spatial->enabled=false;
        startJob(false,{},std::move(value));
    }
    void choose(bool saving)
    {
        if(projectChooser || projectBusy || pending || engine.getMeasurementSession().isMeasurementWorkflowBusy()) {
            if(saving){afterSuccessfulSave={};closeAfterSave={};}
            setStatus(juce::String::fromUTF8("진행 중인 측정이나 프리셋 변경을 먼저 완료하세요.")); return;
        }
        if(saving&&!defaultSaveDirectory.isDirectory())
        {
            // The standard Save dialog needs a real default directory. Create
            // it on the worker, without serialisation/device work on UI refresh.
            projectBusy=preparingSaveDialog=true;setStatus(juce::String::fromUTF8("기본 프로젝트 폴더를 준비하는 중…"));
            const juce::Component::SafePointer<Impl> safe(this);const auto directory=defaultSaveDirectory;
            const auto generation=projectGeneration;const auto token=++*generation;
            projectPool.addJob([safe,directory,generation,token]
            {
                const auto result=directory.createDirectory();
                juce::MessageManager::callAsync([safe,generation,token,result]
                {
                    if(!safe||generation->load()!=token)return;
                    safe->projectBusy=safe->preparingSaveDialog=false;
                    safe->setStatus(result.wasOk()?juce::String::fromUTF8("프로젝트 파일 이름을 선택하세요."):juce::String::fromUTF8("기본 프로젝트 폴더를 만들지 못했습니다: ")+result.getErrorMessage());
                    if(result.wasOk())safe->choose(true);else safe->afterSuccessfulSave={};
                });
            });
            return;
        }
        projectChooser=std::make_unique<juce::FileChooser>(saving ? juce::String::fromUTF8("SPARC DSP 프로젝트 저장") : juce::String::fromUTF8("SPARC DSP 프로젝트 열기"),
            (projectState.untitled()||(saving&&!projectWriteAllowed(juce::File(juce::String(projectState.path())))))?defaultSaveDirectory.getChildFile("Untitled.sparcproject")
                :juce::File(juce::String(projectState.path())),"*.sparcproject");
        projectChooser->launchAsync((saving ? juce::FileBrowserComponent::saveMode
            : juce::FileBrowserComponent::openMode) | juce::FileBrowserComponent::canSelectFiles,
            [safe=juce::Component::SafePointer<Impl>(this),saving,token=projectGeneration->load()](const juce::FileChooser& chooser) {
                if(!safe) return; auto file=chooser.getResult();
                juce::MessageManager::callAsync([safe]{if(safe)safe->projectChooser.reset();});
                if(safe->projectGeneration->load()!=token)return;
                if(file==juce::File()){safe->afterSuccessfulSave={};return;}
                if(!saving){safe->startJob(false,file);return;}
                if(!file.hasFileExtension("sparcproject"))
                {safe->afterSuccessfulSave={};safe->setStatus(juce::String::fromUTF8(".sparcproject 확장자로 프로젝트를 저장하세요."));return;}
                const auto target=file.withFileExtension("sparcproject");
                confirmChosenSaveTarget(safe->overwritePrompt,target,[safe,target,token](SaveTargetDecision decision)
                {
                    if(!safe||safe->projectGeneration->load()!=token)return;
                    if(decision==SaveTargetDecision::cancel){safe->afterSuccessfulSave={};safe->closeAfterSave={};return;}
                    safe->startJob(true,target,{},decision==SaveTargetDecision::replace);
                });
            });
    }
    void startJob(bool saving,juce::File file,std::optional<Preset> fresh={},bool allowOverwrite=false)
    {
        if(projectBusy||pending)return;
        if(saving)
        {
            const auto target=file.withFileExtension("sparcproject");
            allowOverwrite=allowOverwrite&&target==file;
            file=target;
        }
        if(saving&&!projectWriteAllowed(file))
        {
            setStatus(juce::String::fromUTF8("원본 프로젝트를 보호합니다. 이 실험 프로필 안에 다른 이름으로 저장하세요."));
            const juce::Component::SafePointer<Impl> safe(this);
            juce::MessageManager::callAsync([safe]{if(safe)safe->choose(true);});return;
        }
        if(engine.getMeasurementSession().isMeasurementWorkflowBusy()) {
            // A queued Save can become blocked before any archive job starts.
            // Its old Close/Yes intent must not fire on a later ordinary Save.
            if(saving){afterSuccessfulSave={};closeAfterSave={};}
            setStatus(juce::String::fromUTF8("측정을 먼저 완료하세요."));return;
        }
        // Startup may have restored the device selection before its capture
        // producer/channel geometry and output transitions are ready. Keep the
        // open intent, rather than turning that transient state into a failed
        // Project graph preparation. Capture rollback only after it settles.
        if(!saving&&(file==juce::File()||engine.getDeviceManager().getCurrentAudioDevice()!=nullptr)&&(!engine.isRoutingRestoreReady()
            ||(int)engine.getRoutingState().inputChannels.size()!=engine.getActiveInputChannelCount()
            ||(int)engine.getRoutingState().outputChannels.size()!=engine.getActiveOutputChannelCount()))
        {
            const double now=juce::Time::getMillisecondCounterHiRes();
            if(deviceWaitDeadlineMs==0)deviceWaitDeadlineMs=now+15000.0;
            if(now>=deviceWaitDeadlineMs)
            {
                queuedOpen=juce::File{};queuedFresh.reset();
                endOpening(juce::String::fromUTF8("오디오 입출력 복원이 15초 안에 끝나지 않아 프로젝트 열기를 중단했습니다. 장치 설정에서 현재 입력·출력을 선택한 뒤 프로젝트를 다시 여세요."));
                return;
            }
            if(fresh)queuedFresh=std::move(fresh);else queuedOpen=file;
            projectBusy=true;startTimer(150);
            setStatus(juce::String::fromUTF8("프로젝트를 열기 전에 오디오 입력과 출력 복원을 기다리는 중입니다."));
            return;
        }
        deviceWaitDeadlineMs=0;
        pollDirty();Preset snapshot=fresh?std::move(*fresh):Preset{}; juce::String error;bool busy=false;std::shared_ptr<spatial::SpatialGraphDesign> exactGraph;
        expectedXtcStamp=process.systemPresetStateStamp();
        if(saving) {
            const auto capturedRouting=engine.getRoutingRevision(),capturedRoom=workspace->changeRevision();
            snapshot.name=file.getFileNameWithoutExtension(); snapshot.routing=engine.getRoutingState();
            snapshot.roomCorrection=workspace->snapshot(); snapshot.appliedRoomCorrection=workspace->appliedSnapshot();
            snapshot.verificationRoomCorrection=workspace->verificationSnapshot();
            snapshot.expectedOutputTopologyIdentifier=engine.getOutputTopologyIdentifier();
            snapshot.metadata.getDynamicObject()->setProperty("appliedRevision",workspace->appliedRevision());
            snapshot.metadata.getDynamicObject()->setProperty("inputSourceMode",(int)engine.getInputSourceMode());
            snapshot.metadata.getDynamicObject()->setProperty("loopbackDeviceId",engine.getLoopbackDeviceId());
            snapshot.metadata.getDynamicObject()->setProperty("physicalCaptureDeviceId",engine.getPhysicalCaptureDeviceId());
            snapshot.metadata.getDynamicObject()->setProperty("audioDevices",engine.captureAudioDeviceConfiguration());
            if(controller.capturePlaybackOutputs&&!controller.capturePlaybackOutputs(snapshot,error,busy)){waitForSaveOrFail(file,allowOverwrite,error,busy);return;}
            // A held renderer may have supplied its older routing above. It
            // cannot be reopened with the current, narrower device setup.
            const auto outputs=engine.getActiveOutputChannelCount();
            if(outputs>0&&outputs!=(int)snapshot.routing.outputChannels.size())
            {
                waitForSaveOrFail(file,allowOverwrite,juce::String::fromUTF8("저장할 경로와 장치의 출력 채널 수가 다릅니다. 출력 배정을 적용한 뒤 다시 저장하세요."),false);
                return;
            }
            if(!process.captureSystemPresetXtc(snapshot.xtc,error,false,&busy)) {waitForSaveOrFail(file,allowOverwrite,error,busy,true);return;}
            snapshot.spatial.emplace();
            if(!spatialSession.captureProjectDocument(*snapshot.spatial,snapshot.spatialDraft,exactGraph,
                snapshot.resumeSpatialPreparation,error)){waitForSaveOrFail(file,allowOverwrite,error,spatialWait(error));return;}
            if(engine.getRoutingRevision()!=capturedRouting||workspace->changeRevision()!=capturedRoom)
            {waitForSaveOrFail(file,allowOverwrite,{},true);return;}
            // Flushing a pending Renderer control is part of this snapshot,
            // rather than a newer edit made after it. Include its dirty revision
            // so Yes/Save/close does not ask again for already-saved settings.
            pollDirty();
            captureWaitDeadlineMs=0;
            saveOperation=projectState.captureSave();
        }
        else
        {
            auto previous=std::make_shared<Rollback>();previous->snapshot.routing=engine.getRoutingState();
            previous->snapshot.roomCorrection=workspace->snapshot();previous->snapshot.appliedRoomCorrection=workspace->appliedSnapshot();
            previous->snapshot.verificationRoomCorrection=workspace->verificationSnapshot();
            previous->snapshot.metadata.getDynamicObject()->setProperty("appliedRevision",workspace->appliedRevision());
            previous->snapshot.metadata.getDynamicObject()->setProperty("audioDevices",engine.captureAudioDeviceConfiguration());
            previous->deviceChosen=engine.serialiseDeviceState().isNotEmpty();
            previous->measurement=process.getMeasurement();
            if(const auto source=process.getProjectTrackingMeasurement())previous->trackingMeasurement=std::make_shared<HeadTrackedBrirBundle>(*source);
            previous->snapshot.spatial.emplace();
            std::shared_ptr<spatial::SpatialGraphDesign> ignored;
            bool designing=false;
            const auto captured=[&]
            {
                if(controller.capturePlaybackOutputs&&!controller.capturePlaybackOutputs(previous->snapshot,error,busy))return false;
                if(!process.captureSystemPresetXtc(previous->snapshot.xtc,error,true,&busy)){designing=busy;return false;}
                if(spatialSession.captureProject(*previous->snapshot.spatial,ignored,error,true))return true;
                busy=spatialWait(error);return false;
            };
            if(!captured())
            {
                const bool newDocument=file==juce::File();
                if(busy&&waitExpired(designing))
                {
                    afterSuccessfulSave={};
                    endOpening(noDeviceText("프로젝트를 열지 못했습니다","다시 여세요."));return;
                }
                if(busy)
                {
                    if(newDocument)queuedFresh=std::move(snapshot);else queuedOpen=file;projectBusy=true;startTimer(150);
                    setStatus(waitText(error)+(newDocument?juce::String::fromUTF8("새 프로젝트를 엽니다."):juce::String::fromUTF8("프로젝트를 엽니다.")));return;
                }
                captureWaitDeadlineMs=0;
                afterSuccessfulSave={};setStatus(juce::String::fromUTF8("프로젝트 처리 상태: ")+error);return;
            }
            captureWaitDeadlineMs=0;
            const auto accepted=engine.getAcceptedSpatialState();previous->graph=accepted.graph;previous->matrices=accepted.matrices;
            rollbackState=std::move(previous);
        }
        projectBusy=true;

        setStatus(saving ? juce::String::fromUTF8("프로젝트를 저장하고 확인하는 중…") : juce::String::fromUTF8("프로젝트를 열고 준비하는 중…"));
        expectedPlantRevision=engine.getOutputPlantRevision();
        expectedRoutingRevision=engine.getRoutingRevision();
        expectedSpatialRevision=spatialSession.editRevision();
        projectPool.addJob(new ProjectJob(this,projectGeneration,++*projectGeneration,workspace->changeRevision(),saving,allowOverwrite,file,
            stateStoreRef.getSharedSettingsDirectory().getChildFile("Project Assets"),
            defaultSaveDirectory==ux_lab::projectDirectory()?ux_lab::dataRoot():defaultSaveDirectory,std::move(snapshot),engine,std::move(exactGraph),rollbackState,
            saving?process.getMeasurement():nullptr,saving?process.getProjectTrackingMeasurement():nullptr,controller.jobShutdown),true);
    }
    // Ui/Spatial still marks a wait only by the first word of its untranslated text.
    static bool spatialWait(const juce::String& error){return error.startsWith("Wait ");}
    static juce::String waitText(const juce::String& reason)
    {
        return reason.isEmpty()||spatialWait(reason)?juce::String::fromUTF8("진행 중인 변경이 끝나면 "):reason+juce::String::fromUTF8(" 끝나면 ");
    }
    // Without an output device a pending spatial or output change never ends. A filter design does.
    bool waitExpired(bool designing)
    {
        const double now=juce::Time::getMillisecondCounterHiRes();
        if(designing||engine.getDeviceManager().getCurrentAudioDevice()!=nullptr)captureWaitDeadlineMs=0;
        else if(captureWaitDeadlineMs==0)captureWaitDeadlineMs=now+15000.0;
        else if(now>=captureWaitDeadlineMs){captureWaitDeadlineMs=0;return true;}
        return false;
    }
    juce::String noDeviceText(const char* failed,const char* again)
    {
        return juce::String::fromUTF8("출력 장치가 연결되어 있지 않아 ")+juce::String::fromUTF8(failed)+" ("
            +engine.getDeviceRecoveryStatus().upToFirstOccurrenceOf("\n",false,false)
            +juce::String::fromUTF8("). 장치를 연결하거나 설정에서 다른 출력을 선택한 뒤 ")+juce::String::fromUTF8(again);
    }
    void waitForSaveOrFail(const juce::File& file,bool allowOverwrite,const juce::String& error,bool busy,bool designing=false)
    {
        const bool expired=busy&&waitExpired(designing);
        if(busy&&!expired)
        {
            queuedSave=file;queuedOverwrite=allowOverwrite;saveOperation=projectState.captureSave();projectBusy=true;startTimer(150);
            setStatus(waitText(error)+juce::String::fromUTF8("프로젝트를 저장합니다."));return;
        }
        // Capture failure never reaches finishJob's continuation cleanup.
        captureWaitDeadlineMs=0;afterSuccessfulSave={};closeAfterSave={};
        setStatus(expired?noDeviceText("프로젝트를 저장하지 못했습니다","다시 저장하세요."):juce::String::fromUTF8("프로젝트 처리 상태: ")+error);
    }
    void acceptAutomaticInputClamp(bool updateRollback)
    {
        if(!engine.hasOnlyAutomaticInputClampSince(expectedRoutingRevision))return;
        expectedRoutingRevision=engine.getRoutingRevision();
        if(updateRollback&&rollbackState)
            rollbackState->snapshot.routing.inputPreampDb=engine.getRoutingState().inputPreampDb;
    }
    void finishJob(bool saving,const juce::File& file,bool ok,juce::String error,Preset snapshot,Prepared prepared,std::uint64_t revision,
                   std::shared_ptr<BrirData> measurement={},std::shared_ptr<HeadTrackedBrirBundle> trackingMeasurement={})
    {
        if(!saving)acceptAutomaticInputClamp(true);
        if(ok && !saving && (workspace->changeRevision()!=revision || engine.getOutputPlantRevision()!=expectedPlantRevision || engine.getRoutingRevision()!=expectedRoutingRevision
                            ||spatialSession.editRevision()!=expectedSpatialRevision||spatialSession.isPluginStateCapturePending())) {
            juce::StringArray changes;
            if(workspace->changeRevision()!=revision)changes.add("room correction");
            if(engine.getOutputPlantRevision()!=expectedPlantRevision)changes.add("output plant");
            if(engine.getRoutingRevision()!=expectedRoutingRevision)changes.add("routing");
            if(spatialSession.editRevision()!=expectedSpatialRevision)changes.add("spatial settings");
            if(spatialSession.isPluginStateCapturePending())changes.add("plugin state");
            ok=false; error="The system changed while the Project was opening ("+changes.joinIntoString(", ")+"). Open it again.";
        }
        if(ok && !saving) ok=process.validateSystemPresetXtc(snapshot.xtc,error);
        if(ok&&!saving&&(!snapshot.spatial||!snapshot.spatial->projectWorkflow))
        {ok=false;error="This file does not contain a complete SPARC DSP Project.";}
        if(ok && !saving) {
            projectBusy=true;projectMeasurement=std::move(measurement);projectTracking=std::move(trackingMeasurement);projectGraph.reset();
            pending=Pending{std::move(snapshot),std::move(prepared),file,revision};
            if(pending->snapshot.metadata.hasProperty("audioDevices"))
            {
                const auto& stored=pending->snapshot.metadata["audioDevices"];
                if(!project_audio_devices::validate(stored,error))
                {endOpening(juce::String::fromUTF8("프로젝트를 열지 못했습니다: ")+error);return;}
                const auto devices=project_audio_devices::withRecordedPrimary(stored,engine.captureAudioDeviceConfiguration());
                const bool deviceChosen=project_audio_devices::namesDevice(stored["primary"].toString())||engine.serialiseDeviceState().isNotEmpty();
                projectDevicesChanged=project_audio_devices::fingerprint(devices)!=project_audio_devices::fingerprint(engine.captureAudioDeviceConfiguration());
                if(!engine.restoreAudioDeviceConfiguration(devices,error,deviceChosen))
                {
                    projectDevicesChanged=rollbackState&&(engine.serialiseDeviceState().isNotEmpty()!=rollbackState->deviceChosen
                        ||project_audio_devices::fingerprint(engine.captureAudioDeviceConfiguration())
                            !=project_audio_devices::fingerprint(rollbackState->snapshot.metadata["audioDevices"]));
                    endOpening(juce::String::fromUTF8("프로젝트 장치를 복원하지 못했습니다: ")+error);return;
                }
                pending->awaitingDevices=true;deviceWaitDeadlineMs=juce::Time::getMillisecondCounterHiRes()+15000.0;startTimer(30);
                setStatus(juce::String::fromUTF8("프로젝트에 저장된 오디오 장치를 복원하는 중…"));return;
            }
            preparePendingGraph();
            return;
        }
        if(!saving)
        {
            afterSuccessfulSave={};endOpening(juce::String::fromUTF8("프로젝트 실패: ")+error);pollDirty();return;
        }
        projectBusy=false;pollDirty();
        if(saving&&saveOperation)
        {
            if(ok){projectState.saveSucceeded(*saveOperation,file.getFullPathName().toStdString());stateStoreRef.rememberProjectFile(file);}
            else projectState.saveFailed(*saveOperation);
            saveOperation.reset();
        }

        setStatus(ok ? juce::String::fromUTF8("프로젝트 저장 완료: ")+file.getFileName() : juce::String::fromUTF8("프로젝트 실패: ")+error);

        auto close=std::exchange(closeAfterSave,{});
        auto continuation=std::exchange(afterSuccessfulSave,{});
        if(ok&&close){confirmContinuation(std::move(close));return;}
        if(ok&&!projectState.dirty()&&continuation)continuation();
    }
    void preparePendingGraph()
    {
            if(!pending)return;
            if(pending->snapshot.spatialGraphFile==juce::File()&&!pending->snapshot.spatial->enabled)
            {
                pending->draftOnly=true;startTimer(30);
                setStatus(juce::String::fromUTF8("편집 가능한 프로젝트를 여는 중입니다. 출력 설정 후 적용하기 전까지 렌더러는 비활성 상태를 유지합니다."));
                return;
            }
            const auto token=projectGeneration->load();
            const juce::Component::SafePointer<Impl> safe(this);
            const int cell=pending->snapshot.xtc.artifacts.size()==5?(int)pending->snapshot.xtc.provenance.getProperty("activeCell",2):0;
            const auto preparedXtc=juce::isPositiveAndBelow(cell,(int)pending->prepared.size())?pending->prepared[(size_t)cell]:nullptr;
            const auto physicalXtc=preparedXtc&&preparedXtc->processor?preparedXtc->processor->rmsCoefficients():nullptr;
            setStatus(juce::String::fromUTF8("프로젝트 렌더러 필터를 준비하는 중입니다. 현재 오디오는 유지됩니다."));
            spatialSession.prepareProjectGraph(pending->snapshot.spatialGraphFile,*pending->snapshot.spatial,
                [safe,token](bool prepared,juce::String error)
                {
                    if(!safe||safe->projectGeneration->load()!=token)return;
                    if(!prepared){safe->afterSuccessfulSave={};safe->endOpening(juce::String::fromUTF8("프로젝트를 열지 못했습니다: ")+error);return;}
                    safe->projectGraph=safe->spatialSession.takePreparedProjectGraph();safe->startTimer(30);
                    safe->setStatus(juce::String::fromUTF8("프로젝트 준비 완료. 저장된 장치와 현재 전환이 완료되기를 기다립니다."));
                },pending->snapshot.extractedAssets,physicalXtc);
    }
    void bindInstalledProject(const juce::File& file)
    {
        if(file==juce::File())projectState.newUntitled();
        else {projectState.markLoaded(file.getFullPathName().toStdString());stateStoreRef.rememberProjectFile(file);}
        projectDevicesChanged=false;
        persistCurrentDevices();
    }
    void finishInstalledProject(Pending& p,bool edited,juce::String status)
    {
        auto savedDraft=std::move(p.snapshot.spatialDraft);
        const bool resumePreparation=p.snapshot.resumeSpatialPreparation;
        // Unlocking synchronises the playback destination and can itself stage
        // a renderer draft. Only edits made before that sync supersede the file.
        const bool spatialEdited=edited&&(spatialSession.editRevision()!=expectedSpatialRevision
            ||spatialSession.isPluginStateCapturePending());
        bindInstalledProject(p.file);
        if(edited)projectState.markEdited();
        markBaseline();
        const juce::Component::SafePointer<Impl> safe(this);
        const auto project=workspace->replacementGeneration();
        endOpening(std::move(status));
        if(safe&&savedDraft&&!spatialEdited&&workspace->replacementGeneration()==project)
            spatialSession.restoreProjectDraft(*savedDraft,resumePreparation);
    }
    void timerCallback() override
    {
        if(pendingRollbackStatus.isNotEmpty())
        {auto status=std::exchange(pendingRollbackStatus,{});restorePreviousProject(std::move(status));return;}
        if(!pending)
        {
            if(queuedSave!=juce::File())
            {const auto file=std::exchange(queuedSave,{});projectBusy=false;saveOperation.reset();startJob(true,file,{},std::exchange(queuedOverwrite,false));return;}
            if(queuedFresh){auto fresh=std::move(queuedFresh);queuedFresh.reset();projectBusy=false;startJob(false,{},std::move(fresh));return;}
            if(queuedOpen!=juce::File()){const auto file=std::exchange(queuedOpen,{});projectBusy=false;startJob(false,file);return;}
            pollDirty();return;
        }
        if(pending->awaitingDevices)
        {
            if(workspace->changeRevision()!=pending->expectedRevision||spatialSession.editRevision()!=expectedSpatialRevision)
            {endOpening(juce::String::fromUTF8("장치 복원 중 설정이 변경되어 프로젝트 작업을 취소했습니다."));return;}
            if(!engine.isRoutingRestoreReady())
            {
                if(juce::Time::getMillisecondCounterHiRes()>=deviceWaitDeadlineMs)
                    endOpening(juce::String::fromUTF8("저장된 장치가 15초 안에 준비되지 않아 프로젝트를 열지 못했습니다. 장치 설정에서 입력·출력을 확인하세요."));
                return;
            }
            deviceWaitDeadlineMs=0;
            pending->awaitingDevices=false;
            expectedRoutingRevision=engine.getRoutingRevision();expectedPlantRevision=engine.getOutputPlantRevision();
            preparePendingGraph();return;
        }
        if(!projectGraph&&!pending->draftOnly)return;
        auto& p=*pending;
        // The accepted startup graph may finish calibration while a Project is
        // being read. Keep that derived reduction in the rollback snapshot too.
        acceptAutomaticInputClamp(!p.installed);
        if(p.installed) {
            if(engine.getRoutingRevision()!=expectedRoutingRevision || process.systemPresetStateStamp()!=expectedXtcStamp
                ||spatialSession.editRevision()!=expectedSpatialRevision||spatialSession.isPluginStateCapturePending()
                || workspace->changeRevision()!=p.expectedRevision) {
                // Runtime fault reclamation may retain the accepted audio, but
                // document rollback must never overwrite a newer edit/job.
                engine.reclaimSpatialTransition();
                juce::StringArray changes;
                if(engine.getRoutingRevision()!=expectedRoutingRevision)changes.add(juce::String::fromUTF8("라우팅"));
                if(process.systemPresetStateStamp()!=expectedXtcStamp)changes.add("XTC");
                if(spatialSession.editRevision()!=expectedSpatialRevision)changes.add(juce::String::fromUTF8("공간 처리 설정"));
                if(spatialSession.isPluginStateCapturePending())changes.add(juce::String::fromUTF8("플러그인 상태"));
                if(workspace->changeRevision()!=p.expectedRevision)changes.add(juce::String::fromUTF8("실내 보정"));
                // Routing, measurements and workspace already belong to the
                // opened document, even if no device change was necessary.
                finishInstalledProject(p,true,juce::String::fromUTF8("적용 중 프로젝트가 변경되었습니다 (")+changes.joinIntoString(", ")+juce::String::fromUTF8("). 현재 설정은 수정된 상태로 유지합니다."));return;
            }
            engine.reclaimSpatialTransition();
            if(engine.getSpatialFault()!=0||engine.getOutputMatrixFault()!=0)
            {restorePreviousProject(juce::String::fromUTF8("새 공간 처리 실행에 실패하여 이전 프로젝트를 복원했습니다."));return;}
            if(p.cancelRequested||juce::Time::getMillisecondCounterHiRes()>=p.settleDeadlineMs)
            {
                restorePreviousProject(juce::String::fromUTF8(p.cancelRequested
                    ?"프로젝트 열기를 취소하고 이전 프로젝트를 복원했습니다."
                    :"오디오 준비 시간이 초과되어 이전 프로젝트를 복원했습니다. 출력 장치를 확인하세요."));
                return;
            }
            engine.reclaimCompletedRoutingTransitions();
            if(p.geometry!=engine.getRoutingRestoreGeneration()) {
                p.geometry=engine.getRoutingRestoreGeneration(); p.warmupStart=engine.getProcessedOutputSamples();
            }
            if(!engine.isRoutingRestoreReady() || !project_audio_devices::matchesTopology(p.snapshot.expectedOutputTopologyIdentifier,engine.getOutputTopologyIdentifier())
                || engine.getProcessedOutputSamples()-p.warmupStart<p.warmupSamples) return;
            if(engine.getAcceptedSpatialState().graph!=projectGraph)return;
            engine.serviceFixedRmsCalibration();
            acceptAutomaticInputClamp(false);
            if(engine.isFixedRmsCalibrationPending())return;
            if(projectGraph)
            {
                const auto& gainPolicy=projectGraph->design().configuration;
                if(gainPolicy.enabled&&gainPolicy.fixedRmsGain&&!engine.hasInputCeiling()&&!engine.hasSilentRmsReference())
                {restorePreviousProject(juce::String::fromUTF8("프로젝트의 출력 레벨 보상을 계산하지 못해 이전 프로젝트를 복원했습니다. 라우팅과 필터를 확인하세요."));return;}
            }
            finishInstalledProject(p,false,p.file==juce::File()?juce::String::fromUTF8("새 프로젝트가 준비되었습니다."):juce::String::fromUTF8("프로젝트 열기 완료: ")+p.file.getFileName());
            return;
        }
        if(workspace->changeRevision()!=p.expectedRevision || engine.getOutputPlantRevision()!=expectedPlantRevision || engine.getRoutingRevision()!=expectedRoutingRevision) {
            endOpening(juce::String::fromUTF8("현재 시스템이 변경되어 프로젝트 작업을 취소했습니다."));return;
        }
        if(process.systemPresetStateStamp()!=expectedXtcStamp) {
            endOpening(juce::String::fromUTF8("불러오는 중 XTC가 변경되어 프로젝트 작업을 취소했습니다."));return;
        }
        if(spatialSession.editRevision()!=expectedSpatialRevision||spatialSession.isPluginStateCapturePending())
        {endOpening(juce::String::fromUTF8("공간 처리 설정이 변경되어 프로젝트 작업을 취소했습니다."));return;}
        if(engine.getMeasurementSession().isMeasurementWorkflowBusy() || !engine.isRoutingRestoreReady()
           || !project_audio_devices::matchesTopology(p.snapshot.expectedOutputTopologyIdentifier,engine.getOutputTopologyIdentifier())
           || engine.getActiveOutputChannelCount()!=(int)p.snapshot.routing.outputChannels.size()
           || engine.getActiveInputChannelCount()!=(int)p.snapshot.routing.inputChannels.size()
           || (int)engine.getInputSourceMode()!=(int)p.snapshot.metadata.getProperty("inputSourceMode",(int)engine.getInputSourceMode())
           || (engine.getInputSourceMode()==ProcessorInputSourceMode::wasapiSystemLoopback&&engine.getLoopbackDeviceId()!=p.snapshot.metadata.getProperty("loopbackDeviceId",engine.getLoopbackDeviceId()).toString())
           || (engine.getInputSourceMode()==ProcessorInputSourceMode::wasapiPhysicalInput&&engine.getPhysicalCaptureDeviceId()!=p.snapshot.metadata.getProperty("physicalCaptureDeviceId",engine.getPhysicalCaptureDeviceId()).toString())) {
            engine.setSystemPresetMuted(false);
            juce::StringArray reasons;
            if(engine.getMeasurementSession().isMeasurementWorkflowBusy())reasons.add(juce::String::fromUTF8("진행 중인 측정을 완료하세요"));
            if(!engine.isRoutingRestoreReady())reasons.add(juce::String::fromUTF8("현재 출력 전환이 완료되어야 합니다"));
            if(!project_audio_devices::matchesTopology(p.snapshot.expectedOutputTopologyIdentifier,engine.getOutputTopologyIdentifier()))
                reasons.add(juce::String::fromUTF8("설정에서 프로젝트에 저장된 출력 장치와 배치를 선택하세요"));
            if(engine.getActiveOutputChannelCount()!=(int)p.snapshot.routing.outputChannels.size())
                reasons.add(juce::String::fromUTF8("출력 채널: 저장된 수 ")+juce::String((int)p.snapshot.routing.outputChannels.size())+juce::String::fromUTF8(", 현재 수 ")+juce::String(engine.getActiveOutputChannelCount()));
            if(engine.getActiveInputChannelCount()!=(int)p.snapshot.routing.inputChannels.size())
                reasons.add(juce::String::fromUTF8("입력 채널: 저장된 수 ")+juce::String((int)p.snapshot.routing.inputChannels.size())+juce::String::fromUTF8(", 현재 수 ")+juce::String(engine.getActiveInputChannelCount()));
            if((int)engine.getInputSourceMode()!=(int)p.snapshot.metadata.getProperty("inputSourceMode",(int)engine.getInputSourceMode()))
                reasons.add(juce::String::fromUTF8("설정에서 프로젝트에 저장된 입력 종류를 선택하세요"));
            else if(engine.getInputSourceMode()==ProcessorInputSourceMode::wasapiSystemLoopback
                &&engine.getLoopbackDeviceId()!=p.snapshot.metadata.getProperty("loopbackDeviceId",engine.getLoopbackDeviceId()).toString())
                reasons.add(juce::String::fromUTF8("설정에서 프로젝트에 저장된 루프백 소스를 선택하세요"));
            else if(engine.getInputSourceMode()==ProcessorInputSourceMode::wasapiPhysicalInput
                &&engine.getPhysicalCaptureDeviceId()!=p.snapshot.metadata.getProperty("physicalCaptureDeviceId",engine.getPhysicalCaptureDeviceId()).toString())
                reasons.add(juce::String::fromUTF8("설정에서 프로젝트에 저장된 물리 입력 장치를 선택하세요"));
            setStatus(juce::String::fromUTF8("프로젝트 준비 완료, 미적용: ")+reasons.joinIntoString("; ")+juce::String::fromUTF8(". 현재 재생을 유지합니다. 현재 프로젝트에서 계속 작업하려면 취소를 선택하세요.")); return;
        }
        engine.setSystemPresetMuted(true);
        if(!engine.isSystemPresetMuteSettled()) return;
        // Device geometry changes invalidate prepared convolvers, never the saved taps.
        for(size_t i=0;i<p.prepared.size();++i)
            if(!p.prepared[i] || p.prepared[i]->geometryRevision!=engine.getRoutingRestoreGeneration())
                p.prepared[i]=engine.prepareStaticFilterInstall(p.snapshot.xtc.artifacts[i].filters);
        for(const auto& runtime:p.prepared) if(!runtime || !runtime->isValid() || runtime->geometryRevision!=engine.getRoutingRestoreGeneration()) {
            engine.setSystemPresetMuted(false); setStatus(juce::String::fromUTF8("장치 변경 후 프로젝트 준비에 실패했습니다. 취소한 후 프로젝트를 다시 여세요.")); return;
        }
        AudioEngine::shareTrackingRmsReference(p.prepared);
        int cell=p.snapshot.xtc.artifacts.size()==5 ? (int)p.snapshot.xtc.provenance.getProperty("activeCell",2) : 0;
        auto prepared=p.prepared.empty() ? std::shared_ptr<AudioEngine::PreparedStaticFilterInstall>() : p.prepared[(size_t)cell];
        juce::String error;
        engine.reclaimSpatialTransition();
        if(!engine.setRoutingState(p.snapshot.routing,error,prepared,!p.snapshot.xtc.enabled,projectGraph,p.draftOnly)) {
            if(error.containsIgnoreCase("transition") || error.containsIgnoreCase("changed")) {
                setStatus(juce::String::fromUTF8("프로젝트 대기 중: ")+error); return;
            }
            endOpening(juce::String::fromUTF8("프로젝트를 적용하지 못했습니다: ")+error);return;
        }
        // Routing/graph publication may already notify settings owners, even
        // when a later installation step rolls back. Those owners and restart
        // store paths rather than this lease, so published assets must persist.
        if(p.snapshot.extractedAssets)p.snapshot.extractedAssets->retainForPersistence();
        if(!spatialSession.installProjectGraph(projectGraph,*p.snapshot.spatial,error))
        {restorePreviousProject(juce::String::fromUTF8("프로젝트 공간 처리 적용에 실패하여 이전 프로젝트를 복원했습니다: ")+error);return;}
        if(!process.restoreSystemPresetXtc(p.snapshot.xtc,p.prepared,error,true)) {
            restorePreviousProject(juce::String::fromUTF8("프로젝트 XTC 복원에 실패하여 이전 프로젝트를 복원했습니다: ")+error);return;
        }
        process.restoreProjectMeasurement(projectMeasurement,projectTracking);
        if(!workspace->replaceSnapshotIfUnchanged(p.snapshot.roomCorrection,p.expectedRevision,error)) {
            restorePreviousProject(juce::String::fromUTF8("적용 중 프로젝트 작업 공간이 변경되어 이전 프로젝트를 복원했습니다: ")+error);return;
        }
        workspace->restoreRuntimeSnapshots(p.snapshot.appliedRoomCorrection,p.snapshot.verificationRoomCorrection,
            p.snapshot.metadata.getProperty("appliedRevision",{}).toString());
        if(controller.restorePlaybackOutputs)controller.restorePlaybackOutputs(p.snapshot);
        routingRef.adoptSystemPresetRouting();
        if(controller.onRoutingInstalled)controller.onRoutingInstalled();
        expectedRoutingRevision=engine.getRoutingRevision();
        expectedXtcStamp=process.systemPresetStateStamp();
        expectedSpatialRevision=spatialSession.editRevision();
        p.expectedRevision=workspace->changeRevision();
        p.installed=true;
        p.settleDeadlineMs=juce::Time::getMillisecondCounterHiRes()+controller.settleTimeoutMs;
        double maxDelay=0.0; for(const auto& output:p.snapshot.routing.outputChannels) maxDelay=std::max(maxDelay,output.dsp.delayMs);
        p.warmupStart=engine.getProcessedOutputSamples();
        p.warmupSamples=(std::uint64_t)std::ceil((maxDelay+250.0)*48.0);
        p.geometry=engine.getRoutingRestoreGeneration();
        setStatus(juce::String::fromUTF8("프로젝트 적용 완료. 페이드 인 전에 저장된 필터를 준비하는 중…"));
    }
    ProjectController& controller;
    std::shared_ptr<measurements::RoomCorrectionWorkspace> workspace;
    AppStateStore& stateStoreRef;
    AudioEngine& engine;
    RoutingComponent& routingRef;
    MainComponent& process;
    SpatialSession& spatialSession;
    juce::Component::SafePointer<ProjectComponent> projectUi;
    ProjectState projectState;
    std::optional<ProjectState::SaveOperation> saveOperation;
    std::function<void()> afterSuccessfulSave;
    std::function<void()> closeAfterSave;
    std::function<void()> closeAfterOpening;
    bool projectBusy=false,documentEditingLocked=false,preparingSaveDialog=false,projectDevicesChanged=false;
    const juce::File defaultSaveDirectory;
    juce::String projectStatus,observedXtc,observedRoutingContent,observedDevices,pendingRollbackStatus;
    juce::var observedSpatialContent;
    double observedInputVolumeDb=0;
    std::uint64_t observedRouting=0,observedWorkspace=0,observedSpatial=0,expectedSpatialRevision=0,observedPlayback=0;
    std::shared_ptr<spatial::SpatialGraph> projectGraph;
    std::shared_ptr<BrirData> projectMeasurement;
    std::shared_ptr<HeadTrackedBrirBundle> projectTracking;
    std::shared_ptr<Rollback> rollbackState;
    juce::File queuedOpen,queuedSave;
    bool queuedOverwrite=false;
    double deviceWaitDeadlineMs=0,captureWaitDeadlineMs=0,rollbackDeadlineMs=0;
    std::optional<Preset> queuedFresh;
    juce::String expectedXtcStamp;
    std::unique_ptr<juce::FileChooser> projectChooser;
    juce::ScopedMessageBox overwritePrompt;
    juce::ThreadPool projectPool{1};
    std::shared_ptr<std::atomic<std::uint64_t>> projectGeneration=std::make_shared<std::atomic<std::uint64_t>>(0);
    std::optional<Pending> pending;
    std::uint64_t expectedPlantRevision=0,expectedRoutingRevision=0;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(Impl)
};

ProjectController::ProjectController(AppStateStore& stateStore, AudioEngine& engine,
                                     RoutingComponent& routing, MainComponent& process,
                                     SpatialSession& spatial,
                                     std::shared_ptr<measurements::RoomCorrectionWorkspace> workspace,
                                     ProjectComponent& page)
    : impl(std::make_unique<Impl>(*this,stateStore,engine,routing,process,spatial,std::move(workspace),page))
{
}

ProjectController::~ProjectController() = default;

void ProjectController::openRecentProject()
{
    impl->openRecentProject();
}

void ProjectController::requestClose(std::function<void()> continuation)
{
    impl->requestClose(std::move(continuation));
}

void ProjectController::openProjectFile(const juce::File& file)
{
    if(file==juce::File())return;
    const juce::Component::SafePointer<Impl> safe(impl.get());
    impl->confirmContinuation([safe,file]{if(safe)safe->startJob(false,file);});
}

void ProjectController::saveProjectFile(const juce::File& file,bool allowOverwrite)
{
    if(file!=juce::File())impl->startJob(true,file,{},allowOverwrite&&file.existsAsFile());
}

void ProjectController::newProject()
{
    const juce::Component::SafePointer<Impl> safe(impl.get());
    impl->confirmContinuation([safe]{if(safe)safe->newProject();});
}

bool ProjectController::isBusy() const noexcept
{
    return impl->projectBusy||impl->pending.has_value();
}
void ProjectController::adoptPlaybackRuntimeRouting(){impl->adoptPlaybackRuntimeRouting();}

} // namespace xtc
