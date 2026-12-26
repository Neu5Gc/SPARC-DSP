#include "Persistence/AppPaths.h"
#include "Persistence/AppPaths.h"
#include "SpatialImpulseImportComponent.h"
#include "SpatialMessageText.h"

#include "UiTheme.h"
#include "Persistence/SystemPresetSerializer.h"
#include <mutex>
#include <map>

namespace xtc
{
spatial::ImpulseBatchResult SpatialImpulseImportComponent::reviewProjectResponses(
    const juce::File& file,const juce::File& assets,const std::function<bool()>& cancelled)
{
    spatial::ImpulseBatchResult result;
    if(cancelled&&cancelled()){result.cancelled=true;return result;}
    persistence::SystemPresetSnapshot snapshot;
    if(!persistence::SystemPresetSerializer::load(file,assets,snapshot,result.error))return result;
    const auto* configuration=snapshot.spatialDraft?&*snapshot.spatialDraft:snapshot.spatial?&*snapshot.spatial:nullptr;
    if(!configuration){result.error=juce::String::fromUTF8("이 프로젝트에는 공간 측정 응답이 없습니다.");return result;}
    juce::AudioFormatManager formats;formats.registerBasicFormats();std::map<juce::String,int> checked;
    const auto validate=[&](const spatial::BrirAssignment& entry)
    {
        if(cancelled&&cancelled()){result.cancelled=true;return false;}
        for(const auto& path:{entry.stereoFile,entry.omniFile})if(path.isNotEmpty()&&checked.count(path)==0)
        {
            std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(juce::File(path)));
            if(!reader||reader->numChannels>64||!spatial::impulse_batch_detail::validateFile(juce::File(path),(int)reader->numChannels,formats,result.error,cancelled))
            {if(result.error.isEmpty())result.error=juce::String::fromUTF8("프로젝트 측정 WAV가 유효하지 않습니다.");return false;}
            checked[path]=(int)reader->numChannels;
        }
        if((entry.stereoFile.isNotEmpty()&&(entry.leftChannel<0||entry.rightChannel<0||entry.leftChannel==entry.rightChannel
            ||entry.leftChannel>=checked[entry.stereoFile]||entry.rightChannel>=checked[entry.stereoFile]))
            ||(entry.omniFile.isNotEmpty()&&(entry.omniChannel<0||entry.omniChannel>=checked[entry.omniFile])))
        {result.error=juce::String::fromUTF8("프로젝트 측정의 채널 대응이 WAV 채널 수를 벗어납니다.");return false;}
        return true;
    };
    for(const auto& entry:configuration->virtualBrirs)if(!validate(entry))return result;
    for(const auto& pose:configuration->measuredYawPoses)
        for(const auto& entry:pose.assignments)if(!validate(entry))return result;
    for(const auto& entry:configuration->virtualBrirs)
        if(entry.stereoFile.isNotEmpty()||entry.omniFile.isNotEmpty())result.assignments.push_back(entry);
    result.measuredYawPoses=configuration->measuredYawPoses;
    if(result.assignments.empty()){result.error=juce::String::fromUTF8("이 프로젝트에는 연결된 BRIR/ORIR 측정이 없습니다.");return result;}
    spatial::impulse_batch_detail::measureLength(result);
    result.report=juce::String::fromUTF8("프로젝트 측정 응답: ")+juce::String((int)result.assignments.size())+juce::String::fromUTF8("방향 / ")+file.getFileName()
        +juce::String::fromUTF8(". 저장된 입출력 장치·입력 채널 수·보정 필터·출력 경로는 가져오지 않았습니다. 측정 정렬이나 정규화도 하지 않았습니다.\n");
    if(!result.measuredYawPoses.empty())
    {
        result.report+=juce::String((int)result.measuredYawPoses.size())+juce::String::fromUTF8("개 자세 · 기존 가상 BRIR·ORIR 전체 교체 · 직접음 정렬 끔\n");
        if(const auto length=spatial::impulse_batch_detail::headTurnReview(result);length.isNotEmpty())result.report+=length+"\n";
        for(const auto& pose:result.measuredYawPoses)
        {
            result.report+=juce::String(pose.yawDegrees,1)+juce::String::fromUTF8("° · 왼귀/오른귀");
            for(const auto& a:pose.assignments)
                result.report+=" "+juce::String(a.channelId)+" "+juce::String(a.leftChannel+1)+"/"+juce::String(a.rightChannel+1);
            result.report+="\n";
        }
    }
    return result;
}
struct SpatialImpulseImportComponent::SharedState
{
    std::atomic<int> generation { 0 };
    std::mutex mutex;
    spatial::ImpulseBatchResult completed;
    int completedGeneration = -1;
    bool ready = false;
    bool prefilled = false;
};

namespace
{
// The review knows the files alone. The space mode decides how long they play.
juce::String responseReport(const juce::String& report)
{
    return ("\n"+report).replace(juce::String::fromUTF8("\n재생 길이 "),juce::String::fromUTF8("\n응답 길이 ")).substring(1);
}
class ImpulseReviewJob final : public juce::ThreadPoolJob
{
public:
    ImpulseReviewJob (std::shared_ptr<SpatialImpulseImportComponent::SharedState> sharedState,
                      spatial::ImpulseBatchOptions request, int requestGeneration)
        : ThreadPoolJob ("Spatial impulse review"), state (std::move (sharedState)),
          options (std::move (request)), generation (requestGeneration) {}

    JobStatus runJob() override
    {
        if (state->generation.load() != generation)
            return jobHasFinished;

        spatial::ImpulseBatchResult result;
        try
        {
            const auto cancelled=[shared = state, expected = generation]
            {
                return shared->generation.load() != expected;
            };
            result = options.source==spatial::ImpulseBatchSource::projectArchive
                ? SpatialImpulseImportComponent::reviewProjectResponses(options.brirFile,
                    app_paths::getSharedDataDirectory().getChildFile("Imported responses"),cancelled)
                : spatial::reviewImpulseBatch(options,cancelled);
        }
        catch (...)
        {
            result.error = juce::String::fromUTF8("응답을 검토하는 중 오류가 생겼습니다. 기존 연결은 그대로입니다.");
        }

        const std::lock_guard<std::mutex> lock (state->mutex);
        if (state->generation.load() == generation)
        {
            state->completed = std::move (result);
            state->completedGeneration = generation;
            state->ready = true;
        }
        return jobHasFinished;
    }

private:
    const std::shared_ptr<SpatialImpulseImportComponent::SharedState> state;
    const spatial::ImpulseBatchOptions options;
    const int generation;
};

juce::ThreadPool& impulseReviewPool()
{
    // Process-owned worker; closing this dialog cancels without joining the worker.
    static juce::ThreadPool pool { 1 };
    return pool;
}
}

