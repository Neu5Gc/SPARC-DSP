#include "PlaybackOutputController.h"
#include "InlineFeatureHost.h"
#include "Ui/Mimo/MimoDesigner.h"
#include "RoutingComponent.h"
#include "Ui/Spatial/SpatialSession.h"
#include "Persistence/SystemPresetSerializer.h"
#include "Persistence/PlaybackOutputStateSerializer.h"
#include "Persistence/LowbandMimoSerializer.h"
#include <juce_cryptography/juce_cryptography.h>
#include "Spatialization/SpatialOutputRouting.h"
#include "Spatialization/SweepResponseManifest.h"

namespace xtc
{
namespace {
class FileJob final:public juce::ThreadPoolJob
{
public: explicit FileJob(std::function<void()> f):ThreadPoolJob("Playback output file"),run(std::move(f)){}
    JobStatus runJob() override{run();return jobHasFinished;}std::function<void()> run;
};
// Freeze an enabled legacy all-choice while its role evidence still exists.
// A disabled -1 is dormant legacy authoring state, not an explicit count zero:
// producers may initialize roles before opting in. Only an authored admission
// resolves enabled all over an empty set to zero; explicit counts never change.
void retainDeclaredOptionalCounts(PlaybackOutputState& state,bool authoredAdmission=false)
{
    for(auto& bank:state.banks)
    {
        const auto& outputs=bank.legacyBindings?bank.routing.outputChannels:state.layout.outputChannels;
        // An unknown/absent layout is not a configured zero-output device.
        // Keep it pending; legacy all/none cannot infer endpoints or opt-ins.
        if(authoredAdmission&&outputs.empty())bank.configured=false;
        for(const auto role:{OutputRole::lfe,OutputRole::tr})
        {
            auto& enabled=role==OutputRole::lfe?bank.includeSubs:bank.includeTr;
            auto& count=role==OutputRole::lfe?bank.includedSubCount:bank.includedTrCount;
            if(count>=0)continue;
            if(!enabled)continue;
            const int available=(int)std::count_if(outputs.begin(),outputs.end(),[&](const auto& output){return output.role==role;});
            if(available>0)count=available;
            else if(authoredAdmission){count=0;enabled=false;}
        }
    }
}
}
PlaybackOutputController::PlaybackOutputController(AppStateStore& s,AudioEngine& e,RoutingComponent& r,SpatialSession& p,std::shared_ptr<measurements::RoomCorrectionWorkspace> w)
    :store(s),engine(e),routing(r),session(p),workspace(std::move(w))
{
    migrate();
    refreshOutputLabels();engine.setPlaybackOutputManaged(true);
    routing.playbackOutputs=this;
    observedRoute=engine.getRoutingRevision();observedRoom=workspace->changeRevision();
    startTimerHz(10);
}
PlaybackOutputController::~PlaybackOutputController()
{invalidateMimoEditor();stopTimer();cancelMatrixPreparation();files.removeAllJobs(true,-1);}
struct PlaybackOutputController::MatrixPreparation
{
    std::atomic<bool> ready{false},cancelled{false};
    std::uint64_t generation=0,routeRevision=0;
    PlaybackOutputType type=PlaybackOutputType::speakers;
    juce::String hash,error;
    std::unique_ptr<OutputMimoRuntime> runtime;
};
void PlaybackOutputController::cancelMatrixPreparation()
{++matrixGeneration;if(matrixPending)matrixPending->cancelled.store(true);matrixPending.reset();}
void PlaybackOutputController::invalidateMimoEditor()
{
    ++mimoEditorGeneration;++matrixImportGeneration;
    if(mimoHost&&mimoEditor&&mimoHost->currentEditor()==mimoEditor.getComponent())mimoHost->invalidateSoon();
    mimoEditor=nullptr;mimoHost=nullptr;delete mimoWindow.getComponent();
}
void PlaybackOutputController::setLocked(bool value){if(value)invalidateMimoEditor();locked=value;}
bool PlaybackOutputController::editsLocked() const
{return locked||engine.getMeasurementSession().isMeasurementWorkflowBusy();}
bool PlaybackOutputController::rendererRetryAvailable() const
{
    // Unconfigured channels, topology and invalid correction still need review.
    return (destinationRequestFailed||(waiting&&session.getPreparationStatus().retryAvailable))
        &&playbackOutputSetupError(data,engine.getActiveOutputChannelCount(),engine.getOutputTopologyIdentifier()).isEmpty();
}
void PlaybackOutputController::syncEditDestination()
{if(onEditDestination)onEditDestination(data.selected);}
bool PlaybackOutputController::retryOutputPreparation()
{
    if(editsLocked()||(!destinationRequestFailed&&!(waiting&&session.getPreparationStatus().retryAvailable)))return false;
    destinationRequestFailed=false;destinationRequestWasBusy=false;
    engine.setPlaybackOutputHeld(true);pending=true;waiting=false;
    setMessage(juce::String::fromUTF8("선택한 출력의 공간 준비를 다시 요청합니다. 완료 전까지 재생은 보류됩니다."));
    return true;
}
PlaybackOutputController::CorrectionTransferBlocker PlaybackOutputController::correctionTransferBlocker() const noexcept
{
    if(locked)return CorrectionTransferBlocker::project;
    if(engine.getMeasurementSession().isMeasurementWorkflowBusy())return CorrectionTransferBlocker::measurement;
    if(!bankInstalled)return CorrectionTransferBlocker::outputRouting;
    if(waiting||destinationRequestFailed)return CorrectionTransferBlocker::preparation;
    // An unreviewed bank may be pending with its routing already installed.
    // Importing correction there must remain possible before explicit review.
    return CorrectionTransferBlocker::none;
}
juce::String PlaybackOutputController::correctionTransferReason(CorrectionTransferBlocker blocker)
{
    switch(blocker)
    {
        case CorrectionTransferBlocker::project:return juce::String::fromUTF8("보정을 가져오거나 내보내려면 프로젝트 작업이 끝날 때까지 기다리세요.");
        case CorrectionTransferBlocker::measurement:return juce::String::fromUTF8("보정을 가져오거나 내보내려면 진행 중인 측정을 마치세요.");
        case CorrectionTransferBlocker::outputRouting:return juce::String::fromUTF8("보정을 가져오거나 내보내기 전에 출력 장치와 채널을 설정하세요.");
        case CorrectionTransferBlocker::preparation:return juce::String::fromUTF8("출력을 준비 중입니다. 청취 처리 설정에서 결과를 확인하세요.");
        case CorrectionTransferBlocker::none:return {};
    }
    return {};
}
bool PlaybackOutputController::allowCorrectionTransfer(bool importing)
{
    const auto blocker=correctionTransferBlocker();
    if(blocker==CorrectionTransferBlocker::none)return true;
    setMessage(juce::String(importing?juce::String::fromUTF8("보정 가져오기 불가: "):juce::String::fromUTF8("보정 내보내기 불가: "))+correctionTransferReason(blocker));
    return false;
}
void PlaybackOutputController::migrate()
{
    data={};data.selected=session.configuration().destination==spatial::RenderDestination::headphones?PlaybackOutputType::headphones:PlaybackOutputType::speakers;
    data.layout=engine.getRoutingState();
    auto& bank=data.active();bank.routing=data.layout;bank.configured=bank.correctionReviewed=true;bank.legacyBindings=true;bank.topology=engine.getOutputTopologyIdentifier();
    bank.room=workspace->snapshot();bank.applied=workspace->appliedSnapshot();bank.verification=workspace->verificationSnapshot();bank.appliedRevision=workspace->appliedRevision();
    bank.customRoutes=session.configuration().customOutputRoutes;
    if(data.selected==PlaybackOutputType::speakers)bank.speakerXtc=session.configuration().speakerXtcEnabled;
    for(int i=0;i<(int)data.layout.outputChannels.size();++i)
    {
        auto& o=data.layout.outputChannels[(size_t)i];
        if(data.selected==PlaybackOutputType::speakers){bank.includeSubs|=o.role==OutputRole::lfe;bank.includeTr|=o.role==OutputRole::tr;}
        if(o.role==OutputRole::headphone)
        {
            if(o.speakerPosition=="HPL"||o.source==OutputSourceSelect::programBusLeft)bank.headphoneLeft=i;
            else if(o.speakerPosition=="HPR"||o.source==OutputSourceSelect::programBusRight)bank.headphoneRight=i;
            o.role=OutputRole::none;o.speakerPosition.clear();o.source=OutputSourceSelect::off;
        }
    }
    if(data.selected==PlaybackOutputType::headphones&&bank.headphoneLeft<0)
        for(int i=0;i<(int)data.layout.outputChannels.size();++i)
        {const auto& o=data.layout.outputChannels[(size_t)i];if(o.speakerPosition=="FL")bank.headphoneLeft=i;if(o.speakerPosition=="FR")bank.headphoneRight=i;}
    auto& other=data.banks[(size_t)(1-(int)data.selected)];other.routing=data.layout;
    other.routing.linkGroups.clear();data.layout.linkGroups.clear();
    for(auto& o:other.routing.outputChannels){o.dsp={};o.convolution={};}
    for(auto& o:data.layout.outputChannels){o.dsp={};o.convolution={};o.speakerCalibration={};o.trCalibration={};}
    if(data.selected==PlaybackOutputType::headphones)
    {bank.includedSubCount=bank.includedTrCount=0;engine.setPlaybackOutputHeld(true);pending=true;bankInstalled=false;}
    retainDeclaredOptionalCounts(data);
    engine.setPlaybackOutputGains(playbackOutputGains(data),data.selected==PlaybackOutputType::headphones);
    retainedRouting=engine.getRoutingState();retainedType=data.selected;
}
void PlaybackOutputController::captureActive()
{
    if(installing||!bankInstalled||waiting)return;
    retainDeclaredOptionalCounts(data);
    const auto revision=engine.getRoutingRevision(),room=workspace->changeRevision();
    // Engine lifecycle revisions include identical route reinstalls. Preserve
    // their stale-job guards, but count an output document edit only when the
    // captured authored output values actually change. RC edits remain guarded
    // by their own revision, including measurement content outside this summary.
    const bool routeChanged=revision!=observedRoute;
    const auto before=routeChanged?juce::JSON::toString(persistence::serialisePlaybackOutputs(data)):juce::String{};
    const auto route=engine.getRoutingState();auto& bank=data.active();
    if(data.selected==PlaybackOutputType::speakers)bank.speakerXtc=readSpeakerXtc?readSpeakerXtc():session.configuration().speakerXtcEnabled;
    // Preserve authored routes for temporarily disabled endpoints. Edits to
    // currently active Custom endpoints replace only those endpoints' routes.
    const auto active=spatial::activeRendererOutputLanes(session.configuration(),&route);
    const auto editable=[&](const auto& r){return juce::isPositiveAndBelow(r.output,(int)route.outputChannels.size())&&route.outputChannels[(size_t)r.output].role==OutputRole::custom&&std::find(active.begin(),active.end(),r.input)!=active.end();};
    std::erase_if(bank.customRoutes,editable);
    for(const auto& r:session.configuration().customOutputRoutes)if(editable(r))bank.customRoutes.push_back(r);
    if(bank.routing.outputChannels.size()>=route.outputChannels.size())
        for(size_t i=0;i<route.outputChannels.size();++i)
        {
            auto& stored=bank.routing.outputChannels[i];const auto& actual=route.outputChannels[i];
            const bool replaced=bank.mimoEnabled&&std::find(bank.mimoOutputIds.begin(),bank.mimoOutputIds.end(),actual.speakerPosition)!=bank.mimoOutputIds.end();
            if(!replaced){stored.dsp=actual.dsp;stored.convolution=actual.convolution;}
            if(actual.role==OutputRole::speaker||actual.role==OutputRole::lfe)stored.speakerCalibration=actual.speakerCalibration;
            if(actual.role==OutputRole::tr)stored.trCalibration=actual.trCalibration;
            if(actual.role!=OutputRole::none){stored.source=actual.source;if(actual.role!=OutputRole::headphone||bank.legacyBindings)stored.endpoint=actual.endpoint;}
            if(bank.legacyBindings){stored.role=actual.role;stored.speakerPosition=actual.speakerPosition;}
            if(i<data.layout.outputChannels.size()&&actual.role==data.layout.outputChannels[i].role&&actual.role!=OutputRole::none)
            {auto& e=data.layout.outputChannels[i].endpoint;e.id=actual.endpoint.id;e.positioned=actual.endpoint.positioned;e.azimuth=actual.endpoint.azimuth;e.elevation=actual.endpoint.elevation;e.distance=actual.endpoint.distance;}
        }
    if(bank.routing.outputChannels.size()==route.outputChannels.size())bank.routing.linkGroups=route.linkGroups;
    bank.room=workspace->snapshot();bank.applied=workspace->appliedSnapshot();bank.verification=workspace->verificationSnapshot();bank.appliedRevision=workspace->appliedRevision();
    if(!pending)
    {
        const auto accepted=engine.getAcceptedSpatialState();bool matches=!accepted.graph;
        if(accepted.graph)
        {
            const auto& design=accepted.graph->design();const auto destination=data.selected==PlaybackOutputType::headphones?spatial::RenderDestination::headphones:spatial::RenderDestination::speakers;
            matches=design.configuration.destination==destination&&design.outputBindings.size()==route.outputChannels.size();
            for(size_t i=0;matches&&i<design.outputBindings.size();++i)matches=sameRenderedEndpoint(design.outputBindings[i],route.outputChannels[i]);
        }
        // A device/topology update may change routing before a new graph is
        // accepted. Keep the previous matching pair available for safe Save.
        if(matches){retainedRouting=route;retainedType=data.selected;}
    }
    const bool edited=room!=observedRoom
        ||(routeChanged&&before!=juce::JSON::toString(persistence::serialisePlaybackOutputs(data)));
    observedRoute=revision;observedRoom=room;
    if(edited){++editRevision;sendChangeMessage();}
}
PlaybackOutputState PlaybackOutputController::capture(){captureActive();return data;}
bool PlaybackOutputController::captureProject(persistence::SystemPresetSnapshot& snapshot,juce::String& error)
{
    snapshot.playbackOutputs=capture();retainDeclaredOptionalCounts(*snapshot.playbackOutputs,true);const auto accepted=engine.getAcceptedSpatialState();
    const auto matches=[&](const RoutingState& route)
    {if(!accepted.graph)return true;const auto& bindings=accepted.graph->design().outputBindings;if(bindings.size()!=route.outputChannels.size())return false;
        for(size_t i=0;i<bindings.size();++i)if(!sameRenderedEndpoint(bindings[i],route.outputChannels[i]))return false;return true;};
    const auto destination=data.selected==PlaybackOutputType::headphones?spatial::RenderDestination::headphones:spatial::RenderDestination::speakers;
    if(matches(snapshot.routing)&&(!accepted.graph||accepted.graph->design().configuration.destination==destination))return true;
    if(!matches(retainedRouting)){error="Wait for the output transition to finish before saving its exact playback graph.";return false;}
    // The requested output can remain unconfigured in the document. Its last
    // accepted graph must retain the routing/correction with which it ran.
    snapshot.routing.outputChannels=retainedRouting.outputChannels;
    const auto& bank=data.banks[(size_t)retainedType];snapshot.roomCorrection=bank.room;snapshot.appliedRoomCorrection=bank.applied;snapshot.verificationRoomCorrection=bank.verification;
    snapshot.metadata.getDynamicObject()->setProperty("appliedRevision",bank.appliedRevision);return true;
}
void PlaybackOutputController::restore(const persistence::SystemPresetSnapshot& snapshot)
{
    invalidateMimoEditor();++matrixImportGeneration;cancelMatrixPreparation();
    destinationRequestFailed=destinationRequestWasBusy=false;
    installing=true;
    if(snapshot.playbackOutputs)data=*snapshot.playbackOutputs;else migrate();
    retainDeclaredOptionalCounts(data,true);
    retainedRouting=engine.getRoutingState();const auto accepted=engine.getAcceptedSpatialState();
    retainedType=accepted.graph&&accepted.graph->design().configuration.destination==spatial::RenderDestination::headphones?PlaybackOutputType::headphones:PlaybackOutputType::speakers;
    if(snapshot.playbackOutputs){juce::String why;workspace->replaceSnapshot(data.active().room,why);workspace->restoreRuntimeSnapshots(data.active().applied,data.active().verification,data.active().appliedRevision);}
    const auto actual=engine.getRoutingState();const auto desired=playbackOutputRouting(data,actual);
    const bool matches=(!accepted.graph||retainedType==data.selected)&&(!snapshot.playbackOutputs||persistence::serialiseRoutingState(actual)==persistence::serialiseRoutingState(desired));
    installing=false;pending=!matches||data.active().mimoEnabled||engine.matrixCorrectionStatus().active;waiting=false;bankInstalled=matches;observedRoute=engine.getRoutingRevision();observedRoom=workspace->changeRevision();
    engine.setPlaybackOutputGains(playbackOutputGains(data),data.selected==PlaybackOutputType::headphones);
    const auto error=playbackOutputSetupError(data,engine.getActiveOutputChannelCount(),engine.getOutputTopologyIdentifier());
    engine.setPlaybackOutputHeld(error.isNotEmpty()||pending);syncEditDestination();setMessage(error);++editRevision;sendChangeMessage();
}
void PlaybackOutputController::setMessage(juce::String text)
{if(message!=text){message=std::move(text);sendChangeMessage();}}
void PlaybackOutputController::changed(bool route)
{
    ++editRevision;engine.setPlaybackOutputGains(playbackOutputGains(data),data.selected==PlaybackOutputType::headphones);
    if(route){cancelMatrixPreparation();destinationRequestFailed=destinationRequestWasBusy=false;engine.setPlaybackOutputHeld(true);pending=true;waiting=false;bankInstalled=false;}
    sendChangeMessage();
}
void PlaybackOutputController::select(PlaybackOutputType type)
{
    if(type!=data.selected)invalidateMimoEditor();
    if(locked||engine.getMeasurementSession().isMeasurementWorkflowBusy())return;
    if(data.selected==type){syncEditDestination();retryOutputPreparation();return;}
    if(beforeOutputChange)beforeOutputChange();
    captureActive();data.selected=type;
    // The editor must show the selected bank even while media is held.
    installing=true;juce::String error;
    workspace->replaceSnapshot(data.active().room,error);
    workspace->restoreRuntimeSnapshots(data.active().applied,data.active().verification,data.active().appliedRevision);
    installing=false;observedRoom=workspace->changeRevision();changed(true);syncEditDestination();
    const auto setup=playbackOutputSetupError(data,engine.getActiveOutputChannelCount(),engine.getOutputTopologyIdentifier());
    setMessage(setup.isNotEmpty()?setup:playbackOutputName(data.selected)+juce::String::fromUTF8(" 선택됨. 선택한 출력 준비가 끝날 때까지 재생을 보류합니다."));
}
void PlaybackOutputController::holdForIncompatibleRenderer(const juce::String& reason)
{destinationRequestFailed=destinationRequestWasBusy=false;engine.setPlaybackOutputHeld(true);pending=true;waiting=false;setMessage(reason);}
void PlaybackOutputController::include(bool subs,bool tr)
{
    if(editsLocked())return;
    const auto count=[&](OutputRole role){return (int)std::count_if(data.layout.outputChannels.begin(),data.layout.outputChannels.end(),[&](const auto& output){return output.role==role;});};
    const int subCount=subs?count(OutputRole::lfe):0,trCount=tr?count(OutputRole::tr):0;
    if((subs&&subCount==0)||(tr&&trCount==0)){setMessage(juce::String::fromUTF8("사용할 SUB·TR 출력을 먼저 배정한 뒤 적용하세요."));return;}
    captureActive();auto& b=data.active();b.legacyBindings=false;b.includeSubs=subs;b.includeTr=tr;b.includedSubCount=subCount;b.includedTrCount=trCount;changed(true);
}
void PlaybackOutputController::setLevel(int kind,double value,int output)
{
    if(locked||engine.getMeasurementSession().isMeasurementWorkflowBusy()||!std::isfinite(value))return;
    if(kind==0)data.systemDb=std::clamp(value,-60.0,0.0);
    else if(kind==1)data.active().headphoneDb=std::clamp(value,-100.0,0.0);
    else if(kind==2)data.active().trGroupDb=std::clamp(value,-100.0,0.0);
    else if(juce::isPositiveAndBelow(output,32))data.active().trDb[(size_t)output]=std::clamp(value,-100.0,0.0);
    changed(false);
}
bool PlaybackOutputController::configureHeadphoneChannels(int left,int right)
{
    if(editsLocked())return false;
    auto& headphones=data.banks[1];
    if(headphones.headphoneLeft==left&&headphones.headphoneRight==right&&headphones.configured&&headphones.correctionReviewed
        &&headphones.topology==engine.getOutputTopologyIdentifier())return true;
    auto validation=data;validation.selected=PlaybackOutputType::headphones;
    auto& proposed=validation.active();proposed.headphoneLeft=left;proposed.headphoneRight=right;
    proposed.configured=proposed.correctionReviewed=true;proposed.legacyBindings=false;proposed.topology=engine.getOutputTopologyIdentifier();
    const auto why=playbackOutputSetupError(validation,engine.getActiveOutputChannelCount(),proposed.topology);
    if(why.isNotEmpty()){setMessage(why);return false;}
    headphones.headphoneLeft=left;headphones.headphoneRight=right;
    headphones.configured=headphones.correctionReviewed=true;headphones.topology=engine.getOutputTopologyIdentifier();headphones.legacyBindings=false;
    changed(data.selected==PlaybackOutputType::headphones);
    setMessage(juce::String::fromUTF8("헤드폰 물리 출력을 적용했습니다. 선택한 출력의 준비가 끝나면 재생합니다."));
    return true;
}
void PlaybackOutputController::review(PlaybackOutputType type,int left,int right)
{
    if(locked||engine.getMeasurementSession().isMeasurementWorkflowBusy())return;
    captureActive();auto& bank=data.banks[(size_t)type];
    if(bank.routing.outputChannels.size()!=data.layout.outputChannels.size())bank.routing.outputChannels.resize(data.layout.outputChannels.size());
    if(type==PlaybackOutputType::headphones){bank.headphoneLeft=left;bank.headphoneRight=right;}
    bank.topology=engine.getOutputTopologyIdentifier();bank.configured=bank.correctionReviewed=true;bank.legacyBindings=false;
    changed(type==data.selected);
}
std::vector<juce::String> PlaybackOutputController::layoutPositions() const
{std::vector<juce::String> p;for(const auto& o:data.layout.outputChannels)p.push_back(o.speakerPosition.isNotEmpty()?o.speakerPosition:o.role==OutputRole::tr?"TR":o.role==OutputRole::custom?"Custom":"None");return p;}
void PlaybackOutputController::importSpeakerGeometry(const juce::File& file,std::function<void(bool,juce::String)> completion,std::function<bool()> stillCurrent)
{
    if(editsLocked()||busy()||!bankInstalled)
    {const auto why=juce::String::fromUTF8("측정 위치를 가져오기 전에 진행 중인 측정·출력 준비·프로젝트 작업을 마치세요.");setMessage(why);if(completion)completion(false,why);return;}
    captureActive();
    const auto revision=editRevision,route=engine.getRoutingRevision(),restore=engine.getRoutingRestoreGeneration(),generation=++geometryImportGeneration;
    const auto selected=data.selected;const auto topology=engine.getOutputTopologyIdentifier();
    juce::WeakReference<PlaybackOutputController> weak(this);
    setMessage(juce::String::fromUTF8("측정 응답의 실제 스피커 위치를 확인하는 중..."));
    files.addJob(new FileJob([weak,file,revision,route,restore,generation,selected,topology,completion,stillCurrent]
    {
        auto geometry=std::make_shared<spatial::SpatialLayout>();juce::String error;
        const bool ok=spatial::readMeasuredSpeakerGeometry(file,*geometry,error);
        juce::MessageManager::callAsync([weak,geometry,revision,route,restore,generation,selected,topology,completion,stillCurrent,ok,error]
        {
            if(!weak)return;
            if(weak->geometryImportGeneration!=generation)
            {if(completion)completion(false,juce::String::fromUTF8("더 최근의 위치 가져오기가 시작되어 이전 요청을 취소했습니다."));return;}
            const auto finish=[&](bool accepted,const juce::String& why){weak->setMessage(why);if(completion)completion(accepted,why);};
            if((stillCurrent&&!stillCurrent())||weak->editsLocked()||weak->busy()||!weak->bankInstalled||weak->editRevision!=revision||weak->engine.getRoutingRevision()!=route
                ||weak->engine.getRoutingRestoreGeneration()!=restore||weak->data.selected!=selected||weak->engine.getOutputTopologyIdentifier()!=topology)
            {finish(false,juce::String::fromUTF8("확인 중 출력 설정이 바뀌어 위치를 가져오지 않았습니다. 현재 배치를 확인한 뒤 다시 시도하세요."));return;}
            if(!ok){finish(false,error);return;}
            juce::String why;
            if(!applyMeasuredSpeakerGeometry(weak->data,*geometry,why)){finish(false,why);return;}
            // Use the normal held/transitioned renderer preparation path. No
            // measurement callback installs geometry or changes a source file.
            weak->changed(true);
            finish(true,juce::String((int)geometry->channels.size())+juce::String::fromUTF8("개 측정 스피커 위치를 배치에 반영했습니다. 기존 연결·보정·게인은 유지하며 재생을 준비합니다."));
        });
    }),true);
}
std::vector<juce::String> PlaybackOutputController::outputLabels() const{return cachedOutputLabels;}
void PlaybackOutputController::refreshOutputLabels()
{
    const auto topology=engine.getOutputTopologyIdentifier();if(topology==labelTopology&&!cachedOutputLabels.empty())return;labelTopology=topology;
    std::vector<juce::String> labels;
    const auto append=[&](juce::AudioDeviceManager& manager,int count)
    {
        auto* device=manager.getCurrentAudioDevice();const auto name=device?device->getName():juce::String(juce::String::fromUTF8("사용 불가 장치"));
        const auto channels=device?device->getOutputChannelNames():juce::StringArray();const auto active=device?device->getActiveOutputChannels():juce::BigInteger();
        int physical=active.findNextSetBit(0);
        for(int i=0;i<count;++i){const auto port=physical>=0&&physical<channels.size()?channels[physical]:juce::String::fromUTF8("채널 ")+juce::String(i+1);
            labels.push_back(juce::String::fromUTF8("출력 ")+juce::String((int)labels.size()+1)+" / "+name+" / "+port);if(physical>=0)physical=active.findNextSetBit(physical+1);}
    };
    const auto primary=engine.getDeviceManager().getCurrentAudioDevice();append(engine.getDeviceManager(),primary?primary->getActiveOutputChannels().countNumberOfSetBits():0);
    for(int i=0;i<engine.getAuxOutputDeviceCount();++i){const auto d=engine.getAuxOutputDeviceDiagnostics(i);append(engine.getAuxOutputDeviceManager(i),d.sourceChannels);}
    cachedOutputLabels=std::move(labels);sendChangeMessage();
}
bool PlaybackOutputController::setLayout(const std::vector<juce::String>& positions,juce::String& error,int subs,int tr)
{
    if(locked||engine.getMeasurementSession().isMeasurementWorkflowBusy()){error=juce::String::fromUTF8("배치를 변경하기 전에 진행 중인 작업을 마치세요.");return false;}
    if(positions.size()!=data.layout.outputChannels.size()||positions.size()>32)
    {error=juce::String::fromUTF8("장치 출력 수가 변경되었습니다. 자동으로 갱신된 배정에서 실제 채널을 지정하세요.");return false;}
    captureActive();auto candidate=data.layout;juce::StringArray used;
    for(size_t i=0;i<positions.size();++i)
    {
        const auto& name=positions[i];const bool free=name.startsWith("SPK")&&name.substring(3).getIntValue()>0;
        const bool speaker=(spatial::findChannel(spatial::channelCatalogue(),name.toStdString())>=0&&name!="LFE")||free;
        const bool sub=name.startsWith("SUB")&&name.substring(3).getIntValue()>0&&name=="SUB"+juce::String(name.substring(3).getIntValue());
        if((!speaker&&!sub&&name!="None"&&name!="Custom"&&name!="TR")||((speaker||sub)&&used.contains(name)))
        {error=juce::String::fromUTF8("스피커·SUB 식별자는 유효하고 중복되지 않아야 합니다.");return false;}
        if(speaker||sub)used.add(name);
        auto& output=candidate.outputChannels[i];const auto previous=output.role;
        output.speakerPosition=name;output.role=speaker?OutputRole::speaker:sub?OutputRole::lfe:name=="TR"?OutputRole::tr:name=="Custom"?OutputRole::custom:OutputRole::none;
        if(free&&!output.endpoint.positioned){output.endpoint.positioned=true;output.endpoint.id=name;}
        if(output.role==OutputRole::none||output.role!=previous)
        {output.dsp={};output.convolution={};output.source=sub?outputSourceForInputChannel(3):name=="TR"?OutputSourceSelect::both:OutputSourceSelect::off;}
    }
    const int availableSubs=(int)std::count_if(candidate.outputChannels.begin(),candidate.outputChannels.end(),[](const auto& o){return o.role==OutputRole::lfe;});
    const int availableTr=(int)std::count_if(candidate.outputChannels.begin(),candidate.outputChannels.end(),[](const auto& o){return o.role==OutputRole::tr;});
    if(subs<0)subs=availableSubs;if(tr<0)tr=availableTr;
    if(subs<0||subs>availableSubs||tr<0||tr>availableTr)
    {error=juce::String::fromUTF8("요청한 SUB·TR 개수에 필요한 출력 배정이 없습니다.");return false;}
    auto validation=data;validation.layout=candidate;validation.active().legacyBindings=false;
    validation.active().includeSubs=subs>0;validation.active().includeTr=tr>0;
    validation.active().includedSubCount=subs;validation.active().includedTrCount=tr;
    validation.active().configured=validation.active().correctionReviewed=true;validation.active().topology=engine.getOutputTopologyIdentifier();
    const auto setup=playbackOutputSetupError(validation,engine.getActiveOutputChannelCount(),engine.getOutputTopologyIdentifier());
    if(setup.isNotEmpty()){error=setup;return false;}
    const auto previousLayout=data.layout;
    data.layout=std::move(candidate);
    for(auto& o:data.layout.outputChannels){o.dsp={};o.convolution={};o.speakerCalibration={};o.trCalibration={};}
    const auto& committed=data.layout;
    for(auto& b:data.banks)
    {
        b.routing.outputChannels.resize(data.layout.outputChannels.size());
        for(size_t i=0;i<data.layout.outputChannels.size();++i)
        {
            const auto& assignment=data.layout.outputChannels[i];auto& output=b.routing.outputChannels[i];
            const bool roleChanged=i>=previousLayout.outputChannels.size()||assignment.role!=previousLayout.outputChannels[i].role;
            // New roles need their real committed feed, rather than the dormant
            // off source left behind by the other playback bank. Preserve each
            // bank's correction on unchanged physical assignments.
            if(roleChanged){output=committed.outputChannels[i];output.dsp={};output.convolution={};output.speakerCalibration={};output.trCalibration={};}
            else if(output.source==OutputSourceSelect::off&&(assignment.role==OutputRole::lfe||assignment.role==OutputRole::tr))
                output.source=committed.outputChannels[i].source;
            output.role=assignment.role;output.speakerPosition=assignment.speakerPosition;
            output.endpoint.id=assignment.endpoint.id;output.endpoint.positioned=assignment.endpoint.positioned;
            output.endpoint.azimuth=assignment.endpoint.azimuth;output.endpoint.elevation=assignment.endpoint.elevation;output.endpoint.distance=assignment.endpoint.distance;
        }
        b.legacyBindings=false;
    }
    auto& active=data.active();active.includeSubs=subs>0;active.includeTr=tr>0;active.includedSubCount=subs;active.includedTrCount=tr;
    active.configured=active.correctionReviewed=true;active.topology=engine.getOutputTopologyIdentifier();
    changed(true);setMessage(playbackOutputName(data.selected)+juce::String::fromUTF8(" 출력 배정을 적용했습니다. 출력 보정과 렌더러를 준비 중입니다."));error.clear();return true;
}
bool PlaybackOutputController::setSceneEndpoints(const std::vector<OutputChannelConfig>& outputs,std::uint64_t expectedRevision,juce::String& error)
{
    if(editsLocked()||busy()||!bankInstalled)
    {error=juce::String::fromUTF8("진행 중인 측정·출력 준비·프로젝트 작업을 마친 뒤 배치를 다시 여세요.");return false;}
    captureActive();
    if(editRevision!=expectedRevision||outputs.size()!=data.layout.outputChannels.size()
        ||data.banks[0].routing.outputChannels.size()!=outputs.size()||data.banks[1].routing.outputChannels.size()!=outputs.size())
    {error=juce::String::fromUTF8("편집 중 출력 설정이 바뀌었습니다. 현재 배치를 다시 여세요.");return false;}
    auto candidate=data;
    for(size_t i=0;i<outputs.size();++i)
    {
        const auto& authored=outputs[i];const auto& original=data.layout.outputChannels[i];
        if(authored.role!=original.role||authored.speakerPosition!=original.speakerPosition||authored.endpoint.id!=original.endpoint.id)
        {error=juce::String::fromUTF8("출력 역할이나 배정이 바뀌었습니다. 현재 배치를 다시 여세요.");return false;}
        if(authored.role!=OutputRole::speaker&&authored.role!=OutputRole::lfe&&authored.role!=OutputRole::tr)continue;
        if(!validSceneEndpoint(authored.endpoint))
        {error=juce::String::fromUTF8("위치·공간 성분 또는 필터 범위가 잘못되었습니다. 초안을 확인하세요.");return false;}
        const auto& e=authored.endpoint;
        const auto geometry=[&](OutputChannelConfig::SceneEndpoint& target)
        {target.positioned=e.positioned;target.azimuth=e.azimuth;target.elevation=e.elevation;target.distance=e.distance;};
        geometry(candidate.layout.outputChannels[i].endpoint);
        for(auto& bank:candidate.banks)geometry(bank.routing.outputChannels[i].endpoint);
        candidate.banks[0].routing.outputChannels[i].endpoint=e;
    }
    // Validate everything before publishing the document. The existing held
    // renderer generation path installs all endpoints together, with no
    // intermediate per-speaker audible layout or callback-side mutation.
    data=std::move(candidate);changed(true);error.clear();return true;
}
void PlaybackOutputController::install()
{
    juce::String error;
    if(!engine.isRoutingRestoreReady()||!engine.isPlaybackOutputHoldSettled())return;
    if(!bankInstalled)
    {
        if(engine.getActiveOutputChannelCount()<=0){setMessage(juce::String::fromUTF8("재생 보류: 환경 설정에서 출력 장치를 선택하세요."));return;}
        const auto route=playbackOutputRouting(data,engine.getRoutingState());
        installing=true;const bool ok=engine.setRoutingState(route,error);
        if(ok)routing.adoptSystemPresetRouting();installing=false;
        if(!ok){setMessage(juce::String::fromUTF8("재생 보류: ")+error);return;}
        if(onRuntimeRoutingInstalled)onRuntimeRoutingInstalled();
        bankInstalled=true;observedRoute=engine.getRoutingRevision();sendChangeMessage();
    }
    // Work on a copy: the Renderer may prune dormant connections for its
    // current graph, while the selected bank keeps them for a later return.
    auto outputConfiguration=session.configuration();outputConfiguration.customOutputRoutes=data.active().customRoutes;
    outputConfiguration.destination=data.selected==PlaybackOutputType::headphones?spatial::RenderDestination::headphones:spatial::RenderDestination::speakers;
    spatial::updateRoleManagedOutputs(outputConfiguration,engine.getRoutingState());session.configuration().customOutputRoutes=std::move(outputConfiguration.customOutputRoutes);
    error=playbackOutputSetupError(data,engine.getActiveOutputChannelCount(),engine.getOutputTopologyIdentifier());
    if(error.isNotEmpty()){engine.setPlaybackOutputHeld(true);setMessage(error);return;}
    if(!prepareSelectedMatrix())return;
    if(requestDestination&&!requestDestination(data.selected,error))
    {
        const auto preparation=session.getPreparationStatus();
        destinationRequestFailed=true;failedDestinationEditRevision=session.editRevision();
        failedDestinationBrirRevision=session.preparedBrirRevision();
        destinationRequestWasBusy=preparation.preparing||preparation.loading||(session.hasPendingEditorChanges&&session.hasPendingEditorChanges());
        pending=false;waiting=false;engine.setPlaybackOutputHeld(true);
        setMessage(juce::String::fromUTF8("공간 준비 요청 실패: ")+(error.isNotEmpty()?error:juce::String::fromUTF8("렌더러가 선택한 출력을 준비하지 못했습니다."))
            +juce::String::fromUTF8(" 원인을 수정하면 변경된 설정으로 다시 준비합니다."));
        return;
    }
    destinationRequestFailed=destinationRequestWasBusy=false;
    observedRoute=engine.getRoutingRevision();pending=false;waiting=true;setMessage(juce::String::fromUTF8("선택한 출력을 준비 중입니다. 음원은 보류되며 측정은 사용할 수 있습니다."));
}
void PlaybackOutputController::timerCallback()
{
    const bool measurementBusy=engine.getMeasurementSession().isMeasurementWorkflowBusy();
    if(observedMeasurementBusy!=measurementBusy){if(measurementBusy)invalidateMimoEditor();observedMeasurementBusy=measurementBusy;sendChangeMessage();}
    if(locked||measurementBusy)return;
    refreshOutputLabels();
    const auto outputs=engine.getActiveOutputChannelCount();
    if(outputs>(int)data.layout.outputChannels.size()&&outputs<=32)
    {
        const auto old=data.layout.outputChannels.size();data.layout.outputChannels.resize((size_t)outputs);
        for(size_t i=old;i<data.layout.outputChannels.size();++i)data.layout.outputChannels[i].role=OutputRole::none;
        for(auto& bank:data.banks){bank.routing.outputChannels.resize((size_t)outputs);for(size_t i=old;i<bank.routing.outputChannels.size();++i)bank.routing.outputChannels[i].role=OutputRole::none;}
        ++editRevision;sendChangeMessage();
    }
    if(destinationRequestFailed)
    {
        const auto preparation=session.getPreparationStatus();
        const bool preparing=preparation.preparing||preparation.loading||(session.hasPendingEditorChanges&&session.hasPendingEditorChanges());
        const bool changedInput=engine.getRoutingRevision()!=observedRoute||workspace->changeRevision()!=observedRoom;
        if(changedInput)captureActive();
        // A real draft edit or completion of a previously observed operation
        // grants one new attempt. Unchanged rejection never loops at 10 Hz.
        if(changedInput||session.editRevision()!=failedDestinationEditRevision
            ||session.preparedBrirRevision()!=failedDestinationBrirRevision||(destinationRequestWasBusy&&!preparing))
        {destinationRequestFailed=destinationRequestWasBusy=false;pending=true;waiting=false;}
        else{destinationRequestWasBusy|=preparing;return;}
    }
    if(pending){install();return;}
    if(waiting)
    {
        const auto status=session.getPreparationStatus();const auto accepted=engine.getAcceptedSpatialState();
        if(status.retryAvailable){setMessage(juce::String::fromUTF8("재생 보류: ")+status.detail);return;}
        if(status.preparing||status.loading){setMessage(juce::String::fromUTF8("재생 보류: 렌더러를 준비 중입니다. ")+status.detail);return;}
        if(session.hasPendingEditorChanges&&session.hasPendingEditorChanges()){setMessage(juce::String::fromUTF8("재생 보류: 처리 설정의 변경을 반영하는 중입니다."));return;}
        if(engine.isSpatialModeTransitionActive()){setMessage(juce::String::fromUTF8("재생 보류: 이전 출력에서 새 출력으로 전환 중입니다."));return;}
        if(!engine.isRoutingRestoreReady()){setMessage(juce::String::fromUTF8("재생 보류: 출력 장치와 경로 복원을 기다리는 중입니다."));return;}
        const auto destination=data.selected==PlaybackOutputType::headphones?spatial::RenderDestination::headphones:spatial::RenderDestination::speakers;
        if(session.configuration().enabled)
        {
            if(!accepted.graph){setMessage(juce::String::fromUTF8("재생 보류: 선택한 출력의 렌더러가 아직 설치되지 않았습니다. ")+status.detail);return;}
            if(accepted.graph->design().configuration.destination!=destination)
            {setMessage(juce::String::fromUTF8("재생 보류: 선택한 ")+playbackOutputName(data.selected)+juce::String::fromUTF8(" 출력과 설치된 렌더러의 출력 대상이 다릅니다. 새 렌더러 설치를 기다립니다."));return;}
            const auto& bindings=accepted.graph->design().outputBindings;const auto route=engine.getRoutingState();
            if(bindings.size()!=route.outputChannels.size())
            {setMessage(juce::String::fromUTF8("재생 보류: 설치된 렌더러의 출력 수 ")+juce::String((int)bindings.size())+juce::String::fromUTF8("개가 현재 경로 ")+juce::String((int)route.outputChannels.size())+juce::String::fromUTF8("개와 다릅니다."));return;}
            for(size_t i=0;i<bindings.size();++i)if(!sameRenderedEndpoint(bindings[i],route.outputChannels[i]))
            {setMessage(juce::String::fromUTF8("재생 보류: 장치 출력 ")+juce::String((int)i+1)+juce::String::fromUTF8("의 설치된 렌더러 배정과 현재 경로가 다릅니다. 현재 배정으로 렌더러를 준비해야 합니다."));return;}
        }
        const auto matrix=engine.matrixCorrectionStatus();
        if(matrix.fault){setMessage(juce::String::fromUTF8("재생 보류: 행렬 보정 오류입니다. 행렬을 다시 불러오거나 끄세요."));return;}
        if(matrix.warmup>0){setMessage(juce::String::fromUTF8("출력 보정 이력을 초기화하는 동안 음원 재생이 보류됩니다."));return;}
        const auto setup=playbackOutputSetupError(data,engine.getActiveOutputChannelCount(),engine.getOutputTopologyIdentifier());
        if(setup.isNotEmpty()){engine.setPlaybackOutputHeld(true);setMessage(setup);return;}
        waiting=false;engine.acknowledgePlaybackOutputRevalidation();engine.setPlaybackOutputHeld(false);setMessage(playbackOutputName(data.selected)+juce::String::fromUTF8(" 출력 설정 준비 완료.")+(matrix.active?juce::String::fromUTF8(" 행렬 보정이 지정된 출력의 모노 EQ/FIR를 대체합니다."):""));
    }
    const auto revision=engine.getRoutingRevision(),room=workspace->changeRevision();
    if(revision!=observedRoute||room!=observedRoom)
    {captureActive();}
    const auto setupError=playbackOutputSetupError(data,engine.getActiveOutputChannelCount(),engine.getOutputTopologyIdentifier());
    if(setupError.isNotEmpty()){engine.setPlaybackOutputHeld(true);setMessage(setupError);}
    else if(engine.needsPlaybackOutputRevalidation()&&engine.isRoutingRestoreReady()&&!engine.isSpatialModeTransitionActive())
    {engine.setPlaybackOutputHeld(true);pending=true;bankInstalled=false;cancelMatrixPreparation();}
}
bool PlaybackOutputController::matrixOwnsOutput(int output) const noexcept
{
    const auto& bank=data.active();
    return bank.mimoEnabled&&juce::isPositiveAndBelow(output,(int)data.layout.outputChannels.size())
        &&std::find(bank.mimoOutputIds.begin(),bank.mimoOutputIds.end(),data.layout.outputChannels[(size_t)output].speakerPosition)!=bank.mimoOutputIds.end();
}
bool PlaybackOutputController::prepareSelectedMatrix()
{
    const auto& bank=data.active();const auto current=engine.matrixCorrectionStatus();
    if(!bank.mimoEnabled)
    {
        if(!current.active)return true;
        std::unique_ptr<OutputMimoRuntime> none;juce::String error;
        if(!engine.installMatrixCorrection(none,{},engine.getRoutingRevision(),error)){setMessage(juce::String::fromUTF8("재생 보류: ")+error);return false;}
        return true;
    }
    if(data.selected!=PlaybackOutputType::speakers){setMessage(juce::String::fromUTF8("행렬 보정은 지정된 스피커/SUB 출력용입니다. 헤드폰 설정에서는 끄세요."));return false;}
    if(current.physicalXtcConflict){setMessage(juce::String::fromUTF8("재생 보류: 실제 스피커 XTC를 끄세요. 해당 필터는 행렬로 보정된 음향 전달 경로를 반영하지 않습니다."));return false;}
    for(const auto& route:session.configuration().customOutputRoutes)
        if(route.impulseFile.isNotEmpty()&&juce::isPositiveAndBelow(route.output,(int)bank.routing.outputChannels.size())
            &&std::find(bank.mimoOutputIds.begin(),bank.mimoOutputIds.end(),bank.routing.outputChannels[(size_t)route.output].speakerPosition)!=bank.mimoOutputIds.end())
        {setMessage(juce::String::fromUTF8("재생 보류: 보정 중복을 피하도록 행렬 출력의 사용자 경로 FIR를 제거하세요."));return false;}
    if(current.active&&!current.fault&&current.hash==bank.mimoSha256)return true;
    const auto revision=engine.getRoutingRevision();
    if(matrixPending&&(matrixPending->routeRevision!=revision||matrixPending->type!=data.selected||matrixPending->hash!=bank.mimoSha256))cancelMatrixPreparation();
    if(!matrixPending)
    {
        auto next=std::make_shared<MatrixPreparation>();next->generation=matrixGeneration;next->routeRevision=revision;next->type=data.selected;next->hash=bank.mimoSha256;
        const juce::File file(bank.mimoFile);const auto route=engine.getRoutingState();const int block=engine.maximumCallbackBlockSize();const auto ids=bank.mimoOutputIds;
        matrixPending=next;setMessage(juce::String::fromUTF8("검증된 행렬 보정을 준비하는 동안 음원 재생이 보류됩니다."));
        files.addJob(new FileJob([next,file,route,block,ids]
        {
            try {
            std::shared_ptr<const LowbandMimoArtifact> artifact;
            if(!loadLowbandMimoArtifact(file,artifact,next->error)){}
            else if(juce::SHA256(artifact->encodedBytes.data(),artifact->encodedBytes.size()).toHexString()!=next->hash)next->error=juce::String::fromUTF8("행렬 파일이 변경되었습니다. 다시 불러오세요.");
            else
            {
                bool same=ids.size()==artifact->outputIds.size();for(size_t i=0;same&&i<ids.size();++i)same=ids[i].toStdString()==artifact->outputIds[i];
                if(!same)next->error=juce::String::fromUTF8("저장된 행렬 출력 식별자가 파일과 다릅니다.");
                else if(!next->cancelled.load())next->runtime=OutputMimoRuntime::prepare(artifact,route.outputChannels,block,next->error);
            }
            }catch(const std::exception& e){next->error=e.what();}catch(...){next->error=juce::String::fromUTF8("행렬 준비에 필요한 제한된 저장 공간을 할당하지 못했습니다.");}
            next->ready.store(true,std::memory_order_release);
        }),true);
        return false;
    }
    if(!matrixPending->ready.load(std::memory_order_acquire))return false;
    if(matrixPending->error.isNotEmpty()){setMessage(juce::String::fromUTF8("재생 보류: ")+matrixPending->error);return false;}
    if(matrixPending->cancelled.load()||matrixPending->generation!=matrixGeneration)return false;
    juce::String error;
    if(!engine.installMatrixCorrection(matrixPending->runtime,bank.mimoSha256,revision,error)){setMessage(juce::String::fromUTF8("재생 보류: ")+error);return false;}
    matrixPending.reset();return true;
}
void PlaybackOutputController::enableMatrixCorrection(bool enabled)
{
    if(editsLocked())return;
    if(enabled&&(data.selected!=PlaybackOutputType::speakers||data.active().mimoFile.isEmpty())){setMessage(juce::String::fromUTF8("먼저 MIMO 설계에서 검증된 스피커 행렬을 생성·확인·적용하세요."));return;}
    captureActive();data.active().mimoEnabled=enabled;changed(true);
}
void PlaybackOutputController::chooseMatrixFile()
{
    if(editsLocked()||chooser)return;
    chooser=std::make_unique<juce::FileChooser>(juce::String::fromUTF8("전체 행렬 보정 불러오기"),juce::File(),"*.sparcmimo");
    const juce::WeakReference<PlaybackOutputController> weak(this);
    chooser->launchAsync(juce::FileBrowserComponent::openMode|juce::FileBrowserComponent::canSelectFiles,[weak](const auto& dialog)
    {if(!weak)return;if(dialog.getResult()!=juce::File())weak->importMatrixFile(dialog.getResult());juce::MessageManager::callAsync([weak]{if(weak)weak->chooser.reset();});});
}
void PlaybackOutputController::removeMatrixCorrection()
{
    if(editsLocked())return;captureActive();++matrixImportGeneration;auto& bank=data.active();
    bank.mimoEnabled=false;bank.mimoFile.clear();bank.mimoSha256.clear();bank.mimoOutputIds.clear();
    changed(true);setMessage(juce::String::fromUTF8("행렬 지정을 해제했습니다. 원본 파일을 유지하고 출력별 보정을 복원합니다."));
}
void PlaybackOutputController::importMatrixFile(const juce::File& file,bool reviewed,std::function<void(bool,juce::String)> completion,juce::String expectedHash,std::function<bool()> stillCurrent)
{
    if(editsLocked()||data.selected!=PlaybackOutputType::speakers){if(completion)completion(false,juce::String::fromUTF8("스피커 출력을 편집할 수 없습니다."));return;}
    captureActive();const auto revision=editRevision,routeRevision=engine.getRoutingRevision(),generation=++matrixImportGeneration;
    const auto route=engine.getRoutingState();const auto custom=session.configuration().customOutputRoutes;const int block=engine.maximumCallbackBlockSize();
    const juce::WeakReference<PlaybackOutputController> weak(this);
    files.addJob(new FileJob([weak,file,revision,routeRevision,generation,route,custom,block,reviewed,completion,expectedHash,stillCurrent]
    {
        std::shared_ptr<const LowbandMimoArtifact> artifact;juce::String error,hash;std::vector<juce::String> ids;
        try {
        if(loadLowbandMimoArtifact(file,artifact,error))
        {
            if(!artifact->offlineQualified||!artifact->timingQualified||artifact->status=="diagnostic_rejected")error=juce::String::fromUTF8("이 행렬은 진단 전용이며 생성기의 검증 기준을 통과하지 못했습니다.");
            else
            {
                hash=juce::SHA256(artifact->encodedBytes.data(),artifact->encodedBytes.size()).toHexString();if(expectedHash.isNotEmpty()&&hash!=expectedHash)error=juce::String::fromUTF8("확인한 계수가 변경되었습니다. 다시 생성하세요.");for(const auto& id:artifact->outputIds)ids.push_back(id);
                for(const auto& r:custom)if(r.impulseFile.isNotEmpty()&&juce::isPositiveAndBelow(r.output,(int)route.outputChannels.size())
                    &&std::find(ids.begin(),ids.end(),route.outputChannels[(size_t)r.output].speakerPosition)!=ids.end())error=juce::String::fromUTF8("보정 중복을 피하도록 불러오기 전에 행렬 출력의 사용자 경로 FIR를 제거하세요.");
                // Transactional preflight: a bad binding/qualification/resource
                // candidate cannot replace the currently authored good bank.
                if(error.isEmpty())(void)OutputMimoRuntime::prepare(artifact,route.outputChannels,block,error);
            }
        }
        }catch(const std::exception& e){error=e.what();}catch(...){error=juce::String::fromUTF8("행렬을 불러올 제한된 저장 공간을 준비하지 못했습니다.");}
        juce::MessageManager::callAsync([weak,file,revision,routeRevision,generation,error,hash,ids,reviewed,completion,stillCurrent]
        {
            if(stillCurrent&&!stillCurrent()){if(completion)completion(false,juce::String::fromUTF8("편집기가 닫히거나 출력 환경이 바뀌었습니다."));return;}
            if(!weak||weak->matrixImportGeneration!=generation){if(completion)completion(false,juce::String::fromUTF8("새 적용 요청으로 대체되었습니다."));return;}if(error.isNotEmpty()){weak->setMessage(juce::String::fromUTF8("행렬 불러오기 거부: ")+error);if(completion)completion(false,error);return;}
            if(weak->editsLocked()||weak->editRevision!=revision||weak->engine.getRoutingRevision()!=routeRevision||weak->data.selected!=PlaybackOutputType::speakers){weak->setMessage(juce::String::fromUTF8("출력 설정이 바뀌어 행렬 불러오기를 취소했습니다."));if(completion)completion(false,juce::String::fromUTF8("출력 설정이 변경되었습니다."));return;}
            weak->captureActive();auto& bank=weak->data.active();bank.mimoFile=file.getFullPathName();bank.mimoSha256=hash;bank.mimoOutputIds=ids;bank.mimoEnabled=true;
            bank.correctionReviewed=true;
            weak->changed(true);if(completion)completion(true,{});weak->setMessage(juce::String::fromUTF8("검증된 MIMO를 현재 출력에 적용하고 재생 경로를 준비합니다. 실제 측정 검증은 별도이며 모노 설정은 유지됩니다."));
        });
    }),true);
}
void PlaybackOutputController::exportCorrection(const juce::File& file)
{
    if(!allowCorrectionTransfer(false))return;
    captureActive();persistence::SystemPresetSnapshot snapshot;snapshot.name=playbackOutputName(data.selected)+" output correction";
    snapshot.routing=data.active().routing;snapshot.roomCorrection=data.active().room;snapshot.appliedRoomCorrection=data.active().applied;snapshot.verificationRoomCorrection=data.active().verification;
    if(data.active().mimoFile.isNotEmpty())
    {snapshot.playbackOutputs.emplace();snapshot.playbackOutputs->selected=data.selected;snapshot.playbackOutputs->layout=data.layout;snapshot.playbackOutputs->active()=data.active();}
    snapshot.metadata.getDynamicObject()->setProperty("kind","playback-output-correction");
    const juce::WeakReference<PlaybackOutputController> weak(this);
    files.addJob(new FileJob([snapshot=std::move(snapshot),file,weak]{juce::String error;const bool ok=persistence::SystemPresetSerializer::save(file,snapshot,error);
        juce::MessageManager::callAsync([weak,ok,error]{if(weak)weak->setMessage(ok?juce::String::fromUTF8("출력 보정을 내보냈습니다."):juce::String::fromUTF8("내보내기 실패: ")+error);});}),true);
}
void PlaybackOutputController::importCorrection(const juce::File& file)
{
    if(!allowCorrectionTransfer(true))return;
    captureActive();
    const auto type=data.selected;const auto revision=editRevision;const auto routingRevision=engine.getRoutingRevision(),roomRevision=workspace->changeRevision();const auto root=store.getSharedSettingsDirectory().getChildFile("playback-imports");
    const juce::WeakReference<PlaybackOutputController> weak(this);
    files.addJob(new FileJob([file,root,type,revision,routingRevision,roomRevision,weak]{auto snapshot=std::make_shared<persistence::SystemPresetSnapshot>();juce::String error;
        const bool ok=persistence::SystemPresetSerializer::load(file,root,*snapshot,error);
        juce::MessageManager::callAsync([weak,snapshot,type,revision,routingRevision,roomRevision,ok,error]
        {
            if(!weak)return;
            if(!ok){weak->setMessage(juce::String::fromUTF8("불러오기 실패: ")+error);return;}
            if(weak->editRevision!=revision||weak->engine.getRoutingRevision()!=routingRevision||weak->workspace->changeRevision()!=roomRevision||weak->data.selected!=type||weak->locked||!weak->bankInstalled||weak->waiting||weak->engine.getMeasurementSession().isMeasurementWorkflowBusy()){weak->setMessage(juce::String::fromUTF8("출력 설정이 바뀌어 불러오기를 취소했습니다."));return;}
            if(snapshot->metadata.getProperty("kind",{}).toString()!="playback-output-correction"||snapshot->routing.outputChannels.size()!=weak->data.layout.outputChannels.size())
            {weak->setMessage(juce::String::fromUTF8("불러오기 거부: 현재 출력과 일치하는 출력 보정 파일을 선택하세요."));return;}
            auto& b=weak->data.active();
            if(snapshot->playbackOutputs)
            {const auto& source=snapshot->playbackOutputs->active();b.mimoFile=source.mimoFile;b.mimoSha256=source.mimoSha256;b.mimoOutputIds=source.mimoOutputIds;b.mimoEnabled=type==PlaybackOutputType::speakers&&source.mimoEnabled;}
            else {b.mimoEnabled=false;b.mimoFile.clear();b.mimoSha256.clear();b.mimoOutputIds.clear();}
            for(size_t i=0;i<b.routing.outputChannels.size();++i)
            {b.routing.outputChannels[i].dsp=snapshot->routing.outputChannels[i].dsp;b.routing.outputChannels[i].convolution=snapshot->routing.outputChannels[i].convolution;
             if (b.routing.outputChannels[i].role == snapshot->routing.outputChannels[i].role
                 && b.routing.outputChannels[i].speakerPosition == snapshot->routing.outputChannels[i].speakerPosition)
             {
                 b.routing.outputChannels[i].speakerCalibration = snapshot->routing.outputChannels[i].speakerCalibration;
                 b.routing.outputChannels[i].trCalibration = snapshot->routing.outputChannels[i].trCalibration;
             }}
            // Copy filters, never replace the destination's wearing-condition
            // measurements or claim the source's verification for this output.
            b.applied.reset();b.verification.reset();b.appliedRevision.clear();b.correctionReviewed=true;
            weak->installing=true;weak->workspace->clearDesignPreviews();weak->workspace->restoreRuntimeSnapshots({}, {}, {});b.room=weak->workspace->snapshot();weak->installing=false;
            weak->changed(true);weak->setMessage(juce::String::fromUTF8("보정을 현재 출력에 적용하고 재생 경로를 준비합니다. 장치와 채널 배정은 유지됩니다."));
        });}),true);
}
void PlaybackOutputController::chooseCorrectionFile(bool importing)
{
    if(!allowCorrectionTransfer(importing))return;
    chooser=std::make_unique<juce::FileChooser>(importing?juce::String::fromUTF8("출력 보정 불러오기"):juce::String::fromUTF8("출력 보정 내보내기"),juce::File(),"*.sparccorrection");
    const juce::WeakReference<PlaybackOutputController> weak(this);
    chooser->launchAsync((importing?juce::FileBrowserComponent::openMode:juce::FileBrowserComponent::saveMode)|juce::FileBrowserComponent::canSelectFiles,
        [weak,importing](const juce::FileChooser& c){if(weak&&c.getResult()!=juce::File()){if(importing)weak->importCorrection(c.getResult());else weak->exportCorrection(c.getResult().withFileExtension("sparccorrection"));}});
}
}

