#include "StagedRoomCorrectionComponent.h"
#include "Persistence/AppStateStore.h"
#include "Ui/Routing/RoutingComponent.h"
#include "Audio/Engine/AudioEngine.h"
#include "Measurements/CorrectionFilterExporter.h"
#include "Ui/Common/MeasurementResultPlotModel.h"
#include "Routing/CorrectionEq.h"
#include "UiTheme.h"
#include <algorithm>
#include <cmath>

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
        for(auto& output:result.outputs) {
            const auto found=std::find_if(prediction->outputs.begin(),prediction->outputs.end(),[&](const auto& p){return p.programBusIndex==output.outputIndex;});
            if(found!=prediction->outputs.end()) {
                output.predicted.frequenciesHz=prediction->frequenciesHz;
                output.predicted.correctedComplex=found->complexResponse;
                for(size_t i=0;i<output.predicted.correctedComplex.size();++i)
                    output.predicted.correctedComplex[i]*=std::pow(10.0,result.microphoneCalibration.effectiveFrequencyCorrectionDbAt(prediction->frequenciesHz[i])/20.0);
            }
        }
    }
    result.prediction=std::move(prediction);
}

juce::String plantSignature(RoutingState state)
{
    for(auto& output:state.outputChannels) { output.convolution={}; output.dsp.delayMs=0; }
    return roomCorrectionPlantSignature(state);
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
         previous(s.crossover),integrated(s.subs),signature(plantSignature(route)+"|"+s.engine.getOutputTopologyIdentifier()) {}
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
    lastRoutingSignature=(plantSignature(engine.getRoutingState())+"|"+engine.getOutputTopologyIdentifier());
    calibration=workspace->microphoneCalibration();observedChangeRevision=workspace->changeRevision();
    workspace->addChangeListener(this);routing.addChangeListener(this);engine.addChangeListener(this);
}
RoomCorrectionStageSession::~RoomCorrectionStageSession()
{
    workspace->removeChangeListener(this);routing.removeChangeListener(this);engine.removeChangeListener(this);
    ++*generation;pool.removeAllJobs(true,5000);
}
void RoomCorrectionStageSession::publish(){++displayRevision;sendChangeMessage();}
void RoomCorrectionStageSession::saveRecipe(){workspace->setStagedWorkflow(settingsJson(settings,subRecipeReady,crossoverRecipeReady));}
void RoomCorrectionStageSession::loadRecipe()
{
    settings = RoomCorrectionStageSettings{};
    settings.useCommonDirectSoundHighFrequency=true;
    settings.alignment.searchRangeMs=100;settings.crossover.maximumBoostDb=3;settings.correction.maximumBoostDb=3;
    settings.fullRangeTarget=TargetCurveModel::makeFlat();
    if(auto* p=workspace->getStagedWorkflow().getDynamicObject()){
        auto read=[&](const char* key,double fallback,double lo,double hi){auto v=p->hasProperty(key)?(double)p->getProperty(key):fallback;return std::isfinite(v)?juce::jlimit(lo,hi,v):fallback;};
        settings.targetLevelDb=read("target",-30,-120,30);settings.fullRangeTarget.targetLevelDb=read("correctionTarget",settings.targetLevelDb,-120,30);
        settings.crossover.crossoverFrequencyHz=read("frequency",80,20,1000);settings.crossover.linkwitzRileyOrder=(int)read("order",4,2,8);
        if(settings.crossover.linkwitzRileyOrder%2)settings.crossover.linkwitzRileyOrder=4;
        settings.alignment.searchRangeMs=read("search",100,5,250);
        settings.crossover.correctionLowHz=read("low",40,10,20000);settings.crossover.correctionHighHz=read("high",160,20,21600);settings.crossover.maximumBoostDb=read("boost",3,0,12);
        settings.correction.correctionLowHz=read("fullLow",20,10,20000);settings.correction.correctionHighHz=read("fullHigh",20000,20,21600);settings.correction.maximumBoostDb=read("fullBoost",3,0,12);
        subRecipeReady=(bool)p->getProperty("subReady");crossoverRecipeReady=(bool)p->getProperty("crossoverReady");
    }else{
        settings.targetLevelDb=workspace->hasInitialisedTargetCurve()?workspace->sharedTargetCurve().targetLevelDb:-30;
        settings.fullRangeTarget.targetLevelDb=settings.targetLevelDb;
    }
}
void RoomCorrectionStageSession::changeListenerCallback(juce::ChangeBroadcaster*)
{
    const auto replacement=workspace->replacementGeneration();
    const bool replaced=replacement!=replacementGeneration;
    const auto context=workspace->measurementRevision();
    const auto change=workspace->changeRevision();
    const auto liveRoute=engine.getRoutingState();
    const auto signature=plantSignature(liveRoute)+"|"+engine.getOutputTopologyIdentifier();
    std::vector<double> delays;for(const auto& output:liveRoute.outputChannels)delays.push_back(output.dsp.delayMs);
    const bool delayChanged=delays!=displayedDelays;displayedDelays=std::move(delays);
    if(!delayChanged && replacement==replacementGeneration && context==contextRevision && signature==lastRoutingSignature && change==observedChangeRevision)return;
    observedChangeRevision=change;
    const bool calibrationChanged=calibration!=workspace->microphoneCalibration();
    calibration=workspace->microphoneCalibration();
    if(replacement!=replacementGeneration || context!=contextRevision || calibrationChanged){
        ++*generation;busy=false;subs.reset();crossover.reset();correction.reset();
        subSignature.clear();crossoverSignature.clear();correctionSignature.clear();
        subRecipeReady=false;crossoverRecipeReady=false;
        if(replacement!=replacementGeneration)loadRecipe();
        replacementGeneration=replacement;contextRevision=context;
    }
    if(signature!=lastRoutingSignature){
        ++*generation;busy=false;lastRoutingSignature=signature;
        if(!replaced){subRecipeReady=false;crossoverRecipeReady=false;}
        status="Output gain, EQ, layout or transport timing changed. Preview reflects current gain; generate the stage again before continuing.";
    }
    if(delayChanged && correction && isCurrent(RoomCorrectionStage::correction)) {
        if(busy) { ++*generation; busy=false; status="Output delay changed during calculation. Generate again."; }
        refreshPrediction();
    }
    publish();
}
int RoomCorrectionStageSession::subCount()const{auto r=engine.getRoutingState();return(int)std::count_if(r.outputChannels.begin(),r.outputChannels.end(),[](const auto& o){return o.role==OutputRole::lfe;});}
std::shared_ptr<const RoomCorrectionStageResult> RoomCorrectionStageSession::result(RoomCorrectionStage stage)const{
    return stage==RoomCorrectionStage::crossover?crossover:stage==RoomCorrectionStage::correction?correction:subs;
}
bool RoomCorrectionStageSession::isCurrent(RoomCorrectionStage stage)const{
    auto r=result(stage);if(!r || !r->valid || r->microphoneCalibration!=workspace->microphoneCalibration() || contextRevision!=workspace->measurementRevision())return false;
    return(stage==RoomCorrectionStage::crossover?crossoverSignature:stage==RoomCorrectionStage::correction?correctionSignature:subSignature)==(plantSignature(engine.getRoutingState())+"|"+engine.getOutputTopologyIdentifier());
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
    const auto route=engine.getRoutingState();
    for(const auto& output:correction->outputs)
        if(!juce::isPositiveAndBelow(output.outputIndex,(int)route.outputChannels.size())
            || route.outputChannels[(size_t)output.outputIndex].dsp.delayMs!=output.mixDelayMs)return false;
    return true;
}
void RoomCorrectionStageSession::refreshPrediction()
{
    if(!correction || !isCurrent(RoomCorrectionStage::correction))return;
    auto source=correction;auto sourceCross=crossover;auto route=engine.getRoutingState();
    const auto stamp=predictionStamp(route); const auto revision=workspace->measurementRevision();
    const auto id=++*generation; auto latest=generation;juce::WeakReference<RoomCorrectionStageSession> weak(this);
    busy=true;status="Updating full Channel + LFE prediction for current Output delays...";
    pool.addJob(new RcFunctionJob([source,sourceCross,route=std::move(route),stamp,revision,id,latest,weak]()mutable{
        std::shared_ptr<RoomCorrectionStageResult> result, crossResult;
        const auto cancelled=[&]{return latest->load()!=id;};
        try {
            result=std::make_shared<RoomCorrectionStageResult>(*source);
            for(auto& output:result->outputs) output.mixDelayMs=route.outputChannels[(size_t)output.outputIndex].dsp.delayMs;
            attachPrediction(*result,route,cancelled);
            if(sourceCross && !cancelled()) {
                crossResult=std::make_shared<RoomCorrectionStageResult>(*sourceCross);
                for(auto& output:crossResult->outputs)output.mixDelayMs=route.outputChannels[(size_t)output.outputIndex].dsp.delayMs;
                attachPrediction(*crossResult,route,cancelled);
            }
        }catch(...){if(result)result->prediction.reset();}
        if(cancelled())return;
        juce::MessageManager::callAsync([weak,id,stamp,revision,result=std::move(result),crossResult=std::move(crossResult)]{
            if(!weak || weak->generation->load()!=id)return;
            weak->busy=false;
            if(revision!=weak->workspace->measurementRevision() || stamp!=predictionStamp(weak->engine.getRoutingState())) {
                weak->status="Output settings changed during prediction. Generate again.";weak->publish();return;
            }
            if(result)weak->correction=result;
            if(crossResult && crossResult->prediction && crossResult->prediction->valid)weak->crossover=crossResult;
            weak->status=result && result->prediction && result->prediction->valid ? "Full prediction updated for current Output delays." : "Prediction failed. Generate again before exporting.";
            weak->publish();
        });
    }),true);
}
void RoomCorrectionStageSession::choosePredictionExport()
{
    if(busy || !isPredictionCurrent()){status="Generate a current correction and prediction before exporting.";publish();return;}
    predictionChooser=std::make_unique<juce::FileChooser>("Export predicted Channel + LFE responses",juce::File{},"*.wav");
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
    ++*generation;busy=false;
    if(stage==RoomCorrectionStage::correction){correction.reset();correctionSignature.clear();}
    else{crossover.reset();correction.reset();crossoverSignature.clear();correctionSignature.clear();crossoverRecipeReady=false;
        if(stage==RoomCorrectionStage::subIntegration){subs.reset();subSignature.clear();subRecipeReady=false;}}
    saveRecipe();status="Settings changed. Generate filter calculates every output and shows predicted responses.";publish();
}
void RoomCorrectionStageSession::cancel(){++*generation;pool.removeAllJobs(true,0);busy=false;status="Calculation cancelled. Settings and measurements are preserved.";publish();}
void RoomCorrectionStageSession::generate(RoomCorrectionStage stage)
{
    if(stage==RoomCorrectionStage::subIntegration && subCount()<2){status="A single SUB needs no integration. Continue to Crossover.";publish();return;}
    if(stage==RoomCorrectionStage::crossover && subCount()>1 && !isCurrent(RoomCorrectionStage::subIntegration) && !subRecipeReady){status="Integrate the SUB outputs first, then return to Crossover.";publish();return;}
    if(stage==RoomCorrectionStage::correction && !isCurrent(RoomCorrectionStage::crossover) && !crossoverRecipeReady){status="Generate the acoustic crossover first, then continue to Correction.";publish();return;}
    const auto snapshot=workspace->snapshot();const auto route=engine.getRoutingState();
    for(size_t i=0;i<route.outputChannels.size();++i)if(route.outputChannels[i].role==OutputRole::speaker || route.outputChannels[i].role==OutputRole::lfe){
        const auto* p=snapshot.measurements.findPath({{MeasurementTargetDomain::hardwareOutput,(int)i},MeasurementReceiverRole::omnidirectionalMicrophone});
        if(!p || p->measurementPositionId!=snapshot.measurementPositionId || p->capturedOutputChannelCount!=(int)route.outputChannels.size()){
            status="Measure every Speaker/SUB at this microphone position first (missing Output "+juce::String((int)i+1)+").";publish();return;
        }
        if(!measurements::responseCalibrationMatches(p->responseCalibrationIdentity,engine.getPhysicalResponseCalibrationIdentity())){
            status=juce::String::fromUTF8("스피커 보정이 달라졌습니다. 현재 보정으로 룸 응답을 다시 측정하세요.");publish();return;
        }
        if(!OutputTransportTiming::measurementMatches(p->capturedTopologyIdentifier.toStdString(),
                                                       engine.getOutputTopologyIdentifier().toStdString())){
            status="Output timing changed. Re-measure Speaker/SUB responses before generating correction; old alignment delays are preserved.";publish();return;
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
    if(delayStamp!=predictionStamp(engine.getRoutingState()) || context!=workspace->measurementRevision() || stamp!=(plantSignature(engine.getRoutingState())+"|"+engine.getOutputTopologyIdentifier()) || value.microphoneCalibration!=workspace->microphoneCalibration()){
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
    auto ptr=std::make_shared<const RoomCorrectionStageResult>(std::move(value));
    if(stage==RoomCorrectionStage::subIntegration){subs=ptr;subSignature=stamp;subRecipeReady=true;crossoverRecipeReady=false;crossover.reset();correction.reset();}
    else if(stage==RoomCorrectionStage::crossover){crossover=ptr;crossoverSignature=stamp;crossoverRecipeReady=true;correction.reset();settings.fullRangeTarget.targetLevelDb=settings.targetLevelDb;}
    else{correction=ptr;correctionSignature=stamp;if(cross){crossover=cross;crossoverSignature=stamp;}}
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
    if(!isCurrent(RoomCorrectionStage::correction)){status="Generate the full Correction stage before applying the combined filters.";publish();return;}
    const auto topology=routing.getCurrentRoomCorrectionTargetSnapshot();if(!topology){status="Output topology is unavailable.";publish();return;}
    auto snapshot=workspace->snapshot();juce::String error;
    const auto liveRoute=engine.getRoutingState();
    std::vector<RoomCorrectionApplyCandidate> candidates;
    for(const auto& o:correction->outputs){const auto& p=o.measurement;
        candidates.push_back({o.outputIndex,p.outputRole,p.capturedOutputChannelCount,p.capturedOutputRoles,p.sampleRate,o.composed.sampleRate,p.acousticTiming,p.analysisRevision,p.analysisRevision,liveRoute.outputChannels[(size_t)o.outputIndex].dsp.delayMs,o.composed.valid,false});}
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
        const auto mixDelay=liveRoute.outputChannels[(size_t)o.outputIndex].dsp.delayMs;
        auto filter=o.composed.impulseResponse;if(o.inverted)for(auto& x:filter)x=-x;
        auto file=directory.getNonexistentChildFile("rc-combined-"+o.speakerPosition,".wav",false);files.push_back(file);
        if(!exportCorrectionFilter({filter,o.composed.sampleRate,mixDelay,o.speakerPosition},file,error))break;
        const auto stableId=measurementPathStableId(o.measurement.key);
        request.channels.push_back({o.outputIndex,file.getFullPathName(),mixDelay,"Acoustic crossover x full correction",o.measurement.outputRole,false,false,
            stableId,o.speakerPosition,o.measurement.analysisRevision,o.measurement.analysisRevision,o.userGainDb});
        auto it=std::find_if(snapshot.designs.begin(),snapshot.designs.end(),[&](const auto& e){return e.stableId==stableId;});
        if(it!=snapshot.designs.end()){
            it->included=true;it->settings=settings.correction;it->settings.technicalTarget=false;
            it->settings.conditioningMode=o.measurement.acousticTiming.status==AcousticTimingStatus::referenceAligned?CorrectionConditioningMode::referenceAligned:CorrectionConditioningMode::legacy;
            RoomCorrectionDesignPreview preview;preview.sourceRevision=o.measurement.analysisRevision;preview.appliedDelayMs=mixDelay;preview.appliedGainDb=o.userGainDb;
            preview.composedStages=true;preview.design=o.composed;preview.design.impulseResponse=std::move(filter);it->preview=std::move(preview);
        }
    }
    if(error.isNotEmpty() || !writeRoomCorrectionApplyRequest(pending,request,error)){
        for(const auto& f:files)f.deleteFile();status=error;publish();return;
    }
    snapshot.targetCurve=settings.fullRangeTarget;snapshot.targetCurveInitialised=true;
    workspace->setTargetCurve(snapshot.targetCurve,error);
    for(const auto& e:snapshot.designs)if(e.preview){workspace->setDesignSettings(e.stableId,e.settings);workspace->setDesignPreview(e.stableId,*e.preview);}
    workspace->stageApply(request.requestId,snapshot);routing.noteRoomCorrectionApplyPending(request);
    status="Combined Crossover x Correction filters pending. Output Gain stays user-owned; alignment uses Output Delay.";publish();
}
}