SpatialImpulseImportComponent::SpatialImpulseImportComponent (
    spatial::LayoutKind layout, double distance,
    std::function<void (const spatial::ImpulseBatchResult&)> callback, bool receiverDefault)
    : currentLayout (layout), distanceMetres (distance), onImported (std::move (callback)),
      state (std::make_shared<SharedState>())
{
    setComponentID ("impulseBatchDialog");
    chooseFolder.setButtonText(juce::String::fromUTF8("파일 폴더…"));reviewButton.setButtonText(juce::String::fromUTF8("채널 대응 검토"));attachButton.setButtonText(juce::String::fromUTF8("검토한 응답 연결"));
    title.setText (juce::String::fromUTF8("BRIR / ORIR 응답 연결"), juce::dontSendNotification);
    title.setFont (juce::FontOptions (24.0f, juce::Font::bold));
    help.setText (juce::String::fromUTF8("기존 다채널 임펄스 응답을 읽고 채널 대응을 검토한 뒤 한 번에 연결합니다."),
                  juce::dontSendNotification);
    sourceLabel.setText (juce::String::fromUTF8("소스"), juce::dontSendNotification);
    orderLabel.setText (juce::String::fromUTF8("채널 순서"), juce::dontSendNotification);
    preservationHelp.setText (
        juce::String::fromUTF8("긴 응답은 복사본에서 5.461333 s 이후 꼬리만 자릅니다. 검토에서 제외 범위를 확인하세요. 원본은 보존합니다.\n"
        "BRIR만 바꾸면 기존 ORIR 연결을 해제합니다. ORIR만 바꾸면 기존 BRIR와 위치를 유지합니다."),
        juce::dontSendNotification);
    for (auto* label : { &title, &help, &status, &sourceLabel, &orderLabel, &mappingHelp, &preservationHelp })
    {
        addAndMakeVisible (*label);
        label->setColour (juce::Label::textColourId, ui::textColour());
    }
    for (auto* label : { &help, &mappingHelp, &preservationHelp })
    {
        label->setFont (juce::FontOptions (ui::bodyFontSize));label->setMinimumHorizontalScale(1.f);
        label->setJustificationType (juce::Justification::topLeft);
    }
    preservationHelp.setMinimumHorizontalScale(1.f);
    source.setComponentID ("impulseBatchSource");
    orderPreset.setComponentID ("impulseBatchOrderPreset");
    for (auto* combo : { &source, &orderPreset })
    {
        addAndMakeVisible (*combo);
        ui::styleComboBox (*combo);
    }
    source.addItem (juce::String::fromUTF8("다채널 WAV 파일"), 1);
    source.addItem (juce::String::fromUTF8("폴더의 방향별 개별 파일"), 2);
    source.addItem (juce::String::fromUTF8("SPARC 프로젝트에 저장된 측정"), 3);
    source.addItem (juce::String::fromUTF8("각도별 BRIR 폴더 · 헤드폰 추적"), 4);
    source.setSelectedId (1, juce::dontSendNotification);
    juce::ignoreUnused(receiverDefault);
    orderPreset.addItem(juce::String::fromUTF8("자동 · SPARC 배치 표 우선, 없으면 아래 Dirac 순서"),5);
    orderPreset.addItem(juce::String::fromUTF8("내장 측정 메타데이터 읽기"),1);
    orderPreset.addItem(juce::String::fromUTF8("Dirac 녹음 (지원 배치)"),2);
    orderPreset.addItem(juce::String::fromUTF8("사용자 지정 WAV 채널 순서"),3);
    orderPreset.addItem(juce::String::fromUTF8("SPARC 생성 측정 (생성기 순서)"),4);
    orderPreset.setComponentID("impulseBatchOrderPreset");
    orderPreset.setTooltip(juce::String::fromUTF8("자동은 같은 폴더에서 WAV와 일치하는 layout-response.json을 먼저 확인합니다. 없으면 Dirac 순서를 사용합니다. 연결 전에 아래 귀별 채널 번호를 확인하세요."));
    orderPreset.setSelectedId(5,juce::dontSendNotification);
    for(auto* box:{&firstProfile,&secondProfile}){addAndMakeVisible(*box);ui::styleComboBox(*box);}
    firstProfile.setComponentID("impulseBatchProfile");secondProfile.setComponentID("impulseBatchAdditionalProfile");
    secondProfile.addItem(juce::String::fromUTF8("추가 프로필 없음"),1000);
    for(auto kind:spatial::measurementLayouts())
    {
        auto label=juce::String(spatial::makeLayout(kind).label);
        if(kind==spatial::LayoutKind::auro111)label="Auro 11.1 (5.1 + 5 heights + top)";
        firstProfile.addItem(label,(int)kind+1);secondProfile.addItem(label,(int)kind+1);
    }
    firstProfile.setSelectedId((int)(layout==spatial::LayoutKind::combined?spatial::LayoutKind::atmos916:layout)+1,juce::dontSendNotification);
    if(!firstProfile.getSelectedId())firstProfile.setSelectedId((int)spatial::LayoutKind::atmos916+1,juce::dontSendNotification);
    secondProfile.setSelectedId(layout==spatial::LayoutKind::combined?(int)spatial::LayoutKind::auro131+1:1000,juce::dontSendNotification);
    addChildComponent(includesLfe);includesLfe.setComponentID("impulseBatchIncludesLfe");
    addAndMakeVisible(subwooferSlots);ui::styleComboBox(subwooferSlots);subwooferSlots.setComponentID("impulseBatchSubwoofers");
    for(int n=0;n<=4;++n)subwooferSlots.addItem(juce::String::fromUTF8("뒤쪽 SUB 응답 수: ")+juce::String(n),n+1);
    subwooferSlots.setSelectedId(1,juce::dontSendNotification);subwooferSlots.onChange=[this]{updateProfileOrder();};
    firstProfile.onChange=secondProfile.onChange=[this]{updateProfileOrder();updateSource();};
    includesLfe.onClick=[this]{updateProfileOrder();};
    addAndMakeVisible(packing);ui::styleComboBox(packing);
    packing.addItem("BRIR: L1 R1 L2 R2 / ORIR: 1 2 ...",1);
    packing.addItem(juce::String::fromUTF8("BRIR: 왼쪽 전체 다음 오른쪽 전체 / ORIR: 1 2 ..."),2);
    packing.addItem(juce::String::fromUTF8("WAV 채널 번호 직접 지정 (1부터)"),3);
    packing.setSelectedId(1,juce::dontSendNotification);
    packing.onChange=[this]{updateSource();invalidateReview();};
    leftMap.setTextToShowWhenEmpty(juce::String::fromUTF8("왼쪽 채널 번호: 1, 3, ..."),ui::textColour());
    leftMap.setComponentID("impulseBatchLeftMap");rightMap.setComponentID("impulseBatchRightMap");omniMap.setComponentID("impulseBatchOmniMap");
    rightMap.setTextToShowWhenEmpty(juce::String::fromUTF8("오른쪽 채널 번호: 2, 4, ..."),ui::textColour());
    omniMap.setTextToShowWhenEmpty(juce::String::fromUTF8("ORIR 채널 번호: 1, 2, ..."),ui::textColour());

    brirFile.setComponentID ("impulseBatchBrirFile");
    omniFile.setComponentID ("impulseBatchOmniFile");
    folder.setComponentID ("impulseBatchFolder");
    channelOrder.setComponentID ("impulseBatchChannelOrder");
    resultDetails.setComponentID ("impulseBatchDetails");
    for (auto* editor : { &brirFile, &omniFile, &folder, &channelOrder, &resultDetails, &leftMap, &rightMap, &omniMap })
    {
        addAndMakeVisible (*editor);
        ui::styleTextEditor (*editor);
        editor->applyColourToAllText (ui::textColour(), true);
    }
    brirFile.setTextToShowWhenEmpty (juce::String::fromUTF8("선택 사항: 양 귀 응답 쌍을 묶은 WAV"), ui::textColour());
    omniFile.setTextToShowWhenEmpty (juce::String::fromUTF8("선택 사항: 방향마다 하나의 모노 응답"), ui::textColour());
    folder.setTextToShowWhenEmpty (juce::String::fromUTF8("FL.wav, FL_omni.wav, FR.wav 등이 있는 폴더"), ui::textColour());
    channelOrder.setMultiLine (true, true);
    channelOrder.setText (receiverDefault?spatial::receiverImpulseOrder(layout):spatial::impulseExportOrder(), false);
    resultDetails.setMultiLine (true, true);
    resultDetails.setReadOnly (true);
    resultMeasure.setMultiLine(true,true);resultMeasure.setReadOnly(true);
    resultMeasure.setScrollbarsShown(false);resultMeasure.setScrollToShowCursor(false);

    chooseBrir.setComponentID ("impulseBatchChooseBrir");
    chooseOmni.setComponentID ("impulseBatchChooseOmni");
    chooseFolder.setComponentID ("impulseBatchChooseFolder");
    reviewButton.setComponentID ("impulseBatchReview");
    attachButton.setComponentID ("impulseBatchAttach");
    status.setComponentID ("impulseBatchStatus");
    for (auto* button : { &chooseBrir, &chooseOmni, &chooseFolder, &reviewButton, &attachButton })
    {
        addAndMakeVisible (*button);
        ui::styleSecondaryButton (*button);
    }
    ui::stylePrimaryButton (attachButton);
    addChildComponent (wideUsesFrontOmni);
    wideUsesFrontOmni.setComponentID ("impulseBatchWideUsesFrontOmni");
    wideUsesFrontOmni.setColour (juce::ToggleButton::textColourId, ui::textColour());
    wideUsesFrontOmni.setColour (juce::ToggleButton::tickColourId, ui::textColour());
    wideUsesFrontOmni.setTooltip ("Enable only when FWL/FWR were measured using the same physical FL/FR speakers by turning the head. Missing wide ORIR files then reuse front ORIR files.");

    chooseBrir.onClick = [this] { choose (brirFile, false); };
    chooseOmni.onClick = [this] { choose (omniFile, false); };
    chooseFolder.onClick = [this] { choose (folder, true); };
    reviewButton.onClick = [this]
    {
        if(compactPresentation&&connectionAccepted&&!resultDetails.isVisible()&&requestKey()==reviewedRequestKey)
        {resultDetails.setVisible(resultText.isNotEmpty());reviewButton.setButtonText(juce::String::fromUTF8("다시 검토"));resized();requestPreferredHeightUpdate();return;}
        review();
    };
    attachButton.onClick = [this] { attachReviewed(); };
    source.onChange = [this] { updateSource(); invalidateReview(); };
    orderPreset.onChange=[this]{updateProfileOrder();updateSource();};
    for (auto* editor : { &brirFile, &omniFile, &folder, &leftMap, &rightMap, &omniMap })
        editor->onTextChange = [this,editor] { clearPrefill(*editor);invalidateReview(); };
    channelOrder.onTextChange = [this]
    {
        orderPreset.setSelectedId (3, juce::dontSendNotification);
        invalidateReview();
    };
    wideUsesFrontOmni.onClick = [this] { invalidateReview(); };
    updateProfileOrder();
    updateSource();
    invalidateReview();
    setSize (1000, 860);
}