namespace xtc
{
void PlaybackOutputController::saveSupportDraft(const juce::var& recipe)
{
    if(editsLocked() || data.selected!=PlaybackOutputType::speakers || !mimo::validRecipe(recipe))return;
    data.active().mimoRecipe=mimo::copy(recipe);
    changed(false);
}

void PlaybackOutputController::chooseExternalConvolution()
{
    if(editsLocked() || data.selected!=PlaybackOutputType::speakers)return;
    std::vector<int> outputs;
    for(int i=0;i<routing.getHardwareOutputCount();++i)
        if(routing.getHardwareOutputRole(i)!=OutputRole::none)outputs.push_back(i);
    const juce::WeakReference<PlaybackOutputController> weak(this);
    const auto revision=editRevision;
    routing.chooseHardwareOutputMultichannelConvolution(std::move(outputs),
        [weak,revision]{return weak && !weak->editsLocked() && weak->editRevision==revision;},
        [weak]{
            if(!weak)return;
            if(weak->data.active().mimoEnabled)weak->enableMatrixCorrection(false);
            weak->setMessage(juce::String::fromUTF8("외부 컨볼루션 · 모든 출력의 룸 보정 필터 대체"));
        });
}

void PlaybackOutputController::showMimoDesigner()
{
    if(editsLocked()||data.selected!=PlaybackOutputType::speakers){setMessage(juce::String::fromUTF8("MIMO 설계는 스피커 보정 설정을 사용합니다. 먼저 스피커를 선택하세요."));return;}
    if(mimoHost&&mimoEditor&&mimoHost->currentEditor()==mimoEditor.getComponent())return;
    if(mimoWindow&&mimoWindow->isVisible()){mimoWindow->toFront(true);return;}
    auto recipe=mimo::copy(data.active().mimoRecipe);if(!recipe.isObject()||!mimo::validRecipe(recipe))recipe=mimo::emptyRecipe(false);
    // One per-editor session owns the weak references and immutable admission
    // identity. Every callback shares it; no nested closure duplicates this
    // mixture of weak pointers, shared pointers and reference-counted strings.
    struct EditorSession
    {
        explicit EditorSession(PlaybackOutputController& owner)
            :controller(&owner),token(++owner.mimoEditorGeneration),restore(owner.engine.getRoutingRestoreGeneration()),
             routeRevision(owner.engine.getRoutingRevision()),topology(owner.engine.getOutputTopologyIdentifier()){}
        bool current() const
        {
            return controller&&editor&&editor->isEnabled()&&controller->mimoEditorGeneration==token&&!controller->editsLocked()
                &&controller->data.selected==PlaybackOutputType::speakers&&controller->engine.getRoutingRestoreGeneration()==restore
                &&controller->engine.getRoutingRevision()==routeRevision&&controller->engine.getOutputTopologyIdentifier()==topology;
        }
        juce::WeakReference<PlaybackOutputController> controller;
        juce::Component::SafePointer<MimoDesigner> editor;
        const std::uint64_t token,restore,routeRevision;
        const juce::String topology;
    };
    const auto session=std::make_shared<EditorSession>(*this);
    auto capture=[session]()->MimoDesigner::CaptureWork
    {
        if(!session->current())return {};auto* owner=session->controller.get();
        const auto snapshot=owner->workspace->snapshot();const auto route=owner->engine.getRoutingState();const auto topology=owner->engine.getOutputTopologyIdentifier();
        const auto calibration=owner->engine.getPhysicalResponseCalibrationIdentity();
        return [snapshot,route,topology,calibration](const juce::File& dir,const MimoDesigner::Cancel& cancel){return mimo::capturePhysical(snapshot,route,dir,cancel,topology,calibration);};
    };
    auto draft=[session](juce::var recipe){if(!session->current())return;session->controller->data.active().mimoRecipe=std::move(recipe);session->controller->changed(false);};
    auto apply=[session](const juce::File& file,const juce::String& hash,MimoDesigner::Completion done)
    {
        if(!session->current()){if(session->editor)done(false,juce::String::fromUTF8("출력 환경이 변경되었습니다. 설계 화면을 다시 여세요."));return;}
        // The original completion may refer to editor controls. Keep its exact
        // SafePointer guard across the asynchronous artifact preflight, and
        // separately require that editor before authoring the output bank.
        auto completion=[session,done=std::move(done)](bool ok,juce::String error){if(session->editor)done(ok,std::move(error));};
        session->controller->importMatrixFile(file,true,std::move(completion),hash,[session]{return session->current();});
    };
    auto editor=std::make_unique<MimoDesigner>(recipe,std::move(capture),std::move(draft),std::move(apply));session->editor=editor.get();
    if(resolveInlineFeatureHost)if(auto* host=resolveInlineFeatureHost())
    {
        // The inline host treats this width as a minimum. Let the responsive
        // designer stack its fields inside the narrow playback pane.
        editor->getProperties().set("sparc.inlineViewportMinimumHeight",220);
        editor->setSize(420,820);mimoHost=host;mimoEditor=editor.get();host->push(std::move(editor),juce::String::fromUTF8("물리 출력 MIMO · 명시적 검토·적용"));return;
    }
    editor->setSize(1280,850);
    mimoWindow=ui::StudioModal::show(routing,juce::String::fromUTF8("물리 출력 MIMO 설계"),std::move(editor));
    if(mimoWindow)mimoWindow->closeRequest=[weak=mimoWindow,designer=session->editor]
    {
        if(designer)designer->cancel();
        if(weak)weak->finish();
    };
}
}
