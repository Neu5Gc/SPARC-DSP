#include "StagedRoomCorrectionComponent.h"
#include "Persistence/AppStateStore.h"
#include "Ui/Routing/RoutingComponent.h"
#include "Ui/Routing/PlaybackOutputController.h"
#include "Audio/Engine/AudioEngine.h"
#include "Measurements/CorrectionFilterExporter.h"
#include "Ui/Common/MeasurementResultPlotModel.h"
#include "Routing/CorrectionEq.h"
#include "UiTheme.h"
#include <algorithm>
#include <cmath>
#include <utility>

namespace xtc {
namespace {
using namespace measurements;
class RcFunctionJob final : public juce::ThreadPoolJob {
public:
    explicit RcFunctionJob(std::function<void()> fn):juce::ThreadPoolJob("RC prediction"),action(std::move(fn)){}
    JobStatus runJob() override { action(); return jobHasFinished; }
private: std::function<void()> action;
};
juce::String predictionStamp(RoutingState state)
{
    for(auto& output:state.outputChannels) output.convolution={};
    return roomCorrectionPlantSignature(state);
}
void attachPrediction(RoomCorrectionStageResult& result,const RoutingState& route,const std::function<bool()>& cancelled)
{
    auto prediction=std::make_shared<RoomCorrectionPrediction>(predictRoomCorrectionMeasurement(result,route,cancelled));
    if(prediction->valid) {
        const auto feeds=resolveRoomCorrectionFeeds(route,result.feedSettings);
        result.frequenciesHz=prediction->frequenciesHz;
        const auto count=result.frequenciesHz.size();
        result.mainAverage.assign(count,{});
        result.integratedLfe.assign(count,{});
        result.combined.resize(count);
        for(auto& output:result.outputs) {
            const auto found=std::find_if(prediction->outputs.begin(),prediction->outputs.end(),[&](const auto& p){return p.programBusIndex==output.outputIndex;});
            if(found!=prediction->outputs.end()) {
                output.predicted.frequenciesHz=prediction->frequenciesHz;
                output.predicted.correctedComplex=found->complexResponse;
                const auto weight=feeds.outputs[(size_t)output.outputIndex].frontAverage();
                for(size_t i=0;i<count;++i) {
                    auto& value=output.predicted.correctedComplex[i];
                    value*=std::pow(10.0,result.microphoneCalibration.effectiveFrequencyCorrectionDbAt(prediction->frequenciesHz[i])/20.0);
                    if(output.measurement.outputRole==OutputRole::lfe)result.integratedLfe[i]+=weight*value;
                    else if(output.speakerPosition=="FL" || output.speakerPosition=="FR")result.mainAverage[i]+=.5*value;
                }
            }
        }
        for(size_t i=0;i<count;++i)result.combined[i]=result.mainAverage[i]+result.integratedLfe[i];
    }
    result.prediction=std::move(prediction);
}

juce::String plantSignature(RoutingState state)
{
    for(auto& output:state.outputChannels) { output.convolution={}; output.dsp.delayMs=0; }
    return roomCorrectionPlantSignature(state);
}
juce::String stageStamp(RoutingState route,AudioEngine& engine,bool withGain=true)
{
    if(!withGain)for(auto& output:route.outputChannels)output.dsp.gainDb=0;
    const auto f=room_ui::playbackFeeds(engine);
    return plantSignature(route)+"|"+engine.getOutputTopologyIdentifier()+"|"+juce::String((int)f.mode)
        +juce::String((int)f.redirectBass)+juce::String((int)f.sideFirst);
}
// Assets are extracted to a new folder on every open, so a saved stamp names the
// speaker response by content and never by path.
constexpr const char* contentStampPrefix="content-v1|";
juce::String savedStamp(RoutingState route,AudioEngine& engine)
{
    for(auto& output:route.outputChannels) {
        output.speakerCalibration.convolution.filePath.clear();
        output.trCalibration.convolution.filePath.clear();
    }
    return contentStampPrefix+stageStamp(route,engine)+"|"+engine.getPhysicalResponseCalibrationIdentity();
}
std::vector<double> mixDelays(const RoutingState& route)
{
    std::vector<double> result;
    // An installed request carries delays as JSON text, so the last digits can differ.
    for(const auto& output:route.outputChannels)result.push_back(std::round(output.dsp.delayMs*1.e6)/1.e6);
    return result;
}
juce::String stageName(RoomCorrectionStage stage)
{
    return stage==RoomCorrectionStage::crossover ? "Crossover" : stage==RoomCorrectionStage::correction ? "Correction" : "SUB integration";
}
juce::var settingsJson(const RoomCorrectionStageSettings& s,bool subReady,bool crossoverReady)
{
    auto* o=new juce::DynamicObject();
    o->setProperty("schema",1);o->setProperty("designPolicy","direct-common-hf-v3");o->setProperty("subReady",subReady);o->setProperty("crossoverReady",crossoverReady);
    o->setProperty("commonDirectHF",s.useCommonDirectSoundHighFrequency);o->setProperty("target",s.targetLevelDb);o->setProperty("correctionTarget",s.fullRangeTarget.targetLevelDb);
    o->setProperty("frequency",s.crossover.crossoverFrequencyHz);o->setProperty("order",s.crossover.linkwitzRileyOrder);
    o->setProperty("search",s.alignment.searchRangeMs);
    o->setProperty("low",s.crossover.correctionLowHz);o->setProperty("high",s.crossover.correctionHighHz);o->setProperty("boost",s.crossover.maximumBoostDb);
    o->setProperty("fullLow",s.correction.correctionLowHz);o->setProperty("fullHigh",s.correction.correctionHighHz);o->setProperty("fullBoost",s.correction.maximumBoostDb);
    return juce::var(o);
}
}

class RoomCorrectionStageJob final : public juce::ThreadPoolJob {
public:
    RoomCorrectionStageJob(RoomCorrectionStageSession& s,RoomCorrectionStage mode,
        RoomCorrectionWorkspace::Snapshot input,RoutingState routingToUse)
        :juce::ThreadPoolJob("Room correction stage"),owner(&s),latest(s.generation),id(s.generation->load()),
         stage(mode),snapshot(std::move(input)),route(std::move(routingToUse)),settings(s.settings),
         previous(s.crossover),integrated(s.subs),signature(stageStamp(route,s.engine)) {}
    JobStatus runJob() override {
        const auto cancelled=[this]{return shouldExit() || latest->load()!=id;};
        RoomCorrectionStageResult result;auto cross=previous;
        try {
            const auto& paths=snapshot.measurements.pathsInDisplayOrder();
            if(stage==RoomCorrectionStage::subIntegration)
                result=designRoomCorrectionSubIntegration(paths,route,settings,cancelled,&snapshot.microphoneCalibration);
            else {
                if(!integrated && std::count_if(route.outputChannels.begin(),route.outputChannels.end(),[](const auto& o){return o.role==OutputRole::lfe;})>1)
                    integrated=std::make_shared<RoomCorrectionStageResult>(designRoomCorrectionSubIntegration(paths,route,settings,cancelled,&snapshot.microphoneCalibration));
                if(integrated && !integrated->valid)result.error=integrated->error;
                else {
                    if(stage==RoomCorrectionStage::crossover || !cross)
                        cross=std::make_shared<RoomCorrectionStageResult>(designRoomCorrectionCrossover(paths,route,settings,cancelled,&snapshot.microphoneCalibration,integrated.get()));
                    if(stage==RoomCorrectionStage::crossover || !cross->valid)result=*cross;
                    else {
                        auto current=std::make_shared<RoomCorrectionStageResult>(*cross);
                        for(auto& output:current->outputs) if(juce::isPositiveAndBelow(output.outputIndex,(int)route.outputChannels.size()))
                            output.mixDelayMs=route.outputChannels[(size_t)output.outputIndex].dsp.delayMs;
                        attachPrediction(*current,route,cancelled);
                        cross=std::move(current);
                        result=designRoomCorrectionFullCorrection(*cross,route,settings,cancelled,&snapshot.microphoneCalibration);
                    }
                }
            }
            if(result.valid && !cancelled()) {
                auto predictionRoute=route;
                for(const auto& output:result.outputs) predictionRoute.outputChannels[(size_t)output.outputIndex].dsp.delayMs=output.mixDelayMs;
                attachPrediction(result,predictionRoute,cancelled);
                if(!result.prediction->valid) { result.valid=false; result.error=result.prediction->error; }
            }
        }catch(const std::exception& e){result.valid=false;result.error="Filter generation failed: "+juce::String(e.what());}
         catch(...){result.valid=false;result.error="Filter generation failed unexpectedly.";}
        if(cancelled())return jobHasFinished;
        juce::MessageManager::callAsync([weak=owner,id=id,revision=snapshot.measurementContextRevision,stamp=signature,delayStamp=predictionStamp(route),stage=stage,
            result=std::move(result),cross=std::move(cross)]()mutable{
            if(weak)weak->finish(id,revision,stamp,delayStamp,stage,std::move(result),std::move(cross));
        });
        return jobHasFinished;
    }
private:
    juce::WeakReference<RoomCorrectionStageSession> owner;
    std::shared_ptr<std::atomic<std::uint64_t>> latest;
    std::uint64_t id;RoomCorrectionStage stage;
    RoomCorrectionWorkspace::Snapshot snapshot;RoutingState route;
    RoomCorrectionStageSettings settings;
    std::shared_ptr<const RoomCorrectionStageResult> previous,integrated;
    juce::String signature;
};
RoomCorrectionStageSession::RoomCorrectionStageSession(AppStateStore& stateStore,std::shared_ptr<RoomCorrectionWorkspace> w,RoutingComponent& r,AudioEngine& e)
    :workspace(std::move(w)),routing(r),engine(e),store(stateStore)
{
    contextRevision=workspace->snapshot().measurementContextRevision;
    replacementGeneration=workspace->replacementGeneration();loadRecipe();
    lastRoutingSignature=stageStamp(plannedRouting(),engine);
    lastSignatureWithoutGain=stageStamp(plannedRouting(),engine,false);
    calibration=workspace->microphoneCalibration();observedChangeRevision=workspace->changeRevision();
    workspace->addChangeListener(this);routing.addChangeListener(this);engine.addChangeListener(this);
}
RoomCorrectionStageSession::~RoomCorrectionStageSession()
{
    workspace->removeChangeListener(this);routing.removeChangeListener(this);engine.removeChangeListener(this);
    ++*generation;pool.removeAllJobs(true,5000);
}
void RoomCorrectionStageSession::publish(){++displayRevision;sendChangeMessage();}
void RoomCorrectionStageSession::saveRecipe()
{
    // Readiness belongs to the last observed outputs. An edit that is not observed yet must not inherit it.
    const auto route=plannedRouting();
    const bool observed=stageStamp(route,engine)==lastRoutingSignature;
    auto recipe=settingsJson(settings,observed && subRecipeReady,observed && crossoverRecipeReady);
    recipe.getDynamicObject()->setProperty("plant",savedStamp(route,engine));
    workspace->setStagedWorkflow(recipe);
}
bool RoomCorrectionStageSession::stampMatches(const juce::String& saved) const
{
    const auto route=plannedRouting();
    if(saved.startsWith(contentStampPrefix))return saved==savedStamp(route,engine);
    const auto live=stageStamp(route,engine);
    if(saved==live)return true;
    // Recipes were first saved without a stamp. Later stamps hashed the asset paths, so a moved speaker response
    // FIR hides whether anything else changed. Accept both only while the measurements still fit these outputs.
    if(saved.isNotEmpty() && (saved.fromFirstOccurrenceOf("|",false,false)!=live.fromFirstOccurrenceOf("|",false,false)
        || std::none_of(route.outputChannels.begin(),route.outputChannels.end(),[](const auto& output){
            return output.speakerCalibration.convolution.filePath.isNotEmpty() || output.trCalibration.convolution.filePath.isNotEmpty();})))
        return false;
    std::vector<OutputRole> roles;
    for(const auto& output:route.outputChannels)roles.push_back(output.role);
    const auto topology=engine.getOutputTopologyIdentifier();
    bool measured=false;
    for(size_t i=0;i<roles.size();++i)if(roles[i]==OutputRole::speaker || roles[i]==OutputRole::lfe){
        const auto* p=workspace->measurementResults().findPath({{MeasurementTargetDomain::hardwareOutput,(int)i},MeasurementReceiverRole::omnidirectionalMicrophone});
        if(!p || p->capturedOutputRoles!=roles || p->measurementPositionId!=workspace->measurementPositionId()
            || (p->capturedTopologyIdentifier.isNotEmpty() && p->capturedTopologyIdentifier!=topology)
            || !responseCalibrationMatches(p->responseCalibrationIdentity,engine.getPhysicalResponseCalibrationIdentity()))return false;
        measured=true;
    }
    return measured;
}
void RoomCorrectionStageSession::restoreReadiness()
{
    const auto recipe=workspace->getStagedWorkflow();
    const auto* p=recipe.getDynamicObject();
    const bool same=p && p->getProperty("designPolicy").toString()=="direct-common-hf-v3"
        && stampMatches(p->getProperty("plant").toString());
    subRecipeReady=same && (bool)p->getProperty("subReady");
    crossoverRecipeReady=same && (bool)p->getProperty("crossoverReady");
}
void RoomCorrectionStageSession::loadRecipe()
{
    settings=RoomCorrectionStageSettings{};
    settings.useCommonDirectSoundHighFrequency=true;
    settings.alignment.searchRangeMs=100;
    settings.crossover.maximumBoostDb=settings.correction.maximumBoostDb=3;
    settings.fullRangeTarget=TargetCurveModel::makeFlat();
    settings.feeds=room_ui::playbackFeeds(engine);
    awaitingTarget=false;
    subRecipeReady=crossoverRecipeReady=false;
    status.clear();
    if(auto* p=workspace->getStagedWorkflow().getDynamicObject()){
        auto read=[&](const char* key,double fallback,double lo,double hi){auto v=p->hasProperty(key)?(double)p->getProperty(key):fallback;return std::isfinite(v)?juce::jlimit(lo,hi,v):fallback;};
        settings.targetLevelDb=read("target",-30,-120,30);settings.fullRangeTarget.targetLevelDb=read("correctionTarget",settings.targetLevelDb,-120,30);
        // Without a stamp, generating the crossover used to copy its level, so an unfinished recipe holds an outdated one.
        if(!p->hasProperty("plant") && !(bool)p->getProperty("crossoverReady"))settings.fullRangeTarget.targetLevelDb=settings.targetLevelDb;
        settings.crossover.crossoverFrequencyHz=read("frequency",80,20,1000);settings.crossover.linkwitzRileyOrder=(int)read("order",4,2,8);
        if(settings.crossover.linkwitzRileyOrder%2)settings.crossover.linkwitzRileyOrder=4;
        settings.alignment.searchRangeMs=read("search",100,5,250);
        settings.crossover.correctionLowHz=read("low",40,10,20000);settings.crossover.correctionHighHz=read("high",160,20,21600);settings.crossover.maximumBoostDb=read("boost",3,0,12);
        settings.correction.correctionLowHz=read("fullLow",20,10,20000);settings.correction.correctionHighHz=read("fullHigh",20000,20,21600);settings.correction.maximumBoostDb=read("fullBoost",3,0,12);
        restoreReadiness();
    }else{
        awaitingTarget=!workspace->hasInitialisedTargetCurve();
        settings.targetLevelDb=workspace->hasInitialisedTargetCurve()?workspace->sharedTargetCurve().targetLevelDb:-30;
        settings.fullRangeTarget.targetLevelDb=settings.targetLevelDb;
    }
    lastCrossoverLevelDb=(float)settings.targetLevelDb;
}
void RoomCorrectionStageSession::changeListenerCallback(juce::ChangeBroadcaster*)
{
    feedback.refresh();
    releaseCutsOfRemovedFilters();
    followOutputGains();
    const auto replacement=workspace->replacementGeneration();
    const bool replaced=replacement!=replacementGeneration;
    const auto context=workspace->measurementRevision();
    const auto change=workspace->changeRevision();
    const auto liveRoute=plannedRouting();
    const auto signature=stageStamp(liveRoute,engine);
    auto delays=mixDelays(liveRoute);
    const bool delayChanged=delays!=displayedDelays;displayedDelays=std::move(delays);
    if(!delayChanged && replacement==replacementGeneration && context==contextRevision && signature==lastRoutingSignature && change==observedChangeRevision)return;
    observedChangeRevision=change;
    const bool calibrationChanged=calibration!=workspace->microphoneCalibration();
    calibration=workspace->microphoneCalibration();
    const bool hadRecipe=subRecipeReady || crossoverRecipeReady;
    const bool measurementsChanged=context!=contextRevision || calibrationChanged;
    bool gainOnly=false;
    if(replaced || measurementsChanged){
        ++*generation;busy=false;subs.reset();crossover.reset();correction.reset();
        subSignature.clear();crossoverSignature.clear();correctionSignature.clear();
        subRecipeReady=false;crossoverRecipeReady=false;
        if(replaced || (!workspace->hasInitialisedTargetCurve() && workspace->getStagedWorkflow().isVoid()))loadRecipe();
        else status.clear();
        replacementGeneration=replacement;contextRevision=context;
    }
    if(signature!=lastRoutingSignature){
        const auto withoutGain=stageStamp(liveRoute,engine,false);
        gainOnly=!replaced && withoutGain==lastSignatureWithoutGain;
        ++*generation;busy=false;lastRoutingSignature=signature;lastSignatureWithoutGain=withoutGain;
        settings.feeds=room_ui::playbackFeeds(engine);
        if(!replaced) {
            subRecipeReady=crossoverRecipeReady=false;
            if(hadRecipe)status=juce::String::fromUTF8("출력 설정이 바뀌었습니다. 보정 단계를 다시 생성하세요.");
            // A gain edit keeps the outdated curves as a preview at the new gain. They cannot be applied.
            if(!gainOnly){subs.reset();crossover.reset();correction.reset();}
            // While a project opens, its scene can become the accepted one after the workspace is replaced.
            if(!hadRecipe && !measurementsChanged)restoreReadiness();
        }
    }
    if(!replaced && (hadRecipe || measurementsChanged) && !subRecipeReady && !crossoverRecipeReady){
        const auto recipe=workspace->getStagedWorkflow();
        if(recipe.isObject() && ((bool)recipe["subReady"] || (bool)recipe["crossoverReady"]))saveRecipe();
    }
    if(awaitingTarget && workspace->hasInitialisedTargetCurve()) {
        settings.targetLevelDb=settings.fullRangeTarget.targetLevelDb=workspace->sharedTargetCurve().targetLevelDb;
        lastCrossoverLevelDb=(float)settings.targetLevelDb;
        awaitingTarget=false;
    }
    if((delayChanged || gainOnly) && (subs || crossover || correction)) {
        if(busy) { ++*generation; busy=false; status="Output delay changed during calculation. Generate again."; }
        refreshPrediction();
    }
    publish();
}
RoutingState RoomCorrectionStageSession::plannedRouting()const{return workspace->withUserGains(engine.getRoutingState());}
void RoomCorrectionStageSession::releaseCutsOfRemovedFilters()
{
    // Includes edits that still wait for a crossfade, so a gain the user just set is not replaced.
    const auto route=routing.editedRoutingState();
    std::vector<bool> filtered;
    for(const auto& output:route.outputChannels)filtered.push_back(output.convolution.mode!=InputConvolutionMode::off);
    const auto before=std::exchange(filteredOutputs,filtered);
    if(workspace->replacementGeneration()!=replacementGeneration)return;
    const auto user=workspace->withUserGains(route);
    for(size_t i=0;i<filtered.size();++i) {
        const auto gain=user.outputChannels[i].dsp.gainDb;
        if(filtered[i] || gain==route.outputChannels[i].dsp.gainDb || routing.isHardwareOutputMatrixOwned((int)i))continue;
        // Apply and removal may share one asynchronous change notification.
        if((before.size()!=filtered.size() || !before[i]) && !workspace->hasUnobservedFilter((int)i))continue;
        // The cut made room for the FIR that is gone now. One try per removal: a refused edit must not repeat.
        routing.editOutputLive((int)i,false,gain);
        status=juce::String::fromUTF8("보정을 제거한 출력 ")+juce::String((int)i+1)+juce::String::fromUTF8(" 게인을 보정 전 값 ")
            +juce::String(gain,2)+juce::String::fromUTF8(" dB로 되돌렸습니다.");
        publish();
    }
}
void RoomCorrectionStageSession::followOutputGains()
{
    // Only installed gains count here: an edit that is refused later has not changed the output.
    const auto* outputs=routing.playbackOutputs;
    const bool stored=outputs && outputs->showsStoredRouting();
    // While a project or another output type is being installed, the engine does not hold the outputs of this workspace.
    if(outputs && !stored && !outputs->selectedRoutingInstalled())return;
    const auto route=stored?routing.editedRoutingState():engine.getRoutingState();
    std::vector<bool> hidden;
    for(int i=0;i<(int)route.outputChannels.size();++i)hidden.push_back(routing.isHardwareOutputMatrixOwned(i));
    workspace->followOutputGains(route,hidden);
}
int RoomCorrectionStageSession::subCount()const{auto r=plannedRouting();return(int)std::count_if(r.outputChannels.begin(),r.outputChannels.end(),[](const auto& o){return o.role==OutputRole::lfe;});}
std::shared_ptr<const RoomCorrectionStageResult> RoomCorrectionStageSession::result(RoomCorrectionStage stage)const{
    return stage==RoomCorrectionStage::crossover?crossover:stage==RoomCorrectionStage::correction?correction:subs;
}
bool RoomCorrectionStageSession::isCurrent(RoomCorrectionStage stage)const{
    auto r=result(stage);if(!r || !r->valid || !r->matchesIntegration(settings) || r->microphoneCalibration!=workspace->microphoneCalibration() || contextRevision!=workspace->measurementRevision())return false;
    return(stage==RoomCorrectionStage::crossover?crossoverSignature:stage==RoomCorrectionStage::correction?correctionSignature:subSignature)==(stageStamp(plannedRouting(),engine));
}
FractionalOctaveSmoothingMode RoomCorrectionStageSession::displaySmoothing() const
{
    return store.loadRoomCorrectionDisplaySmoothing();
}
void RoomCorrectionStageSession::setDisplaySmoothing(FractionalOctaveSmoothingMode mode)
{
    if (mode == displaySmoothing()) return;
    store.deferRoomCorrectionDisplaySmoothing(mode);
    ++displayRevision;
    sendChangeMessage(); // Display-only: never invalidate filters or save a design recipe.
}

bool RoomCorrectionStageSession::isPredictionCurrent()const
{
    if(!isCurrent(RoomCorrectionStage::correction) || !correction->prediction || !correction->prediction->valid)return false;
    const auto route = plannedRouting();
    // A gain edit re-renders the preview without changing the original design stamp.
    // Undoing the edit can restore that stamp even if the new render was cancelled.
    return predictedDelays == mixDelays (route)
        && std::all_of (correction->outputs.begin(), correction->outputs.end(), [&] (const auto& output)
        {
            return juce::isPositiveAndBelow (output.outputIndex, (int) route.outputChannels.size())
                && output.userGainDb == route.outputChannels[(size_t) output.outputIndex].dsp.gainDb;
        });
}
void RoomCorrectionStageSession::refreshPrediction()
{
    auto route=plannedRouting();
    const auto stamp=predictionStamp(route);
    const auto revision=workspace->measurementRevision();
    const auto id=++*generation;
    auto latest=generation;
    juce::WeakReference<RoomCorrectionStageSession> weak(this);
    busy=true;
    status="Updating full Channel + LFE prediction for current Output delays...";
    pool.addJob(new RcFunctionJob([source=correction,sourceCross=crossover,sourceSubs=subs,route=std::move(route),
                                   stamp,revision,id,latest,weak]()mutable{
        const auto cancelled=[&]{return latest->load()!=id;};
        bool valid=true;
        auto render=[&](auto& ptr){
            if(!ptr || cancelled())return;
            auto result=std::make_shared<RoomCorrectionStageResult>(*ptr);
            // Keep the calculated delays for Restore. Rendering reads absolute live delays and gains.
            attachPrediction(*result,route,cancelled);
            valid=valid && result->prediction->valid;
            for(auto& output:result->outputs)output.userGainDb=route.outputChannels[(size_t)output.outputIndex].dsp.gainDb;
            ptr=std::move(result);
        };
        try { render(source); render(sourceCross); render(sourceSubs); }
        catch(...) { valid=false; }
        if(cancelled())return;
        juce::MessageManager::callAsync([weak,id,stamp,revision,valid,delays=mixDelays(route),
            source=std::move(source),sourceCross=std::move(sourceCross),sourceSubs=std::move(sourceSubs)]{
            if(!weak || weak->generation->load()!=id)return;
            weak->busy=false;
            if(revision!=weak->workspace->measurementRevision() || stamp!=predictionStamp(weak->plannedRouting())
               || weak->lastRoutingSignature!=stageStamp(weak->plannedRouting(),weak->engine)) {
                weak->status="Output settings changed during prediction. Generate again.";weak->publish();return;
            }
            if(valid){
                weak->correction=source;weak->crossover=sourceCross;weak->subs=sourceSubs;
                weak->predictedDelays=delays;
            }
            if(weak->status=="Updating full Channel + LFE prediction for current Output delays...")
                weak->status=!valid ? "Prediction failed. Generate again before exporting."
                    : weak->isCurrent(RoomCorrectionStage::subIntegration) || weak->isCurrent(RoomCorrectionStage::crossover) || weak->isCurrent(RoomCorrectionStage::correction)
                        ? "Full prediction updated for current Output delays."
                        : "Output gain, EQ, layout or transport timing changed. Preview reflects current gain; generate the stage again before continuing.";
            weak->publish();
        });
    }),true);
}
void RoomCorrectionStageSession::choosePredictionExport()
{
    if(busy || !isPredictionCurrent()){status="Generate a current correction and prediction before exporting.";publish();return;}
    predictionChooser=std::make_unique<juce::FileChooser>(juce::String::fromUTF8("버스별 예측 응답 내보내기"),juce::File{},"*.wav");
    juce::WeakReference<RoomCorrectionStageSession> weak(this);
    predictionChooser->launchAsync(juce::FileBrowserComponent::saveMode|juce::FileBrowserComponent::canSelectFiles|juce::FileBrowserComponent::warnAboutOverwriting,
        [weak](const juce::FileChooser& chooser){
            const auto file=chooser.getResult();if(!weak || file==juce::File{})return;
            if(!weak->isPredictionCurrent() || weak->busy){weak->status="Output settings changed. Generate the prediction again before exporting.";weak->publish();return;}
            const auto prediction=weak->correction->prediction;const auto id=weak->generation->load();auto latest=weak->generation;
            weak->busy=true;weak->status="Exporting predicted measurement WAV...";weak->publish();
            weak->pool.addJob(new RcFunctionJob([prediction,file,id,latest,weak]{
                juce::String error;bool saved=false;
                try { if(latest->load()==id) saved=exportRoomCorrectionPredictionWav(*prediction,file.withFileExtension(".wav"),error,[&]{return latest->load()!=id;}); }
                catch(const std::exception& e){error=e.what();}catch(...){error="Unexpected export failure.";}
                juce::MessageManager::callAsync([weak,id,saved,error,file]{
                    if(!weak || weak->generation->load()!=id)return;
                    weak->busy=false;weak->status=saved ? "Exported full predicted responses: "+file.withFileExtension(".wav").getFullPathName()+". WAV retains acquisition scale; use the same sweep level for comparison."
                        : "Prediction export failed: "+error;weak->publish();
                });
            }),true);
        });
}

void RoomCorrectionStageSession::settingsChanged(RoomCorrectionStage stage)
{
    awaitingTarget=false;
    // An untouched correction target follows the crossover level. An edited one stays.
    if(stage!=RoomCorrectionStage::correction){
        if(std::abs(settings.fullRangeTarget.targetLevelDb-lastCrossoverLevelDb)<1.e-4)settings.fullRangeTarget.targetLevelDb=settings.targetLevelDb;
        lastCrossoverLevelDb=(float)settings.targetLevelDb;
    }
    ++*generation;busy=false;
    if(stage==RoomCorrectionStage::correction){correction.reset();correctionSignature.clear();}
    else{crossover.reset();correction.reset();crossoverSignature.clear();correctionSignature.clear();crossoverRecipeReady=false;
        if(stage==RoomCorrectionStage::subIntegration){subs.reset();subSignature.clear();subRecipeReady=false;}}
    saveRecipe();status="Settings changed. Generate filter calculates every output and shows predicted responses.";publish();
}
void RoomCorrectionStageSession::cancel(){++*generation;pool.removeAllJobs(true,0);busy=false;status="Calculation cancelled. Settings and measurements are preserved.";publish();}
void RoomCorrectionStageSession::generate(RoomCorrectionStage stage)
{
    if(feedback.pending())return;
    changeListenerCallback(nullptr);
    // The speaker response is read after the outputs are known, so an opened project can become valid late.
    if(!subRecipeReady && !crossoverRecipeReady)restoreReadiness();
    const auto route=plannedRouting();
    settings.feeds=room_ui::playbackFeeds(engine);
    const auto feeds=resolveRoomCorrectionFeeds(route,settings.feeds);
    if(feeds.error.isNotEmpty()){status=feeds.error;publish();return;}
    if(stage==RoomCorrectionStage::subIntegration && subCount()<2){status="A single SUB needs no integration. Continue to Crossover.";publish();return;}
    if(stage==RoomCorrectionStage::crossover && subCount()>1 && !isCurrent(RoomCorrectionStage::subIntegration) && !subRecipeReady){status="Integrate the SUB outputs first, then return to Crossover.";publish();return;}
    if(stage==RoomCorrectionStage::correction && !isCurrent(RoomCorrectionStage::crossover) && !crossoverRecipeReady){status="Generate the acoustic crossover first, then continue to Correction.";publish();return;}
    const auto snapshot=workspace->snapshot();
    std::vector<OutputRole> roles;
    for(const auto& output:route.outputChannels)roles.push_back(output.role);
    for(size_t i=0;i<route.outputChannels.size();++i)if(route.outputChannels[i].role==OutputRole::speaker || route.outputChannels[i].role==OutputRole::lfe){
        const auto* p=snapshot.measurements.findPath({{MeasurementTargetDomain::hardwareOutput,(int)i},MeasurementReceiverRole::omnidirectionalMicrophone});
        if(!p || p->measurementPositionId!=snapshot.measurementPositionId || p->capturedOutputChannelCount!=(int)route.outputChannels.size()){
            status="Measure every Speaker/SUB at this microphone position first (missing Output "+juce::String((int)i+1)+").";publish();return;
        }
        const auto label=juce::String::fromUTF8("출력 ")+juce::String((int)i+1)+" "+route.outputChannels[i].speakerPosition+" · ";
        if(p->capturedOutputRoles!=roles || p->outputRole!=roles[i] || p->routingOutputIndex!=(int)i){
            // Any role change outdates the capture, so name the output that changed.
            size_t changed=i;
            for(size_t n=0;n<std::min(roles.size(),p->capturedOutputRoles.size());++n)
                if(p->capturedOutputRoles[n]!=roles[n]){changed=n;break;}
            status=juce::String::fromUTF8("출력 ")+juce::String((int)changed+1)+" "+route.outputChannels[changed].speakerPosition
                +juce::String::fromUTF8(" · 출력 역할이 바뀌었습니다. 현재 배치에서 다시 측정하세요.");publish();return;
        }
        if(!measurements::responseCalibrationMatches(p->responseCalibrationIdentity,engine.getPhysicalResponseCalibrationIdentity())){
            status=label+juce::String::fromUTF8("스피커 보정이 달라졌습니다. 현재 보정으로 룸 응답을 다시 측정하세요.");publish();return;
        }
        if((p->capturedTopologyIdentifier.isNotEmpty() && p->capturedTopologyIdentifier!=engine.getOutputTopologyIdentifier())
           || !OutputTransportTiming::measurementMatches(p->capturedTopologyIdentifier.toStdString(),
                                                       engine.getOutputTopologyIdentifier().toStdString())){
            status=label+juce::String::fromUTF8("출력 장치나 타이밍이 바뀌었습니다. 다시 측정하세요.");publish();return;
        }
    }
    if(!isCurrent(RoomCorrectionStage::subIntegration))subs.reset();
    if(!isCurrent(RoomCorrectionStage::crossover))crossover.reset();
    ++*generation;pool.removeAllJobs(true,0);busy=true;activeStage=stage;
    status="Generating "+stageName(stage)+" for all outputs...";
    pool.addJob(new RoomCorrectionStageJob(*this,stage,snapshot,route),true);publish();
}
void RoomCorrectionStageSession::finish(std::uint64_t id,std::uint64_t context,juce::String stamp,juce::String delayStamp,RoomCorrectionStage stage,
    RoomCorrectionStageResult value,std::shared_ptr<const RoomCorrectionStageResult> cross)
{
    if(id!=generation->load())return;
    busy=false;
    if(delayStamp!=predictionStamp(plannedRouting()) || context!=workspace->measurementRevision() || stamp!=(stageStamp(plannedRouting(),engine)) || value.microphoneCalibration!=workspace->microphoneCalibration()){
        status="The measurement or output settings changed during calculation. Generate again.";publish();return;
    }
    if(!value.valid){status=value.error.isNotEmpty()?value.error:"Could not generate this stage.";publish();return;}
    juce::String delayError;
    if(stage!=RoomCorrectionStage::correction){
        std::vector<std::pair<int,double>> delays;
        for(const auto& output:value.outputs)
            if(stage!=RoomCorrectionStage::subIntegration || output.measurement.outputRole==OutputRole::lfe)
                delays.emplace_back(output.outputIndex,output.mixDelayMs);
        if(!routing.setRoomCorrectionDelays(delays,delayError)){
            status="Filters calculated, but Output delays could not be set: "+delayError;publish();return;
        }
    }
    displayedDelays=mixDelays(plannedRouting());
    predictedDelays=displayedDelays;
    auto ptr=std::make_shared<const RoomCorrectionStageResult>(std::move(value));
    if(stage==RoomCorrectionStage::subIntegration){subs=ptr;subSignature=stamp;subRecipeReady=true;crossoverRecipeReady=false;crossover.reset();correction.reset();}
    else if(stage==RoomCorrectionStage::crossover){crossover=ptr;crossoverSignature=stamp;crossoverRecipeReady=true;correction.reset();}
    else{correction=ptr;correctionSignature=stamp;if(cross && !crossover){crossover=cross;crossoverSignature=stamp;}}
    status=stageName(stage)+" ready. Alignment is stored in Output Delay. "+ptr->warning;
    if(stage==RoomCorrectionStage::crossover)status+=" Continue to Correction for full-band correction.";
    if(stage==RoomCorrectionStage::subIntegration)status+=" Continue to Crossover. User gains are unchanged.";
    saveRecipe();publish();if(onStageGenerated)onStageGenerated(stage);
}
void RoomCorrectionStageSession::useDelays(RoomCorrectionStage stage)
{
    if(!isCurrent(stage)){status="Generate a current stage before setting Output delays.";publish();return;}
    std::vector<std::pair<int,double>> delays;
    for(const auto& output:result(stage)->outputs)
        if(stage!=RoomCorrectionStage::subIntegration || output.measurement.outputRole==OutputRole::lfe)
            delays.emplace_back(output.outputIndex,output.mixDelayMs);
    juce::String error;
    status=routing.setRoomCorrectionDelays(delays,error)?"Calculated delays are now the Output Delay values. Gain is unchanged.":error;publish();
}
void RoomCorrectionStageSession::apply()
{
    if(feedback.pending() || busy)return;
    if(!isPredictionCurrent()){status="Generate the full Correction stage before applying the combined filters.";publish();return;}
    const auto topology=routing.getCurrentRoomCorrectionTargetSnapshot();if(!topology){status="Output topology is unavailable.";publish();return;}
    auto snapshot=workspace->snapshot();juce::String error;
    const auto route=plannedRouting();
    std::vector<RoomCorrectionApplyCandidate> candidates;
    for(const auto& o:correction->outputs){const auto& p=o.measurement;
        candidates.push_back({o.outputIndex,p.outputRole,p.capturedOutputChannelCount,p.capturedOutputRoles,p.sampleRate,o.composed.sampleRate,p.acousticTiming,p.analysisRevision,p.analysisRevision,route.outputChannels[(size_t)o.outputIndex].dsp.delayMs,o.composed.valid,false});}
    auto validation=validateRoomCorrectionApplyCandidates(candidates,*topology);
    if(!validation.valid){status=validation.error;publish();return;}
    const auto directory=store.getSharedFilterDirectory();
    if(!directory.createDirectory()){status="Could not create the filter directory.";publish();return;}
    const auto pending=pendingRoomCorrectionRequestFile(directory);
    if(pending.existsAsFile()){status="Wait for the pending output installation to finish.";publish();return;}
    RoomCorrectionApplyRequest request;request.requestId=juce::Uuid().toString();request.sampleRate=topology->sampleRate;
    request.expectedOutputChannelCount=topology->outputChannelCount;request.expectedOutputRoles=topology->outputRoles;request.expectedTopologyIdentifier=topology->topologyIdentifier;
    request.expectedOutputPlantIdentifier=roomCorrectionPlantSignature(engine.getRoutingState());request.createdUtc=juce::Time::getCurrentTime().toISO8601(true);
    std::vector<juce::File> files;
    for(const auto& o:correction->outputs){
        const auto& dsp=route.outputChannels[(size_t)o.outputIndex].dsp;
        const auto mixDelay=dsp.delayMs;
        auto filter=o.composed.impulseResponse;if(o.inverted)for(auto& x:filter)x=-x;
        auto file=directory.getNonexistentChildFile("rc-combined-"+o.speakerPosition,".wav",false);files.push_back(file);
        if(!exportCorrectionFilter({filter,o.composed.sampleRate,mixDelay,o.speakerPosition},file,error))break;
        const auto stableId=measurementPathStableId(o.measurement.key);
        request.channels.push_back({o.outputIndex,file.getFullPathName(),mixDelay,"Acoustic crossover x full correction",o.measurement.outputRole,false,false,
            stableId,o.speakerPosition,o.measurement.analysisRevision,o.measurement.analysisRevision,dsp.gainDb});
        auto it=std::find_if(snapshot.designs.begin(),snapshot.designs.end(),[&](const auto& e){return e.stableId==stableId;});
        if(it!=snapshot.designs.end()){
            it->included=true;it->settings=settings.correction;it->settings.technicalTarget=false;
            it->settings.conditioningMode=o.measurement.acousticTiming.status==AcousticTimingStatus::referenceAligned?CorrectionConditioningMode::referenceAligned:CorrectionConditioningMode::legacy;
            RoomCorrectionDesignPreview preview;preview.sourceRevision=o.measurement.analysisRevision;preview.appliedDelayMs=mixDelay;preview.appliedGainDb=dsp.gainDb;
            preview.composedStages=true;preview.design=o.composed;preview.design.impulseResponse=std::move(filter);it->preview=std::move(preview);
        }
    }
    if(error.isNotEmpty() || !writeRoomCorrectionApplyRequest(pending,request,error)){
        for(const auto& f:files)f.deleteFile();status=error;publish();return;
    }
    snapshot.targetCurve=settings.fullRangeTarget;snapshot.targetCurveInitialised=true;
    workspace->setTargetCurve(snapshot.targetCurve,error);
    for(const auto& e:snapshot.designs)if(e.preview){workspace->setDesignSettings(e.stableId,e.settings);workspace->setDesignPreview(e.stableId,*e.preview);}
    workspace->recordOutputGains(snapshot,route);
    workspace->stageApply(request.requestId,snapshot);routing.noteRoomCorrectionApplyPending(request);
    feedback.watch(request,routing,*workspace,[this](juce::String message){status=std::move(message);publish();});
    status="Combined Crossover x Correction filters pending. Output Gain stays user-owned; alignment uses Output Delay.";publish();
}
}