SpatialImpulseImportComponent::~SpatialImpulseImportComponent()
{
    ++state->generation;
    stopTimer();cancelPendingUpdate();
}

void SpatialImpulseImportComponent::updateProfileOrder()
{
    if(orderPreset.getSelectedId()==2||orderPreset.getSelectedId()==4||orderPreset.getSelectedId()==5)
    {
        const auto first=(spatial::LayoutKind)(firstProfile.getSelectedId()-1);
        const auto layout=secondProfile.getSelectedId()==1000?spatial::makeLayout(first)
            :spatial::makeLayoutUnion(first,(spatial::LayoutKind)(secondProfile.getSelectedId()-1));
        auto order=orderPreset.getSelectedId()==4?spatial::measurementImpulseOrder(layout,false)
            :spatial::recordedSweepImpulseOrder(layout);
        if(order.isNotEmpty())for(int i=1;i<subwooferSlots.getSelectedId();++i)order+=", SKIP";
        channelOrder.setText(order,false);
    }
    const bool profiles=orderPreset.getSelectedId()==2||orderPreset.getSelectedId()==4||orderPreset.getSelectedId()==5;
    firstProfile.setEnabled(profiles);secondProfile.setEnabled(profiles);includesLfe.setEnabled(profiles);
    subwooferSlots.setEnabled(profiles);
    channelOrder.setReadOnly(orderPreset.getSelectedId()==1);invalidateReview();
}

void SpatialImpulseImportComponent::updateSource()
{
    const bool packed = source.getSelectedId() == 1;
    const bool project = source.getSelectedId() == 3;
    const bool yaw = source.getSelectedId() == 4;
    chooseFolder.setButtonText(juce::String::fromUTF8(yaw?"각도 폴더 선택…":"파일 폴더…"));
    brirFile.setVisible(!yaw);chooseBrir.setVisible(!yaw);
    juce::Component* projectHidden[]{&omniFile,&chooseOmni,&folder,&chooseFolder,&orderLabel,&orderPreset,
        &firstProfile,&secondProfile,&subwooferSlots,&channelOrder,&packing,&leftMap,&rightMap,&omniMap};
    for(auto* control:projectHidden)control->setVisible(!project);
    for (auto* editor : { &brirFile, &omniFile })
        editor->setEnabled (packed||(project&&editor==&brirFile));
    chooseBrir.setEnabled (packed||project);
    chooseBrir.setButtonText(project?juce::String::fromUTF8("프로젝트 선택…"):juce::String::fromUTF8("BRIR WAV 선택…"));
    chooseOmni.setButtonText(juce::String::fromUTF8("ORIR WAV 선택…"));
    brirFile.setTextToShowWhenEmpty(project?juce::String::fromUTF8("BRIR / ORIR 측정이 저장된 SPARC 프로젝트"):juce::String::fromUTF8("선택 사항: 양 귀 응답 쌍을 묶은 WAV"),ui::textColour());
    chooseOmni.setEnabled (packed);
    folder.setEnabled (!packed&&!project);
    chooseFolder.setEnabled (!packed&&!project);
    juce::Component* mappingControls[]{&orderPreset,&firstProfile,&secondProfile,&subwooferSlots,&channelOrder};
    for(auto* control:mappingControls)control->setEnabled(!project);
    const bool profiles=!project&&!yaw&&(orderPreset.getSelectedId()==2||orderPreset.getSelectedId()==4||orderPreset.getSelectedId()==5);
    firstProfile.setEnabled(profiles);secondProfile.setEnabled(profiles);subwooferSlots.setEnabled(profiles);
    wideUsesFrontOmni.setVisible(false);
    packing.setEnabled(packed);
    for(auto* editor:{&leftMap,&rightMap,&omniMap})editor->setEnabled(packed&&packing.getSelectedId()==3);
    mappingHelp.setText (project?juce::String::fromUTF8("프로젝트에 저장된 BRIR/ORIR 방향 응답만 가져옵니다. 입력 장치·채널 수·출력 경로·설치된 필터는 복원하지 않습니다.\n측정 응답 전체는 현재 실시간 입력 형식과 독립적입니다."):packed
        ? (orderPreset.getSelectedId()==2
            ? juce::String::fromUTF8("녹음 템플릿: FL, FC, FR 다음 선택 방향을 검증된 Dirac 순서로 읽습니다. 다른 AVR 순서는 메타데이터나 사용자 지정으로 확인하세요.\n")
            :orderPreset.getSelectedId()==4
            ? juce::String::fromUTF8("SPARC 생성기 전용: FL, FR, FC 다음 나머지 방향과 뒤쪽 SUB 응답입니다. 이전 Dirac 녹음에는 이 순서를 사용하지 마세요.\n")
            :juce::String::fromUTF8("파일의 측정 메타데이터를 읽거나 실제 WAV 방향 순서를 입력하세요. 배치 이름만으로 녹음 순서를 알 수 없습니다.\n"))
          +juce::String::fromUTF8("채널 번호로 WAV를 선택하고 뒤쪽 SUB 슬롯은 건너뜁니다. WAV 채널 재배열·시간 정렬·레벨 보정은 하지 않습니다.")
        : juce::String::fromUTF8("방향 이름의 스테레오 BRIR (FL.wav, FR.wav 등)와 모노 ORIR (FL_omni.wav, FR_omni.wav 등)를 사용하세요.\n"
          "아래 목록이 검토할 방향을 지정합니다. 연결할 파일과 일치하는지 확인하세요."),
        juce::dontSendNotification);
    if(compactPresentation)
    {
        title.setVisible(false);help.setVisible(false);mappingHelp.setVisible(false);preservationHelp.setVisible(false);
        brirFile.setVisible(packed||project);chooseBrir.setVisible(packed||project);
        omniFile.setVisible(packed);chooseOmni.setVisible(packed);
        folder.setVisible(!packed&&!project);chooseFolder.setVisible(!packed&&!project);
        firstProfile.setVisible(profiles);secondProfile.setVisible(profiles);subwooferSlots.setVisible(profiles);
        channelOrder.setVisible(!project&&orderPreset.getSelectedId()!=1);
        packing.setVisible(packed);
        for(auto* editor:{&leftMap,&rightMap,&omniMap})editor->setVisible(packed&&packing.getSelectedId()==3);
        mappingHelp.setText(project?juce::String::fromUTF8("저장된 측정 응답만 가져옵니다. 장치와 출력 경로는 현재 설정을 유지합니다.")
            :packed?juce::String::fromUTF8("녹음에 맞는 채널 순서를 선택하고 대응을 검토하세요. 뒤쪽 SUB 슬롯은 건너뜁니다.")
            :juce::String::fromUTF8("BRIR은 FL.wav, FR.wav, ORIR은 FL_omni.wav처럼 방향 이름으로 연결합니다."),juce::dontSendNotification);
    }
    else {title.setVisible(true);help.setVisible(true);mappingHelp.setVisible(true);preservationHelp.setVisible(!yaw);}
    if(yaw)
    {
        for(auto* control:projectHidden)control->setVisible(control==&folder||control==&chooseFolder);
        mappingHelp.setText(juce::String::fromUTF8("각 자세의 하위 폴더에 48 kHz 원본 WAV와 layout-response.json을 함께 두세요.\n"
            "정면을 포함한 2~13개 제자리 회전 응답을 검토하고 기존 가상 BRIR·ORIR 전체를 교체합니다."),juce::dontSendNotification);
    }
    resized();requestPreferredHeightUpdate();
}

void SpatialImpulseImportComponent::invalidateReview()
{
    automaticReviewPending=false;connectionAccepted=false;
    ++state->generation;
    stopTimer();
    attachButton.setEnabled (false);
    reviewButton.setEnabled(true);
    if(compactPresentation)reviewButton.setButtonText(juce::String::fromUTF8("대응 검토"));
    {
        const std::lock_guard<std::mutex> lock (state->mutex);
        state->completed = {};
        state->completedGeneration = -1;
        state->ready = false;
    }
    status.setText (source.getSelectedId()==4?juce::String::fromUTF8("정면 0° 포함 · 제자리 회전 2~13개를 담은 상위 폴더 선택")
        :compactPresentation?juce::String::fromUTF8("파일 선택 · 대응 검토 후 연결")
        :source.getSelectedId()==3?juce::String::fromUTF8("프로젝트를 선택한 뒤 저장된 측정 응답을 검토하세요."):juce::String::fromUTF8("파일과 채널 순서를 확인한 뒤 검토를 선택하세요."), juce::dontSendNotification);
    resultDetails.setTooltip({});status.setTooltip({});
    setResultText({});
    if(compactPresentation){resultDetails.setVisible(false);resized();requestPreferredHeightUpdate();}
}

void SpatialImpulseImportComponent::choose (juce::TextEditor& target, bool directory)
{
    if (chooser != nullptr)
        return;
    const bool project=source.getSelectedId()==3;
    chooser = std::make_unique<juce::FileChooser> (directory ? juce::String::fromUTF8("임펄스 응답 폴더 선택") : project?juce::String::fromUTF8("프로젝트 측정 선택"):juce::String::fromUTF8("다채널 임펄스 WAV 선택"),
        juce::File (target.getText().trim()), directory ? "" : project?"*.sparcproject":"*.wav;*.wave", true);
    const auto safe = juce::Component::SafePointer<SpatialImpulseImportComponent> (this);
    const auto safeTarget = juce::Component::SafePointer<juce::TextEditor> (&target);
    chooser->launchAsync (juce::FileBrowserComponent::openMode
        | (directory ? juce::FileBrowserComponent::canSelectDirectories : juce::FileBrowserComponent::canSelectFiles),
        [safe, safeTarget] (const juce::FileChooser& selected)
        {
            if (safe == nullptr)
                return;
            const auto file = selected.getResult();
            juce::MessageManager::callAsync ([safe]
            {
                if (safe != nullptr)
                    safe->chooser.reset();
            });
            if (safeTarget != nullptr && file.exists())
            {
                safe->commitPickedFile(*safeTarget,file);
            }
        });
}

void SpatialImpulseImportComponent::setSourceFiles(const juce::String& brir,const juce::String& orir)
{
    brirFile.setText(brir,false);omniFile.setText(orir,false);
    state->prefilled=true;invalidateReview();
}

void SpatialImpulseImportComponent::clearPrefill(juce::TextEditor& target)
{
    if(!state->prefilled||(&target!=&brirFile && &target!=&omniFile))return;
    // The other prefilled file is from the old set, not a second selection.
    (&target==&brirFile?omniFile:brirFile).setText({},false);
    state->prefilled=false;
}

void SpatialImpulseImportComponent::commitPickedFile(juce::TextEditor& target,const juce::File& file)
{
    clearPrefill(target);target.setText(file.getFullPathName(),false);invalidateReview();
    if(compactPresentation&&target.isVisible())requestAutomaticReview();
}

spatial::ImpulseBatchOptions SpatialImpulseImportComponent::snapshot() const
{
    spatial::ImpulseBatchOptions options;
    options.managedAssetDirectory=managedAssetDirectory;
    options.source = source.getSelectedId() == 1 ? spatial::ImpulseBatchSource::multichannelWav
                   : source.getSelectedId()==4 ? spatial::ImpulseBatchSource::measuredYawFolder
                   : source.getSelectedId()==3 ? spatial::ImpulseBatchSource::projectArchive : spatial::ImpulseBatchSource::namedFolder;
    options.brirFile = juce::File (brirFile.getText().trim());
    options.omniFile = juce::File (omniFile.getText().trim());
    options.folder = juce::File (folder.getText().trim());
    options.channelOrder = channelOrder.getText();
    options.packing=packing.getSelectedId()-1;
    options.leftChannels=leftMap.getText();options.rightChannels=rightMap.getText();options.omniChannels=omniMap.getText();
    options.distanceMetres = distanceMetres;
    options.preferSweepMetadata=source.getSelectedId()==1&&orderPreset.getSelectedId()==5;
    options.useSweepMetadata=source.getSelectedId()==1&&orderPreset.getSelectedId()==1;
    options.wideUsesFrontOmni = source.getSelectedId() == 2 && wideUsesFrontOmni.getToggleState();
    return options;
}

juce::String SpatialImpulseImportComponent::requestKey() const
{
    // Compare the controls themselves too: a TextEditor change notification can
    // still be queued when an action is invoked in the same message-loop turn.
    juce::StringArray fields;
    fields.add(juce::String(source.getSelectedId()));fields.add(juce::String(orderPreset.getSelectedId()));fields.add(brirFile.getText());fields.add(omniFile.getText());
    fields.add(juce::String(packing.getSelectedId()));fields.add(leftMap.getText());fields.add(rightMap.getText());fields.add(omniMap.getText());fields.add(folder.getText());fields.add(channelOrder.getText());fields.add(wideUsesFrontOmni.getToggleState()?"1":"0");
    juce::Array<juce::var> values;for(const auto& field:fields)values.add(field);
    return juce::JSON::toString(juce::var(values),true);
}
void SpatialImpulseImportComponent::review()
{
    invalidateReview();
    const auto generation = state->generation.load();
    const auto request = snapshot();
    reviewedRequestKey = requestKey();
    status.setText (juce::String::fromUTF8("채널 대응과 임펄스 파일을 검토하는 중…"), juce::dontSendNotification);
    if(compactPresentation)status.setText(juce::String::fromUTF8("대응 검토 중…"),juce::dontSendNotification);
    reviewButton.setEnabled(false);
    impulseReviewPool().addJob (new ImpulseReviewJob (state, request, generation), true);
    startTimerHz (10);
}

void SpatialImpulseImportComponent::timerCallback()
{
    spatial::ImpulseBatchResult result;
    {
        const std::lock_guard<std::mutex> lock (state->mutex);
        if (! state->ready || state->completedGeneration != state->generation.load())
            return;
        result = state->completed;
    }
    stopTimer();
    if(requestKey()!=reviewedRequestKey){invalidateReview();return;}
    reviewButton.setEnabled(true);
    if(compactPresentation)
    {
        status.setText(result.cancelled?juce::String::fromUTF8("검토 취소 · 연결 유지")
            :result?juce::String((int)result.assignments.size())+(result.report.contains("TAIL TRIM NOTICE")
                ?juce::String::fromUTF8("방향 · 꼬리 제외 범위 확인 후 연결"):juce::String::fromUTF8("방향 · 대응 확인 후 연결"))
                   :juce::String::fromUTF8("검토 실패 · 파일·채널 확인 후 다시 검토"),juce::dontSendNotification);
        reviewButton.setButtonText(juce::String::fromUTF8("다시 검토"));
    }
    else
    status.setText (result.cancelled ? juce::String::fromUTF8("검토를 취소했습니다. 연결은 변경하지 않았습니다.")
                                    : result ? (result.report.contains("TAIL TRIM NOTICE")
                                        ? juce::String::fromUTF8("복사본의 응답 꼬리를 잘랐습니다. 연결 전에 아래 제외 시간 범위를 확인하세요.")
                                        : juce::String::fromUTF8("아래 채널 대응을 검토한 뒤 전체 응답을 연결하세요."))
                                             : juce::String::fromUTF8("검토하지 못했습니다. 아래 상세 내용을 확인하세요."),
                    juce::dontSendNotification);
    if(result&&!result.measuredYawPoses.empty())
        status.setText(juce::String((int)result.measuredYawPoses.size())+juce::String::fromUTF8("개 자세 · 기존 가상 BRIR·ORIR 전체 교체"),juce::dontSendNotification);
    const auto details=responseReport(spatial::spatialReportText(result.report));
    const auto error=spatial::spatialErrorText(result.error,"측정 파일과 채널 순서를 확인한 뒤 다시 검토하세요.");
    resultDetails.setTooltip(details+(details.isNotEmpty()&&error.isNotEmpty()?"\n":"")+error);
    status.setTooltip(resultDetails.getTooltip());
    setResultText(compactPresentation?compactReviewText(result):result ? details : error);
    attachButton.setEnabled (static_cast<bool> (result) && ! result.cancelled);
    if(compactPresentation){resultDetails.setVisible(resultText.isNotEmpty());resized();requestPreferredHeightUpdate();}
}

void SpatialImpulseImportComponent::attachReviewed()
{
    if(requestKey()!=reviewedRequestKey){invalidateReview();return;}
    spatial::ImpulseBatchResult result;
    {
        const std::lock_guard<std::mutex> lock (state->mutex);
        if (! state->ready || state->completedGeneration != state->generation.load()
            || ! state->completed || state->completed.cancelled)
            return;
        result = state->completed;
    }
    attachButton.setEnabled (false);
    status.setText (juce::String::fromUTF8("검토한 응답의 연결을 요청했습니다."), juce::dontSendNotification);
    // The parent owns validation against current assignments and atomic installation.
    if (onImported)
    {
        if(!compactPresentation)state->prefilled=true;
        onImported (result);
    }
}

void SpatialImpulseImportComponent::showAttachError (const juce::String& reason)
{
    const auto error = spatial::spatialErrorText (reason, "응답 파일과 채널 순서를 다시 확인하세요.");
    status.setText (juce::String::fromUTF8("응답을 연결하지 못했습니다. 기존 연결은 유지했습니다."), juce::dontSendNotification);
    {
        const std::lock_guard<std::mutex> lock (state->mutex);
        const bool validReview = requestKey()==reviewedRequestKey&&state->ready && state->completedGeneration == state->generation.load()
                                 && static_cast<bool> (state->completed) && ! state->completed.cancelled;
        setResultText(error + (validReview ? "\n\n" + (compactPresentation?compactReviewText(state->completed):responseReport(spatial::spatialReportText(state->completed.report))) : juce::String()));
        resultDetails.setTooltip(error+(validReview?"\n"+responseReport(spatial::spatialReportText(state->completed.report)):juce::String{}));
        attachButton.setEnabled (validReview);
    }
    if(compactPresentation){resultDetails.setVisible(true);resized();requestPreferredHeightUpdate();}
}

void SpatialImpulseImportComponent::showAttachSuccess(int directions)
{
    state->prefilled=true;
    status.setText(compactPresentation?juce::String(directions)+juce::String::fromUTF8("방향 연결됨")
        :juce::String::fromUTF8("응답 ")+juce::String(directions)+juce::String::fromUTF8("방향을 연결했습니다. 아래에서 원본 또는 처리된 응답을 준비하세요."),juce::dontSendNotification);
    if(source.getSelectedId()==4)
        status.setText(juce::String::fromUTF8("각도별 응답 연결됨 · 헤드폰 공간 처리 또는 가상 XTC에서 적용하세요."),juce::dontSendNotification);
    attachButton.setEnabled(false);
    if(compactPresentation){connectionAccepted=true;resultDetails.setVisible(false);reviewButton.setButtonText(juce::String::fromUTF8("채널 대응 보기"));}
    resized();requestPreferredHeightUpdate();
}

void SpatialImpulseImportComponent::setCompactPresentation(bool compact)
{
    if(compactPresentation==compact)return;
    compactPresentation=compact;attachButton.setButtonText(compact?juce::String::fromUTF8("연결"):juce::String::fromUTF8("검토한 응답 연결"));
    reviewButton.setButtonText(compact?juce::String::fromUTF8("대응 검토"):juce::String::fromUTF8("채널 대응 검토"));
    resultDetails.setScrollbarsShown(!compact);resultDetails.setScrollToShowCursor(!compact);updateSource();
    if(compact&&resultText.isEmpty())status.setText(juce::String::fromUTF8("파일 선택 · 대응 검토 후 연결"),juce::dontSendNotification);
    resultDetails.setVisible(!compact||resultDetails.getText().isNotEmpty());
    resized();requestPreferredHeightUpdate();
}

juce::String SpatialImpulseImportComponent::compactReviewText(const spatial::ImpulseBatchResult& result) const
{
    if(result&&!result.measuredYawPoses.empty())return responseReport(result.report);
    juce::StringArray lines;
    if(result&&source.getSelectedId()==1&&orderPreset.getSelectedId()!=5&&orderPreset.getSelectedId()!=1)
        lines.add(juce::String::fromUTF8("채널 순서 · ")+orderPreset.getText()+juce::String::fromUTF8(" (배치 표 미사용)"));
    if(result.error.isNotEmpty())
    {
        auto error=result.error;
        error=error.replace("Selected WAV channel is outside ",juce::String::fromUTF8("선택 채널이 WAV 범위를 벗어납니다: "))
            .replace("Cannot read impulse WAV: ",juce::String::fromUTF8("WAV를 읽을 수 없습니다: "))
            .replace("Left and right ears must use different WAV channels.",juce::String::fromUTF8("왼쪽·오른쪽은 서로 다른 WAV 채널을 지정하세요."))
            .replace("Select a measurement WAV first.",juce::String::fromUTF8("측정 WAV를 선택하세요."))
            .replace("Select BRIR, ORIR, or both. No matching response files were found.",juce::String::fromUTF8("대응하는 BRIR 또는 ORIR 파일을 선택하세요."))
            .replace("Explicit channel lists need one 1-based WAV index per direction/slot (1..64).",juce::String::fromUTF8("각 방향·슬롯에 WAV 채널 번호를 하나씩 지정하세요(1–64)."));
        bool translated=false;
        for(auto ch:error)if(ch>=0xac00&&ch<=0xd7a3){translated=true;break;}
        if(!translated)error=juce::String::fromUTF8("측정 파일과 채널 순서를 확인한 뒤 다시 검토하세요. 상세 원인은 도움말에서 확인하세요.");
        lines.add(juce::String::fromUTF8("검토 실패 · ")+error);
    }
    for(const auto& line:juce::StringArray::fromLines(result.report))
    {
        const juce::String trimMarker(": tail trimmed from ");
        if(line.startsWith(juce::String::fromUTF8("채널 순서 · "))||line.startsWith(juce::String::fromUTF8("도착 시간 · ")))
            lines.add(line);
        else if(line.contains(trimMarker))
        {
            const auto range=line.fromFirstOccurrenceOf(trimMarker,false,false);
            const auto start=range.upToFirstOccurrenceOf(" s to ",false,false);
            const auto end=range.fromFirstOccurrenceOf(" s to ",false,false).upToFirstOccurrenceOf(" s (",false,false);
            const auto samples=range.fromFirstOccurrenceOf(" s (",false,false).upToFirstOccurrenceOf(" samples removed",false,false);
            if(start.isNotEmpty()&&end.isNotEmpty()&&samples.isNotEmpty()&&samples.containsOnly("0123456789"))
                lines.add(line.upToFirstOccurrenceOf(trimMarker,false,false)+juce::String::fromUTF8(" · 꼬리 제외 ")+start+"–"+end+" s · "
                    +juce::String(samples.getLargeIntValue()/48000.0,6)+" s / "+samples+juce::String::fromUTF8("샘플\n보존 0.000000–")+start+juce::String::fromUTF8(" s · 모든 채널 · 원본 유지"));
            else lines.add(juce::String::fromUTF8("꼬리 제외 확인 · ")+line);
        }
        else if(line.startsWith("Slot ")&&line.contains(": skipped"))
            lines.add(juce::String::fromUTF8("슬롯 ")+line.substring(5).upToFirstOccurrenceOf(":",false,false)+juce::String::fromUTF8(" · 제외(귀 대응 없음)"));
        else if(line.contains(" ORIR -> ")&&line.contains("explicit head-turn reuse"))
            lines.add(line.upToFirstOccurrenceOf(" ORIR -> ",false,false)+" · ORIR "
                +line.fromFirstOccurrenceOf(" ORIR -> ",false,false).upToFirstOccurrenceOf(" (",false,false)+juce::String::fromUTF8(" 재사용(머리 회전 측정)"));
    }
    juce::StringArray orirFiles;
    for(const auto& a:result.assignments)if(a.omniFile.isNotEmpty())orirFiles.addIfNotAlreadyThere(a.omniFile);
    for(const auto& a:result.assignments)
    {
        auto line=juce::String(a.channelId)+" · BRIR ";
        line+=a.stereoFile.isEmpty()?juce::String::fromUTF8("기존 유지")
            :juce::File(a.stereoFile).getFileName()+" "+"L"+juce::String(a.leftChannel+1)+"/R"+juce::String(a.rightChannel+1);
        line+=" · ORIR ";
        line+=a.omniFile.isEmpty()?juce::String::fromUTF8("기존 연결 해제")
            :(orirFiles.size()>1?juce::File(a.omniFile).getFileName()+" ":juce::String{})+juce::String(a.omniChannel+1);
        if(a.hasMeasuredDirection)line+=juce::String::fromUTF8(" · 방위각 ")+juce::String(a.azimuthDegrees,1)
            +juce::String::fromUTF8("° · 고도 ")+juce::String(a.elevationDegrees,1)+juce::String::fromUTF8("° · ")+juce::String(a.distanceMetres,2)+" m";
        lines.add(line);
    }
    return lines.joinIntoString("\n");
}

void SpatialImpulseImportComponent::setResultText(const juce::String& text)
{
    if(resultText==text)return;
    resultText=text;resultDetails.setText(text,false);
    resultMeasure.clear();resultMeasureNeedsText=true;resultMeasureWidth=-1;
}

int SpatialImpulseImportComponent::resultPreferredHeight(int width) const
{
    if(resultText.isEmpty())return 0;
    width=std::max(1,width);
    if(resultMeasureWidth!=width)
    {
        // Use the same native wrapping, including long paths, as the selectable
        // editor. A tiny unmounted measuring editor gives actual text height,
        // independent of the previous display height and without scrollbars.
        resultMeasure.setFont(resultDetails.getFont());resultMeasure.setBorder(resultDetails.getBorder());
        resultMeasure.setIndents(resultDetails.getLeftIndent(),resultDetails.getTopIndent());
        resultMeasure.setJustification(resultDetails.getJustificationType());resultMeasure.setLineSpacing(resultDetails.getLineSpacing());
        resultMeasure.setSize(width,1);
        if(resultMeasureNeedsText){resultMeasure.setText(resultText,false);resultMeasureNeedsText=false;}
        resultMeasureHeight=std::max(38,resultMeasure.getTextHeight()+resultDetails.getBorder().getTopAndBottom()+4);
        resultMeasureWidth=width;
    }
    return resultMeasureHeight;
}

void SpatialImpulseImportComponent::requestPreferredHeightUpdate()
{
    if(compactPresentation)triggerAsyncUpdate();
}

void SpatialImpulseImportComponent::requestAutomaticReview()
{
    if(!compactPresentation)return;
    automaticReviewKey=requestKey();automaticReviewPending=true;triggerAsyncUpdate();
}

void SpatialImpulseImportComponent::handleAsyncUpdate()
{
    if(automaticReviewPending)
    {
        automaticReviewPending=false;
        if(compactPresentation&&automaticReviewKey==requestKey())review();
    }
    if(!compactPresentation||!onPreferredHeightChanged)return;
    const int width=getWidth(),height=getPreferredContentHeight(width);
    if(width==notifiedWidth&&height==notifiedHeight)return;
    notifiedWidth=width;notifiedHeight=height;
    onPreferredHeightChanged();
}

int SpatialImpulseImportComponent::getPreferredContentHeight(int width) const
{
    if(!compactPresentation)return 860;
    const int inner=std::max(1,width-16);
    const auto labelHeight=[&](const juce::Label& label,int minimum)
    {return std::max(minimum,(int)std::ceil(ui::calculateTextHeight(label.getText(),(float)std::max(1,inner-label.getBorderSize().getLeftAndRight()),label.getFont()))+label.getBorderSize().getTopAndBottom()+4);};
    int height=16+36+36; // one chooser and source mode
    if(source.getSelectedId()==1)height+=36;
    if(source.getSelectedId()!=3&&source.getSelectedId()!=4)
    {
        height+=36;
        if(firstProfile.isVisible())height+=36+32;
        if(channelOrder.isVisible())height+=42;
        if(packing.isVisible())height+=36;
        if(leftMap.isVisible())height+=inner<680?102:36;
    }
    return height+labelHeight(status,32)
        +40+(resultDetails.isVisible()?resultPreferredHeight(inner)+8:0);
}

void SpatialImpulseImportComponent::paint (juce::Graphics& graphics)
{
    graphics.fillAll (ui::bodyColour());
}

void SpatialImpulseImportComponent::resized()
{
    if(compactPresentation)
    {
        auto area=getLocalBounds().reduced(8);
        const auto take=[&](int height){return area.removeFromTop(height);};
        const auto row=[&](juce::TextButton& button,juce::TextEditor& editor)
        {auto line=take(36);button.setBounds(line.removeFromLeft(144).reduced(0,3));line.removeFromLeft(8);editor.setBounds(line.reduced(0,3));};
        if(source.getSelectedId()==2||source.getSelectedId()==4)row(chooseFolder,folder);
        else {row(chooseBrir,brirFile);if(source.getSelectedId()==1)row(chooseOmni,omniFile);}
        auto sourceRow=take(36);sourceLabel.setBounds(sourceRow.removeFromLeft(70).reduced(0,3));source.setBounds(sourceRow.reduced(0,3));
        if(source.getSelectedId()!=3&&source.getSelectedId()!=4)
        {
            auto orderRow=take(36);orderLabel.setBounds(orderRow.removeFromLeft(70).reduced(0,3));orderPreset.setBounds(orderRow.reduced(0,3));
            if(firstProfile.isVisible())
            {auto profiles=take(36);firstProfile.setBounds(profiles.removeFromLeft(profiles.getWidth()/2).reduced(2,3));secondProfile.setBounds(profiles.reduced(2,3));subwooferSlots.setBounds(take(32).reduced(0,3));}
            if(channelOrder.isVisible())channelOrder.setBounds(take(42).reduced(0,3));
            if(packing.isVisible())packing.setBounds(take(36).reduced(0,3));
            if(leftMap.isVisible())
            {
                if(area.getWidth()<680)for(auto* editor:{&leftMap,&rightMap,&omniMap})editor->setBounds(take(34).reduced(0,3));
                else {auto maps=take(36);const int third=maps.getWidth()/3;leftMap.setBounds(maps.removeFromLeft(third).reduced(2,3));rightMap.setBounds(maps.removeFromLeft(third).reduced(2,3));omniMap.setBounds(maps.reduced(2,3));}
            }
        }
        const auto labelHeight=[&](const juce::Label& label,int minimum)
        {return std::max(minimum,(int)std::ceil(ui::calculateTextHeight(label.getText(),(float)std::max(1,area.getWidth()-label.getBorderSize().getLeftAndRight()),label.getFont()))+label.getBorderSize().getTopAndBottom()+4);};
        mappingHelp.setBounds({});preservationHelp.setBounds({});
        status.setBounds(take(labelHeight(status,32)));
        auto actions=take(40).reduced(0,4);reviewButton.setBounds(actions.removeFromLeft(std::min(150,actions.getWidth()/2)));actions.removeFromLeft(8);attachButton.setBounds(actions.removeFromLeft(std::min(210,actions.getWidth())));
        if(resultDetails.isVisible())resultDetails.setBounds(take(resultPreferredHeight(area.getWidth())+8).reduced(0,4));
        requestPreferredHeightUpdate();
        return;
    }
    auto area = getLocalBounds().reduced (16);
    const auto textHeight=[&](const juce::Label& label,int minimum)
    {const auto border=label.getBorderSize();return std::max(minimum,(int)std::ceil(ui::calculateTextHeight(label.getText(),(float)std::max(1,area.getWidth()-border.getLeftAndRight()),label.getFont()))+border.getTopAndBottom()+8);};
    title.setBounds (area.removeFromTop (32));
    help.setBounds (area.removeFromTop (textHeight(help,34)));
    auto sourceRow = area.removeFromTop (34);
    sourceLabel.setBounds (sourceRow.removeFromLeft (130));
    source.setBounds (sourceRow);
    area.removeFromTop (8);
    const auto fileRow = [&area] (juce::TextButton& button, juce::TextEditor& editor)
    {
        auto row = area.removeFromTop (36);
        button.setBounds (row.removeFromLeft (130).reduced (0, 3));
        row.removeFromLeft (8);
        editor.setBounds (row.reduced (0, 3));
    };
    const bool yaw=source.getSelectedId()==4;
    if(yaw)fileRow(chooseFolder,folder);
    else fileRow (chooseBrir, brirFile);
    const bool project=source.getSelectedId()==3;
    if(!project&&!yaw){fileRow (chooseOmni, omniFile);fileRow (chooseFolder, folder);

    area.removeFromTop (8);
    auto orderRow = area.removeFromTop (34);
    orderLabel.setBounds (orderRow.removeFromLeft (130));
    orderPreset.setBounds (orderRow);
    auto profiles=area.removeFromTop(34);firstProfile.setBounds(profiles.removeFromLeft(profiles.getWidth()/2).reduced(2));secondProfile.setBounds(profiles.reduced(2));
    subwooferSlots.setBounds(area.removeFromTop(30));
    area.removeFromTop (6);
    channelOrder.setBounds (area.removeFromTop (58));
    area.removeFromTop (8);
    packing.setBounds(area.removeFromTop(30));
    auto mapRow=area.removeFromTop(32);const int third=mapRow.getWidth()/3;
    leftMap.setBounds(mapRow.removeFromLeft(third).reduced(2));rightMap.setBounds(mapRow.removeFromLeft(third).reduced(2));omniMap.setBounds(mapRow.reduced(2));
    }
    mappingHelp.setBounds (area.removeFromTop (textHeight(mappingHelp,48)));
    if(!yaw)preservationHelp.setBounds (area.removeFromTop (textHeight(preservationHelp,72)));
    auto actions = area.removeFromBottom (34);
    reviewButton.setBounds (actions.removeFromLeft (150));
    actions.removeFromLeft (12);
    attachButton.setBounds (actions.removeFromLeft (210));
    status.setBounds (area.removeFromTop (38));
    resultDetails.setBounds (area.reduced (0, 8));
}
}
